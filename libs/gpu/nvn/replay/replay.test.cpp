#include "gpu/nvn/replay/replay.hpp"

#include <algorithm>
#include <limits>

#include <catch2/catch_test_macros.hpp>

namespace lichii::gpu::nvn {
namespace {

constexpr QueueId kA{1}, kB{2};
constexpr SyncpointId kPointA{11}, kPointB{12};
constexpr u64 kGpu = 0x100000000;
constexpr ImageView kDepth{{PoolId{8}, 0, 256, 0}, Format::D24UnormS8Uint, {8, 8}, Linear{32}};
constexpr Pipeline kGraphics{{ProgramKey{5}, {}}};

struct Backing final : Resources {
    std::shared_ptr<int> pool = std::make_shared<int>();
    std::weak_ptr<std::vector<std::byte>> staged;
    std::vector<BufferRange> writes;
    std::optional<Memory> reports;
    u32 lookups{};

    std::optional<Pinned<BufferRange>> Buffer(u64 address, u64 size) override {
        ++lookups;
        if (!pool || address < kGpu || size > 4096 || address - kGpu > 4096 - size) {
            return {};
        }
        return Pinned<BufferRange>{{PoolId{7}, address - kGpu, size, 0}, pool};
    }

    std::optional<Pinned<BufferRange>> IndexRange(u64 address) override {
        return Buffer(address, kGpu + 4096 - address);
    }

    std::optional<ReportTarget> ReportAddress(BufferRange range) const override {
        if (!reports) {
            return {};
        }
        return ReportTarget{*reports, reports->base + range.offset};
    }

    bool ValidTextureHandle(u64 handle) const override { return handle == 789; }

    std::optional<Pinned<SampledImage>> Texture(u64 handle, const DescriptorPools&) override {
        ++lookups;
        if (!ValidTextureHandle(handle) || !pool) {
            return {};
        }
        return Pinned<SampledImage>{{kDepth, SamplerId{17}}, pool};
    }

    std::optional<Pinned<BufferRange>> Upload(std::span<const std::byte> bytes) override {
        auto storage = std::make_shared<std::vector<std::byte>>(bytes.begin(), bytes.end());
        staged = storage;
        return Pinned<BufferRange>{{PoolId{9}, 0, bytes.size(), 0}, storage};
    }

    u64 Generation(BufferRange range) override {
        return static_cast<u64>(std::ranges::count_if(writes, [range](BufferRange write) {
            return range.pool == write.pool && range.offset < write.offset + write.size &&
                   write.offset < range.offset + range.size;
        }));
    }
    void Written(BufferRange range) override { writes.push_back(range); }
};

struct Trace final : Renderer {
    std::vector<std::string> events;
    std::vector<Direct> draws;
    std::vector<Indirect> indirect;
    std::vector<std::optional<ImageView>> depths;
    std::vector<Topology> topologies;
    std::vector<Raster> rasters;
    std::vector<std::optional<IndexBuffer>> indices;
    std::vector<DepthStencil> depth_states;
    std::vector<Viewport> viewports;
    std::vector<std::vector<Binding>> bindings;
    std::vector<ShaderHash> hashes;

    std::optional<shader::HostCaps> ShaderCaps(shader::Stage) const override { FAIL(); }
    std::expected<void, std::string> RegisterGraphics(Program, const shader::Translated&,
                                                      const shader::Translated&, u32) override {
        FAIL();
    }
    void Draw(const DrawState& state, const DrawCall& call) override {
        events.emplace_back("draw");
        CHECK(state.submission.queue == kA);
        CHECK(state.bindings.program.key == kGraphics.program.key);
        const auto shaders = state.bindings.program.shaders;
        hashes.assign(shaders.begin(), shaders.end());
        if (const auto* args = std::get_if<Indirect>(&call.arguments)) {
            indirect.push_back(*args);
        } else {
            draws.push_back(std::get<Direct>(call.arguments));
        }
        depths.push_back(state.depth);
        topologies.push_back(call.topology);
        rasters.push_back(state.raster);
        indices.push_back(state.indices);
        depth_states.push_back(state.depth_stencil);
        viewports.insert(viewports.end(), state.viewports.begin(), state.viewports.end());
        bindings.emplace_back(state.bindings.resources.begin(), state.bindings.resources.end());
    }
    void Dispatch(const DispatchState& state) override {
        events.emplace_back("dispatch");
        const auto [x, y, z] = std::get<Workgroups>(state.groups);
        CHECK(x == 3);
        CHECK(y == 4);
        CHECK(z == 5);
        CHECK(state.bindings.program.key == ProgramKey{7});
        REQUIRE(state.bindings.resources.size() == 1);
        const auto& slot = state.bindings.resources.front();
        CHECK(slot.set == 3);
        CHECK(slot.binding == 9);
        CHECK(std::get<BufferRange>(slot.resource) == BufferRange{PoolId{7}, 128, 16, 0});
    }
    void Clear(const DrawState& state, const ClearCall& call) override {
        events.emplace_back("clear");
        CHECK(state.depth == kDepth);
        const auto& clear = std::get<gpu::ClearDepthStencil>(call.value);
        CHECK(clear.depth == 0.625f);
        CHECK(clear.stencil == 9);
        CHECK(clear.stencil_mask == 0x7f);
    }
    void Copy(const CopyCall& call) override {
        events.emplace_back("copy");
        CHECK(std::get<BufferRange>(call.source) == BufferRange{PoolId{9}, 0, 4, 0});
        CHECK(std::get<BufferRange>(call.destination) == BufferRange{PoolId{7}, 20, 4, 0});
    }
    void Barrier(Submission, BarrierKind kind) override {
        if (kind == BarrierKind::Images) {
            events.emplace_back("images");
        } else {
            events.emplace_back(kind == BarrierKind::Order ? "order" : "all");
        }
    }
    void Wait(Submission, SyncpointId point, u64 value) override {
        events.push_back("wait" + std::to_string(static_cast<u32>(point)) + ":" + std::to_string(value));
    }
    void Signal(Submission submission, SyncpointId point, u64 value) override {
        CHECK(value == static_cast<u64>(submission.id));
        CHECK(point == (submission.queue == kA ? kPointA : kPointB));
        events.push_back("signal" + std::to_string(static_cast<u32>(point)) + ":" + std::to_string(value));
    }
    void Submit(Submission submission) override {
        events.push_back("submit" + std::to_string(static_cast<u32>(submission.queue)));
    }
    void Map(PoolId, GuestRange) override { FAIL(); }
    void LandWrites(GuestRange) override { FAIL(); }
    void WillRead(GuestRange) override { FAIL(); }
    void Unmap(GuestRange) override { FAIL(); }
    void Present(const PresentCall&) override { FAIL(); }
    std::expected<Capture, std::string> CaptureFrame(CaptureKind) override {
        return std::unexpected("no frame");
    }
    void RejectShader(ShaderHash, bool) override { FAIL(); }
};

struct Fixture {
    static constexpr u64 kCb = 0x1100, kPool = 0x1300, kBuilder = 0x1400, kData = 0x1500, kCommands = 0x3000;
    std::array<std::byte, 0x4000> bytes{};
    Memory memory{0x1000, bytes};
    Recorder recorder;
    Trace renderer;
    Backing resources;
    Replay replay{renderer, resources};

    explicit Fixture(ImageResolver image = {}) : recorder{memory, {}, std::move(image)} {
        REQUIRE(replay.Open(kA, kPointA));
        REQUIRE(replay.Open(kB, kPointB));
        Run("nvnMemoryPoolBuilderSetDefaults", {{kBuilder}});
        Run("nvnMemoryPoolBuilderSetStorage", {{kBuilder, kCommands, 0x2000}});
        REQUIRE(Run("nvnMemoryPoolInitialize", {{kPool, kBuilder}}) == 1);
        REQUIRE(Cmd("Initialize", 0x1000) == 1);
        Cmd("AddCommandMemory", kPool, 0, 0x2000);
        Cmd("AddControlMemory", 0x2000, 0x1000);
    }

