// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "gpu/shader/snx/cache.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spirv-tools/libspirv.hpp>

#include <iostream>
#include <map>
#include <utility>

namespace lichii::gpu::shader {
namespace {

constexpr u64 kExit = 0x794d;
constexpr u64 kDone = 0x3800000;
constexpr std::array<u64, 3> kMov{0x001fbc00fde007ef, 0x4c98078800170001, 0xe30000000007000f};

const CachedShader* Checked(ShaderCache::Result result) {
    INFO((result ? "" : result.error().reason));
    REQUIRE(result.has_value());
    REQUIRE(spvtools::SpirvTools(SPV_ENV_VULKAN_1_3).Validate((*result)->Module().spirv));
    return *result;
}

std::map<u32, u32> LoadedFormats(const CachedShader& shader) {
    std::map<u32, u32> bindings, types, formats;
    for (auto words = std::span(shader.Module().spirv).subspan(5); !words.empty();
         words = words.subspan(words[0] >> 16)) {
        // SPIR-V 1.6: OpDecorate Binding, OpTypeImage, OpLoad.
        const auto op = words[0] & 0xffff;
        if (op == 71 && words[2] == 33) {
            bindings[words[1]] = words[3];
        } else if (op == 25) {
            types[words[1]] = words[8];
        } else if (op == 61 && types.contains(words[1])) {
            formats[bindings.at(words[3])] = types.at(words[1]);
        }
    }
    return formats;
}

TEST_CASE("Source keys own code and header and distinguish ISA and stage") {
    ShaderCache cache;
    std::array program{kExit, kDone};
    std::array<u32, 32> header{0x481};
    const auto code = std::as_bytes(std::span(program));
    const auto key = cache.Intern(GuestIsa::Ampere, Stage::Vertex, code, header);
    CHECK(cache.Intern(GuestIsa::Ampere, Stage::Vertex, code, header) == key);
    CHECK(cache.Intern(GuestIsa::Maxwell, Stage::Vertex, code, header) != key);
    CHECK(cache.Intern(GuestIsa::Ampere, Stage::Fragment, code, header) != key);
    header[0] = 0;
    CHECK(cache.Intern(GuestIsa::Ampere, Stage::Vertex, code, header) != key);
    header[0] = 0x481;
    program[0] = 0;
    CHECK(cache.Intern(GuestIsa::Ampere, Stage::Vertex, code, header) != key);
    header.fill(0);
    const auto* first = Checked(cache.Specialize(key, {}, {}));
    CHECK(Checked(cache.Specialize(key, {}, {})) == first);
    ShaderCache empty;
    CHECK_FALSE(empty.Specialize(key, {}, {}));
}

TEST_CASE("A warm vertex shader cannot satisfy capture without feedback support") {
    ShaderCache cache;
    constexpr std::array<u32, 20> header{0x461};
    constexpr std::array program{kMov.front(), kMov.back()};
    const auto key =
        cache.Intern(GuestIsa::Maxwell, Stage::Vertex, std::as_bytes(std::span(program)), header);
    const auto* plain = Checked(cache.Specialize(key, {}, {}));
    PipelineFacts facts;
    facts.feedback = FeedbackLayout{12, {28, 29, 30}};
    const auto capture = cache.Specialize(key, facts, {});
    REQUIRE_FALSE(capture);
    CHECK(capture.error().instruction == "transform feedback");
    CHECK(Checked(cache.Specialize(key, {}, {})) == plain);
}

constexpr std::array<u32, 20> kVertexHeader{0x461};
constexpr u64 kSchedule = 0x001fbc00fde007ef;
constexpr u64 kMaxwellExit = 0xe30000000007000f;
constexpr u64 kStoreVector = 0xeff000000007ff00 | (3ull << 47);
constexpr std::array<u64, 11> kVertex{kSchedule,
                                      0x0103f8000007f000,
                                      0x010400000007f001,
                                      0x010404000007f002,
                                      kSchedule,
                                      0x010408000007f003,
                                      kStoreVector | (0x70ull << 20),
                                      kStoreVector | (0x80ull << 20),
                                      kSchedule,
                                      kStoreVector | (0x90ull << 20),
                                      kMaxwellExit};

TEST_CASE("A warm vertex shader cannot satisfy an unsupported patch variant") {
    ShaderCache cache;
    const auto key =
        cache.Intern(GuestIsa::Maxwell, Stage::Vertex, std::as_bytes(std::span(kVertex)), kVertexHeader);
    const PipelineFacts plain;
    CHECK(plain.last_pre_raster);
    CHECK_FALSE(plain.tessellation);
    const auto* original = Checked(cache.Specialize(key, plain, {}));
    auto intermediate = plain;
    intermediate.last_pre_raster = false;
    auto evaluation = plain;
    evaluation.tessellation = Tessellation{TessDomain::Quads, TessSpacing::Equal, TessOutput::Clockwise};
    for (const auto& facts : {intermediate, evaluation}) {
        const auto result = cache.Specialize(key, facts, {});
        REQUIRE_FALSE(result);
        CHECK(result.error().instruction == "tessellation");
    }
    CHECK(Checked(cache.Specialize(key, plain, {})) == original);
}

TEST_CASE("A warm shader cannot satisfy an unsupported viewport swizzle") {
    ShaderCache cache;
    constexpr std::array program{kExit, kDone};
    constexpr std::array<u32, 32> header{0x481};
    const auto key = cache.Intern(GuestIsa::Ampere, Stage::Vertex, std::as_bytes(std::span(program)), header);
    PipelineFacts facts{.clip_mask = 3};
    using enum ViewportAxis;
    CHECK(facts.viewport_swizzle == ViewportSwizzle{PositiveX, PositiveY, PositiveZ, PositiveW});
    const auto* plain = Checked(cache.Specialize(key, facts, {}));
    auto changed = facts;
    changed.viewport_swizzle = {PositiveY, NegativeX, PositiveZ, PositiveW};
    CHECK(changed != facts);
    const auto result = cache.Specialize(key, changed, {});
    REQUIRE_FALSE(result);
    CHECK(result.error().instruction == "viewport swizzle");
    CHECK(Checked(cache.Specialize(key, facts, {})) == plain);
}

TEST_CASE("Vertex swizzles survive restart alongside clip distances and feedback", "[.swizzle]") {
    ShaderCache cache("cache", "state");
    auto code = kVertex;
    code[9] = kStoreVector | (0x2c0ull << 20);
    const auto key =
        cache.Intern(GuestIsa::Maxwell, Stage::Vertex, std::as_bytes(std::span(code)), kVertexHeader);
    const HostCaps caps{.max_feedback_stride = 512};
    const auto* plain = Checked(cache.Specialize(key, {}, caps));
    PipelineFacts facts;
    std::swap(facts.viewport_swizzle[0], facts.viewport_swizzle[1]);
    const auto* swapped = Checked(cache.Specialize(key, facts, caps));
    CHECK(swapped->Module().spirv != plain->Module().spirv);
    const auto swap = facts;
    facts.viewport_swizzle[0] = ViewportAxis::NegativeY;
    const auto* negative = Checked(cache.Specialize(key, facts, caps));
    CHECK(negative->Module().spirv != swapped->Module().spirv);
    facts.clip_mask = 1;
    const auto* clipped = Checked(cache.Specialize(key, facts, caps));
    CHECK(clipped->Module().spirv != negative->Module().spirv);
    facts.feedback = FeedbackLayout{12, {28, 29, 30}};
    const auto* captured = Checked(cache.Specialize(key, facts, caps));
    CHECK(captured->Module().spirv != clipped->Module().spirv);
    facts.viewport_swizzle = kIdentitySwizzle;
    const auto* unswizzled = Checked(cache.Specialize(key, facts, caps));
    CHECK(unswizzled->Module().spirv != captured->Module().spirv);
    CHECK(Checked(cache.Specialize(key, {}, caps)) == plain);
    CHECK(Checked(cache.Specialize(key, swap, caps)) == swapped);
    std::cout << "guest translations: " << cache.Translations() << '\n';
}

TEST_CASE("Patch domain, spacing, winding and finality survive a shader cache restart", "[.patch]") {
    ShaderCache cache("cache", "state");
    const HostCaps caps{.tessellation = true};
    const auto code = std::as_bytes(std::span(kVertex));
    const auto vertex = cache.Intern(GuestIsa::Maxwell, Stage::Vertex, code, kVertexHeader);
    const auto evaluation =
        cache.Intern(GuestIsa::Maxwell, Stage::TessEvaluation, code, std::array<u32, 20>{0xc61});
    const auto* final = Checked(cache.Specialize(vertex, {}, caps));
    const auto* intermediate = Checked(cache.Specialize(vertex, {.last_pre_raster = false}, caps));
    CHECK(intermediate->Module().spirv != final->Module().spirv);
    PipelineFacts facts;
    facts.tessellation = Tessellation{TessDomain::Quads, TessSpacing::Equal, TessOutput::Clockwise};
    const auto mode = [&] {
        const auto* shader = Checked(cache.Specialize(evaluation, facts, caps));
        std::string text;
        REQUIRE(spvtools::SpirvTools(SPV_ENV_VULKAN_1_3).Disassemble(shader->Module().spirv, &text));
        CHECK_FALSE(text.contains("PointMode"));
        return text;
    };
    const auto quad = mode();
    CHECK(quad.contains(" Quads"));
    CHECK(quad.contains(" SpacingEqual"));
    CHECK(quad.contains(" VertexOrderCw"));
    std::swap(facts.viewport_swizzle[0], facts.viewport_swizzle[1]);
    CHECK(mode() != quad);
    facts.viewport_swizzle = kIdentitySwizzle;
    facts.tessellation->domain = TessDomain::Triangles;
    CHECK(mode().contains(" Triangles"));
    facts.tessellation->spacing = TessSpacing::FractionalOdd;
    CHECK(mode().contains(" SpacingFractionalOdd"));
    facts.tessellation->spacing = TessSpacing::FractionalEven;
    CHECK(mode().contains(" SpacingFractionalEven"));
    facts.tessellation->output = TessOutput::CounterClockwise;
    CHECK(mode().contains(" VertexOrderCcw"));
    std::cout << "guest translations: " << cache.Translations() << '\n';
}

TEST_CASE("Intermediate vertices and evaluation stages reject incompatible specialization facts") {
    const HostCaps caps{.tessellation = true, .max_feedback_stride = 512};
    const auto code = std::as_bytes(std::span(kVertex));
    PipelineFacts facts{.last_pre_raster = false};
    const auto vertex = [&] {
        return Translate({GuestIsa::Maxwell, Stage::Vertex, code, kVertexHeader, facts, caps});
    };
    std::swap(facts.viewport_swizzle[0], facts.viewport_swizzle[1]);
    CHECK_FALSE(vertex());
    facts.viewport_swizzle = kIdentitySwizzle;
    facts.feedback = FeedbackLayout{12, {28, 29, 30}};
    CHECK_FALSE(vertex());
    facts = {};
    const auto evaluation = [&] {
        return Translate(
            {GuestIsa::Maxwell, Stage::TessEvaluation, code, std::array<u32, 20>{0xc61}, facts, caps});
    };
    CHECK_FALSE(evaluation());
    facts.tessellation = Tessellation{TessDomain::Triangles, TessSpacing::Equal, TessOutput::Points};
    CHECK_FALSE(evaluation());
    facts.tessellation->output = TessOutput::Lines;
    CHECK_FALSE(evaluation());
    facts.tessellation->domain = TessDomain::Isolines;
    CHECK_FALSE(evaluation());
    facts.tessellation->domain = TessDomain::Triangles;
    facts.tessellation->output = TessOutput::Clockwise;
    facts.last_pre_raster = false;
    CHECK_FALSE(evaluation());
    facts.last_pre_raster = true;
    facts.integer_targets = 1;
    CHECK_FALSE(evaluation());
}

TEST_CASE("Vertex feedback variants retain their stride and component order on restart", "[.feedback]") {
    ShaderCache cache("cache", "state");
    const auto key =
        cache.Intern(GuestIsa::Maxwell, Stage::Vertex, std::as_bytes(std::span(kVertex)), kVertexHeader);
    HostCaps caps{.max_feedback_stride = 512};
    const auto* plain = Checked(cache.Specialize(key, {}, caps));
    PipelineFacts facts;
    facts.feedback = FeedbackLayout{36, {28, 29, 30, 32, 33, 36, 37, 38, 39}};
    const auto* first = Checked(cache.Specialize(key, facts, caps));
    CHECK(plain->Module().spirv != first->Module().spirv);
    std::swap(facts.feedback->slots[0], facts.feedback->slots[1]);
    const auto* reversed = Checked(cache.Specialize(key, facts, caps));
    CHECK(first->Module().spirv != reversed->Module().spirv);
    facts.feedback->stride = 40;
    const auto* padded = Checked(cache.Specialize(key, facts, caps));
    CHECK(reversed->Module().spirv != padded->Module().spirv);
    CHECK(Checked(cache.Specialize(key, {}, caps)) == plain);
    std::cout << "guest translations: " << cache.Translations() << '\n';
    CHECK(Checked(cache.Specialize(key, {}, {}))->Module().spirv == plain->Module().spirv);
    CHECK_FALSE(cache.Specialize(key, facts, {}));
    caps.max_feedback_stride = 36;
    CHECK_FALSE(cache.Specialize(key, facts, caps));
}

TEST_CASE("Vertex feedback rejects unrepresentable layouts and absent outputs") {
    ShaderCache cache;
    const auto key =
        cache.Intern(GuestIsa::Maxwell, Stage::Vertex, std::as_bytes(std::span(kVertex)), kVertexHeader);
    const HostCaps caps{.max_feedback_stride = 512};
    for (const auto& layout : {FeedbackLayout{4, {}}, FeedbackLayout{4, {28, 29}}, FeedbackLayout{5, {28}},
                               FeedbackLayout{8, {32, 32}}, FeedbackLayout{4, {27}}, FeedbackLayout{4, {160}},
                               FeedbackLayout{8, {32, 159}}}) {
        CAPTURE(layout.stride, layout.slots);
        const auto result = cache.Specialize(key, {.feedback = layout}, caps);
        REQUIRE_FALSE(result);
        CHECK(result.error().instruction == "transform feedback");
    }
}

TEST_CASE("A warm lookup reuses its exact variant, not another host or workgroup") {
    ShaderCache cache;
    const auto key = cache.Intern(GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(kMov)));
    const auto* cold = Checked(cache.Specialize(key, {}, {}));
    HostCaps caps;
    caps.uniform_buffers = 2;
    const auto* narrow = Checked(cache.Specialize(key, {}, caps));
    REQUIRE(narrow != cold);
    const auto storage = [](const CachedShader* shader) {
        return std::get<UniformBuffer>(shader->Module().resources.at(0).source).storage_descriptor;
    };
    CHECK_FALSE(storage(cold));
    CHECK(storage(narrow));
    PipelineFacts facts;
    facts.local_size = {32, 1, 1};
    const auto* wide = Checked(cache.Specialize(key, facts, {}));
    CHECK(wide->Module().spirv != cold->Module().spirv);
    facts.code_address = 128;
    CHECK(Checked(cache.Specialize(key, facts, {})) != wide);
    CHECK(Checked(cache.Specialize(key, {}, {})) == cold);
}

TEST_CASE("Two workgroup sizes survive a new process", "[.restart]") {
    ShaderCache cache("cache", "state");
    ShaderCache other;
    const auto foreign = other.Intern(GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(kMov)));
    CHECK_FALSE(cache.Specialize(foreign, {}, {}));
    const auto key = cache.Intern(GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(kMov)));
    const auto* one = Checked(cache.Specialize(key, {}, {}));
    PipelineFacts facts;
    facts.local_size[0] = 4;
    const auto* four = Checked(cache.Specialize(key, facts, {}));
    CHECK(four->Module().spirv != one->Module().spirv);
    REQUIRE(one->Module().resources.size() == 1);
    CHECK_FALSE(std::get<UniformBuffer>(one->Module().resources[0].source).storage_descriptor);
    CHECK(Checked(cache.Specialize(key, {}, {})) == one);
    CHECK(Checked(cache.Specialize(key, facts, {})) == four);
    std::cout << "guest translations: " << cache.Translations() << '\n';
}

