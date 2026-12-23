// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Amberlith contributors
#include <algorithm>
#include <bit>
#include <deque>
#include <fstream>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"
#include "cpu/core/process.hpp"
#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/guest/guest.hpp"
#include "gpu/nvn/recorder/return.hpp"
#include "os/kernel/memory/memory.hpp"

namespace lichii::gpu::nvn::test {

using P = os::MemoryPermission;
using T = os::MemoryType;
constexpr u64 kCaller = 0x10000, kCode = 0x20000, kData = 0x30000, kStack = 0x60000;
constexpr u64 kDevice = kData, kBuilder = kData + 0x4000, kName = kData + 0x5000;
constexpr u64 kQueue = kData + 0x8000, kCommand = kData + 0xc000, kSync = kData + 0xd000;

constexpr u64 kGpu = 0x100000000, kUpload = kData + 0x20000;

struct Trace final : Renderer, Mappings {
    os::memory::Arena* arena{};
    bool keep_pins{true};
    u64 pool_spacing{};
    bool unavailable{};
    std::weak_ptr<const void> staging;
    u64 generation{1};
    std::vector<BufferRange> copies;
    std::deque<Submission> issued;
    std::vector<Submission> completed;
    std::vector<f32> depths;
    u32 barriers{}, waits{}, signals{};

    void Submit(Submission submission) override { issued.push_back(submission); }
    void Barrier(Submission, BarrierKind) override { ++barriers; }
    void Wait(Submission, SyncpointId, u64) override { ++waits; }
    void Signal(Submission, SyncpointId, u64) override { ++signals; }
    void Clear(const DrawState& state, const ClearCall& call) override {
        if (state.depth && state.depth->format == Format::D32Float) {
            depths.push_back(std::get<gpu::ClearDepthStencil>(call.value).depth.value());
        }
    }
    void Map(PoolId, GuestRange) override { FAIL(); }
    void LandWrites(GuestRange) override { FAIL(); }
    void WillRead(GuestRange) override { FAIL(); }
    void Unmap(GuestRange) override { FAIL(); }
    void Draw(const DrawState&, const DrawCall&) override { FAIL(); }
    void Dispatch(const DispatchState&) override { FAIL(); }
    void Copy(const CopyCall& call) override {
        const auto source = std::get<BufferRange>(call.source);
        copies.push_back(std::get<BufferRange>(call.destination));
        CHECK(source.pool == PoolId{99});
        CHECK(source.size == 4);
        CHECK(arena->Read<u32>(kUpload) == 0x12345678);
    }
    void Present(const PresentCall&) override { FAIL(); }
    void RejectShader(ShaderHash, bool) override { FAIL(); }
    std::expected<Capture, std::string> CaptureFrame(CaptureKind) override {
        return std::unexpected("no frame");
    }
    std::optional<Pinned<u64>> MapPool(const Pool& pool) override {
        auto owner = std::make_shared<os::memory::Pins>(*arena);
        const auto storage = pool.description.storage;
        if (keep_pins && !owner->Access(storage.address, storage.size, P::ReadWrite)) {
            return {};
        }
        return Pinned<u64>{kGpu + (static_cast<u64>(pool.id) - 1) * pool_spacing, owner};
    }
    std::optional<Pinned<UploadSpace>> ReserveUpload(u64 size) override {
        if (!staging.expired() || size > arena->HostPage()) {
            return {};
        }
        auto owner = std::make_shared<os::memory::Pins>(*arena);
        auto* bytes = owner->Access(kUpload, size, P::ReadWrite);
        if (!bytes) {
            return {};
        }
        staging = owner;
        return Pinned<UploadSpace>{{PoolId{99}, 0, std::as_writable_bytes(std::span{bytes, size})}, owner};
    }
    std::optional<BufferRange> Resolve(PoolId id, u64 offset, u64 size) override {
        if (unavailable) {
            return {};
        }
        return BufferRange{id, offset, size, generation};
    }
};

struct Machine final : cpu::Host, Memory::Mapping {
    std::unique_ptr<os::memory::Arena> arena = os::memory::Arena::Create(32, {.direct_cpu = true});
    std::optional<os::memory::Pins> pins;
    Trace trace;
    Guest guest{kCode, 8, {0, {}, this}, trace, trace};
    Inputs inputs{};
    std::unique_ptr<cpu::RecompiledProcess> process;
    std::unique_ptr<cpu::Thread> thread;
    std::vector<Function> calls;
    std::optional<Error> error;
    std::optional<Wait> wait;
    std::optional<cpu::Exception> fault;
    bool returned{};

    std::span<std::byte> Pin(GuestRange range, bool writable) override {
        auto* data = pins->Access(range.address, range.size, writable ? P::ReadWrite : P::Read);
        return data ? std::as_writable_bytes(std::span{data, range.size}) : std::span<std::byte>{};
    }

    cpu::Next Svc(cpu::Registers& regs, u32 svc) noexcept override {
        const auto fn = guest.Trap(regs.pc, svc);
        if (!fn) {
            returned = svc == 0 && regs.pc == kCaller + 8;
            return cpu::Next::Exit;
        }
        calls.push_back(*fn);
        pins.emplace(*arena);
        Frame<u64> frame{};
        std::copy_n(regs.x.begin(), 8, frame.core.begin());
        for (std::size_t i = 0; i < frame.fp.size(); ++i) {
            frame.fp[i] = std::bit_cast<f32>(static_cast<u32>(regs.v[i].low));
        }
        const auto result = guest.Invoke(*fn, frame, inputs);
        pins.reset();
        if (!result) {
            error = result.error();
            return cpu::Next::Exit;
        }
        if (*result) {
            wait = **result;
            return cpu::Next::Exit;
        }
        regs.x[0] = frame.core[0];
        return cpu::Next::Resume;
    }
    cpu::Next Raise(cpu::Registers&, const cpu::Exception& exception) noexcept override {
        fault = exception;
        return cpu::Next::Exit;
    }
    cpu::Next Poll(cpu::Registers&) noexcept override { return cpu::Next::Resume; }
    u64 Ticks() noexcept override { return 0; }

    void Start(std::optional<cpu::CodeImage> extra = {}) {
        REQUIRE(arena);
        REQUIRE(arena->CpuBase());
        trace.arena = arena.get();
        const std::array<u32, 2> caller{0xd63f0200, 0xd4000001};
        const auto code = [&](u64 address, std::span<const u32> words) {
            REQUIRE(arena
                        ->Map(address, 0x10000, T::Code, P::ReadExecute,
                              {reinterpret_cast<const u8*>(words.data()), words.size_bytes()})
                        .Ok());
        };
        code(kCaller, caller);
        code(kCode, Guest::Code());
        REQUIRE(arena->Map(kData, 0x30000, T::Normal, P::ReadWrite).Ok());
        std::vector<cpu::CodeImage> images{{kCaller, 4096, {}}, {kCode, 8192, {}}};
        if (extra) {
            images.push_back(*extra);
        }
        auto result = cpu::RecompiledProcess::Create(
            {cpu::Model::CortexA57, cpu::Isa::A64, {arena->CpuBase(), 32}, images});
        REQUIRE(result);
        process = std::move(*result);
        thread = process->NewThread(*this);
    }

