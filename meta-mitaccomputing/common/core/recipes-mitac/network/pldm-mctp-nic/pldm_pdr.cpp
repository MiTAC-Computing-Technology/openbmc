// SPDX-License-Identifier: Apache-2.0
#include "pldm_pdr.hpp"

#include <libpldm/base.h>
#include <libpldm/platform.h>
#include <libpldm/utils.h>

#include <cmath>
#include <cstring>
#include <optional>
#include <stdexcept>

namespace pldm::nic
{
namespace
{
uint16_t le16(std::span<const uint8_t> data, size_t offset)
{
    if (offset + 2 > data.size())
    {
        throw std::invalid_argument("truncated PDR uint16");
    }
    return static_cast<uint16_t>(data[offset]) |
           (static_cast<uint16_t>(data[offset + 1]) << 8);
}

uint32_t le32(std::span<const uint8_t> data, size_t offset)
{
    if (offset + 4 > data.size())
    {
        throw std::invalid_argument("truncated PDR uint32");
    }
    return static_cast<uint32_t>(data[offset]) |
           (static_cast<uint32_t>(data[offset + 1]) << 8) |
           (static_cast<uint32_t>(data[offset + 2]) << 16) |
           (static_cast<uint32_t>(data[offset + 3]) << 24);
}

Entity entityAt(std::span<const uint8_t> data, size_t offset)
{
    return Entity{le16(data, offset), le16(data, offset + 2),
                  le16(data, offset + 4)};
}

double rangeFieldValue(uint8_t format, const union_range_field_format& value)
{
    switch (format)
    {
        case PLDM_RANGE_FIELD_FORMAT_UINT8:
            return value.value_u8;
        case PLDM_RANGE_FIELD_FORMAT_SINT8:
            return value.value_s8;
        case PLDM_RANGE_FIELD_FORMAT_UINT16:
            return value.value_u16;
        case PLDM_RANGE_FIELD_FORMAT_SINT16:
            return value.value_s16;
        case PLDM_RANGE_FIELD_FORMAT_UINT32:
            return value.value_u32;
        case PLDM_RANGE_FIELD_FORMAT_SINT32:
            return value.value_s32;
        case PLDM_RANGE_FIELD_FORMAT_REAL32:
            return value.value_f32;
        default:
            throw std::invalid_argument(
                "unsupported Numeric Sensor PDR range field format");
    }
}

std::optional<double> thresholdValue(bool supported, uint8_t format,
                                     const union_range_field_format& value,
                                     int8_t unitModifier)
{
    if (!supported)
    {
        return std::nullopt;
    }
    const double decoded = rangeFieldValue(format, value);
    if (!std::isfinite(decoded))
    {
        throw std::invalid_argument("non-finite Numeric Sensor PDR threshold");
    }
    return decoded * std::pow(10.0, unitModifier);
}

void decodeAssociation(const PdrRecord& record, PldmEndpoint& endpoint)
{
    std::span<const uint8_t> data(record.data);
    constexpr size_t body = sizeof(pldm_pdr_hdr);
    if (data.size() < body + 10)
    {
        throw std::invalid_argument("truncated Entity Association PDR");
    }
    EntityAssociation association;
    association.containerId = le16(data, body);
    association.associationType = data[body + 2];
    association.parent = entityAt(data, body + 3);
    const uint8_t count = data[body + 9];
    if (data.size() != body + 10 + static_cast<size_t>(count) * 6)
    {
        throw std::invalid_argument("invalid Entity Association PDR length");
    }
    for (size_t i = 0; i < count; ++i)
    {
        association.children.push_back(entityAt(data, body + 10 + i * 6));
    }
    endpoint.associations.push_back(std::move(association));
}

void decodeFruRecordSet(const PdrRecord& record, PldmEndpoint& endpoint)
{
    std::span<const uint8_t> data(record.data);
    constexpr size_t body = sizeof(pldm_pdr_hdr);
    if (data.size() != body + sizeof(pldm_pdr_fru_record_set))
    {
        throw std::invalid_argument("invalid FRU Record Set PDR length");
    }
    endpoint.fru.recordSetId = le16(data, body + 2);
}

void decodeNumeric(const PdrRecord& record, PldmEndpoint& endpoint)
{
    pldm_numeric_sensor_value_pdr decoded{};
    if (decode_numeric_sensor_pdr_data(record.data.data(), record.data.size(),
                                       &decoded) != PLDM_SUCCESS)
    {
        throw std::invalid_argument("invalid Numeric Sensor PDR");
    }
    NumericSensor sensor;
    sensor.sensorId = decoded.sensor_id;
    sensor.entityType = decoded.entity_type;
    sensor.entityInstance = decoded.entity_instance;
    sensor.containerId = decoded.container_id;
    sensor.baseUnit = decoded.base_unit;
    sensor.unitModifier = decoded.unit_modifier;
    sensor.rateUnit = decoded.rate_unit;
    sensor.dataSize = decoded.sensor_data_size;
    sensor.resolution = decoded.resolution;
    sensor.offset = decoded.offset;
    sensor.updateInterval = decoded.update_interval;
    const uint8_t supported = decoded.supported_thresholds.byte;
    sensor.warningHigh =
        thresholdValue((supported & (1U << 0)) != 0, decoded.range_field_format,
                       decoded.warning_high, sensor.unitModifier);
    sensor.criticalHigh =
        thresholdValue((supported & (1U << 1)) != 0, decoded.range_field_format,
                       decoded.critical_high, sensor.unitModifier);
    sensor.fatalHigh =
        thresholdValue((supported & (1U << 2)) != 0, decoded.range_field_format,
                       decoded.fatal_high, sensor.unitModifier);
    sensor.warningLow =
        thresholdValue((supported & (1U << 3)) != 0, decoded.range_field_format,
                       decoded.warning_low, sensor.unitModifier);
    sensor.criticalLow =
        thresholdValue((supported & (1U << 4)) != 0, decoded.range_field_format,
                       decoded.critical_low, sensor.unitModifier);
    sensor.fatalLow =
        thresholdValue((supported & (1U << 5)) != 0, decoded.range_field_format,
                       decoded.fatal_low, sensor.unitModifier);
    endpoint.numericSensors.push_back(sensor);
}

void decodeState(const PdrRecord& record, PldmEndpoint& endpoint)
{
    std::span<const uint8_t> data(record.data);
    constexpr size_t body = sizeof(pldm_pdr_hdr);
    constexpr size_t fixedBody = 13;
    if (data.size() < body + fixedBody)
    {
        throw std::invalid_argument("truncated State Sensor PDR");
    }
    StateSensor sensor;
    sensor.sensorId = le16(data, body + 2);
    sensor.entityType = le16(data, body + 4);
    sensor.entityInstance = le16(data, body + 6);
    sensor.containerId = le16(data, body + 8);
    const uint8_t count = data[body + 12];
    if (count > 8)
    {
        throw std::invalid_argument(
            "State Sensor composite count exceeds protocol limit");
    }
    size_t offset = body + fixedBody;
    for (size_t i = 0; i < count; ++i)
    {
        if (offset + 3 > data.size())
        {
            throw std::invalid_argument("truncated State Sensor state set");
        }
        StateSetDescriptor descriptor;
        descriptor.stateSetId = le16(data, offset);
        const size_t bitmapSize = data[offset + 2];
        offset += 3;
        if (offset + bitmapSize > data.size())
        {
            throw std::invalid_argument("truncated State Sensor bitmap");
        }
        for (size_t byte = 0; byte < bitmapSize; ++byte)
        {
            for (size_t bit = 0; bit < 8; ++bit)
            {
                if ((data[offset + byte] & (1U << bit)) != 0)
                {
                    descriptor.possibleStates.push_back(
                        static_cast<uint8_t>(byte * 8 + bit));
                }
            }
        }
        offset += bitmapSize;
        sensor.stateSets.push_back(std::move(descriptor));
    }
    if (offset != data.size())
    {
        throw std::invalid_argument("invalid State Sensor PDR length");
    }
    endpoint.stateSensors.push_back(std::move(sensor));
}
} // namespace

PdrRecord parsePdrRecord(std::vector<uint8_t> data)
{
    if (data.size() < sizeof(pldm_pdr_hdr))
    {
        throw std::invalid_argument("truncated PDR header");
    }
    std::span<const uint8_t> view(data);
    const uint16_t bodyLength = le16(view, 8);
    if (data.size() != sizeof(pldm_pdr_hdr) + bodyLength)
    {
        throw std::invalid_argument("PDR header length mismatch");
    }
    return PdrRecord{le32(view, 0), data[5], std::move(data)};
}

void decodePdr(const PdrRecord& record, PldmEndpoint& endpoint)
{
    switch (record.type)
    {
        case PLDM_PDR_ENTITY_ASSOCIATION:
            decodeAssociation(record, endpoint);
            break;
        case PLDM_PDR_FRU_RECORD_SET:
            decodeFruRecordSet(record, endpoint);
            break;
        case PLDM_NUMERIC_SENSOR_PDR:
            decodeNumeric(record, endpoint);
            break;
        case PLDM_STATE_SENSOR_PDR:
            decodeState(record, endpoint);
            break;
        default:
            break;
    }
}

void MultipartPdrAssembler::append(uint8_t transferFlag,
                                   std::span<const uint8_t> recordData,
                                   uint8_t transferCrc)
{
    if (finished)
    {
        throw std::invalid_argument("PDR part after transfer completion");
    }
    if (!started)
    {
        if (transferFlag != PLDM_PLATFORM_TRANSFER_START &&
            transferFlag != PLDM_PLATFORM_TRANSFER_START_AND_END)
        {
            throw std::invalid_argument("PDR transfer did not start");
        }
        started = true;
        multipart = transferFlag == PLDM_PLATFORM_TRANSFER_START;
    }
    else if (transferFlag != PLDM_PLATFORM_TRANSFER_MIDDLE &&
             transferFlag != PLDM_PLATFORM_TRANSFER_END)
    {
        throw std::invalid_argument("invalid PDR continuation flag");
    }
    if (bytes.size() + recordData.size() > maxPdrSize)
    {
        throw std::length_error("PDR exceeds aggregate size limit");
    }
    bytes.insert(bytes.end(), recordData.begin(), recordData.end());
    if (transferFlag == PLDM_PLATFORM_TRANSFER_END ||
        transferFlag == PLDM_PLATFORM_TRANSFER_START_AND_END)
    {
        if (multipart &&
            pldm_edac_crc8(bytes.data(), bytes.size()) != transferCrc)
        {
            throw std::invalid_argument("PDR transfer CRC mismatch");
        }
        finished = true;
    }
}

bool MultipartPdrAssembler::complete() const
{
    return finished;
}

const std::vector<uint8_t>& MultipartPdrAssembler::data() const
{
    if (!finished)
    {
        throw std::logic_error("PDR transfer is incomplete");
    }
    return bytes;
}

} // namespace pldm::nic