TEST_CASE("Discovery and specialization never share incompatible storage image bindings") {
    constexpr std::array<u64, 6> code{0x60000c0400007b9b, 0xf00, 0x60000d0000087b97, 0xe0100, kExit, kDone};
    ShaderCache cache;
    const auto key = cache.Intern(GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(code)));
    PipelineFacts facts;
    facts.storage_formats[0] = StorageFormat::Rgba32Float;
    const auto* discovery = Checked(cache.Discover(key, facts, {}));
    REQUIRE(discovery->Module().resources.size() == 2);
    for (const auto& descriptor : discovery->Module().resources) {
        const auto image = std::get<StorageImage>(descriptor.source);
        CHECK(image.format == StorageFormat::Unknown);
        CHECK(image.handle.byte_offset == 48 + 4 * image.slot);
        facts.storage_formats.at(image.slot) = image.slot ? StorageFormat::Rgba8Uint : StorageFormat::R32Uint;
    }
    CHECK_FALSE(cache.Specialize(key, {}, {}));
    const auto* first = Checked(cache.Specialize(key, facts, {}));
    REQUIRE(first != discovery);
    const auto original_formats = LoadedFormats(*first);
    std::swap(facts.storage_formats[0], facts.storage_formats[1]);
    const auto* swapped = Checked(cache.Specialize(key, facts, {}));
    CHECK(swapped->Module().spirv != first->Module().spirv);
    const auto swapped_formats = LoadedFormats(*swapped);
    for (const auto& resource : swapped->Module().resources) {
        const auto image = std::get<StorageImage>(resource.source);
        CHECK(image.format == facts.storage_formats.at(image.slot));
        CHECK(original_formats.at(resource.binding) == (image.slot ? 32 : 33));
        CHECK(swapped_formats.at(resource.binding) == (image.slot ? 33 : 32));
    }
    CHECK(Checked(cache.Discover(key, facts, {})) == discovery);
    std::swap(facts.storage_formats[0], facts.storage_formats[1]);
    CHECK(Checked(cache.Specialize(key, facts, {})) == first);
}