    u64 Run(std::string_view name, Frame<u64> frame) {
        CAPTURE(name);
        auto result = recorder.Invoke(name, frame);
        REQUIRE(result);
        return *result;
    }
    u64 Cmd(std::string_view name, u64 a = 0, u64 b = 0, u64 c = 0, u64 d = 0, u64 e = 0) {
        return Run("nvnCommandBuffer" + std::string{name}, {{kCb, a, b, c, d, e}});
    }
    Handle End() { return Handle{Cmd("EndRecording")}; }
    void Include(Handle handle, bool copy = false) {
        REQUIRE(memory.Write(kData, handle));
        Cmd(copy ? "CopyCommands" : "CallCommands", 1, kData);
    }
    void Release(Handle handle) {
        Run("nvnDeviceFinalizeCommandHandle", {{0x1000, static_cast<u64>(handle)}});
    }
    Submission Send(QueueId queue, std::initializer_list<Handle> lists, Inputs inputs = {}) {
        auto submitted = replay.Submit(queue, recorder, lists, inputs);
        REQUIRE(submitted);
        return *submitted;
    }
};

TEST_CASE("A missing precise sample measurement stops the queue without signaling") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("ResetCounter", 1);
    f.Cmd("Barrier", 0);
    const auto submission = f.Send(kA, {f.End()});
    CHECK(f.replay.Pump() == 0);
    CHECK(f.replay.Failed());
    CHECK(f.renderer.events.empty());
    CHECK_FALSE(f.replay.Finished(submission));
}

TEST_CASE("Graphics timestamps round down without overflowing the intermediate product") {
    CHECK(GraphicsTicks(624) == 383);
    CHECK(GraphicsTicks(625) == 384);
    CHECK(Nanoseconds(383) == 623);
    CHECK(Nanoseconds(384) == 625);
    constexpr u64 periods = u64{1} << 53;
    CHECK(GraphicsTicks(periods * 625 + 624) == periods * 384 + 383);
    CHECK(Nanoseconds(periods * 384 + 383) == periods * 625 + 623);
}

TEST_CASE("Recorded D32F follows its color slot until rebind and stays pinned through retirement") {
    constexpr ImageView color{{PoolId{7}, 0, 256, 0}, Format::Rgba8Unorm, {8, 8}, Linear{32}};
    ImageView depth{{PoolId{8}, 0, 256, 0}, Format::D32Float, {8, 8}, Linear{32}};
    auto owner = std::make_shared<int>();
    std::weak_ptr<int> live = owner;
    Fixture f{[&](u64 texture, u64 view) -> std::expected<Pinned<ImageView>, Error> {
        if (texture == 1 && !view) {
            return Pinned<ImageView>{color, std::make_shared<int>()};
        }
        if (texture == 2 && view == 3) {
            return Pinned<ImageView>{depth, owner};
        }
        return std::unexpected(Error::InvalidObject);
    }};
    REQUIRE(f.memory.Write(f.kData, u64{1}));
    f.Cmd("BeginRecording");
    SECTION("Unsupported combinations consume no command bytes") {
        const auto reject = [&](u64 texture, u64 view, Error error) {
            auto result = f.recorder.Invoke("nvnCommandBufferSetRenderTargets",
                                            Frame<u64>{{f.kCb, 1, f.kData, 0, texture, view}});
            REQUIRE_FALSE(result);
            CHECK(result.error() == error);
        };
        reject(0, 3, Error::Unsupported);
        reject(1, 0, Error::Unsupported);
        reject(2, 4, Error::InvalidObject);
        depth.extent.width++;
        reject(2, 3, Error::Unsupported);
        depth.extent = color.extent;
        depth.storage = color.storage;
        reject(2, 3, Error::Unsupported);
        CHECK(f.Cmd("GetCommandMemoryUsed") == 0);
    }
    SECTION("An inherited depth resolve retains the mapping after a color-only rebind") {
        f.Cmd("SetRenderTargets", 1, f.kData, 0, 2, 3);
        const auto bind = f.End();
        const auto first = f.Send(kA, {bind});
        f.Release(bind);
        owner.reset();
        f.Cmd("BeginRecording");
        f.Cmd("ResolveDepthBuffer");
        const auto resolve = f.End();
        CHECK_FALSE(f.replay.Submit(kB, f.recorder, std::array{resolve}));
        f.Cmd("BeginRecording");
        f.Cmd("Barrier", 0);
        f.Include(resolve);
        REQUIRE(f.memory.Write(f.kData, u64{1}));
        f.Cmd("SetRenderTargets", 1, f.kData);
        f.Cmd("Barrier", 0x10);
        const auto list = f.End();
        const auto second = f.Send(kA, {list});
        f.Release(list);
        CHECK_FALSE(f.replay.Submit(kA, f.recorder, std::array{resolve}));
        f.Release(resolve);
        CHECK_FALSE(live.expired());
        REQUIRE(f.replay.Pump() == 2);
        CHECK(f.renderer.events == std::vector<std::string>{"signal11:1", "submit1", "order", "images", "all",
                                                            "signal11:2", "submit1"});
        CHECK(f.resources.writes.empty());
        REQUIRE(f.replay.Complete(first));
        CHECK_FALSE(live.expired());
        REQUIRE(f.replay.Complete(second));
        CHECK(live.expired());
    }
    SECTION("A later color-only bind detaches depth") {
        f.Cmd("SetRenderTargets", 1, f.kData, 0, 2, 3);
        const auto bind = f.End();
        owner.reset();
        const auto first = f.Send(kA, {bind});
        f.Release(bind);
        f.Cmd("BeginRecording");
        f.Cmd("DrawArrays", 4, 0, 3);
        f.Cmd("SetRenderTargets", 1, f.kData);
        f.Cmd("DrawArrays", 4, 0, 3);
        const auto draws = f.End();
        const auto second = f.Send(kA, {draws}, {.graphics = kGraphics});
        f.Release(draws);
        REQUIRE(f.replay.Pump() == 2);
        REQUIRE(f.renderer.depths.size() == 2);
        CHECK(f.renderer.depths[0] == depth);
        CHECK_FALSE(f.renderer.depths[1]);
        REQUIRE(f.replay.Complete(first));
        CHECK_FALSE(live.expired());
        REQUIRE(f.replay.Complete(second));
        CHECK(live.expired());
    }
}

TEST_CASE("ZCull saves conservative tile bounds and restores them without rewriting depth") {
    Fixture f;
    std::array<std::byte, 4096> bytes{};
    const Memory pool{0x20000, bytes};
    f.resources.reports = pool;
    const ImageView depth{{PoolId{7}, 0, 264, 0}, Format::D32Float, {33, 2}, Linear{132}};
    const auto owner = std::make_shared<int>();
    const Inputs inputs{.depth = Pinned<ImageView>{depth, owner}};
    constexpr u64 page = 512;
    using Bounds = std::array<f32, 4>;
    std::array<f32, 66> pixels;
    pixels.fill(.6f);
    pixels[32] = .25f;
    pixels[33] = .4f;
    pixels[65] = .75f;
    REQUIRE(pool.Write(pool.base, pixels));
    const auto address = pool.base + page;
    f.Cmd("BeginRecording");
    f.Cmd("SaveZCullData", kGpu + page, 288);
    const auto save = f.End();
    const auto first = f.Send(kA, {save}, inputs);
    CHECK(pool.Read<Bounds>(address) == Bounds{});
    REQUIRE(f.replay.Pump() == 1);
    REQUIRE(f.replay.Complete(first));
    CHECK(pool.Read<Bounds>(address) == Bounds{.4f, .6f, .25f, .75f});
    f.Cmd("BeginRecording");
    f.Cmd("RestoreZCullData", kGpu + page, 288);
    const auto restore = f.End();
    const auto second = f.Send(kA, {restore, save}, inputs);
    const Bounds wider{.1f, .8f, 0, 1};
    REQUIRE(pool.Write(address, wider));
    REQUIRE(f.replay.Pump() == 1);
    REQUIRE(f.replay.Complete(second));
    CHECK(pool.Read<Bounds>(address) == wider);
    f.Cmd("BeginRecording");
    f.Cmd("Barrier", 0x81);
    const auto third = f.Send(kA, {f.End(), save}, inputs);
    REQUIRE(f.replay.Pump() == 1);
    REQUIRE(f.replay.Complete(third));
    CHECK(pool.Read<Bounds>(address) == Bounds{.4f, .6f, .25f, .75f});
    pixels[0] = .9f;
    REQUIRE(pool.Write(pool.base, pixels));
    f.resources.Written(depth.storage);
    const auto fourth = f.Send(kA, {restore, save}, inputs);
    REQUIRE(f.replay.Pump() == 1);
    REQUIRE(f.replay.Complete(fourth));
    CHECK(pool.Read<Bounds>(address) == Bounds{.4f, .9f, .25f, .75f});
    CHECK(pool.Read<decltype(pixels)>(pool.base) == pixels);
}

TEST_CASE("ZCull validates the entire supplied range at submit and never aliases depth") {
    Fixture f;
    std::array<std::byte, 4096> bytes{};
    f.resources.reports = Memory{0x20000, bytes};
    const ImageView depth{{PoolId{7}, 0, 512, 0}, Format::D32Float, {8, 8}, BlockLinear{}};
    const Inputs inputs{.depth = Pinned<ImageView>{depth, std::make_shared<int>()}};
    for (auto name : {"SaveZCullData", "RestoreZCullData"}) {
        const auto record = [&](u64 address, u64 size) {
            f.Cmd("BeginRecording");
            f.Cmd(name, address, size);
            return std::array{f.End()};
        };
        const auto list = record(kGpu + 512, 256);
        CHECK_FALSE(f.replay.Submit(kA, f.recorder, list));
        CHECK_FALSE(f.replay.Submit(kA, f.recorder, record(kGpu + 512, 7), inputs));
        CHECK_FALSE(f.replay.Submit(kA, f.recorder, record(kGpu + 513, 256), inputs));
        CHECK_FALSE(f.replay.Submit(kA, f.recorder, record(kGpu + 480, 256), inputs));
        CHECK_FALSE(f.replay.Submit(kA, f.recorder, record(kGpu + 3840, 288), inputs));
        CHECK_FALSE(f.replay.Submit(kA, f.recorder, record(~u64{31}, 256), inputs));
        CHECK_FALSE(f.replay.Submit(kA, f.recorder, record(kGpu + 512, 0x100000100), inputs));
    }
    CHECK(f.replay.Pump() == 0);
    CHECK_FALSE(f.replay.Failed());
    CHECK(f.renderer.events.empty());
    CHECK(f.resources.writes.empty());
}

TEST_CASE("A ZCull range must fit every tile, including partial rows and columns") {
    struct Case {
        u32 width, height;
        u64 bytes;
    };
    for (const auto [width, height, size] :
         {Case{1, 1, 8}, Case{32, 32, 8}, Case{33, 1, 16}, Case{64, 64, 32}, Case{65, 64, 48},
          Case{65, 65, 72}, Case{129, 193, 280}}) {
        CAPTURE(width, height, size);
        Fixture f;
        std::vector<std::byte> bytes(4096 + width * height * sizeof(f32));
        const Memory memory{0x20000, bytes};
        f.resources.reports = memory;
        const ImageView depth{{PoolId{7}, 4096, bytes.size() - 4096, 0},
                              Format::D32Float,
                              {width, height},
                              Linear{width * sizeof(f32)}};
        const Inputs inputs{.depth = Pinned<ImageView>{depth, std::make_shared<int>()}};
        const auto submit = [&](u64 count) {
            f.Cmd("BeginRecording");
            f.Cmd("SaveZCullData", kGpu, count);
            f.Cmd("RestoreZCullData", kGpu, count);
            return f.replay.Submit(kA, f.recorder, std::array{f.End()}, inputs);
        };
        std::fill_n(bytes.begin(), 4096, std::byte{0xa5});
        CHECK_FALSE(submit(size - 1));
        REQUIRE(f.replay.Pump() == 0);
        CHECK(bytes.front() == std::byte{0xa5});
        REQUIRE(memory.Write(memory.base + bytes.size() - sizeof(f32), .5f));
        const auto accepted = submit(size);
        REQUIRE(accepted);
        REQUIRE(f.replay.Pump() == 1);
        REQUIRE(f.replay.Complete(*accepted));
        REQUIRE(f.resources.writes.size() == 1);
        CHECK(f.resources.writes.front().size == size);
        CHECK(memory.Read<f32>(memory.base + size - sizeof(f32)) == .5f);
        CHECK(bytes[size] == std::byte{0xa5});
    }
}

TEST_CASE("Nested ZCull commands wait before reading depth and hold both leases until retirement") {
    Fixture f;
    std::array<std::byte, 4096> bytes{};
    const Memory pool{0x20000, bytes};
    f.resources.reports = pool;
    const ImageView depth{{PoolId{7}, 0, 512, 0}, Format::D32Float, {8, 8}, BlockLinear{}};
    auto owner = std::make_shared<int>();
    std::weak_ptr<int> depth_live = owner, buffer_live = f.resources.pool;
    f.Cmd("BeginRecording");
    f.Cmd("SaveZCullData", kGpu + 512, 512);
    const auto inner = f.End();
    f.Cmd("BeginRecording");
    f.Include(inner);
    const auto outer = f.End();
    const std::array waits{Submission{kB, SubmissionId{1}}};
    const auto queued = f.Send(kA, {outer}, {.waits = waits, .depth = Pinned<ImageView>{depth, owner}});
    f.Release(inner);
    f.Release(outer);
    owner.reset();
    f.resources.pool.reset();
    REQUIRE(f.replay.Pump() == 0);
    REQUIRE(pool.Write(pool.base + 4, .7f));
    const auto gate = f.Send(kB, {});
    REQUIRE(f.replay.Pump() == 1);
    REQUIRE(f.replay.Complete(gate));
    REQUIRE(f.replay.Pump() == 1);
    CHECK_FALSE(depth_live.expired());
    CHECK_FALSE(buffer_live.expired());
    CHECK(pool.Read<f32>(pool.base + 516) == .7f);
    REQUIRE(f.resources.writes.size() == 1);
    CHECK(f.resources.writes.front() == BufferRange{PoolId{7}, 512, 8, 0});
    REQUIRE(f.replay.Complete(queued));
    CHECK(depth_live.expired());
    CHECK(buffer_live.expired());
}

TEST_CASE("Depth visibility requires one live D32F surface including layout padding") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("ResolveDepthBuffer");
    const std::array lists{f.End()};
    const ImageView valid{{PoolId{8}, 0, 512, 0}, Format::D32Float, {8, 8}, BlockLinear{}};
    auto depth = valid;
    auto owner = std::make_shared<int>();
    const auto submit = [&] {
        return f.replay.Submit(kA, f.recorder, lists, {.depth = Pinned<ImageView>{depth, owner}});
    };
    REQUIRE(submit());
    depth.storage.size--;
    CHECK_FALSE(submit());
    depth = valid;
    depth.storage.offset = ~u64{0} - 511;
    CHECK_FALSE(submit());
    depth = valid;
    depth.extent.width = 0;
    CHECK_FALSE(submit());
    depth = valid;
    depth.samples = 4;
    CHECK_FALSE(submit());
    depth = kDepth;
    CHECK_FALSE(submit());
    depth = valid;
    owner.reset();
    CHECK_FALSE(submit());
    REQUIRE(f.replay.Pump() == 1);
    CHECK(f.renderer.events == std::vector<std::string>{"images", "signal11:1", "submit1"});
}

