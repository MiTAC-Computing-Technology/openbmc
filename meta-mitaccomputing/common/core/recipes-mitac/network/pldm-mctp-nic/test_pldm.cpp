// SPDX-License-Identifier: Apache-2.0
#include "pldm_client.hpp"
#include "pldm_fru.hpp"
#include "pldm_pdr.hpp"

#include <libpldm/base.h>
#include <libpldm/entity.h>
#include <libpldm/fru.h>
#include <libpldm/platform.h>
#include <libpldm/state_set.h>
#include <libpldm/utils.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>

using namespace pldm::nic;

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

template <typename Function>
void requireThrows(Function&& function, const char* message)
{
    try
    {
        function();
    }
    catch (const std::exception&)
    {
        return;
    }
    throw std::runtime_error(message);
}

void append16(std::vector<uint8_t>& value, uint16_t data)
{
    value.push_back(data & 0xff);
    value.push_back(data >> 8);
}

void append32(std::vector<uint8_t>& value, uint32_t data)
{
    value.push_back(data & 0xff);
    value.push_back((data >> 8) & 0xff);
    value.push_back((data >> 16) & 0xff);
    value.push_back((data >> 24) & 0xff);
}

void appendFloat(std::vector<uint8_t>& value, float data)
{
    uint32_t encoded{};
    std::memcpy(&encoded, &data, sizeof(encoded));
    append32(value, encoded);
}

void appendNumeric(std::vector<uint8_t>& value, uint8_t dataSize, int32_t data)
{
    if (dataSize < PLDM_SENSOR_DATA_SIZE_UINT16)
    {
        value.push_back(static_cast<uint8_t>(data));
    }
    else if (dataSize < PLDM_SENSOR_DATA_SIZE_UINT32)
    {
        append16(value, static_cast<uint16_t>(data));
    }
    else
    {
        append32(value, static_cast<uint32_t>(data));
    }
}

void setPdrHeader(std::vector<uint8_t>& data, uint32_t handle, uint8_t type)
{
    data[0] = handle & 0xff;
    data[1] = (handle >> 8) & 0xff;
    data[2] = (handle >> 16) & 0xff;
    data[3] = (handle >> 24) & 0xff;
    data[4] = 1;
    data[5] = type;
    const uint16_t length = data.size() - sizeof(pldm_pdr_hdr);
    data[8] = length & 0xff;
    data[9] = length >> 8;
}

std::vector<uint8_t> numericPdr(
    uint16_t sensorId, uint16_t entityType, uint16_t instance,
    uint16_t container, uint8_t unit, uint8_t rate, uint8_t dataSize,
    float resolution, uint8_t supportedThresholds = 0, int32_t warningHigh = 0,
    int32_t warningLow = 0, int32_t criticalHigh = 0, int32_t criticalLow = 0,
    int32_t fatalHigh = 0, int32_t fatalLow = 0, int8_t unitModifier = 0)
{
    std::vector<uint8_t> data(sizeof(pldm_pdr_hdr));
    append16(data, 1);
    append16(data, sensorId);
    append16(data, entityType);
    append16(data, instance);
    append16(data, container);
    data.insert(data.end(), {0, 0, unit, static_cast<uint8_t>(unitModifier),
                             rate, 0, 0, 0, 0, 0, 0, 1, dataSize});
    appendFloat(data, resolution);
    appendFloat(data, 0.0F);
    append16(data, 0);
    data.insert(data.end(), {0, 0});
    const size_t numericSize = dataSize < 2 ? 1 : (dataSize < 4 ? 2 : 4);
    data.insert(data.end(), numericSize, 0);
    data.insert(data.end(), {supportedThresholds, 0});
    appendFloat(data, 0.0F);
    appendFloat(data, 1.0F);
    data.insert(data.end(), numericSize * 2, 0);
    data.push_back(dataSize);
    data.push_back(0);
    data.insert(data.end(), numericSize * 3, 0);
    appendNumeric(data, dataSize, warningHigh);
    appendNumeric(data, dataSize, warningLow);
    appendNumeric(data, dataSize, criticalHigh);
    appendNumeric(data, dataSize, criticalLow);
    appendNumeric(data, dataSize, fatalHigh);
    appendNumeric(data, dataSize, fatalLow);
    setPdrHeader(data, sensorId, PLDM_NUMERIC_SENSOR_PDR);
    return data;
}

std::vector<uint8_t> associationPdr(uint32_t handle, uint8_t associationType,
                                    Entity parent,
                                    std::initializer_list<Entity> children)
{
    std::vector<uint8_t> data(sizeof(pldm_pdr_hdr));
    append16(data, parent.container);
    data.push_back(associationType);
    append16(data, parent.type);
    append16(data, parent.instance);
    append16(data, parent.container);
    data.push_back(children.size());
    for (const Entity& child : children)
    {
        append16(data, child.type);
        append16(data, child.instance);
        append16(data, child.container);
    }
    setPdrHeader(data, handle, PLDM_PDR_ENTITY_ASSOCIATION);
    return data;
}

void testHeader()
{
    std::vector<uint8_t> response(sizeof(pldm_msg_hdr) + 1);
    auto* message = reinterpret_cast<pldm_msg*>(response.data());
    pldm_header_info header{};
    header.msg_type = PLDM_RESPONSE;
    header.instance = 7;
    header.pldm_type = PLDM_BASE;
    header.command = PLDM_GET_PLDM_TYPES;
    require(pack_pldm_header(&header, &message->hdr) == PLDM_SUCCESS,
            "header encoding failed");
    validateResponseHeader(response, 7, PLDM_BASE, PLDM_GET_PLDM_TYPES);
    requireThrows(
        [&]() {
            validateResponseHeader(response, 6, PLDM_BASE, PLDM_GET_PLDM_TYPES);
        },
        "instance mismatch was accepted");
    requireThrows(
        [&]() {
            validateResponseHeader({response.data(), 2}, 7, 0, 4);
        },
        "short header was accepted");
    requireThrows([&]() { checkCompletionCode(0x80, 2, 0x51); },
                  "completion error was accepted");

    std::array<uint8_t, 8> types{};
    types[0] = 0x35;
    require(typeSupported(types, PLDM_BASE) &&
                typeSupported(types, PLDM_PLATFORM) &&
                typeSupported(types, PLDM_FRU) &&
                typeSupported(types, PLDM_FWUP) && !typeSupported(types, 1),
            "GetPLDMTypes bitmap parsing failed");
}

