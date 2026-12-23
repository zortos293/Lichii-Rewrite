#include "gpu/vk/renderer/renderer.hpp"

#include "gpu/vk/pipeline/patch.hpp"
#include "os/kernel/memory/memory.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spirv-tools/libspirv.hpp>

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>

#include "stream.flat.frag.inc"
#include "stream.frag.inc"
#include "stream.patch.vert.inc"
#include "stream.point.tese.inc"
#include "stream.tese.inc"
#include "stream.vert.inc"

namespace lichii::gpu::vk {
namespace {

constexpr u64 kBase = 0x400000, kOffset = 64, kTarget = 1024;
constexpr PoolId kPool{1};
constexpr u32 kWidth = 16, kHeight = 8;
constexpr Program kProgram{ProgramKey{7}, {}};
using Vertex = std::array<f32, 10>;
constexpr std::array kVertices{
    Vertex{},
    Vertex{0, -1, -1, 0.25f, 1, 0, 1, 1, 1, 1},
    Vertex{0, 1, -1, 0.25f, 1, 0, 1, 1, 1, 1},
    Vertex{0, -1, 1, 0.25f, 1, 0, 1, 1, 1, 1},
};

struct Scene {
    std::unique_ptr<os::memory::Arena> arena = os::memory::Arena::Create(32, {.direct_cpu = true});
    std::unique_ptr<VulkanRenderer> gpu;
    std::array<VertexStream, 1> streams{VertexStream{0, {}, sizeof(Vertex), {}}};
    std::array<Attribute, 3> attributes{Attribute{0, 0, 4, Format::Rgb32Float},
                                        Attribute{1, 0, 16, Format::Rg32Float},
                                        Attribute{2, 0, 24, Format::Rgba32Float}};
    Viewport viewport{0, 0, kWidth, kHeight, 0.25f, 0.75f, Rect{2, 1, 11, 5}};
    std::optional<ColorTarget> color;
    DrawState state{.submission = {},
                    .bindings = {kProgram, {}},
                    .streams = streams,
                    .attributes = attributes,
                    .colors = {&color, 1},
                    .viewports = {&viewport, 1},
                    .raster = {.cull = Cull::Back, .clockwise = true}};
    Direct draw{3, 1};

    explicit Scene(std::span<const u32> fragment = kFragment) {
        REQUIRE(arena);
        const auto page = arena->HostPage();
        REQUIRE(arena->Map(kBase, page, os::MemoryType::Normal, os::MemoryPermission::ReadWrite).Ok());
        auto opened = Device::OpenHeadless();
        REQUIRE(opened);
        REQUIRE((*opened)->Caps().driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE);
        auto renderer = VulkanRenderer::Create(
            std::move(*opened), memory::Tracker::Create({arena->CpuBase(), 32}, page),
            [&](GuestRange range) { return std::span{arena->CpuBase() + range.address, range.size}; });
        REQUIRE(renderer);
        gpu = std::move(*renderer);
        gpu->Map(kPool, {kBase, page});
        const auto stage = [](std::span<const u32> words) {
            return shader::Translated{{words.begin(), words.end()}, {}};
        };
        REQUIRE(gpu->RegisterGraphics(kProgram, stage(kVertex), stage(fragment), 0));
        REQUIRE(gpu->WillWrite({kBase + kOffset, sizeof(kVertices)}));
        std::memcpy(arena->CpuBase() + kBase + kOffset, kVertices.data(), sizeof(kVertices));
        streams[0].buffer = Resolve(kOffset, sizeof(kVertices));
        color = ColorTarget{{Resolve(kTarget, kWidth * kHeight * 4),
                             Format::Rgba8Unorm,
                             {kWidth, kHeight},
                             Linear{kWidth * 4}}};
    }

    BufferRange Resolve(u64 offset, u64 size) {
        const auto result = gpu->Resolve(kPool, offset, size);
        REQUIRE(result);
        return *result;
    }

    void Indices(IndexType type, const auto& values) {
        constexpr u64 offset = 772;
        REQUIRE(gpu->WillWrite({kBase + offset, sizeof(values)}));
        std::memcpy(arena->CpuBase() + kBase + offset, values.data(), sizeof(values));
        state.indices = IndexBuffer{Resolve(offset, sizeof(values)), type, {}};
        streams[0].buffer = Resolve(kOffset, streams[0].buffer.size);
        color->image.storage = Resolve(kTarget, kWidth * kHeight * 4);
    }

    void Render() {
        gpu->Draw(state, {Topology::Triangles, draw});
        gpu->LandWrites({});
        if (gpu->Failure()) {
            FAIL(gpu->Failure()->operation << ": " << gpu->Failure()->result);
        }
    }

