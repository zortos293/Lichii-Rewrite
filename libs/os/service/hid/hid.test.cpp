// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Sampling check adapted from Amberlith 21c75b5 source/tests/t_service.c and source/serviceref.c.
#include "os/service/hid/register.hpp"

#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"
#include "os/ipc/runtime.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/hid/hid.results.hpp"

namespace lichii::os::service::hid {
namespace {

constexpr u32 kIn = 0x49434653;
constexpr u32 kOut = 0x4F434653;
constexpr u64 kTls = 0x10000;
constexpr u64 kView = 0x20000;
constexpr u64 kNpad = kView + 0x9a00;
constexpr u64 kFull = kNpad + 0x28;
using Words = std::array<u32, 64>;
using enum MemoryPermission;

Words Command(u32 command, u32 id = 7) {
    return {4, 0x8000000a, 1, 0, 0, 0, 0, 0, kIn, 0, command, 0, id};
}

Words Argument(u32 command, u32 argument) {
    return {4, 0x8000000c, 1, 0, 0, 0, 0, 0, kIn, 0, command, 0, argument, 0, 7};
}

Words SetHold(u64 hold) {
    auto request = Command(120);
    request[1] += 2;
    request[14] = static_cast<u32>(hold);
    request[15] = static_cast<u32>(hold >> 32);
    return request;
}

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

struct Fixture {
    ServiceRegistry registry;
    Cores cores;
    ipc::Runtime runtime{{.missing = ipc::MissingCommands::Refuse}};
    Ref<Process> process;
    Ref<Client> client;
    memory::Arena* arena;
    Handle sm;

    Fixture() {
        InstallFamilies(registry);
        auto memory = memory::Arena::Create(32);
        REQUIRE(memory);
        arena = memory.get();
        REQUIRE(arena->Map(kTls, 0x10000, MemoryType::ThreadLocal, ReadWrite).Ok());
        process =
            MakeRef<Process>(ProcessInfo{.id = 7, .name = "hid-test"}, std::move(memory), arena->Limits());
        client = MakeRef<Client>(process, cores);
        sm = process->Handles().Add(MakeRef<ipc::Session>(registry.Open("sm:", *process))).value();
    }

    Words Send(Handle target, Words request, Result expected = kSuccess) {
        REQUIRE(arena->Write(kTls, request));
        REQUIRE(runtime.SendSyncRequest<memory::Pins>(*client, target, [] { return false; }).Ok());
        const auto response = arena->Read<Words>(kTls).value();
        const auto header = response[4] == kOut ? 4u : 8u;
        REQUIRE(response[header] == kOut);
        REQUIRE(response[header + 2] == expected.raw);
        return response;
    }

    Handle Open() {
        const auto response = Send(sm, {4, 10, 0, 0, kIn, 0, 1, 0, 0x646968});
        REQUIRE(response[2] == 32);
        return Handle{response[3]};
    }

    Handle Create(Handle server, u32 id = 7) {
        const auto response = Send(server, Command(0, id));
        REQUIRE(response[2] == 32);
        return Handle{response[3]};
    }

    Handle Copy(Handle resource) {
        const auto response = Send(resource, {4, 8, 0, 0, kIn});
        REQUIRE(response[2] == 2);
        return Handle{response[3]};
    }

    Ref<SharedMemory> Map(Handle copy) {
        auto memory = process->Handles().Find<SharedMemory>(copy);
        REQUIRE(memory);
        REQUIRE(memory->Bytes().size() == 0x40000);
        REQUIRE(arena->MapShared(memory, kView, 0x40000, ReadWrite) ==
                result::svc::kInvalidNewMemoryPermission);
        REQUIRE(arena->MapShared(memory, kView, 0x40000, Read).Ok());
        return memory;
    }

    void SetIds(Handle server, std::initializer_list<u32> ids, Result expected = kSuccess) {
        constexpr u32 kPointer = kTls + 0x401;
        u32 address = kPointer;
        for (auto id : ids) {
            REQUIRE(arena->Write(address, id));
            address += 4;
        }
        auto words = Command(102);
        words[0] |= 1 << 16;
        words[5] = (address - kPointer) << 16;
        words[6] = kPointer;
        Send(server, words, expected);
    }

