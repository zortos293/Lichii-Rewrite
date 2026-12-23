#pragma once

#include <catch2/catch_test_macros.hpp>

#include "os/kernel/kernel.results.hpp"
#include "os/kernel/sched/scheduler.hpp"

namespace lichii::os::test {

using namespace std::chrono_literals;
using namespace result::svc;

inline bool Until(auto predicate) {
    const auto end = Clock::now() + 3s;
    while (!predicate()) {
        if (Clock::now() >= end) {
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

struct Storage {
    alignas(8) std::array<u8, 0x4000> bytes{};
};

class Memory final : private Storage, public AddressSpace {
public:
    Memory() : AddressSpace(bytes.data(), bytes.size()) {}
    MemoryInfo Query(u64) const override { return {}; }
    bool IsAccessible(u64 address, u64 size, MemoryPermission) const override {
        return address + size <= end;
    }
    std::atomic<u64> end{0x3000};
};

struct World {
    Ref<ResourceLimit> limits = MakeRef<ResourceLimit>();
    Ref<Process> process = MakeRef<Process>(ProcessInfo{}, std::make_unique<Memory>(), limits);
    u64 id = 0;
    Scheduler scheduler;

    explicit World(Scheduling options = {}) : scheduler(std::move(options)) {
        REQUIRE(limits->SetLimit(LimitableResource::Threads, 96));
    }
    ~World() {
        scheduler.Stop();
        scheduler.Join();
        process->Handles().Clear();
    }
    Ref<GuestThread> New(i32 priority = 44, i32 core = 0, u64 mask = 1) {
        auto created = scheduler.Create(process, {++id, 0, priority, core, mask});
        REQUIRE(created.has_value());
        return *created;
    }
    Handle Add(Ref<KObject> object) {
        auto handle = process->Handles().Add(std::move(object));
        REQUIRE(handle.has_value());
        return *handle;
    }
};

} // namespace lichii::os::test
