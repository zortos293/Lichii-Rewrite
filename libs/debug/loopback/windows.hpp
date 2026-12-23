#pragma once

#include <winsock2.h>

namespace lichii::debug::loopback {

struct Runtime {
    WSADATA data{};
    bool ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    ~Runtime() {
        if (ready) {
            WSACleanup();
        }
    }
};

using Handle = SOCKET;
using Length = int;
using Count = int;
constexpr Handle kInvalid = INVALID_SOCKET;
constexpr int kSendFlags = 0;

inline bool Configure(Handle socket) {
    u_long enable = 1;
    return SetHandleInformation(reinterpret_cast<HANDLE>(socket), HANDLE_FLAG_INHERIT, 0) &&
           ioctlsocket(socket, static_cast<long>(FIONBIO), &enable) == 0;
}

inline void Close(Handle socket) {
    closesocket(socket);
}

inline int Poll(pollfd& entry, int timeout) {
    return WSAPoll(&entry, 1, timeout);
}

} // namespace lichii::debug::loopback
