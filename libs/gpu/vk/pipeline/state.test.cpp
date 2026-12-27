#include "gpu/vk/pipeline/state.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spirv/unified1/spirv.hpp11>

#include <limits>

namespace lichii::gpu::vk::pipeline {
namespace {

Capabilities TestCaps() {
    Capabilities caps{};
    auto& limits = caps.properties.limits;
    limits.maxVertexInputBindings = 8;
    limits.maxVertexInputAttributes = 16;
    limits.maxVertexInputAttributeOffset = 2047;
    limits.maxVertexInputBindingStride = 2048;
    limits.maxColorAttachments = 4;
    limits.framebufferColorSampleCounts = limits.framebufferDepthSampleCounts =
        limits.framebufferStencilSampleCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
    caps.features.independentBlend = true;
    return caps;
}

TEST_CASE("Shader import requires enabled helper and float control capabilities") {
    auto caps = TestCaps();
    const auto accepts = [&](spv::Capability capability) {
        const std::array<u32, 12> prefix{spv::MagicNumber,
                                         0x00010600,
                                         0,
                                         2,
                                         0,
                                         2u << 16 | u32(spv::Op::OpCapability),
                                         u32(capability),
                                         5u << 16 | u32(spv::Op::OpEntryPoint),
                                         u32(spv::ExecutionModel::Fragment),
                                         1,
                                         0x6e69616d,
                                         0};
        return HasMain(prefix, VK_SHADER_STAGE_FRAGMENT_BIT, caps);
    };
    CHECK(accepts(spv::Capability::Shader));
    CHECK_THROWS_AS(accepts(spv::Capability::DemoteToHelperInvocation), Error);
    CHECK_THROWS_AS(accepts(spv::Capability::DenormFlushToZero), Error);
    caps.v13.shaderDemoteToHelperInvocation = true;
    CHECK(accepts(spv::Capability::DemoteToHelperInvocation));
    CHECK_THROWS_AS(accepts(spv::Capability::DenormFlushToZero), Error);
    caps.driver.shaderDenormFlushToZeroFloat32 = true;
    CHECK(accepts(spv::Capability::DenormFlushToZero));
}

TEST_CASE("Only patch pipelines key the control count and require tessellation support") {
    auto caps = TestCaps();
    caps.properties.limits.maxTessellationPatchSize = 32;
    DrawState draw{};
    const auto patch = [&] { return Describe(caps, draw, Topology::Patches); };
    const auto triangle = Describe(caps, draw, Topology::Triangles);
    draw.patch_control_points = 4;
    CHECK_THROWS_AS(patch(), Error);
    caps.features.tessellationShader = true;
    const auto quad = patch();
    CHECK(quad.topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST);
    CHECK(quad.patch_control_points == 4);
    CHECK(Describe(caps, draw, Topology::Triangles) == triangle);
    draw.patch_control_points = 32;
    CHECK(patch() != quad);
    draw.patch_control_points = 0;
    CHECK_THROWS_AS(patch(), Error);
    draw.patch_control_points = 33;
    CHECK_THROWS_AS(patch(), Error);
    caps.properties.limits.maxTessellationPatchSize = 3;
    draw.patch_control_points = 4;
    CHECK_THROWS_AS(patch(), Error);
    draw.patch_control_points = 3;
    draw.indices = IndexBuffer{{}, IndexType::U16, 0xffff};
    CHECK_THROWS_AS(patch(), Error);
    draw.indices.reset();
    draw.feedback.emplace();
    CHECK_THROWS_AS(patch(), Error);
}

TEST_CASE("Only pipeline state distinguishes otherwise identical draws") {
    auto caps = TestCaps();
    DrawState draw{};
    std::array<std::optional<ColorTarget>, 2> colors{};
    auto& target = colors[1].emplace();
    target.image.format = Format::Rgba8Unorm;
    draw.colors = colors;
    std::array streams{VertexStream{1, {}, 16, {}}, VertexStream{0, {}, 4, 1}};
    draw.streams = streams;
    std::array inputs{Attribute{0, 1, 0, Format::Rgba32Float}};
    draw.attributes = inputs;
    draw.depth.emplace().format = Format::D24UnormS8Uint;
    auto& ds = draw.depth_stencil;
    ds.stencil_test = ds.depth_write = true;
    const auto key = [&] { return Describe(caps, draw, Topology::Triangles); };
    const auto base = key();
    CHECK(base.depth_test == VK_COMPARE_OP_ALWAYS);
    CHECK(base.colors.at(0).format == VK_FORMAT_UNDEFINED);
    CHECK(base.colors.at(1).format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(base.streams.at(0).rate == VK_VERTEX_INPUT_RATE_INSTANCE);
    std::ranges::swap(streams[0], streams[1]);
    streams[0].buffer.generation++;
    target.image.storage.offset = 8192;
    draw.blend_constant[0] = 0.5f;
    CHECK((key() == base));
    SECTION("format") {
        target.image.format = Format::Rgba8Srgb;
    }
    SECTION("blend") {
        target.blend = true;
    }
    SECTION("write mask") {
        target.write_mask = 1;
    }
    SECTION("input") {
        inputs[0].offset = 8;
    }
    SECTION("stream") {
        streams[0].instance_divisor.reset();
    }
    SECTION("slope") {
        draw.raster.slope_factor = 1;
    }
    SECTION("depth") {
        ds.depth_test = Compare::Less;
    }
    SECTION("stencil") {
        ds.back.depth_fail = StencilOp::Invert;
    }
    SECTION("multisample") {
        draw.depth->samples = target.image.samples = 4;
    }
    CHECK((key() != base));
}

TEST_CASE("Vertex layouts select pipelines independently of pool ranges and viewport sign") {
    const auto caps = TestCaps();
    std::array streams{VertexStream{0, {PoolId{1}, 4, 108, 1}, 36, {}}};
    std::array attributes{Attribute{0, 0, 0, Format::Rgb32Float}, Attribute{1, 0, 12, Format::Rg32Float},
                          Attribute{2, 0, 20, Format::Rgba32Float}};
    std::array viewports{Viewport{0, 0, 16, 8, 0, 1, {}}};
    DrawState draw{.submission = {}, .streams = streams, .attributes = attributes, .viewports = viewports};
    const auto key = [&] { return Describe(caps, draw, Topology::Triangles); };
    const auto base = key();
    streams[0].buffer = {PoolId{2}, 64, 256, 7};
    viewports[0] = {0, 8, 16, -8, 0.25f, 0.75f, Rect{2, 1, 11, 5}};
    std::ranges::swap(attributes[0], attributes[2]);
    CHECK((key() == base));
    SECTION("stride") {
        streams[0].stride = 40;
    }
    SECTION("attribute format") {
        attributes[1].format = Format::R32Float;
    }
    SECTION("attribute location") {
        attributes[0].location = 4;
    }
    SECTION("front face") {
        draw.raster.clockwise = true;
    }
    CHECK((key() != base));
}

TEST_CASE("An explicit last provoking vertex cannot fall back to first") {
    const auto caps = TestCaps();
    DrawState draw{};
    const auto key = [&] { return Describe(caps, draw, Topology::Triangles); };
    CHECK(draw.raster.provoking_vertex == ProvokingVertex::First);
    const auto first = key();
    draw.raster.provoking_vertex = ProvokingVertex::PreferLast;
    CHECK((key() == first));
    draw.raster.provoking_vertex = ProvokingVertex::Last;
    CHECK_THROWS_AS(key(), Error);
}

TEST_CASE("Graphics keys track discard, clamp and the effective provoking vertex") {
    auto caps = TestCaps();
    caps.provoking.provokingVertexLast = VK_TRUE;
    DrawState draw{};
    const auto key = [&] { return Describe(caps, draw, Topology::Triangles); };
    const auto first = key();
    draw.raster.discard = true;
    CHECK((key() != first));
    draw.raster.discard = false;
    draw.raster.depth_clamp = true;
    CHECK_THROWS_AS(key(), Error);
    caps.features.depthClamp = VK_TRUE;
    CHECK((key() != first));
    draw.raster.depth_clamp = false;
    draw.raster.provoking_vertex = ProvokingVertex::Last;
    const auto last = key();
    CHECK((last != first));
    draw.raster.provoking_vertex = ProvokingVertex::PreferLast;
    CHECK((key() == last));
    draw.feedback.emplace();
    CHECK((key() == first));
    draw.raster.provoking_vertex = ProvokingVertex::Last;
    CHECK_THROWS_AS(key(), Error);
    caps.provoking.transformFeedbackPreservesProvokingVertex = VK_TRUE;
    CHECK((key() == last));
    CHECK_THROWS_AS(Describe(caps, draw, Topology::TriangleFan), Error);
    caps.feedback_preserves_fan = true;
    CHECK(Describe(caps, draw, Topology::TriangleFan).provoking_last);
}

TEST_CASE("Dilation is dormant without conservative raster but precision still matters") {
    auto caps = TestCaps();
    DrawState draw{};
    auto key = [&] { return Describe(caps, draw, Topology::Triangles); };
    const auto ordinary = key();
    CHECK(draw.raster.dilation == Dilation::None);
    CHECK((draw.raster.subpixel_bias == SubpixelBias{}));
    draw.raster.dilation = Dilation::HalfPixel;
    CHECK((key() == ordinary));
    draw.raster.subpixel_bias = {4, 0};
    CHECK_THROWS_AS(key(), Error);
    draw.raster.subpixel_bias = {0, 8};
    CHECK_THROWS_AS(key(), Error);
    draw.raster.subpixel_bias = {};
    draw.raster.dilation = static_cast<Dilation>(4);
    CHECK_THROWS_AS(key(), Error);
}

TEST_CASE("Alpha testing defaults to Always and cannot silently drop an active comparison") {
    const auto caps = TestCaps();
    DrawState draw{};
    const auto key = [&] { return Describe(caps, draw, Topology::Triangles); };
    CHECK(draw.alpha_test == Compare::Always);
    CHECK(draw.alpha_reference == 0);
    const auto base = key();
    draw.alpha_reference = 0.5f;
    CHECK((key() == base));
    draw.alpha_test = Compare::Greater;
    const auto greater = key();
    CHECK((greater != base));
    draw.alpha_reference = 0.125f;
    CHECK((key() == greater));
    draw.raster.discard = true;
    const auto discarded = key();
    draw.alpha_test = Compare::Always;
    CHECK((key() == discarded));
    draw.raster.discard = false;
    draw.alpha_test = static_cast<Compare>(8);
    CHECK_THROWS_AS(key(), Error);
}

Capabilities SpanCaps() {
    auto caps = TestCaps();
    caps.properties.deviceType = VK_PHYSICAL_DEVICE_TYPE_CPU;
    auto& features = caps.features;
    features.geometryShader = features.shaderInt64 = features.vertexPipelineStoresAndAtomics = true;
    auto& limits = caps.properties.limits;
    limits.subPixelPrecisionBits = 8;
    limits.maxGeometryShaderInvocations = 4;
    limits.maxGeometryOutputVertices = 64;
    limits.maxGeometryInputComponents = limits.maxGeometryOutputComponents = 12;
    limits.maxGeometryTotalOutputComponents = 768;
    limits.maxBoundDescriptorSets = 3;
    limits.maxPerStageDescriptorStorageBuffers = limits.maxPerStageResources = 1;
    limits.maxStorageBufferRange = 4;
    return caps;
}

TEST_CASE("Physical GPUs need centered samples and precise counts for the same conservative grid") {
    auto caps = SpanCaps();
    const std::array colors{std::optional{ColorTarget{{{}, Format::Rgba8Unorm, {64, 64}, Linear{256}}}}};
    const Viewport view{0, 64, 64, -64, 0, 1, {}};
    DrawState draw{
        .submission = {}, .colors = colors, .viewports = {&view, 1}, .raster = {.conservative = true}};
    const auto describe = [&] { return Describe(caps, draw, Topology::Triangles); };
    const auto touched = describe();
    draw.raster.dilation = Dilation::HalfPixel;
    const auto dilated = describe();
    REQUIRE(touched.spans != dilated.spans);
    for (auto type : {VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU}) {
        CAPTURE(type);
        caps.properties.deviceType = type;
        auto& limits = caps.properties.limits;
        limits.standardSampleLocations = true;
        caps.features.occlusionQueryPrecise = true;
        draw.raster.dilation = {};
        CHECK((describe() == touched));
        draw.raster.dilation = Dilation::HalfPixel;
        CHECK((describe() == dilated));
        const auto required = [&](auto& capability) {
            const auto saved = capability;
            --capability;
            CHECK_THROWS_AS(describe(), Error);
            capability = saved;
        };
        required(limits.standardSampleLocations);
        required(caps.features.occlusionQueryPrecise);
        required(caps.features.geometryShader);
        required(caps.features.shaderInt64);
        required(caps.features.vertexPipelineStoresAndAtomics);
        required(limits.subPixelPrecisionBits);
        required(limits.maxGeometryShaderInvocations);
        required(limits.maxGeometryOutputVertices);
        required(limits.maxGeometryInputComponents);
        required(limits.maxGeometryOutputComponents);
        required(limits.maxGeometryTotalOutputComponents);
        required(limits.maxBoundDescriptorSets);
        required(limits.maxPerStageDescriptorStorageBuffers);
        required(limits.maxPerStageResources);
        required(limits.maxStorageBufferRange);
    }
    for (auto type : {VK_PHYSICAL_DEVICE_TYPE_OTHER, VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU}) {
        caps.properties.deviceType = type;
        CHECK_THROWS_AS(describe(), Error);
    }
}

TEST_CASE("The conservative span grid keys the footprint and rejects unsupported state and host limits") {
    auto caps = SpanCaps();
    auto& features = caps.features;
    auto& limits = caps.properties.limits;
    std::array<std::optional<ColorTarget>, 1> colors{};
    auto& target = colors[0].emplace();
    target.image.format = Format::Rgba8Unorm;
    target.image.extent = {64, 64};
    Viewport view{0, 64, 64, -64, 0, 1, {}};
    DrawState draw{
        .submission = {}, .colors = colors, .viewports = {&view, 1}, .raster = {.conservative = true}};
    const auto describe = [&] { return Describe(caps, draw, Topology::Triangles); };
    const auto base = describe();
    REQUIRE(base.spans);
    draw.raster.dilation = Dilation::QuarterPixel;
    CHECK(describe() != base);
    draw.raster.dilation = {};
    draw.raster.subpixel_bias = {2, 8};
    CHECK(describe().spans->scale_x == 1024);
    CHECK(describe().spans->scale_y == 65536);
    draw.raster.subpixel_bias = {};
    SECTION("grid width") {
        target.image.extent.width = 128;
        view.width = 128;
    }
    SECTION("grid scale") {
        draw.raster.subpixel_bias = {9, 0};
    }
    SECTION("positive height") {
        view.height = 64;
    }
    SECTION("partial scissor") {
        view.scissor = Rect{0, 0, 32, 64};
    }
    SECTION("blend") {
        target.blend = true;
    }
    SECTION("samples") {
        target.image.samples = 4;
    }
    SECTION("depth") {
        draw.depth.emplace();
    }
    SECTION("alpha") {
        draw.alpha_test = Compare::Less;
    }
    SECTION("discard") {
        draw.raster.discard = true;
    }
    SECTION("feedback") {
        draw.feedback.emplace();
    }
    SECTION("culled") {
        draw.raster.cull = Cull::Back;
    }
    SECTION("native hardware") {
        caps.properties.deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    }
    SECTION("geometry") {
        features.geometryShader = false;
    }
    SECTION("integer width") {
        features.shaderInt64 = false;
    }
    SECTION("status write") {
        features.vertexPipelineStoresAndAtomics = false;
    }
    SECTION("output budget") {
        --limits.maxGeometryTotalOutputComponents;
    }
    SECTION("sets") {
        --limits.maxBoundDescriptorSets;
    }
    CHECK_THROWS_AS(describe(), Error);
}

TEST_CASE("Byte indices require enabled support, not a different graphics pipeline") {
    auto caps = TestCaps();
    DrawState draw{};
    const auto key = [&] { return Describe(caps, draw, Topology::TriangleStrip); };
    const auto base = key();
    draw.indices = IndexBuffer{{}, IndexType::U8, {}};
    CHECK_THROWS_AS(key(), Error);
    caps.index_type_uint8 = VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME;
    CHECK((key() == base));
    draw.indices->restart = 0xff;
    CHECK(key().restart);
    draw.indices->restart = 0xffff;
    CHECK_THROWS_AS(key(), Error);
}

TEST_CASE("Point size uses shader data and line width selects only line pipelines") {
    auto caps = TestCaps();
    auto& limits = caps.properties.limits;
    limits.pointSizeRange[0] = 0.5f;
    limits.pointSizeRange[1] = 16;
    limits.lineWidthRange[0] = 1;
    limits.lineWidthRange[1] = 4;
    DrawState draw{};
    const auto key = [&](Topology topology) { return Describe(caps, draw, topology); };
    const auto points = key(Topology::Points);
    const auto lines = key(Topology::Lines);
    const auto filled = key(Topology::Triangles);
    CHECK(points.topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST);
    draw.indices = IndexBuffer{{}, IndexType::U16, 0xffff};
    CHECK_THROWS_AS(key(Topology::Points), Error);
    draw.indices.reset();
    draw.raster.point_size = 16;
    draw.raster.line_width = 4;
    CHECK((key(Topology::Triangles) == filled));
    CHECK_THROWS_AS(key(Topology::Points), Error);
    CHECK_THROWS_AS(key(Topology::Lines), Error);
    caps.features.largePoints = true;
    CHECK((key(Topology::Points) == points));
    caps.features.wideLines = true;
    CHECK((key(Topology::Lines) != lines));
    CHECK(key(Topology::LineStrip).line_width == 4);
    caps.features.fillModeNonSolid = true;
    draw.raster.polygon = PolygonMode::Point;
    CHECK_THROWS_AS(key(Topology::Triangles), Error);
    CHECK(key(Topology::Lines).line_width == 4);
    draw.raster.polygon = PolygonMode::Line;
    CHECK(key(Topology::TriangleFan).line_width == 4);
    for (auto size : {0.f, 0.25f, 17.f, std::numeric_limits<float>::infinity(),
                      std::numeric_limits<float>::quiet_NaN()}) {
        draw.raster.line_width = draw.raster.point_size = size;
        CHECK_THROWS_AS(key(Topology::Points), Error);
        CHECK_THROWS_AS(key(Topology::Lines), Error);
        CHECK_THROWS_AS(key(Topology::Triangles), Error);
    }
}

TEST_CASE("Unsupported state cannot become a default pipeline") {
    auto caps = TestCaps();
    DrawState draw{};
    auto key = [&] { return Describe(caps, draw, Topology::TriangleStrip); };
    CHECK_THROWS_AS(Describe(caps, draw, Topology::Quads), Error);
    draw.indices = IndexBuffer{{}, IndexType::U16, 0xffff};
    CHECK(key().restart);
    CHECK_THROWS_AS(Describe(caps, draw, Topology::Triangles), Error);
    draw.indices->restart = 42;
    CHECK_THROWS_AS(key(), Error);
    draw.indices.reset();
    draw.raster.depth_bias = std::numeric_limits<float>::quiet_NaN();
    CHECK_THROWS_AS(key(), Error);
    draw.raster = {};
    draw.raster.conservative = true;
    CHECK_THROWS_AS(key(), Error);
    draw.raster = {};
    draw.depth_stencil.stencil_test = true;
    CHECK_THROWS_AS(key(), Error);
    draw.depth_stencil = {};
    std::array streams{VertexStream{0, {}, 16, 2}};
    draw.streams = streams;
    CHECK_THROWS_AS(key(), Error);
    streams[0].instance_divisor = 1;
    draw.depth.emplace().format = Format::D16Unorm;
    std::array<std::optional<ColorTarget>, 1> colors{};
    colors[0].emplace().image.format = Format::Rgba8Unorm;
    draw.colors = colors;
    draw.depth->samples = 4;
    CHECK_THROWS_AS(key(), Error);
}

} // namespace
} // namespace lichii::gpu::vk::pipeline