// LDC R2, c[1][R1+16]; BRX R2, -32; three MOV/EXIT destinations. ScarletNX tests/shader_sm86.c.
constexpr std::array<u64, 16> kBranch{0x40040001027b82,
                                      0x800,
                                      0xffffffe002007949,
                                      0x383ffff,
                                      0xff007802,
                                      0,
                                      kExit,
                                      kDone,
                                      0x1ff007802,
                                      0,
                                      kExit,
                                      kDone,
                                      0x2ff007802,
                                      0,
                                      kExit,
                                      kDone};

TEST_CASE("BRX reads, including the unreadable end of the table, are specialization dependencies") {
    ShaderCache cache;
    const auto key = cache.Intern(GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(kBranch)));
    std::array<std::optional<u32>, 4> table{32, 64, std::nullopt, std::nullopt};
    std::array<int, 4> reads{};
    auto read = [&](u32 bank, u32 offset) -> std::optional<u32> {
        REQUIRE(bank == 1);
        REQUIRE(offset % 4 == 0);
        const auto index = (offset - 16) / 4;
        ++reads.at(index);
        return table.at(index);
    };
    CHECK_FALSE(cache.Specialize(key, {}, {}));
    const auto* first = Checked(cache.Specialize(key, {}, {}, read));
    CHECK(reads == std::array{1, 1, 1, 0});
    table[3] = 96;
    CHECK(Checked(cache.Specialize(key, {}, {}, read)) == first);
    CHECK(reads == std::array{2, 2, 2, 0});
    table[3].reset();
    table[2] = 96;
    const auto* longer = Checked(cache.Specialize(key, {}, {}, read));
    CHECK(longer->Module().spirv != first->Module().spirv);
    CHECK(reads == std::array{3, 3, 3, 1});
    table[2].reset();
    table[1] = 96;
    CHECK(Checked(cache.Specialize(key, {}, {}, read)) != first);
    table[1] = 64;
    CHECK(Checked(cache.Specialize(key, {}, {}, read)) == first);
    CHECK_FALSE(cache.Specialize(key, {}, {}));
}

