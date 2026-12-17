/*
// Copyright (c) 2025 MiTAC Computing Technology Corp.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
*/
#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mctp-endpoint-base.hpp>
#include <mutex>
#include <phosphor-logging/lg2.hpp>
#include <string>
#include <cerrno>
#include <sys/ioctl.h>
#include <sys/socket.h>

#ifndef SIOCPROTOPRIVATE
#define SIOCPROTOPRIVATE 0x89E0
#endif

std::mutex coreMutex;

namespace com::mitac_computing::mctp
{
namespace
{
// AF_MCTP tag preallocation (Linux 5.19+), the ABI of linux/mctp.h, kept
// local so the build does not depend on the kernel header version.
// With a kernel-allocated tag the kernel releases the tag when the first
// response arrives, so the final response after an interim one (NVMe-MI
// More Processing Required) is dropped. A preallocated tag stays until it
// is dropped, and identifies the response of this request exactly.
constexpr unsigned long ioctlAllocTag = SIOCPROTOPRIVATE + 0;
constexpr unsigned long ioctlDropTag = SIOCPROTOPRIVATE + 1;
// Variant with a network number (later kernels).
constexpr unsigned long ioctlAllocTag2 = SIOCPROTOPRIVATE + 2;
constexpr unsigned long ioctlDropTag2 = SIOCPROTOPRIVATE + 3;
constexpr std::uint8_t tagOwner = 0x08;
constexpr std::uint8_t tagPrealloc = 0x10;
constexpr std::uint8_t tagValueMask = 0x07;
constexpr std::uint8_t addrAny = 0xFF; // MCTP_ADDR_ANY: any local EID
// Kernel's initial default network: the one the first variant uses.
constexpr std::uint8_t defaultNet = 1;

struct TagCtl // struct mctp_ioc_tag_ctl
{
    std::uint8_t peerAddr;
    std::uint8_t tag;
    std::uint16_t flags;
};
static_assert(sizeof(TagCtl) == 4, "mctp_ioc_tag_ctl layout");

struct TagCtl2 // struct mctp_ioc_tag_ctl2
{
    unsigned int net;
    std::uint8_t peerAddr;
    std::uint8_t localAddr;
    std::uint16_t flags;
    std::uint8_t tag;
};

// Owns a preallocated tag for one request; falls back to a kernel
// allocated tag (MCTP_TAG_OWNER) when the kernel cannot preallocate.
class PreallocatedTag
{
  public:
    PreallocatedTag(int socket, std::uint8_t net, std::uint8_t eid) :
        _socket(socket), _net(net), _eid(eid)
    {
        TagCtl2 ctl2{};
        ctl2.net = net;
        ctl2.peerAddr = eid;
        ctl2.localAddr = addrAny;
        if (ioctl(socket, ioctlAllocTag2, &ctl2) == 0)
        {
            _tag = ctl2.tag;
            _version = 2;
            return;
        }
        const int error2 = errno;
        if (net == defaultNet)
        {
            TagCtl ctl{};
            ctl.peerAddr = eid;
            if (ioctl(socket, ioctlAllocTag, &ctl) == 0)
            {
                _tag = ctl.tag;
                _version = 1;
                return;
            }
        }
        static bool warned = false; // coreMutex is held
        if (!warned)
        {
            warned = true;
            lg2::warning("MCTP tag preallocation is not available ({ERROR}): "
                         "responses are matched by EID and type only, and a "
                         "final response after an interim one is lost",
                         "ERROR", std::strerror(error2));
        }
    }

    ~PreallocatedTag()
    {
        if (_version == 2)
        {
            TagCtl2 ctl2{};
            ctl2.net = _net;
            ctl2.peerAddr = _eid;
            ctl2.localAddr = addrAny;
            ctl2.tag = _tag;
            ioctl(_socket, ioctlDropTag2, &ctl2);
        }
        else if (_version == 1)
        {
            TagCtl ctl{};
            ctl.peerAddr = _eid;
            ctl.tag = _tag;
            ioctl(_socket, ioctlDropTag, &ctl);
        }
    }