    void CheckPixels(u32 inside) {
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                CAPTURE(x, y);
                const auto row = viewport.height > 0 ? y : kHeight - 1 - y;
                const bool covered = x >= 2 && x < 13 && y >= 1 && y < 6 && x + 2 * row < 15;
                CHECK(arena->Read<u32>(kBase + kTarget + 4 * (y * kWidth + x)) == (covered ? inside : 0));
            }
        }
    }
};

TEST_CASE("Control stages specialize the output count and sparse evaluation inputs within device limits") {
    spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_3);
    for (const auto size : {1u, 3u, 4u, 32u}) {
        for (const auto mask : {0u, 1u << 5, 0x40000011u, 0x7fffffffu}) {
            CAPTURE(size, mask);
            REQUIRE(validator.Validate(pipeline::ControlShader(size, mask)));
        }
    }
    VkPhysicalDeviceLimits limits{};
    limits.maxVertexOutputComponents = 24;
    limits.maxFragmentInputComponents = 4;
    limits.maxTessellationControlPerVertexInputComponents = 24;
    limits.maxTessellationControlPerVertexOutputComponents = 24;
    limits.maxTessellationEvaluationInputComponents = 24;
    limits.maxTessellationEvaluationOutputComponents = 8;
    limits.maxTessellationControlPerPatchOutputComponents = 6;
    limits.maxTessellationControlTotalOutputComponents = 38;
    const auto locations = [&] {
        return pipeline::PatchLocations(limits, 4, kPatchVertex, kEvaluation, kFragment);
    };
    CHECK(locations() == 1u << 5);
    SECTION("sparse input location") {
        limits.maxTessellationControlPerVertexInputComponents = 20;
    }
    SECTION("patch levels") {
        limits.maxTessellationControlPerPatchOutputComponents = 5;
    }
    SECTION("combined output") {
        limits.maxTessellationControlTotalOutputComponents = 37;
    }
    SECTION("evaluation outputs") {
        limits.maxTessellationEvaluationOutputComponents = 7;
    }
    CHECK_THROWS_AS(locations(), Error);
}