    void Drain() {
        REQUIRE(guest.Pump());
        while (!trace.issued.empty()) {
            const auto submission = trace.issued.front();
            REQUIRE(guest.Complete(submission));
            trace.completed.push_back(submission);
            trace.issued.pop_front();
            REQUIRE(guest.Pump());
        }
    }

    u64 Run(u64 address, std::array<u64, 8> args, f32 depth = 0) {
        cpu::Registers regs{};
        regs.pc = kCaller;
        regs.sp = kStack;
        regs.x[16] = address;
        std::ranges::copy(args, regs.x.begin());
        regs.v[0].low = std::bit_cast<u32>(depth);
        return RunRegisters(regs);
    }

    u64 RunRegisters(cpu::Registers& regs) {
        returned = false;
        error.reset();
        thread->Run(regs);
        if (wait) {
            Drain();
            Frame<u64> frame{{regs.x[0]}};
            REQUIRE(guest.Resume(*wait, frame, false));
            regs.x[0] = frame.core[0];
            wait.reset();
            thread->Run(regs);
        }
        if (fault) {
            FAIL("guest exception " << static_cast<int>(fault->kind) << " at " << std::hex << fault->address
                                    << ", pc " << regs.pc);
        }
        REQUIRE((returned || error));
        return regs.x[0];
    }

    u64 Lookup(std::string_view name, u64 get = 0) {
        std::ranges::copy(name, arena->Base() + kName);
        arena->Base()[kName + name.size()] = 0;
        const auto address = get ? Run(get, {0, kName}) : Run(guest.Bootstrap(), {kName});
        REQUIRE_FALSE(error);
        return address;
    }

    u64 Call(std::string_view name, std::array<u64, 8> args, f32 depth = 0) {
        const auto result = Run(Lookup(name), args, depth);
        REQUIRE_FALSE(error);
        return result;
    }

    std::optional<Pinned<ImageView>> Image(u64 address) {
        pins.emplace(*arena);
        const auto result = guest.Image(address);
        pins.reset();
        return result;
    }

    void Initialize(u64 queue = kQueue, u64 command = kCommand) {
        Call("nvnDeviceBuilderSetDefaults", {kBuilder});
        Call("nvnDeviceBuilderSetFlags", {kBuilder, 0});
        REQUIRE(Call("nvnDeviceInitialize", {kDevice, kBuilder}) == 1);
        Call("nvnQueueBuilderSetDevice", {kBuilder, kDevice});
        Call("nvnQueueBuilderSetDefaults", {kBuilder});
        REQUIRE(Call("nvnQueueInitialize", {queue, kBuilder}) == 1);
        REQUIRE(Call("nvnCommandBufferInitialize", {command, kDevice}) == 1);
    }
};

TEST_CASE("A64 guest resolves, records, waits for completion and retires a queue") {
    Machine m;
    m.Start();
    const u64 get = m.Lookup("nvnDeviceGetProcAddress");
    const u64 version = m.Lookup("nvnDeviceGetInteger", get);
    m.Initialize();
    REQUIRE(m.Run(version, {kDevice, 0, kBuilder}) == kDevice);
    REQUIRE_FALSE(m.error);
    CHECK(*m.arena->Access(kBuilder, 1, P::Read) == 55);
    m.Run(version, {kDevice, 1, kBuilder});
    CHECK(*m.arena->Access(kBuilder, 1, P::Read) == 8);
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    CHECK(m.Call("nvnSyncWait", {kSync, 1}) == 3);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1, 0, 0}, 0.375f);
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    REQUIRE(list != 0);
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    const ImageView depth{{PoolId{8}, 0, 256, 0}, Format::D32Float, {8, 8}, Linear{32}};
    auto pin = std::make_shared<int>();
    m.inputs.depth = Pinned<ImageView>{depth, pin};
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.inputs = {};
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, list});
    m.Call("nvnQueueFenceSync", {kQueue, kSync, 0, 0});
    CHECK(m.trace.depths.empty());
    m.Call("nvnQueueFlush", {kQueue});
    REQUIRE(m.trace.depths == std::vector{0.375f});
    CHECK(pin.use_count() == 2);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 2);
    CHECK(m.Call("nvnSyncWait", {kSync, ~u64{0}}) == 1);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 0);
    CHECK(pin.use_count() == 1);
    m.Call("nvnQueueFinish", {kQueue});
    m.Call("nvnSyncFinalize", {kSync});
    m.Call("nvnCommandBufferFinalize", {kCommand});
    m.Call("nvnQueueFinalize", {kQueue});
    m.Call("nvnDeviceFinalize", {kDevice});
}

TEST_CASE("An A64 lookup cannot route another SVC or invent a successful function") {
    Machine m;
    m.Start();
    const auto site = m.guest.Bootstrap() + 4;
    CHECK_FALSE(m.guest.Trap(site, Guest::kSvc + 1));
    CHECK_FALSE(m.guest.Trap(site + 4, Guest::kSvc));
    CHECK_FALSE(m.guest.Trap(kCaller + 4, Guest::kSvc));
    CHECK_FALSE(m.guest.Trap(kCode + Guest::Code().size_bytes() + 4, Guest::kSvc));
    m.Run(m.guest.Bootstrap(), {~u64{0}});
    CHECK(m.error == Error::InvalidMemory);
    std::memset(m.arena->Base() + kName, 'A', 128);
    m.Run(m.guest.Bootstrap(), {kName});
    CHECK(m.error == Error::InvalidMemory);
    std::memcpy(m.arena->Base() + kName, "nvnMissingGuest", 16);
    CHECK(m.Run(m.guest.Bootstrap(), {kName}) == kName);
    CHECK(m.error == Error::UnknownFunction);
    CHECK(m.Run(m.Lookup("nvnTextureBuilderSetDevice"), {kBuilder, kDevice}) == kBuilder);
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Run(m.Lookup("nvnSamplerBuilderSetDevice"), {kBuilder, kDevice}) == kBuilder);
    CHECK(m.error == Error::Unsupported);
    const auto names = UnimplementedCalls();
    CHECK(std::ranges::any_of(names, [](auto call) { return call.name == "nvnMissingGuest"; }));
    CHECK(std::ranges::any_of(names, [](auto call) { return call.name == "nvnSamplerBuilderSetDevice"; }));
}