void testFruMetadata()
{
    const std::vector<uint8_t> response{
        0x00, 0x04, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x67,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0xcc, 0x55, 0x76, 0xd1};
    uint8_t completion{};
    FruMetadata metadata;
    require(decode_get_fru_record_table_metadata_resp(
                reinterpret_cast<const pldm_msg*>(response.data()),
                response.size() - sizeof(pldm_msg_hdr), &completion,
                &metadata.majorVersion, &metadata.minorVersion,
                &metadata.maximumSize, &metadata.tableLength,
                &metadata.recordSetCount, &metadata.recordCount,
                &metadata.checksum) == PLDM_SUCCESS,
            "FRU metadata decode failed");
    require(completion == PLDM_SUCCESS && metadata.majorVersion == 1 &&
                metadata.tableLength == 103 && metadata.recordSetCount == 1 &&
                metadata.recordCount == 1 && metadata.checksum == 0xd17655cc,
            "FRU metadata fields are incorrect");
}

void testFru()
{
    std::vector<uint8_t> table;
    append16(table, 1);
    table.insert(table.end(),
                 {PLDM_FRU_RECORD_TYPE_GENERAL, 5, PLDM_FRU_ENCODING_ASCII});
    const auto field = [&table](uint8_t type, const std::string& value) {
        table.push_back(type);
        table.push_back(value.size());
        table.insert(table.end(), value.begin(), value.end());
    };
    field(PLDM_FRU_FIELD_TYPE_PN, "BCM957608-P2200GQF00");
    field(PLDM_FRU_FIELD_TYPE_SN, "P220025400000BFG");
    field(PLDM_FRU_FIELD_TYPE_MANUFAC, "Broadcom");
    field(PLDM_FRU_FIELD_TYPE_SKU,
          "Broadcom BCM57608 2x200G PCIe Ethernet NIC");
    field(PLDM_FRU_FIELD_TYPE_VERSION, "B1");
    FruInfo info = parseFruTable(table, 1);
    require(info.valid && info.manufacturer == "Broadcom",
            "FRU manufacturer decoding failed");
    require(info.partNumber == "BCM957608-P2200GQF00" && info.version == "B1",
            "FRU field decoding failed");
    requireThrows(
        [&]() {
            parseFruTable({table.data(), table.size() - 1}, 1);
        },
        "truncated FRU was accepted");

    const size_t padLength = (4 - (table.size() % 4)) % 4;
    std::vector<uint8_t> carriage = table;
    carriage.resize(carriage.size() + padLength, 0);
    append32(carriage, pldm_edac_crc32(carriage.data(), carriage.size()));
    require(decodeFruTableCarriage(carriage, table.size()) == table,
            "FRU table carriage decoding failed");

    auto badLength = carriage;
    badLength.pop_back();
    requireThrows([&]() { decodeFruTableCarriage(badLength, table.size()); },
                  "invalid FRU table carriage length was accepted");

    auto badChecksum = carriage;
    badChecksum.back() ^= 0xff;
    requireThrows([&]() { decodeFruTableCarriage(badChecksum, table.size()); },
                  "invalid FRU table carriage checksum was accepted");

    if (padLength != 0)
    {
        auto badPadding = carriage;
        badPadding[table.size()] = 1;
        requireThrows(
            [&]() { decodeFruTableCarriage(badPadding, table.size()); },
            "non-zero FRU table padding was accepted");
    }
}

void testRawConversion()
{
    const uint8_t negative[] = {0xce};
    require(decodeRawReading(PLDM_SENSOR_DATA_SIZE_SINT8, negative, 1) == -50,
            "signed 8-bit decode failed");
    const uint8_t speed[] = {2, 0, 0, 0};
    NumericSensor sensor;
    sensor.dataSize = PLDM_SENSOR_DATA_SIZE_UINT32;
    sensor.resolution = 2.0;
    sensor.offset = 3.0;
    sensor.unitModifier = -1;
    require(applyUnitConversion(
                sensor, decodeRawReading(sensor.dataSize, speed, 4)) > 0.699 &&
                applyUnitConversion(sensor, decodeRawReading(sensor.dataSize,
                                                             speed, 4)) < 0.701,
            "resolution/offset/unit conversion failed");
    requireThrows(
        [&]() { decodeRawReading(PLDM_SENSOR_DATA_SIZE_UINT32, speed, 2); },
        "truncated raw sensor value was accepted");
}