TEST_CASE("Restored modules require matching inputs and draw dependencies", "[.inputs]") {
    ShaderCache cache("cache", "state");
    const auto mov = cache.Intern(GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(kMov)));
    const auto* uniform = Checked(cache.Specialize(mov, {}, {}));
    const auto branch = cache.Intern(GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(kBranch)));
    std::array<std::optional<u32>, 4> table{32, 64, std::nullopt, std::nullopt};
    const auto read = [&](u32 bank, u32 offset) {
        REQUIRE(bank == 1);
        return table.at((offset - 16) / 4);
    };
    const auto* short_table = Checked(cache.Specialize(branch, {}, {}, read));
    constexpr std::array<u64, 4> tex{0x3000040602227b60, 0x99e4f08, kExit, kDone};
    std::array<u32, 32> header{0x1482};
    header[18] = 15;
    const auto fragment = [&] {
        return cache.Intern(GuestIsa::Ampere, Stage::Fragment, std::as_bytes(std::span(tex)), header);
    };
    const auto* sampler = Checked(cache.Specialize(fragment(), {}, {}));
    CHECK(sampler->ReadHandle({1, 34}, 0, 3, [](u32, u32) { return 43; }) == 43);
    constexpr std::array<u64, 6> image{0x60000c0400007b9b, 0xf00, 0x60000d0000087b97, 0xe0100, kExit, kDone};
    const auto storage = cache.Intern(GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(image)));
    PipelineFacts facts;
    facts.storage_formats[0] = StorageFormat::R32Uint;
    facts.storage_formats[1] = StorageFormat::Rgba8Uint;
    const auto* discovery = Checked(cache.Discover(storage, facts, {}));
    const auto* specialized = Checked(cache.Specialize(storage, facts, {}));
    CHECK(LoadedFormats(*specialized) != LoadedFormats(*discovery));
    REQUIRE(specialized->Module().resources.size() == 2);
    for (const auto& resource : specialized->Module().resources) {
        const auto& view = std::get<StorageImage>(resource.source);
        CHECK(view.format == facts.storage_formats.at(view.slot));
        CHECK(view.handle.byte_offset == 48 + 4 * view.slot);
    }
    std::cout << "guest translations: " << cache.Translations() << '\n';
    SECTION("seed") {
        ShaderCache contended("cache", "state");
        const auto key = contended.Intern(GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(kMov)));
        Checked(contended.Specialize(key, {}, {}));
        CHECK(contended.Translations() == 1);
    }
    SECTION("change") {
        table[3] = 96;
        CHECK(Checked(cache.Specialize(branch, {}, {}, read)) == short_table);
        CHECK(cache.Translations() == 0);
        table[3].reset();
        table[2] = 96;
        CHECK(Checked(cache.Specialize(branch, {}, {}, read))->Module().spirv != short_table->Module().spirv);
        table[2].reset();
        table[1] = 96;
        CHECK(Checked(cache.Specialize(branch, {}, {}, read)) != short_table);
        CHECK_FALSE(cache.Specialize(branch, {}, {}));
        CHECK(Checked(cache.Specialize(mov, {}, {}, read)) != uniform);
        HostCaps narrow;
        narrow.uniform_buffers = 2;
        const auto* buffer = Checked(cache.Specialize(mov, {}, narrow));
        CHECK(std::get<UniformBuffer>(buffer->Module().resources.at(0).source).storage_descriptor);
        header[31] = 1;
        CHECK(Checked(cache.Specialize(fragment(), {}, {})) != sampler);
        auto changed = kMov;
        changed[1] ^= 1;
        const auto key = cache.Intern(GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(changed)));
        CHECK(Checked(cache.Specialize(key, {}, {})) != uniform);
        std::swap(facts.storage_formats[0], facts.storage_formats[1]);
        CHECK(LoadedFormats(*Checked(cache.Specialize(storage, facts, {}))) != LoadedFormats(*specialized));
        CHECK(cache.Translations() == 8);
    }
}