TEST_CASE("Array binds snapshot immediate values and reread deferred guest arrays on each submission") {
    Fixture f;
    constexpr auto ranges = f.kData + 8, handles = f.kData + 48;
    constexpr std::array layout{
        Descriptor{{ResourceKind::Uniform, 0, 2}, 0, 0}, Descriptor{{ResourceKind::Uniform, 0, 3}, 0, 1},
        Descriptor{{ResourceKind::Texture, 1, 7}, 1, 2}, Descriptor{{ResourceKind::Texture, 1, 8}, 1, 3}};
    const Inputs inputs{.graphics = Pipeline{kGraphics.program, layout}};
    const auto write = [&](u64 offset, u64 handle) {
        REQUIRE(f.memory.Write(
            ranges, std::array{VertexRange{kGpu + offset, 16}, VertexRange{kGpu + offset + 32, 24}}));
        REQUIRE(f.memory.Write(handles, std::array<u64, 2>{789, handle}));
    };
    write(0, 789);
    f.Cmd("BeginRecording");
    f.Cmd("BindUniformBuffers", 0, 2, 2, ranges);
    f.Cmd("BindTextures", 1, 7, 2, handles);
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Cmd("BindUniformBuffersDeferred", 0, 2, 2, ranges);
    f.Cmd("BindTexturesDeferred", 1, 7, 2, handles);
    f.Cmd("DrawArrays", 4, 0, 3);
    const auto list = f.End();
    f.Cmd("BeginRecording");
    f.Include(list, true);
    const auto copy = f.End();
    f.Cmd("BeginRecording");
    f.Cmd("BindUniformBuffers", 0, 2, 0, 0);
    f.Cmd("BindTexturesDeferred", 1, 7, 0, 0);
    f.Cmd("DrawArrays", 4, 0, 3);
    const auto inherited = f.End();
    write(128, 789);
    f.Send(kA, {list}, inputs);
    write(256, 789);
    f.Send(kA, {copy}, inputs);
    write(384, 999);
    CHECK_FALSE(f.replay.Submit(kA, f.recorder, std::array{list}, inputs));
    CHECK_FALSE(f.replay.Submit(kB, f.recorder, std::array{inherited}, inputs));
    f.Send(kA, {inherited}, inputs);
    REQUIRE(f.replay.Pump() == 3);
    constexpr std::array offsets{0u, 128u, 0u, 256u, 256u};
    REQUIRE(f.renderer.bindings.size() == offsets.size());
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        const auto& bindings = f.renderer.bindings[i];
        REQUIRE(bindings.size() == 4);
        CHECK(std::get<BufferRange>(bindings[0].resource).offset == offsets[i]);
        CHECK(std::get<BufferRange>(bindings[1].resource).offset == offsets[i] + 32);
        CHECK(std::get<SampledImage>(bindings[2].resource).image == kDepth);
        CHECK(std::get<SampledImage>(bindings[3].resource).image == kDepth);
    }
    REQUIRE(f.memory.Write(ranges, VertexRange{}));
    f.Cmd("BeginRecording");
    f.Cmd("BindUniformBuffersDeferred", 0, 2, 1, ranges);
    f.Send(kA, {f.End()});
    CHECK_FALSE(f.replay.Submit(kA, f.recorder, std::array{inherited}, inputs));
}

TEST_CASE("Unsupported attachment and viewport slots do not overwrite slot zero") {
    Fixture f;
    f.Cmd("BeginRecording");
    const auto reject = [&](std::string_view name, Frame<u64> args) {
        CAPTURE(name);
        const auto result = f.recorder.Invoke(name, args);
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::Unsupported);
    };
    for (auto name : {"nvnCommandBufferSetScissors", "nvnCommandBufferSetViewports"}) {
        reject(name, {{f.kCb, 1, 1, f.kData}});
        reject(name, {{f.kCb, 0, 2, f.kData}});
    }
    reject("nvnCommandBufferDiscardColor", {{f.kCb, 1}});
    REQUIRE(f.memory.Write(f.kData, std::array<i32, 4>{0, 0, -1, 5}));
    reject("nvnCommandBufferSetScissors", {{f.kCb, 0, 1, f.kData}});
    REQUIRE(f.memory.Write(f.kData, std::array<f32, 4>{0, 0, 2, -1}));
    reject("nvnCommandBufferSetViewports", {{f.kCb, 0, 1, f.kData}});
    CHECK(f.Cmd("GetCommandMemoryUsed") == 0);
}