TEST_CASE("Return bits follow the generated A64 signature") {
    u64 bits = 0x987654321;
    ReturnA64<a64::CommandBufferBeginRecording>(bits, 4);
    CHECK(bits == 0x987654321);
    ReturnA64<a64::CommandBufferEndRecording>(bits, 0x123456789);
    CHECK(bits == 0x123456789);
    ReturnA64<a64::MemoryPoolGetFlags>(bits, ~u64{0});
    CHECK(bits == 0xffffffff);
    ReturnA64<a64::CommandBufferIsRecording>(bits, 3);
    CHECK(bits == 1);
    Machine m;
    m.Start();
    CHECK(m.Run(m.Lookup("nvnSamplerGetLodBias"), {kBuilder}) == kBuilder);
    CHECK(m.error == Error::Unsupported);
    m.Initialize();
    CHECK(m.Call("nvnQueueBuilderGetDevice", {kBuilder}) == kDevice);
    CHECK(m.Call("nvnQueueBuilderGetQueuePriority", {kBuilder}) == 100);
    m.Call("nvnQueueBuilderSetFlags", {kBuilder, 0x80000000});
    CHECK(m.Call("nvnQueueBuilderGetFlags", {kBuilder}) == 0x80000000);
    m.Run(m.Lookup("nvnQueueInitialize"), {kQueue + 0x2000, kBuilder});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.Call("nvnCommandBufferBeginRecording", {kCommand}) == kCommand);
    CHECK(m.Call("nvnCommandBufferIsRecording", {kCommand}) == 1);
}

TEST_CASE("Queue waits survive sync reuse and cannot retire without renderer completion") {
    Machine m;
    m.Start();
    m.Initialize();
    const u64 other = kData + 0x10000;
    REQUIRE(m.Call("nvnQueueInitialize", {other, kBuilder}) == 1);
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    m.Call("nvnQueueFenceSync", {kQueue, kSync, 0, 0});
    REQUIRE(m.Call("nvnQueueWaitSync", {other, kSync}) == 1);
    m.pins.emplace(*m.arena);
    Frame<u64> frame{{kSync, 100}};
    const auto wait = m.guest.Invoke(Function::SyncWait, frame);
    m.pins.reset();
    REQUIRE(wait);
    REQUIRE(*wait);
    CHECK_FALSE(m.guest.Resume(**wait, frame, false));
    CHECK(frame.core[0] == kSync);
    REQUIRE(m.guest.Resume(**wait, frame, true));
    CHECK(frame.core[0] == 2);
    m.Call("nvnSyncFinalize", {kSync});
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 3);
    REQUIRE((m.guest.Pump() == 1u));
    CHECK(m.trace.waits == 0);
    m.Run(m.Lookup("nvnQueueFinalize"), {kQueue});
    CHECK(m.error == Error::InvalidState);
    m.Call("nvnQueueFinish", {other});
    REQUIRE(m.trace.completed.size() == 2);
    CHECK(m.trace.waits == 1);
    m.Call("nvnQueueFinalize", {kQueue});
    m.Run(m.Lookup("nvnQueueFinish"), {kQueue});
    CHECK(m.error == Error::InvalidObject);
    REQUIRE(m.Call("nvnQueueInitialize", {kQueue, kBuilder}) == 1);
    CHECK(m.Call("nvnQueueFinish", {kQueue}) == kQueue);
}

TEST_CASE("Guest permissions are checked across calls, including command payload pages") {
    Machine m;
    m.Start();
    m.Initialize();
    m.trace.keep_pins = false;
    const auto page = m.arena->HostPage();
    const u64 pool = kData + 0xe000, storage = kData + 0x10000;
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, storage, page * 2});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {pool, kBuilder}) == 1);
    REQUIRE(m.Call("nvnMemoryPoolGetFlags", {pool}) == 0x22);
    m.Call("nvnCommandBufferAddCommandMemory", {kCommand, pool, page - 8, 128});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto draw = m.Lookup("nvnCommandBufferDrawArrays");
    SECTION("read-only command memory rejects a cross-page store") {
        REQUIRE(m.arena->Protect(storage + page, page, P::Read).Ok());
        m.Run(draw, {kCommand, 4, 0, 3});
        CHECK(m.error == Error::InvalidMemory);
        CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
    }
    SECTION("unmapped payload rejects a snapshot even if its header is readable") {
        m.Run(draw, {kCommand, 4, 0, 3});
        REQUIRE_FALSE(m.error);
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        std::memcpy(m.arena->Base() + storage, &list, sizeof(list));
        REQUIRE(m.arena->Unmap(storage + page, page).Ok());
        m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, storage});
        CHECK(m.error == Error::InvalidMemory);
        CHECK((m.guest.Pump() == 0u));
    }
    SECTION("read-only input and a failed output are distinct") {
        const auto name = "nvnDeviceGetInteger";
        std::memcpy(m.arena->Base() + storage, name, std::strlen(name) + 1);
        REQUIRE(m.arena->Protect(storage, page, P::Read).Ok());
        const auto query = m.Run(m.guest.Bootstrap(), {storage});
        REQUIRE_FALSE(m.error);
        m.Run(query, {kDevice, 0, storage});
        CHECK(m.error == Error::InvalidMemory);
    }
}

TEST_CASE("GPU addresses and immutable uploads stay pinned until the submission retires") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr u64 pool = kData + 0xe000, storage = kData + 0x10000;
    const auto page = m.arena->HostPage();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, storage, page});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {pool, kBuilder}) == 1);
    REQUIRE(m.Call("nvnMemoryPoolMap", {pool}) == storage);
    REQUIRE(m.Call("nvnMemoryPoolGetBufferAddress", {pool}) == kGpu);
    SECTION("An overlapping GPU address cannot leave a half-initialized recorder pool") {
        constexpr auto second_pool = pool + 0x100;
        const auto init = m.Lookup("nvnMemoryPoolInitialize");
        CHECK(m.Run(init, {second_pool, kBuilder}) == second_pool);
        CHECK(m.error == Error::Unsupported);
        m.Call("nvnMemoryPoolFinalize", {pool});
        REQUIRE(m.Run(init, {second_pool, kBuilder}) == 1);
        REQUIRE_FALSE(m.error);
    }
    SECTION("An execution-time generation failure latches instead of reusing an old range") {
        const auto buffer = m.guest.Storage().Buffer(kGpu, 256);
        REQUIRE(buffer);
        const ImageView depth{buffer->value, Format::D32Float, {8, 8}, Linear{32}};
        m.inputs.depth = Pinned<ImageView>{depth, buffer->owner};
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1}, 0.25f);
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
        const auto flush = m.Lookup("nvnQueueFlush");
        m.trace.unavailable = true;
        m.Run(flush, {kQueue});
        CHECK(m.error == Error::InvalidMemory);
        CHECK(m.guest.Storage().Failed());
        m.trace.unavailable = false;
        CHECK_FALSE(m.guest.Pump());
        CHECK_FALSE(m.guest.Complete({QueueId{1}, SubmissionId{1}}));
        CHECK(m.trace.depths.empty());
        CHECK(m.trace.signals == 0);
        CHECK(m.trace.issued.empty());
    }
    SECTION("The upload snapshot is independent of the guest's handle and storage window") {
        CHECK_FALSE(m.guest.Storage().Buffer(kGpu - 1, 1));
        CHECK_FALSE(m.guest.Storage().Buffer(kGpu + page - 1, 2));
        CHECK_FALSE(m.guest.Storage().Buffer(kGpu, ~u64{0}));
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        const u32 payload = 0x12345678;
        std::memcpy(m.arena->Base() + kBuilder, &payload, sizeof(payload));
        m.Call("nvnCommandBufferUpdateUniformBuffer", {kCommand, kGpu, 128, 20, 4, kBuilder});
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
        REQUIRE_FALSE(m.trace.staging.expired());
        m.Call("nvnMemoryPoolFinalize", {pool});
        CHECK_FALSE(m.guest.Storage().Buffer(kGpu, 4));
        m.trace.generation = 7;
        REQUIRE((m.guest.Pump() == 1u));
        REQUIRE(m.trace.copies == std::vector{BufferRange{PoolId{1}, 20, 4, 7}});
        CHECK_FALSE(m.arena->Unmap(storage, page).Ok());
        CHECK_FALSE(m.arena->Unmap(kUpload, page).Ok());
        m.Drain();
        CHECK(m.trace.staging.expired());
        CHECK(m.arena->Unmap(storage, page).Ok());
        CHECK(m.arena->Unmap(kUpload, page).Ok());
    }
}

