// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from Amberlith source/tests/t_service.c at 21c75b5ff574a4b7c596721ba36cef27c5da12e2.
#include "os/service/am/register.hpp"

#include <bit>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"
#include "os/ipc/runtime.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/am/am.results.hpp"

namespace lichii::os::service::am {
namespace {

constexpr u32 kIn = 0x49434653;
constexpr u32 kOut = 0x4f434653;
constexpr u32 kTls = 0x10000;
constexpr u32 kBuffer = 0x20000;
using Words = std::array<u32, 64>;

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

struct Request {
    std::vector<u32> raw{};
    u32 object = 0;
    bool pid = false;
    std::optional<Handle> copy{};
    u32 write = 0;
    u32 read = 0;
};

struct Fixture {
    Fixture() {
        auto arena = memory::Arena::Create(32);
        REQUIRE(arena);
        REQUIRE(arena->Map(kTls, 0x10000, MemoryType::ThreadLocal, MemoryPermission::ReadWrite).Ok());
        REQUIRE(arena->Map(kBuffer, 0x10000, MemoryType::Normal, MemoryPermission::ReadWrite).Ok());
        auto limits = arena->Limits();
        process = MakeRef<Process>(ProcessInfo{.id = 81, .name = "applet"}, std::move(arena), limits);
        thread = MakeRef<Client>(process, cores);
        InstallFamilies(registry);
    }
    ~Fixture() { process->Handles().Clear(); }
    Words Send(Handle target, const Words& words) {
        REQUIRE(process->Memory().Write(kTls, words));
        REQUIRE(runtime.SendSyncRequest<memory::Pins>(*thread, target, [] { return false; }).Ok());
        return process->Memory().Read<Words>(kTls).value();
    }
    Handle Lookup(std::string_view name) {
        REQUIRE(name.size() <= 8);
        Words get{4, 10, 0, 0, kIn, 0, 1};
        std::memcpy(get.data() + 8, name.data(), name.size());
        const Words reply = Send(sm, get);
        REQUIRE(reply[6] == 0);
        REQUIRE(reply[2] == 0x20);
        const Handle handle{reply[3]};
        const auto service = thread->Find<ipc::Session>(handle);
        REQUIRE(service);
        REQUIRE_FALSE(service->Root().Info().stand_in);
        return handle;
    }
    void Connect() {
        sm = process->Handles().Add(MakeRef<ipc::Session>(registry.Open("sm:", *process))).value();
        REQUIRE(Send(sm, {4, 0x8000000a, 1, 0, 0, 0, 0, 0, kIn})[6] == 0);
        session = Lookup("appletOE");
        REQUIRE(Send(session, {5, 8, 0, 0, kIn}) == Words{0, 9, 0, 0, kOut, 0, 0, 0, 1});
    }
    Words Call(u32 target, u32 cmd, const Request& in = {}, Result expected = kSuccess) {
        CAPTURE(target, cmd, expected.raw);
        Words request{4, 12 + static_cast<u32>(in.raw.size()) + (in.object ? 1u : 0u)};
        u32 at = 2;
        if (in.copy) {
            request[1] |= 1u << 31;
            request[at++] = 2u + in.pid;
            if (in.pid) {
                at += 2;
            }
            request[at++] = in.copy->value;
        }
        if (in.write) {
            request[0] |= 0x110000;
            request[at++] = in.write << 16;
            request[at++] = kBuffer;
            at += 3;
        }
        if (in.read) {
            request[0] |= 0x1000000;
            at += 3;
            request[1] |= 3 << 10;
            const u32 list = at + (request[1] & 0x3ff);
            request[list] = kBuffer;
            request[list + 1] = in.read << 16;
        }
        at = (at + 3) & ~3u;
        const auto size = 16 + static_cast<u32>(in.raw.size()) * 4;
        request[at] = 1u | (in.object ? 0x100u : 0u) | (size << 16);
        request[at + 1] = target;
        request[at + 4] = kIn;
        request[at + 6] = cmd;
        std::ranges::copy(in.raw, request.begin() + at + 8);
        if (in.object) {
            request[at + 8 + in.raw.size()] = in.object;
        }
        const auto reply = Send(session, request);
        REQUIRE(reply[8] == kOut);
        REQUIRE(reply[10] == expected.raw);
        if (!expected.Ok()) {
            CHECK(reply[4] == 0);
            CHECK(reply[1] == 12);
        }
        return reply;
    }
    u32 Open(u32 target, u32 cmd, const Request& in = {}) {
        const auto reply = Call(target, cmd, in);
        REQUIRE(reply[4] == 1);
        REQUIRE(reply[12] != 0);
        return reply[12];
    }
    void Close(u32 id) {
        REQUIRE(Send(session, {4, 8, 0, 0, 2, id}) == Words{0, 12, 0, 0, 0, 0, 0, 0, kOut});
    }
    Ref<Event> EventCopy(u32 target, u32 cmd) {
        const auto reply = Call(target, cmd);
        REQUIRE(reply[2] == 2);
        const Handle handle{reply[3]};
        auto event = thread->Find<Event>(handle);
        REQUIRE(event);
        REQUIRE(process->Handles().Close(handle));
        return event;
    }
    void Boot() {
        Connect();
        const auto before = UnimplementedCalls();
        proxy = Open(1, 0, {.raw = {0, 0}, .pid = true, .copy = kCurrentProcess});
        functions = Open(proxy, 20);
        creator = Open(proxy, 11);
        common = Open(proxy, 0);
        self = Open(proxy, 1);
        window = Open(proxy, 2);
        REQUIRE(Call(window, 1)[12] == 81);
        audio = Open(proxy, 3);
        display = Open(proxy, 4);
        debug = Open(proxy, 1000);
        CHECK_FALSE(EventCopy(self, 91)->IsSignaled());
        messages = EventCopy(common, 0);
        REQUIRE(Call(common, 9)[12] == 1);
        Call(window, 10);
        Call(self, 13, {{0x10000}});
        Call(self, 16, {{0}});
        CHECK(Call(functions, 40)[12] == 1);
        CHECK(Call(common, 5)[12] == 0);
        CHECK(Call(common, 6)[12] == 0);
        Call(self, 11, {{1}});
        Call(self, 12, {{1}});
        CHECK(UnimplementedCalls() == before);
    }
    u32 Store(std::span<const u8> bytes) {
        const u32 size = static_cast<u32>(bytes.size());
        const auto storage = Open(creator, 10, {{size, 0}});
        const auto accessor = Open(storage, 0);
        CHECK(Call(accessor, 0)[12] == size);
        std::ranges::copy(bytes, process->Memory().Access(kBuffer, size, MemoryPermission::Write));
        Call(accessor, 10, {.raw = {0, 0}, .write = size});
        Close(accessor);
        return storage;
    }
    std::vector<u8> Read(u32 storage, u32 size, u32 offset = 0) {
        const auto accessor = Open(storage, 0);
        auto* start = process->Memory().Access(kBuffer, size, MemoryPermission::ReadWrite);
        std::fill_n(start, size, 0xee);
        Call(accessor, 11, {.raw = {offset, 0}, .read = size});
        Close(accessor);
        return {start, start + size};
    }
    void Push(u32 target, u32 command, u32 storage) {
        Call(target, command, {.object = storage});
        Close(storage);
    }