void testPdrAndTopology()
{
    PldmEndpoint endpoint;
    auto controller = parsePdrRecord(numericPdr(
        300, 144, 1, 100, PLDM_SENSOR_UNIT_DEGRESS_C, PLDM_RATE_UNIT_NONE,
        PLDM_SENSOR_DATA_SIZE_SINT8, 1.0F, 0x3f, 95, -5, 100, -10, 105, -15));
    decodePdr(controller, endpoint);
    auto media = parsePdrRecord(
        numericPdr(500, 299, 1, 1040, PLDM_SENSOR_UNIT_DEGRESS_C,
                   PLDM_RATE_UNIT_NONE, PLDM_SENSOR_DATA_SIZE_SINT8, 1.0F));
    decodePdr(media, endpoint);
    auto speed = parsePdrRecord(numericPdr(
        100, 300, 1, 1000, PLDM_SENSOR_UNIT_BITS, PLDM_RATE_UNIT_PER_SECOND,
        PLDM_SENSOR_DATA_SIZE_UINT32, 10000000.0F));
    decodePdr(speed, endpoint);
    require(endpoint.numericSensors.size() == 3 &&
                endpoint.numericSensors[0].sensorId == 300 &&
                endpoint.numericSensors[2].dataSize ==
                    PLDM_SENSOR_DATA_SIZE_UINT32,
            "Numeric Sensor PDR decoding failed");
    const NumericSensor& decodedController = endpoint.numericSensors[0];
    require(decodedController.warningHigh == 95.0 &&
                decodedController.warningLow == -5.0 &&
                decodedController.criticalHigh == 100.0 &&
                decodedController.criticalLow == -10.0 &&
                decodedController.fatalHigh == 105.0 &&
                decodedController.fatalLow == -15.0 &&
                !endpoint.numericSensors[1].warningHigh,
            "Numeric Sensor PDR threshold decoding failed");

    PldmEndpoint scaledEndpoint;
    auto scaled = parsePdrRecord(numericPdr(
        301, 144, 1, 100, PLDM_SENSOR_UNIT_DEGRESS_C, PLDM_RATE_UNIT_NONE,
        PLDM_SENSOR_DATA_SIZE_SINT8, 1.0F, 0x01, 95, 0, 0, 0, 0, 0, -1));
    decodePdr(scaled, scaledEndpoint);
    require(scaledEndpoint.numericSensors[0].warningHigh == 9.5,
            "Numeric Sensor PDR threshold unit modifier was not applied");

    std::vector<uint8_t> fruSet(sizeof(pldm_pdr_hdr));
    append16(fruSet, 1);
    append16(fruSet, 7);
    append16(fruSet, 144);
    append16(fruSet, 1);
    append16(fruSet, 100);
    setPdrHeader(fruSet, 4, PLDM_PDR_FRU_RECORD_SET);
    auto fruRecord = parsePdrRecord(std::move(fruSet));
    decodePdr(fruRecord, endpoint);
    require(endpoint.fru.recordSetId == 7,
            "FRU Record Set PDR decoding failed");

    std::vector<uint8_t> state(sizeof(pldm_pdr_hdr));
    append16(state, 1);
    append16(state, 200);
    append16(state, 300);
    append16(state, 1);
    append16(state, 1000);
    state.insert(state.end(), {0, 0, 2});
    append16(state, PLDM_STATE_SET_LINK_STATE);
    state.insert(state.end(), {1, 0x06});
    append16(state, PLDM_STATE_SET_COMM_LEASH_STATUS);
    state.insert(state.end(), {1, 0x06});
    setPdrHeader(state, 5, PLDM_STATE_SENSOR_PDR);
    auto stateRecord = parsePdrRecord(std::move(state));
    decodePdr(stateRecord, endpoint);
    require(endpoint.stateSensors.size() == 1 &&
                endpoint.stateSensors[0].sensorId == 200 &&
                endpoint.stateSensors[0].stateSets.size() == 2 &&
                endpoint.stateSensors[0].stateSets[0].stateSetId ==
                    PLDM_STATE_SET_LINK_STATE,
            "State Sensor PDR decoding failed");

    const Entity mediaEntity{299, 1, 1040};
    const Entity cable{185, 1, 1010};
    const Entity channel{139, 1, 1060};
    const Entity port{300, 1, 1000};
    for (auto raw : {associationPdr(1, 0, mediaEntity, {cable}),
                     associationPdr(2, 1, channel, {port, cable})})
    {
        auto record = parsePdrRecord(std::move(raw));
        decodePdr(record, endpoint);
    }
    buildRuntimeModel(endpoint);
    require(endpoint.controller && endpoint.ports.size() == 1,
            "runtime sensor roles were not built");
    require(endpoint.ports[0].temperatureSensor &&
                endpoint.ports[0].linkSpeedSensor &&
                endpoint.ports[0].mediaContainerId == 1040,
            "PDR topology did not associate media with port");
}

void testOpticalPortCounts()
{
    const std::vector<std::vector<uint16_t>> cases{
        {}, {1}, {1, 2}, {1, 2, 3, 4}, {1, 3, 7}};
    for (const auto& numbers : cases)
    {
        PldmEndpoint endpoint;
        uint32_t handle = 1;
        uint16_t sensorId = 0; // Zero is a valid sensor ID, not "absent".
        for (uint16_t number : numbers)
        {
            const uint16_t base = 1000 + number * 100;
            const Entity media{299, number, uint16_t(base + 40)};
            const Entity cable{185, number, uint16_t(base + 10)};
            const Entity channel{139, number, uint16_t(base + 60)};
            const Entity port{300, number, base};
            for (auto raw :
                 {numericPdr(sensorId++, 299, number, media.container,
                             PLDM_SENSOR_UNIT_DEGRESS_C, PLDM_RATE_UNIT_NONE,
                             PLDM_SENSOR_DATA_SIZE_SINT16, 0.1F),
                  numericPdr(sensorId++, 300, number, port.container,
                             PLDM_SENSOR_UNIT_BITS, PLDM_RATE_UNIT_PER_SECOND,
                             PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F),
                  associationPdr(handle++, 0, media, {cable}),
                  associationPdr(handle++, 1, channel, {port, cable})})
            {
                decodePdr(parsePdrRecord(std::move(raw)), endpoint);
            }
        }
        // A link-only port still gets an Optical ExternalSensor, with NaN
        // rather than a fabricated reading or temperature PDR.
        decodePdr(parsePdrRecord(
                      numericPdr(sensorId, 300, 9, 9000, PLDM_SENSOR_UNIT_BITS,
                                 PLDM_RATE_UNIT_PER_SECOND,
                                 PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F)),
                  endpoint);
        buildRuntimeModel(endpoint);
        require(endpoint.ports.size() == numbers.size() + 1,
                "variable port topology was not built");
        for (size_t i = 0; i < numbers.size(); ++i)
        {
            const PortModel& port = endpoint.ports[i];
            require(port.number == numbers[i] && port.hasTemperatureSensor(),
                    "Optical temperature PDR was not associated with its port");
            NumericSensor& sensor =
                endpoint.numericSensors.at(*port.temperatureSensor);
            require(!sensor.available && !sensor.currentValue &&
                        port.hasTemperatureSensor() &&
                        std::isnan(portTemperature(endpoint, port)),
                    "unread Optical sensor did not yield NaN");
            sensor.available = true;
            sensor.currentValue = 42.5;
            require(portTemperature(endpoint, port) == 42.5,
                    "valid Optical temperature was not published");
            sensor.available = false;
            require(std::isnan(portTemperature(endpoint, port)),
                    "unavailable Optical sensor retained an old reading");
            sensor.currentValue.reset();
            sensor.available = true;
            require(std::isnan(portTemperature(endpoint, port)),
                    "missing Optical reading did not yield NaN");
            sensor.currentValue = 50.0;
            require(
                portTemperature(endpoint, port) == 50.0,
                "Optical temperature did not recover after a missing reading");
        }
        require(
            endpoint.ports.back().number == 9 &&
                !endpoint.ports.back().hasTemperatureSensor() &&
                std::isnan(portTemperature(endpoint, endpoint.ports.back())),
            "link-only port fabricated a temperature PDR or reading");
    }
}

