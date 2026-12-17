// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "pldm_model.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace pldm::nic
{

FruInfo parseFruTable(std::span<const uint8_t> table,
                      uint16_t expectedRecordCount = 0);
std::vector<uint8_t> decodeFruTableCarriage(std::vector<uint8_t> carriage,
                                            uint32_t expectedTableLength);

} // namespace pldm::nic
