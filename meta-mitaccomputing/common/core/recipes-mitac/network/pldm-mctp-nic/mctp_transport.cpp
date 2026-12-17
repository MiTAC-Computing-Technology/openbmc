// SPDX-License-Identifier: Apache-2.0
#include "mctp_transport.hpp"

#include <linux/mctp.h>

#include <cerrno>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace pldm::nic
{
namespace
{
class FileDescriptor
{
  public:
    explicit FileDescriptor(int value) : value(value) {}
    ~FileDescriptor()
    {
        if (value >= 0)
        {
            close(value);
        }
    }
    operator int() const
    {
        return value;
    }

  private:
    int value;
};

[[noreturn]] void systemError(const char* operation)
{
    throw TransportError(std::string(operation) + ": " + std::strerror(errno));
}
} // namespace

MctpTransport::MctpTransport(uint32_t network, uint8_t eid,
                             uint8_t messageType) :
    network(network), eid(eid), messageType(messageType)
{}

std::vector<uint8_t> MctpTransport::transact(std::span<const uint8_t> request,
                                             std::chrono::milliseconds timeout)
{
    std::lock_guard lock(transactionMutex);
    FileDescriptor socketFd(socket(AF_MCTP, SOCK_DGRAM, 0));
    if (socketFd < 0)
    {
        systemError("AF_MCTP socket");
    }

    sockaddr_mctp destination{};
    destination.smctp_family = AF_MCTP;
    destination.smctp_network = network;
    destination.smctp_addr.s_addr = eid;
    destination.smctp_type = messageType;
    destination.smctp_tag = MCTP_TAG_OWNER;

    const ssize_t sent =
        sendto(socketFd, request.data(), request.size(), 0,
               reinterpret_cast<sockaddr*>(&destination), sizeof(destination));
    if (sent < 0)
    {
        systemError("MCTP sendto");
    }
    if (static_cast<size_t>(sent) != request.size())
    {
        throw TransportError("partial MCTP datagram send");
    }

    pollfd descriptor{socketFd, POLLIN, 0};
    int ready;
    do
    {
        ready = poll(&descriptor, 1, static_cast<int>(timeout.count()));
    } while (ready < 0 && errno == EINTR);
    if (ready == 0)
    {
        throw TransportError("MCTP response timeout");
    }
    if (ready < 0)
    {
        systemError("MCTP poll");
    }

    sockaddr_mctp source{};
    socklen_t sourceLength = sizeof(source);
    const ssize_t responseLength =
        recvfrom(socketFd, nullptr, 0, MSG_PEEK | MSG_TRUNC,
                 reinterpret_cast<sockaddr*>(&source), &sourceLength);
    if (responseLength < 0)
    {
        systemError("MCTP response length");
    }
    if (responseLength == 0)
    {
        throw TransportError("empty MCTP response");
    }

    std::vector<uint8_t> response(static_cast<size_t>(responseLength));
    sourceLength = sizeof(source);
    const ssize_t received =
        recvfrom(socketFd, response.data(), response.size(), MSG_TRUNC,
                 reinterpret_cast<sockaddr*>(&source), &sourceLength);
    if (received < 0)
    {
        systemError("MCTP recvfrom");
    }
    if (received != responseLength)
    {
        throw TransportError("inconsistent MCTP datagram length");
    }
    if (source.smctp_family != AF_MCTP || source.smctp_network != network ||
        source.smctp_addr.s_addr != eid || source.smctp_type != messageType)
    {
        throw TransportError("MCTP response source mismatch");
    }
    return response;
}

} // namespace pldm::nic
