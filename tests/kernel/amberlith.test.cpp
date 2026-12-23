// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "os/kernel/sched/fixture.test.hpp"
#include "os/kernel/sync/sync.hpp"

namespace lichii::os::test {
namespace {

struct Run {
    std::atomic<bool> flag{false}, seen{false}, spinning{false};
    World world;
    Synchronization sync{world.process};
    Scheduler& scheduler = world.scheduler;

    ~Run() {
        flag = true;
        scheduler.Stop();
        scheduler.Join();
    }
    void Spin() {
        auto spinner = world.New(45, 1, 2);
        REQUIRE(scheduler
                    .Start(*spinner,
                           [&](GuestThread& self) {
                               spinning = true;
                               const auto end = Clock::now() + 3s;
                               while (!flag && Clock::now() < end) {
                                   if (self.PollRequested() && !scheduler.Poll(self)) {
                                       return;
                                   }
                               }
                               seen = flag.load();
                           })
                    .Ok());
        REQUIRE(Until([&] { return spinning.load(); }));
    }
};

TEST_CASE("Amberlith sched prerequisite: start cores and priorities") {
    World world;
    for (const auto [core, priority] : {std::pair{0, 50}, {1, 43}, {2, 40}}) {
        auto guest = world.New(priority, core, 1u << core);
        std::atomic<bool> correct{false};
        REQUIRE(world.scheduler
                    .Start(*guest,
                           [&](GuestThread& self) {
                               correct = self.Priority() == priority &&
                                         world.scheduler.Inspect(self).core == static_cast<unsigned>(core);
                           })
                    .Ok());
        REQUIRE(Until([&] { return guest->IsSignaled(); }));
        CHECK(correct);
    }
}

void Inheritance(bool chain, bool check_restore) {
    constexpr u64 kFirst = 0x400;
    constexpr u64 kSecond = 0x404;
    std::atomic<bool> sleeping{false}, wake{false}, restored_after_flag{false};
    std::atomic<i32> during{-1}, after{-1}, end_priority{-1};
    Run run;
    auto& scheduler = run.scheduler;
    auto owner = run.world.New(46, 1, 2);
    auto end = run.world.New(50, 1, 2);
    auto waiter = run.world.New(44, 1, 2);
    const auto first = run.world.Add(owner);
    const auto second = run.world.Add(end);
    const auto last = run.world.Add(waiter);
    REQUIRE(run.world.process->Memory().Write(kFirst, first.value | Synchronization::kWaiters));
    auto sleep = [&](GuestThread& self) {
        scheduler.Release(self);
        sleeping = true;
        Until([&] { return wake.load(); });
        scheduler.Acquire(self);
    };
    if (chain) {
        REQUIRE(run.world.process->Memory().Write(kSecond, second.value | Synchronization::kWaiters));
        REQUIRE(scheduler
                    .Start(*end,
                           [&](GuestThread& self) {
                               sleep(self);
                               end_priority = self.Priority();
                               if (run.sync.Unlock(kSecond).Ok()) {
                                   scheduler.Poll(self, SafePoint::SvcExit);
                               }
                           })
                    .Ok());
        REQUIRE(Until([&] { return sleeping.load(); }));
    }
    REQUIRE(scheduler
                .Start(*owner,
                       [&](GuestThread& self) {
                           if (chain) {
                               if (!run.sync.Lock(self, second, kSecond, first).Ok()) {
                                   return;
                               }
                               scheduler.Acquire(self);
                           } else {
                               sleep(self);
                           }
                           during = self.Priority();
                           if (run.sync.Unlock(kFirst).Ok() && scheduler.Poll(self, SafePoint::SvcExit)) {
                               restored_after_flag = run.seen.load();
                               after = self.Priority();
                           }
                       })
                .Ok());
    REQUIRE(Until([&] { return chain ? run.sync.Waiting(WaitKind::Mutex, kSecond) == 1 : sleeping.load(); }));
    run.Spin();
    REQUIRE(scheduler
                .Start(*waiter,
                       [&](GuestThread& self) {
                           if (run.sync.Lock(self, first, kFirst, last).Ok()) {
                               scheduler.Acquire(self);
                               run.flag = true;
                           }
                       })
                .Ok());
    REQUIRE(Until([&] { return run.sync.Waiting(WaitKind::Mutex, kFirst) == 1; }));
    wake = true;
    REQUIRE(Until([&] { return run.seen.load(); }));
    scheduler.Join();
    CHECK(during == 44);
    if (chain) {
        CHECK(end_priority == 44);
    }
    if (check_restore) {
        CHECK(restored_after_flag);
        CHECK(after == 46);
    }
}

TEST_CASE("Amberlith sched 1: inheritance while another thread spins") {
    Inheritance(false, false);
}

TEST_CASE("Amberlith sched 2: inheritance reaches the end of a chain") {
    Inheritance(true, false);
}

TEST_CASE("Amberlith sched 3: a readied thread preempts a spinner at a branch poll") {
    Run run;
    run.Spin();
    auto guest = run.world.New(43, 1, 2);
    REQUIRE(run.scheduler
                .Start(*guest,
                       [&](GuestThread& self) {
                           run.scheduler.Release(self);
                           std::this_thread::sleep_for(10ms);
                           run.scheduler.Acquire(self);
                           run.flag = true;
                       })
                .Ok());
    REQUIRE(Until([&] { return run.seen.load(); }));
}

TEST_CASE("Amberlith sched 4: the owner runs at its base priority after handoff") {
    Inheritance(false, true);
}

TEST_CASE("Amberlith sched 5: a thread behind a spinner migrates to an idle core") {
    std::atomic<unsigned> moved{1};
    Run run;
    run.Spin();
    auto guest = run.world.New(46, 1, 7);
    REQUIRE(run.scheduler
                .Start(*guest,
                       [&](GuestThread& self) {
                           moved = run.scheduler.Inspect(self).core;
                           run.flag = true;
                       })
                .Ok());
    REQUIRE(Until([&] { return run.seen.load(); }));
    CHECK((moved == 0 || moved == 2));
}

TEST_CASE("Amberlith sched 6: nonmigrating yield keeps its core and the lower priority thread waits") {
    std::array<unsigned, 6> readings{};
    std::atomic<bool> leave{false}, ready{false}, yielded{false}, ran{false}, too_early{false};
    World world;
    auto& scheduler = world.scheduler;
    auto main = world.New();
    auto guest = world.New(44, 1, 3);
    auto other = world.New(50, 1, 2);
    REQUIRE(scheduler.Start(*main, [&](auto&) { Until([&] { return leave.load(); }); }).Ok());
    REQUIRE(scheduler
                .Start(*guest,
                       [&](GuestThread& self) {
                           Until([&] { return ready.load(); });
                           const auto core = [&] { return scheduler.Inspect(self).core; };
                           readings[0] = core();
                           scheduler.Yield(self, YieldType::WithoutCoreMigration);
                           readings[1] = core();
                           yielded = true;
                           leave = true;
                           Until([&] { return self.PollRequested(); });
                           scheduler.Poll(self);
                           readings[2] = core();
                           scheduler.Yield(self, YieldType::WithCoreMigration);
                           readings[3] = core();
                           if (!scheduler.SetAffinity(self, -1, 7).Ok()) {
                               return;
                           }
                           readings[4] = core();
                           scheduler.Yield(self, YieldType::WithCoreMigration);
                           readings[5] = core();
                       })
                .Ok());
    REQUIRE(scheduler
                .Start(*other,
                       [&](auto&) {
                           too_early = !yielded;
                           ran = true;
                       })
                .Ok());
    ready = true;
    scheduler.Join();
    CHECK_FALSE(too_early);
    CHECK(ran);
    CHECK(readings == std::array<unsigned, 6>{1, 1, 0, 0, 0, 0});
}

TEST_CASE("Amberlith sched 7: the new higher priority thread runs before the caller leaves its SVC") {
    std::atomic<bool> ran{false}, before{false};
    World world;
    auto main = world.New();
    auto other = world.New(43);
    REQUIRE(world.scheduler
                .Start(*main,
                       [&](GuestThread& self) {
                           if (world.scheduler.Start(*other, [&](auto&) { ran = true; }).Ok()) {
                               world.scheduler.Poll(self, SafePoint::SvcExit);
                               before = ran.load();
                           }
                       })
                .Ok());
    REQUIRE(Until([&] { return main->IsSignaled(); }));
    CHECK(before);
}

} // namespace
} // namespace lichii::os::test