    ServiceRegistry registry;
    ipc::Runtime runtime{{.missing = ipc::MissingCommands::Refuse}};
    Cores cores;
    Ref<Process> process;
    Ref<Client> thread;
    Handle sm{};
    Handle session{};
    Ref<Event> messages;
    u32 proxy{}, functions{}, creator{}, common{}, self{}, window{}, audio{}, display{}, debug{};
};

TEST_CASE_METHOD(Fixture, "appletOE: libnx application startup and NRO cleanup over CMIF") {
    Boot();
    CHECK(Call(functions, 40)[12] == 0);
    Call(self, 13, {{0x101}});
    Call(self, 16, {{0}});
    for (auto id : {debug, display, audio, window, self, common, creator, functions, proxy}) {
        Close(id);
    }
    CHECK(process->Handles().Count() == 2);
    REQUIRE(process->Handles().Close(session));
}

TEST_CASE_METHOD(Fixture, "appletOE: reject absent process and unknown commands in strict mode") {
    Connect();
    Call(1, 0, {.raw = {0, 0}, .pid = true, .copy = Handle{}}, result::svc::kInvalidHandle);
    Call(1, 0, {.raw = {0, 0}, .pid = true, .copy = kCurrentThread}, result::svc::kInvalidHandle);
    Call(1, 0, {.raw = {0, 0}, .copy = kCurrentProcess}, result::sf_hipc::kInvalidCmifRequest);
    Call(1, 999, {}, result::sf::kUnknownMethodId);
}

TEST_CASE_METHOD(Fixture, "am: application functions retain synthetic account save sizes") {
    Boot();
    Call(functions, 20, {{1, 0, 0, 0}});
    const Request account{{1, 0, 1, 0, 0, 0}};
    const auto before = Call(functions, 26, account);
    const auto normal = before[12] + 0x100000;
    const auto journal = before[14] + 0x100000;
    CHECK(Call(functions, 25, {{1, 0, 1, 0, 0, 0, normal, 0, journal, 0}})[12] == 0);
    const auto after = Call(Open(proxy, 20), 26, account);
    CHECK(after[12] == normal);
    CHECK(after[14] == journal);
    Call(functions, 26, {{1, 0, 2, 0, 0, 0}}, result::am::kNotAvailable);
    Call(functions, 25, {{1, 0, 1, 0, 0, 0, 0, 0, 0, 0}}, result::am::kNotAvailable);
}

TEST_CASE_METHOD(Fixture, "am-state and am-mode: handheld focus, logo queue, VR and region") {
    Boot();
    const auto display_size = Call(common, 60);
    CHECK(display_size[12] == 1280);
    CHECK(display_size[13] == 720);
    CHECK_FALSE(messages->IsSignaled());
    Call(common, 130);
    CHECK(messages->IsSignaled());
    CHECK(Call(common, 1)[12] == 95);
    CHECK_FALSE(messages->IsSignaled());
    Call(common, 1, {}, result::am::kNoMessages);
    CHECK(Call(common, 300)[12] == 1);
    CHECK(Call(common, 8)[12] == 0);
    CHECK(Call(common, 55)[12] == 0);
    Call(common, 1000);
    CHECK(Call(common, 1002)[12] == 1);
    CHECK(Call(common, 50)[12] == 0);
    Call(common, 1001);
    CHECK(Call(common, 1002)[12] == 0);
    Call(common, 53);
    CHECK(Call(common, 50)[12] == 1);
    Call(common, 54);
    CHECK(Call(common, 50)[12] == 0);
}

TEST_CASE_METHOD(Fixture, "am-self: set, read and restore the idle and sleep settings") {
    Boot();
    for (u32 get : {63u, 69u}) {
        const auto before = Call(self, get)[12];
        Call(self, get - 1, {{before ^ 1}});
        CHECK(Call(Open(proxy, 1), get)[12] == (before ^ 1));
        Call(self, get - 1, {{before}});
        CHECK(Call(self, get)[12] == before);
    }
}

TEST_CASE_METHOD(Fixture, "am-self: managed layer IDs stay below VI's range across sessions") {
    Boot();
    const auto single = Call(self, 40);
    CHECK(single[1] == 14);
    CHECK(single[12] == 1);
    CHECK(single[13] == 0);
    const auto pair = Call(Open(proxy, 1), 44);
    CHECK(pair[1] == 16);
    CHECK(pair[12] == 2);
    CHECK(pair[13] == 0);
    CHECK(pair[14] == 3);
    CHECK(pair[15] == 0);
    Boot();
    CHECK(Call(self, 40)[12] == 4);
    for (u32 id = 5; id < 0xffff; id += 2) {
        const auto layers = Call(self, 44);
        REQUIRE(layers[12] == id);
        REQUIRE(layers[14] == id + 1);
    }
    Call(self, 44, {}, result::am::kNotAvailable);
    CHECK(Call(self, 40)[12] == 0xffff);
    Call(self, 40, {}, result::am::kNotAvailable);
}

TEST_CASE_METHOD(Fixture, "am-functions: desired language, startup events and empty channels") {
    Boot();
    const auto language = Call(functions, 21);
    CHECK(std::memcmp(language.data() + 12, "en-US\0\0", 8) == 0);
    for (u32 cmd : {130u, 140u, 150u, 160u}) {
        CHECK_FALSE(EventCopy(functions, cmd)->IsSignaled());
    }
    Call(functions, 141, {}, result::am::kNotAvailable);
    Call(functions, 151, {}, result::am::kNotAvailable);
    Call(functions, 1, {{1}}, result::am::kNotAvailable);
}

TEST_CASE_METHOD(Fixture, "am-audio: expected volumes and immediate main volume change") {
    Boot();
    const auto main = Call(audio, 1)[12];
    const auto library = Call(audio, 2)[12];
    const auto half = std::bit_cast<u32>(0.5f);
    const auto quarter = std::bit_cast<u32>(0.25f);
    Call(audio, 0, {{half, quarter}});
    CHECK(Call(audio, 1)[12] == half);
    CHECK(Call(audio, 2)[12] == quarter);
    Call(audio, 3, {{quarter, 0, 0, 0}});
    Call(audio, 4, {{half}});
    CHECK(Call(audio, 1)[12] == quarter);
    Call(audio, 0, {{main, library}});
    CHECK(Call(audio, 1)[12] == main);
    CHECK(Call(audio, 2)[12] == library);
}

TEST_CASE_METHOD(Fixture, "am-storage: offsets, bounds and a shared backing across accessors") {
    Boot();
    const auto storage = Open(creator, 10, {{0x40, 0}});
    const auto accessor = Open(storage, 0);
    CHECK(Call(accessor, 0)[12] == 0x40);
    const std::vector<u8> data(16, 0xab);
    std::ranges::copy(data, process->Memory().Access(kBuffer, 16, MemoryPermission::Write));
    Call(accessor, 10, {.raw = {0x20, 0}, .write = 16});
    CHECK(Read(storage, 16, 0x20) == data);
    Call(accessor, 10, {.raw = {0x38, 0}, .write = 16}, result::am::kOutOfBounds);
    Call(accessor, 11, {.raw = {0x38, 0}, .read = 16}, result::am::kOutOfBounds);
    Call(accessor, 11, {.raw = {~0u, ~0u}, .read = 16}, result::am::kOutOfBounds);
    CHECK(Read(storage, 8, 0x38) == std::vector<u8>(8));
    Call(creator, 10, {{~0u, 0x7fffffff}}, result::am::kMemoryAllocationFailed);
    Call(creator, 10, {{~0u, ~0u}}, result::am::kMemoryAllocationFailed);
}

TEST_CASE_METHOD(Fixture, "am-channel: retain after sender closes, pop last first, clear") {
    Boot();
    const std::vector<u8> first(16, 1);
    const std::vector<u8> second(16, 2);
    Push(functions, 122, Store(first));
    CHECK(Read(Open(functions, 1, {{1}}), 16) == first);
    Call(functions, 1, {{1}}, result::am::kNotAvailable);
    Push(functions, 122, Store(first));
    Push(functions, 122, Store(second));
    CHECK(Read(Open(functions, 1, {{1}}), 16) == second);
    Call(functions, 121);
    Call(functions, 1, {{1}}, result::am::kNotAvailable);
    CHECK(Call(functions, 123)[12] == ~0u);
}

TEST_CASE_METHOD(Fixture, "am-storage: release the budget only when the last accessor closes") {
    Boot();
    const auto storage = Open(creator, 10, {{16 * 1024 * 1024, 0}});
    const auto accessor = Open(storage, 0);
    Close(storage);
    Call(creator, 10, {{1, 0}}, result::am::kMemoryAllocationFailed);
    Close(accessor);
    Close(Open(creator, 10, {{1, 0}}));
}

TEST_CASE_METHOD(Fixture, "am-lock: non-recursive HOME lock, explicit event clear and unlock signal") {
    Boot();
    for (u32 lock : {Open(common, 30), Open(common, 31, {{0}})}) {
        const auto free = EventCopy(lock, 3);
        CHECK(free->IsSignaled());
        CHECK(Call(lock, 4)[12] == 0);
        const auto acquired = Call(lock, 1, {{0}});
        CHECK(acquired[12] == 1);
        CHECK(acquired[3] == 0);
        CHECK(Call(lock, 4)[12] == 1);
        CHECK(free->IsSignaled());
        CHECK(Call(lock, 1, {{0}})[12] == 0);
        free->Clear();
        CHECK_FALSE(free->IsSignaled());
        Call(lock, 2);
        CHECK(free->IsSignaled());
        CHECK(Call(lock, 4)[12] == 0);
    }
}

struct FakeFrontend final : applet::Frontend {
    std::optional<std::u16string> EnterText(const applet::Keyboard& request) override {
        keyboard = request;
        return text;
    }
    std::optional<applet::Selection> SelectControllers(const applet::Controllers& request) override {
        controllers = request;
        return selection;
    }
    std::optional<applet::Keyboard> keyboard;
    std::optional<applet::Controllers> controllers;
    std::optional<std::u16string> text;
    std::optional<applet::Selection> selection;
};

void Set(std::vector<u8>& bytes, std::size_t at, u32 word) {
    std::memcpy(bytes.data() + at, &word, sizeof(word));
}

struct Applets : Fixture {
    Applets() {
        Register(registry, frontend);
        Boot();
        REQUIRE(EventCopy(self, 9)->IsSignaled());
    }