    u64 Load(u64 address) const {
        memory::Pins pins{*arena};
        auto* word = pins.Word<u64>(address, Read);
        REQUIRE(word);
        return std::atomic_ref{*word}.load(std::memory_order_acquire);
    }

    u64 Last(u64 ring, u64 stride = 0x30) const { return ring + 0x20 + stride * Load(ring + 0x10); }

    u64 SamplingNumber(u64 entry) const {
        for (int attempt = 0; attempt < 8; ++attempt) {
            const auto before = Load(entry);
            const auto number = Load(entry + 8);
            if (before == Load(entry)) {
                REQUIRE(before == number << 1);
                return number;
            }
        }
        FAIL("unstable HID entry");
        return 0;
    }

    void CheckRings() const {
        for (u64 slot = 0; slot < 10; ++slot) {
            for (u64 kind = 0; kind < 7; ++kind) {
                CAPTURE(slot, kind);
                const auto ring = kFull + 0x5000 * slot + 0x350 * kind;
                const auto count = Load(ring + 0x18);
                const auto tail = Load(ring + 0x10);
                REQUIRE(Load(ring + 8) == 17);
                REQUIRE(count >= 2);
                REQUIRE(count <= 16);
                REQUIRE(tail < 17);
                const auto newest = SamplingNumber(ring + 0x20 + 0x30 * tail);
                const auto previous = SamplingNumber(ring + 0x20 + 0x30 * ((tail + 16) % 17));
                REQUIRE(newest == previous + 1);
            }
        }
    }
};

TEST_CASE_METHOD(Fixture, "libnx startup opens a read-only HID section over CMIF") {
    const auto server = Open();
    const auto resource = Create(server);
    const auto copy = Copy(resource);
    const auto section = Map(copy);
    CHECK(arena->Read<u32>(kNpad) == 0);
    CHECK(process->Handles().Find<SharedMemory>(Copy(resource)) == section);
    REQUIRE(process->Handles().Close(copy));
    CHECK_FALSE(arena->Write(kView, u32{42}));
    {
        memory::Pins pins{*arena};
        auto* counter = pins.Word<u64>(kFull + 0x18, Read);
        REQUIRE(counter);
        const std::atomic_ref count{*counter};
        const auto limit = Clock::now() + std::chrono::seconds{2};
        while (count.load() < 3 && Clock::now() < limit) {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        CHECK(count.load() >= 3);
    }
    REQUIRE(arena->UnmapShared(*section, kView, 0x40000).Ok());
}

TEST_CASE_METHOD(Fixture, "Amberlith hid: disconnected and wrapped npad histories have consecutive states") {
    const auto feed = RegisterFeed(registry);
    Map(Copy(Create(Open())));
    CheckRings();
    for (int i = 0; i < 50; ++i) {
        feed({});
    }
    CHECK(Load(kFull + 0x18) == 16);
    CHECK(Load(kFull + 0x10) == 1);
    CHECK(SamplingNumber(Last(kFull)) == 52);
    CheckRings();
}

TEST_CASE_METHOD(Fixture,
                 "the applet resource outlives its server, but a copy handle retains only its section") {
    const auto feed = RegisterFeed(registry);
    const auto server = Open();
    const auto resource = Create(server);
    const auto section = Map(Copy(resource));
    auto& handles = process->Handles();
    REQUIRE(handles.Close(server));
    const auto second = Open();
    const auto duplicate = Create(second);
    CHECK(handles.Find<SharedMemory>(Copy(duplicate)) == section);
    CHECK(handles.Find<SharedMemory>(Copy(Create(second, 8))) != section);
    REQUIRE(handles.Close(resource));
    feed({});
    REQUIRE(Load(kFull + 0x10) == 3);
    REQUIRE(handles.Close(duplicate));
    feed({});
    CHECK(Load(kFull + 0x10) == 3);
    Send(second, Command(103), result::hid::kAppletResourceNotInitialized);
    CHECK(handles.Find<SharedMemory>(Copy(Create(second))) != section);
}

TEST_CASE_METHOD(Fixture, "domain object IDs and copy handles share the same HID lifetime") {
    const auto feed = RegisterFeed(registry);
    const auto server = Open();
    REQUIRE(Send(server, {5, 8, 0, 0, kIn})[8] == 1);
    auto response = Send(server, {4, 0x8000000e, 1, 0, 0, 0, 0, 0, 0x180001, 1, 0, 0, kIn, 0, 0, 0, 7});
    REQUIRE(response[4] == 1);
    const auto child = response[12];
    REQUIRE(child != 0);
    response = Send(server, {4, 12, 0, 0, 0x100001, child, 0, 0, kIn});
    REQUIRE(response[2] == 2);
    Map(Handle{response[3]});
    feed({});
    REQUIRE(Load(kFull + 0x10) == 3);
    Send(server, {4, 8, 0, 0, 2, child});
    feed({});
    CHECK(Load(kFull + 0x10) == 3);
}

TEST_CASE_METHOD(Fixture, "the live applet limit counts unique 64-bit IDs and recovers after close") {
    const auto server = Open();
    std::array<Handle, 32> held{};
    for (u32 i = 0; i < held.size(); ++i) {
        held[i] = Create(server, i);
    }
    const auto duplicate = Create(server, 0);
    auto next = Command(0, 0);
    next[13] = 1;
    CHECK(Send(server, next, result::hid::kAppletResourceOverflow)[1] == 8);
    REQUIRE(process->Handles().Close(held[0]));
    CHECK(Send(server, next, result::hid::kAppletResourceOverflow)[1] == 8);
    REQUIRE(process->Handles().Close(duplicate));
    CHECK(Send(server, next)[2] == 32);
}

TEST_CASE_METHOD(Fixture, "Joy-Con hold type belongs to the live applet resource across HID sessions") {
    const auto feed = RegisterFeed(registry);
    const auto server = Open();
    Send(server, SetHold(1), result::hid::kAppletResourceNotInitialized);
    const auto resource = Create(server);
    Map(Copy(resource));
    const auto second = Open();
    Create(second, 8);
    const auto read_hold = [&](u32 id) {
        const auto reply = Send(second, Command(121, id));
        REQUIRE(reply[1] == 10);
        return u64{reply[8]} | (u64{reply[9]} << 32);
    };
    CHECK(read_hold(7) == 0);
    constexpr u64 kCondition = kView + 0x3e200;
    CHECK(arena->Read<u32>(kCondition + 4) == 1);
    CHECK(arena->Read<u32>(kCondition + 8) == 0);
    CHECK(arena->Read<u32>(kCondition + 12) == 1);
    Send(server, SetHold(1));
    CHECK(read_hold(7) == 1);
    CHECK(read_hold(8) == 0);
    const auto sample = SamplingNumber(Last(kFull));
    Send(server, {4, 12, 0, 0, kIn, 0, 120, 0, 7}, result::sf_hipc::kInvalidCmifRequest);
    for (const u64 invalid : {2ULL, 1ULL << 32, ~0ULL}) {
        Send(server, SetHold(invalid), result::svc::kInvalidEnumValue);
        CHECK(read_hold(7) == 1);
    }
    CHECK(SamplingNumber(Last(kFull)) == sample);
    CHECK(arena->Read<u32>(kCondition + 8) == 1);
    Send(second, SetHold(0));
    CHECK(read_hold(7) == 0);
    CHECK(arena->Read<u32>(kCondition + 8) == 0);
    Send(server, SetHold(1));
    REQUIRE(process->Handles().Close(resource));
    Send(second, Command(121), result::hid::kAppletResourceNotInitialized);
    Create(second);
    CHECK(read_hold(7) == 0);
}

TEST_CASE_METHOD(Fixture, "horizontal hold rotates only single Joy-Con SystemExt samples") {
    const auto feed = RegisterFeed(registry);
    const auto server = Open();
    Map(Copy(Create(server)));
    Send(server, Command(103));
    using enum input::Style;
    input::Frame frame{};
    frame.players[0] = {JoyLeft, 0x01008140, {20000, -32768}};
    frame.players[1] = {JoyRight, 0x08000284, {}, {-32768, 1200}};
    frame.players[2] = {FullKey, 0x203, {20000, 1200}};
    frame.players[3] = {JoyDual, 0x203, {20000, 1200}};
    frame.handheld = {Handheld, 0x203, {20000, 1200}};
    feed(frame);
    constexpr u64 kRight = kNpad + 0x5000;
    constexpr u64 kSystemExt = 0x1408;
    const auto check = [&](u64 ring, u64 buttons, i32 lx, i32 ly, i32 rx, i32 ry) {
        const auto entry = Last(ring);
        CHECK(Load(entry + 16) == buttons);
        CHECK(arena->Read<i32>(entry + 24) == lx);
        CHECK(arena->Read<i32>(entry + 28) == ly);
        CHECK(arena->Read<i32>(entry + 32) == rx);
        CHECK(arena->Read<i32>(entry + 36) == ry);
    };
    check(kNpad + kSystemExt, 0x010c8140, 20000, -32768, 0, 0);
    auto request = Argument(106, 0);
    request[1] += 2;
    const auto event = process->Handles().Find<Event>(Handle{Send(server, request)[3]});
    REQUIRE(event);
    REQUIRE(event->Reset());
    Send(server, SetHold(1));
    CHECK_FALSE(event->Reset());
    CHECK(arena->Read<u32>(kNpad) == 8);
    CHECK(arena->Read<u32>(kRight) == 16);
    CHECK(Load(kNpad + 0x4190) == 0x5000);
    CHECK(Load(kRight + 0x4190) == 0x3000);
    CHECK(arena->Read<u8>(kNpad + 0x41ac) == 8);
    CHECK(arena->Read<u8>(kRight + 0x41ac) == 10);
    check(kNpad + kSystemExt, 0x60041, 32767, 20000, 0, 0);
    check(kRight + kSystemExt, 0x200081, 0, 0, 1200, 32767);
    check(kNpad + 0xa18, 0x010c8140, 20000, -32768, 0, 0);
    check(kRight + 0xd68, 0x08100284, 0, 0, -32768, 1200);
    for (const u64 slot : {2u, 3u, 8u}) {
        check(kNpad + 0x5000 * slot + kSystemExt, 0x40203, 20000, 1200, 0, 0);
    }
    frame.players[0] = {JoyLeft, 0x02001000, {-30000, 50}};
    feed(frame);
    check(kNpad + kSystemExt, 0x80082, -50, -30000, 0, 0);
    Send(server, SetHold(0));
    CHECK(Load(kNpad + 0x4190) == 0x4800);
    CHECK(Load(kRight + 0x4190) == 0x2800);
    CHECK(arena->Read<u8>(kNpad + 0x41ac) == 9);
    CHECK(arena->Read<u8>(kRight + 0x41ac) == 11);
    check(kNpad + kSystemExt, 0x02011000, -30000, 50, 0, 0);
    feed({});
    CHECK(Load(kNpad + 0x4190) == 0);
    CHECK(arena->Read<u8>(kNpad + 0x41ac) == 0);
    CheckRings();
}

TEST_CASE_METHOD(Fixture,
                 "synthetic recording replays libnx pad configuration, sticks, styles and releases") {
    const auto feed = RegisterFeed(registry);
    const auto server = Open();
    Map(Copy(Create(server)));
    Send(server, Argument(109, 5));
    SetIds(server, {0, 0x20});
    Send(server, Argument(100, 31));
    REQUIRE(Send(server, Command(101))[8] == 31);
    auto request = Argument(106, 0);
    request[1] += 2;
    const auto response = Send(server, request);
    REQUIRE(response[2] == 2);
    const auto event = process->Handles().Find<Event>(Handle{response[3]});
    REQUIRE(event);
    REQUIRE(event->Reset());
    using enum input::Style;
    struct Record {
        input::Pad pad;
        u64 buttons;
        u32 attributes;
        bool changed;
        u64 offset;
    };
    constexpr Record kRecording[] = {
        {{FullKey, 1, {-32767, 16384}, {0, 20000}}, 0x210001, 1, true, 0x28},
        {{FullKey, 4, {16385, -16385}, {}}, 0xc0004, 1, false, 0x28},
        {{FullKey}, 0, 1, false, 0x28},
        {{JoyDual, 2}, 2, 21, true, 0x6c8},
        {{JoyLeft, 64}, 64, 5, true, 0xa18},
        {{JoyRight, 128}, 128, 17, true, 0xd68},
        {{}, 0, 0, true, 0xd68},
    };
    input::Frame frame{};
    frame.players[1].style = FullKey;
    frame.handheld = {Handheld, 8};
    for (const auto& [pad, buttons, attributes, changed, offset] : kRecording) {
        frame.players[0] = pad;
        feed(frame);
        const auto entry = Last(kNpad + offset);
        CHECK(event->Reset() == changed);
        CHECK(arena->Read<u32>(kNpad) == std::to_underlying(pad.style));
        CHECK(Load(entry + 16) == buttons);
        CHECK(arena->Read<i32>(entry + 24) == pad.left.x);
        CHECK(arena->Read<i32>(entry + 28) == pad.left.y);
        CHECK(arena->Read<i32>(entry + 32) == pad.right.x);
        CHECK(arena->Read<i32>(entry + 36) == pad.right.y);
        CHECK(arena->Read<u32>(entry + 40) == attributes);
        CHECK(Load(Last(kNpad + 0x1408) + 16) == buttons);
        CHECK(Load(Last(kFull + 0x5000) + 40) == 0);
        CHECK(Load(Last(kNpad + 8 * 0x5000 + 0x378) + 16) == 8);
    }
    SetIds(server, {1});
    CHECK(Load(Last(kFull + 0x5000) + 40) == 1);
    SetIds(server, {0, 11}, result::hid::kInvalidNpadId);
    SetIds(server, {0, 1, 2, 3, 4, 5, 6, 7, 0x10, 0x20, 0}, result::hid::kInvalidArraySize);
    CHECK(Load(Last(kFull + 0x5000) + 40) == 1);
    Send(server, Argument(100, 2));
    CHECK(Load(Last(kFull + 0x5000) + 40) == 0);
    SetIds(server, {0x20});
    CHECK(Load(Last(kFull + 8 * 0x5000) + 40) == 63);
    Send(server, Command(104));
    CHECK(Load(Last(kFull + 8 * 0x5000) + 40) == 0);
    Send(server, Command(103));
    CHECK(Load(Last(kFull + 8 * 0x5000) + 40) == 63);
    CheckRings();
}

TEST_CASE_METHOD(Fixture, "touch activation publishes a synthetic contact, movement and a final end sample") {
    const auto feed = RegisterFeed(registry);
    const auto server = Open();
    Map(Copy(Create(server)));
    const auto entry = [&] { return Last(kView + 0x400, 0x298); };
    input::Frame frame{};
    frame.touch = {400, 500};
    feed(frame);
    CHECK(Load(entry() + 16) == 0);
    Send(server, Command(11));
    CHECK(Load(entry() + 16) == 1);
    CHECK(Load(entry() + 32) == 1);
    CHECK(arena->Read<u32>(entry() + 40) == 400);
    CHECK(arena->Read<u32>(entry() + 44) == 500);
    frame.touch = {1280, 720};
    feed(frame);
    CHECK(Load(entry() + 32) == 0);
    CHECK(arena->Read<u32>(entry() + 40) == 1279);
    CHECK(arena->Read<u32>(entry() + 44) == 719);
    feed({});
    CHECK(Load(entry() + 32) == 2);
    feed({});
    CHECK(Load(entry() + 16) == 0);
}

TEST_CASE_METHOD(Fixture, "shape, resource and missing-method errors return no objects") {
    const auto server = Open();
    Send(server, {4, 10, 0, 0, kIn}, result::sf_hipc::kInvalidCmifRequest);
    Send(server, Command(103), result::hid::kAppletResourceNotInitialized);
    Send(server, Command(102), result::sf_hipc::kInvalidCmifRequest);
    auto event = Argument(106, 11);
    event[1] += 2;
    CHECK(Send(server, event, result::hid::kInvalidNpadId)[1] == 8);
    CHECK(Send(server, {4, 9, 0, 0, kIn, 0, 108, 0, 6})[8] == 13);
    CHECK(Send(server, {4, 8, 0, 0, kIn, 0, 203}, result::sf::kUnknownMethodId)[1] == 8);
    const auto missing = UnimplementedCalls();
    CHECK(std::ranges::find(missing, "nn::hid::IHidServer::CreateActiveVibrationDeviceList",
                            &UnimplementedCall::name) != missing.end());
}

} // namespace
} // namespace lichii::os::service::hid
