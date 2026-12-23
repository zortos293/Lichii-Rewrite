#pragma once

#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace lichii::debug::loopback {

struct Runtime {
    bool ready = true;
};

using Handle = int;
using Length = socklen_t;
using Count = size_t;
constexpr Handle kInvalid = -1;
constexpr int kSendFlags = MSG_NOSIGNAL;

inline bool Configure(Handle socket) {
    return fcntl(socket, F_SETFD, FD_CLOEXEC) == 0 && fcntl(socket, F_SETFL, O_NONBLOCK) == 0;
}

inline void Close(Handle socket) {
    close(socket);
}

inline int Poll(pollfd& entry, int timeout) {
    const auto result = poll(&entry, 1, timeout);
    return result < 0 && errno == EINTR ? 0 : result;
}

} // namespace lichii::debug::loopback
