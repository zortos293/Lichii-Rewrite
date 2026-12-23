#pragma once

#include <atomic>
#include <functional>

#include "os/ipc/service.hpp"

namespace lichii::os::ipc {

struct UserBuffer {
    u64 address;
    u64 size;
};

class Runtime {
public:
    explicit Runtime(ServiceOptions options) : options_(options) {}

    // One runtime per process. The callback checks the client's last released core. SVC exit acquires
    // a core again. Pins holds all checked mappings until the reply is written.
    template <class Pins>
    Result SendSyncRequest(Thread& client, Handle handle, const std::function<bool()>& another_thread_running,
                           std::optional<UserBuffer> buffer = {}) {
        client.Cores().Release(client);
        Pins pins{client.Owner().Memory()};
        return Send(client, handle, another_thread_running, buffer,
                    [&pins](u64 address, u64 size, MemoryPermission access) {
                        return pins.Access(address, size, access);
                    });
    }

private:
    using Access = std::function<u8*(u64, u64, MemoryPermission)>;

    Result Send(Thread& client, Handle handle, const std::function<bool()>& another_thread_running,
                std::optional<UserBuffer> buffer, const Access& access);
    Result Control(Session& session, Call& call);
    Result Serve(Session& session, Call& call, const Message& message, std::span<u8> reply);

    ServiceOptions options_;
    std::shared_ptr<std::atomic<u32>> domain_count_ = std::make_shared<std::atomic<u32>>(0);
};

} // namespace lichii::os::ipc