TEST_CASE("A generated control stage forwards positions, attributes and six independent patch levels") {
    Scene scene;
    const std::array hashes{ShaderHash{1}, ShaderHash{2}, ShaderHash{3}};
    const Program program{ProgramKey{8}, hashes};
    const auto stage = [](std::span<const u32> words) {
        return shader::Translated{{words.begin(), words.end()}, {}};
    };
    const auto vertex = stage(kPatchVertex), fragment = stage(kFragment);
    auto evaluation = stage(kEvaluation);
    evaluation.resources.push_back({3, 0, shader::UniformBuffer{0, 32, false}});
    auto& gpu = *scene.gpu;
    CHECK_FALSE(gpu.RegisterPatches(program, vertex, fragment, fragment, 80));
    CHECK_FALSE(gpu.RegisterPatches(program, vertex, evaluation, fragment, 76));
    CHECK_FALSE(gpu.RegisterPatches({program.key, {}}, vertex, evaluation, fragment, 80));
    REQUIRE(gpu.RegisterPatches(program, vertex, evaluation, fragment, 80));
    CHECK_FALSE(gpu.RegisterGraphics(program, vertex, fragment, 0));
    scene.state.raster = {};
    scene.viewport = {0, 0, kWidth, kHeight, 0, 1, {}};
    std::array<f32, 20> push{};
    std::array<f32, 8> expected{};
    const Binding uniform{3, 0, 0, std::as_bytes(std::span{expected})};
    scene.state.bindings = {program, {&uniform, 1}, std::as_bytes(std::span{push})};
    auto& points = scene.state.patch_control_points;
    points = 3;
    SECTION("conservative spans do not replace patch stages") {
        scene.state.raster.conservative = true;
        gpu.Draw(scene.state, {Topology::Patches, Direct{3}});
        REQUIRE(gpu.Failure());
        CHECK(gpu.Failure()->operation == "conservative direct triangles");
        scene.CheckPixels(0);
    }
    SECTION("conservative triangles cannot use an evaluation stage") {
        scene.state.raster.conservative = true;
        points = 0;
        gpu.Draw(scene.state, {Topology::Triangles, Direct{3}});
        REQUIRE(gpu.Failure());
        scene.CheckPixels(0);
    }
    SECTION("wrong topology") {
        gpu.Draw(scene.state, {Topology::Triangles, scene.draw});
        REQUIRE(gpu.Failure());
        scene.CheckPixels(0);
    }
    SECTION("no evaluation stage") {
        scene.state.bindings = {kProgram, {}};
        gpu.Draw(scene.state, {Topology::Patches, scene.draw});
        REQUIRE(gpu.Failure());
        scene.CheckPixels(0);
    }
    SECTION("missing control-stage input") {
        const Program incompatible{ProgramKey{9}, hashes};
        REQUIRE(gpu.RegisterPatches(incompatible, stage(kVertex), evaluation, fragment, 80));
        scene.state.bindings.program = incompatible;
        gpu.Draw(scene.state, {Topology::Patches, scene.draw});
        REQUIRE(gpu.Failure());
        CHECK(gpu.Failure()->operation == "tessellation stage interface");
        scene.CheckPixels(0);
    }
    SECTION("point mode without point size") {
        const Program point{ProgramKey{9}, hashes};
        REQUIRE(gpu.RegisterPatches(point, vertex, stage(kPointEvaluation), fragment, 80));
        scene.state.bindings = {point, {}, std::as_bytes(std::span{push})};
        push.fill(1);
        gpu.Draw(scene.state, {Topology::Patches, scene.draw});
        REQUIRE(gpu.Failure());
        CHECK(gpu.Failure()->operation == "tessellation point mode");
        scene.CheckPixels(0);
    }
    SECTION("rejected evaluation module") {
        gpu.RejectShader(hashes[1], true);
        gpu.Draw(scene.state, {Topology::Patches, scene.draw});
        REQUIRE(gpu.Failure());
        scene.CheckPixels(0);
    }
    SECTION("discard retains patch stages and the evaluation uniform") {
        expected = {3, 5, 6, 7, 2, 8, std::bit_cast<f32>(points)};
        std::copy_n(expected.begin() + 4, 2, push.begin() + 14);
        std::copy_n(expected.begin(), 4, push.begin() + 16);
        for (bool discard : {true, false}) {
            scene.state.raster.discard = discard;
            scene.streams[0].buffer = scene.Resolve(kOffset, sizeof(kVertices));
            scene.color->image.storage = scene.Resolve(kTarget, kWidth * kHeight * 4);
            gpu.Draw(scene.state, {Topology::Patches, scene.draw});
            gpu.LandWrites({});
            REQUIRE_FALSE(gpu.Failure());
            for (u32 i = 0; i < kWidth * kHeight; ++i) {
                CHECK(scene.arena->Read<u32>(kBase + kTarget + 4 * i) == (discard ? 0u : 0xffffffffu));
            }
        }
    }
    SECTION("patch levels and sizes change between draws") {
        for (const auto count : {3u, 4u, 3u}) {
            points = count;
            const auto level = static_cast<f32>(count);
            expected = {level, 5, 6, 7, 2, level + 5, std::bit_cast<f32>(count)};
            std::copy_n(expected.begin() + 4, 2, push.begin() + 14);
            std::copy_n(expected.begin(), 4, push.begin() + 16);
            scene.streams[0].buffer = scene.Resolve(kOffset, sizeof(kVertices));
            scene.color->image.storage = scene.Resolve(kTarget, kWidth * kHeight * 4);
            gpu.Draw(scene.state, {Topology::Patches, Direct{count, 4 - count}});
            gpu.LandWrites({});
            if (gpu.Failure()) {
                FAIL(gpu.Failure()->operation);
            }
            for (u32 i = 0; i < kWidth * kHeight; ++i) {
                CHECK(scene.arena->Read<u32>(kBase + kTarget + 4 * i) ==
                      (count == 4 ? 0xff00ffffu : 0xffffffffu));
            }
        }
    }
}

TEST_CASE("A vertex stage without feedback outputs cannot silently accept a capture target") {
    Scene scene;
    scene.state.feedback = FeedbackTarget{scene.Resolve(2048, 256), scene.Resolve(2304, 4)};
    scene.gpu->Draw(scene.state, {Topology::Triangles, scene.draw});
    REQUIRE(scene.gpu->Failure());
    CHECK(scene.gpu->Failure()->result == VK_ERROR_FEATURE_NOT_PRESENT);
    scene.CheckPixels(0);
}

TEST_CASE("Pool-backed attributes feed the signed viewport, scissor and depth range") {
    Scene scene;
    SECTION("positive height") {}
    SECTION("negative height") {
        scene.viewport.y = kHeight;
        scene.viewport.height = -float(kHeight);
        scene.state.raster.clockwise = false;
    }
    SECTION("unchanged winding culls the reflected triangle") {
        scene.viewport.y = kHeight;
        scene.viewport.height = -float(kHeight);
        scene.Render();
        scene.CheckPixels(0);
        return;
    }
    scene.Render();
    scene.CheckPixels(0xff6000ff);
}

