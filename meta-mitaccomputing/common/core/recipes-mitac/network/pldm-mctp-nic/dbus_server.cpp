// SPDX-License-Identifier: Apache-2.0
#include "dbus_server.hpp"

#include <libpldm/base.h>
#include <libpldm/platform.h>
#include <libpldm/state_set.h>

#include <boost/asio/post.hpp>
#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/message/types.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace pldm::nic
{
namespace
{
constexpr const char* managerPath = "/xyz/openbmc_project/pldm/nic";
constexpr const char* managerInterfaceName =
    "xyz.openbmc_project.PLDM.NIC.Manager";
constexpr const char* endpointInterfaceName =
    "xyz.openbmc_project.PLDM.NIC.Endpoint";
constexpr const char* fruInterfaceName = "xyz.openbmc_project.PLDM.NIC.FRU";
constexpr const char* controllerInterfaceName =
    "xyz.openbmc_project.PLDM.NIC.Controller";
constexpr const char* portInterfaceName = "xyz.openbmc_project.PLDM.NIC.Port";
constexpr const char* portConfigurationInterfaceName =
    "xyz.openbmc_project.PLDM.NIC.Port.Configuration";
constexpr const char* assetInterfaceName =
    "xyz.openbmc_project.Inventory.Decorator.Asset";
// Entity Manager registers a PropertiesChanged match on the object *path* of
// every object that satisfies one of its Probe interfaces, and that match
// covers all interfaces on the path. If the probed interface shares a path
// with telemetry (Endpoint.LastError, Port.MediaTemperature, ...), every poll
// triggers a full Entity Manager rescan plus a rewrite of system.json, which
// saturates the BMC. Probe-only interfaces therefore live on dedicated child
// objects that only change when PDR/FRU discovery changes.
constexpr const char* fruChildPath = "/fru";
constexpr const char* portConfigurationChildPath = "/configuration";
constexpr auto pollInterval = std::chrono::seconds(3);
constexpr auto retryInterval = std::chrono::seconds(5);
constexpr unsigned int failureThreshold = 3;

double unavailableValue()
{
    return std::numeric_limits<double>::quiet_NaN();
}

// sdbusplus compares old == new to suppress PropertiesChanged, and NaN never
// compares equal, so an unavailable reading would otherwise emit a signal on
// every poll. Track the last value and only publish real changes.
void setTemperature(
    const std::shared_ptr<sdbusplus::asio::dbus_interface>& interface,
    const char* name, double& last, double value)
{
    const bool bothNaN = std::isnan(last) && std::isnan(value);
    if (bothNaN || last == value)
    {
        return;
    }
    last = value;
    interface->set_property(name, value);
}

uint16_t sensorId(const PldmEndpoint& model, std::optional<size_t> index,
                  bool numeric)
{
    if (!index)
    {
        return 0;
    }
    return numeric ? model.numericSensors.at(*index).sensorId
                   : model.stateSensors.at(*index).sensorId;
}

uint8_t stateValue(const StateSensor& sensor, uint16_t stateSet)
{
    auto found = std::find_if(sensor.stateSets.begin(), sensor.stateSets.end(),
                              [stateSet](const StateSetDescriptor& set) {
                                  return set.stateSetId == stateSet;
                              });
    return found == sensor.stateSets.end() ? 0 : found->presentState;
}
} // namespace

Manager::Manager(boost::asio::io_context& io,
                 std::shared_ptr<sdbusplus::asio::connection> connection,
                 sdbusplus::asio::object_server& objectServer) :
    io(io),
    connection(std::move(connection)), objectServer(objectServer)
{
    managerInterface =
        objectServer.add_interface(managerPath, managerInterfaceName);
    managerInterface->register_method(
        "AddEndpoint",
        [this](uint32_t network, uint8_t eid, const std::string& name) {
            return sdbusplus::message::object_path(
                addEndpoint(network, eid, name));
        });
    managerInterface->register_method(
        "RemoveEndpoint", [this](uint32_t network, uint8_t eid) {
            removeEndpoint(network, eid);
        });
    managerInterface->register_method("RemoveAllEndpoints",
                                      [this]() { removeAllEndpoints(); });
    managerInterface->register_method(
        "RefreshEndpoint", [this](uint32_t network, uint8_t eid) {
            refreshEndpoint(network, eid);
        });
    managerInterface->initialize();
}

Manager::~Manager()
{
    for (auto& [key, endpoint] : endpoints)
    {
        endpoint->active = false;
        endpoint->timer.cancel();
    }
    worker.join();
}

std::string Manager::addEndpoint(uint32_t network, uint8_t eid,
                                 const std::string& requestedName)
{
    if (eid == 0 || eid == 0xff)
    {
        throw std::invalid_argument("invalid MCTP EID");
    }
    EndpointKey key{network, eid};
    auto existing = endpoints.find(key);
    if (existing != endpoints.end())
    {
        return existing->second->path;
    }
    const std::string path =
        std::string(managerPath) + "/net" + std::to_string(network) + "_eid" +
        std::to_string(eid);
    std::string name = sanitizeName(requestedName);
    if (requestedName.empty())
    {
        name = "NIC_net" + std::to_string(network) + "_eid" +
               std::to_string(eid);
    }
    auto endpoint = std::make_shared<EndpointState>(io, network, eid, name,
                                                    path, connection);
    endpoint->endpointInterface =
        objectServer.add_interface(path, endpointInterfaceName);
    auto& iface = endpoint->endpointInterface;
    iface->register_property("Network", network);
    iface->register_property("NetID", network);
    iface->register_property("EID", eid);
    iface->register_property("TID", uint8_t{});
    iface->register_property("Present", true);
    iface->register_property("Ready", false);
    iface->register_property("PLDMBaseSupported", false);
    iface->register_property("PLDMPlatformSupported", false);
    iface->register_property("PLDMFRUSupported", false);
    iface->register_property("PLDMFirmwareSupported", false);
    iface->register_property("PDRRecordCount", uint32_t{});
    iface->register_property("PDRRepositorySize", uint32_t{});
    iface->register_property("LastError", std::string{});
    iface->initialize();

    // Probe-only object: Entity Manager templates ($NetID, $EID, $Manufacturer,
    // ...) resolve from the interfaces on the probed path, so the identity
    // properties are repeated here.
    endpoint->fruInterface =
        objectServer.add_interface(path + fruChildPath, fruInterfaceName);
    auto& fru = endpoint->fruInterface;
    fru->register_property("NetID", network);
    fru->register_property("EID", eid);
    fru->register_property("RecordSetIdentifier", uint16_t{});
    fru->register_property("Manufacturer", std::string{});
    fru->register_property("PartNumber", std::string{});
    fru->register_property("SerialNumber", std::string{});
    fru->register_property("SKU", std::string{});
    fru->register_property("Version", std::string{});
    fru->register_property("FRUValid", false);
    fru->initialize();

    endpoint->assetInterface =
        objectServer.add_interface(path, assetInterfaceName);
    auto& asset = endpoint->assetInterface;
    asset->register_property("Manufacturer", std::string{});
    asset->register_property("PartNumber", std::string{});
    asset->register_property("SerialNumber", std::string{});
    asset->register_property("Model", std::string{});
    asset->initialize();

    endpoints.emplace(key, endpoint);
    lg2::info("Added PLDM endpoint Net {NET} EID {EID}", "NET", network, "EID",
              eid);
    startDiscovery(endpoint);
    return path;
}

void Manager::removeEndpoint(uint32_t network, uint8_t eid)
{
    auto found = endpoints.find({network, eid});
    if (found == endpoints.end())
    {
        return;
    }
    auto endpoint = found->second;
    endpoint->active = false;
    endpoint->timer.cancel();
    endpoint->endpointInterface->set_property("Present", false);
    endpoint->endpointInterface->set_property("Ready", false);
    markUnavailable(endpoint);
    clearTopology(endpoint);
    objectServer.remove_interface(endpoint->assetInterface);
    objectServer.remove_interface(endpoint->fruInterface);
    objectServer.remove_interface(endpoint->endpointInterface);
    endpoints.erase(found);
    lg2::info("Removed PLDM endpoint Net {NET} EID {EID}", "NET", network,
              "EID", eid);
}

void Manager::removeAllEndpoints()
{
    lg2::info("Removing all {COUNT} PLDM endpoints", "COUNT", endpoints.size());
    while (!endpoints.empty())
    {
        const auto [network, eid] = endpoints.begin()->first;
        removeEndpoint(network, eid);
    }
}

void Manager::refreshEndpoint(uint32_t network, uint8_t eid)
{
    auto found = endpoints.find({network, eid});
    if (found == endpoints.end())
    {
        throw std::invalid_argument("unknown PLDM endpoint");
    }
    auto endpoint = found->second;
    endpoint->timer.cancel();
    endpoint->endpointInterface->set_property("Ready", false);
    markUnavailable(endpoint);
    startDiscovery(endpoint);
}

void Manager::startDiscovery(const std::shared_ptr<EndpointState>& endpoint,
                             bool background)
{
    if (!endpoint->active)
    {
        return;
    }
    const uint64_t generation = ++endpoint->generation;
    const auto queued = std::chrono::steady_clock::now();
    endpoint->lastDiscoveryAttempt = queued;
    boost::asio::post(worker, [this, endpoint, generation, background,
                               queued]() {
        const auto started = std::chrono::steady_clock::now();
        if (!endpoint->transport)
        {
            endpoint->transport = std::make_unique<MctpTransport>(
                endpoint->network, endpoint->eid);
        }
        PldmClient client(*endpoint->transport);
        DiscoveryResult result =
            discoverEndpoint(client, endpoint->network, endpoint->eid);
        const auto finished = std::chrono::steady_clock::now();
        using std::chrono::milliseconds;
        const auto waitMs =
            std::chrono::duration_cast<milliseconds>(started - queued).count();
        const auto runMs =
            std::chrono::duration_cast<milliseconds>(finished - started)
                .count();
        boost::asio::post(io, [this, endpoint, generation, background, waitMs,
                               runMs, result = std::move(result)]() mutable {
            // Discovery occupies the shared worker, delaying every endpoint's
            // polling; ExternalSensor marks stale values after 5 seconds.
            if (waitMs + runMs >= 1000 || !result.success)
            {
                lg2::info("PDR discovery for Net {NET} EID {EID} queued "
                          "{WAIT} ms, ran {RUN} ms, success {OK}",
                          "NET", endpoint->network, "EID", endpoint->eid,
                          "WAIT", waitMs, "RUN", runMs, "OK", result.success);
            }
            else
            {
                lg2::debug("PDR discovery for Net {NET} EID {EID} queued "
                           "{WAIT} ms, ran {RUN} ms",
                           "NET", endpoint->network, "EID", endpoint->eid,
                           "WAIT", waitMs, "RUN", runMs);
            }
            if (endpoint->generation == generation)
            {
                applyDiscovery(endpoint, std::move(result), background);
            }
        });
    });
}

void Manager::applyDiscovery(const std::shared_ptr<EndpointState>& endpoint,
                             DiscoveryResult result, bool background)
{
    if (!endpoint->active)
    {
        return;
    }
    endpoint->lastDiscoveryAttempt = std::chrono::steady_clock::now();
    if (!result.success)
    {
        if (background)
        {
            // A failed topology refresh must not discard a working ASIC or
            // stop reading the sensors already known to this endpoint.
            endpoint->endpointInterface->set_property("LastError",
                                                      result.error);
            schedulePoll(endpoint);
            return;
        }
        endpoint->endpointInterface->set_property("Ready", false);
        endpoint->endpointInterface->set_property("LastError", result.error);
        markUnavailable(endpoint);
        endpoint->timer.expires_after(retryInterval);
        endpoint->timer.async_wait(
            [this, endpoint](const boost::system::error_code& ec) {
                if (!ec)
                {
                    startDiscovery(endpoint);
                }
            });
        return;
    }

    if (background && endpoint->model.tid == result.endpoint.tid &&
        endpoint->model.supportedTypes == result.endpoint.supportedTypes &&
        endpoint->model.pdrs == result.endpoint.pdrs &&
        endpoint->model.fru == result.endpoint.fru)
    {
        // No new PDRs: retain readings, interfaces and Entity Manager identity.
        schedulePoll(endpoint);
        return;
    }
    endpoint->model = std::move(result.endpoint);
    endpoint->consecutiveFailures = 0;
    auto& iface = endpoint->endpointInterface;
    iface->set_property("Present", true);
    iface->set_property("Ready", true);
    iface->set_property("TID", endpoint->model.tid);
    iface->set_property(
        "PLDMBaseSupported",
        typeSupported(endpoint->model.supportedTypes, PLDM_BASE));
    iface->set_property(
        "PLDMPlatformSupported",
        typeSupported(endpoint->model.supportedTypes, PLDM_PLATFORM));
    iface->set_property(
        "PLDMFRUSupported",
        typeSupported(endpoint->model.supportedTypes, PLDM_FRU));
    iface->set_property(
        "PLDMFirmwareSupported",
        typeSupported(endpoint->model.supportedTypes, PLDM_FWUP));
    iface->set_property("PDRRecordCount", endpoint->model.pdrRecordCount);
    iface->set_property("PDRRepositorySize", endpoint->model.pdrRepositorySize);
    iface->set_property("LastError", std::string{});

    const FruInfo& value = endpoint->model.fru;
    endpoint->fruInterface->set_property("RecordSetIdentifier",
                                         value.recordSetId);
    endpoint->fruInterface->set_property("Manufacturer", value.manufacturer);
    endpoint->fruInterface->set_property("PartNumber", value.partNumber);
    endpoint->fruInterface->set_property("SerialNumber", value.serialNumber);
    endpoint->fruInterface->set_property("SKU", value.sku);
    endpoint->fruInterface->set_property("Version", value.version);
    endpoint->fruInterface->set_property("FRUValid", value.valid);
    endpoint->assetInterface->set_property("Manufacturer", value.manufacturer);
    endpoint->assetInterface->set_property("PartNumber", value.partNumber);
    endpoint->assetInterface->set_property("SerialNumber", value.serialNumber);
    endpoint->assetInterface->set_property("Model", value.sku);

    clearTopology(endpoint);
    createTopology(endpoint);
    endpoint->externalSensors.configure(endpoint->model);
    schedulePoll(endpoint);
}

void Manager::createTopology(const std::shared_ptr<EndpointState>& endpoint)
{
    const PldmEndpoint& model = endpoint->model;
    if (model.controller)
    {
        auto interface = objectServer.add_interface(
            endpoint->path + "/controller0", controllerInterfaceName);
        interface->register_property("EntityType",
                                     model.controller->entity.type);
        interface->register_property("EntityInstance",
                                     model.controller->entity.instance);
        interface->register_property("ContainerID",
                                     model.controller->entity.container);
        interface->register_property(
            "TemperatureSensorID",
            sensorId(model, model.controller->temperatureSensor, true));
        interface->register_property("Temperature", unavailableValue());
        interface->register_property("TemperatureAvailable", false);
        interface->register_property("HealthState", uint8_t{});
        interface->register_property("AvailabilityState", uint8_t{});
        interface->register_property("PowerState", uint8_t{});
        interface->register_property("ThermalTripState", uint8_t{});
        interface->register_property(
            "StateSensorID",
            sensorId(model, model.controller->stateSensor, false));
        interface->initialize();
        endpoint->controller = ControllerDbus{interface};
    }
    for (const PortModel& port : model.ports)
    {
        auto interface = objectServer.add_interface(
            endpoint->path + "/port" + std::to_string(port.number),
            portInterfaceName);
        interface->register_property("PortNumber", port.number);
        interface->register_property("HasTemperatureSensor",
                                     port.hasTemperatureSensor());
        interface->register_property("EntityType", port.entity.type);
        interface->register_property("EntityInstance", port.entity.instance);
        interface->register_property("ContainerID", port.entity.container);
        interface->register_property("MediaContainerID", port.mediaContainerId);
        interface->register_property(
            "TemperatureSensorID",
            sensorId(model, port.temperatureSensor, true));
        interface->register_property(
            "TemperatureSource", temperatureSourceName(port.temperatureSource));
        if (port.temperatureSensor)
        {
            lg2::info("Net {NET} EID {EID} Port {PORT} temperature sensor "
                      "{SENSOR} via {SOURCE}",
                      "NET", model.network, "EID", model.eid, "PORT",
                      port.number, "SENSOR",
                      sensorId(model, port.temperatureSensor, true), "SOURCE",
                      temperatureSourceName(port.temperatureSource));
        }
        else
        {
            lg2::info("Net {NET} EID {EID} Port {PORT} has no temperature "
                      "mapping: {REASON}",
                      "NET", model.network, "EID", model.eid, "PORT",
                      port.number, "REASON",
                      port.temperatureConflict
                          ? "several candidate PDRs"
                          : "no direct, associated or unique media PDR");
        }
        interface->register_property("MediaTemperature", unavailableValue());
        interface->register_property("TemperatureAvailable", false);
        interface->register_property(
            "LinkSpeedSensorID", sensorId(model, port.linkSpeedSensor, true));
        interface->register_property("LinkSpeedBps", uint64_t{});
        interface->register_property("LinkStateSensorID",
                                     sensorId(model, port.stateSensor, false));
        interface->register_property("LinkState", uint8_t{});
        interface->register_property("CommunicationLeashState", uint8_t{});
        interface->initialize();

        // Entity Manager hashes all properties on the probed interface and
        // watches PropertiesChanged on the probed *path*. Keep this interface
        // immutable between PDR discoveries and on a child object of its own,
        // so port telemetry never triggers an Entity Manager rescan.
        auto configurationInterface = objectServer.add_interface(
            endpoint->path + "/port" + std::to_string(port.number) +
                portConfigurationChildPath,
            portConfigurationInterfaceName);
        configurationInterface->register_property("NetID", model.network);
        configurationInterface->register_property("EID", model.eid);
        configurationInterface->register_property("PortNumber", port.number);
        configurationInterface->register_property("Manufacturer",
                                                  model.fru.manufacturer);
        configurationInterface->register_property("PartNumber",
                                                  model.fru.partNumber);
        configurationInterface->register_property("FRUValid", model.fru.valid);
        configurationInterface->register_property("HasTemperatureSensor",
                                                  port.hasTemperatureSensor());
        // Instance 1 remains the ASIC; port N uses instance N + 1.
        configurationInterface->register_property("TemperatureEntityInstance",
                                                  uint32_t{port.number} + 1);
        configurationInterface->initialize();
        endpoint->ports.push_back(
            PortDbus{port.number, interface, configurationInterface});
    }
}

void Manager::clearTopology(const std::shared_ptr<EndpointState>& endpoint)
{
    if (endpoint->controller)
    {
        objectServer.remove_interface(endpoint->controller->interface);
        endpoint->controller.reset();
    }
    for (PortDbus& port : endpoint->ports)
    {
        objectServer.remove_interface(port.configurationInterface);
        objectServer.remove_interface(port.interface);
    }
    endpoint->ports.clear();
}

void Manager::schedulePoll(const std::shared_ptr<EndpointState>& endpoint)
{
    endpoint->timer.expires_after(pollInterval);
    endpoint->timer.async_wait(
        [this, endpoint](const boost::system::error_code& ec) {
            if (!ec)
            {
                startPoll(endpoint);
            }
        });
}

void Manager::startPoll(const std::shared_ptr<EndpointState>& endpoint)
{
    if (!endpoint->active)
    {
        return;
    }
    const uint64_t generation = endpoint->generation;
    // RefreshEndpoint can replace the model while worker requests are pending.
    // Read a snapshot and discard results from an older discovery generation.
    auto numericSensors = endpoint->model.numericSensors;
    auto stateSensors = endpoint->model.stateSensors;
    boost::asio::post(worker, [this, endpoint, generation,
                               numericSensors = std::move(numericSensors),
                               stateSensors = std::move(stateSensors)]() {
        PollResult result;
        PldmClient client(*endpoint->transport);
        for (size_t i = 0; i < numericSensors.size(); ++i)
        {
            try
            {
                auto value = client.getSensorReading(numericSensors[i]);
                if (!value)
                {
                    result.lastError =
                        "GetSensorReading sensor " +
                        std::to_string(numericSensors[i].sensorId) +
                        " is not enabled or has an incompatible data size";
                }
                result.numeric.emplace_back(i, value);
            }
            catch (const std::exception& error)
            {
                ++result.failures;
                result.lastError = "GetSensorReading sensor " +
                                   std::to_string(numericSensors[i].sensorId) +
                                   ": " + error.what();
                result.numeric.emplace_back(i, std::nullopt);
            }
        }
        for (size_t i = 0; i < stateSensors.size(); ++i)
        {
            try
            {
                result.states.emplace_back(
                    i, client.getStateSensorReadings(stateSensors[i]));
            }
            catch (const std::exception& error)
            {
                ++result.failures;
                result.lastError = "GetStateSensorReadings sensor " +
                                   std::to_string(stateSensors[i].sensorId) +
                                   ": " + error.what();
            }
        }
        boost::asio::post(io, [this, endpoint, generation,
                               result = std::move(result)]() mutable {
            if (endpoint->generation == generation)
            {
                applyPoll(endpoint, std::move(result));
            }
        });
    });
}

void Manager::applyPoll(const std::shared_ptr<EndpointState>& endpoint,
                        PollResult result)
{
    if (!endpoint->active)
    {
        return;
    }
    for (auto& [index, value] : result.numeric)
    {
        NumericSensor& sensor = endpoint->model.numericSensors.at(index);
        sensor.currentValue = value;
        sensor.available = value.has_value();
    }
    for (auto& [index, stateSets] : result.states)
    {
        endpoint->model.stateSensors.at(index).stateSets = std::move(stateSets);
    }

    if (endpoint->controller)
    {
        const ControllerModel& controller = *endpoint->model.controller;
        if (controller.temperatureSensor)
        {
            const NumericSensor& sensor = endpoint->model.numericSensors.at(
                *controller.temperatureSensor);
            setTemperature(endpoint->controller->interface, "Temperature",
                           endpoint->controller->lastTemperature,
                           sensor.currentValue.value_or(unavailableValue()));
            endpoint->controller->interface->set_property(
                "TemperatureAvailable", sensor.available);
            if (sensor.currentValue)
            {
                endpoint->externalSensors.pushController(*sensor.currentValue);
                // Measure how close the shared worker comes to the 5-second
                // ExternalSensor Timeout between ASIC updates.
                const auto now = std::chrono::steady_clock::now();
                const auto gap = now - endpoint->lastControllerPush;
                if (endpoint->lastControllerPush !=
                        std::chrono::steady_clock::time_point{} &&
                    gap > std::chrono::seconds(4))
                {
                    lg2::warning(
                        "ASIC update gap {GAP} ms for Net {NET} EID {EID}",
                        "GAP",
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            gap)
                            .count(),
                        "NET", endpoint->network, "EID", endpoint->eid);
                }
                endpoint->lastControllerPush = now;
            }
        }
        if (controller.stateSensor)
        {
            const StateSensor& state =
                endpoint->model.stateSensors.at(*controller.stateSensor);
            endpoint->controller->interface->set_property(
                "HealthState", stateValue(state, PLDM_STATE_SET_HEALTH_STATE));
            endpoint->controller->interface->set_property(
                "AvailabilityState",
                stateValue(state, PLDM_STATE_SET_AVAILABILITY));
            endpoint->controller->interface->set_property(
                "PowerState",
                stateValue(state, PLDM_STATE_SET_DEVICE_POWER_STATE));
            endpoint->controller->interface->set_property(
                "ThermalTripState",
                stateValue(state, PLDM_STATE_SET_THERMAL_TRIP));
        }
    }

    for (size_t i = 0; i < endpoint->model.ports.size(); ++i)
    {
        const PortModel& port = endpoint->model.ports[i];
        auto dbus = std::find_if(endpoint->ports.begin(), endpoint->ports.end(),
                                 [&port](const PortDbus& candidate) {
                                     return candidate.number == port.number;
                                 });
        if (dbus == endpoint->ports.end())
        {
            continue;
        }
        const double temperature = portTemperature(endpoint->model, port);
        setTemperature(dbus->interface, "MediaTemperature",
                       dbus->lastTemperature, temperature);
        dbus->interface->set_property("TemperatureAvailable",
                                      std::isfinite(temperature));
        // Publish NaN as well as real readings, so missing PDRs and failed
        // polls leave the sensor visible without retaining an old reading.
        endpoint->externalSensors.pushPort(port.number, temperature);
        if (port.linkSpeedSensor)
        {
            const NumericSensor& sensor =
                endpoint->model.numericSensors.at(*port.linkSpeedSensor);
            dbus->interface->set_property(
                "LinkSpeedBps",
                sensor.currentValue
                    ? static_cast<uint64_t>(std::max(0.0, *sensor.currentValue))
                    : uint64_t{});
        }
        if (port.stateSensor)
        {
            const StateSensor& state =
                endpoint->model.stateSensors.at(*port.stateSensor);
            dbus->interface->set_property(
                "LinkState", stateValue(state, PLDM_STATE_SET_LINK_STATE));
            dbus->interface->set_property(
                "CommunicationLeashState",
                stateValue(state, PLDM_STATE_SET_COMM_LEASH_STATUS));
        }
    }

    const size_t total = endpoint->model.numericSensors.size() +
                         endpoint->model.stateSensors.size();
    // One unplugged transceiver must not reset a healthy endpoint/ASIC.
    const bool pollFailure = total != 0 && result.failures == total;
    endpoint->consecutiveFailures =
        pollFailure ? endpoint->consecutiveFailures + 1 : 0;
    endpoint->endpointInterface->set_property("LastError", result.lastError);
    if (endpoint->consecutiveFailures >= failureThreshold)
    {
        endpoint->endpointInterface->set_property("Ready", false);
        markUnavailable(endpoint);
        startDiscovery(endpoint);
        return;
    }
    if (shouldRediscoverOptical(
            endpoint->model,
            std::chrono::steady_clock::now() - endpoint->lastDiscoveryAttempt))
    {
        lg2::info("Refreshing unavailable Optical PDRs for Net {NET} EID {EID}",
                  "NET", endpoint->network, "EID", endpoint->eid);
        startDiscovery(endpoint, true);
        return;
    }
    schedulePoll(endpoint);
}

void Manager::markUnavailable(const std::shared_ptr<EndpointState>& endpoint)
{
    for (NumericSensor& sensor : endpoint->model.numericSensors)
    {
        sensor.available = false;
        sensor.currentValue.reset();
    }
    if (endpoint->controller)
    {
        setTemperature(endpoint->controller->interface, "Temperature",
                       endpoint->controller->lastTemperature,
                       unavailableValue());
        endpoint->controller->interface->set_property("TemperatureAvailable",
                                                      false);
    }
    for (PortDbus& port : endpoint->ports)
    {
        setTemperature(port.interface, "MediaTemperature", port.lastTemperature,
                       unavailableValue());
        port.interface->set_property("TemperatureAvailable", false);
        port.interface->set_property("LinkSpeedBps", uint64_t{});
        endpoint->externalSensors.pushPort(port.number, unavailableValue());
    }
}

} // namespace pldm::nic
