// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "os/svc/kernel.hpp"

#include <numeric>
#include <semaphore>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"

namespace lichii::os::svc {
namespace {

using namespace result::svc;
using result::svc::kInvalidHandle;
using namespace std::chrono_literals;
using Registers = std::array<u64, 8>;
constexpr u64 kData = 0x40000;
constexpr u64 kCode = 0x8000000;
constexpr u64 kReadOnly = kCode + 0x10000;

class Caller {
public:
    explicit Caller(bool a64 = true, u32 capacity = 64) {
        auto space = memory::Arena::Create(32);
        REQUIRE(space);
        arena = space.get();
        REQUIRE(arena->Map(kData, 0x10000, MemoryType::CodeData, MemoryPermission::ReadWrite).Ok());
        REQUIRE(arena->Map(kCode, 0x10000, MemoryType::Code, MemoryPermission::ReadExecute).Ok());
        REQUIRE(arena->Map(kReadOnly, 0x10000, MemoryType::Code, MemoryPermission::Read).Ok());
        auto limits = arena->Limits();
        REQUIRE(limits->SetLimit(LimitableResource::Threads, 2));
        REQUIRE(limits->SetLimit(LimitableResource::Events, 4));
        ProcessInfo info{
            .id = 0x1122334455667788, .name = "test", .is_64bit = a64, .handle_capacity = capacity};
        auto process = MakeRef<Process>(info, std::move(space), limits);
        kernel = std::make_unique<Kernel>(process, std::make_shared<service::ServiceRegistry>(),
                                          ipc::ServiceOptions{.missing = ipc::MissingCommands::Refuse});
        thread = kernel->scheduler.Create(process, {.id = 42, .tls_address = kData + 0x8000}).value();
        handle = process->Handles().Add(thread).value();
        REQUIRE(kernel->scheduler.Start(*thread, [this](GuestThread& self) { Run(self); }).Ok());
    }

    ~Caller() {
        finish_ = true;
        request_.release();
        kernel->scheduler.Stop();
        kernel->scheduler.Join();
        kernel->process->Handles().Clear();
    }

    Registers Call(u32 number, Registers registers = {}) {
        number_ = number;
        registers_ = registers;
        request_.release();
        reply_.acquire();
        REQUIRE(resumed_);
        return registers_;
    }

    void Check(u32 number, Registers registers, Result expected = kSuccess) {
        CAPTURE(number, registers);
        CHECK(Call(number, registers)[0] == expected.raw);
    }

    memory::Arena* arena{};
    std::unique_ptr<Kernel> kernel;
    Ref<GuestThread> thread;
    Handle handle;

private:
    void Run(GuestThread& self) {
        Host host{*kernel, self, {}};
        while (true) {
            request_.acquire();
            if (finish_) {
                return;
            }
            cpu::Registers state{.pc = kCode + 4};
            std::ranges::copy(registers_, state.x.begin());
            state.x[8] = 999;
            resumed_ = host.Svc(state, number_) == cpu::Next::Resume && state.pc == kCode + 4 &&
                       state.x[8] == 999 && kernel->scheduler.Inspect(self).running;
            std::ranges::copy_n(state.x.begin(), 8, registers_.begin());
            reply_.release();
        }
    }

