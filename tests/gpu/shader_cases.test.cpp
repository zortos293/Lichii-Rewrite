// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "gpu/shader/translator.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spirv-tools/libspirv.hpp>

#include <algorithm>
#include <bit>

namespace lichii::gpu::shader {
namespace {

// Fields: ScarletNX sm53.decode, sm86.decode and sail/sm86.sail at e1ceb819.
constexpr u64 kSchedule = 0x001fbc00fde007ef;
constexpr u64 kMaxwellExit = 0xe30000000007000f;
constexpr u64 kExit = 0x794d;
constexpr u64 kDone = 0x3800000;
constexpr u64 kBankLoad = 0x4c98078800170001;
constexpr std::array<u32, 32> kVertex{0x481};

std::string Inspect(const TranslateRequest& request) {
    const auto result = Translate(request);
    INFO((result ? "" : result.error().reason));
    REQUIRE(result.has_value());
    spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_3);
    std::string diagnostic;
    tools.SetMessageConsumer([&](auto, auto, auto, const char* message) { diagnostic = message; });
    const bool valid = tools.Validate(result->spirv);
    INFO(diagnostic);
    REQUIRE(valid);
    std::string text;
    REQUIRE(tools.Disassemble(result->spirv, &text));
    return text;
}

std::string Compute(std::span<const u64> code, GuestIsa isa = GuestIsa::Ampere) {
    return Inspect({isa, Stage::Compute, std::as_bytes(code)});
}

std::vector<std::string> Operands(std::string_view text, std::string_view opcode) {
    std::vector<std::string> result;
    while (true) {
        const auto start = text.find(opcode);
        if (start == text.npos) {
            return result;
        }
        text.remove_prefix(start + opcode.size());
        result.emplace_back(text.substr(0, text.find('\n')));
    }
}

TEST_CASE("Maxwell structures derivative-only branches without dropping guest warp operations") {
    constexpr std::array<u32, 20> header{0x1462};
    // ScarletNX shader_direct_regressions.c: fragment_flow_derivatives and lane_after_branch.
    constexpr u64 texture =
        0xc038000000000000ull | 74ull << 36 | 1ull << 31 | 2ull << 28 | 7ull << 16 | 4ull << 8;
    constexpr u64 branch = 0xe24000000080000f, nop = 0x50b0000000070f00;
    const auto fragment = [&](u64 first, u64 second) {
        const std::array code{kSchedule, first, second, texture, kSchedule, kMaxwellExit};
        TranslateRequest request{GuestIsa::Maxwell, Stage::Fragment, std::as_bytes(std::span(code)), header};
        request.caps.lanes = Lanes::Warp32;
        return Inspect(request);
    };
    const auto sample = fragment(branch, nop);
    CHECK(sample.contains("OpImageSampleImplicitLod"));
    CHECK_FALSE(sample.contains("OpGroupNonUniform"));
    CHECK_FALSE(sample.contains("OpIsHelperInvocation"));
    CHECK_FALSE(sample.contains("OpSwitch"));
    const auto lane = fragment(branch, 0xf0c8000000070003);
    CHECK(lane.contains("SubgroupLocalInvocationId"));
    CHECK(lane.contains("OpGroupNonUniformUMin"));
    CHECK(lane.contains("OpIsHelperInvocation"));
    const auto loop = fragment(nop, 0xe2400fffff00000f);
    CHECK(loop.contains("OpGroupNonUniformUMin"));
    CHECK(loop.contains("OpIsHelperInvocation"));
}

TEST_CASE("Each promoted Maxwell half addition rounds before the next one") {
    constexpr std::array code{kSchedule, kBankLoad,   u64{0x5d10000000170102}, u64{0x5d10000000270203},
                              kSchedule, kMaxwellExit};
    const auto text = Compute(code, GuestIsa::Maxwell);
    REQUIRE(Operands(text, "OpFAdd %v2float").size() == 2);
    REQUIRE(Operands(text, " PackHalf2x16 ").size() == 2);
    REQUIRE(Operands(text, " UnpackHalf2x16 ").size() == 4);
    const auto second = text.find("OpFAdd", text.find("OpFAdd") + 1);
    CHECK(text.find(" PackHalf2x16 ") < second);
    CHECK(text.rfind("UnpackHalf2x16", second) > text.find(" PackHalf2x16 "));
    CHECK(text.rfind(" PackHalf2x16 ") > second);
    CHECK_FALSE(text.contains("OpTypeFloat 16"));
}

TEST_CASE("LEA to RZ and IADD3.X propagate carry through two predicate registers") {
    constexpr std::array<u64, 12> code{0x4400ff017a02, 0,        0x4500ff027a02, 0,
                                       0x40001ff7a11,  0xff,     0x201047210,    0x73e4ff,
                                       0x302057210,    0xffe4ff, kExit,          kDone};
    const auto text = Compute(code);
    const auto predicates = Operands(text, "OpLoad %bool ");
    REQUIRE(predicates.size() == 2);
    CHECK(predicates[0] != predicates[1]);
    for (const auto& predicate : predicates) {
        CHECK(text.find("OpStore " + predicate + " ") < text.find("OpLoad %bool " + predicate));
    }
    CHECK(Operands(text, "OpShiftRightLogical %ulong").size() == 3);

    constexpr std::array<u64, 6> uniform{0x401020291, 0x3f, 0x302030290, 0x7fe43f, kExit, kDone};
    const auto guarded = Compute(uniform);
    CHECK(Operands(guarded, "OpSelectionMerge").size() == 2);
    CHECK(Operands(guarded, "OpShiftRightLogical %ulong").size() == 2);
    CHECK(guarded.contains("OpSelect %ulong"));
}

TEST_CASE("Ampere stores a halfword without replacing its neighbour and reduces one array layer") {
    constexpr std::array<u64, 8> store{0x4400ff027a02, 0,     0x4500ff037a02, 0,
                                       0x402007386,    0x500, kExit,          kDone};
    const auto text = Compute(store);
    CHECK(text.contains("OpShiftLeftLogical %uint %uint_65535 "));
    CHECK(text.contains("OpAtomicOr"));
    CHECK(text.find("OpAtomicAnd") < text.rfind("OpAtomicOr"));
    constexpr std::array<u64, 4> reduction{0x80000c040000759f, 0, kExit, kDone};
    const auto array = Compute(reduction);
    CHECK(array.contains("OpTypeImage %uint 2D 0 1 0 2 R32ui"));
    CHECK(array.contains("OpCompositeConstruct %v3uint "));
    CHECK(array.contains("OpImageTexelPointer"));
    CHECK(array.contains("OpAtomicIAdd"));
}

TEST_CASE("Ampere 1D array stores consume a packed register per selected channel") {
    for (u64 mask = 1; mask < 16; ++mask) {
        CAPTURE(mask);
        const std::array<u64, 4> code{0x40000c0400007b9b, mask << 8, kExit, kDone};
        TranslateRequest request{GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(code))};
        request.facts.storage_formats[0] = StorageFormat::Rgba32Uint;
        const auto text = Inspect(request);
        CHECK(text.contains("OpTypeImage %uint 2D 0 1 0 2 Rgba32ui"));
        CHECK(text.contains("OpImageWrite"));
        CHECK(Operands(text, "OpLoad %uint ").size() == 2u + static_cast<u32>(std::popcount(mask)));
        const auto components = Operands(text, "OpBitcast %uint ");
        REQUIRE(components.size() == 4);
        for (std::size_t i = 0; i < components.size(); ++i) {
            CHECK(components[i].starts_with("%uint_") == ((mask & (1u << i)) == 0));
        }
    }
    constexpr std::array<u64, 6> bindless{0x400ff067a02, 0, 0x400006040000799c, 0x500, kExit, kDone};
    const auto result = Translate({GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(bindless))});
    REQUIRE_FALSE(result);
    CHECK(result.error().instruction == "SUST.P.B");
    CHECK(result.error().offset == 16);
}