TEST_CASE("Handle arrays and object identities stay within one address space") {
    Machine m;
    m.Start();
    m.Initialize();
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    const auto submit = m.Lookup("nvnQueueSubmitCommands");
    m.Run(submit, {kQueue, 2, kStack - 8});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(submit, {kQueue, 0x7fffffff, kBuilder});
    CHECK(m.error == Error::LimitExceeded);
    CHECK((m.guest.Pump() == 0u));
    Machine second;
    second.Start();
    second.Initialize();
    std::memcpy(second.arena->Base() + kBuilder, &list, sizeof(list));
    second.Run(second.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    CHECK(second.error == Error::InvalidHandle);
    m.Run(submit, {kQueue, 1, kBuilder});
    CHECK_FALSE(m.error);
    m.Drain();
    CHECK(m.trace.completed.size() == 1);
    CHECK(second.trace.completed.empty());
}

TEST_CASE("Device maintenance preserves active lists and cannot complete a submitted upload") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr u64 pool = kData + 0xe000, storage = kData + 0x10000;
    const auto page = m.arena->HostPage();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, storage, page});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {pool, kBuilder}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const u32 payload = 0x12345678;
    std::memcpy(m.arena->Base() + kBuilder, &payload, sizeof(payload));
    m.Call("nvnCommandBufferUpdateUniformBuffer", {kCommand, kGpu, 128, 20, 4, kBuilder});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    CHECK(m.Call("nvnDeviceApplyDeferredFinalizes", {kDevice, 2}) == kDevice);
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, list});
    CHECK(m.Call("nvnDeviceApplyDeferredFinalizes", {kDevice, 0}) == kDevice);
    CHECK(m.Call("nvnDeviceSetIntermediateShaderCache", {kDevice, 1}) == kDevice);
    CHECK(m.Call("nvnDeviceSetIntermediateShaderCache", {kDevice, 0}) == kDevice);
    CHECK(m.trace.issued.empty());
    m.Run(m.Lookup("nvnDeviceFinalizeCommandHandle"), {kDevice, list});
    CHECK(m.error == Error::InvalidHandle);
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    CHECK(m.error == Error::InvalidHandle);
    m.Call("nvnMemoryPoolFinalize", {pool});
    m.Call("nvnCommandBufferFinalize", {kCommand});
    REQUIRE((m.guest.Pump() == 1u));
    REQUIRE(m.trace.copies == std::vector{BufferRange{PoolId{1}, 20, 4, 1}});
    m.Call("nvnDeviceApplyDeferredFinalizes", {kDevice, 0});
    m.Run(m.Lookup("nvnQueueFinalize"), {kQueue});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnDeviceFinalize"), {kDevice});
    CHECK(m.error == Error::InvalidState);
    CHECK_FALSE(m.arena->Unmap(storage, page).Ok());
    CHECK_FALSE(m.arena->Unmap(kUpload, page).Ok());
    m.Drain();
    CHECK(m.arena->Unmap(storage, page).Ok());
    CHECK(m.arena->Unmap(kUpload, page).Ok());
    m.Call("nvnQueueFinalize", {kQueue});
    m.Call("nvnDeviceFinalize", {kDevice});
}

TEST_CASE("Device teardown refuses live buffers and retires leftover lists without recycling IDs") {
    Machine m;
    m.Start();
    m.Initialize();
    const auto record = [&] {
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        m.Call("nvnCommandBufferBarrier", {kCommand, 1});
        return m.Call("nvnCommandBufferEndRecording", {kCommand});
    };
    const auto first = record();
    const auto second = record();
    m.Call("nvnQueueFinalize", {kQueue});
    m.Run(m.Lookup("nvnDeviceFinalize"), {kDevice});
    REQUIRE(m.error == Error::InvalidState);
    m.Call("nvnCommandBufferFinalize", {kCommand});
    REQUIRE(m.arena->Protect(kDevice, m.arena->HostPage(), P::Read).Ok());
    m.Run(m.Lookup("nvnDeviceFinalize"), {kDevice});
    REQUIRE(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Protect(kDevice, m.arena->HostPage(), P::ReadWrite).Ok());
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, first});
    m.Call("nvnDeviceFinalize", {kDevice});
    for (auto name : {"nvnDeviceApplyDeferredFinalizes", "nvnDeviceSetIntermediateShaderCache"}) {
        CHECK(m.Run(m.Lookup(name), {kDevice, 1}) == kDevice);
        CHECK(m.error == Error::InvalidObject);
    }
    m.Initialize();
    const auto fresh = record();
    CHECK(fresh != first);
    CHECK(fresh != second);
    std::memcpy(m.arena->Base() + kBuilder, &second, sizeof(second));
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    CHECK(m.error == Error::InvalidHandle);
    m.Run(m.Lookup("nvnDeviceFinalizeCommandHandle"), {kDevice, second});
    CHECK(m.error == Error::InvalidHandle);
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, fresh});
}

