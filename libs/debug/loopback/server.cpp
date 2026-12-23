#include "debug/loopback/server.hpp"

#include <array>
#include <chrono>
#include <memory>

#include "platform.inc"

namespace lichii::debug::loopback {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct Socket {
    Handle fd;
    ~Socket() {
        if (fd != kInvalid) {
            Close(fd);
        }
    }
};

bool Wait(Handle socket, short event, std::stop_token stop, Clock::time_point deadline) {
    pollfd entry{socket, event, 0};
    while (!stop.stop_requested() && Clock::now() < deadline) {
        if (const auto result = Poll(entry, 50); result != 0) {
            return result > 0 && (entry.revents & event) != 0;
        }
    }
    return false;
}

void Serve(Handle client, std::stop_token stop, const Server::Handler& handle) {
    constexpr size_t kMaxRequest = 4096;
    std::string pending;
    while (!stop.stop_requested()) {
        auto deadline = Clock::now() + 3s;
        while (!pending.contains('\n')) {
            if (pending.size() >= kMaxRequest || !Wait(client, POLLIN, stop, deadline)) {
                return;
            }
            std::array<char, 1024> chunk;
            const auto count = recv(client, chunk.data(), chunk.size(), 0);
            if (count <= 0) {
                return;
            }
            pending.append(chunk.data(), static_cast<size_t>(count));
        }
        const size_t end = pending.find('\n');
        if (end >= kMaxRequest) {
            return;
        }
        const auto reply = handle(stop, std::string_view{pending}.substr(0, end)) + '\n';
        pending.erase(0, end + 1);
        deadline = Clock::now() + 3s;
        for (std::string_view rest{reply}; !rest.empty();) {
            if (!Wait(client, POLLOUT, stop, deadline)) {
                return;
            }
            const auto count = send(client, rest.data(), static_cast<Count>(rest.size()), kSendFlags);
            if (count <= 0) {
                return;
            }
            rest.remove_prefix(static_cast<size_t>(count));
        }
    }
}

struct Listener {
    Runtime runtime;
    Socket socket{runtime.ready ? ::socket(AF_INET, SOCK_STREAM, 0) : kInvalid};

    void Run(std::stop_token stop, const Server::Handler& handle) const {
        while (Wait(socket.fd, POLLIN, stop, Clock::time_point::max())) {
            sockaddr_in peer{};
            Length size = sizeof(peer);
            Socket client{accept(socket.fd, reinterpret_cast<sockaddr*>(&peer), &size)};
            if (client.fd != kInvalid && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
                Configure(client.fd)) {
                Serve(client.fd, stop, handle);
            }
        }
    }
};

} // namespace

std::optional<u16> Server::Listen(u16 port, Handler handle) {
    if (worker_.joinable()) {
        return {};
    }
    auto listener = std::make_unique<Listener>();
    const auto socket = listener->socket.fd;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    auto* endpoint = reinterpret_cast<sockaddr*>(&address);
    Length size = sizeof(address);
    if (socket == kInvalid || !Configure(socket) || bind(socket, endpoint, size) != 0 ||
        listen(socket, 4) != 0 || getsockname(socket, endpoint, &size) != 0 ||
        address.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
        return {};
    }
    worker_ = std::jthread{[listener = std::move(listener), handle = std::move(handle)](
                               std::stop_token stop) { listener->Run(stop, handle); }};
    return ntohs(address.sin_port);
}

} // namespace lichii::debug::loopback
