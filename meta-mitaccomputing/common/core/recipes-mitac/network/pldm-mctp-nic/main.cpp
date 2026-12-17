// SPDX-License-Identifier: Apache-2.0
#include "dbus_server.hpp"

#include <boost/asio/io_context.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>

#include <memory>

int main()
{
    boost::asio::io_context io;
    auto connection = std::make_shared<sdbusplus::asio::connection>(io);
    connection->request_name("xyz.openbmc_project.PLDMMctpNIC");
    sdbusplus::asio::object_server objectServer(connection);
    objectServer.add_manager("/xyz/openbmc_project/pldm/nic");
    pldm::nic::Manager manager(io, connection, objectServer);
    io.run();
    return 0;
}