    PreallocatedTag(const PreallocatedTag&) = delete;
    PreallocatedTag& operator=(const PreallocatedTag&) = delete;

    bool preallocated() const
    {
        return _version != 0;
    }
    // smctp_tag for sendto.
    std::uint8_t sendTag() const
    {
        return preallocated() ? _tag : tagOwner;
    }
    bool matches(std::uint8_t responseTag) const
    {
        return !preallocated() ||
               ((responseTag & tagValueMask) == (_tag & tagValueMask));
    }

  private:
    const int _socket;
    const std::uint8_t _net;
    const std::uint8_t _eid;
    std::uint8_t _tag = tagOwner | tagPrealloc;
    int _version = 0;
};
} // namespace

uint32_t nvme_mi_crc32_update(uint32_t crc, void* data, size_t len)
{
    int i;

    while (len--)
    {
        crc ^= *(unsigned char*)(data++);
        for (i = 0; i < 8; i++)
            crc = (crc >> 1) ^ ((crc & 1) ? 0x82F63B78 : 0);
    }
    return crc;
}

bool MCTPSocketUtils::doSendReceive(const int socket,
                                    const struct MCTPAddrInfo destAddr,
                                    MCTPPacketWrap* dataPack)
{
    ssize_t rc, recvlen, ctr;
    socklen_t addrlen;
    std::uint8_t* recv_buffer;
    struct sockaddr_mctp addr;
    struct timeval tv;
    std::stringstream stream;
    tv.tv_sec = 2;
    tv.tv_usec = 0;

    std::lock_guard<std::mutex> lock(coreMutex);

    try
    {
        // Invliad request buffer
        if (dataPack == nullptr || dataPack->reqData == nullptr)
        {
            throw std::runtime_error("Invalid dataPack.");
        }
        // Invalid request length
        if (dataPack->reqSize == 0)
        {
            throw std::runtime_error("Invlid reqSize in dataPack.");
        }

        if (socket < 0)
        {
            std::cerr << "Invlid socket descriptor" << std::endl;
            throw std::runtime_error("Invlid socket descriptor");
        }

        if (dataPack->isMIC)
        {
            uint32_t crc_payload = ~nvme_mi_crc32_update(
                0xFFFFFFFF, dataPack->reqData, dataPack->reqSize - 4);
            dataPack->reqData[dataPack->reqSize - 4] = crc_payload & 0xff;
            dataPack->reqData[dataPack->reqSize - 3] =
                (crc_payload >> 8) & 0xff;
            dataPack->reqData[dataPack->reqSize - 2] =
                (crc_payload >> 16) & 0xff;
            dataPack->reqData[dataPack->reqSize - 1] =
                (crc_payload >> 24) & 0xff;
        }

        // Per-packet timeout, at least 100 ms.
        const std::uint32_t timeoutMs =
            (dataPack->timeoutMs < 100) ? 100 : dataPack->timeoutMs;
        struct timeval timeout;
        timeout.tv_sec = timeoutMs / 1000;
        timeout.tv_usec = (timeoutMs % 1000) * 1000;
        if (setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                       sizeof(timeout)) < 0)
            lg2::error("Set timeout for Receive failed.");
        if (setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout,
                       sizeof(timeout)) < 0)
            lg2::error("Set timeout for Send failed.");
    }
    catch (const std::runtime_error& e)
    {
        lg2::error("Exception: {WHAT}\n", "WHAT", e.what());
        return false;
    }

    // Below will dump request or response message from exception.
    try
    {
        if (dataPack->verboseLog)
        {
            // Cast uint8_t to unsigned: streaming uint8_t prints a character.
            stream << "MCTPSocketUtils::doSendReceive to Net "
                   << static_cast<unsigned>(destAddr.net) << " EId "
                   << static_cast<unsigned>(destAddr.eid) << " Type "
                   << "0x" << std::hex << std::setfill('0') << std::setw(2)
                   << static_cast<unsigned>(dataPack->msgType) << std::endl;
            stream << "  Req: " << std::endl << "    ";
            for (ssize_t offset = 0; offset < dataPack->reqSize; offset++)
            {
                if ((offset != 0) && (offset % 16 == 0))
                    stream << std::endl << "    ";
                stream << "0x" << std::hex << std::setfill('0') << std::setw(2)
                       << static_cast<unsigned>(dataPack->reqData[offset])
                       << " ";
            }
            stream << std::endl;
        }

        // Discard messages left on the socket: a response that arrived after
        // an earlier request timed out (or a final response after an interim
        // one nobody waited for) would otherwise be taken as the response
        // to this request. coreMutex is held, so no other request waits for
        // them, and the socket is not bound, so it receives no requests.
        for (unsigned stale = 0; stale < 64; stale++)
        {
            struct sockaddr_mctp staleAddr;
            socklen_t staleLen = sizeof(staleAddr);
            memset(&staleAddr, 0, sizeof(staleAddr));
            const ssize_t staleSize =
                recvfrom(socket, NULL, 0, MSG_DONTWAIT | MSG_TRUNC,
                         (struct sockaddr*)&staleAddr, &staleLen);
            if (staleSize < 0)
                break;
            lg2::warning("Discarded a late MCTP message from Net {NET} EId "
                         "{EID} type {TYPE} ({SIZE} bytes) before a request "
                         "to EId {DEST}",
                         "NET", static_cast<unsigned>(staleAddr.smctp_network),
                         "EID", static_cast<unsigned>(staleAddr.smctp_addr.s_addr),
                         "TYPE", static_cast<unsigned>(staleAddr.smctp_type),
                         "SIZE", staleSize, "DEST",
                         static_cast<unsigned>(destAddr.eid));
        }

        // Dropped when this block ends, also on an exception.
        const PreallocatedTag tag(socket, destAddr.net, destAddr.eid);

        memset(&addr, 0, sizeof(addr));
        addr.smctp_tag = tag.sendTag();
        addr.smctp_family = AF_MCTP;
        addr.smctp_network = destAddr.net;
        addr.smctp_type = dataPack->msgType | (dataPack->isMIC ? 0x80 : 0x00);
        addr.smctp_addr.s_addr = destAddr.eid;

        rc = sendto(socket, dataPack->reqData + 1, dataPack->reqSize - 1, 0,
                    (struct sockaddr*)&addr, sizeof(addr));
        if (rc < 0)
            throw std::runtime_error("Failed to transfer message.");
        if (rc != dataPack->reqSize - 1)
            throw std::runtime_error("Invalid transfer size");

        // Receive until the response of the endpoint addressed arrives, or
        // the time is up. Messages from another endpoint or of another
        // type are discarded; an interim response extends the wait once.
        const std::uint8_t sentType = dataPack->msgType & 0x7F;
        // Null (0) and broadcast (0xFF) EIDs may be answered by another EID.
        const bool checkEid = (destAddr.eid != 0x00) && (destAddr.eid != 0xFF);
        // Same per-packet timeout as set on the socket above.
        const std::uint32_t timeoutMs =
            (dataPack->timeoutMs < 100) ? 100 : dataPack->timeoutMs;
        auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeoutMs);
        dataPack->interimResponses = 0;
        while (true)
        {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline)
                throw std::runtime_error("Failed to receive message");
            const auto left =
                std::chrono::duration_cast<std::chrono::microseconds>(
                    deadline - now)
                    .count();
            struct timeval wait;
            wait.tv_sec = left / 1000000;
            wait.tv_usec = left % 1000000;
            if ((wait.tv_sec == 0) && (wait.tv_usec == 0))
                wait.tv_usec = 1; // 0 would mean wait forever
            setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));

            // recvfrom reads addrlen as the size of addr, so it must be set.
            addrlen = sizeof(addr);
            dataPack->respSize = recvfrom(socket, NULL, 0, MSG_TRUNC | MSG_PEEK,
                                          (struct sockaddr*)&addr, &addrlen);

            if (dataPack->respSize < 0)
                throw std::runtime_error("Failed to receive message");

            // Release a response left by an earlier call or iteration.
            free(dataPack->respData);
            dataPack->respData = (std::uint8_t*)malloc(
                dataPack->respSize > 0 ? dataPack->respSize : 1);
            if (dataPack->respData == nullptr)
                throw std::runtime_error("Failed to allocate response buffer");

            addrlen = sizeof(addr);

            rc = recvfrom(socket, (void*)dataPack->respData, dataPack->respSize,
                          MSG_TRUNC, (struct sockaddr*)&addr, &addrlen);
            if (rc < 0)
                throw std::runtime_error("Failed to receive message");

            if (dataPack->respSize != rc)
                throw std::runtime_error("Invalid bytes received");

            if ((addr.smctp_network != destAddr.net) ||
                (checkEid && (addr.smctp_addr.s_addr != destAddr.eid)) ||
                ((addr.smctp_type & 0x7F) != sentType) ||
                ((addr.smctp_tag & MCTP_TAG_OWNER) != 0) ||
                !tag.matches(addr.smctp_tag))
            {
                lg2::warning("Discarded an MCTP message from Net {NET} EId "
                             "{EID} type {TYPE} while waiting for EId {DEST} "
                             "type {DTYPE}",
                             "NET", static_cast<unsigned>(addr.smctp_network),
                             "EID", static_cast<unsigned>(addr.smctp_addr.s_addr),
                             "TYPE", static_cast<unsigned>(addr.smctp_type),
                             "DEST", static_cast<unsigned>(destAddr.eid),
                             "DTYPE", static_cast<unsigned>(sentType));
                continue;
            }

            if (dataPack->isInterimResponse &&
                dataPack->isInterimResponse(dataPack->respData,
                                            dataPack->respSize))
            {
                if (++dataPack->interimResponses > 16)
                    throw std::runtime_error("Too many interim responses");
                if (dataPack->interimResponses == 1)
                {
                    deadline = std::chrono::steady_clock::now() +
                               std::chrono::milliseconds(std::max(
                                   dataPack->interimTimeoutMs, timeoutMs));
                }
                lg2::debug("Net {NET} EId {EID}: interim response, waiting "
                           "for the final one",
                           "NET", static_cast<unsigned>(destAddr.net), "EID",
                           static_cast<unsigned>(destAddr.eid));
                continue;
            }
            break;
        }

        if (dataPack->verboseLog)
        {
            stream << "  Resp: " << std::endl << "    ";
            for (ssize_t offset = 0; offset < dataPack->respSize; offset++)
            {
                if ((offset != 0) && (offset % 16 == 0))
                    stream << std::endl << "    ";
                stream << "0x" << std::hex << std::setfill('0') << std::setw(2)
                       << static_cast<unsigned>(dataPack->respData[offset])
                       << " ";
            }
            stream << std::endl;
            lg2::debug("{MSG}", "MSG", stream.str());
        }
        return true;
    }
    catch (const std::runtime_error& e)
    {
        lg2::error("Exception: {WHAT}\n{MSG}", "WHAT", e.what(), "MSG",
                   stream.str());
        dataPack->respSize = 0;
        return false;
    }
}

