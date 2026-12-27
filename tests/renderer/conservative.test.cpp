#include "gpu/vk/renderer/renderer.hpp"
#include "os/kernel/memory/memory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "depth-write.inc"
#include "helper.inc"
#include "span.frag.inc"
#include "span.vert.inc"
#include "stream.frag.inc"

namespace lichii::gpu::vk {
namespace {

constexpr u64 kBase = 0x400000, kTarget = 0x4000;
constexpr PoolId kPool{1};
constexpr Program kProgram{ProgramKey{1}, {}};
using Vector = std::array<f32, 4>;
using Plane = std::array<u32, 4096>;
constexpr Vector kRed{1, 0, 0, 1}, kBlue{0, 0, 1, 1};

struct Vertex {
    Vector position;
    Vector smooth;
    Vector flat;
};

Vertex At(f32 x, f32 y, Vector color = kRed) {
    return {{x / 32 - 1, 1 - y / 32, .5f, 1}, {}, color};
}

struct Scene {
    std::unique_ptr<os::memory::Arena> arena = os::memory::Arena::Create(32, {.direct_cpu = true});
    std::unique_ptr<VulkanRenderer> gpu;
    std::array<VertexStream, 1> streams{VertexStream{0, {}, sizeof(Vertex), {}}};
    std::array<Attribute, 3> attributes{Attribute{0, 0, 0, Format::Rgba32Float},
                                        Attribute{1, 0, 16, Format::Rgba32Float},
                                        Attribute{2, 0, 32, Format::Rgba32Float}};
    Viewport viewport{0, 64, 64, -64, 0, 1, {}};
    std::optional<ColorTarget> color;
    DrawState state{.submission = {QueueId{1}, SubmissionId{1}},
                    .bindings = {kProgram, {}},
                    .streams = streams,
                    .attributes = attributes,
                    .colors = {&color, 1},
                    .viewports = {&viewport, 1},
                    .raster = {.conservative = true}};

    explicit Scene(std::span<const u32> fragment = kSpan_frag) {
        REQUIRE(arena);
        REQUIRE(arena->Map(kBase, 0x10000, os::MemoryType::Normal, os::MemoryPermission::ReadWrite).Ok());
        auto opened = Device::OpenHeadless();
        REQUIRE(opened);
        auto renderer = VulkanRenderer::Create(
            std::move(*opened), memory::Tracker::Create({arena->CpuBase(), 32}, arena->HostPage()),
            [&](GuestRange range) { return std::span{arena->CpuBase() + range.address, range.size}; });
        REQUIRE(renderer);
        gpu = std::move(*renderer);
        gpu->Map(kPool, {kBase, 0x10000});
        const auto shader = [](std::span<const u32> words) {
            return shader::Translated{{words.begin(), words.end()}, {}};
        };
        REQUIRE(gpu->RegisterGraphics(kProgram, shader(kSpan_vert), shader(fragment), 0));
    }

    void Submit(std::span<const Vertex> vertices) {
        REQUIRE(gpu->WillWrite({kBase, 0x10000}));
        std::memcpy(arena->CpuBase() + kBase, vertices.data(), vertices.size_bytes());
        std::memset(arena->CpuBase() + kBase + kTarget, 0, sizeof(Plane));
        streams[0].buffer = gpu->Resolve(kPool, 0, vertices.size_bytes()).value();
        color = ColorTarget{
            {gpu->Resolve(kPool, kTarget, sizeof(Plane)).value(), Format::Rgba8Unorm, {64, 64}, Linear{256}}};
        gpu->Draw(state, {Topology::Triangles, Direct{static_cast<u32>(vertices.size())}});
        gpu->Submit(state.submission);
    }

    Plane Read() const {
        Plane pixels;
        std::memcpy(pixels.data(), arena->CpuBase() + kBase + kTarget, sizeof(pixels));
        return pixels;
    }