TEST_CASE("Draws rebind a new range, then pick up a host edit at the same offset") {
    Scene scene;
    scene.Render();
    scene.CheckPixels(0xff6000ff);
    constexpr auto offset = kOffset + sizeof(kVertices);
    auto vertices = kVertices;
    for (const auto red : {0.f, 1.f}) {
        for (auto& vertex : vertices) {
            vertex[4] = red;
            vertex[5] = 1;
        }
        REQUIRE(scene.gpu->WillWrite({kBase + offset, sizeof(vertices)}));
        std::memcpy(scene.arena->CpuBase() + kBase + offset, vertices.data(), sizeof(vertices));
        scene.streams[0].buffer = scene.Resolve(offset, sizeof(vertices));
        scene.color->image.storage = scene.Resolve(kTarget, kWidth * kHeight * 4);
        scene.Render();
        scene.CheckPixels(red == 0 ? 0xff60ff00 : 0xff60ffff);
    }
}

TEST_CASE("Sparse bindings fetch the first instance and keep the pool alive through unmap") {
    Scene scene;
    constexpr std::array<f32, 8> kTints{0, 0, 0, 0, 1, 1, 0, 1};
    constexpr auto offset = kOffset + sizeof(kVertices);
    REQUIRE(scene.gpu->WillWrite({kBase + offset, sizeof(kTints)}));
    std::memcpy(scene.arena->CpuBase() + kBase + offset, kTints.data(), sizeof(kTints));
    const std::array streams{VertexStream{5, scene.Resolve(offset, sizeof(kTints)), 16, 1}, scene.streams[0]};
    scene.state.streams = streams;
    scene.attributes[2] = Attribute{2, 5, 0, Format::Rgba32Float};
    scene.draw.first_instance = 1;
    scene.gpu->Draw(scene.state, {Topology::Triangles, scene.draw});
    scene.gpu->Unmap({kBase, scene.arena->HostPage()});
    REQUIRE_FALSE(scene.gpu->Failure());
    CHECK_FALSE(scene.gpu->Resolve(kPool, kOffset, sizeof(kVertices)));
    scene.CheckPixels(0xff0000ff);
}

TEST_CASE("Indexed subranges draw four distinct quadrants with byte, short and word fetches") {
    Scene scene;
    std::array<Vertex, 16> vertices{};
    for (u32 i = 0; i < vertices.size(); ++i) {
        const u32 q = i / 4;
        const auto x = static_cast<f32>((q & 1) + (i & 1)) - 1;
        const auto y = static_cast<f32>((q >> 1) + ((i >> 1) & 1)) - 1;
        vertices[i] = Vertex{
            0, x, y, 1, 1, 1, q == 0 || q == 3 ? 1.f : 0.f, q == 1 || q == 3 ? 1.f : 0.f, q >= 2 ? 1.f : 0.f,
            1};
    }
    REQUIRE(scene.gpu->WillWrite({kBase + kOffset, sizeof(vertices)}));
    std::memcpy(scene.arena->CpuBase() + kBase + kOffset, vertices.data(), sizeof(vertices));
    scene.streams[0].buffer = scene.Resolve(kOffset, sizeof(vertices));
    scene.viewport = {0, 0, kWidth, kHeight, 0, 1, {}};
    scene.draw = {6, 1};
    const std::array<u16, 8> shorts{65535, 0, 1, 2, 2, 1, 3, 65535};
    scene.Indices(IndexType::U16, shorts);
    scene.Render();
    scene.Indices(IndexType::U32, std::array<u32, 8>{~0u, 9, 10, 11, 11, 10, 12, ~0u});
    scene.draw.base_vertex = -5;
    scene.Render();
    scene.Indices(IndexType::U8, std::array<u8, 8>{255, 8, 9, 10, 10, 9, 11, 255});
    scene.draw.base_vertex = 0;
    scene.Render();
    scene.Indices(IndexType::U16, shorts);
    scene.draw.base_vertex = 12;
    scene.gpu->Draw(scene.state, {Topology::Triangles, scene.draw});
    scene.gpu->Unmap({kBase, scene.arena->HostPage()});
    REQUIRE_FALSE(scene.gpu->Failure());
    constexpr std::array colors{0xff0000ffu, 0xff00ff00u, 0xffff0000u, 0xffffffffu};
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            CAPTURE(x, y);
            const auto expected = colors[(y >= kHeight / 2) * 2 + (x >= kWidth / 2)];
            CHECK(scene.arena->Read<u32>(kBase + kTarget + 4 * (y * kWidth + x)) == expected);
        }
    }
}