MCTPEndPointBase::MCTPEndPointBase(
    struct EPContext* epContext, const std::uint8_t net, const mctp_eid_t eid) :
    _epContext(epContext),
    _Net(net), _EId(eid), _MTU(68), _mctpTransBindingIntf(nullptr),
    _instanceId(0), _DHTimer(epContext->io), _serviceRunning(false)
{}

MCTPEndPointBase::~MCTPEndPointBase()
{
    lg2::debug("Destruct MCTPEndPoint at Net {NET} EId {EID}", "NET",
               this->getNet(), "EID", this->getEId());
    _serviceRunning = false;
    std::lock_guard<std::mutex> guard(_MCTPDriverHandleMutex);
    _DHTimer.cancel();

    // Delete the driver handles first: a handle may still have a request in
    // flight on another thread (for example SPDM), and its destructor waits
    // for it. That request uses the binding interface, so the binding must
    // outlive every handle.
    for (auto it = _mctpDriverHandles.begin(); it != _mctpDriverHandles.end();
         ++it)
    {
        MCTPDriverHandle* handler = (MCTPDriverHandle*)it->second;
        lg2::debug("Delete MCTPDriverHandle from {NAME}.", "NAME", it->first);
        delete handler;
    }
    _mctpDriverHandles.clear(); // May not necessary

    if (_mctpTransBindingIntf != nullptr)
    {
        lg2::debug("Delete _mctpTransBindingIntf");
        delete _mctpTransBindingIntf;
        _mctpTransBindingIntf = nullptr;
    }
    lg2::debug("Destruct MCTPEndPoint successfully.");
}

