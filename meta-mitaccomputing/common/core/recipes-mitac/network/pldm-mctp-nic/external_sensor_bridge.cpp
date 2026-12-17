// SPDX-License-Identifier: Apache-2.0
#include "external_sensor_bridge.hpp"

#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/message/types.hpp>

#include <variant>

namespace pldm::nic
{
namespace
{
constexpr const char* externalSensorService =
    "xyz.openbmc_project.ExternalSensor";
constexpr const char* propertiesInterface = "org.freedesktop.DBus.Properties";
constexpr const char* sensorValueInterface = "xyz.openbmc_project.Sensor.Value";
constexpr const char* temperatureRoot =
    "/xyz/openbmc_project/sensors/temperature/";
} // namespace

ExternalSensorBridge::ExternalSensorBridge(
    std::shared_ptr<sdbusplus::asio::connection> connection) :
    connection(std::move(connection))
{}

void ExternalSensorBridge::configure(const PldmEndpoint& endpoint)
{
    const std::string identity =
        std::to_string(endpoint.network) + "_" + std::to_string(endpoint.eid);
    controllerPath =
        std::string(temperatureRoot) + "NIC_" + identity + "_ASIC_TEMP_C";
    portPaths.clear();
    // Every discovered port has an Optical ExternalSensor, even when it has
    // no temperature PDR. ExternalSensor's threshold setter persists into the
    // Entity Manager record, so PDR thresholds are deliberately not written.
    for (const PortModel& port : endpoint.ports)
    {
        portPaths.emplace(port.number,
                          std::string(temperatureRoot) + "NIC_" + identity +
                              "_Port" + std::to_string(port.number) +
                              "_Optical_TEMP_C");
    }
}

void ExternalSensorBridge::push(const std::string& path, double value)
{
    if (path.empty())
    {
        return;
    }
    connection->async_method_call(
        [path](const boost::system::error_code& ec) {
            if (ec)
            {
                lg2::debug("ExternalSensor {PATH} is not ready: {ERROR}",
                           "PATH", path, "ERROR", ec.message());
            }
        },
        externalSensorService, path, propertiesInterface, "Set",
        std::string(sensorValueInterface), std::string("Value"),
        std::variant<double>(value));
}

void ExternalSensorBridge::pushController(double value)
{
    push(controllerPath, value);
}

void ExternalSensorBridge::pushPort(uint16_t portNumber, double value)
{
    auto found = portPaths.find(portNumber);
    if (found != portPaths.end())
    {
        push(found->second, value);
    }
}

} // namespace pldm::nic