TEST_CASE("Discard checks the current attachment and does not write the image") {
    Fixture f;
    const ImageView color{{PoolId{9}, 0, 256, 0}, Format::Rgba8Unorm, {8, 8}, Linear{32}};
    const Inputs color_only{.color = Pinned<ColorTarget>{{color}, f.resources.pool}};
    const Inputs depth_only{.depth = Pinned<ImageView>{kDepth, f.resources.pool}};
    f.Cmd("BeginRecording");
    f.Cmd("DiscardColor", 0);
    const auto discard_color = f.End();
    f.Cmd("BeginRecording");
    f.Cmd("DiscardDepthStencil");
    const auto discard_depth = f.End();
    CHECK_FALSE(f.replay.Submit(kA, f.recorder, std::array{discard_color}, depth_only));
    CHECK_FALSE(f.replay.Submit(kA, f.recorder, std::array{discard_depth}, color_only));
    f.Send(kA, {discard_color}, color_only);
    f.Send(kA, {discard_depth}, depth_only);
    REQUIRE(f.replay.Pump() == 2);
    CHECK(f.resources.writes.empty());
}

TEST_CASE("Color-only draws suppress depth and stencil without erasing the queue's bind") {
    Fixture f;
    constexpr u64 defaults = 0x88888c40a;
    f.Cmd("BeginRecording");
    REQUIRE(f.memory.Write(f.kData, defaults));
    f.Cmd("BindDepthStencilState", f.kData);
    f.Cmd("DrawArrays", 4, 0, 3);
    REQUIRE(f.memory.Write(f.kData, defaults | 0x41));
    f.Cmd("BindDepthStencilState", f.kData);
    f.Cmd("DrawArrays", 4, 0, 3);
    const auto initial = f.End();
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 0, 3);
    const auto inherited = f.End();
    auto depth = kDepth;
    depth.format = Format::D32Float;
    const ImageView color{{PoolId{9}, 0, 256, 0}, Format::Rgba8Unorm, {8, 8}, Linear{32}};
    f.Send(kA, {initial}, {.graphics = kGraphics, .color = Pinned<ColorTarget>{{color}, f.resources.pool}});
    f.Send(kA, {inherited}, {.graphics = kGraphics, .depth = Pinned<ImageView>{depth, f.resources.pool}});
    f.Send(kA, {inherited}, {.graphics = kGraphics, .depth = Pinned<ImageView>{kDepth, f.resources.pool}});
    REQUIRE(f.replay.Pump() == 3);
    const auto& states = f.renderer.depth_states;
    REQUIRE(states.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(states[i].depth_test.has_value() == (i >= 2));
        CHECK(states[i].depth_write == (i >= 2));
        CHECK(states[i].stencil_test == (i == 3));
    }
}

TEST_CASE("Per-face stencil values survive copied commands, rebinds and submission boundaries") {
    Fixture f;
    constexpr u64 kAlways = 0x88888c448;
    f.Cmd("BeginRecording");
    f.Cmd("SetStencilValueMask", 3, 0x1f0);
    f.Cmd("SetStencilMask", 1, 0x130);
    f.Cmd("SetStencilRef", 2, 0x13f);
    const auto setup = f.End();
    f.Cmd("BeginRecording");
    f.Include(setup, true);
    REQUIRE(f.memory.Write(f.kData, kAlways));
    f.Cmd("BindDepthStencilState", f.kData);
    f.Cmd("DrawArrays", 4, 0, 3);
    const auto first = f.End();
    f.Release(setup);
    f.Cmd("BeginRecording");
    f.Cmd("SetStencilRef", 1, 0x44);
    f.Cmd("SetStencilValueMask", 2, 0x0f);
    REQUIRE(f.memory.Write(f.kData, kAlways | (2ull << 23)));
    f.Cmd("BindDepthStencilState", f.kData);
    f.Cmd("DrawArrays", 4, 0, 3);
    const Inputs inputs{.graphics = kGraphics, .depth = Pinned<ImageView>{kDepth, f.resources.pool}};
    f.Send(kA, {first}, inputs);
    f.Send(kA, {f.End()}, inputs);
    REQUIRE(f.replay.Pump() == 2);
    const auto& draws = f.renderer.depth_states;
    REQUIRE(draws.size() == 2);
    CHECK(draws[0].front.reference == 0);
    CHECK(draws[0].back.compare_mask == 0xf0);
    CHECK(draws[0].front.pass == StencilOp::Keep);
    CHECK(draws[1].front.reference == 0x44);
    CHECK(draws[1].back.compare_mask == 0x0f);
    CHECK(draws[1].front.pass == StencilOp::Replace);
    for (const auto& draw : draws) {
        CHECK(draw.front.compare_mask == 0xf0);
        CHECK(draw.front.write_mask == 0x30);
        CHECK(draw.back.reference == 0x3f);
        CHECK(draw.back.write_mask == 0xff);
    }
}

TEST_CASE("Depth ranges and bounds survive copied lists, state binds and a failed submission") {
    Fixture f;
    auto depth = kDepth;
    depth.format = Format::D32Float;
    const Inputs inputs{.graphics = kGraphics, .depth = Pinned<ImageView>{depth, f.resources.pool}};
    f.Cmd("BeginRecording");
    REQUIRE(f.memory.Write(f.kData, std::array{0.75f, 0.25f}));
    f.Cmd("SetDepthRanges", 0, 1, f.kData);
    f.Run("nvnCommandBufferSetDepthBounds", {{f.kCb, 1}, {0.375f, 0.625f}});
    const auto source = f.End();
    f.Cmd("BeginRecording");
    f.Include(source, true);
    f.Cmd("SetViewport", 1, 2, 7, 6);
    f.Cmd("SetScissor", 2, 3, 5, 4);
    REQUIRE(f.memory.Write(f.kData, u64{0x88888c409}));
    f.Cmd("BindDepthStencilState", f.kData);
    f.Cmd("DrawArrays", 4, 0, 3);
    const auto initial = f.End();
    f.Release(source);
    f.Send(kA, {initial}, {.graphics = kGraphics});

    f.Cmd("BeginRecording");
    f.Run("nvnCommandBufferSetDepthRange", {{f.kCb}, {0.f, 1.f}});
    f.Cmd("SetDepthBounds", 0);
    f.Cmd("DrawArrays", 4, 0, 3);
    CHECK_FALSE(f.replay.Submit(kA, f.recorder, std::array{f.End()}));
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Run("nvnCommandBufferSetDepthRange", {{f.kCb}, {0.125f, 1.f}});
    f.Cmd("SetDepthBounds", 0);
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Send(kA, {f.End()}, inputs);
    REQUIRE(f.replay.Pump() == 2);
    const auto& states = f.renderer.depth_states;
    REQUIRE(states.size() == 3);
    CHECK_FALSE(states[0].depth_bounds);
    CHECK(states[1].depth_bounds == std::array{0.375f, 0.625f});
    CHECK(states[1].depth_test == Compare::Less);
    CHECK_FALSE(states[2].depth_bounds);
    REQUIRE(f.renderer.viewports.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& v = f.renderer.viewports[i];
        CHECK(v.x == 1);
        CHECK(v.y == 2);
        CHECK(v.width == 7);
        CHECK(v.height == 6);
        REQUIRE(v.scissor);
        CHECK(v.scissor->x == 2);
        CHECK(v.scissor->y == 3);
        CHECK(v.scissor->width == 5);
        CHECK(v.scissor->height == 4);
        CHECK(v.min_depth == (i == 2 ? 0.125f : 0.75f));
        CHECK(v.max_depth == (i == 2 ? 1.f : 0.25f));
    }
}

TEST_CASE("An invalid precision axis cannot change command accounting or the other axis") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("SetSubpixelPrecisionBias", 2, 1);
    for (auto bad : {std::array<u64, 2>{9, 0}, std::array<u64, 2>{0, ~u64{}}}) {
        const auto result = f.recorder.Invoke("nvnCommandBufferSetSubpixelPrecisionBias",
                                              Frame<u64>{{f.kCb, bad[0], bad[1]}});
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::Unsupported);
        CHECK(f.Cmd("GetCommandMemoryUsed") == 128);
    }
    const auto list = f.recorder.Snapshot(f.End());
    REQUIRE(list);
    REQUIRE(list->size() == 1);
    CHECK((std::get<SetSubpixelBias>(list->front()).bias == SubpixelBias{2, 1}));
}

TEST_CASE("Conservative coverage survives nested lists, polygon binds and a refused batch") {
    Fixture f;
    const Inputs inputs{.graphics = kGraphics};
    f.Cmd("BeginRecording");
    f.Run("nvnCommandBufferSetConservativeRasterDilate", {{f.kCb}, {0.5f}});
    f.Cmd("SetSubpixelPrecisionBias", 3, 7);
    f.Cmd("SetConservativeRasterEnable", 1);
    f.Cmd("SetProvokingVertexMode", 1);
    const auto settings = f.End();
    f.Cmd("BeginRecording");
    f.Include(settings);
    REQUIRE(f.memory.Write(f.kData, u32{16}));
    f.Cmd("BindPolygonState", f.kData);
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Send(kA, {f.End()}, inputs);

    f.Cmd("BeginRecording");
    f.Cmd("SetConservativeRasterEnable", 0);
    f.Cmd("DrawArrays", 4, 0, 3);
    CHECK_FALSE(f.replay.Submit(kA, f.recorder, std::array{f.End()}, inputs));
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Cmd("SetSubpixelPrecisionBias", 0, 0);
    f.Cmd("SetConservativeRasterEnable", 0);
    f.Cmd("SetProvokingVertexMode", 0);
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Cmd("SetConservativeRasterEnable", 1);
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Send(kA, {f.End()}, inputs);
    REQUIRE(f.replay.Pump() == 2);
    const auto& states = f.renderer.rasters;
    REQUIRE(states.size() == 4);
    for (size_t i = 0; i < states.size(); ++i) {
        CHECK(states[i].conservative == (i != 2));
        CHECK(states[i].provoking_vertex == (i < 2 ? ProvokingVertex::Last : ProvokingVertex::First));
        CHECK(states[i].dilation == Dilation::HalfPixel);
        CHECK((states[i].subpixel_bias == (i < 2 ? SubpixelBias{3, 7} : SubpixelBias{})));
    }
}