void testOpticalAssociationLayouts()
{
    const Entity port{300, 1, 1000};
    const Entity media{299, 7, 1040};
    const Entity cable{185, 7, 1010};
    const Entity channel{139, 7, 1060};
    const Entity group{139, 1, 1070};
    // A direct Port temperature PDR needs no media association.
    PldmEndpoint direct;
    decodePdr(parsePdrRecord(
                  numericPdr(0, port.type, port.instance, port.container,
                             PLDM_SENSOR_UNIT_DEGRESS_C, PLDM_RATE_UNIT_NONE,
                             PLDM_SENSOR_DATA_SIZE_SINT16, 0.1F)),
              direct);
    buildRuntimeModel(direct);
    require(direct.ports.size() == 1 &&
                direct.ports[0].hasTemperatureSensor() &&
                direct.numericSensors.at(*direct.ports[0].temperatureSensor)
                        .sensorId == 0,
            "direct Port temperature PDR (sensor ID zero) was ignored");

    const std::vector<std::vector<EntityAssociation>> layouts{
        {{0, 0, port, {media}}},
        {{0, 0, port, {cable}}, {0, 0, cable, {media}}},
        {{0, 1, media, {port}}},
        {{0, 0, media, {cable}}, {0, 1, channel, {port, cable}}},
        {{0, 0, cable, {media}}, {0, 1, channel, {port, cable}}},
        {{0, 0, media, {cable}},
         {0, 0, group, {port}},
         {0, 1, channel, {group, cable}}},
        {{0, 0, media, {cable}}, {0, 1, port, {cable}}}};
    for (const auto& associations : layouts)
    {
        PldmEndpoint endpoint;
        for (auto raw :
             {numericPdr(10, 300, 1, 1000, PLDM_SENSOR_UNIT_BITS,
                         PLDM_RATE_UNIT_PER_SECOND,
                         PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F),
              numericPdr(11, 299, 7, 1040, PLDM_SENSOR_UNIT_DEGRESS_C,
                         PLDM_RATE_UNIT_NONE, PLDM_SENSOR_DATA_SIZE_SINT16,
                         0.1F)})
        {
            decodePdr(parsePdrRecord(std::move(raw)), endpoint);
        }
        endpoint.associations = associations;
        buildRuntimeModel(endpoint);
        require(endpoint.ports.size() == 1 &&
                    endpoint.ports[0].temperatureSensor == 1 &&
                    endpoint.ports[0].mediaContainerId == media.container,
                "alternate physical/logical Optical association was ignored");

        // Two possible ports must not silently share the same Optical sensor.
        const Entity otherPort{300, 2, 2000};
        decodePdr(parsePdrRecord(
                      numericPdr(12, 300, 2, 2000, PLDM_SENSOR_UNIT_BITS,
                                 PLDM_RATE_UNIT_PER_SECOND,
                                 PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F)),
                  endpoint);
        endpoint.associations.push_back({0, 0, otherPort, {media}});
        buildRuntimeModel(endpoint);
        require(!endpoint.ports[0].hasTemperatureSensor() &&
                    !endpoint.ports[1].hasTemperatureSensor(),
                "ambiguous Optical association was assigned to a port");
    }

    // Validated BCM57608 topology: Channel N joins Ethernet Port N with the
    // Cable under Network Connector N. A logical member that holds several
    // Ports (add-in card, controller) must not make every Port ambiguous.
    const Entity card{68, 1, 0};
    const Entity controller{144, 1, 100};
    const Entity port2{300, 2, 1000};
    const Entity connector1{185, 1, 100};
    const Entity connector2{185, 2, 100};
    const Entity media1{299, 1, 1040};
    const Entity media2{299, 1, 1041};
    const Entity cable1{187, 1, 1010};
    const Entity cable2{187, 1, 1011};
    const std::vector<std::vector<EntityAssociation>> extras{
        {},
        {{0, 1, {6, 9, 0}, {card}}},
        {{0, 1, {6, 9, 0}, {controller, connector1}}}};
    for (const auto& extra : extras)
    {
        PldmEndpoint endpoint;
        for (auto raw :
             {numericPdr(500, 299, 1, 1040, PLDM_SENSOR_UNIT_DEGRESS_C,
                         PLDM_RATE_UNIT_NONE, PLDM_SENSOR_DATA_SIZE_SINT8,
                         1.0F),
              numericPdr(501, 299, 1, 1041, PLDM_SENSOR_UNIT_DEGRESS_C,
                         PLDM_RATE_UNIT_NONE, PLDM_SENSOR_DATA_SIZE_SINT8,
                         1.0F),
              numericPdr(100, 300, 1, 1000, PLDM_SENSOR_UNIT_BITS,
                         PLDM_RATE_UNIT_PER_SECOND,
                         PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F),
              numericPdr(101, 300, 2, 1000, PLDM_SENSOR_UNIT_BITS,
                         PLDM_RATE_UNIT_PER_SECOND,
                         PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F)})
        {
            decodePdr(parsePdrRecord(std::move(raw)), endpoint);
        }
        endpoint.associations = {
            {100, 0, card, {controller, connector1, connector2}},
            {1000, 0, controller, {port, port2}},
            {1040, 0, connector1, {media1}},
            {1041, 0, connector2, {media2}},
            {1010, 0, media1, {cable1}},
            {1011, 0, media2, {cable2}},
            {1060, 1, {6, 1, 0}, {port, cable1}},
            {1061, 1, {6, 2, 0}, {port2, cable2}}};
        endpoint.associations.insert(endpoint.associations.end(), extra.begin(),
                                     extra.end());
        buildRuntimeModel(endpoint);
        require(endpoint.ports.size() == 2 &&
                    endpoint.ports[0].temperatureSensor == 0 &&
                    endpoint.ports[1].temperatureSensor == 1,
                "logical member holding several Ports hid Optical mapping");
    }
}