TEST_CASE("ISBERD.ATTR.32.O cannot read the input stage buffer instead of its own output") {
    constexpr std::array<u64, 6> code{0x400ff017a02, 0, 0x1000ff017923, 0xb800, kExit, kDone};
    const auto result = Translate({GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(code))});
    REQUIRE_FALSE(result);
    CHECK(result.error().instruction == "ISBERD");
    CHECK(result.error().offset == 16);
    CHECK(result.error().reason.contains("task or mesh"));
}

TEST_CASE("Warp shared stores are ordered before shared loads on both ISAs") {
    constexpr std::array maxwell{kSchedule, kBankLoad,   u64{0xef5c00000007ff01}, u64{0xef4c00000007ff02},
                                 kSchedule, kMaxwellExit};
    constexpr std::array<u64, 6> ampere{0x4ff007388, 0x800, 0xff017984, 0x800, kExit, kDone};
    for (const auto isa : {GuestIsa::Maxwell, GuestIsa::Ampere}) {
        CAPTURE(isa);
        TranslateRequest request{isa, Stage::Compute,
                                 std::as_bytes(std::span(isa == GuestIsa::Ampere ? ampere : maxwell))};
        request.facts.local_size = {32, 1, 1};
        request.facts.shared_bytes = 128;
        request.caps.lanes = Lanes::Warp32;
        const auto text = Inspect(request);
        const auto write = text.find("OpStore", text.find("OpAccessChain %_ptr_Workgroup_uint"));
        const auto read = text.find("OpLoad %uint", write);
        const auto barrier = text.find("OpMemoryBarrier %uint_3 %uint_264");
        REQUIRE(read != text.npos);
        CHECK(write < barrier);
        CHECK(barrier < read);
        request.caps.lanes = Lanes::Scalar;
        CHECK_FALSE(Inspect(request).contains("OpMemoryBarrier"));
    }
    constexpr std::array<u64, 4> load{0xff017984, 0x800, kExit, kDone};
    TranslateRequest read_only{GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(load))};
    read_only.caps.lanes = Lanes::Warp32;
    CHECK_FALSE(Inspect(read_only).contains("OpMemoryBarrier"));
}