TEST_CASE("Counted indirect draws read padded commands in order up to the smaller count") {
    Scene scene;
    constexpr u64 records = 512, count = 640;
    constexpr std::array<u32, 17> commands{0, 1, ~0u, 0, 0, 0, 3, 1, 1, 0, 1, 0, 3, 1, ~0u};
    REQUIRE(scene.arena->Write(kBase + records, commands));
    u32 limit = 3, actual = 2;
    SECTION("count hides a bad trailing fetch") {}
    SECTION("maximum hides a bad trailing fetch") {
        limit = 2;
        actual = ~0u;
    }
    SECTION("zero count") {
        actual = 0;
    }
    REQUIRE(scene.arena->Write(kBase + count, actual));
    scene.Indices(IndexType::U16, std::array<u16, 4>{999, 1, 2, 3});
    const Indirect args{scene.Resolve(records, 24 * (limit - 1) + 20), limit, 24, scene.Resolve(count, 4)};
    scene.gpu->Draw(scene.state, {Topology::Triangles, args});
    scene.gpu->LandWrites({});
    REQUIRE_FALSE(scene.gpu->Failure());
    scene.CheckPixels(actual ? 0xff6000ff : 0);
}

TEST_CASE("Bad indirect ranges and late index overruns never reach Vulkan") {
    Scene scene;
    constexpr u64 records = 512, count = 640;
    REQUIRE(scene.arena->Write(kBase + records, std::array<u32, 5>{3, 1, 1, 0, 0}));
    REQUIRE(scene.arena->Write(kBase + count, 1u));
    scene.Indices(IndexType::U16, std::array<u16, 4>{999, 1, 2, 3});
    Indirect args{scene.Resolve(records, 20), 1, 20, scene.Resolve(count, 4)};
    SECTION("late first plus count crosses the resident index tail") {
        scene.state.indices->buffer.size -= 2;
    }
    SECTION("record ends outside the pinned bytes") {
        args.commands.size--;
    }
    SECTION("stale arguments") {
        args.commands.generation++;
    }
    SECTION("stale count") {
        args.count->generation++;
    }
    SECTION("stale index tail") {
        scene.state.indices->buffer.generation++;
    }
    SECTION("misaligned count") {
        args.count->offset++;
    }
    SECTION("short stride") {
        args.stride = 16;
    }
    SECTION("unavailable last record") {
        args.max_count = 2;
    }
    scene.gpu->Draw(scene.state, {Topology::Triangles, args});
    REQUIRE(scene.gpu->Failure());
    CHECK_FALSE(scene.gpu->NextCompletion());
}

TEST_CASE("Counted arrays and elements fetch consecutive base instances but not the third record") {
    Scene scene;
    constexpr u64 records = 512, count = 640, tints = 1536;
    constexpr std::array geometry{kVertices[1], kVertices[2], kVertices[3],
                                  kVertices[1], kVertices[2], kVertices[3]};
    REQUIRE(scene.arena->Write(kBase + kOffset, geometry));
    std::array<std::array<f32, 4>, 8> colors{};
    colors[5] = {1, 0, 0, 1};
    colors[7] = {0, 0, 1, 1};
    REQUIRE(scene.arena->Write(kBase + tints, colors));
    REQUIRE(scene.arena->Write(kBase + count, 2u));
    u32 stride{}, expected{};
    SECTION("array") {
        REQUIRE(scene.arena->Write(kBase + records, std::array<u32, 12>{6, 1, 0, 4, 6, 1, 0, 5, 6, 1, 0, 0}));
        stride = 16;
        expected = 0xff0000ff;
    }
    SECTION("indexed") {
        REQUIRE(scene.arena->Write(kBase + records,
                                   std::array<u32, 15>{6, 1, 0, 0, 6, 6, 1, 0, 0, 7, 6, 1, 0, 0, 0}));
        scene.Indices(IndexType::U16, std::array<u16, 6>{0, 1, 2, 3, 4, 5});
        stride = 20;
        expected = 0xff600000;
    }
    scene.streams[0].buffer = scene.Resolve(kOffset, sizeof(geometry));
    const std::array streams{scene.streams[0], VertexStream{1, scene.Resolve(tints, sizeof(colors)), 16, 1}};
    scene.state.streams = streams;
    scene.attributes[2] = Attribute{2, 1, 0, Format::Rgba32Float};
    const Indirect args{scene.Resolve(records, 3 * stride), 3, stride, scene.Resolve(count, 4)};
    scene.gpu->Draw(scene.state, {Topology::Triangles, args});
    scene.gpu->LandWrites({});
    REQUIRE_FALSE(scene.gpu->Failure());
    scene.CheckPixels(expected);
}