void testOpticalAssociationOnlyPorts()
{
    const Entity controller{144, 1, 100};
    const Entity port1{300, 1, 1000};
    const Entity connector{185, 2, 100};
    const Entity media{299, 1, 1041};
    const Entity channel{6, 2, 0};
    const auto makeEndpoint = []() {
        PldmEndpoint endpoint;
        for (auto raw :
             {numericPdr(501, 299, 1, 1041, PLDM_SENSOR_UNIT_DEGRESS_C,
                         PLDM_RATE_UNIT_NONE, PLDM_SENSOR_DATA_SIZE_SINT8,
                         1.0F),
              numericPdr(100, 300, 1, 1000, PLDM_SENSOR_UNIT_BITS,
                         PLDM_RATE_UNIT_PER_SECOND,
                         PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F)})
        {
            decodePdr(parsePdrRecord(std::move(raw)), endpoint);
        }
        return endpoint;
    };
    const auto requireUnmapped = [](PldmEndpoint& endpoint) {
        buildRuntimeModel(endpoint);
        require(endpoint.ports.size() == 1 && endpoint.ports[0].number == 1,
                "association-only Port created an extra runtime Port");
        require(
            !endpoint.ports[0].hasTemperatureSensor(),
            "association-only Port was ignored in Optical ambiguity checks");
    };

    // Count full Entity identities, including ports without any sensor PDR
    // and ports sharing an instance number in a different container.
    for (const Entity port2 : {Entity{300, 2, 1000}, Entity{300, 1, 2000}})
    {
        auto endpoint = makeEndpoint();
        endpoint.associations = {{1000, 0, controller, {port1, port2}},
                                 {1041, 0, connector, {media}},
                                 {1061, 1, channel, {controller, connector}}};
        requireUnmapped(endpoint);

        // A media member must not appear port-free just because its port
        // has no numeric/state sensor descriptor.
        endpoint = makeEndpoint();
        endpoint.associations = {{1041, 0, media, {port2}},
                                 {1061, 1, channel, {port1, media}}};
        requireUnmapped(endpoint);

        // Association parents also count. A logical relation naming two
        // ports is ambiguous even when only one has a runtime model.
        endpoint = makeEndpoint();
        endpoint.associations = {{1061, 1, port2, {port1, media}}};
        requireUnmapped(endpoint);

        // A physical mapping to the association-only port conflicts with
        // a logical mapping to the runtime port; do not silently choose one.
        endpoint = makeEndpoint();
        endpoint.associations = {{1041, 0, port2, {media}},
                                 {1061, 1, channel, {port1, media}}};
        requireUnmapped(endpoint);

        // An unrelated hidden port must not suppress a precise association
        // to Port 1. Repeated mentions of Port 1 must count only once.
        endpoint = makeEndpoint();
        decodePdr(parsePdrRecord(
                      numericPdr(101, 300, 1, 1000, PLDM_SENSOR_UNIT_BITS,
                                 PLDM_RATE_UNIT_PER_SECOND,
                                 PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F)),
                  endpoint);
        StateSensor duplicate;
        duplicate.entityType = 300;
        duplicate.entityInstance = 1;
        duplicate.containerId = 1000;
        endpoint.stateSensors.push_back(duplicate);
        endpoint.associations = {{1000, 0, controller, {port1, port2}},
                                 {1000, 0, controller, {port1}},
                                 {1061, 1, channel, {port1, media}},
                                 {1062, 1, {6, 3, 0}, {controller, connector}},
                                 {1041, 0, connector, {media}}};
        buildRuntimeModel(endpoint);
        require(endpoint.ports.size() == 1 &&
                    endpoint.ports[0].temperatureSensor == 0 &&
                    endpoint.numericSensors[0].sensorId == 501,
                "deduplicated Port lost its precise Optical mapping");
    }
}

PldmEndpoint modelFrom(std::vector<std::vector<uint8_t>> records)
{
    PldmEndpoint endpoint;
    for (auto& raw : records)
    {
        decodePdr(parsePdrRecord(std::move(raw)), endpoint);
    }
    buildRuntimeModel(endpoint);
    return endpoint;
}

uint16_t portSensorId(const PldmEndpoint& endpoint, size_t port)
{
    return endpoint.numericSensors
        .at(*endpoint.ports.at(port).temperatureSensor)
        .sensorId;
}