TEST_CASE("Unsupported conservative draw forms reject the whole submission") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("SetConservativeRasterEnable", 1);
    f.Cmd("DrawArrays", 4, 0, 3);
    SECTION("lines") {
        f.Cmd("DrawArrays", 1, 0, 6);
    }
    SECTION("incomplete triangle") {
        f.Cmd("DrawArrays", 4, 0, 4);
    }
    SECTION("instanced") {
        f.Cmd("DrawArraysInstanced", 4, 0, 3, 0, 2);
    }
    SECTION("base instance") {
        f.Cmd("DrawArraysInstanced", 4, 0, 3, 1, 1);
    }
    SECTION("indexed") {
        f.Cmd("DrawElements", 4, 1, 3, kGpu);
    }
    SECTION("indirect") {
        f.Cmd("DrawArraysIndirect", 4, kGpu);
    }
    const auto result = f.replay.Submit(kA, f.recorder, std::array{f.End()}, {.graphics = kGraphics});
    REQUIRE_FALSE(result);
    CHECK(result.error() == ReplayError::InvalidCommand);
    CHECK(f.replay.Pump() == 0);
    CHECK(f.renderer.rasters.empty());
}

TEST_CASE("DrawTexture refuses coverage that a blit cannot reproduce") {
    Fixture f;
    const ImageView color{{PoolId{9}, 0, 256, 0}, Format::Rgba8Unorm, {8, 8}, Linear{32}};
    const Inputs inputs{.color = Pinned<ColorTarget>{{color}, f.resources.pool}, .upper_left = true};
    REQUIRE(f.memory.Write(f.kData, std::array{0.f, 0.f, 8.f, 8.f}));
    f.Cmd("BeginRecording");
    SECTION("coverage") {
        f.Cmd("SetConservativeRasterEnable", 1);
    }
    SECTION("grid") {
        f.Cmd("SetSubpixelPrecisionBias", 0, 1);
    }
    f.Cmd("DrawTexture", 789, f.kData, f.kData);
    const auto result = f.replay.Submit(kA, f.recorder, std::array{f.End()}, inputs);
    REQUIRE_FALSE(result);
    CHECK(result.error() == ReplayError::InvalidCommand);
    CHECK(f.resources.lookups == 0);
}

TEST_CASE("DrawTexture cannot blit past active depth bounds") {
    Fixture f;
    auto depth = kDepth;
    depth.format = Format::D32Float;
    const ImageView color{{PoolId{9}, 0, 256, 0}, Format::Rgba8Unorm, {8, 8}, Linear{32}};
    const Inputs inputs{.depth = Pinned<ImageView>{depth, f.resources.pool},
                        .color = Pinned<ColorTarget>{{color}, f.resources.pool},
                        .upper_left = true};
    REQUIRE(f.memory.Write(f.kData, std::array{0.f, 0.f, 8.f, 8.f}));
    f.Cmd("BeginRecording");
    f.Run("nvnCommandBufferSetDepthBounds", {{f.kCb, 1}, {0.25f, 0.75f}});
    f.Cmd("DrawTexture", 789, f.kData, f.kData);
    const auto result = f.replay.Submit(kA, f.recorder, std::array{f.End()}, inputs);
    REQUIRE_FALSE(result);
    CHECK(result.error() == ReplayError::InvalidCommand);
    CHECK(f.resources.lookups == 0);
}

TEST_CASE("Unrepresentable depth commands fail before changing the list") {
    Fixture f;
    f.Cmd("BeginRecording");
    const auto reject = [&](std::string_view name, Frame<u64> frame, Error error = Error::Unsupported) {
        const auto result = f.recorder.Invoke(name, frame);
        REQUIRE_FALSE(result);
        CHECK(result.error() == error);
    };
    reject("nvnCommandBufferSetDepthRanges", {{f.kCb, 1, 1, f.kData}});
    reject("nvnCommandBufferSetDepthRanges", {{f.kCb, 0, 2, f.kData}});
    reject("nvnCommandBufferSetDepthRanges", {{f.kCb, 0, 1, 0x4ffc}}, Error::InvalidMemory);
    reject("nvnCommandBufferSetDepthRange", {{f.kCb}, {-1.f, 1.f}});
    reject("nvnCommandBufferSetDepthBounds", {{f.kCb, 1}, {1.f, 0.f}});
    CHECK(f.Cmd("GetCommandMemoryUsed") == 0);
}

TEST_CASE("Depth and stencil writes advance the attachment generation but read-only draws do not") {
    Fixture f;
    f.Cmd("BeginRecording");
    constexpr u64 defaults = 0x88888c40a;
    const auto draw = [&](u64 bits) {
        REQUIRE(f.memory.Write(f.kData, bits));
        f.Cmd("BindDepthStencilState", f.kData);
        f.Cmd("DrawArrays", 4, 0, 3);
    };
    draw(defaults | 1);
    draw((defaults & ~u64{2}) | 0x41);
    draw((defaults & ~u64{2}) | 0x40 | (u64{2} << 35));
    f.Send(kA, {f.End()}, {.graphics = kGraphics, .depth = Pinned<ImageView>{kDepth, f.resources.pool}});
    REQUIRE(f.replay.Pump() == 1);
    REQUIRE(f.renderer.draws.size() == 3);
    REQUIRE(f.resources.writes.size() == 2);
    CHECK(f.resources.writes[0] == kDepth.storage);
    CHECK(f.resources.writes[1].generation == 1);
}

TEST_CASE("Instanced draws keep distinct vertex and instance origins and skip empty work") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("DrawArraysInstanced", 4, 7, 6, 2, 3);
    f.Run("nvnCommandBufferDrawElementsInstanced", {{f.kCb, 4, 1, 6, kGpu + 4084, 0xfffffffe, 5, 4}});
    f.Cmd("DrawArraysInstanced", 4, 0, 6, 0, 0);
    f.Run("nvnCommandBufferDrawElementsInstanced", {{f.kCb, 4, 1, 6, ~u64{}, 0, 1, 0}});
    f.Cmd("DrawArrays", 4, 0, 3);
    const auto handle = f.End();
    f.Send(kA, {handle}, {.graphics = kGraphics});
    f.Release(handle);
    REQUIRE(f.replay.Pump() == 1);
    REQUIRE(f.renderer.draws.size() == 3);
    const auto& draws = f.renderer.draws;
    CHECK(draws[0].first == 7);
    CHECK(draws[0].count == 6);
    CHECK(draws[0].first_instance == 2);
    CHECK(draws[0].instances == 3);
    CHECK_FALSE(f.renderer.indices[0]);
    CHECK(draws[1].first == 0);
    CHECK(draws[1].count == 6);
    CHECK(draws[1].base_vertex == -2);
    CHECK(draws[1].first_instance == 5);
    CHECK(draws[1].instances == 4);
    REQUIRE(f.renderer.indices[1]);
    CHECK(f.renderer.indices[1]->buffer == BufferRange{PoolId{7}, 4084, 12, 0});
    CHECK(draws[2].first_instance == 0);
    CHECK(draws[2].instances == 1);
}

TEST_CASE("Invalid instance ranges reject submission before any draw executes") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 0, 3);
    SECTION("negative base instance") {
        f.Cmd("DrawArraysInstanced", 4, 0, 6, ~0u, 2);
    }
    SECTION("negative instance count") {
        f.Cmd("DrawArraysInstanced", 4, 0, 6, 0, ~0u);
    }
    SECTION("indexed negative base instance") {
        f.Run("nvnCommandBufferDrawElementsInstanced", {{f.kCb, 4, 1, 6, kGpu, 0, ~0u, 2}});
    }
    SECTION("indexed negative instance count") {
        f.Run("nvnCommandBufferDrawElementsInstanced", {{f.kCb, 4, 1, 6, kGpu, 0, 2, ~0u}});
    }
    const auto result = f.replay.Submit(kA, f.recorder, std::array{f.End()}, {.graphics = kGraphics});
    REQUIRE_FALSE(result);
    CHECK(result.error() == ReplayError::InvalidCommand);
    CHECK(f.replay.Pump() == 0);
    CHECK(f.renderer.events.empty());
}

TEST_CASE("Direct indices pin exact subranges at submit and refresh generations at execution") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("DrawElements", 4, 0, 3, kGpu + 4093);
    f.Cmd("DrawElements", 4, 2, 3, kGpu + 4084);
    f.Cmd("DrawElementsBaseVertex", 4, 1, 3, kGpu + 4090, 12);
    f.Cmd("DrawElements", 4, 2, 0, ~u64{});
    f.Cmd("DrawArrays", 4, 1, 3);
    const auto handle = f.End();
    const auto sent = f.Send(kA, {handle}, {.graphics = kGraphics});
    f.Release(handle);
    std::weak_ptr lease = f.resources.pool;
    f.resources.pool.reset();
    f.resources.Written({PoolId{7}, 4084, 4, 0});
    REQUIRE(f.replay.Pump() == 1);
    REQUIRE(f.renderer.indices.size() == 4);
    const auto check = [&](u32 i, IndexType type, u64 bytes, u64 generation, i32 base) {
        const auto& index = f.renderer.indices[i];
        REQUIRE(index);
        CHECK(index->type == type);
        CHECK(index->buffer == BufferRange{PoolId{7}, 4096 - bytes, bytes, generation});
        CHECK(f.renderer.draws[i].base_vertex == base);
    };
    check(0, IndexType::U8, 3, 0, 0);
    check(1, IndexType::U32, 12, 1, 0);
    check(2, IndexType::U16, 6, 0, 12);
    CHECK_FALSE(f.renderer.indices.back());
    CHECK_FALSE(lease.expired());
    REQUIRE(f.replay.Complete(sent));
    CHECK(lease.expired());
}