bool MCTPEndPointBase::doSendReceive(MCTPPacketWrap* dataPack) const
{
    if (dataPack == nullptr)
        return false;

    MCTPTransportBindingIntf* bindingIntf = this->getMCTPTransportBindingIntf();
    if (bindingIntf != nullptr)
    {
        struct MCTPAddrInfo destAddr;
        destAddr.net = this->getNet();
        destAddr.eid = this->getEId();
        return bindingIntf->doSendReceive(this->getSocket(), destAddr,
                                          dataPack);
    }
    return false;
}

struct EPContext* MCTPEndPointBase::getEPContext()
{
    return _epContext;
}

void MCTPEndPointBase::dumpMsgTypes()
{
    std::stringstream stream;
    stream << "Net " << (std::uint16_t)this->getNet() << " EID "
           << (std::uint16_t)this->getEId() << " supported MCTP Msg Types: ";
    for (std::uint8_t msgType : _msgTypes)
    {
        stream << std::setfill('0');
        stream << "0x" << std::setw(2) << std::hex << (std::uint16_t)msgType
               << ", ";
    }
    stream << std::endl;
    lg2::info("{MSG}", "MSG", stream.str());
}

void MCTPEndPointBase::dumpPciVdmMsgTypes()
{
    std::stringstream stream;
    stream << "Net " << (std::uint16_t)this->getNet() << " EID "
           << (std::uint16_t)this->getEId() << " supported PCI VDM Msg Types: ";
    if (_PciVdmMsgTypes.size() == 0)
    {
        stream << "None." << std::endl;
    }
    else
    {
        stream << std::endl;
        for (struct PciVdmMsgTypeId msgType : _PciVdmMsgTypes)
        {
            stream << std::setfill('0');
            stream << "    Vendor ID: 0x" << std::setw(4) << std::hex
                   << msgType.PciVendorId;
            stream << ", ExtID: 0x" << std::setw(4) << std::hex
                   << msgType.VendorIdExt << std::endl;
        }
    }
    lg2::info("{MSG}", "MSG", stream.str());
}