bool unmapped(const PortModel& port, bool conflict)
{
    return !port.hasTemperatureSensor() &&
           port.temperatureSource == TemperatureSource::none &&
           port.temperatureConflict == conflict;
}

void testMediaPriorityAndUniquePort()
{
    const Entity port1{300, 1, 1000};
    const Entity port2{300, 2, 1000};
    const Entity controller{144, 1, 100};
    const Entity media{299, 1, 1040};
    const Entity otherMedia{299, 2, 1041};
    const Entity connector{PLDM_ENTITY_CONNECTOR, 1, 1010};
    const auto speed = [](uint16_t id, const Entity& port) {
        return numericPdr(id, port.type, port.instance, port.container,
                          PLDM_SENSOR_UNIT_BITS, PLDM_RATE_UNIT_PER_SECOND,
                          PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F);
    };
    const auto celsius = [](uint16_t id, const Entity& entity) {
        return numericPdr(id, entity.type, entity.instance, entity.container,
                          PLDM_SENSOR_UNIT_DEGRESS_C, PLDM_RATE_UNIT_NONE,
                          PLDM_SENSOR_DATA_SIZE_SINT8, 1.0F);
    };
    // Every case must give the same result whatever the PDR order.
    const auto bothOrders =
        [](std::vector<std::vector<uint8_t>> records, const auto& check) {
            check(modelFrom(records));
            std::reverse(records.begin(), records.end());
            check(modelFrom(records));
        };

    // A direct Port temperature is never replaced by an associated media PDR.
    bothOrders({speed(10, port1), celsius(20, port1), celsius(21, media),
                associationPdr(1, 0, port1, {media})},
               [](const PldmEndpoint& e) {
                   require(e.ports.size() == 1 &&
                               e.ports[0].temperatureSource ==
                                   TemperatureSource::direct &&
                               portSensorId(e, 0) == 20,
                           "association replaced a direct Port temperature");
               });

    // Several candidates for one Port are a conflict, not "last PDR wins".
    bothOrders({speed(10, port1), celsius(20, port1), celsius(22, port1)},
               [](const PldmEndpoint& e) {
                   require(e.ports.size() == 1 && unmapped(e.ports[0], true),
                           "two direct Port temperatures were not rejected");
               });
    bothOrders({speed(10, port1), celsius(21, media), celsius(23, otherMedia),
                associationPdr(1, 0, port1, {media, otherMedia})},
               [](const PldmEndpoint& e) {
                   require(e.ports.size() == 1 && unmapped(e.ports[0], true),
                           "two associated media PDRs were not rejected");
               });

    // Without any association, one Port and one media PDR are paired.
    bothOrders({speed(10, port1), celsius(21, connector)},
               [](const PldmEndpoint& e) {
                   require(e.ports.size() == 1 &&
                               e.ports[0].temperatureSource ==
                                   TemperatureSource::uniquePort &&
                               portSensorId(e, 0) == 21 &&
                               e.ports[0].mediaContainerId == 1010,
                           "unique Port and media PDR were not paired");
               });
    // ...but never with two media PDRs, two runtime Ports, or a second Port
    // known only from an association.
    bothOrders({speed(10, port1), celsius(21, connector),
                celsius(23, otherMedia)},
               [](const PldmEndpoint& e) {
                   require(e.ports.size() == 1 && unmapped(e.ports[0], false),
                           "unique Port paired one of several media PDRs");
               });
    bothOrders({speed(10, port1), speed(11, port2), celsius(21, connector)},
               [](const PldmEndpoint& e) {
                   require(e.ports.size() == 2 && unmapped(e.ports[0], false) &&
                               unmapped(e.ports[1], false),
                           "one media PDR was guessed onto one of two Ports");
               });
    bothOrders({speed(10, port1), celsius(21, connector),
                associationPdr(1, 0, controller, {port1, port2})},
               [](const PldmEndpoint& e) {
                   require(e.ports.size() == 1 && unmapped(e.ports[0], false),
                           "association-only Port did not block pairing");
               });
    // A direct temperature keeps priority over the unique-Port fallback.
    bothOrders({speed(10, port1), celsius(20, port1), celsius(21, connector)},
               [](const PldmEndpoint& e) {
                   require(e.ports.size() == 1 &&
                               e.ports[0].temperatureSource ==
                                   TemperatureSource::direct &&
                               portSensorId(e, 0) == 20,
                           "unique-Port fallback replaced a direct PDR");
               });

    // A Connector (185) media PDR also maps through Entity Associations.
    bothOrders({speed(10, port1), speed(11, port2), celsius(21, connector),
                associationPdr(1, 0, port2, {connector})},
               [](const PldmEndpoint& e) {
                   require(e.ports.size() == 2 && unmapped(e.ports[0], false) &&
                               e.ports[1].temperatureSource ==
                                   TemperatureSource::association &&
                               portSensorId(e, 1) == 21,
                           "Connector media PDR was not associated");
               });
}

std::vector<uint8_t> hexBytes(const std::string& text)
{
    std::istringstream in(text);
    std::vector<uint8_t> bytes;
    std::string token;
    while (in >> token)
    {
        bytes.push_back(static_cast<uint8_t>(std::stoul(token, nullptr, 16)));
    }
    return bytes;
}