TEST_CASE("A waiting render condition pins its counts but reads them after the wait") {
    for (bool readable : {true, false}) {
        CAPTURE(readable);
        Fixture f;
        std::array<std::byte, 24> bytes{};
        f.resources.reports = Memory{kGpu, std::span{bytes}.first(readable ? 24 : 16)};
        f.Cmd("BeginRecording");
        f.Cmd("SetRenderEnableConditional", 1, kGpu);
        f.Cmd("DrawArrays", 4, 0, 3);
        const auto list = f.End();
        const std::array waits{Submission{kB, SubmissionId{1}}};
        const auto sent = f.Send(kA, {list}, {.waits = waits, .graphics = kGraphics});
        f.Release(list);
        std::weak_ptr lease = f.resources.pool;
        f.resources.pool.reset();
        REQUIRE_FALSE(lease.expired());
        REQUIRE(f.replay.Pump() == 0);
        const auto producer = f.Send(kB, {});
        REQUIRE(f.replay.Pump() == 1);
        REQUIRE(f.resources.reports->Write(kGpu, u64{1} << 32));
        REQUIRE(f.replay.Complete(producer));
        CHECK(f.replay.Pump() == (readable ? 1 : 0));
        CHECK(f.replay.Failed() == !readable);
        CHECK(f.renderer.draws.size() == (readable ? 1 : 0));
        CHECK_FALSE(lease.expired());
        CHECK(f.replay.Complete(sent) == readable);
        CHECK(lease.expired() == readable);
    }
}

TEST_CASE("Render enable persists across lists but never crosses queues") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("SetRenderEnable", 0);
    f.Send(kA, {f.End()});
    f.Cmd("BeginRecording");
    f.Cmd("DrawArraysIndirect", 4, kGpu);
    f.Cmd("Barrier", 0);
    f.Send(kA, {f.End()}, {.graphics = kGraphics});
    f.Cmd("BeginRecording");
    f.Run("nvnCommandBufferClearDepthStencil", {{f.kCb, 1, 9, 0x17f}, {0.625f}});
    f.Send(kB, {f.End()}, {.depth = Pinned<ImageView>{kDepth, f.resources.pool}});
    REQUIRE(f.replay.Pump() == 3);
    CHECK(f.renderer.indirect.empty());
    CHECK(f.renderer.events == std::vector<std::string>{"signal11:1", "submit1", "order", "signal11:2",
                                                        "submit1", "clear", "signal12:1", "submit2"});
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Cmd("SetRenderEnable", 1);
    f.Cmd("DrawArrays", 4, 3, 3);
    f.Send(kA, {f.End()}, {.graphics = kGraphics});
    REQUIRE(f.replay.Pump() == 1);
    REQUIRE(f.renderer.draws.size() == 1);
    CHECK(f.renderer.draws.front().first == 3);
}

TEST_CASE("Indirect records pin the maximum span but refresh count, commands and indices at execution") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("DrawArraysIndirect", 4, kGpu + 4080);
    f.Run("nvnCommandBufferMultiDrawElementsIndirectCount",
          {{f.kCb, 4, 1, kGpu + 4090, kGpu + 4028, kGpu, 3, 24}});
    f.Cmd("MultiDrawArraysIndirectCount", 4, kGpu + 128, kGpu, 2, 0);
    const auto handle = f.End();
    const auto sent = f.Send(kA, {handle}, {.graphics = kGraphics});
    f.Release(handle);
    std::weak_ptr lease = f.resources.pool;
    f.resources.pool.reset();
    f.resources.Written({PoolId{7}, 0, 4, 0});
    f.resources.Written({PoolId{7}, 4092, 4, 0});
    REQUIRE(f.replay.Pump() == 1);
    const auto& calls = f.renderer.indirect;
    REQUIRE(calls.size() == 3);
    CHECK(calls[0].commands == BufferRange{PoolId{7}, 4080, 16, 1});
    CHECK_FALSE(calls[0].count);
    CHECK(calls[1].commands == BufferRange{PoolId{7}, 4028, 68, 1});
    CHECK(calls[1].count == BufferRange{PoolId{7}, 0, 4, 1});
    CHECK(calls[1].stride == 24);
    CHECK(calls[1].max_count == 3);
    REQUIRE(f.renderer.indices[1]);
    CHECK(f.renderer.indices[1]->buffer == BufferRange{PoolId{7}, 4090, 6, 1});
    CHECK(calls[2].commands == BufferRange{PoolId{7}, 128, 32, 0});
    CHECK(calls[2].stride == 16);
    CHECK_FALSE(lease.expired());
    REQUIRE(f.replay.Complete(sent));
    CHECK(lease.expired());
}

TEST_CASE("Indirect submit rejects invalid strides, addresses and unbacked tails") {
    Fixture f;
    const auto reject = [&](u64 ib, u64 args, u64 count, u64 stride, ReplayError error) {
        f.Cmd("BeginRecording");
        f.Run("nvnCommandBufferMultiDrawElementsIndirectCount", {{f.kCb, 4, 1, ib, args, count, 2, stride}});
        const auto result = f.replay.Submit(kA, f.recorder, std::array{f.End()}, {.graphics = kGraphics});
        REQUIRE_FALSE(result);
        CHECK(result.error() == error);
    };
    for (auto stride : {16ull, 21ull, 0x100000014ull, ~0ull}) {
        reject(kGpu, kGpu, kGpu, stride, ReplayError::InvalidCommand);
    }
    reject(kGpu + 1, kGpu, kGpu, 20, ReplayError::InvalidMemory);
    reject(kGpu, kGpu + 2, kGpu, 20, ReplayError::InvalidMemory);
    reject(kGpu, kGpu, kGpu + 1, 20, ReplayError::InvalidMemory);
    reject(kGpu, ~u64{3}, kGpu, 20, ReplayError::InvalidMemory);
    reject(kGpu, kGpu + 4060, kGpu, 20, ReplayError::MissingResource);
    reject(kGpu, kGpu, kGpu + 4096, 20, ReplayError::MissingResource);
    reject(kGpu + 4096, kGpu, kGpu, 20, ReplayError::MissingResource);
    f.Cmd("BeginRecording");
    f.Cmd("MultiDrawArraysIndirectCount", 4, kGpu, kGpu, (1u << 18) + 1, 16);
    const auto result = f.replay.Submit(kA, f.recorder, std::array{f.End()}, {.graphics = kGraphics});
    REQUIRE_FALSE(result);
    CHECK(result.error() == ReplayError::LimitExceeded);
    CHECK(f.replay.Pump() == 0);
}

TEST_CASE("Point size and line width survive list copies and reset independently in queue order") {
    Fixture f;
    f.Cmd("BeginRecording");
    for (auto name : {"nvnCommandBufferSetPointSize", "nvnCommandBufferSetLineWidth"}) {
        for (auto size :
             {0.f, -1.f, std::numeric_limits<f32>::infinity(), std::numeric_limits<f32>::quiet_NaN()}) {
            const auto result = f.recorder.Invoke(name, Frame<u64>{{f.kCb}, {size}});
            REQUIRE_FALSE(result);
            CHECK(result.error() == Error::Unsupported);
        }
    }
    CHECK(f.Cmd("GetCommandMemoryUsed") == 0);
    f.Run("nvnCommandBufferSetPointSize", {{f.kCb}, {16}});
    f.Run("nvnCommandBufferSetLineWidth", {{f.kCb}, {4}});
    const auto sizes = f.End();
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 0, 0, 1);
    f.Include(sizes, true);
    f.Release(sizes);
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Send(kA, {f.End()}, {.graphics = kGraphics});
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 0, 0, 1);
    f.Run("nvnCommandBufferSetPointSize", {{f.kCb}, {1}});
    f.Cmd("DrawArrays", 1, 0, 2);
    f.Run("nvnCommandBufferSetLineWidth", {{f.kCb}, {1}});
    f.Cmd("DrawArrays", 0, 0, 1);
    f.Cmd("DrawArrays", 1, 0, 2);
    f.Send(kA, {f.End()}, {.graphics = kGraphics});
    REQUIRE(f.replay.Pump() == 2);
    const auto& draws = f.renderer.rasters;
    REQUIRE(draws.size() == 6);
    CHECK(draws[0].point_size == 1);
    CHECK(draws[2].point_size == 16);
    CHECK(draws[3].line_width == 4);
    CHECK(draws[4].point_size == 1);
    CHECK(draws[5].line_width == 1);
}

