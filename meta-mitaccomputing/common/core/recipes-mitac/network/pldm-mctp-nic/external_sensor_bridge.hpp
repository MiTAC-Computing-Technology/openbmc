// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "pldm_model.hpp"

#include <map>
#include <memory>
#include <string>

#include <sdbusplus/asio/connection.hpp>

namespace pldm::nic
{

// Writes readings only. Thresholds belong to the Entity Manager JSON and to
// user settings; PDR thresholds are never written to ExternalSensor.
class ExternalSensorBridge
{
  public:
    explicit ExternalSensorBridge(
        std::shared_ptr<sdbusplus::asio::connection> connection);

    void configure(const PldmEndpoint& endpoint);
    void pushController(double value);
    void pushPort(uint16_t portNumber, double value);

  private:
    void push(const std::string& path, double value);

    std::shared_ptr<sdbusplus::asio::connection> connection;
    std::string controllerPath;
    std::map<uint16_t, std::string> portPaths;
};

} // namespace pldm::nic
