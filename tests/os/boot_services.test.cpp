// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Cases adapted from Amberlith source/tests/t_service.c and source/serviceref.c at
// 21c75b5ff574a4b7c596721ba36cef27c5da12e2.
#include <bit>
#include <limits>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"
#include "os/ipc/runtime.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/acc/acc.results.hpp"
#include "os/service/acc/register.hpp"
#include "os/service/aoc/register.hpp"
#include "os/service/family.hpp"
#include "os/service/mii/mii.results.hpp"
#include "os/service/set/set.results.hpp"
#include "os/service/sm/sm.results.hpp"
#include "os/service/time/register.hpp"
#include "os/service/time/time.results.hpp"

namespace lichii::os {
namespace {

using namespace std::chrono_literals;
using Words = std::array<u32, ipc::kServerMessageSize / 4>;
constexpr u32 kTls = 0x10000;
constexpr u32 kBuffer = 0x20000;
constexpr u32 kShared = 0x100000;
constexpr u32 kIn = 0x49434653;
constexpr u32 kOut = 0x4f434653;

struct Cores final : CoreSet {
    void Release(Thread&) override {}
    void Acquire(Thread&) override { FAIL(); }
    void Yield(Thread&, YieldType) override { FAIL(); }
    Result Block(Thread&, std::unique_lock<std::mutex>&, Deadline) override {
        FAIL();
        return result::svc::kInvalidState;
    }
    void Wake(Thread&, Result) override { FAIL(); }
    void Reschedule(Thread&) override { FAIL(); }
};

struct Client final : Thread {
    Client(Ref<Process> owner, CoreSet& cores) : Thread(owner, cores, {.tls_address = kTls}) {}
};

struct Buffer {
    u32 address;
    u32 size;
};

struct Request {
    u32 command;
    std::vector<u32> data{};
    bool pid = false;
    u32 domain = 0;
    std::vector<Buffer> pointers{};
    std::vector<Buffer> send{};
    std::vector<Buffer> receive{};
    Buffer output{};

    Words Encode() const {
        Words words{};
        words[0] = 4 | static_cast<u32>(pointers.size() << 16 | send.size() << 20 | receive.size() << 24);
        u32 index = 2;
        if (pid) {
            words[1] = 1u << 31;
            words[index] = 1;
            index += 3;
        }
        u32 slot = 0;
        for (auto [address, size] : pointers) {
            words[index++] = size << 16 | slot++;
            words[index++] = address;
        }
        for (const auto* list : {&send, &receive}) {
            for (auto [address, size] : *list) {
                words[index++] = size;
                words[index++] = address;
                ++index;
            }
        }
        const u32 count = static_cast<u32>(data.size()) + (domain ? 12u : 8u);
        words[1] |= count;
        REQUIRE(index + count + 2 <= words.size());
        if (output.size) {
            words[1] |= 3 << 10;
            words[index + count] = output.address;
            words[index + count + 1] = output.size << 16;
        }
        index = (index + 3) & ~3u;
        if (domain) {
            words[index] = 1 | static_cast<u32>((16 + data.size() * 4) << 16);
            words[index + 1] = domain;
            index += 4;
        }
        words[index] = kIn;
        words[index + 2] = command;
        std::ranges::copy(data, words.begin() + index + 4);
        return words;
    }
};

template <class T>
T Value(const Words& words, u32 index = 8) {
    T value;
    REQUIRE(index * 4 + sizeof(value) <= sizeof(words));
    std::memcpy(&value, &words[index], sizeof(value));
    return value;
}

struct Boot {
    Boot() {
        auto space = memory::Arena::Create(32);
        REQUIRE(space);
        REQUIRE(space->Map(kTls, 0x10000, MemoryType::ThreadLocal, MemoryPermission::ReadWrite).Ok());
        REQUIRE(space->Map(kBuffer, 0x40000, MemoryType::Normal, MemoryPermission::ReadWrite).Ok());
        auto limits = space->Limits();
        arena = space.get();
        process = MakeRef<Process>(ProcessInfo{.id = 17, .name = "boot"}, std::move(space), limits);
        thread = MakeRef<Client>(process, cores);
        service::InstallFamilies(registry);
        sm = process->Handles().Add(MakeRef<ipc::Session>(registry.Open("sm:", *process))).value();
        Call(sm, {0, {0, 0}, true});
    }
    ~Boot() { process->Handles().Clear(); }

