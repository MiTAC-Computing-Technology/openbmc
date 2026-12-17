// SPDX-License-Identifier: Apache-2.0
// Private-bus fixture for dynamic endpoint and child-interface lifecycle only.
// It does not emulate PLDM responses, firmware, or optical link behavior.
#include <boost/asio/io_context.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>

#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using Interface = std::shared_ptr<sdbusplus::asio::dbus_interface>;

struct Endpoint {
  std::vector<Interface> parents;
  std::vector<Interface> children;
};

int main() {
  boost::asio::io_context io;
  auto bus = std::make_shared<sdbusplus::asio::connection>(io);
  bus->request_name("xyz.openbmc_project.PLDMMctpNIC");
  sdbusplus::asio::object_server server(bus);
  const std::string root = "/xyz/openbmc_project/pldm/nic";
  server.add_manager(root);
  std::map<uint8_t, Endpoint> endpoints;

  const auto addChildren = [&](uint8_t eid, bool connected) {
    auto &endpoint = endpoints.at(eid);
    const std::string path = root + "/net1_eid" + std::to_string(eid);
    auto controller = server.add_interface(
        path + "/controller0", "xyz.openbmc_project.PLDM.NIC.Controller");
    controller->register_property("Temperature", 63.0);
    controller->register_property("TemperatureAvailable", true);
    controller->initialize();
    endpoint.children.push_back(controller);
    for (uint16_t port = 1; port <= 2; ++port) {
      const std::string portPath = path + "/port" + std::to_string(port);
      const bool available = port == 2 || connected;
      auto telemetry =
          server.add_interface(portPath, "xyz.openbmc_project.PLDM.NIC.Port");
      telemetry->register_property(
          "MediaTemperature",
          available ? 42.0 : std::numeric_limits<double>::quiet_NaN());
      telemetry->register_property("TemperatureAvailable", available);
      telemetry->initialize();
      endpoint.children.push_back(telemetry);
      auto config = server.add_interface(
          portPath, "xyz.openbmc_project.PLDM.NIC.Port.Configuration");
      config->register_property("NetID", uint32_t{1});
      config->register_property("EID", eid);
      config->register_property("PortNumber", port);
      config->register_property("HasTemperatureSensor", available);
      config->initialize();
      endpoint.children.push_back(config);
    }
  };

  auto manager = server.add_interface(
      root, "xyz.openbmc_project.PLDM.NIC.MapperRegression");
  manager->register_method("Create", [&](uint8_t eid) {
    if (endpoints.contains(eid)) {
      throw std::invalid_argument("duplicate fixture EID");
    }
    auto &endpoint = endpoints[eid];
    const std::string path = root + "/net1_eid" + std::to_string(eid);
    auto intf =
        server.add_interface(path, "xyz.openbmc_project.PLDM.NIC.Endpoint");
    intf->register_property("EID", eid);
    intf->register_property("Ready", true);
    intf->initialize();
    endpoint.parents.push_back(intf);
    intf = server.add_interface(path, "xyz.openbmc_project.PLDM.NIC.FRU");
    intf->register_property("Manufacturer", std::string("Broadcom"));
    intf->register_property("PartNumber", std::string("BCM957608-P2200GQF00"));
    intf->register_property("FRUValid", true);
    intf->initialize();
    endpoint.parents.push_back(intf);
    intf = server.add_interface(
        path, "xyz.openbmc_project.Inventory.Decorator.Asset");
    intf->register_property("Manufacturer", std::string("Broadcom"));
    intf->initialize();
    endpoint.parents.push_back(intf);
    addChildren(eid, true);
  });
  manager->register_method("Rebuild", [&](uint8_t eid, bool connected) {
    auto &endpoint = endpoints.at(eid);
    for (const auto &child : endpoint.children) {
      server.remove_interface(child);
    }
    endpoint.children.clear();
    addChildren(eid, connected);
  });
  manager->initialize();
  io.run();
}
