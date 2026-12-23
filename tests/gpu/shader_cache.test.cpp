// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "gpu/shader/snx/cache.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spirv-tools/libspirv.hpp>

#include <map>
#include <utility>

namespace lichii::gpu::shader {
namespace {

constexpr u64 kExit = 0x794d;
constexpr u64 kDone = 0x3800000;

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

TEST_CASE("A warm lookup reuses its exact variant, not another host or workgroup") {
    constexpr std::array<u64, 3> code{0x001fbc00fde007ef, 0x4c98078800170001, 0xe30000000007000f};
    ShaderCache cache;
    const auto key = cache.Intern(GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(code)));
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

TEST_CASE("BRX reads, including the unreadable end of the table, are specialization dependencies") {
    // LDC R2, c[1][R1+16]; BRX R2, -32; three MOV/EXIT destinations. ScarletNX tests/shader_sm86.c.
    constexpr std::array<u64, 16> code{0x40040001027b82,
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
    ShaderCache cache;
    const auto key = cache.Intern(GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(code)));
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