void MCTPEndPointBase::dumpIanaVdmMsgTypes()
{
    std::stringstream stream;
    stream << "Net " << (std::uint16_t)this->getNet() << " EID "
           << (std::uint16_t)this->getEId()
           << " supported IANA VDM Msg Types: ";
    if (_IanaVdmMsgTypes.size() == 0)
    {
        stream << "None." << std::endl;
    }
    else
    {
        stream << std::endl;
        for (struct IanaVdmMsgTypeId msgType : _IanaVdmMsgTypes)
        {
            stream << std::setfill('0');
            stream << "    IANA: 0x" << std::setw(8) << std::hex
                   << msgType.Iana;
            stream << ", Ext IANA: 0x" << std::setw(4) << std::hex
                   << msgType.IanaExt << std::endl;
        }
    }
    lg2::info("{MSG}", "MSG", stream.str());
}

bool MCTPEndPointBase::getMessageSupport()
{
    lg2::debug("Net {NET} EId {EID} MCTPEndPointBase::getMessageSupport()",
               "NET", this->getNet(), "EID", this->getEId());
    MCTPPacket<struct mctp_ctrl_generic_cmd> dataPack(
        false, MCTP_MSG_TYPE_CONTROL, this->getInstanceId());
    struct mctp_ctrl_generic_cmd* req = dataPack.getReqData();
    if (req == nullptr)
    {
        std::cerr << "Allocate memory failed." << std::endl;
        return false;
    }
    req->subCmc = MCTP_CTRL_CMD_SET_GET_MSG_TYPE;

    if (!this->doSendReceive(&dataPack))
        return false;

    if (dataPack.respSize <= 0x04)
        return false;

    if ((dataPack.respData[1] != MCTP_CTRL_CMD_SET_GET_MSG_TYPE) ||
        (dataPack.respData[2] != 0x00))
        return false;

    const std::uint8_t OffsetMsgTypeCount = 3;
    // Do not read past the response when the count is larger than the data.
    const ssize_t msgCount =
        std::min<ssize_t>(dataPack.respData[OffsetMsgTypeCount],
                          dataPack.respSize - OffsetMsgTypeCount - 1);
    // Replace, not append: this may run again on a retry.
    _msgTypes.clear();
    for (ssize_t offset = 1; offset <= msgCount; offset++)
    {
        _msgTypes.push_back(dataPack.respData[OffsetMsgTypeCount + offset]);
    }
    return true;
}

