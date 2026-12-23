#pragma once

#include <bit>

#include <catch2/catch_test_macros.hpp>

#include "os/ipc/runtime.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/audio/services.hpp"

namespace lichii::os::service::audio::test {

constexpr u32 kTls = 0x10000;
constexpr u32 kIn = 0x20000;
constexpr u32 kOut = 0x30000;
constexpr u32 kPool = 0x40000;
constexpr u32 kWork = 0x200000;
using Words = std::array<u32, ipc::kServerMessageSize / 4>;

struct Cores final : CoreSet {
    void Release(Thread&) override {}
    void Acquire(Thread&) override { FAIL(); }
    void Yield(Thread&, YieldType) override { FAIL(); }
    Result Block(Thread&, std::unique_lock<std::mutex>&, Deadline) override {
        FAIL();
        return kSuccess;
    }
    void Wake(Thread&, Result) override { FAIL(); }
    void Reschedule(Thread&) override { FAIL(); }
};

struct Caller final : Thread {
    Caller(Ref<Process> owner, CoreSet& cores) : Thread(owner, cores, {.tls_address = kTls}) {}
};

struct Buffer {
    u32 address;
    u32 size;
};

struct Request {
    u32 command;
    std::vector<u32> data{};
    bool pid = false;
    std::vector<Handle> handles{};
    std::vector<Buffer> pointers{}, send{}, receive{};
    Buffer list{};

    Words Encode() const {
        Words words{};
        words[0] = 4 | static_cast<u32>(pointers.size() << 16 | send.size() << 20 | receive.size() << 24);
        u32 i = 2;
        if (pid || !handles.empty()) {
            words[1] = 1u << 31;
            words[i++] = static_cast<u32>(handles.size() << 1) | pid;
            i += pid ? 2 : 0;
            for (auto handle : handles) {
                words[i++] = handle.value;
            }
        }
        for (auto [address, size] : pointers) {
            words[i++] = size << 16;
            words[i++] = address;
        }
        for (const auto* buffers : {&send, &receive}) {
            for (auto [address, size] : *buffers) {
                words[i++] = size;
                words[i++] = address;
                ++i;
            }
        }
        const u32 count = static_cast<u32>(data.size()) + 8;
        REQUIRE(i + count + 2 <= words.size());
        words[1] |= count;
        if (list.size) {
            words[1] |= 3 << 10;
            words[i + count] = list.address;
            words[i + count + 1] = list.size << 16;
        }
        i = (i + 3) & ~3u;
        words[i] = 0x49434653;
        words[i + 2] = command;
        std::ranges::copy(data, words.begin() + i + 4);
        return words;
    }
};

struct Client {
    explicit Client(dsp::Clock clock = dsp::Clock::Manual) {
        auto space = memory::Arena::Create(32);
        REQUIRE(space);
        REQUIRE(space->Map(kTls, 0x10000, MemoryType::ThreadLocal, MemoryPermission::ReadWrite).Ok());
        REQUIRE(space->Map(kIn, 0x400000, MemoryType::Normal, MemoryPermission::ReadWrite).Ok());
        auto limits = space->Limits();
        arena = space.get();
        process = MakeRef<Process>(ProcessInfo{.id = 17, .name = "audio"}, std::move(space), limits);
        thread = MakeRef<Caller>(process, cores);
        InstallFamilies(registry);
        if (clock == dsp::Clock::Manual) {
            mixer = std::make_shared<dsp::Mixer>(
                [this](std::span<const i16> samples) {
                    std::ranges::copy(samples, pcm.begin());
                    ++blocks;
                },
                clock);
            Register(registry, mixer);
        }
        sm = process->Handles().Add(MakeRef<ipc::Session>(registry.Open("sm:", *process))).value();
        Call(sm, {0, {0, 0}, true});
    }
    ~Client() { process->Handles().Clear(); }

    Words Call(Handle handle, const Request& request, Result expected = kSuccess) {
        CAPTURE(request.command, handle.value);
        REQUIRE(arena->Write(kTls, request.Encode()));
        REQUIRE(runtime.SendSyncRequest<memory::Pins>(*thread, handle, [] { return false; }).Ok());
        const auto words = arena->Read<Words>(kTls).value();
        REQUIRE(words[4] == 0x4f434653);
        REQUIRE(words[6] == expected.raw);
        return words;
    }
    Handle Object(Handle parent, const Request& request) {
        const auto words = Call(parent, request);
        REQUIRE(words[2] == 32);
        Handle handle{words[3]};
        REQUIRE(process->Handles().Find<ipc::Session>(handle));
        return handle;
    }
    Handle Open(std::string_view name) {
        CAPTURE(name);
        Request request{1, {0, 0}};
        REQUIRE(name.size() <= 8);
        std::memcpy(request.data.data(), name.data(), name.size());
        return Object(sm, request);
    }
    Ref<Event> EventFor(Handle handle, u32 command) {
        const auto words = Call(handle, {command});
        REQUIRE(words[2] == 2);
        auto event = process->Handles().Find<Event>({words[3]});
        REQUIRE(event);
        return event;
    }
    Handle Work(u32 size, u32 offset = 0) {
        auto work = MakeRef<TransferMemory>(process, kWork + offset, size, MemoryPermission::None);
        return process->Handles().Add(work).value();
    }
    Handle Renderer(u32 version, u32 voices, u32 effects, u32 sinks, u32 mixes, u32 buffers) {
        const auto manager = Open("audren:u");
        std::vector<u32> p{48000,
                           240,
                           buffers,
                           mixes - 1,
                           voices,
                           sinks,
                           effects,
                           0,
                           0,
                           0,
                           0,
                           0,
                           0x30564552 + (version << 24)};
        const u32 size = Call(manager, {1, p})[8];
        REQUIRE(size > 0);
        REQUIRE(size % 4096 == 0);
        p.insert(p.end(), {0, size, 0, 0, 0});
        const auto work = Work(size);
        auto renderer = Object(manager, {0, p, true, {work, kCurrentProcess}});
        REQUIRE(process->Handles().Close(manager));
        REQUIRE(process->Handles().Close(work));
        return renderer;
    }

    std::array<i16, 480> pcm{};
    u32 blocks = 0;
    std::shared_ptr<dsp::Mixer> mixer;
    ServiceRegistry registry;
    ipc::Runtime runtime{{.missing = ipc::MissingCommands::Refuse}};
    Cores cores;
    Ref<Process> process;
    Ref<Caller> thread;
    memory::Arena* arena;
    Handle sm;
};

} // namespace lichii::os::service::audio::test
