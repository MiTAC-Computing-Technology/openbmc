// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <span>
#include <stdexcept>
#include <vector>

namespace pldm::nic
{

class TransportError : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

class MctpTransport
{
  public:
    MctpTransport(uint32_t network, uint8_t eid, uint8_t messageType = 0x01);

    std::vector<uint8_t> transact(
        std::span<const uint8_t> request,
        std::chrono::milliseconds timeout = std::chrono::milliseconds(2000));

  private:
    uint32_t network;
    uint8_t eid;
    uint8_t messageType;
    std::mutex transactionMutex;
};

} // namespace pldm::nic