TEST_CASE("A sampler binding reads the current draw's handle, not the first draw's") {
    constexpr std::array<u64, 4> code{0x3000040602227b60, 0x99e4f08, kExit, kDone};
    std::array<u32, 32> header{0x1482};
    header[18] = 15;
    ShaderCache cache;
    const auto key = cache.Intern(GuestIsa::Ampere, Stage::Fragment, std::as_bytes(std::span(code)), header);
    const auto* shader = Checked(cache.Specialize(key, {}, {}));
    u32 value = 12;
    const auto read = [&](u32 bank, u32 offset) -> std::optional<u32> {
        REQUIRE(bank == 0);
        REQUIRE(offset == 16);
        return value;
    };
    constexpr SamplerKey sampler{1, 34};
    CHECK(shader->ReadHandle(sampler, 0, 3, read) == 12);
    value = 25;
    CHECK(shader->ReadHandle(sampler, 0, 3, read) == 25);
    CHECK_FALSE(shader->ReadHandle(sampler, 1, 3, read));
    CHECK_FALSE(shader->ReadHandle({0, 34}, 0, 3, read));
    CHECK_FALSE(shader->ReadHandle(sampler, 0, 3, {}));
}

TEST_CASE("Indexed and split handles require every contributing word") {
    Texture indexed{{0, 16}, 1, false, false, false, false, {}, 4, 12};
    Texture split{{4, 20}, 1, true, false, false, false, ConstantLocation{2, 32}, 1, 0};
    auto immediate = split;
    immediate.sampler = 0x700000u;
    const CachedShader shader({{}, {{0, 34, indexed}, {0, 35, split}, {0, 36, immediate}}});
    auto read = [](u32 bank, u32 offset) -> std::optional<u32> {
        if (bank == 3 && offset == 52) {
            return 0x200005;
        }
        if (bank == 4 && offset == 20) {
            return 0x23;
        }
        if (bank == 2 && offset == 32) {
            return 0x100000;
        }
        return {};
    };
    CHECK(shader.ReadHandle({0, 34}, 3, 3, read) == 0x200005);
    CHECK_FALSE(shader.ReadHandle({0, 34}, 4, 3, read));
    CHECK(shader.ReadHandle({0, 35}, 0, 3, read) == 0x100023);
    CHECK(shader.ReadHandle({0, 36}, 0, 3, read) == 0x700023);
    CHECK_FALSE(shader.ReadHandle(
        {0, 35}, 0, 3, [&](u32 bank, u32 off) { return bank == 2 ? std::nullopt : read(bank, off); }));
}

} // namespace
} // namespace lichii::gpu::shader
