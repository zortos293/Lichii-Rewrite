// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "os/kernel/sched/fixture.test.hpp"
#include "os/kernel/sync/sync.hpp"

namespace lichii::os::test {
namespace {

using Sync = Synchronization;

class Writable final : public KObject {
public:
    Writable() : KObject(ObjectType::WritableEvent) {}
};

TEST_CASE("kernel_wait: validate all handles and bytes before sleeping or reporting a signal") {
    World world;
    auto guest = world.New();
    auto event = MakeRef<Event>();
    auto first = world.Add(event);
    auto second = world.Add(MakeRef<Event>());
    const auto thread = world.Add(guest);
    CHECK(first.value != 0);
    CHECK(second.value != 0);
    CHECK(first != second);
    CHECK(Sync::Wait(*guest, ~u64{}, 0, {}).result == kTimedOut);
    CHECK(Sync::Wait(*guest, ~u64{}, 0, Clock::now() + 1ms).result == kTimedOut);
    CHECK_FALSE(Sync::InspectWait(*guest).waiting);
    Sync::Cancel(*guest);
    CHECK(Sync::Wait(*guest, 0, 0, kNoDeadline).result == kCancelled);
    CHECK(Sync::Wait(*guest, 0x3000, 1, {}).result == kInvalidPointer);
    CHECK(Sync::Wait(*guest, 0x2ffc, 2, {}).result == kInvalidPointer);
    CHECK(Sync::Wait(*guest, 0, 65, {}).result == kOutOfRange);
    event->Signal();
    for (Handle bad : {Handle{0x12345}, kCurrentThread, kCurrentProcess, world.Add(MakeRef<Writable>()),
                       Handle{thread.value + (1u << 15)}}) {
        const std::array handles{first, bad};
        REQUIRE(world.process->Memory().Write(0x400, handles));
        CHECK(Sync::Wait(*guest, 0x400, 2, {}).result == result::svc::kInvalidHandle);
    }
    CHECK(guest->Find<Process>(kCurrentProcess) == world.process);
    CHECK(guest->Find<Thread>(kCurrentThread).Get() == guest.Get());
    CHECK_FALSE(world.process->Handles().Close(kCurrentThread));
    CHECK_FALSE(world.process->Handles().Close(kCurrentProcess));
    CHECK(world.process->Handles().Close(first));
    CHECK_FALSE(world.process->Handles().Close(first));
    CHECK(Sync::Wait(*guest, std::array{first}, {}).result == result::svc::kInvalidHandle);
    CHECK(event->IsSignaled());
    REQUIRE(world.limits->SetLimit(LimitableResource::Events, 2));
    CHECK(world.limits->Reserve(LimitableResource::Events, 2));
    CHECK_FALSE(world.limits->Reserve(LimitableResource::Events, 1));
    world.limits->Release(LimitableResource::Events, 1);
    CHECK(world.limits->Reserve(LimitableResource::Events, 1));
}

TEST_CASE("kernel_wait: lowest signaled index, then zero timeout, then pending cancellation") {
    World world;
    auto guest = world.New();
    auto a = MakeRef<Event>();
    auto b = MakeRef<Event>();
    const std::array handles{world.Add(a), world.Add(b)};
    b->Signal();
    CHECK(Sync::Wait(*guest, handles, kNoDeadline).index == 1);
    a->Signal();
    CHECK(Sync::Wait(*guest, handles, kNoDeadline).index == 0);
    a->Clear();
    b->Clear();
    Sync::Cancel(*guest);
    CHECK(Sync::Wait(*guest, handles, {}).result == kTimedOut);
    CHECK(Sync::Wait(*guest, handles, kNoDeadline).result == kCancelled);
    const auto expired = Sync::Wait(*guest, handles, Clock::now() + 1ms);
    CHECK(expired.result == kTimedOut);
    CHECK(expired.index == -1);
}

TEST_CASE("kernel_wait: close, reset and cancel while handles are registered") {
    WaitResult result{kBusy};
    World world;
    auto guest = world.New();
    auto a = MakeRef<Event>();
    auto b = MakeRef<Event>();
    const std::array handles{world.Add(a), world.Add(b), world.Add(b)};
    REQUIRE(world.scheduler
                .Start(*guest,
                       [&, handles](GuestThread& self) { result = Sync::Wait(self, handles, kNoDeadline); })
                .Ok());
    REQUIRE(Until([&] { return Sync::InspectWait(*guest).waiting; }));
    CHECK_FALSE(world.scheduler.Inspect(*guest).running);
    SECTION("First observed signal survives Clear, duplicate handles use the first slot") {
        REQUIRE(world.process->Handles().Close(handles[1]));
        REQUIRE(world.process->Handles().Close(handles[2]));
        b->Signal();
        b->Clear();
        a->Signal();
        world.scheduler.Join();
        CHECK(result.index == 1);
        CHECK(result.result.Ok());
    }
    SECTION("Cancellation consumes one wake") {
        Sync::Cancel(*guest);
        b->Signal();
        world.scheduler.Join();
        CHECK(result.result == kCancelled);
        CHECK(result.index == -1);
    }
    CHECK_FALSE(Sync::InspectWait(*guest).waiting);
    b->Clear();
    b->Signal();
}

TEST_CASE("kernel_wait and kernel_mutex: join names the first target and observes permanent exit") {
    WaitResult result{kBusy};
    World world;
    auto guest = world.New();
    auto other = world.New();
    std::vector handles{world.Add(other)};
    SECTION("One target") {}
    SECTION("Thread and event") {
        handles.push_back(world.Add(MakeRef<Event>()));
    }
    REQUIRE(world.scheduler
                .Start(*guest,
                       [&, handles](GuestThread& self) { result = Sync::Wait(self, handles, kNoDeadline); })
                .Ok());
    REQUIRE(Until([&] { return Sync::InspectWait(*guest).joining == other->Info().id; }));
    REQUIRE(world.scheduler.Start(*other, [](auto&) {}).Ok());
    world.scheduler.Join();
    CHECK(result.result.Ok());
    CHECK(result.index == 0);
    CHECK(Sync::InspectWait(*guest).joining == 0);
    CHECK(Sync::Wait(*guest, handles, {}).index == 0);
}

TEST_CASE("kernel_wait: process stop interrupts a handle-free indefinite sleep") {
    WaitResult result{kBusy};
    World world;
    auto guest = world.New();
    REQUIRE(
        world.scheduler.Start(*guest, [&](GuestThread& self) { result = Sync::Wait(self, {}, kNoDeadline); })
            .Ok());
    REQUIRE(Until([&] { return Sync::InspectWait(*guest).waiting; }));
    world.scheduler.Stop();
    world.scheduler.Join();
    CHECK(result.result == kCancelled);
    CHECK(result.index == -1);
}

} // namespace
} // namespace lichii::os::test
