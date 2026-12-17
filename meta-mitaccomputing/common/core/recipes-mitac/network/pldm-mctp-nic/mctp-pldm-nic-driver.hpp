// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <mctp-driver.hpp>
#include <sdbusplus/bus.hpp>

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

namespace com::mitac_computing::mctp
{

class PldmNicDriver : public MCTPDriverIntf
{
  public:
    PldmNicDriver();
    bool attachDevice(MCTPEndPointBase* endpoint) override;
    bool isSupported(const MCTPEndPointBase* endpoint) const override;
    std::string getDriverUUID() const override;

  private:
    friend class PldmNicDriverHandle;
    using Clock = std::chrono::steady_clock;

    // All members are guarded by mutex. Handles are destroyed on the host
    // state thread, while attach and runTask run on the engine io thread.
    sdbusplus::bus_t& connection();
    sdbusplus::message_t call(sdbusplus::message_t& request,
                              Clock::time_point deadline);
    void flush();
    std::string serviceOwner(Clock::time_point deadline);
    std::optional<uint64_t> prepare(Clock::time_point deadline);
    void fail(const char* what, const std::exception& error);
    bool backingOff() const;

    std::mutex mutex;
    // One private connection for every call: requests on a connection reach
    // the service in order, so a timed-out request that is still delivered
    // can never overtake a later one.
    std::optional<sdbusplus::bus_t> bus;
    // Unique name of the PLDM NIC service instance last cleared by
    // RemoveAllEndpoints; registrations are sent to this instance only.
    std::string clearedOwner;
    // Incremented on every clear; registrations made before it are lost.
    uint64_t generation = 0;
    // Set when a removal may not have been sent.
    bool clearNeeded = true;
    Clock::time_point retryAfter;
};

class PldmNicDriverHandle : public MCTPDriverHandle
{
  public:
    PldmNicDriverHandle(PldmNicDriver* driver,
                        const MCTPEndPointBase* endpoint);
    ~PldmNicDriverHandle() override;
    bool registerEndpoint();
    bool runTask() override;

  private:
    PldmNicDriver& driver;
    // Driver generation this endpoint was registered in; 0 if none.
    uint64_t generation = 0;
    // Service instance the last AddEndpoint was sent to, empty if none. The
    // request may have been applied even if it failed or timed out.
    std::string addOwner;
};

} // namespace com::mitac_computing::mctp
