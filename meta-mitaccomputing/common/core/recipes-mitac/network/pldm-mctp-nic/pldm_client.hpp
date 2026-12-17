// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "mctp_transport.hpp"
#include "pldm_model.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

struct pldm_msg;

namespace pldm::nic
{

class ProtocolError : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

void validateResponseHeader(std::span<const uint8_t> response,
                            uint8_t instanceId, uint8_t type, uint8_t command);
void checkCompletionCode(uint8_t completionCode, uint8_t type, uint8_t command);

struct FruMetadata
{
    uint8_t majorVersion{};
    uint8_t minorVersion{};
    uint32_t maximumSize{};
    uint32_t tableLength{};
    uint16_t recordSetCount{};
    uint16_t recordCount{};
    uint32_t checksum{};
};

struct RepositoryInfo
{
    uint8_t state{};
    uint32_t recordCount{};
    uint32_t repositorySize{};
    uint32_t largestRecordSize{};
};

struct RetrievedPdr
{
    uint32_t nextRecordHandle{};
    std::vector<uint8_t> data;
};

class PldmClient
{
  public:
    explicit PldmClient(MctpTransport& transport);

    std::array<uint8_t, 8> getTypes();
    uint8_t getTid();
    FruMetadata getFruMetadata();
    std::vector<uint8_t> getFruTable(uint32_t expectedLength);
    RepositoryInfo getRepositoryInfo();
    RetrievedPdr getPdr(uint32_t recordHandle);
    std::optional<double> getSensorReading(const NumericSensor& sensor);
    std::vector<StateSetDescriptor> getStateSensorReadings(
        const StateSensor& sensor);

  private:
    std::vector<uint8_t> request(
        uint8_t type, uint8_t command, size_t payloadLength,
        const std::function<int(uint8_t, pldm_msg*)>& encoder);
    uint8_t allocateInstanceId();

    MctpTransport& transport;
    uint8_t nextInstanceId{};
};

struct DiscoveryResult
{
    bool success{};
    PldmEndpoint endpoint;
    std::string error;
};

DiscoveryResult discoverEndpoint(PldmClient& client, uint32_t network,
                                 uint8_t eid);

} // namespace pldm::nic