TEST_CASE("Indirect quads and restarted strips keep only complete primitives") {
    Scene scene;
    constexpr u64 records = 512;
    constexpr std::array corner{Vertex{0, -1, -1, 1, 1, 1, 1, 1, 1, 1}, Vertex{0, 1, -1, 1, 1, 1, 1, 1, 1, 1},
                                Vertex{0, 1, 1, 1, 1, 1, 1, 1, 1, 1}, Vertex{0, -1, 1, 1, 1, 1, 1, 1, 1, 1}};
    REQUIRE(scene.arena->Write(kBase + kOffset, corner));
    scene.viewport = {0, 0, kWidth, kHeight, 0, 1, {}};
    auto topology = Topology::Quads;
    u32 count{};
    SECTION("leading, adjacent, trailing restart and short fragments") {
        topology = Topology::TriangleStrip;
        constexpr std::array<u16, 14> indices{64, 0, 1, 3, 64, 64, 1, 1, 64, 3, 1, 2, 64, 64};
        scene.Indices(IndexType::U16, indices);
        scene.state.indices->restart = 64;
        count = indices.size();
    }
    SECTION("partial quad before restart is discarded") {
        constexpr std::array<u8, 9> indices{0, 1, 64, 0, 1, 2, 3, 64, 0};
        scene.Indices(IndexType::U8, indices);
        scene.state.indices->restart = 64;
        count = indices.size();
    }
    SECTION("plain four vertices") {
        count = 4;
    }
    REQUIRE(scene.arena->Write(kBase + records, std::array<u32, 5>{count, 1, 0, 0, 0}));
    const u32 stride = scene.state.indices ? 20 : 16;
    scene.gpu->Draw(scene.state, {topology, Indirect{scene.Resolve(records, stride), 1, stride, {}}});
    scene.gpu->LandWrites({});
    REQUIRE_FALSE(scene.gpu->Failure());
    for (u32 i = 0; i < kWidth * kHeight; ++i) {
        CHECK(scene.arena->Read<u32>(kBase + kTarget + i * 4) == 0xffffffffu);
    }
}

TEST_CASE("Both triangles of a clamped quad use the selected vertex across pipeline switches") {
    Scene scene{kFlat};
    constexpr u64 records = 512;
    constexpr std::array corners{
        Vertex{0, -1, -1, 1.5f, 1, 1, 1, 0, 0, 1}, Vertex{0, 1, -1, 1.5f, 1, 1, 0, 0, 1, 1},
        Vertex{0, 1, 1, 1.5f, 1, 1, 0, 0, 1, 1}, Vertex{0, -1, 1, 1.5f, 1, 1, 0, 1, 0, 1}};
    REQUIRE(scene.arena->Write(kBase + kOffset, corners));
    REQUIRE(scene.arena->Write(kBase + records, std::array<u32, 4>{4, 1, 0, 0}));
    scene.viewport = {0, 0, kWidth, kHeight, 0, 1, {}};
    auto& raster = scene.state.raster;
    const auto draw = [&](ProvokingVertex mode, u32 expected) {
        raster.provoking_vertex = mode;
        scene.gpu->Draw(scene.state, {Topology::Quads, Indirect{scene.Resolve(records, 16), 1, 16, {}}});
        scene.gpu->LandWrites({});
        REQUIRE_FALSE(scene.gpu->Failure());
        for (u32 i = 0; i < kWidth * kHeight; ++i) {
            REQUIRE(scene.arena->Read<u32>(kBase + kTarget + i * 4) == expected);
        }
        scene.color->image.storage = scene.Resolve(kTarget, kWidth * kHeight * 4);
    };
    draw(ProvokingVertex::First, 0);
    raster.depth_clamp = true;
    draw(ProvokingVertex::First, 0xff0000ff);
    draw(ProvokingVertex::Last, 0xff00ff00);
    raster.discard = true;
    draw(ProvokingVertex::First, 0xff00ff00);
    raster.discard = false;
    draw(ProvokingVertex::First, 0xff0000ff);
    draw(ProvokingVertex::PreferLast, 0xff00ff00);
}

TEST_CASE("Indirect quad expansion rejects excessive or wrapping vertex ranges") {
    Scene scene;
    constexpr u64 records = 512;
    SECTION("generated index budget") {
        REQUIRE(scene.arena->Write(kBase + records, std::array<u32, 4>{1u << 24, 1, 0, 0}));
    }
    SECTION("first plus count") {
        REQUIRE(scene.arena->Write(kBase + records, std::array<u32, 4>{4, 1, ~0u, 0}));
    }
    scene.gpu->Draw(scene.state, {Topology::Quads, Indirect{scene.Resolve(records, 16), 1, 16, {}}});
    REQUIRE(scene.gpu->Failure());
    CHECK_FALSE(scene.gpu->NextCompletion());
}