bool MCTPEndPointBase::hasMessageTypes() const
{
    return _msgTypesValid;
}

bool MCTPEndPointBase::retryMessageSupportIfDue()
{
    if (_msgTypesValid)
        return false;

    const auto now = std::chrono::steady_clock::now();
    if (now < _msgTypeRetryAt)
        return false;

    _msgTypeRetries++;
    if (!this->getMessageSupport())
    {
        // Back off: 10, 20, 40, then every 60 seconds.
        const std::uint32_t shift = std::min<std::uint32_t>(_msgTypeRetries, 4);
        const auto delay =
            std::min(std::chrono::seconds(5 << shift), std::chrono::seconds(60));
        _msgTypeRetryAt = now + delay;
        lg2::debug("Net {NET} EId {EID}: Get Message Type Support retry {COUNT} "
                   "failed, next in {SECONDS} s",
                   "NET", this->getNet(), "EID", this->getEId(), "COUNT",
                   _msgTypeRetries, "SECONDS",
                   static_cast<long>(delay.count()));
        return false;
    }

    _msgTypesValid = true;
    this->getVendorDefinedMessageSupport();
    lg2::info("Net {NET} EId {EID}: message types available after {COUNT} "
              "retries",
              "NET", this->getNet(), "EID", this->getEId(), "COUNT",
              _msgTypeRetries);
    this->dumpMsgTypes();
    this->dumpPciVdmMsgTypes();
    this->dumpIanaVdmMsgTypes();
    return true;
}

bool MCTPEndPointBase::getVendorDefinedMessageSupport()
{
    lg2::debug(
        "Net {NET} EId {EID} MCTPEndPointBase::getVendorDefinedMessageSupport()",
        "NET", this->getNet(), "EID", this->getEId());
    std::uint8_t vendorIDSetSelector = 0x00;
    // Replace, not append: this may run again on a retry.
    _PciVdmMsgTypes.clear();
    _IanaVdmMsgTypes.clear();

    while (vendorIDSetSelector != 0xFF)
    {
        MCTPPacket<struct mctp_ctrl_handle_cmd> dataPack(
            false, MCTP_MSG_TYPE_CONTROL, this->getInstanceId());
        struct mctp_ctrl_handle_cmd* req = dataPack.getReqData();
        if (req == nullptr)
        {
            std::cerr << "Allocate memory failed." << std::endl;
            return false;
        }
        req->subCmc = MCTP_CTRL_CMD_SET_GET_VDM_TYPE;
        req->handle = vendorIDSetSelector;

        if (!this->doSendReceive(&dataPack))
            return false;

        if (dataPack.respSize <= 0x04)
            return false;

        if ((dataPack.respData[1] != MCTP_CTRL_CMD_SET_GET_VDM_TYPE) ||
            (dataPack.respData[2] != 0x00))
            return false;

        const std::uint8_t OffsetVendorIDSetSelector = 3;
        vendorIDSetSelector = dataPack.respData[OffsetVendorIDSetSelector];
        const std::uint8_t OffsetVendorIDFormat = 4;
        const std::uint8_t vendorIDFormat =
            dataPack.respData[OffsetVendorIDFormat];

        switch (vendorIDFormat)
        {
            case 0x00:
            {
                struct PciVdmMsgTypeId typeId;
                typeId.PciVendorId =
                    (dataPack.respData[OffsetVendorIDFormat + 1] << 8) +
                    dataPack.respData[OffsetVendorIDFormat + 2];
                typeId.VendorIdExt =
                    (dataPack.respData[OffsetVendorIDFormat + 3] << 8) +
                    dataPack.respData[OffsetVendorIDFormat + 4];
                _PciVdmMsgTypes.push_back(typeId);
                break;
            }
            case 0x01:
            {
                struct IanaVdmMsgTypeId typeId;
                typeId.Iana =
                    (dataPack.respData[OffsetVendorIDFormat + 1] << 24) +
                    (dataPack.respData[OffsetVendorIDFormat + 2] << 16) +
                    (dataPack.respData[OffsetVendorIDFormat + 3] << 8) +
                    dataPack.respData[OffsetVendorIDFormat + 4];
                typeId.IanaExt =
                    (dataPack.respData[OffsetVendorIDFormat + 5] << 8) +
                    dataPack.respData[OffsetVendorIDFormat + 6];
                _IanaVdmMsgTypes.push_back(typeId);
                break;
            }
            default:
                return false;
        }
    }
    return true;
}

