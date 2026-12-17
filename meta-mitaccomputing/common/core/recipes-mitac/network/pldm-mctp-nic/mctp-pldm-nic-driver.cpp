// SPDX-License-Identifier: Apache-2.0
#include "mctp-pldm-nic-driver.hpp"

#include <mctp.hpp>
#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/exception.hpp>

#include <cstring>
#include <stdexcept>

namespace com::mitac_computing::mctp
{
namespace
{
constexpr const char* service = "xyz.openbmc_project.PLDMMctpNIC";
constexpr const char* path = "/xyz/openbmc_project/pldm/nic";
constexpr const char* interface = "xyz.openbmc_project.PLDM.NIC.Manager";
// Total time one registration (owner lookup, clear and AddEndpoint) may
// block the MCTP engine thread.
constexpr auto operationBudget = std::chrono::seconds(2);
// After a failed call, skip D-Bus calls for every endpoint for a while, so a
// slow service costs at most one budget per interval instead of one per
// endpoint.
constexpr auto failureBackoff = std::chrono::seconds(30);
// How long a removal may wait for its request to leave the local write
// queue. Nothing else pumps the driver connection once the last endpoint is
// gone, so the request must be written before the handle is destroyed.
constexpr auto removalSendBudget = std::chrono::milliseconds(200);
} // namespace

extern "C" MCTPDriverIntf* getDriver()
{
    return new PldmNicDriver();
}

PldmNicDriver::PldmNicDriver()
{
    // The MCTP engine creates the driver once per process start, before any
    // endpoint is attached. Endpoints registered by a previous engine
    // instance were never removed, and their EIDs may no longer exist, so
    // clear them now; if that is not possible, the first registration does.
    std::lock_guard lock(mutex);
    prepare(Clock::now() + operationBudget);
}

sdbusplus::bus_t& PldmNicDriver::connection()
{
    if (!bus || !bus->is_open())
    {
        // Do not use the default bus: another plugin may process the
        // thread-local default connection from its own event-loop thread.
        // Requests left on a lost connection are no longer ordered before
        // new ones, so clear before registering again.
        clearNeeded = clearNeeded || bus.has_value();
        bus.emplace(sdbusplus::bus::new_system());
    }
    // Nothing else reads this connection: drop late replies to timed-out
    // calls so they do not accumulate.
    while (bus->process_discard())
    {}
    return *bus;
}

sdbusplus::message_t PldmNicDriver::call(sdbusplus::message_t& request,
                                         Clock::time_point deadline)
{
    // Take the time left after connection() has drained the connection.
    auto& connected = connection();
    const auto left = std::chrono::duration_cast<std::chrono::microseconds>(
        deadline - Clock::now());
    if (left.count() <= 0)
    {
        throw std::runtime_error("operation time budget exhausted");
    }
    return connected.call(request, left.count());
}

// Writes out queued requests, within removalSendBudget. If they are still
// queued afterwards (or while backing off), they are sent with the next call,
// and the next registration clears first in case that never happens.
void PldmNicDriver::flush()
{
    auto* raw = sdbusplus::bus::details::bus_friend::get_busp(*bus);
    const auto deadline = Clock::now() + removalSendBudget;
    while (true)
    {
        uint64_t queued = 0;
        int r = sd_bus_get_n_queued_write(raw, &queued);
        if (r < 0)
        {
            throw sdbusplus::exception::SdBusError(
                -r, "sd_bus_get_n_queued_write");
        }
        if (queued == 0)
        {
            return;
        }
        const auto left = std::chrono::duration_cast<std::chrono::microseconds>(
            deadline - Clock::now());
        if (backingOff() || left.count() <= 0)
        {
            clearNeeded = true;
            if (!backingOff())
            {
                fail("Unable to send PLDM endpoint removal",
                     std::runtime_error("write queue not drained"));
            }
            return;
        }
        r = sd_bus_process(raw, nullptr);
        if (r == 0)
        {
            r = sd_bus_wait(raw, left.count());
        }
        if (r < 0)
        {
            throw sdbusplus::exception::SdBusError(-r, "sd_bus_process");
        }
    }
}

// Returns the unique name of the running PLDM NIC service instance, or an
// empty string when it is not running. Throws when that is unknown.
std::string PldmNicDriver::serviceOwner(Clock::time_point deadline)
{
    auto request = connection().new_method_call(
        "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "GetNameOwner");
    request.append(service);
    try
    {
        return call(request, deadline).unpack<std::string>();
    }
    catch (const sdbusplus::exception_t& error)
    {
        if (std::strcmp(error.name(),
                        "org.freedesktop.DBus.Error.NameHasNoOwner") == 0)
        {
            return {};
        }
        throw;
    }
}

// Makes sure the running service instance has been cleared since this
// engine started or since a removal could not be sent, and returns the
// generation that registrations belong to. Returns nothing while
// registration has to wait.
std::optional<uint64_t> PldmNicDriver::prepare(Clock::time_point deadline)
{
    if (backingOff())
    {
        return std::nullopt;
    }
    try
    {
        const std::string owner = serviceOwner(deadline);
        if (owner.empty())
        {
            return std::nullopt;
        }
        if (clearNeeded || owner != clearedOwner)
        {
            auto request = connection().new_method_call(
                owner.c_str(), path, interface, "RemoveAllEndpoints");
            call(request, deadline);
            lg2::info("Cleared endpoints of PLDM NIC service {OWNER}", "OWNER",
                      owner);
            clearedOwner = owner;
            clearNeeded = false;
            ++generation;
        }
        return generation;
    }
    catch (const std::exception& error)
    {
        fail("Unable to synchronize PLDM endpoints", error);
        return std::nullopt;
    }
}

void PldmNicDriver::fail(const char* what, const std::exception& error)
{
    retryAfter = Clock::now() + failureBackoff;
    lg2::warning("{WHAT}, retrying in {SECONDS} s: {ERROR}", "WHAT", what,
                 "SECONDS", failureBackoff.count(), "ERROR", error.what());
}

bool PldmNicDriver::backingOff() const
{
    return Clock::now() < retryAfter;
}

bool PldmNicDriver::attachDevice(MCTPEndPointBase* endpoint)
{
    if (!isSupported(endpoint))
    {
        return false;
    }
    auto* handle = new PldmNicDriverHandle(this, endpoint);
    if (!endpoint->installDriverHandle(handle))
    {
        delete handle;
        return false;
    }
    // Register after the endpoint owns the handle; runTask() retries.
    handle->registerEndpoint();
    return true;
}

bool PldmNicDriver::isSupported(const MCTPEndPointBase* endpoint) const
{
    return endpoint != nullptr &&
           endpoint->isMessageTypeSupported(MCTP_MSG_TYPE_PLDM);
}

std::string PldmNicDriver::getDriverUUID() const
{
    return "mitac-pldm-mctp-nic";
}

PldmNicDriverHandle::PldmNicDriverHandle(PldmNicDriver* driver,
                                         const MCTPEndPointBase* endpoint) :
    MCTPDriverHandle(driver, endpoint), driver(*driver)
{}

PldmNicDriverHandle::~PldmNicDriverHandle()
{
    if (addOwner.empty())
    {
        return;
    }
    // A failed or timed-out AddEndpoint may still have been applied, so
    // always remove. Send to the instance the AddEndpoint went to, so a late
    // removal cannot reach a restarted service, and do not wait for the
    // reply, so a slow service does not block host power-off handling.
    std::lock_guard lock(driver.mutex);
    try
    {
        auto& bus = driver.connection();
        auto request = bus.new_method_call(addOwner.c_str(), path, interface,
                                           "RemoveEndpoint");
        request.append(static_cast<uint32_t>(getNet()), getEId());
        int r = sd_bus_message_set_expect_reply(request.get(), 0);
        if (r >= 0)
        {
            r = sd_bus_send(
                sdbusplus::bus::details::bus_friend::get_busp(bus),
                request.get(), nullptr);
        }
        if (r < 0)
        {
            throw sdbusplus::exception::SdBusError(-r, "sd_bus_send");
        }
        driver.flush();
    }
    catch (const std::exception& error)
    {
        driver.clearNeeded = true;
        lg2::warning("Unable to remove PLDM endpoint Net {NET} EId {EID}: "
                     "{ERROR}",
                     "NET", getNet(), "EID", getEId(), "ERROR", error.what());
    }
}

bool PldmNicDriverHandle::registerEndpoint()
{
    std::lock_guard lock(driver.mutex);
    const auto deadline = PldmNicDriver::Clock::now() + operationBudget;
    const auto current = driver.prepare(deadline);
    if (!current)
    {
        return false;
    }
    if (*current == generation)
    {
        return true;
    }
    try
    {
        auto request = driver.connection().new_method_call(
            driver.clearedOwner.c_str(), path, interface, "AddEndpoint");
        request.append(static_cast<uint32_t>(getNet()), getEId(),
                       std::string("NIC_net") + std::to_string(getNet()) +
                           "_eid" + std::to_string(getEId()));
        addOwner = driver.clearedOwner;
        driver.call(request, deadline);
        generation = *current;
        return true;
    }
    catch (const std::exception& error)
    {
        driver.fail("Unable to register PLDM endpoint", error);
        return false;
    }
}

bool PldmNicDriverHandle::runTask()
{
    // Registers again after the service restarted (new owner) or after the
    // endpoints were cleared; otherwise only checks the owner.
    registerEndpoint();
    return true;
}

} // namespace com::mitac_computing::mctp