    Words Send(Handle session, Words words, Result expected = kSuccess) {
        REQUIRE(arena->Write(kTls, words));
        REQUIRE(runtime.SendSyncRequest<memory::Pins>(*thread, session, [] { return false; }) == expected);
        return arena->Read<Words>(kTls).value();
    }

    Words Call(Handle session, const Request& request, Result expected = kSuccess) {
        CAPTURE(request.command, request.domain);
        const auto reply = Send(session, request.Encode());
        const u32 start = request.domain ? 8 : 4;
        REQUIRE(reply[start] == kOut);
        REQUIRE(reply[start + 2] == expected.raw);
        return reply;
    }

    Handle Open(std::string_view name) {
        CAPTURE(name);
        REQUIRE(name.size() <= 8);
        Request request{1, {0, 0}};
        std::memcpy(request.data.data(), name.data(), name.size());
        const Handle handle = Child(sm, request);
        auto session = process->Handles().Find<ipc::Session>(handle);
        REQUIRE_FALSE(session->Root().Info().stand_in);
        return handle;
    }

    Handle Child(Handle session, const Request& request) {
        const auto reply = Call(session, request);
        REQUIRE(reply[2] == 32);
        const Handle child{reply[3]};
        REQUIRE(process->Handles().Find<ipc::Session>(child));
        return child;
    }

    void MapShared(Handle session, u32 command, u32 size) {
        const auto reply = Call(session, {command});
        REQUIRE(reply[2] == 2);
        const Handle handle{reply[3]};
        auto page = process->Handles().Find<SharedMemory>(handle);
        REQUIRE(page);
        REQUIRE(page->Bytes().size() == size);
        REQUIRE_FALSE(arena->MapShared(page, kShared, size, MemoryPermission::ReadWrite).Ok());
        REQUIRE(arena->MapShared(page, kShared, size, MemoryPermission::Read).Ok());
        REQUIRE(process->Handles().Close(handle));
        REQUIRE_FALSE(arena->Write<u8>(kShared, 1));
    }

