// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// IPC fixture adapted from os/ipc/ipc_message.test.cpp and ScarletNX e1ceb819bd2b48d1.
#pragma once

#include <catch2/catch_test_macros.hpp>

#include "os/ipc/runtime.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/fs/register.hpp"

namespace lichii::os::service::fs::test {

constexpr u32 kTls = 0x10000;
constexpr u32 kPath = 0x20000;
constexpr u32 kBuffer = 0x30000;
constexpr u32 kLength = 16 * 1024 * 1024;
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
    explicit Request(u32 id, u32 raw_words = 0) : words{4, 8 + raw_words}, command(id) {}

    Request& Path(std::string_view value) {
        paths[paths_used] = value;
        words[0] += 1 << 16;
        words[2 + paths_used * 2] = (0x301u << 16) | paths_used;
        words[3 + paths_used * 2] = kPath + paths_used * 0x400;
        ++paths_used;
        start = paths_used == 1 ? 4 : 8;
        return *this;
    }
    Request& Map(u32 size, bool input = false) {
        words[0] |= input ? 1 << 20 : 1 << 24;
        words[2] = size;
        words[3] = kBuffer;
        words[4] = 1;
        start = 8;
        return *this;
    }
    Request& Pid() {
        words[1] |= 1u << 31;
        words[2] = 1;
        start = 8;
        return *this;
    }
    Request& Arg(u32 word, const auto& value) {
        std::memcpy(&words[start + 4 + word], &value, sizeof(value));
        return *this;
    }
    Words words;
    u32 command;
    u32 start = 4;
    std::array<std::string_view, 2> paths{};
    u32 paths_used = 0;
};

struct Client {
    explicit Client(Mounts mounts = {}, u64 program = 42) {
        auto arena = memory::Arena::Create(32);
        REQUIRE(arena);
        REQUIRE(arena->Map(kTls, 65536, MemoryType::ThreadLocal, MemoryPermission::ReadWrite).Ok());
        REQUIRE(arena->Map(kPath, 65536 + kLength, MemoryType::Normal, MemoryPermission::ReadWrite).Ok());
        auto limits = arena->Limits();
        buffer = {arena->Access(kBuffer, kLength, MemoryPermission::ReadWrite), kLength};
        process = MakeRef<Process>(ProcessInfo{.id = 81, .program_id = program, .name = "fixture"},
                                   std::move(arena), std::move(limits));
        thread = MakeRef<Caller>(process, cores);
        InstallFamilies(registry);
        if (mounts.sd || mounts.romfs || !mounts.save_root.empty()) {
            Register(registry, std::move(mounts));
        }
        proxy = Service("fsp-srv");
        Send(proxy, Request(1, 2).Pid());
    }

    Handle Service(std::string_view name) {
        const auto sm = process->Handles().Add(MakeRef<ipc::Session>(registry.Open("sm:", *process))).value();
        std::array<u8, 8> key{};
        REQUIRE(name.size() <= key.size());
        std::ranges::copy(name, key.begin());
        const auto handle = Object(sm, Request(1, 2).Arg(0, key));
        Close(sm);
        return handle;
    }

    Words Exchange(Handle handle, Request request, u32 domain_id = 0) {
        for (u32 i = 0; i < request.paths_used; ++i) {
            std::array<u8, 0x301> path{};
            REQUIRE(request.paths[i].size() <= path.size());
            std::ranges::copy(request.paths[i], path.begin());
            REQUIRE(process->Memory().Write(kPath + i * 0x400, path));
        }
        request.words[request.start] = 0x49434653;
        request.words[request.start + 2] = request.command;
        if (domain_id) {
            const auto at = request.start;
            const auto payload = (request.words[1] & 0x3ff) - 4;
            std::memmove(&request.words[at + 4], &request.words[at], payload * 4);
            request.words[1] += 4;
            request.words[at] = (payload << 18) | 1;
            request.words[at + 1] = domain_id;
            request.words[at + 2] = 0;
            request.words[at + 3] = 0;
        }
        REQUIRE(process->Memory().Write(kTls, request.words));
        const auto sent = runtime.SendSyncRequest<memory::Pins>(*thread, handle, [] { return false; });
        REQUIRE(sent.Ok());
        return process->Memory().Read<Words>(kTls).value();
    }
    Words Send(Handle handle, Request request, Result expected = kSuccess) {
        const auto words = Exchange(handle, request);
        CAPTURE(request.command, handle.value);
        REQUIRE(words[4] == 0x4F434653);
        REQUIRE(words[6] == expected.raw);
        if (!expected.Ok()) {
            REQUIRE(words[1] == 8);
        }
        return words;
    }
    Words Domain(Handle handle, u32 id, Request request) {
        const auto words = Exchange(handle, request, id);
        CAPTURE(id, request.command);
        REQUIRE(words[8] == 0x4F434653);
        REQUIRE(words[10] == 0);
        return words;
    }
    Handle Object(Handle handle, Request request) {
        const auto words = Send(handle, request);
        REQUIRE(words[2] == 32);
        REQUIRE(process->Handles().Find<ipc::Session>({words[3]}));
        return {words[3]};
    }
    i64 Number(Handle handle, Request request) {
        const auto words = Send(handle, request);
        REQUIRE(words[1] == 10);
        i64 result;
        std::memcpy(&result, &words[8], sizeof(result));
        return result;
    }
    void Close(Handle handle) { REQUIRE(process->Handles().Close(handle)); }
    void Create(Handle fs, std::string_view path, i64 size) {
        Send(fs, Request(0, 4).Path(path).Arg(2, size));
    }
    Handle Open(Handle fs, std::string_view path, u32 mode) {
        return Object(fs, Request(8, 1).Path(path).Arg(0, mode));
    }
    void Write(Handle handle, i64 offset, u32 size) {
        Send(handle, Request(1, 6).Map(size, true).Arg(2, offset).Arg(4, i64{size}));
    }
    i64 Read(Handle handle, i64 offset, u32 size) {
        return Number(handle, Request(0, 6).Map(size).Arg(2, offset).Arg(4, i64{size}));
    }

    ServiceRegistry registry;
    ipc::Runtime runtime{{.missing = ipc::MissingCommands::Refuse}};
    Cores cores;
    Ref<Process> process;
    Ref<Caller> thread;
    std::span<u8> buffer;
    Handle proxy;
};

} // namespace lichii::os::service::fs::test