TEST_CASE("API 55 device queries guard their object, output and known item set") {
    Machine m;
    m.Start();
    m.Initialize();
    const auto get = m.Lookup("nvnDeviceGetInteger");
    for (auto [item, value] : std::array<std::pair<u32, u32>, 9>{{{0, 55},
                                                                  {1, 8},
                                                                  {0x11, 256},
                                                                  {0x12, 256},
                                                                  {0x13, 4},
                                                                  {0x14, 8},
                                                                  {0x15, 512},
                                                                  {0x16, 256},
                                                                  {0x4e, 1024}}}) {
        CAPTURE(item);
        REQUIRE(m.Run(get, {kDevice, item, kBuilder}) == kDevice);
        REQUIRE_FALSE(m.error);
        CHECK(m.arena->Read<u32>(kBuilder) == value);
    }
    m.Run(get, {kDevice, 0x4e, kStack - 3});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(get, {kDevice, 0xffffffff, kBuilder});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.arena->Read<u32>(kBuilder) == 1024);
    for (auto name : {"nvnDeviceApplyDeferredFinalizes", "nvnDeviceSetIntermediateShaderCache"}) {
        const auto address = m.Lookup(name);
        for (auto other : {u64{}, kQueue}) {
            CHECK(m.Run(address, {other, 0}) == other);
            CHECK(m.error == Error::InvalidObject);
        }
    }
    std::memset(m.arena->Base() + kDevice, 0, sizeof(u64));
    m.Run(get, {kDevice, 0x13, kBuilder});
    CHECK(m.error == Error::InvalidObject);
    m.Run(m.Lookup("nvnDeviceApplyDeferredFinalizes"), {kDevice, 0});
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.arena->Read<u32>(kBuilder) == 1024);
}

TEST_CASE("A64 device modes and fast-clear hints belong to a single release device") {
    Machine m;
    m.Start();
    m.Call("nvnDeviceBuilderSetDefaults", {kBuilder});
    m.Call("nvnDeviceBuilderSetFlags", {kBuilder, 0x48});
    CHECK(m.Call("nvnDeviceBuilderGetFlags", {kBuilder}) == 0x48);
    m.Run(m.Lookup("nvnDeviceInitialize"), {kDevice, kBuilder});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnDeviceBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnDeviceInitialize", {kDevice, kBuilder}) == 1);
    CHECK(m.Call("nvnDeviceGetWindowOriginMode", {kDevice}) == 0);
    CHECK(m.Call("nvnDeviceGetDepthMode", {kDevice}) == 0);
    m.Call("nvnDeviceSetWindowOriginMode", {kDevice, 1});
    CHECK(m.Call("nvnDeviceGetDepthMode", {kDevice}) == 0);
    m.Call("nvnDeviceSetDepthMode", {kDevice, 1});
    m.Run(m.Lookup("nvnDeviceSetDepthMode"), {kDevice, 2});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.Call("nvnDeviceGetWindowOriginMode", {kDevice}) == 1);
    CHECK(m.Call("nvnDeviceGetDepthMode", {kDevice}) == 1);
    CHECK(m.Call("nvnDeviceRegisterFastClearColor", {kDevice, kBuilder, 0x25}) == 1);
    CHECK(m.Call("nvnDeviceRegisterFastClearColori", {kDevice, kBuilder, 0x28}) == 1);
    CHECK(m.Call("nvnDeviceRegisterFastClearColorui", {kDevice, kBuilder, 0x27}) == 1);
    CHECK(m.Call("nvnDeviceRegisterFastClearDepth", {kDevice}, 0.5f) == 1);
    CHECK(m.Call("nvnDeviceRegisterFastClearStencil", {kDevice, 0x5a}) == 1);
    m.Run(m.Lookup("nvnDeviceRegisterFastClearColor"), {kDevice, kStack - 12, 0x25});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(m.Lookup("nvnDeviceRegisterFastClearColorui"), {kDevice, kBuilder, 0x25});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnDeviceFinalize", {kDevice});
    m.Run(m.Lookup("nvnDeviceRegisterFastClearDepth"), {kDevice}, 0.5f);
    CHECK(m.error == Error::InvalidObject);
    REQUIRE(m.Call("nvnDeviceInitialize", {kDevice, kBuilder}) == 1);
    CHECK(m.Call("nvnDeviceGetWindowOriginMode", {kDevice}) == 0);
    CHECK(m.Call("nvnDeviceGetDepthMode", {kDevice}) == 0);
}

TEST_CASE("A64 texture builders preserve the device, round-trip fields and reset unused dimensions") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr u64 b = kBuilder, out = kBuilder + 0x100;
    m.Call("nvnTextureBuilderSetDevice", {b, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {b});
    CHECK(m.Call("nvnTextureBuilderGetDevice", {b}) == kDevice);
    CHECK(m.Call("nvnTextureBuilderGetTarget", {b}) == 1);
    CHECK(m.Call("nvnTextureBuilderGetLevels", {b}) == 1);
    m.Call("nvnTextureBuilderSetFlags", {b, 8});
    m.Call("nvnTextureBuilderSetTarget", {b, 4});
    m.Call("nvnTextureBuilderSetFormat", {b, 0x9a});
    m.Call("nvnTextureBuilderSetWidth", {b, 48});
    m.Call("nvnTextureBuilderSetHeight", {b, 24});
    m.Call("nvnTextureBuilderSetDepth", {b, 5});
    m.Call("nvnTextureBuilderSetLevels", {b, 3});
    m.Call("nvnTextureBuilderSetSamples", {b, 4});
    CHECK(m.Call("nvnTextureBuilderGetFlags", {b}) == 8);
    CHECK(m.Call("nvnTextureBuilderGetTarget", {b}) == 4);
    CHECK(m.Call("nvnTextureBuilderGetFormat", {b}) == 0x9a);
    CHECK(m.Call("nvnTextureBuilderGetWidth", {b}) == 48);
    CHECK(m.Call("nvnTextureBuilderGetHeight", {b}) == 24);
    CHECK(m.Call("nvnTextureBuilderGetDepth", {b}) == 5);
    CHECK(m.Call("nvnTextureBuilderGetLevels", {b}) == 3);
    CHECK(m.Call("nvnTextureBuilderGetSamples", {b}) == 4);
    m.Call("nvnTextureBuilderSetSize2D", {b, 40, 20});
    CHECK(m.Call("nvnTextureBuilderGetDepth", {b}) == 1);
    m.Call("nvnTextureBuilderSetSize3D", {b, 16, 16, 4});
    CHECK(m.Call("nvnTextureBuilderGetDepth", {b}) == 4);
    m.Call("nvnTextureBuilderSetSize1D", {b, 64});
    CHECK(m.Call("nvnTextureBuilderGetHeight", {b}) == 1);
    CHECK(m.Call("nvnTextureBuilderGetDepth", {b}) == 1);
    m.Call("nvnTextureBuilderSetDefaults", {b});
    m.Call("nvnTextureBuilderSetSwizzle", {b, 4, 0, 2, 1});
    m.Call("nvnTextureBuilderSetDepthStencilMode", {b, 1});
    m.Call("nvnTextureBuilderSetStride", {b, 0x240});
    m.Call("nvnTextureBuilderSetGLTextureName", {b, 0x1234abcd});
    m.Call("nvnTextureBuilderSetPackagedTextureData", {b, out});
    const u64 layout = 0xf123;
    std::memcpy(m.arena->Base() + out, &layout, sizeof(layout));
    m.Call("nvnTextureBuilderSetPackagedTextureLayout", {b, out});
    CHECK(m.Call("nvnTextureBuilderGetPackagedTextureLayout", {b, out}) == 1);
    CHECK(m.arena->Read<u32>(out) == 0x123);
    CHECK(m.Call("nvnTextureBuilderGetPackagedTextureData", {b}) == out);
    CHECK(m.Call("nvnTextureBuilderGetGLTextureName", {b}) == 0x1234abcd);
    CHECK(m.Call("nvnTextureBuilderGetDepthStencilMode", {b}) == 1);
    CHECK(m.Call("nvnTextureBuilderGetStride", {b}) == 0x240);
    m.Run(m.Lookup("nvnTextureBuilderGetSwizzle"), {b, out, out + 4, kStack, out + 12});
    CHECK(m.error == Error::InvalidMemory);
    CHECK(m.arena->Read<u32>(out) == 0x123);
    m.Call("nvnTextureBuilderGetSwizzle", {b, out, out + 4, out + 8, out + 12});
    CHECK(m.arena->Read<u32>(out) == 4);
    CHECK(m.arena->Read<u32>(out + 4) == 0);
    CHECK(m.arena->Read<u32>(out + 8) == 2);
    CHECK(m.arena->Read<u32>(out + 12) == 1);
    m.Call("nvnTextureBuilderSetDefaults", {b});
    CHECK(m.Call("nvnTextureBuilderGetPackagedTextureLayout", {b, out}) == 0);
    CHECK(m.Call("nvnTextureBuilderGetPackagedTextureData", {b}) == 0);
    CHECK(m.Call("nvnTextureBuilderGetDevice", {b}) == kDevice);
}