    service::ServiceRegistry registry;
    ipc::Runtime runtime{{.missing = ipc::MissingCommands::Refuse}};
    Cores cores;
    Ref<Process> process;
    Ref<Client> thread;
    memory::Arena* arena{};
    Handle sm{};
};

TEST_CASE_METHOD(Boot, "ipc: pointer size, clone, invalid names, close and detach") {
    const auto set = Open("set");
    CHECK(Send(set, {5, 8, 0, 0, kIn, 0, 3})[8] > 0);
    const auto cloned = Send(set, {5, 8, 0, 0, kIn, 0, 2});
    REQUIRE(cloned == Words{0, 0x80000008, 32, cloned[3], kOut});
    const Handle other{cloned[3]};
    REQUIRE(other != set);
    CHECK(Call(set, {0}) == Call(other, {0}));
    for (const u32 name : {0u, 0x74006573u}) {
        CHECK(Send(sm, {17, 2, name}) == Words{17, 1, result::sm::kInvalidServiceName.raw});
    }
    Send(set, {2}, result::svc::kSessionClosed);
    Send(set, Request{0}.Encode(), result::svc::kSessionClosed);
    CHECK(Call(other, {0})[8] != 0);
    CHECK(Send(sm, {20, 0x80000000, 1}) == Words{20, 1, 0});
    CHECK(Send(sm, {17, 2, 0x746573}) == Words{17, 1, result::sm::kNotAllowed.raw});
    REQUIRE(Send(sm, {16, 0x80000000, 1}) == Words{16, 1, 0});
    const auto tipc = Send(sm, {17, 2, 0x746573});
    REQUIRE(tipc == Words{17, 0x80000001, 32, tipc[3], 0});
    CHECK(Call(Handle{tipc[3]}, {0}) == Call(other, {0}));
}

TEST_CASE_METHOD(Boot, "set: enumerate and make each language, including the legacy list") {
    const auto set = Open("set");
    const auto count = Call(set, {.command = 5, .receive = {{kBuffer, 512}}})[8];
    REQUIRE(count == 20);
    CHECK(Call(set, {6})[8] == 64);
    CHECK(arena->Read<u64>(kBuffer + 18 * 8) == 0x6c70);
    CHECK(arena->Read<u64>(kBuffer + 19 * 8) == 0x6874);
    const auto language = Value<u64>(Call(set, {0}));
    bool found = false;
    for (u32 i = 0; i < count; ++i) {
        const auto code = arena->Read<u64>(kBuffer + i * 8).value();
        found |= code == language;
        CHECK(Value<u64>(Call(set, {2, {i}})) == code);
    }
    CHECK(found);
    Call(set, {2, {count}}, result::settings::kLanguageOutOfRange);
    CHECK(Call(set, {.command = 1, .output = {kBuffer, 144}})[8] == 15);
    CHECK(Call(set, {3})[8] == 15);
    CHECK(Call(set, {.command = 5, .receive = {{kBuffer, 9}}})[8] == 1);
}

TEST_CASE_METHOD(Boot, "set-sys: firmware, flags, keyboard, color and vibration persist across sessions") {
    const auto system = Open("set:sys");
    const auto other = Open("set:sys");
    for (u32 id : {3u, 4u}) {
        Call(system, {.command = id, .output = {kBuffer, 0x100}});
        CHECK(arena->Read<u32>(kBuffer) == 23);
        CHECK(arena->Read<std::array<char, 7>>(kBuffer + 0x68) ==
              std::array<char, 7>{'2', '3', '.', '0', '.', '0', 0});
        Call(system, {.command = id, .output = {kBuffer, 255}}, result::sf_hipc::kInvalidCmifRequest);
    }
    for (u32 id : {7u, 23u, 35u, 45u, 47u, 99u, 136u}) {
        const u32 old = Call(system, {id})[8];
        const u32 next = id == 35 ? std::bit_cast<u32>(0.25f) : old ^ 1u;
        Call(system, {id + 1, {next}});
        CHECK(Call(other, {id})[8] == next);
        if (id == 47) {
            CHECK(Call(Open("set"), {8})[8] == next);
        }
        Call(other, {id + 1, {old}});
        CHECK(Call(system, {id})[8] == old);
    }
}

TEST_CASE_METHOD(Boot, "account: both selectors, qualified users, domain profiles and stored context") {
    const auto acc = Open("acc:u0");
    CHECK(Call(acc, {0})[8] == 1);
    const auto uid = Call(acc, {51, {0}});
    REQUIRE(uid == Call(acc, {52, {0}}));
    REQUIRE(uid[8] != 0);
    CHECK(uid == Call(acc, {4}));
    CHECK(Call(acc, {52, {1}})[8] == 0);
    const std::vector<u32> player{uid.begin() + 8, uid.begin() + 12};
    CHECK(Call(acc, {1, player})[8] == 1);
    Call(acc, {5, {0, 0, 0, 0}}, result::account::kInvalidUserId);
    REQUIRE(Send(acc, {5, 8, 0, 0, kIn})[8] == 1);
    Call(acc, {.command = 150, .domain = 1}, result::account::kInvalidApplication);
    Call(acc, {160, {0, 0}, true, 1});
    CHECK(Call(acc, {.command = 150, .domain = 1})[12] == 0);
    const auto manager = Call(acc, {.command = 101, .data = player, .domain = 1})[12];
    REQUIRE(manager > 1);
    Call(acc, {.command = 0, .domain = manager}, result::account::kMembershipRequired);
    Call(acc, {.command = 131, .domain = 1, .output = {kBuffer, 128}});
    CHECK(arena->Read<u64>(kBuffer) == 0);
    Call(acc, {.command = 160, .domain = manager});
    for (u32 id : {2u, 3u, 131u, 141u}) {
        REQUIRE(arena->Write<u64>(kBuffer + 16, 123));
        Call(acc, {.command = id, .domain = 1, .output = {kBuffer, 128}});
        CHECK(arena->Read<u64>(kBuffer) == Value<u64>(uid));
        CHECK(arena->Read<u64>(kBuffer + 16) == 0);
    }
    const auto profile = Call(acc, {.command = 5, .data = player, .domain = 1})[12];
    REQUIRE(profile != manager);
    const auto base = Call(acc, {.command = 1, .domain = profile});
    CHECK(Value<u64>(base, 12) == Value<u64>(uid));
    CHECK(Value<std::array<char, 6>>(base, 18) == std::array{'P', 'l', 'a', 'y', 'e', 'r'});
    CHECK(Call(acc, {.command = 0, .domain = profile, .output = {kBuffer, 128}}) == base);
    CHECK(Send(acc, {4, 8, 0, 0, 2, profile})[10] == 0);
    Call(acc, {.command = 1, .domain = profile}, result::sf::kTargetObjectNotFound);
}

TEST_CASE_METHOD(Boot, "profile: LoadImage writes one complete 256x256 JPEG of the advertised size") {
    const auto acc = Open("acc:u0");
    const auto uid = Call(acc, {4});
    const auto profile = Child(acc, {5, {uid.begin() + 8, uid.begin() + 12}});
    const auto size = Call(profile, {10})[8];
    REQUIRE(size > 4);
    REQUIRE(size <= 0x20000);
    REQUIRE(arena->Write<u8>(kBuffer + size - 1, 0x7a));
    CHECK(Call(profile, {.command = 11, .receive = {{kBuffer, size - 1}}})[8] == size);
    CHECK(arena->Read<u16>(kBuffer) == 0xd8ff);
    CHECK(arena->Read<u8>(kBuffer + size - 2) == 0xff);
    CHECK(arena->Read<u8>(kBuffer + size - 1) == 0x7a);
    REQUIRE(arena->Write<u8>(kBuffer + size, 0x7b));
    REQUIRE(Call(profile, {.command = 11, .receive = {{kBuffer, 0x20000}}})[8] == size);
    CHECK(arena->Read<u8>(kBuffer + size) == 0x7b);
    CHECK(arena->Read<u16>(kBuffer) == 0xd8ff);
    CHECK(arena->Read<u16>(kBuffer + size - 2) == 0xd9ff);
    u32 offset = 2;
    while (arena->Read<u16>(kBuffer + offset) != 0xc0ff) {
        REQUIRE(offset + 4 <= size);
        REQUIRE(arena->Read<u8>(kBuffer + offset) == 0xff);
        REQUIRE(arena->Read<u8>(kBuffer + offset + 1) != 0xda);
        offset += 2u + std::byteswap(arena->Read<u16>(kBuffer + offset + 2).value());
    }
    REQUIRE(offset + 9 <= size);
    CHECK(std::byteswap(arena->Read<u16>(kBuffer + offset + 5).value()) == 256);
    CHECK(std::byteswap(arena->Read<u16>(kBuffer + offset + 7).value()) == 256);
    REQUIRE(Call(profile, {.command = 11, .receive = {{kBuffer + 0x20000, size}}})[8] == size);
    CHECK(std::memcmp(arena->Access(kBuffer, size, MemoryPermission::Read),
                      arena->Access(kBuffer + 0x20000, size, MemoryPermission::Read), size) == 0);
}

TEST_CASE_METHOD(Boot, "mii: default templates and the empty local database are separate sources") {
    const auto root = Open("mii:u");
    const auto db = Child(root, {0, {0}});
    for (u32 source : {0u, 1u, 2u, 3u}) {
        CAPTURE(source);
        CHECK(Call(db, {0, {source}})[8] == 0);
        CHECK(Call(db, {2, {source}})[8] == (source < 2 ? 0 : 6));
    }
    CHECK(Call(db, {1})[8] == 0);
    constexpr u32 info = 0x58;
    constexpr u32 element = info + 4;
    REQUIRE(arena->Write<u32>(kBuffer, 0xabcdef));
    CHECK(Call(db, {.command = 3, .data = {1}, .receive = {{kBuffer, element}}})[8] == 0);
    Call(db, {.command = 3, .data = {2}, .receive = {{kBuffer, 6 * element - 1}}},
         result::mii::kBufferTooSmall);
    CHECK(arena->Read<u32>(kBuffer) == 0xabcdef);
    REQUIRE(arena->Write<u32>(kBuffer + 6 * element, 0xcafe));
    REQUIRE(Call(db, {.command = 3, .data = {2}, .receive = {{kBuffer, 8 * element}}})[8] == 6);
    CHECK(arena->Read<u32>(kBuffer + 6 * element) == 0xcafe);
    constexpr u32 second = kBuffer + 0x1000;
    REQUIRE(Call(db, {.command = 4, .data = {3}, .receive = {{second, 6 * info}}})[8] == 6);
    using Appearance = std::array<u8, info - 16>;
    std::array<Appearance, 6> seen{};
    for (u32 i = 0; i < 6; ++i) {
        CAPTURE(i);
        const auto address = kBuffer + i * element;
        CHECK(arena->Read<u32>(address + info) == 1);
        const auto built = Call(db, {7, {i}});
        CHECK(Value<u16>(built, 12) != 0);
        CHECK(Value<u16>(built, 17) == 0);
        CHECK((built[9] & 0x00f00000) == 0x00400000);
        CHECK((built[10] & 0xc0) == 0x80);
        CHECK(arena->Read<std::array<u32, 4>>(address) != Value<std::array<u32, 4>>(built));
        const auto appearance = Value<Appearance>(built, 12);
        CHECK(arena->Read<Appearance>(address + 16) == appearance);
        CHECK(arena->Read<Appearance>(second + i * info + 16) == appearance);
        CHECK_FALSE(std::ranges::contains(seen, appearance));
        seen[i] = appearance;
    }
    Call(db, {7, {6}}, result::mii::kInvalid);
    Call(db, {7, {0xffffffff}}, result::mii::kInvalid);
    CHECK(Call(db, {0, {3}})[8] == 0);
    CHECK(Call(Child(Open("mii:e"), {0, {0}}), {2, {1}})[8] == 0);
    const auto missing = UnimplementedCalls();
    CHECK_FALSE(std::ranges::contains(missing, "nn::mii::detail::IDatabaseService::IsUpdated",
                                      &UnimplementedCall::name));
    CHECK_FALSE(std::ranges::contains(missing, "nn::mii::detail::IDatabaseService::IsFullDatabase",
                                      &UnimplementedCall::name));
    Call(root, {99}, result::sf::kUnknownMethodId);
    Call(db, {6, {0, 0, 0}}, result::sf::kUnknownMethodId);
}

TEST_CASE_METHOD(Boot, "acc-app: accept the exact save thumbnail size for the selected user only") {
    service::acc::Register(registry, true);
    const auto acc = Open("acc:u0");
    Call(acc, {140, {0, 0}, true});
    CHECK(Call(acc, {150})[8] == 1);
    const auto uid = Call(acc, {4});
    Request store{.command = 110, .data = {uid.begin() + 8, uid.begin() + 12}, .send = {{kBuffer, 0x24000}}};
    Call(acc, store);
    Call(acc, {111, store.data});
    --store.send[0].size;
    Call(acc, store, result::account::kInvalidArrayLength);
    ++store.send[0].size;
    store.data.assign(4, 0);
    Call(acc, store, result::account::kInvalidUserId);
}

using Source = std::array<u32, 4>;

TEST_CASE_METHOD(Boot, "time: user context, steady seconds and libnx shared page agree") {
    auto ticks = 12'250ms;
    service::time::Register(registry, [&] { return ticks; });
    const auto time = Open("time:u");
    const auto user = Child(time, {0});
    const auto network = Child(time, {1});
    const auto steady = Child(time, {2});
    const auto zones = Child(time, {3});
    const auto local = Child(time, {4});
    MapShared(time, 20, 0x1000);
    const auto base_ns = arena->Read<i64>(kShared + 8).value();
    const auto boot_time = arena->Read<i64>(kShared + 0x40).value() +
                           (base_ns + std::chrono::nanoseconds{ticks}.count()) / 1'000'000'000;
    const auto words = std::bit_cast<std::array<u32, 2>>(boot_time);
    const auto calendar = Call(zones, {101, {words[0], words[1]}});
    CHECK(calendar[12] == 0x435455);
    CHECK(calendar[15] == 0);
    CHECK(Value<i64>(Call(user, {0})) == boot_time);
    CHECK(Value<i64>(Call(network, {0})) == boot_time);
    const auto context = Call(user, {2});
    const auto offset = Value<i64>(context);
    const auto first = Call(steady, {0});
    const auto source = Value<Source>(first, 10);
    REQUIRE(source != Source{});
    CHECK(source == Value<Source>(context, 12));
    CHECK(Value<i64>(Call(user, {0})) == offset + Value<i64>(first));
    ticks += 1500ms;
    const auto second = Call(steady, {0});
    CHECK(Value<i64>(second) - Value<i64>(first) == 1);
    CHECK(Value<Source>(second, 10) == source);
    CHECK(Value<i64>(Call(local, {0})) == offset + 13);
    CHECK(arena->Read<u32>(kShared) == 0);
    CHECK(arena->Read<i64>(kShared + 8) == 0);
    CHECK(arena->Read<Source>(kShared + 16) == source);
    for (u32 start : {0x38u, 0x80u}) {
        CHECK(arena->Read<u32>(kShared + start) == 0);
        CHECK(arena->Read<i64>(kShared + start + 8) == offset);
        CHECK(arena->Read<Source>(kShared + start + 24) == source);
    }
}

TEST_CASE_METHOD(Boot, "time and time-zone: UTC dates, rule, location list, updated point and round trips") {
    const auto time = Open("time:u");
    const auto user = Child(time, {0});
    const auto zones = Child(time, {3});
    const auto name = Call(zones, {0});
    REQUIRE(name[8] == 0x435455);
    CHECK(Call(zones, {2})[8] == 1);
    CHECK(Call(zones, {.command = 3, .data = {0}, .receive = {{kBuffer, 0x240}}})[8] == 1);
    CHECK(arena->Read<u32>(kBuffer) == name[8]);
    CHECK(Call(zones, {.command = 3, .data = {1}, .receive = {{kBuffer, 0x240}}})[8] == 0);
    const auto updated = Call(zones, {6});
    CHECK(Value<std::array<u32, 9>>(updated) == Value<std::array<u32, 9>>(name));
    CHECK(Value<Source>(updated, 20) == Value<Source>(Call(user, {2}), 12));
    CHECK(Call(zones, {5})[8] != 0);

    constexpr Buffer rule{kBuffer, 0x4000};
    constexpr Buffer times{kBuffer + 0x4000, 32};
    Call(zones, {.command = 4, .data = {name.begin() + 8, name.begin() + 17}, .receive = {rule}});
    const auto epoch = Call(zones, {.command = 100, .data = {0, 0}, .send = {rule}});
    CHECK(epoch[8] == (1970 | 1 << 16 | 1 << 24));
    CHECK(epoch[9] == 0);
    CHECK(epoch[10] == 4);
    CHECK(epoch[11] == 0);
    CHECK(epoch[12] == name[8]);
    constexpr u32 known = 1'700'000'000;
    const auto date = Call(zones, {.command = 100, .data = {known, 0}, .send = {rule}});
    CHECK(date[8] == (2023 | 11 << 16 | 14 << 24));
    CHECK(date[9] == (22 | 13 << 8 | 20 << 16));
    CHECK(date[10] == 2);
    CHECK(date[11] == 317);
    CHECK(date[12] == name[8]);
    CHECK(date[14] == 0);
    CHECK(date[15] == 0);
    CHECK(Call(zones, {.command = 201, .data = {date[8], date[9]}, .send = {rule}, .output = times})[8] == 1);
    CHECK(arena->Read<i64>(times.address) == known);
    const auto now = Call(user, {0});
    const auto mine = Call(zones, {101, {now[8], now[9]}});
    CHECK(mine == Call(zones, {.command = 100, .data = {now[8], now[9]}, .send = {rule}}));
    CHECK(Call(zones, {.command = 202, .data = {mine[8], mine[9]}, .output = times})[8] == 1);
    CHECK(arena->Read<i64>(times.address) == Value<i64>(now));
    Call(zones, {101, {0, 1u << 31}}, result::time::kOutOfRange);
    Call(zones, {.command = 202, .data = {2023 | 2 << 16 | 29 << 24, 0}, .output = times},
         result::time::kOutOfRange);
    REQUIRE(arena->Write<u32>(rule.address, 1));
    Call(zones, {.command = 100, .data = {known, 0}, .send = {rule}}, result::time::kOutOfRange);
}

TEST_CASE_METHOD(Boot, "time-snap: snapshot matches the clock, signed differences are checked") {
    const auto time = Open("time:u");
    const auto user = Child(time, {0});
    const auto context = Call(user, {2});
    const auto zones = Child(time, {3});
    constexpr Buffer snapshot{kBuffer, 0xd0};
    constexpr Buffer later{kBuffer + 0x100, 0xd0};
    Call(time, {.command = 400, .data = {0}, .output = snapshot});
    CHECK(arena->Read<std::array<u32, 8>>(kBuffer) == Value<std::array<u32, 8>>(context));
    const auto steady = arena->Read<i64>(kBuffer + 0x90).value();
    CHECK(arena->Read<i64>(kBuffer + 0x40) == Value<i64>(context) + steady);
    CHECK(arena->Read<Source>(kBuffer + 0x98) == Value<Source>(context, 12));
    CHECK(arena->Read<std::array<u32, 9>>(kBuffer + 0xa8) == Value<std::array<u32, 9>>(Call(zones, {0})));
    CHECK(arena->Read<u8>(kBuffer + 0xcd) == 0);
    CHECK(Value<i64>(Call(time, {.command = 501, .pointers = {snapshot, snapshot}})) == 0);
    REQUIRE(arena->Write(later.address, arena->Read<std::array<u8, 0xd0>>(kBuffer).value()));
    REQUIRE(arena->Write(later.address + 0x90, steady + 5));
    CHECK(Value<i64>(Call(time, {.command = 501, .pointers = {snapshot, later}})) == 5'000'000'000);
    CHECK(Value<i64>(Call(time, {.command = 501, .pointers = {later, snapshot}})) == -5'000'000'000);
    REQUIRE(arena->Write(later.address + 0x90, std::numeric_limits<i64>::max()));
    Call(time, {.command = 501, .pointers = {snapshot, later}}, result::time::kOverflowed);
    REQUIRE(arena->Write(later.address, Value<i64>(context) + 7));
    CHECK(Value<i64>(Call(time, {.command = 500, .pointers = {snapshot, later}})) == 7'000'000'000);
    Call(time, {.command = 400, .data = {0}, .output = {kBuffer, 0xcf}}, result::time::kInvalidPointer);
    Request custom{.command = 401, .data = {1, 0}, .output = later};
    for (int i = 0; i < 2; ++i) {
        custom.data.insert(custom.data.end(), context.begin() + 8, context.begin() + 16);
    }
    Call(time, custom);
    CHECK(arena->Read<u8>(later.address + 0xcd) == 1);
    custom.data[6] ^= 1;
    Call(time, custom, result::time::kOffsetInvalid);
}

TEST_CASE_METHOD(Boot, "time-perm: all seven application writes are denied and leave state unchanged") {
    const auto time = Open("time:u");
    const auto user = Child(time, {0});
    const auto network = Child(time, {1});
    const auto steady = Child(time, {2});
    const auto zone = Child(time, {3});
    const auto context = Call(user, {2});
    const auto name = Call(zone, {0});
    const auto automatic = Call(time, {100});
    const auto offset = Call(steady, {2});
    for (auto clock : {user, network}) {
        const auto now = Call(clock, {0});
        Call(clock, {1, {now[8], now[9]}}, result::time::kNoCapability);
    }
    Call(user, {3, {context.begin() + 8, context.begin() + 16}}, result::time::kNoCapability);
    Call(steady, {3, {offset[8], offset[9]}}, result::time::kNoCapability);
    Call(time, {101, {automatic[8]}}, result::time::kNoCapability);
    Call(time, {50, {0, 0}}, result::time::kNoCapability);
    Call(zone, {1, {name.begin() + 8, name.begin() + 17}}, result::time::kNoCapability);
    CHECK(Call(user, {2}) == context);
    CHECK(Call(zone, {0}) == name);
    CHECK(Call(time, {100}) == automatic);
    CHECK(Call(steady, {2}) == offset);
}

TEST_CASE_METHOD(Boot, "pl: map read-only shared fonts and check all six headers and priority entries") {
    const auto pl = Open("pl:u");
    MapShared(pl, 4, 0x1100000);
    std::array<u32, 6> offsets{}, sizes{};
    for (u32 type = 0; type < 6; ++type) {
        Call(pl, {0, {type}});
        CHECK(Call(pl, {1, {type}})[8] == 1);
        sizes[type] = Call(pl, {2, {type}})[8];
        offsets[type] = Call(pl, {3, {type}})[8];
        REQUIRE(sizes[type] > 0);
        REQUIRE(offsets[type] >= 8);
        REQUIRE(u64{offsets[type]} + sizes[type] <= 0x1100000);
        const u32 address = kShared + offsets[type];
        CHECK(arena->Read<u32>(address - 8) == 0x18029a7f);
        CHECK(std::byteswap(arena->Read<u32>(address - 4).value()) == (sizes[type] ^ 0x49621806u));
        CHECK(arena->Read<u32>(address) == 0x100);
    }
    const auto language = Call(Open("set"), {0});
    Request list{.command = 5,
                 .data = {language[8], language[9]},
                 .receive = {{kBuffer, 24}, {kBuffer + 32, 24}, {kBuffer + 64, 24}}};
    const auto reply = Call(pl, list);
    CHECK(reply[8] == 1);
    REQUIRE(reply[9] == 6);
    u32 seen = 0;
    for (u32 i = 0; i < 6; ++i) {
        const auto type = arena->Read<u32>(kBuffer + i * 4).value();
        REQUIRE(type < 6);
        seen |= 1u << type;
        CHECK(arena->Read<u32>(kBuffer + 32 + i * 4) == offsets[type]);
        CHECK(arena->Read<u32>(kBuffer + 64 + i * 4) == sizes[type]);
    }
    CHECK(seen == 63);
    list.receive[2].size = 7;
    CHECK(Call(pl, list)[9] == 1);
    Call(pl, {0, {6}}, result::svc::kInvalidEnumValue);
}

TEST_CASE_METHOD(Boot, "csrng, apm, lm, ectx:aw and aoc:u use ordinary handles and descriptors") {
    const auto random = Open("csrng");
    std::array<u8, 65> fill;
    fill.fill(0xa5);
    std::array<u8, 65> previous{};
    for (int i = 0; i < 2; ++i) {
        REQUIRE(arena->Write(kBuffer, fill));
        Call(random, {.command = 0, .receive = {{kBuffer, 64}}});
        const auto bytes = arena->Read<decltype(fill)>(kBuffer).value();
        CHECK(bytes.back() == 0xa5);
        CHECK_FALSE(std::equal(bytes.begin() + 56, bytes.begin() + 64, fill.begin()));
        CHECK(bytes != previous);
        previous = bytes;
    }
    const auto apm = Open("apm");
    const auto session = Child(apm, {0});
    Call(session, {0, {1, 0x10002}});
    CHECK(Call(Child(apm, {0}), {1, {1}})[8] == 0x10002);
    Call(session, {0, {2, 0}}, result::svc::kInvalidEnumValue);
    const auto logger = Child(Open("lm"), {0, {0, 0}, true});
    REQUIRE(arena->Write(kBuffer, std::array<u8, 28>{}));
    REQUIRE(arena->Write<u32>(kBuffer + 0x14, 4));
    Call(logger, {.command = 0, .pointers = {{kBuffer, 28}}, .send = {{0, 0}}});
    Call(logger, {.command = 0, .pointers = {{0, 0}}, .send = {{kBuffer, 27}}},
         result::sf_hipc::kInvalidCmifRequest);
    Child(Open("ectx:aw"), {0});
    const auto aoc = Open("aoc:u");
    Call(aoc, {50, {0, 0}, true});
    CHECK(Call(aoc, {2, {0, 0}, true})[8] == 0);
    service::aoc::Register(registry, {4, 1, 3, 4});
    const auto content = Open("aoc:u");
    CHECK(Call(content, {2, {0, 0}, true})[8] == 3);
    CHECK(Call(content, {.command = 3, .data = {1, 2, 0, 0}, .pid = true, .receive = {{kBuffer, 4}}})[8] ==
          1);
    CHECK(arena->Read<i32>(kBuffer) == 3);
}

TEST_CASE_METHOD(Boot, "strict IPC names and refuses both missing and undeclared commands") {
    const auto time = Open("time:u");
    Call(time, {102}, result::sf::kUnknownMethodId);
    Call(time, {999}, result::sf::kUnknownMethodId);
    const auto counts = UnimplementedCalls();
    for (const auto name :
         {"nn::timesrv::detail::service::IStaticService::GetStandardUserSystemClockInitialYear",
          "nn::timesrv::detail::service::IStaticService::[999]"}) {
        const auto found = std::ranges::find(counts, name, &UnimplementedCall::name);
        REQUIRE(found != counts.end());
        CHECK(found->count == 1);
    }
}

} // namespace
} // namespace lichii::os
