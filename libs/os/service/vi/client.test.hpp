// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Adapted from os/service/fs/client.test.hpp and ScarletNX e1ceb819bd2b48d1.
#pragma once

#include <catch2/catch_test_macros.hpp>

#include "os/ipc/runtime.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/family.hpp"

namespace lichii::os::service::display_test {

constexpr u32 kTls = 0x10000;
constexpr u32 kIn = 0x20001;
constexpr u32 kOut = 0x21003;
constexpr u32 kExtra = 0x22005;
constexpr u32 kBacking = 0x30000;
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

struct Request {
    explicit Request(u32 command, u32 raw_words = 0) : id(command), words{4, 8 + raw_words} {}
    Request& Special(bool pid, std::initializer_list<Handle> copies = {}) {
        words[1] |= 1u << 31;
        words[pos++] = static_cast<u32>(pid) | (static_cast<u32>(copies.size()) << 1);
        if (pid) {
            pos += 2;
        }
        for (auto handle : copies) {
            words[pos++] = handle.value;
        }
        return *this;
    }
    Request& Pointer(u32 address = 0, u32 size = 0) {
        words[0] += 1 << 16;
        words[pos++] = size << 16;
        words[pos++] = address;
        return *this;
    }
    Request& Map(u32 address, u32 size, bool input = false) {
        words[0] += input ? 1 << 20 : 1 << 24;
        words[pos++] = size;
        words[pos++] = address;
        words[pos++] = 0;
        return *this;
    }
    Request& Receive(u32 address, u32 size) {
        const auto end = pos + (words[1] & 0x3ff);
        words[1] |= 3 << 10;
        words[end] = address;
        words[end + 1] = size << 16;
        return *this;
    }
    u32 Start() const { return (pos + 3) & ~3u; }
    Request& Arg(u32 index, const auto& value) {
        std::memcpy(&words[Start() + 4 + index], &value, sizeof(value));
        return *this;
    }
    u32 id;
    Words words;
    u32 pos = 2;
};

struct Client {
    Client() {
        auto arena = memory::Arena::Create(32);
        REQUIRE(arena);
        REQUIRE(arena->Map(kTls, 65536, MemoryType::ThreadLocal, MemoryPermission::ReadWrite).Ok());
        REQUIRE(arena->Map(0x20000, 2 * 65536, MemoryType::Normal, MemoryPermission::ReadWrite).Ok());
        auto limits = arena->Limits();
        process =
            MakeRef<Process>(ProcessInfo{.id = 81, .name = "fixture"}, std::move(arena), std::move(limits));
        thread = MakeRef<Caller>(process, cores);
        InstallFamilies(registry);
    }
    ~Client() { process->Handles().Clear(); }

    Words Send(Handle handle, Request request, Result expected = kSuccess, Result kernel = kSuccess) {
        CAPTURE(request.id, handle.value);
        request.words[request.Start()] = 0x49434653;
        request.words[request.Start() + 2] = request.id;
        REQUIRE(process->Memory().Write(kTls, request.words));
        const auto rc = runtime.SendSyncRequest<memory::Pins>(*thread, handle, [] { return false; });
        REQUIRE(rc.raw == kernel.raw);
        const auto reply = process->Memory().Read<Words>(kTls).value();
        if (kernel.Ok()) {
            REQUIRE(reply[4] == 0x4f434653);
            REQUIRE(reply[6] == expected.raw);
        } else {
            REQUIRE(request.words == reply);
        }
        return reply;
    }
    Handle Object(Handle parent, Request request) {
        const auto reply = Send(parent, request);
        REQUIRE(reply[2] == 32);
        REQUIRE(process->Handles().Find<ipc::Session>({reply[3]}));
        return {reply[3]};
    }
    Handle Service(std::string_view name) {
        auto sm = process->Handles().Add(MakeRef<ipc::Session>(registry.Open("sm:", *process))).value();
        std::array<u8, 8> key{};
        REQUIRE(name.size() <= key.size());
        std::ranges::copy(name, key.begin());
        auto result = Object(sm, Request(1, 2).Arg(0, key));
        REQUIRE(process->Handles().Close(sm));
        return result;
    }
    Ref<Event> GetEvent(Handle parent, Request request) {
        const auto reply = Send(parent, request);
        REQUIRE(reply[2] == 2);
        auto event = process->Handles().Find<Event>({reply[3]});
        REQUIRE(event);
        return event;
    }

    ServiceRegistry registry;
    ipc::Runtime runtime{{.missing = ipc::MissingCommands::Refuse}};
    Cores cores;
    Ref<Process> process;
    Ref<Caller> thread;
};

} // namespace lichii::os::service::display_test