TEST_CASE("The queue preserves restart across submissions and snapshots changes per indexed draw") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("SetPrimitiveRestart", 1, 64);
    f.Send(kA, {f.End()});
    f.Cmd("BeginRecording");
    f.Cmd("DrawElementsIndirect", 5, 1, kGpu + 64, kGpu);
    f.Cmd("SetPrimitiveRestart", 0, 64);
    f.Cmd("DrawElementsIndirect", 5, 1, kGpu + 64, kGpu);
    f.Send(kA, {f.End()}, {.graphics = kGraphics});
    REQUIRE(f.replay.Pump() == 2);
    REQUIRE(f.renderer.indices.size() == 2);
    REQUIRE(f.renderer.indices[0]);
    REQUIRE(f.renderer.indices[1]);
    CHECK(f.renderer.indices[0]->restart == 64);
    CHECK_FALSE(f.renderer.indices[1]->restart);
}

TEST_CASE("Raster switches survive list copies and failed submissions without changing earlier draws") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("SetRasterizerDiscard", 1);
    f.Cmd("SetDepthClamp", 1);
    f.Cmd("SetProvokingVertexMode", 0);
    const auto switches = f.End();
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Include(switches, true);
    const auto copy = f.End();
    f.Release(switches);
    f.Send(kA, {copy}, {.graphics = kGraphics});
    f.Cmd("BeginRecording");
    f.Cmd("SetRasterizerDiscard", 0);
    f.Cmd("SetDepthClamp", 0);
    f.Cmd("SetProvokingVertexMode", 1);
    f.Cmd("DrawElements", 4, 1, 3, kGpu + 4096);
    REQUIRE_FALSE(f.replay.Submit(kA, f.recorder, std::array{f.End()}, {.graphics = kGraphics}));
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Cmd("SetRasterizerDiscard", 0);
    f.Cmd("SetProvokingVertexMode", 1);
    f.Cmd("DrawArraysIndirect", 4, kGpu);
    f.Cmd("SetDepthClamp", 0);
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Send(kA, {f.End()}, {.graphics = kGraphics});
    REQUIRE(f.replay.Pump() == 2);
    const auto& draws = f.renderer.rasters;
    REQUIRE(draws.size() == 4);
    CHECK(draws[0].provoking_vertex == ProvokingVertex::PreferLast);
    CHECK_FALSE(draws[0].discard);
    CHECK_FALSE(draws[0].depth_clamp);
    CHECK(draws[1].provoking_vertex == ProvokingVertex::First);
    CHECK(draws[1].discard);
    CHECK(draws[1].depth_clamp);
    CHECK(draws[2].provoking_vertex == ProvokingVertex::Last);
    CHECK_FALSE(draws[2].discard);
    CHECK(draws[2].depth_clamp);
    CHECK_FALSE(draws[3].depth_clamp);
}

TEST_CASE("Direct indexed replay rejects invalid index ranges before execution") {
    Fixture f;
    const auto reject = [&](u64 type, u64 count, u64 address, ReplayError error) {
        f.Cmd("BeginRecording");
        f.Cmd("DrawElements", 4, type, count, address);
        const auto result = f.replay.Submit(kA, f.recorder, std::array{f.End()}, {.graphics = kGraphics});
        REQUIRE_FALSE(result);
        CHECK(result.error() == error);
    };
    reject(3, 1, kGpu, ReplayError::InvalidCommand);
    reject(1, ~0u, kGpu, ReplayError::InvalidCommand);
    reject(1, 1, kGpu + 1, ReplayError::InvalidMemory);
    reject(2, 2, ~u64{3}, ReplayError::InvalidMemory);
    reject(2, 3, kGpu + 4088, ReplayError::MissingResource);
    CHECK(f.replay.Pump() == 0);
    CHECK(f.renderer.events.empty());
}

TEST_CASE("A future fence blocks only its queue and never retires on renderer submission") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("Barrier", 1);
    const auto list = f.End();
    std::array waits{Submission{kB, SubmissionId{2}}};
    const auto first = f.Send(kA, {list}, {.waits = waits});
    waits[0] = {};
    const auto second = f.Send(kA, {});
    CHECK_FALSE(f.replay.Close(kB));
    CHECK(f.replay.Pump() == 0);
    CHECK_FALSE(f.replay.Complete(first));
    const auto one = f.Send(kB, {});
    const auto two = f.Send(kB, {});
    CHECK(f.renderer.events.empty());
    CHECK(f.replay.Pump() == 2);
    CHECK_FALSE(f.replay.Complete(two));
    CHECK_FALSE(f.replay.Finished(one));
    CHECK(f.replay.Complete(one));
    CHECK(f.replay.Pump() == 0);
    CHECK_FALSE(f.replay.Complete(one));
    CHECK(f.replay.Complete(two));
    CHECK(f.replay.Close(kB));
    CHECK(f.replay.Pump() == 2);
    CHECK(f.replay.Pump() == 0);
    CHECK_FALSE(f.replay.Close(kA));
    CHECK(f.replay.Complete(first));
    CHECK(f.replay.Complete(second));
    CHECK(f.replay.Finished(second));
    CHECK(f.replay.Close(kA));
    CHECK(f.renderer.events == std::vector<std::string>{"signal12:1", "submit2", "signal12:2", "submit2",
                                                        "wait12:2", "order", "signal11:1", "submit1",
                                                        "signal11:2", "submit1"});
}

TEST_CASE("Nested calls and copied lists survive handle release and reuse of the recorder's guest pool") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 2, 7, 4);
    const auto leaf = f.End();
    f.Cmd("BeginRecording");
    f.Include(leaf);
    f.Cmd("Barrier", 0x10);
    const auto inner = f.End();
    f.Cmd("BeginRecording");
    f.Include(inner, true);
    f.Include(inner);
    f.Cmd("DrawArrays", 3, 8, 5);
    const auto outer = f.End();
    std::array hashes{ShaderHash{55}};
    const auto sent = f.Send(kA, {outer, leaf}, {.graphics = Pipeline{{ProgramKey{5}, hashes}}});
    hashes[0] = ShaderHash{};
    f.Release(inner);
    f.Release(outer);
    f.Cmd("AddCommandMemory", f.kPool, 0, 0x2000);
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 99, 99);
    f.End();
    CHECK_FALSE(f.recorder.Snapshot(leaf));
    f.Run("nvnMemoryPoolFinalize", {{f.kPool}});
    f.bytes.fill(std::byte{0xff});
    CHECK(f.replay.Pump() == 1);
    CHECK(f.renderer.events ==
          std::vector<std::string>{"draw", "all", "draw", "all", "draw", "draw", "signal11:1", "submit1"});
    CHECK(f.renderer.topologies ==
          std::vector{Topology::LineLoop, Topology::LineLoop, Topology::LineStrip, Topology::LineLoop});
    REQUIRE(f.renderer.draws.size() == 4);
    CHECK(f.renderer.draws[0].first == 7);
    CHECK(f.renderer.draws[2].count == 5);
    CHECK(f.renderer.hashes == std::vector{ShaderHash{55}});
    CHECK(f.replay.Complete(sent));
}

TEST_CASE("Replay pins uploads and bindings and refreshes only overlapping generations in execution order") {
    Fixture f;
    constexpr u32 word = 0xf0ab1221;
    REQUIRE(f.memory.Write(f.kData, word));
    f.Cmd("BeginRecording");
    f.Cmd("UpdateUniformBuffer", kGpu, 128, 20, 4, f.kData);
    const auto update = f.End();
    f.Cmd("BeginRecording");
    f.Cmd("BindUniformBuffer", 0, 2, kGpu, 128);
    f.Cmd("BindStorageBuffer", 5, 2, kGpu + 128, 16);
    f.Cmd("BindTexture", 1, 3, 789);
    f.Cmd("DrawElementsBaseVertex", 4, 1, 6, kGpu + 500, 0xfffffffe);
    f.Include(update, true);
    f.Cmd("DrawArrays", 4, 5, 3);
    f.Cmd("DispatchCompute", 3, 4, 5);
    f.Run("nvnCommandBufferClearDepthStencil", {{f.kCb, 1, 9, 0x17f}, {0.625f}});
    const auto list = f.End();
    f.Release(update);
    const std::array graphics{Descriptor{{ResourceKind::Uniform, 0, 2}, 1, 4},
                              Descriptor{{ResourceKind::Texture, 1, 3}, 2, 6, 1}};
    const std::array compute{Descriptor{{ResourceKind::Storage, 5, 2}, 3, 9, 0, true}};
    std::weak_ptr<int> pool = f.resources.pool;
    const auto sent = f.Send(kA, {list},
                             {.graphics = Pipeline{kGraphics.program, graphics},
                              .compute = Pipeline{{ProgramKey{7}, {}}, compute},
                              .depth = Pinned<ImageView>{kDepth, f.resources.pool}});
    f.Release(list);
    f.bytes.fill(std::byte{});
    f.resources.pool.reset();
    const auto lookups = f.resources.lookups;
    CHECK(f.resources.writes.empty());
    CHECK(f.replay.Pump() == 1);
    CHECK(f.resources.lookups == lookups);
    CHECK(f.resources.writes ==
          std::vector<BufferRange>{{PoolId{7}, 20, 4, 0}, {PoolId{7}, 128, 16, 0}, kDepth.storage});
    CHECK_FALSE(pool.expired());
    REQUIRE_FALSE(f.resources.staged.expired());
    CHECK(std::ranges::equal(*f.resources.staged.lock(), std::as_bytes(std::span{&word, 1})));
    CHECK(f.renderer.events ==
          std::vector<std::string>{"draw", "copy", "draw", "dispatch", "clear", "signal11:1", "submit1"});
    REQUIRE(f.renderer.draws.size() == 2);
    CHECK(f.renderer.draws[0].first == 0);
    CHECK(f.renderer.draws[0].base_vertex == -2);
    REQUIRE(f.renderer.indices[0]);
    CHECK(f.renderer.indices[0]->type == IndexType::U16);
    CHECK(f.renderer.indices[0]->buffer == BufferRange{PoolId{7}, 500, 12, 0});
    CHECK_FALSE(f.renderer.indices[1]);
    const auto& before = f.renderer.bindings[0];
    const auto& after = f.renderer.bindings[1];
    REQUIRE(before.size() == 2);
    REQUIRE(after.size() == 2);
    CHECK(std::get<BufferRange>(before[0].resource) == BufferRange{PoolId{7}, 0, 128, 0});
    CHECK(std::get<BufferRange>(after[0].resource) == BufferRange{PoolId{7}, 0, 128, 1});
    CHECK(after[1].element == 1);
    CHECK(std::get<SampledImage>(after[1].resource).sampler == SamplerId{17});
    REQUIRE(f.replay.Complete(sent));
    CHECK(f.resources.staged.expired());
    CHECK_FALSE(pool.expired());
    CHECK(f.replay.Close(kA));
    CHECK(pool.expired());
}

