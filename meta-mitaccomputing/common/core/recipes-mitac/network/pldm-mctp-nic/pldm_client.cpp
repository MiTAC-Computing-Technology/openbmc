// SPDX-License-Identifier: Apache-2.0
#include "pldm_client.hpp"

#include "pldm_fru.hpp"
#include "pldm_pdr.hpp"

#include <libpldm/base.h>
#include <libpldm/fru.h>
#include <libpldm/platform.h>
#include <libpldm/utils.h>

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <set>
#include <sstream>

namespace pldm::nic
{
namespace
{
constexpr size_t headerSize = sizeof(pldm_msg_hdr);
constexpr uint16_t pdrRequestCount = 64;
constexpr size_t maxFruTableSize = 1024 * 1024;

pldm_msg* asMessage(std::vector<uint8_t>& bytes)
{
    return reinterpret_cast<pldm_msg*>(bytes.data());
}

void checkDecode(int rc, const char* operation)
{
    if (rc != PLDM_SUCCESS)
    {
        throw ProtocolError(
            std::string(operation) + " decode failed: " + std::to_string(rc));
    }
}

} // namespace

void validateResponseHeader(std::span<const uint8_t> response,
                            uint8_t instanceId, uint8_t type, uint8_t command)
{
    if (response.size() < headerSize + 1)
    {
        throw ProtocolError("truncated PLDM response");
    }
    const auto* message = reinterpret_cast<const pldm_msg*>(response.data());
    pldm_header_info header{};
    checkDecode(unpack_pldm_header(&message->hdr, &header), "PLDM header");
    if (header.msg_type != PLDM_RESPONSE || header.instance != instanceId ||
        header.pldm_type != type || header.command != command)
    {
        throw ProtocolError("PLDM response header mismatch");
    }
}

void checkCompletionCode(uint8_t completionCode, uint8_t type, uint8_t command)
{
    if (completionCode == PLDM_SUCCESS)
    {
        return;
    }
    std::ostringstream error;
    error << "PLDM type 0x" << std::hex << static_cast<unsigned>(type)
          << " command 0x" << static_cast<unsigned>(command)
          << " completion code 0x" << static_cast<unsigned>(completionCode);
    throw ProtocolError(error.str());
}

PldmClient::PldmClient(MctpTransport& transport) : transport(transport) {}

uint8_t PldmClient::allocateInstanceId()
{
    const uint8_t allocated = nextInstanceId;
    nextInstanceId = static_cast<uint8_t>((nextInstanceId + 1) & 0x1f);
    return allocated;
}

std::vector<uint8_t> PldmClient::request(
    uint8_t type, uint8_t command, size_t payloadLength,
    const std::function<int(uint8_t, pldm_msg*)>& encoder)
{
    const uint8_t instance = allocateInstanceId();
    std::vector<uint8_t> encoded(headerSize + payloadLength);
    const int rc = encoder(instance, asMessage(encoded));
    if (rc != PLDM_SUCCESS)
    {
        throw ProtocolError(
            "PLDM request encode failed: " + std::to_string(rc));
    }
    std::vector<uint8_t> response = transport.transact(encoded);
    validateResponseHeader(response, instance, type, command);
    return response;
}

std::array<uint8_t, 8> PldmClient::getTypes()
{
    auto response = request(PLDM_BASE, PLDM_GET_PLDM_TYPES, 0,
                            [](uint8_t instance, pldm_msg* msg) {
                                return encode_get_types_req(instance, msg);
                            });
    uint8_t completion{};
    std::array<bitfield8_t, 8> decoded{};
    checkDecode(
        decode_get_types_resp(asMessage(response), response.size() - headerSize,
                              &completion, decoded.data()),
        "GetPLDMTypes");
    checkCompletionCode(completion, PLDM_BASE, PLDM_GET_PLDM_TYPES);
    std::array<uint8_t, 8> result{};
    std::transform(decoded.begin(), decoded.end(), result.begin(),
                   [](bitfield8_t field) { return field.byte; });
    return result;
}

uint8_t PldmClient::getTid()
{
    auto response = request(PLDM_BASE, PLDM_GET_TID, 0,
                            [](uint8_t instance, pldm_msg* msg) {
                                return encode_get_tid_req(instance, msg);
                            });
    uint8_t completion{};
    uint8_t tid{};
    checkDecode(decode_get_tid_resp(asMessage(response),
                                    response.size() - headerSize, &completion,
                                    &tid),
                "GetTID");
    checkCompletionCode(completion, PLDM_BASE, PLDM_GET_TID);
    return tid;
}

FruMetadata PldmClient::getFruMetadata()
{
    auto response = request(
        PLDM_FRU, PLDM_GET_FRU_RECORD_TABLE_METADATA,
        PLDM_GET_FRU_RECORD_TABLE_METADATA_REQ_BYTES,
        [](uint8_t instance, pldm_msg* msg) {
            return encode_get_fru_record_table_metadata_req(
                instance, msg, PLDM_GET_FRU_RECORD_TABLE_METADATA_REQ_BYTES);
        });
    FruMetadata metadata;
    uint8_t completion{};
    checkDecode(decode_get_fru_record_table_metadata_resp(
                    asMessage(response), response.size() - headerSize,
                    &completion, &metadata.majorVersion, &metadata.minorVersion,
                    &metadata.maximumSize, &metadata.tableLength,
                    &metadata.recordSetCount, &metadata.recordCount,
                    &metadata.checksum),
                "GetFRURecordTableMetadata");
    checkCompletionCode(completion, PLDM_FRU,
                        PLDM_GET_FRU_RECORD_TABLE_METADATA);
    if (metadata.tableLength > maxFruTableSize)
    {
        throw ProtocolError("PLDM FRU table exceeds size limit");
    }
    return metadata;
}

std::vector<uint8_t> PldmClient::getFruTable(uint32_t expectedLength)
{
    std::vector<uint8_t> table;
    uint32_t transferHandle = 0;
    uint8_t operation = PLDM_GET_FIRSTPART;
    bool first = true;
    while (true)
    {
        auto response = request(
            PLDM_FRU, PLDM_GET_FRU_RECORD_TABLE,
            PLDM_GET_FRU_RECORD_TABLE_REQ_BYTES,
            [transferHandle, operation](uint8_t instance, pldm_msg* msg) {
                return encode_get_fru_record_table_req(
                    instance, transferHandle, operation, msg,
                    PLDM_GET_FRU_RECORD_TABLE_REQ_BYTES);
            });
        uint8_t completion{};
        uint8_t flag{};
        uint32_t nextHandle{};
        std::vector<uint8_t> part(response.size());
        size_t partLength{};
        checkDecode(decode_get_fru_record_table_resp_safe(
                        asMessage(response), response.size() - headerSize,
                        &completion, &nextHandle, &flag, part.data(),
                        &partLength, part.size()),
                    "GetFRURecordTable");
        checkCompletionCode(completion, PLDM_FRU, PLDM_GET_FRU_RECORD_TABLE);
        if ((first && flag != PLDM_START && flag != PLDM_START_AND_END) ||
            (!first && flag != PLDM_MIDDLE && flag != PLDM_END))
        {
            throw ProtocolError("invalid PLDM FRU transfer sequence");
        }
        if (table.size() + partLength > maxFruTableSize)
        {
            throw ProtocolError("PLDM FRU table exceeds size limit");
        }
        table.insert(table.end(), part.begin(), part.begin() + partLength);
        if (flag == PLDM_END || flag == PLDM_START_AND_END)
        {
            break;
        }
        if (nextHandle == 0)
        {
            throw ProtocolError("invalid PLDM FRU continuation handle");
        }
        first = false;
        operation = PLDM_GET_NEXTPART;
        transferHandle = nextHandle;
    }
    return decodeFruTableCarriage(std::move(table), expectedLength);
}

RepositoryInfo PldmClient::getRepositoryInfo()
{
    auto response = request(
        PLDM_PLATFORM, PLDM_GET_PDR_REPOSITORY_INFO, 0,
        [](uint8_t instance, pldm_msg* msg) {
            pldm_header_info header{};
            header.msg_type = PLDM_REQUEST;
            header.instance = instance;
            header.pldm_type = PLDM_PLATFORM;
            header.command = PLDM_GET_PDR_REPOSITORY_INFO;
            return static_cast<int>(pack_pldm_header(&header, &msg->hdr));
        });
    RepositoryInfo info;
    uint8_t completion{};
    std::array<uint8_t, 13> updateTime{};
    std::array<uint8_t, 13> oemUpdateTime{};
    uint8_t timeout{};
    checkDecode(decode_get_pdr_repository_info_resp(
                    asMessage(response), response.size() - headerSize,
                    &completion, &info.state, updateTime.data(),
                    oemUpdateTime.data(), &info.recordCount,
                    &info.repositorySize, &info.largestRecordSize, &timeout),
                "GetPDRRepositoryInfo");
    checkCompletionCode(completion, PLDM_PLATFORM,
                        PLDM_GET_PDR_REPOSITORY_INFO);
    if (info.state != PLDM_AVAILABLE)
    {
        throw ProtocolError("PLDM PDR repository is not available");
    }
    return info;
}

RetrievedPdr PldmClient::getPdr(uint32_t recordHandle)
{
    MultipartPdrAssembler assembler;
    uint32_t transferHandle = 0;
    uint8_t operation = PLDM_GET_FIRSTPART;
    uint32_t nextRecordHandle = 0;
    while (!assembler.complete())
    {
        auto response =
            request(PLDM_PLATFORM, PLDM_GET_PDR, PLDM_GET_PDR_REQ_BYTES,
                    [recordHandle, transferHandle,
                     operation](uint8_t instance, pldm_msg* msg) {
                        return encode_get_pdr_req(
                            instance, recordHandle, transferHandle, operation,
                            pdrRequestCount, 0, msg, PLDM_GET_PDR_REQ_BYTES);
                    });
        uint8_t completion{};
        uint8_t flag{};
        uint8_t crc{};
        uint16_t count{};
        uint32_t returnedNextRecord{};
        uint32_t nextTransfer{};
        std::array<uint8_t, pdrRequestCount> part{};
        checkDecode(decode_get_pdr_resp(
                        asMessage(response), response.size() - headerSize,
                        &completion, &returnedNextRecord, &nextTransfer, &flag,
                        &count, part.data(), part.size(), &crc),
                    "GetPDR");
        checkCompletionCode(completion, PLDM_PLATFORM, PLDM_GET_PDR);
        if (count > pdrRequestCount)
        {
            throw ProtocolError("GetPDR response exceeds request count");
        }
        if (operation == PLDM_GET_NEXTPART &&
            returnedNextRecord != nextRecordHandle)
        {
            throw ProtocolError(
                "GetPDR next record handle changed mid-transfer");
        }
        nextRecordHandle = returnedNextRecord;
        assembler.append(flag, std::span(part.data(), count), crc);
        if (!assembler.complete())
        {
            if (nextTransfer == 0)
            {
                throw ProtocolError("GetPDR continuation handle is zero");
            }
            operation = PLDM_GET_NEXTPART;
            transferHandle = nextTransfer;
        }
    }
    return RetrievedPdr{nextRecordHandle, assembler.data()};
}

std::optional<double> PldmClient::getSensorReading(const NumericSensor& sensor)
{
    auto response = request(PLDM_PLATFORM, PLDM_GET_SENSOR_READING,
                            PLDM_GET_SENSOR_READING_REQ_BYTES,
                            [&sensor](uint8_t instance, pldm_msg* msg) {
                                return encode_get_sensor_reading_req(
                                    instance, sensor.sensorId, false, msg);
                            });
    uint8_t completion{};
    uint8_t dataSize{};
    uint8_t operationalState{};
    uint8_t eventEnable{};
    uint8_t presentState{};
    uint8_t previousState{};
    uint8_t eventState{};
    std::array<uint8_t, 4> reading{};
    checkDecode(decode_get_sensor_reading_resp(
                    asMessage(response), response.size() - headerSize,
                    &completion, &dataSize, &operationalState, &eventEnable,
                    &presentState, &previousState, &eventState, reading.data()),
                "GetSensorReading");
    checkCompletionCode(completion, PLDM_PLATFORM, PLDM_GET_SENSOR_READING);
    if (dataSize != sensor.dataSize || operationalState != PLDM_SENSOR_ENABLED)
    {
        return std::nullopt;
    }
    const size_t size = dataSize < 2 ? 1 : (dataSize < 4 ? 2 : 4);
    return applyUnitConversion(
        sensor, decodeRawReading(dataSize, reading.data(), size));
}

std::vector<StateSetDescriptor> PldmClient::getStateSensorReadings(
    const StateSensor& sensor)
{
    auto response = request(PLDM_PLATFORM, PLDM_GET_STATE_SENSOR_READINGS,
                            PLDM_GET_STATE_SENSOR_READINGS_REQ_BYTES,
                            [&sensor](uint8_t instance, pldm_msg* msg) {
                                bitfield8_t rearm{};
                                return encode_get_state_sensor_readings_req(
                                    instance, sensor.sensorId, rearm, 0, msg);
                            });
    uint8_t completion{};
    uint8_t count{};
    std::array<get_sensor_state_field, 8> fields{};
    checkDecode(decode_get_state_sensor_readings_resp(
                    asMessage(response), response.size() - headerSize,
                    &completion, &count, fields.data()),
                "GetStateSensorReadings");
    checkCompletionCode(completion, PLDM_PLATFORM,
                        PLDM_GET_STATE_SENSOR_READINGS);
    if (count != sensor.stateSets.size())
    {
        throw ProtocolError("state sensor composite count mismatch");
    }
    std::vector<StateSetDescriptor> result = sensor.stateSets;
    for (size_t i = 0; i < count; ++i)
    {
        result[i].operationalState = fields[i].sensor_op_state;
        result[i].presentState = fields[i].present_state;
        result[i].previousState = fields[i].previous_state;
        result[i].eventState = fields[i].event_state;
    }
    return result;
}

DiscoveryResult discoverEndpoint(PldmClient& client, uint32_t network,
                                 uint8_t eid)
{
    DiscoveryResult result;
    result.endpoint.network = network;
    result.endpoint.eid = eid;
    try
    {
        result.endpoint.supportedTypes = client.getTypes();
        if (!typeSupported(result.endpoint.supportedTypes, PLDM_BASE))
        {
            throw ProtocolError("endpoint does not advertise PLDM Base");
        }
        result.endpoint.tid = client.getTid();

        if (typeSupported(result.endpoint.supportedTypes, PLDM_FRU))
        {
            FruMetadata metadata = client.getFruMetadata();
            auto table = client.getFruTable(metadata.tableLength);
            if (metadata.checksum != 0 &&
                pldm_edac_crc32(table.data(), table.size()) !=
                    metadata.checksum)
            {
                throw ProtocolError("PLDM FRU table checksum mismatch");
            }
            result.endpoint.fru = parseFruTable(table, metadata.recordCount);
        }

        if (typeSupported(result.endpoint.supportedTypes, PLDM_PLATFORM))
        {
            RepositoryInfo repository = client.getRepositoryInfo();
            result.endpoint.pdrRecordCount = repository.recordCount;
            result.endpoint.pdrRepositorySize = repository.repositorySize;
            uint32_t handle = 0;
            std::set<uint32_t> visited;
            do
            {
                RetrievedPdr retrieved = client.getPdr(handle);
                PdrRecord record = parsePdrRecord(std::move(retrieved.data));
                decodePdr(record, result.endpoint);
                result.endpoint.pdrs.push_back(std::move(record));
                handle = retrieved.nextRecordHandle;
                if (handle != 0 && !visited.insert(handle).second)
                {
                    throw ProtocolError("PDR repository handle loop");
                }
                if (result.endpoint.pdrs.size() > repository.recordCount + 1)
                {
                    throw ProtocolError("PDR repository record overflow");
                }
            } while (handle != 0);
            if (result.endpoint.pdrs.size() != repository.recordCount)
            {
                throw ProtocolError("PDR repository record count mismatch");
            }
            buildRuntimeModel(result.endpoint);
        }
        result.success = true;
    }
    catch (const std::exception& error)
    {
        result.error = error.what();
    }
    return result;
}

} // namespace pldm::nic