int MCTPEndPointBase::getSocket() const
{
    if (_epContext == nullptr)
        return -1;
    return _epContext->socketDesc;
}

std::uint8_t MCTPEndPointBase::getNet() const
{
    return _Net;
}

std::uint8_t MCTPEndPointBase::getEId() const
{
    return _EId;
}

std::uint16_t MCTPEndPointBase::getMTU() const
{
    return _MTU;
}

std::vector<struct PciVdmMsgTypeId> MCTPEndPointBase::getPciVdmMsgTypes() const
{
    return _PciVdmMsgTypes;
}

void MCTPEndPointBase::runDriverTask(boost::asio::steady_timer& timer)
{
    lg2::debug("Net {NET} EId {EID} MCTPEndPointBase::runDriverTask", "NET",
               this->getNet(), "EID", this->getEId());
    std::lock_guard<std::mutex> guard(_MCTPDriverHandleMutex);
    for (auto it = _mctpDriverHandles.begin(); it != _mctpDriverHandles.end();
         ++it)
    {
        MCTPDriverHandle* handler = (MCTPDriverHandle*)it->second;
        lg2::debug("Net {NET} EId {EID} Task: {TASK}", "NET", this->getNet(),
                   "EID", this->getEId(), "TASK", it->first);
        handler->runTask();
    }
    // To avoid timer rearm again after previous time consuming access.
    if (this->isServiceRunning())
    {
        timer.expires_after(std::chrono::seconds(5));
        timer.async_wait([&](const boost::system::error_code& error) {
            if (error != boost::asio::error::operation_aborted)
            {
                this->runDriverTask(timer);
            }
        });
    }
}

bool MCTPEndPointBase::startService()
{
    lg2::info("Net {NET} EId {EID} MCTPEndPointBase::startService()", "NET",
              this->getNet(), "EID", this->getEId());
    _serviceRunning = true;
    runDriverTask(_DHTimer);
    return startServiceImp();
}

bool MCTPEndPointBase::stopService()
{
    lg2::info("Net {NET} EId {EID} MCTPEndPointBase::stopService()", "NET",
              this->getNet(), "EID", this->getEId());
    _serviceRunning = false;
    _DHTimer.cancel();
    return stopServiceImp();
}

bool MCTPEndPointBase::isServiceRunning()
{
    return _serviceRunning;
}

bool MCTPEndPointBase::installDriverHandle(const MCTPDriverHandle* handle)
{
    if (handle == nullptr)
        return false;

    const std::string driverUUID = handle->getDriverUUID();
    if (_mctpDriverHandles.find(driverUUID) == _mctpDriverHandles.end())
    {
        _mctpDriverHandles.insert(
            std::pair<std::string, const MCTPDriverHandle*>(driverUUID,
                                                            handle));
        return true;
    }
    else
    {
        return false;
    }
}

