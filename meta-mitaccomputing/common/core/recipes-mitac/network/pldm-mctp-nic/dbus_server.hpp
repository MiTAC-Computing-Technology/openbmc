// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "external_sensor_bridge.hpp"
#include "pldm_client.hpp"

#include <atomic>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/thread_pool.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>

namespace pldm::nic
{

struct PollResult
{
    std::vector<std::pair<size_t, std::optional<double>>> numeric;
    std::vector<std::pair<size_t, std::vector<StateSetDescriptor>>> states;
    size_t failures{};
    std::string lastError;
};

struct ControllerDbus
{
    std::shared_ptr<sdbusplus::asio::dbus_interface> interface;
    // Last published Temperature; NaN until the first poll.
    double lastTemperature{std::numeric_limits<double>::quiet_NaN()};
};

struct PortDbus
{
    uint16_t number{};
    std::shared_ptr<sdbusplus::asio::dbus_interface> interface;
    std::shared_ptr<sdbusplus::asio::dbus_interface> configurationInterface;
    // Last published MediaTemperature; NaN until the first poll.
    double lastTemperature{std::numeric_limits<double>::quiet_NaN()};
};

struct EndpointState
{
    EndpointState(boost::asio::io_context& io, uint32_t network, uint8_t eid,
                  std::string name, std::string path,
                  std::shared_ptr<sdbusplus::asio::connection> connection) :
        network(network),
        eid(eid), name(std::move(name)), path(std::move(path)), timer(io),
        externalSensors(std::move(connection))
    {}

    uint32_t network;
    uint8_t eid;
    std::string name;
    std::string path;
    std::atomic<bool> active{true};
    unsigned int consecutiveFailures{};
    uint64_t generation{};
    std::chrono::steady_clock::time_point lastDiscoveryAttempt{};
    std::chrono::steady_clock::time_point lastControllerPush{};
    boost::asio::steady_timer timer;
    std::unique_ptr<MctpTransport> transport;
    PldmEndpoint model;
    std::shared_ptr<sdbusplus::asio::dbus_interface> endpointInterface;
    std::shared_ptr<sdbusplus::asio::dbus_interface> fruInterface;
    std::shared_ptr<sdbusplus::asio::dbus_interface> assetInterface;
    std::optional<ControllerDbus> controller;
    std::vector<PortDbus> ports;
    ExternalSensorBridge externalSensors;
};

class Manager
{
  public:
    Manager(boost::asio::io_context& io,
            std::shared_ptr<sdbusplus::asio::connection> connection,
            sdbusplus::asio::object_server& objectServer);
    ~Manager();

  private:
    using EndpointKey = std::pair<uint32_t, uint8_t>;

    std::string addEndpoint(uint32_t network, uint8_t eid,
                            const std::string& name);
    void removeEndpoint(uint32_t network, uint8_t eid);
    void removeAllEndpoints();
    void refreshEndpoint(uint32_t network, uint8_t eid);
    void startDiscovery(const std::shared_ptr<EndpointState>& endpoint,
                        bool background = false);
    void applyDiscovery(const std::shared_ptr<EndpointState>& endpoint,
                        DiscoveryResult result, bool background);
    void createTopology(const std::shared_ptr<EndpointState>& endpoint);
    void clearTopology(const std::shared_ptr<EndpointState>& endpoint);
    void schedulePoll(const std::shared_ptr<EndpointState>& endpoint);
    void startPoll(const std::shared_ptr<EndpointState>& endpoint);
    void applyPoll(const std::shared_ptr<EndpointState>& endpoint,
                   PollResult result);
    void markUnavailable(const std::shared_ptr<EndpointState>& endpoint);

    boost::asio::io_context& io;
    std::shared_ptr<sdbusplus::asio::connection> connection;
    sdbusplus::asio::object_server& objectServer;
    boost::asio::thread_pool worker{1};
    std::shared_ptr<sdbusplus::asio::dbus_interface> managerInterface;
    std::map<EndpointKey, std::shared_ptr<EndpointState>> endpoints;
};

} // namespace pldm::nic
