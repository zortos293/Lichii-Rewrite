// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "os/kernel/sched/fixture.test.hpp"

#include <algorithm>
#include <deque>
#include <print>

namespace lichii::os::test {
namespace {

struct Actor {
    Ref<GuestThread> guest;
    std::atomic<bool> entered{false};
    std::atomic<bool> done{false};
    std::atomic<bool> poll{false};
    std::atomic<int> yielded{0};
    std::atomic<int> request{0};
    std::atomic<int> steps{0};
    std::thread::id host;
};

struct Cores {
    std::deque<Actor> actors;
    World world;
    Scheduler& scheduler = world.scheduler;

    explicit Cores(Scheduling options = {}) : world(std::move(options)) {}
    ~Cores() {
        for (auto& actor : actors) {
            actor.done = true;
        }
    }
    Actor& Start(i32 priority = 44, i32 core = 0, u64 mask = 1) {
        auto& actor = actors.emplace_back();
        actor.guest = world.New(priority, core, mask);
        REQUIRE(scheduler
                    .Start(*actor.guest,
                           [this, &actor](GuestThread& thread) {
                               actor.host = std::this_thread::get_id();
                               actor.entered = true;
                               while (!actor.done) {
                                   ++actor.steps;
                                   if (const auto request = actor.request.exchange(0)) {
                                       scheduler.Yield(thread, static_cast<YieldType>(1 - request));
                                       ++actor.yielded;
                                   }
                                   if (actor.poll && thread.PollRequested() && !scheduler.Poll(thread)) {
                                       return;
                                   }
                                   std::this_thread::yield();
                               }
                           })
                    .Ok());
        return actor;
    }
    bool On(Actor& actor, unsigned core) {
        return Until([&] {
            const auto state = scheduler.Inspect(*actor.guest);
            return state.running && state.core == core && actor.entered.load();
        });
    }
    bool Queued(Actor& actor) {
        return Until([&] { return scheduler.Inspect(*actor.guest).queued; });
    }
};

TEST_CASE("kernel_cores: priority, mask, preemption and idle-core handoff") {
    Cores cores;
    auto& a = cores.Start(45);
    REQUIRE(cores.On(a, 0));
    SECTION("A less urgent thread can take an idle core at once") {
        auto& b = cores.Start(46, 0, 3);
        CHECK(cores.On(b, 1));
        CHECK_FALSE(a.guest->PollRequested());
    }
    SECTION("A pinned thread waits despite an idle core") {
        auto& b = cores.Start(46);
        CHECK(cores.Queued(b));
        CHECK_FALSE(b.entered);
        CHECK_FALSE(a.guest->PollRequested());
        a.done = true;
        CHECK(cores.On(b, 0));
    }
    SECTION("The better waiter preempts instead of moving") {
        auto& busy = cores.Start(44, 1, 2);
        auto& b = cores.Start(43, 0, 3);
        REQUIRE(cores.On(busy, 1));
        CHECK(cores.Queued(b));
        CHECK(a.guest->PollRequested());
        busy.done = true;
        REQUIRE(Until([&] { return busy.guest->IsSignaled(); }));
        CHECK(cores.Queued(b));
        a.poll = true;
        CHECK(cores.On(b, 0));
        CHECK(cores.Queued(a));
        b.done = true;
        CHECK(cores.On(a, 0));
        CHECK_FALSE(a.guest->PollRequested());
    }
    SECTION("An idle core steals from another queue and clears its old holder's poll") {
        auto& busy = cores.Start(44, 1, 2);
        auto& b = cores.Start(46, 0, 3);
        REQUIRE(cores.Queued(b));
        busy.done = true;
        CHECK(cores.On(b, 1));
        CHECK_FALSE(a.guest->PollRequested());
    }
    SECTION("Priority then FIFO order, not the host start order") {
        auto& last = cores.Start(47);
        auto& first = cores.Start(46);
        auto& second = cores.Start(46);
        a.done = true;
        REQUIRE(cores.On(first, 0));
        CHECK_FALSE(second.entered);
        first.done = true;
        REQUIRE(cores.On(second, 0));
        CHECK_FALSE(last.entered);
        second.done = true;
        CHECK(cores.On(last, 0));
    }
    SECTION("A changed mask is applied on a poll") {
        CHECK(cores.scheduler.SetAffinity(*a.guest, 1, 1) == kInvalidCombination);
        CHECK(cores.scheduler.SetAffinity(*a.guest, -1, 8) == kInvalidCoreId);
        CHECK(cores.scheduler.SetAffinity(*a.guest, 2, 4).Ok());
        CHECK(a.guest->PollRequested());
        a.poll = true;
        CHECK(cores.On(a, 2));
    }
}

TEST_CASE("kernel_cores: all three yields respect priority and affinity") {
    Cores cores;
    auto& a = cores.Start(44, 0, 3);
    REQUIRE(cores.On(a, 0));
    SECTION("Yield zero leaves a less urgent waiter queued; minus one moves") {
        auto& w = cores.Start(50);
        REQUIRE(cores.Queued(w));
        a.request = 1;
        REQUIRE(Until([&] { return a.yielded == 1; }));
        CHECK(cores.On(a, 0));
        CHECK_FALSE(w.entered);
        a.request = 2;
        REQUIRE(cores.On(a, 1));
        CHECK(cores.On(w, 0));
    }
    SECTION("Yield zero gives the core to an equal and lines up on that core") {
        auto& w = cores.Start(44);
        a.request = 1;
        REQUIRE(cores.On(w, 0));
        CHECK(cores.Queued(a));
        CHECK(a.yielded == 0);
        w.done = true;
        CHECK(cores.On(a, 0));
    }
    SECTION("A migrating yield takes a matching waiter but not one of lower priority") {
        auto& c = cores.Start(44, 2, 4);
        REQUIRE(cores.On(c, 2));
        auto& lesser = cores.Start(45, 2, 5);
        a.request = 2;
        REQUIRE(Until([&] { return a.yielded == 1; }));
        CHECK(cores.Queued(lesser));
        auto& equal = cores.Start(44, 2, 5);
        a.request = 1;
        REQUIRE(Until([&] { return a.yielded == 2; }));
        CHECK(cores.Queued(equal));
        a.request = 3;
        CHECK(cores.On(equal, 0));
        CHECK(cores.On(a, 1));
        c.done = true;
        CHECK(cores.On(lesser, 2));
    }
}

TEST_CASE("kernel_cores: six simultaneous cores and disjoint host shares") {
    std::mutex mutex;
    std::vector<std::vector<unsigned>> shares;
    Scheduling options{.platform = Platform::Switch2, .core_mask = 63};
    options.host_cpus = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    options.bind = [&](auto cpus) {
        const std::scoped_lock lock{mutex};
        shares.emplace_back(cpus.begin(), cpus.end());
    };
    Cores cores{options};
    for (unsigned i = 0; i < 6; ++i) {
        auto& actor = cores.Start(44, static_cast<i32>(i), 1u << i);
        REQUIRE(cores.On(actor, i));
        CHECK(shares.at(i) == std::vector<unsigned>{i, i + 6});
        for (unsigned j = 0; j < i; ++j) {
            CHECK(actor.host != cores.actors.at(j).host);
        }
    }
}

TEST_CASE("kernel_cores: host CPU shares follow the allowed cores and the host's CPU list") {
    for (const auto mask : {7u, 6u}) {
        std::vector<unsigned> observed;
        Scheduling options{.core_mask = mask};
        options.host_cpus = {2, 3, 4, 5, 6, 7, 8, 9};
        options.bind = [&](auto cpus) { observed.assign(cpus.begin(), cpus.end()); };
        Cores cores{options};
        auto& actor = cores.Start(44, 2, 4);
        REQUIRE(cores.On(actor, 2));
        CHECK(observed == (mask == 7 ? std::vector<unsigned>{4, 7} : std::vector<unsigned>{3, 5, 7, 9}));
    }
    std::atomic<unsigned> bindings{0};
    Scheduling options;
    options.host_cpus = {0, 1};
    options.bind = [&](auto) { ++bindings; };
    Cores cores{options};
    auto& actor = cores.Start();
    REQUIRE(cores.On(actor, 0));
    CHECK(bindings == 0);
}

TEST_CASE("kernel_cores: affinity is applied by the selected worker only when it changes cores") {
    std::vector<std::vector<unsigned>> shares;
    std::mutex mutex;
    std::atomic<bool> initial{false}, preempt{false}, higher_running{false}, finish{false};
    Scheduling options;
    options.host_cpus = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const auto caller = std::this_thread::get_id();
    options.bind = [&](auto cpus) {
        const std::scoped_lock lock{mutex};
        if (std::this_thread::get_id() != caller) {
            shares.emplace_back(cpus.begin(), cpus.end());
        }
    };
    World world{options};
    auto& scheduler = world.scheduler;
    auto a = world.New(45, 0, 3);
    auto b = world.New(43);
    auto start = scheduler.Start(*a, [&](auto& self) {
        scheduler.Release(self);
        scheduler.Acquire(self);
        initial = true;
        Until([&] { return preempt.load(); });
        scheduler.Poll(self);
        Until([&] { return finish.load(); });
    });
    REQUIRE(start.Ok());
    REQUIRE(Until([&] { return initial.load(); }));
    REQUIRE(scheduler
                .Start(*b,
                       [&](auto&) {
                           higher_running = true;
                           Until([&] { return finish.load(); });
                       })
                .Ok());
    CHECK(scheduler.Inspect(*b).queued);
    CHECK(a->PollRequested());
    preempt = true;
    REQUIRE(Until([&] { return higher_running && scheduler.Inspect(*a).core == 1; }));
    finish = true;
    scheduler.Join();
    CHECK(shares.size() == 3);
    CHECK(std::ranges::count(shares, std::vector<unsigned>{0, 3, 6, 9}) == 2);
    CHECK(std::ranges::count(shares, std::vector<unsigned>{1, 4, 7, 10}) == 1);
}

TEST_CASE("kernel_cores: host ordering is explicit and pause waits for a safe point") {
    for (const auto platform : {Platform::Switch, Platform::Switch2}) {
        for (const auto mode : {CoreMode::Automatic, CoreMode::Host, CoreMode::Ordered}) {
            Scheduler scheduler{{.platform = platform, .mode = mode}};
            CHECK(scheduler.Ordered() == (mode == CoreMode::Ordered ||
                                          (mode == CoreMode::Automatic && platform == Platform::Switch)));
        }
    }
    for (const auto mode : {CoreMode::Ordered, CoreMode::Host}) {
        Cores cores{{.mode = mode}};
        auto& a = cores.Start();
        auto& b = cores.Start();
        REQUIRE(cores.On(a, 0));
        if (mode == CoreMode::Host) {
            REQUIRE(cores.On(b, 0));
        } else {
            REQUIRE(cores.Queued(b));
        }
        CHECK_FALSE(cores.scheduler.Pause(Clock::now() + 1ms));
        CHECK_FALSE(a.guest->PollRequested());
        a.poll = true;
        b.poll = true;
        REQUIRE(cores.scheduler.Pause(Clock::now() + 3s));
        const int steps = a.steps + b.steps;
        std::this_thread::sleep_for(2ms);
        CHECK(a.steps + b.steps == steps);
        CHECK(cores.Queued(a));
        CHECK(cores.Queued(b));
        cores.scheduler.Resume();
        CHECK(Until([&] { return a.steps + b.steps > steps; }));
    }
}

TEST_CASE("kernel_cores: resource accounting includes unstarted threads, excludes exited handles") {
    World world;
    auto& scheduler = world.scheduler;
    CHECK(scheduler.Create(world.process, {.priority = 64}).error() == kInvalidPriority);
    CHECK(scheduler.Create(world.process, {.affinity_mask = 0}).error() == kInvalidCoreId);
    std::vector<Ref<GuestThread>> guests;
    for (int i = 0; i < 96; ++i) {
        guests.push_back(world.New());
    }
    CHECK(world.limits->Current(LimitableResource::Threads) == 96);
    CHECK(scheduler.Create(world.process, {}).error() == kLimitReached);
    auto& first = *guests.front();
    const Handle handle = world.Add(guests.front());
    CHECK(scheduler.Start(first, [](auto&) {}).Ok());
    CHECK(scheduler.Start(first, [](auto&) {}) == kInvalidState);
    REQUIRE(Until([&] { return first.IsSignaled(); }));
    CHECK(first.Find<Thread>(handle).Get() == &first);
    CHECK(world.limits->Current(LimitableResource::Threads) == 95);
    guests.push_back(world.New());
    CHECK(world.limits->SetLimit(LimitableResource::Threads, 97));
    guests.push_back(world.New());
    CHECK(world.limits->Current(LimitableResource::Threads) == 97);
    guests.clear();
    CHECK(world.limits->Current(LimitableResource::Threads) == 0);
}

TEST_CASE("kernel_cores: rejected host launch leaves the guest unstarted") {
    World world{{.stack_bytes = 0}};
    auto guest = world.New();
    CHECK(world.scheduler.Start(*guest, [](auto&) {}) == kOutOfResource);
    CHECK_FALSE(world.scheduler.Inspect(*guest).running);
    CHECK_FALSE(guest->IsSignaled());
}

TEST_CASE("kernel_cores: blocking lends a core once and reply timing sees only another owner") {
    std::atomic<bool> enter{false}, blocked{false}, finish{false};
    std::mutex lock;
    Result woke = kBusy;
    World world;
    auto& scheduler = world.scheduler;
    auto a = world.New();
    auto b = world.New();
    REQUIRE(scheduler
                .Start(*a,
                       [&](auto& self) {
                           if (!Until([&] { return enter.load(); })) {
                               return;
                           }
                           std::unique_lock guard{lock};
                           blocked = true;
                           woke = scheduler.Block(self, guard, Clock::now() + 5s);
                           guard.unlock();
                           scheduler.Release(self);
                           scheduler.Acquire(self);
                       })
                .Ok());
    REQUIRE(scheduler.Start(*b, [&](auto&) { Until([&] { return finish.load(); }); }).Ok());
    CHECK_FALSE(scheduler.AnotherThreadRunning(*a));
    CHECK(scheduler.Inspect(*a).running);
    CHECK(scheduler.Inspect(*b).queued);
    enter = true;
    REQUIRE(Until([&] { return blocked && scheduler.AnotherThreadRunning(*a); }));
    {
        const std::scoped_lock guard{lock};
        scheduler.Wake(*a, kSuccess);
    }
    REQUIRE(Until([&] { return scheduler.Inspect(*a).queued; }));
    CHECK(scheduler.Inspect(*b).running);
    finish = true;
    scheduler.Join();
    CHECK(woke.Ok());
    CHECK_FALSE(scheduler.AnotherThreadRunning(*a));
}

TEST_CASE("kernel_cores: interrupt deferral ends at an SVC or when the TLS count falls") {
    for (bool svc : {false, true}) {
        std::atomic<bool> start{false}, deferred{false}, proceed{false}, returned{false}, taken{false};
        World world;
        auto& scheduler = world.scheduler;
        auto& memory = world.process->Memory();
        auto a = scheduler.Create(world.process, {1, 0x1000, 45, 0, 1}).value();
        auto b = world.New(43);
        const Handle handle = world.Add(a);
        REQUIRE(a->WriteTlsHandle(handle).Ok());
        CHECK(memory.Read<u32>(0x1110) == handle.value);
        REQUIRE(memory.Write(0x1100, u16{3}));
        REQUIRE(scheduler
                    .Start(*a,
                           [&](GuestThread& self) {
                               Until([&] { return start.load(); });
                               deferred = scheduler.Poll(self) && scheduler.Inspect(self).running &&
                                          self.PollRequested();
                               Until([&] { return proceed.load(); });
                               returned =
                                   scheduler.Poll(self, svc ? SafePoint::SvcExit : SafePoint::Branch) &&
                                   taken;
                           })
                    .Ok());
        REQUIRE(scheduler.Start(*b, [&](auto&) { taken = true; }).Ok());
        CHECK(scheduler.Inspect(*b).queued);
        CHECK(a->PollRequested());
        start = true;
        REQUIRE(Until([&] { return deferred.load(); }));
        CHECK(memory.Read<u16>(0x1102) == 1);
        CHECK_FALSE(taken);
        if (!svc) {
            REQUIRE(memory.Write(0x1100, u16{0}));
        }
        proceed = true;
        scheduler.Join();
        CHECK(returned);
        CHECK_FALSE(a->PollRequested());
        CHECK(a->ClearInterrupt().Ok());
        CHECK(memory.Read<u16>(0x1102) == 0);
        CHECK(memory.Read<u16>(0x1100) == (svc ? 3 : 0));
    }
}

TEST_CASE("kernel_cores: a TLS disable count cannot defer a mandatory affinity change") {
    std::atomic<bool> poll{false}, taken{false};
    std::atomic<unsigned> resumed{6};
    World world;
    auto& scheduler = world.scheduler;
    auto& memory = world.process->Memory();
    auto holder = scheduler.Create(world.process, {2, 0x1000, 45, 0, 1}).value();
    auto waiter = world.New(43);
    REQUIRE(memory.Write(0x1100, u16{3}));
    const auto start = scheduler.Start(*holder, [&](GuestThread& self) {
        if (Until([&] { return poll.load(); }) && scheduler.Poll(self)) {
            resumed = scheduler.Inspect(self).core;
        }
    });
    REQUIRE(start.Ok());
    REQUIRE(scheduler.Start(*waiter, [&](auto&) { taken = true; }).Ok());
    REQUIRE(scheduler.Inspect(*waiter).queued);
    REQUIRE(scheduler.SetAffinity(*holder, 1, 2).Ok());
    poll = true;
    scheduler.Join();
    CHECK(resumed == 1);
    CHECK(taken);
    CHECK(memory.Read<u16>(0x1102) == 0);
}

TEST_CASE("kernel_cores: a fault worker lends only its own core and polls before returning") {
    for (const u64 mask : {1u, 3u}) {
        std::atomic<bool> start{false}, lent{false}, finish{false};
        std::atomic<unsigned> resumed{6};
        World world;
        auto& scheduler = world.scheduler;
        auto a = world.New(44, 0, mask);
        auto w = world.New(31);
        REQUIRE(scheduler
                    .Start(*a,
                           [&](GuestThread& self) {
                               Until([&] { return start.load(); });
                               scheduler.LendForFault(self);
                               lent = self.PollRequested() && !scheduler.Inspect(self).running;
                               scheduler.LendForFault(self);
                               if (scheduler.Poll(self)) {
                                   resumed = scheduler.Inspect(self).core;
                               }
                           })
                    .Ok());
        REQUIRE(scheduler.Start(*w, [&](auto&) { Until([&] { return finish.load(); }); }).Ok());
        CHECK(scheduler.Inspect(*w).queued);
        scheduler.LendForFault(*a);
        CHECK(scheduler.Inspect(*a).running);
        start = true;
        REQUIRE(Until([&] { return lent.load(); }));
        REQUIRE(Until([&] { return scheduler.Inspect(*w).running; }));
        if (mask == 1) {
            CHECK(Until([&] { return scheduler.Inspect(*a).queued; }));
        } else {
            CHECK(Until([&] { return resumed == 1; }));
        }
        finish = true;
        scheduler.Join();
        CHECK(resumed == (mask == 1 ? 0u : 1u));
        CHECK_FALSE(a->PollRequested());
    }
}

TEST_CASE("kernel_cores: a paused guest cannot resume from an off-core host wait") {
    std::atomic<bool> blocked{false}, resume_host{false}, returned{false};
    World world;
    auto guest = world.New();
    auto& scheduler = world.scheduler;
    REQUIRE(scheduler
                .Start(*guest,
                       [&](auto& self) {
                           scheduler.Release(self);
                           blocked = true;
                           Until([&] { return resume_host.load(); });
                           scheduler.Acquire(self);
                           returned = true;
                       })
                .Ok());
    REQUIRE(Until([&] { return blocked.load(); }));
    REQUIRE(scheduler.Pause(Clock::now() + 1s));
    resume_host = true;
    REQUIRE(Until([&] { return scheduler.Inspect(*guest).queued; }));
    CHECK_FALSE(returned);
    scheduler.Resume();
    scheduler.Join();
    CHECK(returned);
}

TEST_CASE("kernel_cores: wake a batch larger than the reference wake buffer") {
    std::mutex mutex;
    std::atomic<int> completed{0};
    int blocked = 0;
    World world;
    std::vector<Ref<GuestThread>> guests;
    for (int i = 0; i < 17; ++i) {
        auto guest = world.New();
        REQUIRE(world.scheduler
                    .Start(*guest,
                           [&](auto& self) {
                               std::unique_lock lock{mutex};
                               ++blocked;
                               if (world.scheduler.Block(self, lock, kNoDeadline).Ok()) {
                                   ++completed;
                               }
                           })
                    .Ok());
        guests.push_back(guest);
    }
    REQUIRE(Until([&] {
        const std::scoped_lock lock{mutex};
        return blocked == 17;
    }));
    {
        const std::scoped_lock lock{mutex};
        for (auto& guest : guests) {
            world.scheduler.Wake(*guest, kSuccess);
        }
        CHECK(completed == 0);
    }
    world.scheduler.Join();
    CHECK(completed == 17);
}

TEST_CASE("kernel_cores: handoff cost per token transfer", "[.benchmark]") {
    for (const auto spin : {0us, 20us}) {
        constexpr int kTurns = 10'000;
        std::atomic<bool> go{false};
        std::array<int, 2> completed{};
        World world{{.spin = spin, .host_capacity = 2}};
        for (int& n : completed) {
            auto thread = world.New();
            REQUIRE(world.scheduler
                        .Start(*thread,
                               [&](auto& self) {
                                   if (!Until([&] { return go.load(); })) {
                                       return;
                                   }
                                   for (; n < kTurns; ++n) {
                                       world.scheduler.Yield(self, YieldType::WithoutCoreMigration);
                                   }
                               })
                        .Ok());
        }
        const auto start = Clock::now();
        go = true;
        world.scheduler.Join();
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
        CHECK(completed == std::array{kTurns, kTurns});
        std::println("spin {} us: {} ns/handoff", spin.count(), ns.count() / (kTurns * 2));
    }
}

TEST_CASE("kernel_cores: yield cost for twelve threads on six guest cores", "[.benchmark]") {
    for (const auto mode : {CoreMode::Ordered, CoreMode::Host}) {
        constexpr unsigned kTurns = 2000;
        std::array<unsigned, 12> completed{};
        std::atomic<bool> go{false};
        World world{{.platform = Platform::Switch2, .mode = mode, .core_mask = 63}};
        for (unsigned i = 0; i < completed.size(); ++i) {
            auto guest = world.New(44, static_cast<int>(i % 6), 1u << (i % 6));
            auto result = world.scheduler.Start(*guest, [&, i](auto& self) {
                if (!Until([&] { return go.load(); })) {
                    return;
                }
                for (; completed[i] < kTurns; ++completed[i]) {
                    world.scheduler.Yield(self, YieldType::WithoutCoreMigration);
                }
            });
            REQUIRE(result.Ok());
        }
        const auto start = Clock::now();
        go = true;
        world.scheduler.Join();
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
        for (auto n : completed) {
            CHECK(n == kTurns);
        }
        std::println("six cores {}: {} ns/yield", mode == CoreMode::Ordered ? "ordered" : "host",
                     ns.count() / static_cast<i64>(completed.size() * kTurns));
    }
}

} // namespace
} // namespace lichii::os::test
