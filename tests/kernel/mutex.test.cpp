// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "os/kernel/sched/fixture.test.hpp"
#include "os/kernel/sync/sync.hpp"

#include <deque>

namespace lichii::os::test {
namespace {

constexpr u64 kMutex = 0x404;
constexpr u64 kOther = 0x408;
constexpr u64 kKey = 0x410;
constexpr u64 kHole = 0x3000;
constexpr u32 kBit = Synchronization::kWaiters;

struct Client {
    Ref<GuestThread> thread;
    Handle handle;
    Result result = kBusy;
    bool Done() const { return thread->IsSignaled(); }
};

struct Queue {
    World world;
    Synchronization sync{world.process};
    Memory& memory = static_cast<Memory&>(world.process->Memory());
    std::deque<Client> clients;

    ~Queue() {
        world.scheduler.Stop();
        world.scheduler.Join();
    }
    Client& New(i32 priority) {
        auto guest = world.New(priority);
        return clients.emplace_back(guest, world.Add(guest));
    }
    void Write(u64 address, u32 value) { REQUIRE(memory.Write(address, value)); }
    u32 Word(u64 address = kMutex) { return memory.Read<u32>(address).value(); }
    void Start(Client& client, WaitKind kind, u64 address, auto call) {
        const auto before = sync.Waiting(kind, address);
        REQUIRE(
            world.scheduler.Start(*client.thread, [&, call](auto& thread) { client.result = call(thread); })
                .Ok());
        REQUIRE(Until([&] { return sync.Waiting(kind, address) == before + 1 || client.Done(); }));
        REQUIRE_FALSE(client.Done());
    }
    void Lock(Client& client, Client& owner, u64 address = kMutex) {
        Write(address, owner.handle.value | kBit);
        Start(client, WaitKind::Mutex, address,
              [&, address](auto& thread) { return sync.Lock(thread, owner.handle, address, client.handle); });
    }
    void Condition(Client& client, u64 key = kKey) {
        Start(client, WaitKind::Condition, key, [&, key](auto& thread) {
            return sync.WaitCondition(thread, kMutex, key, client.handle, kNoDeadline);
        });
    }
    void Address(Client& client, Arbitration type, i64 value, u64 address = kOther) {
        Start(client, WaitKind::Address, address, [=, this](auto& thread) {
            return sync.WaitAddress(thread, address, type, value, kNoDeadline);
        });
    }
    void Woke(Client& client, Result result = kSuccess) {
        REQUIRE(Until([&] { return client.Done(); }));
        CHECK(client.result == result);
    }
};

TEST_CASE("kernel_mutex: donation follows a chain and returns to the changed base") {
    Queue q;
    auto& a = q.New(46);
    auto& b = q.New(44);
    auto& d = q.New(50);
    q.Lock(a, d, kOther);
    CHECK(d.thread->Priority() == 46);
    q.Lock(b, a);
    CHECK(a.thread->Priority() == 44);
    CHECK(d.thread->Priority() == 44);
    CHECK(q.sync.SetPriority(*a.thread, 49).Ok());
    CHECK(a.thread->Priority() == 44);
    CHECK(q.sync.SetPriority(*b.thread, -1) == kInvalidPriority);
    CHECK(q.sync.Unlock(kOther).Ok());
    q.Woke(a);
    CHECK(d.thread->Priority() == 50);
    CHECK(q.sync.Unlock(kMutex).Ok());
    q.Woke(b);
    CHECK(a.thread->Priority() == 49);
    CHECK(q.Word() == b.handle.value);
}

TEST_CASE("kernel_mutex: best waiter gets the lock ahead of a direct word handoff") {
    Queue q;
    auto& a = q.New(46);
    auto& b = q.New(44);
    auto& e = q.New(40);
    q.Lock(b, a);
    q.Lock(e, a);
    CHECK(a.thread->Priority() == 40);
    CHECK_FALSE(q.sync.UnlockTo(kMutex, {0x777}).value());
    q.Woke(e);
    CHECK_FALSE(b.Done());
    CHECK(q.Word() == (e.handle.value | kBit));
    CHECK(a.thread->Priority() == 46);
    CHECK(q.sync.SetPriority(*e.thread, 48).Ok());
    CHECK(e.thread->Priority() == 44);
    CHECK(q.sync.Unlock(kMutex).Ok());
    q.Woke(b);
    CHECK(q.Word() == b.handle.value);
    CHECK(q.sync.UnlockTo(kMutex, {0x777}).value());
    CHECK(q.Word() == (0x777 | kBit));
    CHECK_FALSE(q.sync.UnlockTo(kMutex, {}).value());
    CHECK(q.Word() == 0);
}

TEST_CASE("kernel_mutex: a condition signal reacquires the mutex, donating until handoff") {
    Queue q;
    auto& a = q.New(46);
    auto& b = q.New(44);
    q.Lock(b, a);
    q.Condition(a);
    q.Woke(b);
    CHECK(q.Word(kKey) == 1);
    CHECK(q.Word() == b.handle.value);
    REQUIRE(q.sync.SetPriority(*a.thread, 42).Ok());
    q.sync.SignalCondition(kKey + 1, 1);
    CHECK(q.Word(kKey) == 0);
    CHECK(q.Word() == (b.handle.value | kBit));
    CHECK(b.thread->Priority() == 42);
    CHECK_FALSE(a.Done());
    CHECK(q.sync.Unlock(kMutex).Ok());
    q.Woke(a);
    CHECK(q.Word() == a.handle.value);
    CHECK(b.thread->Priority() == 44);
}

TEST_CASE("kernel_mutex: timeout after a condition signal removes the inherited priority") {
    Queue q;
    auto& a = q.New(46);
    auto& b = q.New(44);
    q.Start(b, WaitKind::Condition, kKey, [&](auto& thread) {
        return q.sync.WaitCondition(thread, kMutex, kKey, b.handle, Clock::now() + 250ms);
    });
    q.Write(kMutex, a.handle.value);
    q.sync.SignalCondition(kKey, 1);
    CHECK(a.thread->Priority() == 44);
    q.Woke(b, kTimedOut);
    CHECK(a.thread->Priority() == 46);
    CHECK(q.sync.Waiting(WaitKind::Mutex, kMutex) == 0);
    CHECK(q.sync.Unlock(kMutex).Ok());
    CHECK(q.Word() == 0);
}

TEST_CASE("kernel_mutex: shutdown unwinds circular donations without recursion") {
    Queue q;
    auto& a = q.New(46);
    auto& b = q.New(44);
    q.Lock(a, b);
    q.Lock(b, a, kOther);
    CHECK(a.thread->Priority() == 44);
    REQUIRE(q.sync.SetPriority(*b.thread, 50).Ok());
    CHECK(a.thread->Priority() == 46);
    CHECK(b.thread->Priority() == 46);
    q.world.scheduler.Stop();
    q.Woke(a, kCancelled);
    q.Woke(b, kCancelled);
    CHECK(b.thread->Priority() == 50);
}

TEST_CASE("kernel_mutex: signaled waiters pass only equal late arrivals") {
    for (const auto [late, priority, signal_first] :
         {std::tuple{true, 46, true}, {false, 46, false}, {true, 44, false}}) {
        Queue q;
        auto& w = q.New(46);
        auto& x = q.New(46);
        auto& dl = q.New(priority);
        q.Condition(w);
        if (late) {
            auto& s = q.New(46);
            q.Lock(x, s);
            REQUIRE(q.sync.Unlock(kMutex).Ok());
            q.Woke(x);
            CHECK(q.Word() == x.handle.value);
        }
        q.Lock(dl, x);
        q.sync.SignalCondition(kKey, 1);
        CHECK(q.sync.Waiting(WaitKind::Mutex, kMutex) == 2);
        REQUIRE(q.sync.Unlock(kMutex).Ok());
        auto& first = signal_first ? w : dl;
        auto& second = signal_first ? dl : w;
        q.Woke(first);
        CHECK(q.Word() == (first.handle.value | kBit));
        CHECK_FALSE(second.Done());
        CHECK(q.sync.Unlock(kMutex).Ok());
        q.Woke(second);
        CHECK(q.Word() == second.handle.value);
    }
}

TEST_CASE("kernel_mutex: changed word, invalid owner and failed condition reacquisition") {
    Queue q;
    auto& a = q.New(46);
    auto& b = q.New(44);
    q.Write(kMutex, a.handle.value);
    CHECK(q.sync.Lock(*b.thread, a.handle, kMutex, b.handle).Ok());
    for (const auto bad : {kCurrentThread, Handle{0x999}}) {
        q.Write(kMutex, bad.value | kBit);
        CHECK(q.sync.Lock(*b.thread, bad, kMutex, b.handle) == result::svc::kInvalidHandle);
    }
    CHECK(q.sync.Lock(*b.thread, a.handle, kMutex + 2, b.handle) == kInvalidAddress);
    q.Condition(b);
    q.Write(kMutex, 0x999);
    q.sync.SignalCondition(kKey, 1);
    q.Woke(b, kInvalidState);
    CHECK(q.sync.Waiting(WaitKind::Mutex, kMutex) == 0);
}

TEST_CASE("kernel_mutex: SignalAndModifyByWaitingCountIfEqual") {
    for (const auto [waiters, count, expected] :
         {std::tuple{0, 1, 6u}, {2, 1, 5u}, {2, 2, 4u}, {2, 3, 4u}, {2, -1, 3u}, {0, -1, 6u}}) {
        Queue q;
        auto& a = q.New(46);
        auto& b = q.New(44);
        q.Write(kOther, 5);
        if (waiters) {
            q.Address(a, Arbitration::LessThan, 6);
            q.Address(b, Arbitration::LessThan, 6);
        }
        CHECK(q.sync.SignalAddress(kOther, Signal::ModifyByWaitingCountIfEqual, 5, count).Ok());
        CHECK(q.Word(kOther) == expected);
        if (waiters) {
            q.Woke(b);
            if (count == 1) {
                CHECK_FALSE(a.Done());
                REQUIRE(q.sync.SignalAddress(kOther, Signal::Wake, 0, 0).Ok());
            }
            q.Woke(a);
        }
    }
    Queue q;
    auto& a = q.New(46);
    q.Write(kOther, 7);
    q.Address(a, Arbitration::Equal, 7);
    CHECK(q.sync.SignalAddress(kOther, Signal::ModifyByWaitingCountIfEqual, 5, 1) == kInvalidState);
    CHECK_FALSE(a.Done());
    CHECK(q.Word(kOther) == 7);
}

TEST_CASE("kernel_mutex: WaitIfEqual64 tests all bits and shares signal ordering with word waits") {
    Queue q;
    constexpr i64 kValue = 0x100000005LL;
    auto& a = q.New(46);
    auto& b = q.New(44);
    REQUIRE(q.memory.Write(kOther, kValue));
    const auto wait = [&](u64 address, Arbitration type, i64 value) {
        return q.sync.WaitAddress(*a.thread, address, type, value, {});
    };
    CHECK(wait(kOther, Arbitration::Equal64, 5) == kInvalidState);
    CHECK(wait(kOther, Arbitration::Equal64, kValue) == kTimedOut);
    CHECK(wait(kOther + 4, Arbitration::Equal64, kValue) == kInvalidAddress);
    CHECK(wait(kOther + 4, Arbitration::Equal, 1) == kTimedOut);
    CHECK(wait(0x3ffc, Arbitration::Equal64, 0) == kInvalidCurrentMemory);
    CHECK(wait(kOther, Arbitration{4}, 0) == kInvalidEnumValue);
    CHECK(wait(kOther + 2, Arbitration{4}, 0) == kInvalidAddress);
    q.Address(a, Arbitration::Equal64, kValue);
    q.Address(b, Arbitration::Equal64, kValue);
    REQUIRE(q.sync.SignalAddress(kOther, Signal::Wake, 0, 1).Ok());
    q.Woke(b);
    CHECK_FALSE(a.Done());
    REQUIRE(q.sync.SignalAddress(kOther, Signal::IncrementIfEqual, 5, 1).Ok());
    q.Woke(a);
    CHECK(q.Word(kOther) == 6);
    CHECK(q.Word(kOther + 4) == 1);
    CHECK(wait(kOther, Arbitration::DecrementIfLessThan, 7) == kTimedOut);
    CHECK(q.Word(kOther) == 5);
    CHECK(wait(kOther, Arbitration::DecrementIfLessThan, 5) == kInvalidState);
    CHECK(q.Word(kOther) == 5);
}

TEST_CASE("kernel_mutex: unmapping between wait and wake never leaves a stale pointer") {
    Queue q;
    auto& a = q.New(46);
    auto& b = q.New(44);
    q.memory.end = 0x4000;
    q.Write(kHole, 0x55);
    q.memory.end = kHole;
    CHECK(q.sync.Lock(*b.thread, a.handle, kHole, b.handle) == kInvalidCurrentMemory);
    CHECK(q.sync.Lock(*b.thread, a.handle, kHole + 2, b.handle) == kInvalidAddress);
    CHECK(q.sync.Unlock(kHole) == kInvalidCurrentMemory);
    CHECK(q.sync.WaitCondition(*b.thread, kHole, kKey, b.handle, {}) == kInvalidCurrentMemory);
    CHECK(q.Word(kKey) == 1);
    CHECK(q.sync.WaitAddress(*b.thread, kHole, Arbitration::Equal, 0x55, {}) == kInvalidCurrentMemory);
    CHECK(q.sync.WaitAddress(*b.thread, kHole, Arbitration::Equal64, 0x55, {}) == kInvalidCurrentMemory);
    CHECK(q.sync.SignalAddress(kHole, Signal::Wake, 0, 1).Ok());
    CHECK(q.sync.SignalAddress(kHole, Signal::IncrementIfEqual, 0x55, 1) == kInvalidCurrentMemory);
    SECTION("The condition mark is best effort") {
        q.Condition(b, kHole);
        q.sync.SignalCondition(kHole, 1);
        q.Woke(b);
        q.memory.end = 0x4000;
        CHECK(q.Word(kHole) == 0x55);
    }
    SECTION("A lost mutex fails reacquisition") {
        q.Condition(b);
        q.memory.end = kMutex;
        q.sync.SignalCondition(kKey, 1);
        q.Woke(b, kInvalidCurrentMemory);
    }
    SECTION("The next owner is woken even when writing the handoff fails") {
        q.memory.end = 0x4000;
        q.Lock(b, a, kHole);
        q.memory.end = kHole;
        CHECK(q.sync.Unlock(kHole) == kInvalidCurrentMemory);
        q.Woke(b);
        CHECK(a.thread->Priority() == 46);
    }
}

} // namespace
} // namespace lichii::os::test
