// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "gpu/shader/translator.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spirv-tools/libspirv.hpp>

#include <algorithm>
#include <future>

namespace lichii::gpu::shader {
namespace {

constexpr u64 kSchedule = 0x001fbc00fde007ef;
constexpr u64 kExit = 0xe30000000007000f;
constexpr u64 kAmpereExit = 0x794d;
constexpr u64 kControl = 0x000fea0003800000;

Translated Validate(const TranslateRequest& request) {
    const auto result = Translate(request);
    INFO((result ? "" : result.error().reason));
    REQUIRE(result.has_value());
    spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_3);
    std::string diagnostic;
    validator.SetMessageConsumer([&](spv_message_level_t, const char*, const spv_position_t&,
                                     const char* message) { diagnostic = message; });
    const bool valid = validator.Validate(result->spirv);
    INFO(diagnostic);
    REQUIRE(valid);
    return *result;
}

TEST_CASE("Minimal compute programs validate without a guest header") {
    constexpr std::array maxwell{kSchedule, kExit};
    constexpr std::array ampere{kAmpereExit, kControl};
    CHECK(Validate({GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(maxwell))}).resources.empty());
    CHECK(Validate({GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(ampere))}).resources.empty());
}

TEST_CASE("Vertex loads through a pointer table bind window bases, not fragment scale") {
    // Reduced from ScarletNX tests/shader_sm86.c, test_global_pointer: MOV pair, IADD3, LDG.64, LDG, AST.
    constexpr u64 control = 0xfc00000000000;
    constexpr std::array<u32, 32> header{0x481};
    constexpr std::array<u64, 18> program{
        0x4400ff027a02, control,         0x4500ff037a02, control,        0xff0f7802,  control,
        0x0f020e7210,   0xfc00003fee0ff, 0x03ff0f7202,   control,        0x0e047381,  control | 0xb00,
        0x040a7381,     control | 0x900, 0x700aff007322, control | 0xff, kAmpereExit, kControl,
    };
    const auto result =
        Validate({GuestIsa::Ampere, Stage::Vertex, std::as_bytes(std::span(program)), header});
    const auto has = [&](Auxiliary expected) {
        return std::ranges::any_of(result.resources, [&](const auto& resource) {
            const auto* auxiliary = std::get_if<Auxiliary>(&resource.source);
            return auxiliary && *auxiliary == expected;
        });
    };
    CHECK(has(Auxiliary::BufferBases));
    CHECK(has(Auxiliary::DrawParameters));
    CHECK_FALSE(has(Auxiliary::ResolutionScale));
}

TEST_CASE("Maxwell MOV from a constant bank followed by IADD32I reports a uniform binding") {
    constexpr std::array program{kSchedule, u64{0x4c98078800170001}, u64{0x1c00000000170101}, kExit};
    const auto result = Validate({GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(program))});
    REQUIRE(result.resources.size() == 1);
    CHECK(result.resources.front().binding == 2);
    const auto& buffer = std::get<UniformBuffer>(result.resources.front().source);
    CHECK(buffer.bank == 2);
    CHECK(buffer.bytes >= 8);
}

TEST_CASE("Parallel requests do not share the backend's uniform buffer limit") {
    constexpr std::array program{kSchedule, u64{0x4c98078800170001}, kExit};
    auto run = [&](u32 limit) {
        TranslateRequest request{GuestIsa::Maxwell, Stage::Compute, std::as_bytes(std::span(program))};
        request.caps.uniform_buffers = limit;
        for (int i = 0; i < 16; ++i) {
            const auto result = Translate(request);
            if (!result || result->resources.size() != 1 ||
                std::get<UniformBuffer>(result->resources.front().source).storage_descriptor !=
                    (limit <= 2)) {
                return false;
            }
        }
        return true;
    };
    auto narrow = std::async(std::launch::async, run, 2u);
    CHECK(run(18));
    CHECK(narrow.get());
}

// SUST.P.2D and SULD.P.2D: ScarletNX tests/shader_sm86.c, test_image_kinds.
constexpr std::array<u64, 6> kSurface{
    0x60000c0400007b9b, 0xfc00000000f00, 0x60000c0000087b97, 0xfc000000e0100, kAmpereExit, kControl,
};

TEST_CASE("Bound Ampere image formats replace formatless reads and writes") {
    TranslateRequest request{GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(kSurface))};
    const auto refused = Translate(request);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().reason.contains("format"));
    for (const auto format : {StorageFormat::Rgba8Unorm, StorageFormat::R32Uint, StorageFormat::Rgba32Sint}) {
        request.facts.storage_formats[0] = format;
        const auto result = Validate(request);
        REQUIRE(result.resources.size() == 1);
        const auto& image = std::get<StorageImage>(result.resources.front().source);
        CHECK(image.handle.byte_offset == 0x30);
        CHECK(image.format == format);
        std::string text;
        REQUIRE(spvtools::SpirvTools(SPV_ENV_VULKAN_1_3).Disassemble(result.spirv, &text));
        CHECK(text.contains("OpImageRead"));
        CHECK(text.contains("OpImageWrite"));
        CHECK_FALSE(text.contains("WithoutFormat"));
        CHECK_FALSE(text.contains("Unknown"));
    }
    request.facts = {};
    request.caps.storage_read_without_format = true;
    request.caps.storage_write_without_format = true;
    Validate(request);
    request.caps = {};
    CHECK_FALSE(Translate(request));
}

TEST_CASE("Two images with the same scalar type can have different formats") {
    auto program = kSurface;
    program[2] += u64{1} << 40;
    TranslateRequest request{GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(program))};
    request.facts.storage_formats[0] = StorageFormat::R32Uint;
    request.facts.storage_formats[1] = StorageFormat::Rgba8Uint;
    const auto result = Validate(request);
    REQUIRE(result.resources.size() == 2);
    std::string text;
    REQUIRE(spvtools::SpirvTools(SPV_ENV_VULKAN_1_3).Disassemble(result.spirv, &text));
    CHECK(text.contains("R32ui"));
    CHECK(text.contains("Rgba8ui"));
    request.facts.storage_formats[0] = StorageFormat::Unknown;
    request.caps.storage_write_without_format = true;
    Validate(request);
    request.facts.storage_formats[1] = StorageFormat::Unknown;
    const auto missing_read = Translate(request);
    REQUIRE_FALSE(missing_read);
    CHECK(missing_read.error().instruction == "SULD.P");
    CHECK(missing_read.error().offset == 16);
}

TEST_CASE("A refused opcode names the instruction and byte offset, not the SPH") {
    auto bad = kSurface;
    bad[2] |= u64{7} << 61;
    const auto result = Translate({GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(bad))});
    REQUIRE_FALSE(result);
    CHECK(result.error().instruction == "SULD.P");
    CHECK(result.error().offset == 16);
    CHECK(result.error().reason.contains("dimension 7"));
}

TEST_CASE("Malformed programs fail before reading a header or partial instruction") {
    const auto bytes = std::as_bytes(std::span(kSurface));
    const auto partial = Translate({GuestIsa::Ampere, Stage::Compute, bytes.first(17)});
    REQUIRE_FALSE(partial);
    CHECK(partial.error().instruction == "program");
    const auto header = Translate({GuestIsa::Maxwell, Stage::Vertex, bytes});
    REQUIRE_FALSE(header);
    CHECK(header.error().instruction == "SPH");
}

} // namespace
} // namespace lichii::gpu::shader