TEST_CASE("A far plane vertex writes the same register to position z and w") {
    constexpr std::array<u64, 8> code{0x400ff027a02,  0,    0x7802ff007322, 0xff,
                                      0x7c02ff007322, 0xff, kExit,          kDone};
    const auto text = Inspect({GuestIsa::Ampere, Stage::Vertex, std::as_bytes(std::span(code)), kVertex});
    CHECK(text.contains("OpDecorate %gl_Position Invariant"));
    const auto z = text.find("OpAccessChain %_ptr_Output_float %gl_Position %uint_2");
    const auto w = text.find("OpAccessChain %_ptr_Output_float %gl_Position %uint_3");
    REQUIRE(z < w);
    REQUIRE(w != text.npos);
    const auto loads = Operands(std::string_view(text).substr(0, w), "OpLoad %uint ");
    REQUIRE(loads.size() >= 2);
    CHECK(loads.back() == loads[loads.size() - 2]);
}

TEST_CASE("Maxwell clips a bitfield at bit 31 and selects zero for overshifts") {
    constexpr std::array code{kSchedule,
                              kBankLoad,
                              u64{0x3800000081e70102},
                              u64{0x3828000002070103},
                              kSchedule,
                              u64{0x3848000002170104},
                              kMaxwellExit};
    const auto text = Compute(code, GuestIsa::Maxwell);
    CHECK(text.contains("OpBitFieldUExtract"));
    CHECK(text.contains("OpULessThan %bool %uint_31 "));
    CHECK(text.contains("OpULessThan %bool %uint_32 %uint_32"));
    CHECK(text.contains("OpULessThan %bool %uint_33 %uint_32"));
    const auto selects = Operands(text, "OpSelect %uint ");
    CHECK(std::ranges::count_if(selects, [](auto& line) { return line.ends_with(" %uint_0"); }) >= 3);
}

TEST_CASE("An indexed AST cannot silently discard a neighbouring direct output") {
    constexpr std::array<u32, 20> header{0x481};
    constexpr std::array direct{kSchedule, kBankLoad, u64{0xeff07f800c07ff01}, kMaxwellExit};
    const auto text = Inspect({GuestIsa::Maxwell, Stage::Vertex, std::as_bytes(std::span(direct)), header});
    CHECK(text.contains("Location 4"));
    constexpr std::array mixed{kSchedule, kBankLoad,   direct[2], u64{0xeff07f8008070102},
                               kSchedule, kMaxwellExit};
    const auto result =
        Translate({GuestIsa::Maxwell, Stage::Vertex, std::as_bytes(std::span(mixed)), header});
    REQUIRE_FALSE(result);
    CHECK(result.error().instruction == "AST");
    CHECK(result.error().offset == 24);
    CHECK(result.error().reason.contains("idxreg 1"));
}

TEST_CASE("Repeated mnemonics use specific fields or report ambiguity rather than guessing") {
    std::array<u64, 6> code{0x60000c0000087b97, 0xe0100, 0xe0000c0000087b97, 0xe0100, kExit, kDone};
    const TranslateRequest request{GuestIsa::Ampere, Stage::Compute, std::as_bytes(std::span(code))};
    const auto bad_dimension = Translate(request);
    REQUIRE_FALSE(bad_dimension);
    CHECK(bad_dimension.error().instruction == "SULD.P");
    CHECK(bad_dimension.error().offset == 16);
    code[2] = code[0];
    const auto missing_format = Translate(request);
    REQUIRE_FALSE(missing_format);
    CHECK(missing_format.error().instruction == "SULD.P");
    CHECK(missing_format.error().reason.contains("ambiguous"));
    CHECK(missing_format.error().offset == 0);
}

TEST_CASE("Memory-derived texture probes cannot be mistaken for constant offsets") {
    constexpr std::array<u64, 12> code{0x4400ff027a02, 0, 0x4500ff037a02,     0,         0x02047381, 0x900,
                                       0x040873c2,     0, 0x3000080602227f60, 0x99e4f08, kExit,      kDone};
    std::array<u32, 32> header{0x1482};
    header[18] = 15;
    const auto result =
        Translate({GuestIsa::Ampere, Stage::Fragment, std::as_bytes(std::span(code)), header});
    REQUIRE_FALSE(result);
    CHECK(result.error().instruction.starts_with("TEX"));
    CHECK(result.error().offset == 64);
    CHECK(result.error().reason.contains("memory evaluator"));
}

} // namespace
} // namespace lichii::gpu::shader
