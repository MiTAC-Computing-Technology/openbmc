// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "pldm_model.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace pldm::nic
{

PdrRecord parsePdrRecord(std::vector<uint8_t> data);
void decodePdr(const PdrRecord& record, PldmEndpoint& endpoint);

class MultipartPdrAssembler
{
  public:
    static constexpr size_t maxPdrSize = 64 * 1024;

    void append(uint8_t transferFlag, std::span<const uint8_t> recordData,
                uint8_t transferCrc = 0);
    bool complete() const;
    const std::vector<uint8_t>& data() const;

  private:
    bool started{};
    bool finished{};
    bool multipart{};
    std::vector<uint8_t> bytes;
};

} // namespace pldm::nic