    void Create(u32 id, u32 version) {
        holder = Open(creator, 0, {{id, 0}});
        changed = EventCopy(holder, 0);
        ready = EventCopy(holder, 105);
        CHECK_FALSE(changed->IsSignaled());
        CHECK_FALSE(ready->IsSignaled());
        CHECK(Call(holder, 1)[12] == 0);
        CHECK(Call(holder, 120)[12] == id);
        Call(holder, 30, {}, result::am::kNotAvailable);
        std::vector<u8> args(32);
        Set(args, 0, 1);
        Set(args, 4, 32);
        Set(args, 8, version);
        Push(holder, 100, Store(args));
    }
    std::vector<u8> Launch(u32 size) {
        Call(holder, 10);
        CHECK(changed->IsSignaled());
        CHECK(ready->IsSignaled());
        CHECK_FALSE(EventCopy(holder, 106)->IsSignaled());
        CHECK(Call(holder, 1)[12] == 1);
        Call(holder, 30);
        const auto output = Open(holder, 101);
        CHECK_FALSE(ready->IsSignaled());
        Call(holder, 101, {}, result::am::kNotAvailable);
        Call(holder, 10, {}, result::am::kNotAvailable);
        Close(holder);
        return Read(output, size);
    }
    void Keyboard(u32 initial_offset = 0x14) {
        Create(0x11, 0x8000d);
        std::vector<u8> config(0x4c8);
        Set(config, 0x24, 'A');
        Set(config, 0x3ac, 12);
        Set(config, 0x3b0, 2);
        Set(config, 0x3c0, initial_offset);
        Set(config, 0x3c4, 3);
        Push(holder, 100, Store(config));
        constexpr u32 work = kBuffer + 0x2000;
        REQUIRE(process->Memory().Write(work + 0x14, std::array<char16_t, 3>{u'O', u'l', u'd'}));
        const auto transfer =
            process->Handles()
                .Add(MakeRef<TransferMemory>(process, work, 0x1000u, MemoryPermission::None))
                .value();
        Call(creator, 11, {.raw = {1, 0, 0x2000, 0}, .copy = transfer}, result::am::kOutOfBounds);
        const auto storage = Open(creator, 11, {.raw = {1, 0, 0x1000, 0}, .copy = transfer});
        REQUIRE(process->Handles().Close(transfer));
        Push(holder, 100, storage);
    }
    void Controllers(bool single = false) {
        Create(0x0c, 8);
        std::vector<u8> options(20);
        std::vector<u8> args(0x430);
        Set(options, 0, 20);
        Set(options, 4, static_cast<u32>(args.size()));
        Set(options, 12, 7);
        args[0] = single ? 2 : 1;
        args[1] = 4;
        args[5] = single;
        Push(holder, 100, Store(options));
        Push(holder, 100, Store(args));
    }
    std::shared_ptr<FakeFrontend> frontend = std::make_shared<FakeFrontend>();
    u32 holder{};
    Ref<Event> changed;
    Ref<Event> ready;
};

TEST_CASE_METHOD(Applets, "foreground keyboard: UTF-16 input from transfer memory and fixture output") {
    Keyboard();
    frontend->text = u"New\u00e9";
    const auto output = Launch(4 + 0x7d4);
    REQUIRE(frontend->keyboard);
    CHECK(frontend->keyboard->header == u"A");
    CHECK(frontend->keyboard->initial == u"Old");
    CHECK(frontend->keyboard->minimum == 2);
    CHECK(frontend->keyboard->maximum == 12);
    CHECK(output[0] == 0);
    CHECK(std::memcmp(output.data() + 4, u"New\u00e9", 10) == 0);
}

TEST_CASE_METHOD(Applets, "foreground keyboard: cancellation and malformed inputs") {
    SECTION("frontend cancels") {
        Keyboard();
        CHECK(Launch(4)[0] == 1);
    }
    SECTION("out of bounds initial text never reaches the frontend") {
        Keyboard(~0u);
        Call(holder, 10, {}, result::am::kNotAvailable);
        CHECK_FALSE(frontend->keyboard);
        CHECK_FALSE(ready->IsSignaled());
    }
    SECTION("frontend exceeds requested length") {
        Keyboard();
        frontend->text = std::u16string(13, u'x');
        Call(holder, 10, {}, result::am::kNotAvailable);
        CHECK_FALSE(ready->IsSignaled());
    }
}

TEST_CASE_METHOD(Applets, "foreground controller support: player count, selected id and cancel") {
    Controllers();
    SECTION("fixture selects two players") {
        frontend->selection = applet::Selection{2, 3};
        CHECK(Launch(12) == std::vector<u8>{2, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0});
    }
    SECTION("fixture cancels") {
        CHECK(Launch(12)[8] == 2);
    }
    REQUIRE(frontend->controllers);
    CHECK(frontend->controllers->minimum == 1);
    CHECK(frontend->controllers->maximum == 4);
    CHECK(frontend->controllers->styles == 7);
    CHECK_FALSE(frontend->controllers->single);
}

TEST_CASE_METHOD(Applets, "foreground controller support: single mode overrides multiplayer bounds") {
    Controllers(true);
    frontend->selection = applet::Selection{1, 0};
    CHECK(Launch(12)[0] == 1);
    REQUIRE(frontend->controllers);
    CHECK(frontend->controllers->single);
    CHECK(frontend->controllers->minimum == 1);
    CHECK(frontend->controllers->maximum == 1);
}

TEST_CASE_METHOD(Applets, "holder cancellation completes without frontend or output") {
    Create(0x0c, 8);
    Call(holder, 10, {}, result::am::kNotAvailable);
    CHECK_FALSE(changed->IsSignaled());
    Call(holder, 20);
    Call(holder, 25);
    CHECK(changed->IsSignaled());
    CHECK(Call(holder, 1)[12] == 1);
    Call(holder, 30, {}, result::am::kCanceled);
    Call(holder, 101, {}, result::am::kNotAvailable);
    CHECK_FALSE(frontend->controllers);
}

TEST_CASE_METHOD(Fixture, "appletOE: no implicit UI choices without a frontend") {
    Boot();
    Call(creator, 0, {{0x11, 0}}, result::am::kNotAvailable);
    Call(creator, 0, {{0x0c, 0}}, result::am::kNotAvailable);
}

} // namespace
} // namespace lichii::os::service::am