bool MCTPEndPointBase::setMCTPTransportBindingIntf(
    MCTPTransportBindingIntf* mctpTransBindingIntf)
{
    if (_mctpTransBindingIntf != nullptr)
        return false;
    _mctpTransBindingIntf = mctpTransBindingIntf;
    _mctpTransBindingIntf->bindMCTPEndPoint(this);

    // Collect data...
    _msgTypesValid = this->getMessageSupport();
    this->getVendorDefinedMessageSupport();
    if (!_msgTypesValid)
    {
        // Typical right after discovery, or for a bus owner before its
        // route exists. Endpoints are retried by their bridge.
        lg2::info("Net {NET} EId {EID}: Get Message Type Support failed; "
                  "drivers bind once a retry succeeds",
                  "NET", this->getNet(), "EID", this->getEId());
        _msgTypeRetryAt = std::chrono::steady_clock::now() +
                          std::chrono::seconds(5);
    }

    this->dumpMsgTypes();
    this->dumpPciVdmMsgTypes();
    this->dumpIanaVdmMsgTypes();
    return true;
}

MCTPTransportBindingIntf* MCTPEndPointBase::getMCTPTransportBindingIntf() const
{
    return _mctpTransBindingIntf;
}

std::uint8_t MCTPEndPointBase::getInstanceId()
{
    _iid_mtx.lock();
    if (_instanceId >= 0x1F)
        _instanceId = 0;
    else
        _instanceId++;
    _iid_mtx.unlock();
    return _instanceId;
}

bool MCTPEndPointBase::isMessageTypeSupported(const std::uint8_t typeId) const
{
    return std::find(_msgTypes.begin(), _msgTypes.end(), typeId) !=
           _msgTypes.end();
}

bool MCTPEndPointBase::isVDMTypeSupported(
    const struct PciVdmMsgTypeId typeId) const
{
    return std::find(_PciVdmMsgTypes.begin(), _PciVdmMsgTypes.end(), typeId) !=
           _PciVdmMsgTypes.end();
}

bool MCTPEndPointBase::isVDMTypeSupported(
    const struct IanaVdmMsgTypeId typeId) const
{
    return std::find(_IanaVdmMsgTypes.begin(), _IanaVdmMsgTypes.end(),
                     typeId) != _IanaVdmMsgTypes.end();
}

MCTPTransportBindingIntf::MCTPTransportBindingIntf(
    enum MCTPTransportBindingType bindingType) :
    _bindingType(bindingType),
    _ep(nullptr)
{}

enum MCTPTransportBindingType MCTPTransportBindingIntf::getBindingType() const
{
    return _bindingType;
}

bool MCTPTransportBindingIntf::bindMCTPEndPoint(MCTPEndPointBase* ep)
{
    if (_ep != nullptr || ep == nullptr)
        return false;
    _ep = ep;
    return true;
}

const MCTPEndPointBase* MCTPTransportBindingIntf::getMCTPEndPoint()
{
    return _ep;
}

MCTPPCIeVDMBindingIntf::MCTPPCIeVDMBindingIntf(
    const struct PCIePhyAddr phyAddr) :
    _phyAddr(phyAddr),
    MCTPTransportBindingIntf(MCTPTransportBindingType::PCIE_VDM)
{}

bool MCTPPCIeVDMBindingIntf::doSendReceive(
    int socket, const struct MCTPAddrInfo destAddr, MCTPPacketWrap* dataPack)
{
    // Invliad request buffer
    if (dataPack == nullptr || dataPack->reqData == nullptr)
        return false;
    // Invalid request length
    if (dataPack->reqSize == 0)
        return false;

    return MCTPSocketUtils::doSendReceive(socket, destAddr, dataPack);
}

struct lladdrBDF MCTPPCIeVDMBindingIntf::getlladdrBDF()
{
    struct lladdrBDF lladdr = {0};
    lladdr.bus = _phyAddr.Bus;
    lladdr.devfunc = (_phyAddr.Dev << 3) + _phyAddr.Func;
    return lladdr;
}

}; // namespace com::mitac_computing::mctp