TEST_CASE("A64 textures retain exact mapped ranges independently of builder, pool and guest address reuse") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr u64 b = kBuilder, p = b + 0x100, pool = kData + 0xe000, storage = kData + 0x10000;
    constexpr u64 texture = kData + 0xf000, twin = texture + 0x200, size = 0x10000;
    m.Call("nvnMemoryPoolBuilderSetDefaults", {p});
    m.Call("nvnMemoryPoolBuilderSetDevice", {p, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {p, storage, size});
    m.Call("nvnMemoryPoolBuilderSetFlags", {p, 0x21});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {pool, p}) == 1);
    m.Call("nvnTextureBuilderSetDevice", {b, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {b});
    m.Call("nvnTextureBuilderSetFormat", {b, 0x25});
    m.Call("nvnTextureBuilderSetSize2D", {b, 64, 64});
    m.Call("nvnTextureBuilderSetLevels", {b, 3});
    CHECK(m.Call("nvnTextureBuilderGetStorageSize", {b}) == 21504);
    CHECK(m.Call("nvnTextureBuilderGetStorageAlignment", {b}) == 512);
    CHECK(m.Call("nvnTextureBuilderGetStorageClass", {b}) == 0x1fe);
    CHECK(m.Call("nvnTextureBuilderGetRawStorageClass", {b}) == 2);
    CHECK(m.Call("nvnTextureBuilderGetViewOffset", {b, 0}) == 0);
    CHECK(m.Call("nvnTextureBuilderGetZCullStorageSize", {b}) == 0);
    constexpr u64 tile = p + 0x100;
    std::memset(m.arena->Base() + tile, 0xee, 16);
    m.Call("nvnTextureBuilderGetSparseTileLayout", {b, tile});
    CHECK(m.arena->Read<u64>(tile) == 0);
    CHECK(m.arena->Read<u64>(tile + 8) == 0);
    m.Call("nvnTextureBuilderSetStorage", {b, pool, 4096});
    CHECK(m.Call("nvnTextureBuilderGetMemoryPool", {b}) == pool);
    CHECK(m.Call("nvnTextureBuilderGetMemoryOffset", {b}) == 4096);
    const auto initialize = m.Lookup("nvnTextureInitialize");

    SECTION("Rejected initialization does not publish a handle or leave a pin") {
        for (const auto offset : std::array<u64, 4>{~u64{0}, 1, size - 512, 0x7ffffffffffffe00}) {
            m.Call("nvnTextureBuilderSetStorage", {b, pool, offset});
            CHECK(m.Call("nvnTextureInitialize", {texture, b}) == 0);
            CHECK_FALSE(m.Image(texture));
        }
        m.Call("nvnTextureBuilderSetStorage", {b, pool, 0});
        m.trace.unavailable = true;
        m.Run(initialize, {texture, b});
        CHECK(m.error == Error::InvalidMemory);
        m.trace.unavailable = false;
        m.Run(initialize, {kStack - 4, b});
        CHECK(m.error == Error::InvalidMemory);
        m.Run(initialize, {texture, kStack - 8});
        CHECK(m.error == Error::InvalidMemory);
        m.Call("nvnTextureBuilderSetFormat", {b, 0x10025});
        m.Run(initialize, {texture, b});
        CHECK(m.error == Error::Unsupported);
        CHECK_FALSE(m.Image(texture));
        m.Call("nvnMemoryPoolFinalize", {pool});
        CHECK(m.arena->Unmap(storage, size).Ok());
    }
    SECTION("Recreating a pool at the same address does not rebind a stale builder") {
        m.Call("nvnMemoryPoolFinalize", {pool});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {pool, p}) == 1);
        m.Run(initialize, {texture, b});
        CHECK(m.error == Error::InvalidObject);
        m.Call("nvnTextureBuilderSetStorage", {b, pool, 4096});
        REQUIRE(m.Call("nvnTextureInitialize", {texture, b}) == 1);
        REQUIRE(m.Image(texture));
        CHECK(m.Image(texture)->value.storage.pool == PoolId{2});
    }
    SECTION("Object identities and independent snapshots survive teardown in either order") {
        REQUIRE(m.Call("nvnTextureInitialize", {texture, b}) == 1);
        REQUIRE(m.Call("nvnTextureInitialize", {twin, b}) == 1);
        CHECK(m.Call("nvnTextureCompare", {texture, twin}) == 1);
        m.Run(initialize, {texture, b});
        CHECK(m.error == Error::InvalidObject);
        const auto old = m.arena->Read<u64>(texture);
        REQUIRE(old);
        m.Call("nvnTextureFinalize", {texture});
        CHECK_FALSE(m.Image(texture));
        m.Call("nvnTextureBuilderSetSize2D", {b, 16, 16});
        m.Call("nvnTextureBuilderSetLevels", {b, 1});
        m.Call("nvnTextureBuilderSetSwizzle", {b, 4, 3, 2, 1});
        m.Call("nvnTextureBuilderSetStorage", {b, pool, 0});
        REQUIRE(m.Call("nvnTextureInitialize", {texture, b}) == 1);
        CHECK(m.Call("nvnTextureCompare", {texture, twin}) == 0);
        const auto serial = m.arena->Read<u64>(texture);
        REQUIRE(serial);
        std::memcpy(m.arena->Base() + texture, &*old, sizeof(u64));
        CHECK_FALSE(m.Image(texture));
        std::memcpy(m.arena->Base() + texture, &*serial, sizeof(u64));
        CHECK(m.Call("nvnTextureGetTextureAddress", {twin}) -
                  m.Call("nvnTextureGetTextureAddress", {texture}) ==
              4096);
        CHECK(m.Call("nvnTextureGetStorageSize", {texture}) == 1024);
        CHECK(m.Call("nvnTextureGetStorageClass", {texture}) == 0x1fe);
        CHECK(m.Call("nvnTextureGetRawStorageClass", {texture}) == 2);
        CHECK(m.Call("nvnTextureGetZCullStorageSize", {texture}) == 0);
        CHECK(m.Call("nvnTextureGetDepthStencilMode", {texture}) == 0);
        CHECK(m.Call("nvnTextureGetStride", {texture}) == 0);
        CHECK(m.Call("nvnTextureGetViewOffset", {texture, 0}) == 0);
        m.Call("nvnTextureGetSwizzle", {texture, tile, tile + 4, tile + 8, tile + 12});
        CHECK(m.arena->Read<u32>(tile) == 4);
        CHECK(m.arena->Read<u32>(tile + 4) == 3);
        CHECK(m.arena->Read<u32>(tile + 8) == 2);
        CHECK(m.arena->Read<u32>(tile + 12) == 1);
        m.Call("nvnTextureGetSparseTileLayout", {texture, tile});
        CHECK(m.arena->Read<u64>(tile) == 0);
        CHECK(m.arena->Read<u64>(tile + 8) == 0);
        CHECK(m.Call("nvnTextureGetWidth", {twin}) == 64);
        CHECK(m.Call("nvnTextureGetHeight", {twin}) == 64);
        CHECK(m.Call("nvnTextureGetDepth", {twin}) == 1);
        CHECK(m.Call("nvnTextureGetSamples", {twin}) == 0);
        CHECK(m.Call("nvnTextureGetFlags", {twin}) == 0);
        CHECK(m.Call("nvnTextureGetFormat", {twin}) == 0x25);
        CHECK(m.Call("nvnTextureGetTarget", {twin}) == 1);
        CHECK(m.Call("nvnTextureGetLevels", {twin}) == 3);
        CHECK(m.Call("nvnTextureGetMemoryPool", {twin}) == pool);
        CHECK(m.Call("nvnTextureGetMemoryOffset", {twin}) == 4096);
        m.Call("nvnTextureFinalize", {texture});
        m.Call("nvnMemoryPoolFinalize", {pool});
        CHECK_FALSE(m.guest.Storage().Buffer(kGpu, 4));
        CHECK_FALSE(m.arena->Unmap(storage, size).Ok());
        auto snapshot = m.Image(twin);
        REQUIRE(snapshot);
        CHECK(snapshot->value.storage == BufferRange{PoolId{1}, 4096, 21504, 1});
        CHECK(snapshot->value.levels == 3);
        m.Call("nvnTextureFinalize", {twin});
        CHECK_FALSE(m.Image(twin));
        CHECK_FALSE(m.arena->Unmap(storage, size).Ok());
        snapshot.reset();
        CHECK(m.arena->Unmap(storage, size).Ok());
    }
    SECTION("A depth target remains mapped through actual G5 queue retirement") {
        m.Call("nvnTextureBuilderSetFormat", {b, 0x34});
        m.Call("nvnTextureBuilderSetLevels", {b, 1});
        m.Call("nvnTextureBuilderSetStorage", {b, pool, 0});
        REQUIRE(m.Call("nvnTextureInitialize", {texture, b}) == 1);
        m.inputs.depth = m.Image(texture);
        REQUIRE(m.inputs.depth);
        CHECK(m.Call("nvnTextureGetZCullStorageSize", {texture}) == 352);
        CHECK(m.inputs.depth->value.format == Format::D32Float);
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1}, 0.625f);
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        std::memcpy(m.arena->Base() + b, &list, sizeof(list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, b});
        m.inputs = {};
        m.Call("nvnTextureFinalize", {texture});
        m.Call("nvnMemoryPoolFinalize", {pool});
        REQUIRE((m.guest.Pump() == 1u));
        CHECK(m.trace.depths == std::vector{0.625f});
        CHECK_FALSE(m.arena->Unmap(storage, size).Ok());
        m.Drain();
        CHECK(m.arena->Unmap(storage, size).Ok());
    }
}