// GetPDR dumps from BCM957608 NICs on the target (pldm-pdr-dump.sh).
void testBmcPdrDumps()
{
    const std::vector<std::string> p1400gdf00{
        "0A 00 00 00 01 01 00 00 1A 00 01 00 01 00 00 00 00 11 00 00 00 00 00 "
        "00 00 10 00 80 00 8C 84 74 5A 10 00 00",
        "4C 04 00 00 01 0F 00 00 16 00 64 00 00 44 00 01 00 00 00 02 90 00 01 "
        "00 64 00 B9 00 01 00 64 00",
        "7E 04 00 00 01 0F 00 00 10 00 E8 03 00 90 00 01 00 64 00 01 2C 01 01 "
        "00 E8 03",
        "C4 09 00 00 01 14 00 00 0A 00 01 00 01 00 90 00 01 00 64 00",
        "DC 05 00 00 01 02 00 00 3B 00 01 00 2C 01 90 00 01 00 64 00 00 00 02 "
        "00 00 00 00 00 00 00 00 01 01 00 00 80 3F 00 00 00 00 00 00 04 04 04 "
        "07 00 00 00 00 00 00 00 00 00 7F A7 01 2A 00 5F A7 5F A7 64 A7 69 A7",
        "08 07 00 00 01 02 00 00 3B 00 01 00 F4 01 B9 00 01 00 F2 03 00 00 02 "
        "00 00 00 00 00 00 00 00 01 01 00 00 80 3F 00 00 00 00 00 00 01 01 03 "
        "03 00 00 00 00 00 00 00 00 00 7F A7 01 0A 00 41 A7 49 A7 4B A7 4B A7",
        "14 05 00 00 01 02 00 00 47 00 01 00 64 00 2C 01 01 00 E8 03 00 00 3C "
        "07 03 00 00 00 00 00 00 01 02 80 96 18 4B 00 00 00 00 00 00 00 00 00 "
        "00 00 00 00 00 00 00 00 00 00 00 10 27 00 00 02 00 00 00 00 00 00 00 "
        "00 00 00 00 00 00 00 00 00 00 00 00",
        "92 04 00 00 01 04 00 00 2D 00 01 00 3C 00 90 00 01 00 64 00 00 00 08 "
        "01 00 01 1E 02 00 01 02 03 00 01 02 0F 00 01 02 10 00 01 02 12 00 01 "
        "02 01 01 01 12 15 00 01 03",
        "78 05 00 00 01 04 00 00 15 00 01 00 C8 00 2C 01 01 00 E8 03 00 00 02 "
        "21 00 01 07 65 00 01 07"};
    const std::vector<std::string> p2200gqf00{
        "0A 00 00 00 01 01 00 00 1A 00 01 00 01 00 00 00 00 11 00 00 00 00 00 "
        "00 00 10 00 80 00 6C 83 75 C5 A9 30 00",
        "4C 04 00 00 01 0F 00 00 1C 00 64 00 00 44 00 01 00 00 00 03 90 00 01 "
        "00 64 00 B9 00 01 00 64 00 B9 00 02 00 64 00",
        "7E 04 00 00 01 0F 00 00 16 00 E8 03 00 90 00 01 00 64 00 02 2C 01 01 "
        "00 E8 03 2C 01 02 00 E8 03",
        "C4 09 00 00 01 14 00 00 0A 00 01 00 01 00 90 00 01 00 64 00",
        "DC 05 00 00 01 02 00 00 3B 00 01 00 2C 01 90 00 01 00 64 00 00 00 02 "
        "00 00 00 00 00 00 00 00 01 01 00 00 80 3F 00 00 00 00 00 00 04 04 04 "
        "07 00 00 00 00 00 00 00 00 3F 7F A7 01 2A 00 5F A7 5F A7 64 A7 69 A7",
        "08 07 00 00 01 02 00 00 3B 00 01 00 F4 01 2B 01 01 00 10 04 00 00 02 "
        "00 00 00 00 00 00 00 00 01 01 00 00 80 3F 00 00 00 00 00 00 01 01 03 "
        "00 00 00 00 00 00 00 00 80 3F 7F A7 01 0A 00 41 A7 00 A7 00 A7 00 A7",
        "09 07 00 00 01 02 00 00 3B 00 01 00 F5 01 2B 01 01 00 11 04 00 00 02 "
        "00 00 00 00 00 00 00 00 01 01 00 00 80 3F 00 00 00 00 00 00 01 01 03 "
        "00 00 00 00 00 00 00 00 80 3F 7F A7 01 0A 00 41 A7 00 A7 00 A7 00 A7",
        "14 05 00 00 01 02 00 00 47 00 01 00 64 00 2C 01 01 00 E8 03 00 00 3C "
        "00 03 00 00 00 00 00 00 01 04 80 96 18 4B 00 00 00 00 00 00 00 00 00 "
        "00 00 00 00 00 00 00 00 00 00 00 40 9C 00 00 04 00 00 00 00 00 00 00 "
        "00 00 00 00 00 00 00 00 00 00 00 00",
        "15 05 00 00 01 02 00 00 47 00 01 00 65 00 2C 01 02 00 E8 03 00 00 3C "
        "00 03 00 00 00 00 00 00 01 04 80 96 18 4B 00 00 00 00 00 00 00 00 00 "
        "00 00 00 00 00 00 00 00 00 00 00 40 9C 00 00 04 00 00 00 00 00 00 00 "
        "00 00 00 00 00 00 00 00 00 00 00 00",
        "92 04 00 00 01 04 00 00 2D 00 01 00 3C 00 90 00 01 00 64 00 00 00 08 "
        "01 00 01 1E 02 00 01 02 03 00 01 02 0F 00 01 02 10 00 01 02 12 00 01 "
        "02 01 01 01 12 15 00 01 06",
        "78 05 00 00 01 04 00 00 15 00 01 00 C8 00 2C 01 01 00 E8 03 00 00 02 "
        "21 00 01 07 65 00 01 07",
        "79 05 00 00 01 04 00 00 15 00 01 00 C9 00 2C 01 02 00 E8 03 00 00 02 "
        "21 00 01 07 65 00 01 07"};
    const auto rotated =
        [](const std::vector<std::string>& dump, size_t first) {
            std::vector<std::vector<uint8_t>> records;
            for (size_t i = 0; i < dump.size(); ++i)
            {
                records.push_back(hexBytes(dump[(first + i) % dump.size()]));
            }
            return modelFrom(std::move(records));
        };
    for (size_t first = 0; first < p1400gdf00.size(); ++first)
    {
        // 1x400G: the only media PDR is on Connector (185,1,1010) and no
        // association links it to the only Ethernet Port.
        const PldmEndpoint e = rotated(p1400gdf00, first);
        require(e.controller && e.ports.size() == 1 &&
                    e.ports[0].temperatureSource ==
                        TemperatureSource::uniquePort &&
                    portSensorId(e, 0) == 500 &&
                    e.ports[0].mediaContainerId == 1010,
                "BCM957608-P1400GDF00 media temperature was not mapped");
    }
    for (size_t first = 0; first < p2200gqf00.size(); ++first)
    {
        // 2x200G without Port-to-media associations: two Ports and two
        // media PDRs give no unique pairing, so both remain unmapped.
        const PldmEndpoint e = rotated(p2200gqf00, first);
        require(e.controller && e.ports.size() == 2 &&
                    unmapped(e.ports[0], false) && unmapped(e.ports[1], false),
                "BCM957608-P2200GQF00 media PDRs were guessed onto Ports");
    }
}