TEST_CASE("Indexed fetch bounds use the selected data and signed base, not the count") {
    Scene scene;
    scene.Indices(IndexType::U32, std::array<u32, 4>{999, 1, 2, 3});
    auto& buffer = scene.state.indices->buffer;
    SECTION("short index range") {
        buffer.size--;
    }
    SECTION("first index wraps") {
        scene.draw.first = ~0u;
    }
    SECTION("misaligned offset") {
        buffer.offset++;
    }
    SECTION("stale generation") {
        REQUIRE(scene.gpu->WillWrite({kBase + buffer.offset + 4, 4}));
    }
    SECTION("missing pool") {
        buffer.pool = PoolId{2};
    }
    SECTION("one middle index reads past the stream") {
        scene.Indices(IndexType::U32, std::array<u32, 4>{999, 1, 4, 2});
    }
    SECTION("positive base exceeds the final attribute") {
        scene.draw.base_vertex = 1;
    }
    SECTION("negative base underflows") {
        scene.draw.base_vertex = -2;
    }
    SECTION("positive base would wrap a word index to zero") {
        scene.Indices(IndexType::U32, std::array<u32, 4>{999, 0, ~0u, 1});
        scene.draw.base_vertex = 1;
    }
    SECTION("base without an index buffer") {
        scene.state.indices.reset();
        scene.draw.base_vertex = 1;
    }
    scene.gpu->Draw(scene.state, {Topology::Triangles, scene.draw});
    REQUIRE(scene.gpu->Failure());
    CHECK_FALSE(scene.gpu->NextCompletion());
}

TEST_CASE("Malformed or stale vertex fetches cannot issue a draw") {
    Scene scene;
    auto& stream = scene.streams[0];
    SECTION("last component outside the declared range") {
        stream.buffer = scene.Resolve(kOffset, sizeof(kVertices) - 1);
    }
    SECTION("first vertex wraps") {
        scene.draw.first = ~0u;
    }
    SECTION("misaligned pool offset") {
        stream.buffer = scene.Resolve(kOffset + 1, sizeof(kVertices));
    }
    SECTION("misaligned stride") {
        stream.stride--;
    }
    SECTION("misaligned attribute") {
        scene.attributes[1].offset++;
    }
    SECTION("missing stream") {
        scene.attributes[2].stream = 1;
    }
    SECTION("missing shader input") {
        scene.state.attributes = scene.state.attributes.first(2);
    }
    SECTION("integer data for a floating-point shader input") {
        scene.attributes[2].format = Format::Rgba32Uint;
    }
    SECTION("duplicate location") {
        scene.attributes[2].location = 1;
    }
    SECTION("last instance outside the declared range") {
        stream.instance_divisor = 1;
        scene.draw.first_instance = 3;
        scene.draw.instances = 2;
    }
    SECTION("unmapped pool") {
        stream.buffer.pool = PoolId{2};
    }
    SECTION("stale generation") {
        REQUIRE(scene.gpu->WillWrite({kBase + kOffset + 80, 4}));
    }
    SECTION("viewport below lower bound") {
        scene.viewport.y = scene.gpu->Caps().properties.limits.viewportBoundsRange[0];
        scene.viewport.height = -1;
    }
    SECTION("negative viewport begins above the upper bound") {
        scene.viewport.y = scene.gpu->Caps().properties.limits.viewportBoundsRange[1] + 1;
        scene.viewport.height = -2;
    }
    SECTION("zero viewport height") {
        scene.viewport.height = 0;
    }
    SECTION("scissor exceeds target") {
        scene.viewport.scissor->height = kHeight;
    }
    SECTION("nonfinite height") {
        scene.viewport.height = -std::numeric_limits<float>::infinity();
    }
    scene.gpu->Draw(scene.state, {Topology::Triangles, scene.draw});
    REQUIRE(scene.gpu->Failure());
    CHECK_FALSE(scene.gpu->NextCompletion());
}