    std::binary_semaphore request_{0}, reply_{0};
    bool finish_ = false;
    bool resumed_ = false;
    u32 number_ = 0;
    Registers registers_{};
};

TEST_CASE("A deferred thunk keeps a racing completion and ignores duplicate or late wakes") {
    Caller caller;
    unsigned calls{};
    std::shared_ptr<ThunkWait> wait;
    caller.kernel->thunks = {kCode, 8, 0x4e56, [&](cpu::Registers&) -> Thunks::Outcome {
                                 ++calls;
                                 if (calls == 1) {
                                     wait = std::make_shared<ThunkWait>(kNoDeadline, 42);
                                     wait->Complete(7);
                                     wait->Complete(8);
                                 } else {
                                     wait = std::make_shared<ThunkWait>(Clock::now() + 5ms, 42);
                                 }
                                 return wait;
                             }};
    CHECK(caller.Call(0x4e56, {123, 456}) == Registers{7, 456});
    const auto start = Clock::now();
    CHECK(caller.Call(0x4e56, {123, 456}) == Registers{42, 456});
    CHECK(Clock::now() >= start + 5ms);
    wait->Complete(9);
    CHECK(caller.Call(0x4e56)[0] == 42);
    CHECK(calls == 3);
}

TEST_CASE("Both generated SVC tables carry split inputs, outputs and named refusals") {
    for (bool a64 : {false, true}) {
        CAPTURE(a64);
        Caller caller{a64};
        auto result = caller.Call(0x24, {0, kCurrentProcess.value});
        CHECK(result[0] == 0);
        CHECK(result[1] == (a64 ? 0x1122334455667788ULL : 0x55667788));
        if (!a64) {
            CHECK(result[2] == 0x11223344);
        }
        caller.Check(0x29, {0, 4, kCurrentProcess.value, 1}, kInvalidEnumValue);
        caller.Check(0x0f, {kCurrentThread.value, 0, a64 ? 0x100000001ULL : 1, 1}, kInvalidCoreId);
        caller.Check(0x0f, {kCurrentThread.value, 1, 2});
        CHECK(caller.Call(0x10)[0] == 1);
        caller.Check(0x0d, {kCurrentThread.value, 36});
        CHECK(caller.Call(0x0c, {0, kCurrentThread.value})[1] == 36);
        caller.Check(0x0f, {kCurrentThread.value, 0xfffffffe, 0});
        CHECK(caller.Call(0x10)[0] == 0);
        caller.Check(0x18, {0, 0, 0, 0}, kTimedOut);
        caller.Check(0x19, {caller.handle.value});
        caller.Check(0x18, {0, 0, 0, a64 ? 1ULL << 32 : 1}, kCancelled);
        caller.Check(0x33, {}, kNotImplemented);
        caller.Check(0x1234, {}, kNotImplemented);
    }
    const auto missing = UnimplementedCalls();
    for (const auto* name : {"svc::GetThreadContext3", "svc::[0x1234]"}) {
        const auto found = std::ranges::find(missing, name, &UnimplementedCall::name);
        REQUIRE(found != missing.end());
        CHECK(found->count >= 2);
    }
}

TEST_CASE("Process information uses the arena accounting and the live thread limit") {
    Caller caller;
    const auto info = [&](InfoType type) {
        auto result = caller.Call(0x29, {0, static_cast<u32>(type), kCurrentProcess.value});
        REQUIRE(result[0] == 0);
        return result[1];
    };
    const auto usage = caller.arena->Accounting();
    CHECK(info(InfoType::TotalMemorySize) == usage.total);
    CHECK(info(InfoType::UsedMemorySize) == usage.used);
    CHECK(info(InfoType::FreeThreadCount) == 1);
    CHECK(info(InfoType::StackRegionAddress) == caller.arena->Regions().stack.address);
    CHECK(info(InfoType::StackRegionSize) == caller.arena->Regions().stack.size);
    const auto limits = caller.Call(0x29, {0, 9});
    REQUIRE(limits[0] == 0);
    CHECK(caller.Call(0x30, {0, limits[1], 1})[1] == 2);
    CHECK(caller.Call(0x31, {0, limits[1], 1})[1] == 1);
    CHECK(caller.Call(0x37, {0, limits[1], 1})[1] == 1);
    caller.Check(0x30, {0, limits[1], 5}, kInvalidEnumValue);
    caller.Check(0x16, {limits[1]});
    caller.Check(0x30, {0, limits[1], 1}, kInvalidHandle);
    caller.Check(0x29, {0, 11, 0, 4}, kInvalidCombination);
}

TEST_CASE("Amberlith svc: open two event pairs, waits, cancellation and handle lifetime") {
    Caller caller;
    auto create = [&] {
        auto pair = caller.Call(0x45);
        REQUIRE(pair[0] == 0);
        return pair;
    };
    auto a = create();
    auto b = create();
    auto closed = create();
    caller.Check(0x16, {closed[2]});
    caller.Check(0x16, {closed[1]});
    const auto start = Clock::now();
    caller.Check(0x18, {0, 0, 0, 5'000'000}, kTimedOut);
    CHECK(Clock::now() - start >= 4500us);
    caller.Check(0x18, {}, kTimedOut);
    caller.Check(0x18, {0, kData, 65}, kOutOfRange);
    auto pair = [&](u64 second) {
        REQUIRE(caller.arena->Write(kData, std::array{static_cast<u32>(a[2]), static_cast<u32>(second)}));
    };
    for (const auto bad : {closed[2], b[1], u64{kCurrentThread.value}}) {
        pair(bad);
        caller.Check(0x18, {0, kData, 2}, kInvalidHandle);
    }
    pair(b[2]);
    caller.Check(0x11, {b[1]});
    caller.Check(0x11, {a[1]});
    auto both = caller.Call(0x18, {0, kData, 2});
    CHECK(both[0] == 0);
    CHECK(both[1] == 0);
    caller.Check(0x12, {a[1]});
    auto second = caller.Call(0x18, {0, kData, 2});
    CHECK(second[0] == 0);
    CHECK(second[1] == 1);
    caller.Check(0x12, {b[1]});
    caller.Check(0x19, {caller.handle.value});
    caller.Check(0x18, {0, kData, 1}, kTimedOut);
    const auto cancel = Clock::now();
    caller.Check(0x18, {0, kData, 1, 1'000'000'000}, kCancelled);
    CHECK(Clock::now() - cancel < 500ms);
    caller.Check(0x18, {0, kData, 1, 1'000'000}, kTimedOut);
    caller.Check(0x11, {a[1]});
    caller.Check(0x17, {a[2]});
    caller.Check(0x18, {0, kData, 1}, kTimedOut);
    caller.Check(0x17, {a[2]}, kInvalidState);
    caller.Check(0x11, {a[1]});
    caller.Check(0x12, {a[1]});
    caller.Check(0x18, {0, kData, 1}, kTimedOut);
    caller.Check(0x11, {a[2]}, kInvalidHandle);
    caller.Check(0x16, {a[2]});
    caller.Check(0x16, {a[2]}, kInvalidHandle);
    caller.Check(0x16, {kCurrentProcess.value}, kInvalidHandle);
}

TEST_CASE("Amberlith svc: heap, code, read-only data and the two-page stack view") {
    Caller caller;
    constexpr u64 kHeap = 2 << 20;
    constexpr u64 kSize = 0x2000;
    auto heap = caller.Call(1, {0, kHeap});
    REQUIRE(heap[0] == 0);
    const auto source = heap[1];
    CHECK(caller.Call(0x29, {0, 4, kCurrentProcess.value})[1] == source);
    auto query = [&](u64 address, u32 type, u32 attribute, u32 permission) {
        auto result = caller.Call(6, {kData, 9, address});
        CHECK(result[0] == 0);
        CHECK(result[1] == 0);
        CHECK(caller.arena->Read<u64>(kData).value() == address);
        const std::array<u32, 6> expected{type, attribute, permission, 0, 0, 0};
        CHECK(caller.arena->Read<std::array<u32, 6>>(kData + 16).value() == expected);
    };
    query(source, 5, 0, 3);
    query(kCode, 3, 0, 5);
    query(kReadOnly, 3, 0, 1);
    caller.Check(1, {0, kHeap + 0x1000}, kInvalidSize);
    const auto view = caller.arena->Regions().stack.End() - kSize;
    std::array<u32, kSize / 4> words;
    std::iota(words.begin(), words.end(), 0x51000000U);
    REQUIRE(caller.arena->Write(source, words));
    caller.Check(4, {view, source, kSize});
    query(source, 5, 1, 0);
    query(view, 11, 0, 3);
    REQUIRE(caller.arena->Read<decltype(words)>(view).value() == words);
    std::iota(words.begin(), words.end(), 0x7e000000U);
    REQUIRE(caller.arena->Write(view, words));
    caller.Check(5, {view, source, kSize});
    CHECK(caller.arena->Read<decltype(words)>(source).value() == words);
    query(source, 5, 0, 3);
}

TEST_CASE("Transfer memory validates every page before changing permissions") {
    Caller caller;
    auto& process = caller.thread->Owner();
    constexpr auto kTransfers = LimitableResource::TransferMemories;
    REQUIRE(process.Limits().SetLimit(kTransfers, 1));
    constexpr u64 kPage = memory::kPage;
    const auto reject = [&](u64 address, u64 size, u32 permission, Result expected) {
        CAPTURE(address, size, permission);
        const auto result = caller.Call(0x15, {0, address, size, permission});
        CHECK(result[0] == expected.raw);
        CHECK(result[1] == 0);
        CHECK(process.Limits().Current(kTransfers) == 0);
        CHECK(process.Handles().Count() == 1);
    };
    reject(kData + 1, 0, 2, kInvalidAddress);
    reject(kData, 0, 2, kInvalidSize);
    reject(kData, kPage + 1, 0, kInvalidSize);
    reject(0 - kPage, kPage, 0, kInvalidCurrentMemory);
    reject(caller.arena->Size(), kPage, 0, kInvalidCurrentMemory);
    for (u32 invalid : {2u, 4u, 5u, 0x10000000u, 0xffffffffu}) {
        reject(kData, kPage, invalid, kInvalidNewMemoryPermission);
    }
    reject(kCode, kPage, 0, kInvalidCurrentMemory);
    reject(kData + 0xf000, 2 * kPage, 0, kInvalidCurrentMemory);
    caller.Check(2, {kData + kPage, kPage, 1});
    reject(kData, 2 * kPage, 0, kInvalidCurrentMemory);
    CHECK(caller.arena->Query(kData + kPage).permission == MemoryPermission::Read);
    caller.Check(2, {kData + kPage, kPage, 3});
    caller.Check(3, {kData + kPage, kPage, memory::kUncached, memory::kUncached});
    reject(kData, 2 * kPage, 0, kInvalidCurrentMemory);
    CHECK(caller.arena->Query(kData + kPage).attribute == memory::kUncached);
    caller.Check(3, {kData + kPage, kPage, memory::kUncached, 0});
    memory::Pins pins{*caller.arena};
    REQUIRE(pins.Access(kData + kPage, 1, MemoryPermission::Read));
    reject(kData, 2 * kPage, 0, kBusy);
    CHECK(caller.arena->Query(kData).size == 0x10000);
    CHECK(caller.arena->Write(kData, 42u));
}

TEST_CASE("Transfer locks and resource usage follow the last reference, not the original handle") {
    constexpr auto kTransfers = LimitableResource::TransferMemories;
    constexpr auto kPage = memory::kPage;
    for (auto permission : {MemoryPermission::None, MemoryPermission::Read, MemoryPermission::ReadWrite}) {
        CAPTURE(permission);
        Caller caller;
        auto& process = caller.thread->Owner();
        auto& memory = *caller.arena;
        REQUIRE(process.Limits().SetLimit(kTransfers, 2));
        REQUIRE(memory.Write(kData, 42u));
        const auto result = caller.Call(0x15, {0, kData, kPage, std::to_underlying(permission)});
        REQUIRE(result[0] == 0);
        const Handle handle{static_cast<u32>(result[1])};
        auto copy = process.Handles().Find<TransferMemory>(handle);
        REQUIRE(copy);
        CHECK(&copy->Owner() == &process);
        CHECK(copy->Address() == kData);
        CHECK(copy->Size() == kPage);
        CHECK(copy->OwnerPermission() == permission);
        CHECK(memory.Query(kData).type == MemoryType::CodeData);
        CHECK(memory.Query(kData).permission == permission);
        CHECK(memory.Query(kData).attribute == memory::kLocked);
        CHECK(memory.Read<u32>(kData).has_value() == (permission != MemoryPermission::None));
        CHECK(memory.Write(kData, 43u) == (permission == MemoryPermission::ReadWrite));
        caller.Check(0x15, {0, kData, kPage, 3}, kInvalidCurrentMemory);
        caller.Check(0x16, {handle.value});
        CHECK(process.Limits().Current(kTransfers) == 1);
        caller.Check(2, {kData, kPage, 3}, kInvalidCurrentMemory);
        caller.Check(3, {kData, kPage, memory::kUncached, memory::kUncached}, kInvalidCurrentMemory);
        CHECK(memory.Unmap(kData, kPage) == kInvalidCurrentMemory);
        const auto next = caller.Call(0x15, {0, kData + kPage, kPage, std::to_underlying(permission)});
        REQUIRE(next[0] == 0);
        caller.Check(0x15, {0, kData + 2 * kPage, kPage, 0}, kLimitReached);
        CHECK(process.Limits().Current(kTransfers) == 2);
        copy = nullptr;
        CHECK(process.Limits().Current(kTransfers) == 1);
        CHECK(memory.Query(kData).attribute == 0);
        CHECK(memory.Read<u32>(kData) == (permission == MemoryPermission::ReadWrite ? 43u : 42u));
        CHECK(memory.Write(kData, 44u));
        CHECK(memory.Query(kData + kPage).attribute == memory::kLocked);
        caller.Check(0x16, {next[1]});
        CHECK(process.Limits().Current(kTransfers) == 0);
        CHECK(memory.Query(kData).size == 0x10000);
    }
}

TEST_CASE("Failed transfer handle insertion restores the source and returns the reservation") {
    Caller caller{true, 1};
    auto& limits = caller.thread->Owner().Limits();
    REQUIRE(limits.SetLimit(LimitableResource::TransferMemories, 1));
    REQUIRE(caller.arena->Write(kData, 42u));
    caller.Check(0x15, {0, kData, 0x1000, 0}, kOutOfHandles);
    CHECK(limits.Current(LimitableResource::TransferMemories) == 0);
    CHECK(caller.arena->Query(kData).size == 0x10000);
    CHECK(caller.arena->Query(kData).attribute == 0);
    CHECK(caller.arena->Read<u32>(kData) == 42u);
    CHECK(caller.arena->Write(kData, 43u));
}

TEST_CASE("Failed allocation and pointer validation leave no handles or writes") {
    Caller caller{true, 2};
    caller.Check(0x45, {}, kOutOfHandles);
    CHECK(caller.kernel->process->Handles().Count() == 1);
    CHECK(caller.kernel->process->Limits().Current(LimitableResource::Events) == 0);
    caller.Check(6, {kReadOnly, 0, kData}, kInvalidPointer);
    caller.Check(0x18, {0, kCode - 1, 1}, kInvalidPointer);
    caller.Check(0x1f, {0, kData - 1}, kInvalidPointer);
    REQUIRE(caller.arena->Write(kData, "abcdefghijkl"));
    caller.Check(0x1f, {0, kData}, kOutOfRange);
    REQUIRE(caller.arena->Write(kData, "absent"));
    caller.Check(0x1f, {0, kData}, kNotFound);
    caller.Check(0x21, {42}, kInvalidHandle);
    caller.Check(0x13, {caller.handle.value, kCode, 0x1000, 1}, kInvalidHandle);
    caller.Check(0x34, {kData, 2, 0, 0}, kInvalidState);
    caller.Check(0x35, {kData + 1, 0}, kInvalidAddress);
}

TEST_CASE("Both event endpoints and retained readers share one reservation") {
    Caller caller;
    auto& limits = caller.kernel->process->Limits();
    constexpr auto kEvents = LimitableResource::Events;
    REQUIRE(limits.SetLimit(kEvents, 1));
    auto first = caller.Call(0x45);
    REQUIRE(first[0] == 0);
    auto reader = caller.thread->Find<Event>(Handle{static_cast<u32>(first[2])});
    REQUIRE(reader);
    CHECK(limits.Current(kEvents) == 1);
    caller.Check(0x45, {}, kLimitReached);
    caller.Check(0x16, {first[2]});
    caller.Check(0x11, {first[1]});
    CHECK(reader->IsSignaled());
    caller.Check(0x16, {first[1]});
    CHECK(limits.Current(kEvents) == 1);
    reader = nullptr;
    CHECK(limits.Current(kEvents) == 0);
    auto second = caller.Call(0x45);
    REQUIRE(second[0] == 0);
    caller.Check(0x16, {second[1]});
    CHECK(limits.Current(kEvents) == 1);
    caller.Check(0x16, {second[2]});
    CHECK(limits.Current(kEvents) == 0);
    CHECK(limits.Peak(kEvents) == 1);
}

} // namespace
} // namespace lichii::os::svc