    Plane Render(std::span<const Vertex> vertices, u64 expected) {
        const auto before = gpu->SamplesPassed(state.submission.queue).value();
        Submit(vertices);
        const auto done = gpu->NextCompletion();
        if (!done) {
            FAIL(done.error().operation);
        }
        REQUIRE(*done);
        CHECK((*done)->id == state.submission.id);
        state.submission.id = SubmissionId{static_cast<u64>(state.submission.id) + 1};
        CHECK(gpu->SamplesPassed(state.submission.queue) == before + expected);
        return Read();
    }
};

TEST_CASE("Conservative quad rims change independently of repeated diagonal samples") {
    Scene scene;
    auto& raster = scene.state.raster;
    const auto check = [&](f32 inset, u32 margin, u64 samples) {
        const auto a = 24 + inset;
        const auto b = 40 - inset;
        const std::array quad{At(a, a), At(b, a), At(b, b), At(a, a), At(b, b), At(a, b)};
        Plane expected{};
        for (u32 y = 24 + margin; y < 40 - margin; ++y) {
            for (u32 x = 24 + margin; x < 40 - margin; ++x) {
                expected[y * 64 + x] = 0xff0000ffu;
            }
        }
        CHECK((scene.Render(quad, samples) == expected));
    };
    raster.conservative = false;
    check(.75f, 1, 196);
    raster.conservative = true;
    check(.75f, 0, 302);
    raster.subpixel_bias = {4, 4};
    check(.75f, 0, 302);
    raster.subpixel_bias = {};
    check(1.25f, 1, 236);
    raster.dilation = Dilation::HalfPixel;
    check(1.25f, 0, 330);
    raster.dilation = {};
    check(1.25f, 1, 236);
}

TEST_CASE("Overlapping conservative triangles retain order, flat selection and repeated samples") {
    Scene scene;
    std::array vertices{At(1, 1),        At(27, 32, kBlue), At(8, 50, kBlue),
                        At(4, 8, kBlue), At(31, 19),        At(10, 48)};
    for (auto& vertex : vertices) {
        vertex.smooth[1] = 1;
    }
    const auto ab = scene.Render(vertices, 1192);
    CHECK(std::ranges::count(ab, 0xff00ffffu) == 180);
    CHECK(std::ranges::count(ab, 0xffffff00u) == 580);
    std::rotate(vertices.begin(), vertices.begin() + 3, vertices.end());
    const auto ba = scene.Render(vertices, 1192);
    CHECK(std::ranges::count(ba, 0xff00ffffu) == 612);
    CHECK(std::ranges::count(ba, 0xffffff00u) == 148);
    u32 changed{};
    for (size_t i = 0; i < ba.size(); ++i) {
        changed += ab[i] != ba[i];
    }
    CHECK(changed == 432);
}

TEST_CASE("Conservative spans select the effective provoking vertex before emitting row strips") {
    Scene scene;
    const std::array vertices{At(1, 1), At(27, 32), At(8, 50, kBlue)};
    const auto flat = [&](ProvokingVertex mode, u32 rgba) {
        scene.state.raster.provoking_vertex = mode;
        CHECK(std::ranges::count(scene.Render(vertices, 612), rgba) == 612);
    };
    flat(ProvokingVertex::First, 0xff0000ffu);
    flat(ProvokingVertex::Last, 0xffff0000u);
    flat(ProvokingVertex::PreferLast, 0xffff0000u);
    flat(ProvokingVertex::First, 0xff0000ffu);
}

TEST_CASE("Subpixel precision selects each axis, quarter dilation and adjacent floats independently") {
    Scene scene;
    auto& raster = scene.state.raster;
    constexpr f32 edge = 9 + 1.f / 1024;
    const std::array x{At(edge, 16), At(edge, 25), At(15, 24)};
    const std::array y{At(16, edge), At(25, edge), At(24, 15)};
    scene.Render(x, 52);
    raster.subpixel_bias = {4, 0};
    scene.Render(x, 41);
    scene.Render(y, 52);
    raster.subpixel_bias = {0, 4};
    scene.Render(y, 41);
    raster.subpixel_bias = {};
    std::array tip{At(40 + 1.f / 512, 10), At(40 + 1.f / 512, 13), At(43, 11)};
    scene.Render(tip, 17);
    for (auto i : {0u, 1u}) {
        auto& value = tip[i].position[0];
        value = std::nextafter(value, 1.f);
    }
    scene.Render(tip, 12);
    const std::array tilted{At(23.125f, 29.25f), At(24.5f, 36.125f), At(30.25f, 45.5f)};
    constexpr std::array counts{37u, 53u, 65u, 80u};
    for (u32 q = 0; q < counts.size(); ++q) {
        raster.dilation = static_cast<Dilation>(q);
        scene.Render(tilted, counts[q]);
    }
}

TEST_CASE("One unsupported transformed triangle vetoes the entire readback and sample count") {
    Scene scene;
    std::array vertices{At(1, 1), At(27, 32), At(8, 50), At(4, 8), At(31, 19), At(10, 48)};
    SECTION("outside clip volume") {
        vertices.back().position[0] = 2;
    }
    SECTION("non-finite position") {
        vertices.back().position[0] = std::numeric_limits<f32>::quiet_NaN();
    }
    SECTION("constant non-finite smooth input") {
        for (size_t i = 3; i < vertices.size(); ++i) {
            vertices[i].smooth[0] = std::numeric_limits<f32>::infinity();
        }
    }
    SECTION("non-unit W") {
        vertices.back().position[3] = 2;
    }
    SECTION("varying depth") {
        vertices.back().position[2] = .25f;
    }
    SECTION("varying smooth data") {
        vertices.back().smooth[0] = 1;
    }
    SECTION("zero area") {
        vertices.back() = vertices[3];
    }
    scene.Submit(vertices);
    REQUIRE_FALSE(scene.gpu->Failure());
    const auto done = scene.gpu->NextCompletion();
    REQUIRE_FALSE(done);
    CHECK(done.error().operation == "unsupported conservative primitive");
    CHECK_FALSE(scene.gpu->SamplesPassed(scene.state.submission.queue));
    CHECK((scene.Read() == Plane{}));
}

TEST_CASE("A helper query works on ordinary triangles but cannot observe span primitives") {
    Scene scene{kHelper};
    const std::array quad{At(2, 2), At(6, 2), At(6, 6), At(2, 2), At(6, 6), At(2, 6)};
    scene.state.raster.conservative = false;
    CHECK(std::ranges::count(scene.Render(quad, 16), 0xff0000ffu) == 16);
    scene.state.raster.conservative = true;
    scene.Submit(quad);
    const auto done = scene.gpu->NextCompletion();
    REQUIRE_FALSE(done);
    CHECK(done.error().operation == "unsupported conservative shader interface");
    CHECK((scene.Read() == Plane{}));
}

TEST_CASE("Unknown fragment inputs and depth side effects cannot consume conservative spans") {
    std::span<const u32> fragment;
    SECTION("missing flat input") {
        fragment = kFragment;
    }
    SECTION("writes fragment depth") {
        fragment = kDepthWrite;
    }
    Scene scene{fragment};
    scene.Submit(std::array{At(1, 1), At(27, 32), At(8, 50)});
    const auto done = scene.gpu->NextCompletion();
    REQUIRE_FALSE(done);
    CHECK(done.error().operation == "unsupported conservative shader interface");
    CHECK((scene.Read() == Plane{}));
}

} // namespace
} // namespace lichii::gpu::vk