void testOpticalRediscovery()
{
    using namespace std::chrono_literals;
    PldmEndpoint endpoint;
    require(!shouldRediscoverOptical(endpoint, 60s),
            "endpoint without ports requested Optical rediscovery");
    decodePdr(parsePdrRecord(numericPdr(10, 300, 1, 1000, PLDM_SENSOR_UNIT_BITS,
                                        PLDM_RATE_UNIT_PER_SECOND,
                                        PLDM_SENSOR_DATA_SIZE_UINT32, 1.0F)),
              endpoint);
    buildRuntimeModel(endpoint);
    require(!shouldRediscoverOptical(endpoint, 29s) &&
                shouldRediscoverOptical(endpoint, 30s),
            "missing Optical PDR did not retry with a rate limit");

    // The module is inserted after initial discovery. Its temperature PDR
    // appears only on a later repository read; no daemon restart is needed.
    decodePdr(parsePdrRecord(numericPdr(
                  11, 299, 7, 1040, PLDM_SENSOR_UNIT_DEGRESS_C,
                  PLDM_RATE_UNIT_NONE, PLDM_SENSOR_DATA_SIZE_SINT16, 0.1F)),
              endpoint);
    endpoint.associations.push_back({0, 0, {300, 1, 1000}, {{299, 7, 1040}}});
    buildRuntimeModel(endpoint);
    require(endpoint.ports[0].hasTemperatureSensor() &&
                shouldRediscoverOptical(endpoint, 30s),
            "present but unread Optical PDR disabled retry");
    auto& sensor =
        endpoint.numericSensors.at(*endpoint.ports[0].temperatureSensor);
    sensor.available = true;
    sensor.currentValue = 42.5;
    require(portTemperature(endpoint, endpoint.ports[0]) == 42.5 &&
                !shouldRediscoverOptical(endpoint, 60s),
            "healthy Optical sensor unnecessarily requested rediscovery");
    sensor.currentValue.reset();
    sensor.available = false;
    require(std::isnan(portTemperature(endpoint, endpoint.ports[0])) &&
                shouldRediscoverOptical(endpoint, 30s),
            "unavailable Optical reading stopped recovery");
    sensor.available = true;
    sensor.currentValue = std::numeric_limits<double>::quiet_NaN();
    require(shouldRediscoverOptical(endpoint, 30s),
            "non-finite Optical reading stopped recovery");
    sensor.currentValue = 50.0;
    require(portTemperature(endpoint, endpoint.ports[0]) == 50.0 &&
                !shouldRediscoverOptical(endpoint, 30s),
            "Optical reading did not recover after reinsertion");
}

void testMultipart()
{
    std::vector<uint8_t> complete(81);
    for (size_t i = 0; i < complete.size(); ++i)
    {
        complete[i] = static_cast<uint8_t>(i);
    }
    MultipartPdrAssembler assembler;
    assembler.append(PLDM_PLATFORM_TRANSFER_START, {complete.data(), 64});
    assembler.append(PLDM_PLATFORM_TRANSFER_END, {complete.data() + 64, 17},
                     pldm_edac_crc8(complete.data(), complete.size()));
    require(assembler.complete() && assembler.data() == complete,
            "multipart PDR reconstruction failed");

    MultipartPdrAssembler badCrc;
    badCrc.append(PLDM_PLATFORM_TRANSFER_START, {complete.data(), 64});
    requireThrows(
        [&]() {
            badCrc.append(PLDM_PLATFORM_TRANSFER_END,
                          {complete.data() + 64, 17}, 0xff);
        },
        "invalid PDR CRC was accepted");
    MultipartPdrAssembler badSequence;
    requireThrows(
        [&]() {
            badSequence.append(PLDM_PLATFORM_TRANSFER_MIDDLE,
                               {complete.data(), 1});
        },
        "invalid multipart sequence was accepted");

    MultipartPdrAssembler singlePart;
    singlePart.append(PLDM_PLATFORM_TRANSFER_START_AND_END, complete);
    require(singlePart.complete() && singlePart.data() == complete,
            "single-part PDR reconstruction failed");
}
} // namespace

int main()
{
    try
    {
        testHeader();
        testFruMetadata();
        testFru();
        testRawConversion();
        testPdrAndTopology();
        testOpticalPortCounts();
        testOpticalAssociationLayouts();
        testOpticalAssociationOnlyPorts();
        testMediaPriorityAndUniquePort();
        testBmcPdrDumps();
        testOpticalRediscovery();
        testMultipart();
        std::cout << "PLDM NIC unit tests passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "PLDM NIC unit test failed: " << error.what() << '\n';
        return 1;
    }
}