TEST_CASE("In-flight indexed draws retain their own range until their exact fence retires") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("DrawElementsBaseVertex", 4, 2, 3, kGpu, 0);
    const auto list = f.End();
    std::weak_ptr<int> first = f.resources.pool;
    const auto one = f.Send(kA, {list}, {.graphics = kGraphics});
    f.resources.pool = std::make_shared<int>();
    std::weak_ptr<int> second = f.resources.pool;
    const auto two = f.Send(kA, {list}, {.graphics = kGraphics});
    f.resources.pool.reset();
    CHECK(f.replay.Pump() == 2);
    CHECK_FALSE(f.replay.Complete(two));
    CHECK_FALSE(first.expired());
    CHECK_FALSE(second.expired());
    REQUIRE(f.replay.Complete(one));
    CHECK(first.expired());
    CHECK_FALSE(second.expired());
    REQUIRE(f.replay.Complete(two));
    CHECK(second.expired());
}

TEST_CASE("Rejected nested calls roll back slots, uploads, fence values and every earlier root") {
    Fixture f;
    f.Cmd("BeginRecording");
    f.Cmd("BindUniformBuffer", 0, 2, kGpu, 32);
    const auto bind = f.End();
    const auto bound = f.Send(kA, {bind});
    f.Cmd("BeginRecording");
    f.Cmd("BindUniformBuffer", 0, 2, kGpu + 32, 32);
    f.Cmd("UpdateUniformBuffer", kGpu, 128, 20, 4, f.kData);
    const auto bad = f.End();
    f.Cmd("BeginRecording");
    f.Include(bind);
    const auto parent = f.End();
    f.Release(bind);
    auto result = f.replay.Submit(kA, f.recorder, std::array{bad, parent});
    REQUIRE_FALSE(result);
    CHECK(result.error() == ReplayError::InvalidHandle);
    CHECK(f.resources.staged.expired());
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 0, 3);
    const auto draw = f.End();
    const std::array layout{Descriptor{{ResourceKind::Uniform, 0, 2}, 0, 2}};
    const Inputs inputs{.graphics = Pipeline{kGraphics.program, layout}};
    CHECK_FALSE(f.replay.Submit(kB, f.recorder, std::array{draw}, inputs));
    const auto next = f.Send(kA, {draw}, inputs);
    CHECK(next.id == SubmissionId{2});
    CHECK(f.replay.Pump() == 2);
    REQUIRE(f.renderer.bindings.size() == 1);
    REQUIRE(f.renderer.bindings.front().size() == 1);
    CHECK(std::get<BufferRange>(f.renderer.bindings[0][0].resource).offset == 0);
    CHECK(f.resources.writes.empty());
    CHECK(f.replay.Complete(bound));
    CHECK(f.replay.Complete(next));
}

TEST_CASE(
    "Replay rejects malformed recordings, invalid arguments and missing resources before issuing work") {
    Fixture f;
    const auto reject = [&](ReplayError error) {
        const auto result = f.replay.Submit(kA, f.recorder, std::array{f.End()}, {.graphics = kGraphics});
        REQUIRE_FALSE(result);
        CHECK(result.error() == error);
    };
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 1, 3);
    REQUIRE(f.memory.Write(f.kCommands, ~u64{}));
    reject(ReplayError::InvalidMemory);
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 15, 0, 2);
    reject(ReplayError::InvalidCommand);
    f.Cmd("BeginRecording");
    f.Cmd("DrawElementsBaseVertex", 4, 3, 1, kGpu, 0);
    reject(ReplayError::InvalidCommand);
    f.Cmd("BeginRecording");
    f.Cmd("DrawElementsBaseVertex", 4, 2, 3, ~u64{} - 1, 0);
    reject(ReplayError::InvalidMemory);
    f.Cmd("BeginRecording");
    f.Cmd("BindTexture", 1, 3, 999);
    reject(ReplayError::MissingResource);
    f.Cmd("BeginRecording");
    f.Cmd("DispatchCompute", 1, 2, 3);
    reject(ReplayError::MissingResource);
    f.Cmd("BeginRecording");
    f.Cmd("Barrier", 256);
    reject(ReplayError::InvalidCommand);
    CHECK(f.replay.Pump() == 0);
    CHECK(f.renderer.events.empty());
}

TEST_CASE("A flat list over the remaining work limit is rejected before decoding its guest records") {
    Fixture f;
    f.Cmd("BeginRecording");
    const auto empty = f.End();
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 4, 0, 3);
    const auto draw = f.End();
    std::vector<Handle> roots(1 << 18, empty);
    roots.back() = draw;
    REQUIRE(f.memory.Write(f.kCommands, ~u64{}));
    const auto result = f.replay.Submit(kA, f.recorder, roots, {.graphics = kGraphics});
    REQUIRE_FALSE(result);
    CHECK(result.error() == ReplayError::LimitExceeded);
    CHECK(f.replay.Pump() == 0);
}

TEST_CASE("Bounded snapshots charge guest and spilled updates cumulatively and accept exact limits") {
    Fixture f;
    REQUIRE(f.memory.Write(f.kData, u64{0x87654321}));
    f.Cmd("BeginRecording");
    f.Cmd("UpdateUniformBuffer", kGpu, 128, 20, 4, f.kData);
    f.Cmd("UpdateUniformBuffer", kGpu, 128, 24, 4, f.kData);
    const auto guest = f.End();
    f.Cmd("BeginRecording");
    f.Cmd("Barrier", 1);
    f.Cmd("UpdateUniformBuffer", kGpu, 128, 28, 5, f.kData);
    const auto spill = f.End();
    SnapshotBudget short_guest{2, 7};
    const auto rejected = f.recorder.Snapshot(guest, short_guest);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error() == Error::LimitExceeded);
    CHECK(short_guest.commands == 2);
    CHECK(short_guest.upload_bytes == 7);
    SnapshotBudget budget{4, 12};
    REQUIRE(f.recorder.Snapshot(guest, budget));
    CHECK(budget.commands == 2);
    CHECK(budget.upload_bytes == 4);
    const auto short_spill = f.recorder.Snapshot(spill, budget);
    REQUIRE_FALSE(short_spill);
    CHECK(short_spill.error() == Error::LimitExceeded);
    ++budget.upload_bytes;
    const auto exact = f.recorder.Snapshot(spill, budget);
    REQUIRE(exact);
    REQUIRE(exact->size() == 2);
    CHECK(std::get<UpdateUniform>(exact->back()).data.size() == 5);
    CHECK(budget.commands == 0);
    CHECK(budget.upload_bytes == 0);
    CHECK(f.recorder.Snapshot(spill));
}

TEST_CASE("An exponential call tree fails within the replay work budget") {
    Fixture f;
    f.Cmd("BeginRecording");
    auto root = f.End();
    for (int i = 0; i < 20; ++i) {
        f.Cmd("BeginRecording");
        f.Include(root);
        f.Include(root);
        root = f.End();
    }
    const auto result = f.replay.Submit(kA, f.recorder, std::array{root});
    REQUIRE_FALSE(result);
    CHECK(result.error() == ReplayError::LimitExceeded);
    CHECK(f.replay.Pump() == 0);
}

TEST_CASE("Queues reject invalid identities, unachievable local waits and stale completions") {
    Fixture f;
    CHECK_FALSE(f.replay.Open(kA, SyncpointId{99}));
    CHECK_FALSE(f.replay.Open(QueueId{99}, kPointB));
    CHECK_FALSE(f.replay.Submit(QueueId{99}, f.recorder, {}));
    CHECK_FALSE(f.replay.Finished({kA, SubmissionId{}}));
    CHECK_FALSE(f.replay.Complete({QueueId{99}, SubmissionId{1}}));
    CHECK(f.replay.Close(kB));
    CHECK_FALSE(f.replay.Submit(kB, f.recorder, {}));
    for (auto wait : {Submission{kB, SubmissionId{1}}, Submission{kA, SubmissionId{1}},
                      Submission{kA, SubmissionId{}}, Submission{QueueId{99}, SubmissionId{1}}}) {
        const auto result = f.replay.Submit(kA, f.recorder, {}, {.waits = std::span{&wait, 1}});
        REQUIRE_FALSE(result);
        CHECK(result.error() == ReplayError::InvalidWait);
    }
    CHECK(f.replay.Pump() == 0);
}

} // namespace
} // namespace lichii::gpu::nvn