TEST_CASE("Amberlith's compiled BringUp creates a pinned target before the first clear", "[.amberlith]") {
    constexpr u64 image = 0x400000, heap = 0x100000;
    constexpr u64 table_page = image + 0x186b000, table = table_page + 0x988;
    constexpr u64 device = image + 0x186ca08, target = image + 0x1871da8;
    constexpr u64 bootstrap = 0x1841c0, load = 0x185410, allocate = 0x1da960;
    constexpr u64 bring_up = 0xeeff4, after_control = 0xef38c, clear_and_read = 0xe43e0;
    std::ifstream file("amberlith.nro", std::ios::binary);
    std::vector<u8> code(0x3a2000);
    REQUIRE(file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));
    Machine m;
    REQUIRE(m.arena);
    m.trace.pool_spacing = 0x10000;
    const auto redirect = [&](u64 site, u64 destination) {
        const u32 branch = 0x14000000 | static_cast<u32>(((destination - (image + site)) >> 2) & 0x3ffffff);
        std::memcpy(code.data() + site, &branch, sizeof(branch));
    };
    redirect(bootstrap, m.guest.Bootstrap());
    redirect(after_control, kCaller + 4);
    constexpr std::array<u32, 3> bump_allocator{0xaa1a03e0, 0x8b01035a, 0xd65f03c0};
    std::memcpy(code.data() + allocate, bump_allocator.data(), sizeof(bump_allocator));
    REQUIRE(m.arena->Map(image, 0x400000, T::Code, P::ReadExecute, code).Ok());
    REQUIRE(m.arena->Map(image + 0x1860000, 0x20000, T::Normal, P::ReadWrite).Ok());
    REQUIRE(m.arena->Map(image + 0x2870000, 0x10000, T::Normal, P::ReadWrite).Ok());
    REQUIRE(m.arena->Map(heap, 0x20000, T::Normal, P::ReadWrite).Ok());
    m.Start(cpu::CodeImage{image, 0x1fd000, {}});
    REQUIRE(m.Run(image + load, {table, kName, 64}) == 1);
    REQUIRE_FALSE(m.error);
    m.Call("nvnDeviceBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnDeviceInitialize", {device, kBuilder}) == 1);
    m.calls.clear();
    cpu::Registers regs{};
    regs.pc = image + bring_up;
    regs.sp = kStack - 0x1000;
    regs.x[26] = heap;
    regs.x[27] = table_page;
    m.RunRegisters(regs);
    REQUIRE_FALSE(m.error);
    CHECK(regs.x[26] == heap + 0x1a000);
    CHECK(std::ranges::count(m.calls, Function::MemoryPoolInitialize) == 3);
    REQUIRE_FALSE(m.calls.empty());
    CHECK(m.calls.back() == Function::CommandBufferAddControlMemory);
    const auto view = m.Image(target);
    REQUIRE(view);
    CHECK(view->value ==
          ImageView{{PoolId{3}, 0, 16384, 1}, Format::Rgba8Unorm, {64, 64}, BlockLinear{3, 0}});
    CHECK(m.Call("nvnTextureGetTextureAddress", {target}) == kGpu + 0x20000);
    m.calls.clear();
    m.Run(image + clear_and_read, {image + 0x33da40, kName});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.calls == std::vector{Function::MemoryPoolMap, Function::CommandBufferBeginRecording,
                                 Function::CommandBufferSetRenderTargets});
}

