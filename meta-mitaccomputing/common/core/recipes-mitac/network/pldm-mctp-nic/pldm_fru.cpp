// SPDX-License-Identifier: Apache-2.0
#include "pldm_fru.hpp"

#include <libpldm/fru.h>
#include <libpldm/utils.h>

#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace pldm::nic
{
namespace
{
uint16_t le16(std::span<const uint8_t> data, size_t offset)
{
    if (offset + 2 > data.size())
    {
        throw std::invalid_argument("truncated FRU record set identifier");
    }
    return static_cast<uint16_t>(data[offset]) |
           (static_cast<uint16_t>(data[offset + 1]) << 8);
}

std::string decodeString(uint8_t encoding, std::span<const uint8_t> value)
{
    if (encoding != PLDM_FRU_ENCODING_ASCII &&
        encoding != PLDM_FRU_ENCODING_UTF8)
    {
        return {};
    }
    return {reinterpret_cast<const char*>(value.data()), value.size()};
}
} // namespace

std::vector<uint8_t> decodeFruTableCarriage(std::vector<uint8_t> carriage,
                                            uint32_t expectedTableLength)
{
    constexpr size_t checksumLength = sizeof(uint32_t);
    constexpr size_t checksumAlignment = sizeof(uint32_t);
    const size_t tableLength = expectedTableLength;
    const size_t padLength =
        (checksumAlignment - (tableLength % checksumAlignment)) %
        checksumAlignment;
    const size_t expectedCarriageLength =
        tableLength + padLength + checksumLength;

    if (carriage.size() != expectedCarriageLength)
    {
        std::ostringstream error;
        error << "PLDM FRU table length mismatch: metadata " << tableLength
              << ", expected carriage " << expectedCarriageLength
              << ", received " << carriage.size();
        throw std::invalid_argument(error.str());
    }

    const auto padBegin = carriage.begin() + tableLength;
    const auto checksumBegin = padBegin + padLength;
    if (!std::all_of(padBegin, checksumBegin,
                     [](uint8_t byte) { return byte == 0; }))
    {
        throw std::invalid_argument("PLDM FRU table has non-zero padding");
    }

    const size_t checksumOffset = tableLength + padLength;
    const uint32_t receivedChecksum =
        static_cast<uint32_t>(carriage[checksumOffset]) |
        (static_cast<uint32_t>(carriage[checksumOffset + 1]) << 8) |
        (static_cast<uint32_t>(carriage[checksumOffset + 2]) << 16) |
        (static_cast<uint32_t>(carriage[checksumOffset + 3]) << 24);
    const uint32_t calculatedChecksum =
        pldm_edac_crc32(carriage.data(), checksumOffset);
    if (receivedChecksum != calculatedChecksum)
    {
        throw std::invalid_argument(
            "PLDM FRU table transfer checksum mismatch");
    }

    carriage.resize(tableLength);
    return carriage;
}

FruInfo parseFruTable(std::span<const uint8_t> table,
                      uint16_t expectedRecordCount)
{
    FruInfo result;
    size_t offset = 0;
    uint16_t records = 0;
    while (offset < table.size())
    {
        if (offset + 5 > table.size())
        {
            throw std::invalid_argument("truncated PLDM FRU record");
        }
        const uint16_t recordSetId = le16(table, offset);
        const uint8_t recordType = table[offset + 2];
        const uint8_t fieldCount = table[offset + 3];
        const uint8_t encoding = table[offset + 4];
        offset += 5;
        ++records;
        if (result.recordSetId == 0)
        {
            result.recordSetId = recordSetId;
        }
        for (size_t field = 0; field < fieldCount; ++field)
        {
            if (offset + 2 > table.size())
            {
                throw std::invalid_argument("truncated PLDM FRU TLV");
            }
            const uint8_t type = table[offset];
            const size_t length = table[offset + 1];
            offset += 2;
            if (offset + length > table.size())
            {
                throw std::invalid_argument("truncated PLDM FRU TLV value");
            }
            std::string value =
                decodeString(encoding, table.subspan(offset, length));
            offset += length;
            if (recordType != PLDM_FRU_RECORD_TYPE_GENERAL || value.empty())
            {
                continue;
            }
            switch (type)
            {
                case PLDM_FRU_FIELD_TYPE_MANUFAC:
                    result.manufacturer = std::move(value);
                    break;
                case PLDM_FRU_FIELD_TYPE_PN:
                    result.partNumber = std::move(value);
                    break;
                case PLDM_FRU_FIELD_TYPE_SN:
                    result.serialNumber = std::move(value);
                    break;
                case PLDM_FRU_FIELD_TYPE_SKU:
                    result.sku = std::move(value);
                    break;
                case PLDM_FRU_FIELD_TYPE_VERSION:
                    result.version = std::move(value);
                    break;
                default:
                    break;
            }
        }
    }
    if (expectedRecordCount != 0 && records != expectedRecordCount)
    {
        throw std::invalid_argument("PLDM FRU record count mismatch");
    }
    result.valid = !result.manufacturer.empty() && !result.partNumber.empty();
    return result;
}

} // namespace pldm::nic