TEST_CASE("RGBA8 clears preserve masked channels and pixels outside the clipped area") {
    Scene scene;
    auto& image = scene.color->image;
    image.layout = BlockLinear{};
    const Submission submission{QueueId{1}, SubmissionId{1}};
    scene.state.submission = submission;
    const auto clear = [&](ClearColor color, std::optional<Rect> region = {}) {
        const auto previous = image.storage;
        scene.gpu->Clear(scene.state, {color, region});
        REQUIRE_FALSE(scene.gpu->Failure());
        image.storage = scene.Resolve(previous.offset, previous.size);
        REQUIRE(image.storage.generation != previous.generation);
    };
    u32 outside{}, inside{};
    constexpr Rect kClip{-2, 2, 9, 4};
    SECTION("unsigned integer") {
        image.format = Format::Rgba8Uint;
        clear({0, std::array{1u, 200u, 255u, 7u}});
        clear({0, std::array{9u, 8u, 17u, 6u}, 0x5});
        clear({0, std::array{250u, 128u, 5u, 0u}, 0x9}, kClip);
        outside = 0x0711c809;
        inside = 0x0011c8fa;
    }
    SECTION("signed integer") {
        image.format = Format::Rgba8Sint;
        clear({0, std::array{-1, 127, -128, 5}});
        clear({0, std::array{42, 3, 0, -40}, 0xa});
        clear({0, std::array{12, -100, 3, -4}, 0x2}, kClip);
        outside = 0xd88003ff;
        inside = 0xd8809cff;
    }
    SECTION("normalized float") {
        clear({0, std::array{1.f, 0.f, 0.f, 1.f}});
        clear({0, std::array{0.f, 1.f, 0.25f, 0.f}, 0x6}, kClip);
        outside = 0xff0000ff;
        inside = 0xff40ffff;
    }
    constexpr u64 kOutput = 2048;
    const auto destination = scene.Resolve(kOutput, image.storage.size);
    scene.gpu->Copy({submission, ImageRegion{image, {0, 0, kWidth, kHeight}}, destination});
    scene.gpu->Submit(submission);
    const auto complete = scene.gpu->NextCompletion();
    REQUIRE(complete);
    REQUIRE(*complete);
    CHECK((*complete)->id == submission.id);
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            CAPTURE(x, y);
            const auto expected = x < 7 && y >= 2 && y < 6 ? inside : outside;
            CHECK(scene.arena->Read<u32>(kBase + kOutput + 4 * (y * kWidth + x)) == expected);
        }
    }
}

TEST_CASE("RGBA8 integer readback selects a rectangle and leaves pitched row gaps untouched") {
    Scene scene;
    auto& image = scene.color->image;
    image.format = Format::Rgba8Sint;
    REQUIRE(scene.gpu->WillWrite({kBase + kTarget, image.storage.size}));
    std::array<u32, kWidth * kHeight> pixels{};
    for (u32 i = 0; i < pixels.size(); ++i) {
        pixels[i] = 0x80ff0000 | i;
    }
    std::memcpy(scene.arena->CpuBase() + kBase + kTarget, pixels.data(), sizeof(pixels));
    image.storage = scene.Resolve(kTarget, sizeof(pixels));
    const auto destination = scene.Resolve(2048, 28);
    scene.gpu->Copy({{}, ImageRegion{image, {2, 3, 3, 2}}, destination, false, 16, false, true});
    scene.gpu->WillRead({kBase + destination.offset, destination.size});
    REQUIRE_FALSE(scene.gpu->Failure());
    for (u32 i = 0; i < 7; ++i) {
        const auto expected = i == 3 ? 0 : pixels[(4 - i / 4) * kWidth + 2 + i % 4];
        CHECK(scene.arena->Read<u32>(kBase + destination.offset + i * 4) == expected);
    }
}

TEST_CASE("An empty RGBA8 channel mask leaves storage current") {
    Scene scene;
    const auto storage = scene.color->image.storage;
    scene.gpu->Clear(scene.state, {ClearColor{0, std::array{1.f, 1.f, 1.f, 1.f}, 0}});
    CHECK(scene.Resolve(storage.offset, storage.size) == storage);
    scene.CheckPixels(0);
}

TEST_CASE("RGBA8 clear and readback support does not enable incompatible operations") {
    Scene scene;
    auto& image = scene.color->image;
    image.format = Format::Rgba8Uint;
    SECTION("signed clear of an unsigned image") {
        scene.gpu->Clear(scene.state, {ClearColor{0, std::array{-1, 0, 0, 0}}});
    }
    SECTION("invalid mask") {
        scene.gpu->Clear(scene.state, {ClearColor{0, std::array{0u, 0u, 0u, 0u}, 0x10}});
    }
    SECTION("integer draw") {
        scene.gpu->Draw(scene.state, {Topology::Triangles, scene.draw});
    }
    SECTION("integer blit") {
        auto to = image;
        to.storage = scene.Resolve(2048, image.storage.size);
        scene.gpu->Copy({{}, ImageRegion{image, {0, 0, 1, 1}}, ImageRegion{to, {0, 0, 1, 1}}});
    }
    SECTION("integer upload") {
        scene.gpu->Copy({{}, scene.Resolve(2048, 4), ImageRegion{image, {0, 0, 1, 1}}});
    }
    REQUIRE(scene.gpu->Failure());
    CHECK_FALSE(scene.gpu->NextCompletion());
}

} // namespace
} // namespace lichii::gpu::vk