TEST_CASE("Amberlith's compiled NvnLoadProcs and Finish reach guest NVN", "[.amberlith]") {
    constexpr u64 image = 0x400000;
    constexpr u64 bootstrap = 0x1841c0, load = 0x185410, finish = 0x16c30;
    constexpr u64 path = kData + 0x10000, table = path + 0x130;
    constexpr u64 queue = path + 0x41b0, command = path + 0x61b0;
    std::ifstream file("amberlith.nro", std::ios::binary);
    std::vector<u8> code(0x3a2000);
    REQUIRE(file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));

    Machine m;
    REQUIRE(m.arena);
    const u32 branch =
        0x14000000 | static_cast<u32>(((m.guest.Bootstrap() - (image + bootstrap)) >> 2) & 0x3ffffff);
    std::memcpy(code.data() + bootstrap, &branch, sizeof(branch));
    REQUIRE(m.arena->Map(image, 0x400000, T::Code, P::ReadExecute, code).Ok());
    REQUIRE(m.arena->Map(image + 0x2870000, 0x10000, T::Normal, P::ReadWrite).Ok());
    m.Start(cpu::CodeImage{image, 0x1fd000, {}});
    REQUIRE(m.Run(image + load, {table, kName, 64}) == 1);
    REQUIRE_FALSE(m.error);
    REQUIRE(m.calls.size() == 0x1078 / 8);
    CHECK(m.calls.front() == Function::BootstrapLoader);
    CHECK(std::ranges::count(m.calls, Function::DeviceGetProcAddress) == 526);

    m.Initialize(queue, command);
    m.Call("nvnCommandBufferBeginRecording", {command});
    m.Call("nvnCommandBufferBarrier", {command, 1});
    m.calls.clear();
    REQUIRE(m.Run(image + finish, {path, kName}) == 1);
    REQUIRE_FALSE(m.error);
    CHECK(m.calls == std::vector{Function::CommandBufferEndRecording, Function::QueueSubmitCommands,
                                 Function::QueueFinish});
    CHECK(m.trace.barriers == 1);
    CHECK(m.trace.completed.size() == 1);
}

TEST_CASE("Amberlith's compiled device initialization, version and pre-draw questions", "[.amberlith]") {
    constexpr u64 image = 0x400000, stack = kStack - 0x1000;
    constexpr u64 table_page = image + 0x186b000, table = table_page + 0x988;
    constexpr u64 device = image + 0x186ca08;
    constexpr u64 bootstrap = 0x1841c0, load = 0x185410, report = 0x44860;
    constexpr u64 initialize = 0xeeb70, version = 0xeef38, ask = 0xf6a14, before_draw = 0xf6b4c;
    Machine m;
    REQUIRE(m.arena);
    std::ifstream file("amberlith.nro", std::ios::binary);
    std::vector<u8> code(0x3a2000);
    REQUIRE(file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));
    const auto redirect = [&](u64 site, u64 destination) {
        const u32 branch = 0x14000000 | static_cast<u32>(((destination - (image + site)) >> 2) & 0x3ffffff);
        std::memcpy(code.data() + site, &branch, sizeof(branch));
    };
    redirect(bootstrap, m.guest.Bootstrap());
    redirect(report, kCaller + 4);
    redirect(before_draw, kCaller + 4);
    REQUIRE(m.arena->Map(image, 0x400000, T::Code, P::ReadExecute, code).Ok());
    REQUIRE(m.arena->Map(image + 0x1860000, 0x20000, T::Normal, P::ReadWrite).Ok());
    REQUIRE(m.arena->Map(image + 0x2870000, 0x10000, T::Normal, P::ReadWrite).Ok());
    m.Start(cpu::CodeImage{image, 0x1fd000, {}});
    REQUIRE(m.Run(image + load, {table, kName, 64}) == 1);
    REQUIRE_FALSE(m.error);
    const auto enter = [&](u64 offset) {
        cpu::Registers regs{};
        regs.pc = image + offset;
        regs.sp = stack;
        regs.x[19] = image + 0x20b000;
        regs.x[27] = table_page;
        m.calls.clear();
        m.RunRegisters(regs);
        REQUIRE_FALSE(m.error);
        return regs;
    };
    const auto init = enter(initialize);
    REQUIRE(init.x[3] == 1);
    CHECK(m.calls == std::vector{Function::DeviceBuilderSetDefaults, Function::DeviceBuilderSetFlags,
                                 Function::DeviceInitialize});
    const auto api = enter(version);
    CHECK(api.x[2] == 1);
    CHECK(api.x[3] == 1);
    CHECK(m.arena->Read<u32>(stack + 0x2c0) == 55);
    CHECK(m.arena->Read<u32>(stack + 0x3c0) == 8);
    m.Call("nvnDeviceSetWindowOriginMode", {device, 1});
    m.Call("nvnDeviceSetDepthMode", {device, 1});
    std::memcpy(m.arena->Base() + stack + 0xb8, &table, sizeof(table));
    std::memcpy(m.arena->Base() + stack + 0xc0, &device, sizeof(device));
    const auto answers = enter(ask);
    CHECK(m.calls.size() == 10);
    CHECK(m.arena->Read<u32>(stack + 0x40) == 0x48);
    CHECK(answers.x[23] == 1);
    CHECK(answers.x[24] == 1);
    for (u64 i = 0; i < 5; ++i) {
        CHECK(m.arena->Read<u8>(stack + 0x64 + i) == 1);
    }
    m.Call("nvnDeviceFinalize", {device});
}

} // namespace lichii::gpu::nvn::test
