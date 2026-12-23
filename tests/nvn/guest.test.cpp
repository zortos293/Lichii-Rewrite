// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Amberlith contributors
// Copyright 2026 the ScarletNX contributors
#include "gpu/nvn/guest/graphics.test.hpp"

#include <deque>
#include <limits>

#include <spirv-tools/libspirv.hpp>

#include "base/unimplemented.hpp"
#include "gpu/nvn/recorder/return.hpp"

namespace lichii::gpu::nvn::test {

struct Trace final : Renderer, Mappings {
    explicit Trace(os::memory::Arena* memory) : arena{memory} {}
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
    struct Color {
        BufferRange target;
        Viewport viewport;
        std::array<f32, 4> rgba;
    };
    std::vector<Color> colors;
    std::vector<std::pair<ImageView, ClearCall>> color_calls;
    std::vector<ImageRegion> reads;
    u32 barriers{}, waits{}, signals{};

    Renderer& Get() { return *this; }
    std::optional<Submission> NextCompletion() {
        if (issued.empty()) {
            return {};
        }
        completed.push_back(issued.front());
        issued.pop_front();
        return completed.back();
    }
    void Submit(Submission submission) override { issued.push_back(submission); }
    void Barrier(Submission, BarrierKind) override { ++barriers; }
    void Wait(Submission, SyncpointId, u64) override { ++waits; }
    void Signal(Submission, SyncpointId, u64) override { ++signals; }
    void Clear(const DrawState& state, const ClearCall& call) override {
        if (const auto* color = std::get_if<gpu::ClearColor>(&call.value)) {
            REQUIRE(state.colors.size() == 1);
            REQUIRE(state.colors.front());
            REQUIRE(state.viewports.size() == 1);
            color_calls.emplace_back(state.colors.front()->image, call);
            if (!std::holds_alternative<std::array<f32, 4>>(color->value)) {
                return;
            }
            colors.push_back({state.colors.front()->image.storage, state.viewports.front(),
                              std::get<std::array<f32, 4>>(color->value)});
            return;
        }
        if (state.depth && state.depth->format == Format::D32Float) {
            depths.push_back(std::get<gpu::ClearDepthStencil>(call.value).depth.value());
        }
    }
    void Map(PoolId, GuestRange) override { FAIL(); }
    void LandWrites(GuestRange) override { FAIL(); }
    std::optional<GuestRange> expected_read;
    void WillRead(GuestRange range) override {
        REQUIRE(expected_read);
        CHECK(range.address == expected_read->address);
        CHECK(range.size == expected_read->size);
        expected_read.reset();
    }
    void Unmap(GuestRange) override { FAIL(); }
    std::vector<std::pair<BufferRange, Viewport>> draws;
    std::vector<BufferRange> draw_buffers;
    std::vector<SampledImage> sampled;
    std::vector<SamplerDescription> empty_samples;
    std::vector<std::pair<u32, u32>> sampled_bindings;
    struct Graphics {
        ColorTarget color;
        Raster raster;
        DepthStencil depth;
        std::vector<Attribute> attributes;
        std::vector<VertexStream> streams;
        Compare alpha_test;
        f32 alpha_reference;
        std::array<f32, 4> blend_constant;
    };
    std::vector<Graphics> graphics;
    std::map<ProgramKey, std::vector<ShaderHash>> registered;
    std::vector<u32> patch_sizes;
    std::vector<ProgramKey> selected;
    std::vector<std::array<u32, 32>> pushes;
    std::vector<std::array<u32, 12>> handle_tables;
    bool scene{};
    bool reject_program{}, no_caps{}, tessellation{};
    std::optional<shader::HostCaps> ShaderCaps(shader::Stage stage) const override {
        if (no_caps || (stage != shader::Stage::Vertex && stage != shader::Stage::Fragment &&
                        stage != shader::Stage::TessEvaluation)) {
            return {};
        }
        return shader::HostCaps{.tessellation = tessellation};
    }
    std::expected<void, std::string> RegisterPatches(Program program, const shader::Translated& vertex,
                                                     const shader::Translated& evaluation,
                                                     const shader::Translated& fragment, u32 bytes) override {
        REQUIRE_FALSE(vertex.spirv.empty());
        REQUIRE_FALSE(evaluation.spirv.empty());
        REQUIRE_FALSE(fragment.spirv.empty());
        REQUIRE(program.shaders.size() == 3);
        REQUIRE(bytes == 128);
        return Register(program);
    }
    std::expected<void, std::string> RegisterGraphics(Program program, const shader::Translated& vertex,
                                                      const shader::Translated& fragment,
                                                      u32 bytes) override {
        REQUIRE_FALSE(vertex.spirv.empty());
        REQUIRE_FALSE(fragment.spirv.empty());
        REQUIRE(vertex.resources.size() == (scene ? 1 : 0));
        REQUIRE(fragment.resources.size() == (scene ? 3 : 0));
        REQUIRE(bytes == 128);
        REQUIRE(program.shaders.size() == 2);
        return Register(program);
    }
    std::expected<void, std::string> Register(Program program) {
        if (reject_program) {
            return std::unexpected("unsupported program");
        }
        REQUIRE(registered.try_emplace(program.key, program.shaders.begin(), program.shaders.end()).second);
        return {};
    }
    void Draw(const DrawState& state, const DrawCall&) override {
        REQUIRE(state.colors.size() == 1);
        REQUIRE(state.colors.front());
        REQUIRE(state.viewports.size() == 1);
        draws.emplace_back(state.colors[0]->image.storage, state.viewports[0]);
        graphics.push_back({*state.colors[0],
                            state.raster,
                            state.depth_stencil,
                            {state.attributes.begin(), state.attributes.end()},
                            {state.streams.begin(), state.streams.end()},
                            state.alpha_test,
                            state.alpha_reference,
                            state.blend_constant});
        const auto& program = state.bindings.program;
        if (const auto it = registered.find(program.key); it != registered.end()) {
            REQUIRE(std::ranges::equal(it->second, program.shaders));
            REQUIRE(state.bindings.push_constants.size() == 128);
            selected.push_back(program.key);
            patch_sizes.push_back(state.patch_control_points);
            std::memcpy(pushes.emplace_back().data(), state.bindings.push_constants.data(), 128);
        }
        for (const auto& binding : state.bindings.resources) {
            if (const auto* bytes = std::get_if<std::span<const std::byte>>(&binding.resource)) {
                REQUIRE(binding.set == 1);
                REQUIRE(binding.binding == 2);
                REQUIRE(binding.element == 0);
                REQUIRE(bytes->size() == 48);
                std::memcpy(handle_tables.emplace_back().data(), bytes->data(), 48);
            } else if (const auto* empty = std::get_if<NullSampledImage>(&binding.resource)) {
                REQUIRE(binding.set == 1);
                REQUIRE(binding.binding == 34);
                REQUIRE(binding.element == 0);
                empty_samples.push_back(empty->description);
            } else if (const auto* texture = std::get_if<SampledImage>(&binding.resource)) {
                sampled.push_back(*texture);
                sampled_bindings.emplace_back(binding.set, binding.binding);
            } else {
                draw_buffers.push_back(std::get<BufferRange>(binding.resource));
            }
        }
    }
    void Dispatch(const DispatchState&) override { FAIL(); }
    void Copy(const CopyCall& call) override {
        copies.push_back(std::get<BufferRange>(call.destination));
        if (const auto* image = std::get_if<ImageRegion>(&call.source)) {
            reads.push_back(*image);
            return;
        }
        const auto source = std::get<BufferRange>(call.source);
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
        if (!storage.address) {
            return Pinned<u64>{kGpu + (static_cast<u64>(pool.id) - 1) * pool_spacing, {}};
        }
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

using Machine = GuestMachine<Trace>;

TEST_CASE("A64 programs own a checked lifetime and reject linkage without declaring stages") {
    Machine m;
    m.Start();
    m.Call("nvnDeviceBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnDeviceInitialize", {kDevice, kBuilder}) == 1);
    constexpr u64 program = kFirst, maps = kSecond, header = maps + 8;
    auto* bytes = m.arena->Base() + program;
    std::fill_n(bytes - 1, 0x7a, 0xcd);
    const auto init = m.Lookup("nvnProgramInitialize");
    m.Run(init, {program, kDevice + 8});
    CHECK(m.error == Error::InvalidObject);
    m.Run(init, {kStack - 0x70, kDevice});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.Call("nvnProgramInitialize", {program, kDevice}) == 1);
    CHECK(bytes[-1] == 0xcd);
    CHECK(bytes[0x78] == 0xcd);
    m.Run(init, {program, kDevice});
    CHECK(m.error == Error::InvalidObject);
    m.Run(m.Lookup("nvnDeviceFinalize"), {kDevice});
    CHECK(m.error == Error::InvalidState);
    REQUIRE(m.arena->Write(maps, header));
    const std::array<u32, 20> fragment{0xfabffabc, 1, 0, 0, 0, 80};
    REQUIRE(m.arena->Write(header, fragment));
    const auto link = m.Lookup("nvnProgramSetSubroutineLinkage");
    CHECK(m.Call("nvnProgramSetSubroutineLinkage", {program, 1, maps}) == 0);
    CHECK(m.Call("nvnProgramSetSubroutineLinkage", {program, 0, maps}) == 0);
    CHECK(m.Call("nvnProgramSetSubroutineLinkage", {program, 1, 0}) == 0);
    const auto finalize = m.Lookup("nvnProgramFinalize");
    REQUIRE(m.arena->Protect(kData, 0x10000, P::Read).Ok());
    m.Run(finalize, {program});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Protect(kData, 0x10000, P::ReadWrite).Ok());
    std::array<u8, 0x78> old;
    std::copy_n(bytes, old.size(), old.begin());
    m.Call("nvnProgramFinalize", {program});
    CHECK(bytes[-1] == 0xcd);
    CHECK(bytes[0x78] == 0xcd);
    m.Run(link, {program, 1, maps});
    CHECK(m.error == Error::InvalidObject);
    REQUIRE(m.Call("nvnProgramInitialize", {program, kDevice}) == 1);
    std::swap_ranges(old.begin(), old.end(), bytes);
    m.Run(link, {program, 1, maps});
    CHECK(m.error == Error::InvalidObject);
    std::ranges::copy(old, bytes);
    m.Call("nvnProgramFinalize", {program});
    m.Call("nvnDeviceFinalize", {kDevice});
}

constexpr u64 kImage = 0x400000;

void LoadProgramFixture(Machine& m, u64 start) {
    std::ifstream file("amberlith.nro", std::ios::binary);
    std::vector<u8> code(0x3a2000 - start);
    file.seekg(static_cast<std::streamoff>(start));
    REQUIRE(file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));
    REQUIRE(m.arena->Map(kImage + start, code.size(), T::Code, P::ReadExecute, code).Ok());
    m.Start(cpu::CodeImage{kImage + start, 0x1fd000 - start, {}});
}

TEST_CASE("Amberlith judges subroutine linkage on a shaderless program", "[.amberlith]") {
    Machine m;
    LoadProgramFixture(m, 0xe0000);
    constexpr u64 page = kImage + 0x186b000, table = page + 0x988, device = kImage + 0x186ca08;
    REQUIRE(m.arena->Map(kImage + 0x1850000, 0x30000, T::Normal, P::ReadWrite).Ok());
    REQUIRE(m.arena->Map(kImage + 0x2870000, 0x10000, T::Normal, P::ReadWrite).Ok());
    m.Call("nvnDeviceBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnDeviceInitialize", {device, kBuilder}) == 1);
    cpu::Registers regs{};
    regs.pc = kImage + 0xef71c;
    regs.sp = kStack - 0x1000;
    regs.x[19] = kImage + 0x20b000;
    regs.x[27] = page;
    REQUIRE(m.arena->Write(regs.sp + 0x1f0, regs.sp + 0x3c0));
    REQUIRE(m.arena->Write(regs.sp + 0x70, kImage + 0x241cc8));
    REQUIRE(m.arena->Write(table + 0xe40, m.Lookup("nvnProgramInitialize")));
    REQUIRE(m.arena->Write(table + 0xe18, m.Lookup("nvnProgramSetSubroutineLinkage")));
    REQUIRE(m.arena->Write(table + 0xe48, m.Lookup("nvnProgramFinalize")));
    m.calls.clear();
    m.thread->Run(regs);
    REQUIRE_FALSE(m.error);
    REQUIRE(m.fault);
    REQUIRE(m.fault->kind == cpu::Exception::Kind::InstructionAbort);
    REQUIRE(regs.pc == kImage + 0x44940);
    REQUIRE(m.calls == std::vector{Function::ProgramInitialize, Function::ProgramSetSubroutineLinkage,
                                   Function::ProgramSetSubroutineLinkage,
                                   Function::ProgramSetSubroutineLinkage, Function::ProgramFinalize});
    CHECK(regs.x[0] == kImage + 0x20bf58);
    CHECK(regs.x[1] == kImage + 0x241cc8);
    CHECK(regs.x[2] == 1);
    CHECK(regs.x[3] == 4);
    CHECK(regs.x[4] == 1);
    CHECK(regs.x[5] == 0);
}

void MakeCodePool(Machine& m, u64 device, u32 flags = 0x62) {
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, device});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, flags});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
}

struct ProgramFixture {
    Machine m;
    static constexpr u64 kVertex = kData + 0x9000, kFragment = kVertex + 0x1000;
    static constexpr u64 kStages = kSecond, kProgram = kFirst;

    ProgramFixture() {
        m.Start();
        m.Initialize();
        MakeCodePool(m, kDevice);
        REQUIRE(m.Call("nvnProgramInitialize", {kProgram, kDevice}) == 1);
        for (u32 i : {0u, 1u}) {
            const u64 control = i ? kFragment : kVertex;
            const u64 offset = 0xfc00 + i * 512;
            REQUIRE(m.arena->Write(kStages + 16 * i, std::array{kGpu + offset, control}));
            REQUIRE(m.arena->Write(control, std::array<u32, 5>{0x98761234, 1, 8, 0x120, 0xb}));
            REQUIRE(m.arena->Write(control + 0x700, std::array<u32, 7>{256, 512, 48, 0, 0, i, i}));
            REQUIRE(m.arena->Write(kStorage + offset + 48, i ? 0x1462u : 0x461u));
            REQUIRE(m.arena->Write(kStorage + offset + 128,
                                   std::array<u64, 2>{0x001fbc00fde007ef, 0xe30000000007000f}));
            REQUIRE(m.arena->Write(kStorage + offset + 508, 0x12345678u + i));
        }
    }

    GuestProgram Snapshot() {
        m.pins.emplace(*m.arena);
        const auto* program = m.guest.FindProgram(kProgram);
        REQUIRE(program);
        m.pins.reset();
        return *program;
    }

    u64 Set(u64 count = 2, u64 stages = kStages) {
        return m.Call("nvnProgramSetShaders", {kProgram, count, stages});
    }
};

shader::ResourceLayout ValidateStage(const shader::TranslateRequest& request) {
    const auto translated = shader::Translate(request);
    INFO((translated ? "" : translated.error().reason));
    REQUIRE(translated.has_value());
    spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_3);
    std::string diagnostic;
    validator.SetMessageConsumer([&](spv_message_level_t, const char*, const spv_position_t&,
                                     const char* message) { diagnostic = message; });
    const bool valid = validator.Validate(translated->spirv);
    INFO(diagnostic);
    REQUIRE(valid);
    return translated->resources;
}

TEST_CASE_METHOD(ProgramFixture, "A64 program stages snapshot checked code and compiler constants") {
    REQUIRE(Set() == 1);
    auto program = Snapshot();
    REQUIRE(program.stages[0]);
    REQUIRE(program.stages[1]);
    const auto& fragment = *program.stages[1];
    CHECK(fragment.early_tests);
    CHECK(fragment.source == BufferRange{PoolId{1}, 0xfe00, 512, 1});
    CHECK(fragment.code.size() == 128);
    CHECK(fragment.constants.size() == 256);
    const auto request = fragment.Request({}, {.clip_mask = 3});
    REQUIRE(request);
    CHECK(request->facts.clip_mask == 3);
    CHECK(request->facts.code_address == 0xfe80);
    CHECK(request->read_constant(1, 252) == 0x12345679);
    CHECK_FALSE(request->read_constant(1, 253));
    CHECK_FALSE(request->read_constant(1, 256));
    CHECK_FALSE(request->read_constant(0, 252));
    CHECK(ValidateStage(*request).empty());
    REQUIRE(Set(1, kStages + 16) == 1);
    const auto replacement = Snapshot();
    CHECK_FALSE(replacement.stages[0]);
    CHECK(replacement.stages[1]);
    CHECK(replacement.record.serial != program.record.serial);
    m.Call("nvnMemoryPoolFinalize", {kPool});
    REQUIRE(m.arena->Unmap(kStorage, 0x10000).Ok());
    CHECK(Set() == 0);
    CHECK(Snapshot().record == replacement.record);
    REQUIRE(m.arena->Map(kStorage, 0x10000, T::Normal, P::ReadWrite).Ok());
    MakeCodePool(m, kDevice, 0x22);
    CHECK(Set() == 0);
    CHECK(Snapshot().stages[1]->source.pool == PoolId{1});
}

TEST_CASE_METHOD(ProgramFixture, "A64 extended shader records use a full 24 bytes per stage") {
    REQUIRE(Set() == 1);
    const auto original = Snapshot();
    constexpr u64 extended = kStack - 48;
    REQUIRE(m.arena->Write(
        extended, std::array<u64, 6>{kGpu + 0xfe00, kFragment, 0x1234, kGpu + 0xfc00, kVertex, 0x5678}));
    const auto call = m.Lookup("nvnProgramSetShadersExt");
    REQUIRE(m.Run(call, {kProgram, 2, extended}) == 1);
    REQUIRE_FALSE(m.error);
    const auto replacement = Snapshot();
    CHECK(replacement.record.serial != original.record.serial);
    CHECK(replacement.record.stages == original.record.stages);
    REQUIRE(m.arena->Write(extended + 32, kFragment));
    CHECK(m.Run(call, {kProgram, 2, extended}) == 0);
    REQUIRE_FALSE(m.error);
    CHECK(Snapshot().record == replacement.record);
    m.Run(call, {kProgram, 2, extended + 8});
    CHECK(m.error == Error::InvalidMemory);
    CHECK(Snapshot().record == replacement.record);
    REQUIRE(m.arena->Write(kFragment + 0x714, 5u));
    m.Run(call, {kProgram, 1, extended});
    CHECK(m.error == Error::Unsupported);
    CHECK(Snapshot().record == replacement.record);
    REQUIRE(Set(1) == 1);
    CHECK_FALSE(Snapshot().stages[1]);
}

TEST_CASE_METHOD(ProgramFixture, "A64 shader setup never publishes a rejected prefix") {
    REQUIRE(Set(1) == 1);
    const auto original = Snapshot();
    CHECK(Set(0) == 0);
    CHECK(Set(7) == 0);
    CHECK(Set(~0u) == 0);
    CHECK(Set(1, 0) == 0);
    const auto call = m.Lookup("nvnProgramSetShaders");
    m.Run(call, {kProgram, 2, kStack - 16});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Write(kStages + 24, kStack - 0x7c0));
    m.Run(call, {kProgram, 2, kStages});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Write(kStages + 24, kFragment));
    constexpr std::pair<u32, u32> invalid[] = {{0, 0},      {4, 2},       {8, 17},      {12, 0},
                                               {16, 0},     {0x700, 255}, {0x700, 768}, {0x704, 513},
                                               {0x708, 40}, {0x708, 176}, {0x714, 0},   {0x714, 6}};
    for (const auto& [field, value] : invalid) {
        CAPTURE(field, value);
        const auto saved = m.arena->Read<u32>(kFragment + field);
        REQUIRE(saved);
        REQUIRE(m.arena->Write(kFragment + field, value));
        CHECK(Set() == 0);
        REQUIRE(m.arena->Write(kFragment + field, *saved));
    }
    REQUIRE(m.arena->Write(kStages + 16, kGpu + 0xff00));
    CHECK(Set() == 0);
    REQUIRE(m.arena->Write(kStages + 16, kGpu + 0xfe00));
    m.trace.unavailable = true;
    CHECK(Set() == 0);
    m.trace.unavailable = false;
    REQUIRE(m.arena->Write(kStorage + 0xfe30, 0x461u));
    CHECK(Set() == 0);
    REQUIRE(m.arena->Write(kStorage + 0xfe30, 0x1462u));
    REQUIRE(m.arena->Write(kFragment + 0x714, 5u));
    m.Run(call, {kProgram, 2, kStages});
    CHECK(m.error == Error::Unsupported);
    REQUIRE(m.arena->Write(kFragment + 0x714, 1u));
    REQUIRE(m.arena->Protect(kData, 0x10000, P::Read).Ok());
    m.Run(call, {kProgram, 2, kStages});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Protect(kData, 0x10000, P::ReadWrite).Ok());
    CHECK(Snapshot().record == original.record);
    CHECK_FALSE(Snapshot().stages[1]);
}

TEST_CASE_METHOD(ProgramFixture, "Evaluation controls select filled domains, spacing and reversed winding") {
    REQUIRE(m.arena->Write(kFragment + 0x714, 4u));
    REQUIRE(m.arena->Write(kStorage + 0xfe30, 0xc61u));
    const auto set = [&](std::array<u32, 4> fields, shader::Tessellation expected) {
        REQUIRE(m.arena->Write(kFragment + 0x738, fields));
        REQUIRE(Set() == 1);
        const auto saved = Snapshot();
        REQUIRE(saved.stages[4]);
        const auto request = saved.stages[4]->Request({.tessellation = true}, {});
        REQUIRE(request);
        CHECK(request->stage == shader::Stage::TessEvaluation);
        CHECK(request->facts.tessellation == expected);
    };
    using enum shader::TessDomain;
    using enum shader::TessSpacing;
    using enum shader::TessOutput;
    set({7, 0x202, 0, 0x901}, {Quads, Equal, Clockwise});
    set({4, 0x8e7b, 0, 0x900}, {Triangles, FractionalOdd, CounterClockwise});
    set({4, 0x8e7c, 0, 0x901}, {Triangles, FractionalEven, Clockwise});
    const auto original = Snapshot();
    const auto call = m.Lookup("nvnProgramSetShaders");
    constexpr std::pair<u32, u32> unsupported[] = {{0x738, 0}, {0x738, 0x8e7a}, {0x73c, 0},
                                                   {0x740, 1}, {0x744, 0},      {8, 16},
                                                   {0x6ec, 1}, {0x714, 2},      {0x714, 3}};
    for (const auto [field, value] : unsupported) {
        CAPTURE(field, value);
        const auto old = m.arena->Read<u32>(kFragment + field);
        REQUIRE(old);
        REQUIRE(m.arena->Write(kFragment + field, value));
        m.Run(call, {kProgram, 2, kStages});
        CHECK(m.error == Error::Unsupported);
        REQUIRE(m.arena->Write(kFragment + field, *old));
        CHECK(Snapshot().record == original.record);
    }
    REQUIRE(m.arena->Write(kStorage + 0xfe30, 0x1462u));
    CHECK(Set() == 0);
    CHECK(Snapshot().stages == original.stages);
}

TEST_CASE_METHOD(ProgramFixture, "Vertex capture preserves group order and rejects unsupported layouts") {
    REQUIRE(m.arena->Write<u8>(kVertex + 0x6ec, 1));
    REQUIRE(m.arena->Write<u8>(kVertex + 0x6e8, 3));
    REQUIRE(m.arena->Write<u16>(kVertex + 0x6dc, 24));
    REQUIRE(m.arena->Write(kVertex + 0xdc, std::array<u8, 3>{63, 0, 32}));
    REQUIRE(m.arena->Write(kVertex + 0x2dc, std::array<u8, 3>{3, 0, 1}));
    REQUIRE(m.arena->Write(kVertex + 0x4dc, std::array<u8, 3>{1, 3, 2}));
    REQUIRE(Set() == 1);
    const auto program = Snapshot();
    const auto call = m.Lookup("nvnProgramSetShaders");
    constexpr std::pair<u32, u8> invalid[] = {{0x6e8, 0},  {0x6e8, 129}, {0x6e9, 1}, {0x6e4, 1}, {0x6dc, 0},
                                              {0x6dc, 20}, {0x6de, 4},   {0x6e0, 4}, {0xdc, 31}, {0xdc, 64},
                                              {0x2dc, 4},  {0x4dc, 0},   {0x4dc, 2}};
    for (const auto& [field, value] : invalid) {
        CAPTURE(field, value);
        const auto saved = m.arena->Read<u8>(kVertex + field);
        REQUIRE(saved);
        REQUIRE(m.arena->Write(kVertex + field, value));
        m.Run(call, {kProgram, 2, kStages});
        CHECK(m.error == Error::Unsupported);
        REQUIRE(m.arena->Write(kVertex + field, *saved));
    }
    REQUIRE(m.arena->Write<u8>(kVertex + 0xdc, 33));
    const auto saved = Snapshot();
    REQUIRE(saved.record == program.record);
    const auto vertex = saved.stages[0]->Request({}, {});
    REQUIRE(vertex);
    CHECK(vertex->facts.feedback == shader::FeedbackLayout{24, {159, 28, 29, 30, 33, 34}});
    CHECK_FALSE(saved.stages[1]->feedback);
}

TEST_CASE_METHOD(ProgramFixture, "Subroutine linkage snapshots exactly the declaring stages") {
    constexpr u64 maps = kSecond + 0x100, vertex = maps + 16, fragment = vertex + 128;
    REQUIRE(m.arena->Write(kVertex + 0x7c0, 1u));
    REQUIRE(m.arena->Write(kFragment + 0x7c0, 1u));
    REQUIRE(Set() == 1);
    REQUIRE(m.arena->Write(maps, std::array{fragment, vertex}));
    std::array<u32, 27> linkage{0xfabffabc, 0,  1,   9,   0, 108, 0,  1, 0, 63, 1, 0,  80, 0,
                                1,          84, 100, 104, 0, 1,   80, 1, 1, 0,  0, 42, 0};
    REQUIRE(m.arena->Write(vertex, linkage));
    const auto link = [&](u64 count, u64 at = kSecond + 0x100) {
        return m.Call("nvnProgramSetSubroutineLinkage", {kProgram, count, at});
    };
    CHECK(link(1) == 0);
    CHECK(link(2, kStack - 8) == 0);
    REQUIRE(m.arena->Write(fragment, linkage));
    CHECK(link(2) == 0);
    linkage[1] = 1;
    REQUIRE(m.arena->Write(fragment, linkage));
    REQUIRE(link(2) == 1);
    const auto linked = Snapshot();
    REQUIRE(linked.stages[0]->linkage.size() == sizeof(linkage));
    REQUIRE(linked.stages[1]->linkage.size() == sizeof(linkage));
    CHECK_FALSE(linked.stages[0]->Request({}, {}));
    REQUIRE(m.arena->Write(fragment + 100, 12u));
    constexpr std::pair<u32, u32> invalid[] = {{0, 1},    {5, 79}, {9, 64}, {12, ~0u}, {14, ~0u}, {15, 0},
                                               {16, 101}, {19, 0}, {20, 3}, {20, 208}, {23, ~0u}, {26, 1}};
    for (const auto& [word, value] : invalid) {
        CAPTURE(word, value);
        REQUIRE(m.arena->Write(vertex + 4 * word, value));
        CHECK(link(2) == 0);
        REQUIRE(m.arena->Write(vertex + 4 * word, linkage[word]));
    }
    CHECK(Snapshot().stages[1]->linkage == linked.stages[1]->linkage);
    REQUIRE(Set() == 1);
    CHECK(Snapshot().stages[1]->linkage.empty());
}

TEST_CASE_METHOD(ProgramFixture, "A64 program policies require a live program and a supported stage",
                 "[policy]") {
    const auto sample = m.Lookup("nvnProgramSetSampleShading");
    const auto subtile = m.Lookup("nvnProgramGetSubtileSize");
    const auto select = m.Lookup("nvnCommandBufferSetProgramSubroutines");
    m.Call("nvnProgramSetSampleShading", {kProgram, 0});
    CHECK(m.Call("nvnProgramGetSubtileSize", {kProgram}) == 0);
    for (u32 mode : {1u, 2u, 3u, ~0u}) {
        m.Run(sample, {kProgram, mode});
        CHECK(m.error == Error::Unsupported);
    }
    REQUIRE(Set(1) == 1);
    m.Run(select, {kCommand, kProgram, 0, 0, 1, kStack});
    CHECK(m.error == Error::InvalidState);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    for (u32 stage : {1u, 2u, 6u, ~0u}) {
        m.Run(select, {kCommand, kProgram, stage, 0, 1, kStack});
        CHECK(m.error == Error::Unsupported);
    }
    m.Call("nvnCommandBufferSetProgramSubroutines", {kCommand, kProgram, 0, 0x7fffffff, 1, kStack});
    m.Call("nvnCommandBufferSetProgramSubroutines", {kCommand, kProgram, 0, 0, 16384, kStack});
    for (auto [first, count] : {std::pair{~0u, 1u}, {0u, 0u}, {0u, ~0u}, {0u, 16385u}, {0x7fffffffu, 2u}}) {
        m.Run(select, {kCommand, kProgram, 0, first, count, kStack});
        CHECK(m.error == Error::Unsupported);
    }
    for (u64 values : std::array{u64{}, kStack + 1, ~u64{} - 3}) {
        m.Run(select, {kCommand, kProgram, 0, 0, 2, values});
        CHECK(m.error == Error::InvalidMemory);
    }
    SECTION("Replaced guest record") {
        REQUIRE(m.arena->Write(kProgram + 8, u64{}));
    }
    SECTION("Finalized program") {
        m.Call("nvnProgramFinalize", {kProgram});
    }
    for (u64 call : {sample, subtile}) {
        m.Run(call, {kProgram});
        CHECK(m.error == Error::InvalidObject);
    }
    m.Run(select, {kCommand, kProgram, 0, 0, 1, kStack});
    CHECK(m.error == Error::InvalidObject);
}

TEST_CASE_METHOD(ProgramFixture, "A64 selections cannot execute a declared subroutine", "[policy]") {
    REQUIRE(m.arena->Write(kVertex + 0x7c0, 1u));
    REQUIRE(Set() == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto select = m.Lookup("nvnCommandBufferSetProgramSubroutines");
    m.Run(select, {kCommand, kProgram, 0, 0, 1, kBuilder});
    CHECK(m.error == Error::Unsupported);
    constexpr u64 map = kBuilder + 8;
    REQUIRE(m.arena->Write(kBuilder, map));
    REQUIRE(
        m.arena->Write(map, std::array<u32, 27>{0xfabffabc, 0,  1,   9,   0, 108, 0,  1, 0, 63, 1, 0,  80, 0,
                                                1,          84, 100, 104, 0, 1,   80, 1, 1, 0,  0, 42, 0}));
    REQUIRE(m.Call("nvnProgramSetSubroutineLinkage", {kProgram, 1, kBuilder}) == 1);
    m.Run(select, {kCommand, kProgram, 0, 0, 1, kBuilder});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnCommandBufferSetProgramSubroutines", {kCommand, kProgram, 1, 0, 1, kStack});
}

TEST_CASE("Amberlith constructs the two stages of its first scene program", "[.amberlith]") {
    Machine m;
    LoadProgramFixture(m, 0);
    constexpr u64 nv = kData + 0x1000, device = nv + 0x11b0, program = nv + 0x6ae0;
    constexpr u64 result = kPool + 0x200, frame = kStack - 0x1000;
    m.Call("nvnDeviceBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnDeviceInitialize", {device, kBuilder}) == 1);
    MakeCodePool(m, device);
    const auto storage = m.Call("nvnMemoryPoolMap", {kPool});
    const auto gpu = m.Call("nvnMemoryPoolGetBufferAddress", {kPool});
    REQUIRE(storage == kStorage);
    REQUIRE(gpu == kGpu);
    constexpr std::array modules{0x3525c0u, 0x3522c0u};
    for (std::size_t i = 0; i < modules.size(); ++i) {
        const u64 control = kData + 0x9000 + i * 0x1000;
        REQUIRE(m.Run(kImage + 0x19d750, {kImage + modules[i], 0x300, control, result}) == 1);
        REQUIRE_FALSE(m.error);
        REQUIRE(m.arena->Read<u64>(result) == kImage + modules[i] + 0x100);
        REQUIRE(m.arena->Read<u32>(result + 8) == 0x200);
        std::memcpy(m.arena->Base() + storage + 0x200 * i, m.arena->Base() + kImage + modules[i] + 0x100,
                    0x200);
        REQUIRE(m.arena->Write(frame + 0x80 + 16 * i, gpu + 0x200 * i));
        REQUIRE(m.arena->Write(frame + 0x88 + 16 * i, control));
    }
    REQUIRE(m.arena->Write(nv + 0xf70, m.Lookup("nvnProgramInitialize")));
    REQUIRE(m.arena->Write(nv + 0xf80, m.Lookup("nvnProgramSetShaders")));
    REQUIRE(m.arena->Write(frame + 8, kCaller + 4));
    cpu::Registers regs{};
    regs.pc = kImage + 0x17530;
    regs.sp = frame;
    regs.x[19] = nv;
    regs.x[23] = nv + 0x4000;
    m.calls.clear();
    REQUIRE(m.RunRegisters(regs) == 0);
    REQUIRE_FALSE(m.error);
    REQUIRE(m.calls == std::vector{Function::ProgramInitialize, Function::ProgramSetShaders});
    REQUIRE(m.arena->Read<u32>(nv + 0x6ec8) == 1);
    m.Call("nvnMemoryPoolFinalize", {kPool});
    std::memset(m.arena->Base() + storage, 0, 1024);
    std::memset(m.arena->Base() + kData + 0x9000, 0, 0x2000);
    m.pins.emplace(*m.arena);
    const auto* object = m.guest.FindProgram(program);
    REQUIRE(object);
    for (std::size_t i = 0; i < modules.size(); ++i) {
        CAPTURE(i);
        REQUIRE(object->stages[i]);
        const auto& stage = *object->stages[i];
        CHECK(stage.format == 8);
        CHECK(stage.source == BufferRange{PoolId{1}, 0x200 * i, 0x200, 1});
        CHECK(stage.stage == (i == 0 ? shader::Stage::Vertex : shader::Stage::Fragment));
        CHECK(stage.code.size() == 384);
        CHECK(stage.constants.empty());
        CHECK(stage.code_address == 0x200 * i + 0x80);
        const auto request = stage.Request({}, {});
        REQUIRE(request);
        const auto layout = ValidateStage(*request);
        REQUIRE(layout.size() == (i == 0 ? 1 : 3));
        const auto paint = std::ranges::find(layout, 3u, &shader::Resource::binding);
        REQUIRE(paint != layout.end());
        CHECK(paint->set == i);
        CHECK(std::get<shader::UniformBuffer>(paint->source).bytes == (i == 0 ? 16 : 32));
        if (i == 1) {
            const auto texture = std::ranges::find(layout, 34u, &shader::Resource::binding);
            REQUIRE(texture != layout.end());
            const auto handle = std::get<shader::Texture>(texture->source).handle;
            CHECK(handle.bank == 2);
            CHECK(handle.byte_offset == 40);
        }
    }
    m.pins.reset();
    m.Call("nvnProgramFinalize", {program});
}

TEST_CASE_METHOD(GraphicsFixture<Trace>, "A64 rendering policies leave draw and queue state intact",
                 "[policy]") {
    m.Call("nvnProgramSetSampleShading", {kProgram, 0});
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
    REQUIRE(m.Call("nvnProgramSetSubroutineLinkage", {kProgram, 1, kBuilder}) == 0);
    m.Call("nvnCommandBufferAddControlMemory", {kCommand, kData + 0x6000, 0x400});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    Target(kFirst);
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    m.Call("nvnColorStateSetDefaults", {kBuilder});
    m.Call("nvnColorStateSetBlendEnable", {kBuilder, 0, 1});
    m.Call("nvnCommandBufferBindColorState", {kCommand, kBuilder});
    m.Call("nvnBlendStateSetDefaults", {kBuilder});
    m.Call("nvnBlendStateSetBlendFunc", {kBuilder, 5, 6, 5, 6});
    m.Call("nvnCommandBufferBindBlendState", {kCommand, kBuilder});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    const auto commands = m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand});
    const auto control = m.Call("nvnCommandBufferGetControlMemoryUsed", {kCommand});
    m.Call("nvnCommandBufferSetTiledCacheTileSize", {kCommand, 64, 128});
    m.Call("nvnCommandBufferSetTiledCacheAction", {kCommand, 3});
    m.Call("nvnCommandBufferSetStencilCullCriteria", {kCommand, 2, 5, 7});
    m.Call("nvnCommandBufferSetZCullZF32CompressionEnable", {kCommand, 1});
    m.Call("nvnCommandBufferSetColorReductionThresholds", {kCommand, 0, 128, 255});
    m.Call("nvnCommandBufferSetColorReductionEnable", {kCommand, 1});
    m.Call("nvnCommandBufferOverrideSubtileSize", {kCommand, 1, 8});
    CHECK(m.Call("nvnProgramGetSubtileSize", {kProgram}) == 0);
    m.Call("nvnCommandBufferSetProgramSubroutines", {kCommand, kProgram, 1, 0, 2, kStack});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == commands);
    CHECK(m.Call("nvnCommandBufferGetControlMemoryUsed", {kCommand}) == control);
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnProgramFinalize", {kProgram});
    Submit(handle);
    REQUIRE_FALSE(m.error);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Drain();
    CHECK(m.trace.completed.size() == 2);
    CHECK(m.trace.barriers == 0);
    CHECK(m.trace.registered.size() == 1);
    REQUIRE(m.trace.selected.size() == 3);
    CHECK(m.trace.selected[0] == m.trace.selected[1]);
    CHECK(m.trace.selected[0] == m.trace.selected[2]);
    REQUIRE(m.trace.graphics.size() == 3);
    for (const auto& draw : m.trace.graphics) {
        CHECK(draw.color.blend);
        CHECK(draw.color.color.source == BlendFactor::SrcAlpha);
        CHECK(draw.color.color.destination == BlendFactor::InvSrcAlpha);
        CHECK_FALSE(draw.depth.stencil_test);
        CHECK_FALSE(draw.depth.depth_write);
    }
}

TEST_CASE("A64 policy commands reject malformed arguments and stale or closed buffers", "[policy]") {
    Machine m;
    CreateTargets(m);
    const auto reject = [&](std::string_view name, std::array<u64, 8> args, Error error) {
        CAPTURE(name, args);
        m.Run(m.Lookup(name), args);
        CHECK(m.error == error);
    };
    reject("nvnCommandBufferSetTiledCacheAction", {kCommand, 1}, Error::InvalidState);
    reject("nvnCommandBufferSetColorReductionEnable", {kCommand, 1}, Error::InvalidState);
    reject("nvnCommandBufferSetZCullZF32CompressionEnable", {kBuilder, 1}, Error::InvalidObject);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    for (u32 size : {0u, 8u, 48u, 32768u, ~0u}) {
        reject("nvnCommandBufferSetTiledCacheTileSize", {kCommand, 64, size}, Error::Unsupported);
    }
    for (u32 action : {0u, 7u}) {
        reject("nvnCommandBufferSetTiledCacheAction", {kCommand, action}, Error::Unsupported);
    }
    reject("nvnCommandBufferSetStencilCullCriteria", {kCommand, 9}, Error::Unsupported);
    reject("nvnCommandBufferSetStencilCullCriteria", {kCommand, 8, 256, 0}, Error::Unsupported);
    reject("nvnCommandBufferSetStencilCullCriteria", {kCommand, 8, 0, ~0u}, Error::Unsupported);
    reject("nvnCommandBufferSetColorReductionThresholds", {kCommand, 6}, Error::Unsupported);
    reject("nvnCommandBufferSetColorReductionThresholds", {kCommand, 1, ~0u, 0}, Error::Unsupported);
    reject("nvnCommandBufferSetColorReductionThresholds", {kCommand, 1, 0, 256}, Error::Unsupported);
    reject("nvnCommandBufferOverrideSubtileSize", {kCommand, 1, 0}, Error::Unsupported);
    reject("nvnCommandBufferOverrideSubtileSize", {kCommand, 1, ~0u}, Error::Unsupported);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
}

TEST_CASE_METHOD(GraphicsFixture<Trace>, "A64 feedback rejects unsupported bindings and unpaired controls") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    constexpr u64 control = kGpu + 0x5000;
    SECTION("buffer one") {
        m.Run(m.Lookup("nvnCommandBufferBindTransformFeedbackBuffer"), {kCommand, 1, control, 64});
        CHECK(m.error == Error::Unsupported);
        return;
    }
    SECTION("two ranges") {
        m.Run(m.Lookup("nvnCommandBufferBindTransformFeedbackBuffers"), {kCommand, 0, 2, kBuilder});
        CHECK(m.error == Error::Unsupported);
        return;
    }
    SECTION("no capture layout") {
        m.Call("nvnCommandBufferBeginTransformFeedback", {kCommand, control});
    }
    SECTION("pause without begin") {
        m.Call("nvnCommandBufferPauseTransformFeedback", {kCommand, control});
    }
    SECTION("temporary pause without begin") {
        m.Call("nvnCommandBufferPauseTransformFeedback", {kCommand, 0});
    }
    SECTION("temporary resume without pause") {
        m.Call("nvnCommandBufferResumeTransformFeedback", {kCommand, 0});
    }
    SECTION("resume without pause") {
        m.Call("nvnCommandBufferResumeTransformFeedback", {kCommand, control});
    }
    SECTION("end without begin") {
        m.Call("nvnCommandBufferEndTransformFeedback", {kCommand, control});
    }
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    CHECK(m.error == Error::InvalidState);
    CHECK(m.trace.graphics.empty());
}

TEST_CASE_METHOD(GraphicsFixture<Trace>, "Feedback draw reads whole vertex counts only at execution") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferDrawTransformFeedback", {kCommand, 4, kGpu + 0x5000});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    std::array<u32, 2> control{};
    SECTION("invalid stride") {
        control = {0, 48};
    }
    SECTION("partial vertex") {
        control = {8, 44};
    }
    SECTION("empty stream") {
        control = {8, 0};
    }
    REQUIRE(m.arena->Write(kStorage + 0x5000, control));
    m.trace.expected_read = GuestRange{kStorage + 0x5000, 8};
    m.pins.emplace(*m.arena);
    const auto result = m.guest.Pump();
    CHECK_FALSE(m.trace.expected_read);
    if (control[1]) {
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::InvalidMemory);
    } else {
        REQUIRE(result);
    }
    CHECK(m.trace.graphics.empty());
}

TEST_CASE_METHOD(GraphicsFixture<Trace>, "Without shader draw parameters each direct draw pushes its base") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferDrawArraysInstanced", {kCommand, 4, 0, 3, 7, 2});
    m.Call("nvnCommandBufferDrawElementsInstanced", {kCommand, 4, 1, 3, kGpu + 0x7000, 2, 9, 2});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Drain();
    REQUIRE(m.trace.pushes.size() == 3);
    CHECK(m.trace.pushes[0][0] == 7);
    CHECK(m.trace.pushes[1][0] == 9);
    CHECK(m.trace.pushes[2][0] == 0);
}

TEST_CASE_METHOD(GraphicsFixture<Trace>,
                 "Graphics selection persists only on its queue and snapshots device modes") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 1});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 2});
    const auto bind = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    Target(kFirst);
    m.Call("nvnCommandBufferSetScissor", {kCommand, 2, 1, 4, 3});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    const auto draw = m.Call("nvnCommandBufferEndRecording", {kCommand});
    Submit(bind);
    REQUIRE_FALSE(m.error);
    m.Call("nvnProgramFinalize", {kProgram});
    m.Call("nvnMemoryPoolFinalize", {kShaders});
    m.trace.reject_program = true;
    Submit(draw);
    CHECK(m.error == Error::Unsupported);
    CHECK(m.trace.registered.empty());
    m.trace.reject_program = false;
    Submit(draw);
    REQUIRE_FALSE(m.error);
    m.Call("nvnDeviceSetWindowOriginMode", {kDevice, 1});
    m.Call("nvnDeviceSetDepthMode", {kDevice, 1});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, 0, 2});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE(m.error == Error::Unsupported);
    Submit(draw);
    REQUIRE_FALSE(m.error);
    constexpr u64 other = kData + 0x6000;
    m.Call("nvnQueueBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnQueueBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnQueueInitialize", {other, kBuilder}) == 1);
    Submit(draw, other);
    REQUIRE(m.error == Error::Unsupported);
    m.Drain();
    REQUIRE(m.trace.registered.size() == 1);
    REQUIRE(m.trace.selected.size() == 2);
    CHECK(m.trace.selected[0] == m.trace.selected[1]);
    REQUIRE(m.trace.completed.size() == 3);
    CHECK(m.trace.completed.back().id == SubmissionId{3});
    for (std::size_t i : {0u, 1u}) {
        const auto& viewport = m.trace.draws[i].second;
        CHECK(viewport.y == (i ? 6 : 0));
        CHECK(viewport.height == (i ? -6 : 6));
        REQUIRE(viewport.scissor);
        CHECK(viewport.scissor->x == 2);
        CHECK(viewport.scissor->y == 1);
        CHECK(viewport.scissor->width == 4);
        CHECK(viewport.scissor->height == 3);
        constexpr u32 one = std::bit_cast<u32>(1.0f);
        std::array<u32, 32> expected{};
        expected[1] = i ? 0 : one;
        expected[11] = 6;
        expected[12] = one;
        std::ranges::fill(std::span{expected}.subspan<14, 6>(), one);
        expected[21] = std::bit_cast<u32>(viewport.y);
        expected[22] = std::bit_cast<u32>(8.0f);
        expected[23] = std::bit_cast<u32>(viewport.height);
        CHECK(m.trace.pushes[i] == expected);
    }
}

TEST_CASE_METHOD(GraphicsFixture<Trace>,
                 "A64 program binds reject stale sources and unsupported stages before recording") {
    const auto bind = m.Lookup("nvnCommandBufferBindProgram");
    m.Run(bind, {kCommand, kProgram, 3});
    CHECK(m.error == Error::InvalidState);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    for (u64 mask : {0u, 4u, 32u, 0xffffffffu}) {
        m.Run(bind, {kCommand, kProgram, mask});
        CHECK(m.error == Error::Unsupported);
    }
    m.trace.no_caps = true;
    m.Run(bind, {kCommand, kProgram, 3});
    CHECK(m.error == Error::Unsupported);
    m.trace.no_caps = false;
    ++m.trace.generation;
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    REQUIRE(m.arena->Write(kReadStorage + 128, u64{}));
    m.Run(bind, {kCommand, kProgram, 3});
    CHECK(m.error == Error::InvalidState);
    REQUIRE(m.arena->Write(kReadStorage + 128, kSchedule));
    m.Call("nvnMemoryPoolFinalize", {kShaders});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kShaders, kBuilder}) == 1);
    m.Run(bind, {kCommand, kProgram, 3});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnProgramFinalize", {kProgram});
    m.Run(bind, {kCommand, kProgram, 3});
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 128);
}

TEST_CASE_METHOD(GraphicsFixture<Trace>, "Invalid viewport swizzles do not record a partial change") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto setter = m.Lookup("nvnCommandBufferSetViewportSwizzles");
    REQUIRE(m.arena->Write(kBuilder, std::array<u32, 4>{0, 2, 4, 6}));
    m.Run(setter, {kCommand, 1, 1, kBuilder});
    CHECK(m.error == Error::Unsupported);
    m.Run(setter, {kCommand, 0, 2, kBuilder});
    CHECK(m.error == Error::Unsupported);
    m.Run(setter, {kCommand, 0, 1, 0});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Write(kBuilder, std::array<u32, 4>{0, 2, 4, 256}));
    m.Run(setter, {kCommand, 0, 1, kBuilder});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
}

TEST_CASE_METHOD(GraphicsFixture<Trace>,
                 "Viewport variants keep their original vertex binding across lists") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    const auto draw = [&] { m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3}); };
    const auto set = [&](std::array<u32, 4> axes) {
        REQUIRE(m.arena->Write(kBuilder, axes));
        m.Call("nvnCommandBufferSetViewportSwizzles", {kCommand, 0, 1, kBuilder});
    };
    draw();
    set({2, 0, 4, 6});
    draw();
    const auto first = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnProgramFinalize", {kProgram});
    m.Call("nvnMemoryPoolFinalize", {kShaders});
    Submit(first);
    REQUIRE_FALSE(m.error);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    set({1, 2, 4, 6});
    draw();
    m.trace.reject_program = true;
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE(m.error == Error::Unsupported);
    m.trace.reject_program = false;
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    draw();
    set({0, 2, 4, 6});
    draw();
    set({2, 0, 4, 6});
    draw();
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Drain();
    REQUIRE(m.trace.registered.size() == 2);
    const auto& keys = m.trace.selected;
    REQUIRE(keys.size() == 5);
    CHECK(keys == std::vector{keys[0], keys[1], keys[1], keys[0], keys[1]});
    const auto& plain = m.trace.registered.at(keys[0]);
    const auto& swapped = m.trace.registered.at(keys[1]);
    CHECK(plain[0] != swapped[0]);
    CHECK(plain[1] == swapped[1]);
}

struct PatchFixture : GraphicsFixture<Trace> {
    static constexpr u64 kEvaluation = kData + 0x6000, kModule = kReadStorage + 1024;

    PatchFixture() {
        m.trace.tessellation = true;
        const auto gpu = m.Call("nvnMemoryPoolGetBufferAddress", {kShaders});
        REQUIRE(m.arena->Write(kPairs + 32, std::array{gpu + 1024, kEvaluation}));
        REQUIRE(m.arena->Write(kEvaluation, std::array<u32, 5>{0x98761234, 1, 8, 0x120, 0xb}));
        REQUIRE(m.arena->Write(kEvaluation + 0x700, std::array<u32, 6>{512, 512, 48, 0, 0, 4}));
        REQUIRE(m.arena->Write(kEvaluation + 0x738, std::array<u32, 4>{4, 0x202, 0, 0x900}));
        REQUIRE(m.arena->Write(kModule + 48, 0xc61u));
        constexpr std::array evaluation{kSchedule, Mov(0, 1),      Mov(1, 2),      Mov(2, 0),
                                        kSchedule, Mov(3, 1),      Position(0, 0), Position(1, 1),
                                        kSchedule, Position(2, 2), Position(3, 3), kExit};
        REQUIRE(m.arena->Write(kModule + 128, evaluation));
        REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 3, kPairs}) == 1);
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
    }

    void Draw(u32 topology = 14) { m.Call("nvnCommandBufferDrawArrays", {kCommand, topology, 0, 12}); }

    void Swizzle(std::array<u32, 4> axes) {
        REQUIRE(m.arena->Write(kBuilder, axes));
        m.Call("nvnCommandBufferSetViewportSwizzles", {kCommand, 0, 1, kBuilder});
    }
};

TEST_CASE_METHOD(PatchFixture, "Only the final pre-raster stage follows the viewport across patch draws") {
    Target(kFirst);
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Draw(4);
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 16});
    m.Call("nvnCommandBufferSetPatchSize", {kCommand, 3});
    Draw();
    REQUIRE(m.arena->Write(kBuilder, std::array{2.f, 4.f}));
    m.Call("nvnCommandBufferSetInnerTessellationLevels", {kCommand, kBuilder});
    REQUIRE(m.arena->Write(kBuilder, std::array{3.f, 5.f, 7.f, 9.f}));
    m.Call("nvnCommandBufferSetOuterTessellationLevels", {kCommand, kBuilder});
    m.Call("nvnCommandBufferSetPatchSize", {kCommand, 4});
    Swizzle({2, 0, 4, 6});
    Draw();
    const auto first = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnProgramFinalize", {kProgram});
    m.Call("nvnMemoryPoolFinalize", {kShaders});
    REQUIRE(m.arena->Write(kModule + 128, u64{}));
    Submit(first);
    REQUIRE_FALSE(m.error);

    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    Swizzle({1, 2, 4, 6});
    m.Call("nvnCommandBufferSetPatchSize", {kCommand, 6});
    m.Call("nvnCommandBufferSetOuterTessellationLevels", {kCommand, kBuilder});
    Draw();
    m.trace.reject_program = true;
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE(m.error == Error::Unsupported);
    m.trace.reject_program = false;

    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    Draw();
    REQUIRE(m.arena->Write(kBuilder, std::array{6.f, 8.f, 10.f, 12.f}));
    m.Call("nvnCommandBufferSetOuterTessellationLevels", {kCommand, kBuilder});
    Draw();
    m.Call("nvnCommandBufferBindProgram", {kCommand, 0, 16});
    Draw(4);
    Swizzle({0, 2, 4, 6});
    Draw(4);
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Drain();
    const auto& trace = m.trace;
    REQUIRE(trace.patch_sizes == std::vector<u32>{0, 3, 4, 4, 4, 0, 0});
    const auto levels = [&](std::size_t i) {
        std::array<f32, 6> values;
        std::memcpy(values.data(), trace.pushes.at(i).data() + 14, sizeof(values));
        return values;
    };
    CHECK(levels(1) == std::array{1.f, 1.f, 1.f, 1.f, 1.f, 1.f});
    CHECK(levels(2) == std::array{2.f, 4.f, 3.f, 5.f, 7.f, 9.f});
    CHECK(levels(3) == levels(2));
    CHECK(levels(4) == std::array{2.f, 4.f, 6.f, 8.f, 10.f, 12.f});
    const auto& keys = trace.selected;
    REQUIRE(keys.size() == 7);
    REQUIRE(keys == std::vector{keys[0], keys[1], keys[2], keys[2], keys[2], keys[5], keys[0]});
    const auto& plain = trace.registered.at(keys[0]);
    const auto& patch = trace.registered.at(keys[1]);
    const auto& swapped = trace.registered.at(keys[2]);
    const auto& restored = trace.registered.at(keys[5]);
    REQUIRE(plain.size() == 2);
    REQUIRE(patch.size() == 3);
    REQUIRE(swapped.size() == 3);
    REQUIRE(restored.size() == 2);
    CHECK(patch[0] != plain[0]);
    CHECK(patch[0] == swapped[0]);
    CHECK(patch[1] != swapped[1]);
    CHECK(restored[0] != plain[0]);
    CHECK(restored[0] != patch[0]);
    CHECK(plain[1] == patch[2]);
    CHECK(plain[1] == swapped[2]);
    CHECK(plain[1] == restored[1]);
}

TEST_CASE_METHOD(PatchFixture, "Evaluation uniforms follow the NVN stage rather than the descriptor set") {
    constexpr u64 load = 0x4c98078000070000 | (4ull << 34);
    REQUIRE(m.arena->Write(kModule + 136, load));
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 3, kPairs}) == 1);
    Target(kFirst);
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 19});
    m.Call("nvnCommandBufferSetPatchSize", {kCommand, 3});
    m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 3, 1, kGpu + 0x3000, 16});
    m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 4, 1, kGpu + 0x4000, 16});
    Draw();
    m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 4, 1, kGpu + 0x5000, 16});
    Swizzle({2, 0, 4, 6});
    Draw();
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Drain();
    REQUIRE(m.trace.draw_buffers.size() == 2);
    CHECK(m.trace.draw_buffers[0].offset == 0x4000);
    CHECK(m.trace.draw_buffers[1].offset == 0x5000);
}

TEST_CASE_METHOD(PatchFixture, "Unavailable evaluation stages never record a partial program") {
    const auto bind = m.Lookup("nvnCommandBufferBindProgram");
    m.trace.tessellation = false;
    m.Run(bind, {kCommand, kProgram, 19});
    CHECK(m.error == Error::Unsupported);
    m.trace.tessellation = true;
    REQUIRE(m.arena->Write(kModule + 128, u64{}));
    m.Run(bind, {kCommand, kProgram, 19});
    CHECK(m.error == Error::InvalidState);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
}

TEST_CASE_METHOD(PatchFixture, "Invalid patch configurations reject the entire submission") {
    Target(kFirst);
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Draw(4);
    SECTION("missing evaluation") {
        m.Call("nvnCommandBufferSetPatchSize", {kCommand, 3});
        Draw();
    }
    SECTION("missing size") {
        m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 16});
        Draw();
    }
    SECTION("conservative rasterization") {
        m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 16});
        m.Call("nvnCommandBufferSetPatchSize", {kCommand, 3});
        m.Call("nvnCommandBufferSetConservativeRasterEnable", {kCommand, 1});
        Draw();
    }
    SECTION("wrong topology") {
        m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 16});
        m.Call("nvnCommandBufferSetPatchSize", {kCommand, 3});
        Draw(4);
    }
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    CHECK(m.error == Error::InvalidState);
    CHECK(m.trace.registered.empty());
    CHECK(m.trace.draws.empty());
}

TEST_CASE_METHOD(GraphicsFixture<Trace>, "Unsupported fragment requirements never record the vertex prefix") {
    SECTION("Driver bank zero") {
        constexpr std::array fragment{kSchedule, u64{0x4c98078000170001}, kExit};
        REQUIRE(m.arena->Write(kReadStorage + 512 + 128, fragment));
    }
    SECTION("Early fragment tests") {
        REQUIRE(m.arena->Write(kControl + 0x1000 + 0x718, u32{1}));
    }
    SECTION("Subroutine linkage") {
        REQUIRE(m.arena->Write(kControl + 0x1000 + 0x7c0, u32{1}));
    }
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Run(m.Lookup("nvnCommandBufferBindProgram"), {kCommand, kProgram, 3});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
    CHECK(m.trace.registered.empty());
}

TEST_CASE("Pool retirement invalidates open image records and rejects new stale targets") {
    Machine m;
    CreateTargets(m);
    m.Call("nvnCommandBufferAddCommandMemory", {kCommand, kPool, 0, 0});
    std::memcpy(m.arena->Base() + kBuilder, &kFirst, sizeof(kFirst));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    m.Call("nvnMemoryPoolFinalize", {kPool});
    m.Run(m.Lookup("nvnCommandBufferEndRecording"), {kCommand});
    CHECK(m.error == Error::InvalidMemory);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Run(m.Lookup("nvnCommandBufferSetRenderTargets"), {kCommand, 1, kBuilder});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
}

TEST_CASE("Shader lookup requires a live shader pool and pins only the resolved backing") {
    Machine m;
    m.Start();
    m.Initialize();
    auto& resources = m.guest.Storage();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    for (auto flags : {0x22u, 0x4au}) {
        m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, flags});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
        CHECK_FALSE(resources.Shader(kGpu, 4));
        m.Call("nvnMemoryPoolFinalize", {kPool});
    }
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x62});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    CHECK_FALSE(resources.Shader(kGpu - 1, 1));
    CHECK_FALSE(resources.Shader(kGpu, 0));
    CHECK_FALSE(resources.Shader(kGpu + 0xfffc, 5));
    CHECK_FALSE(resources.Shader(kGpu + 4, ~u64{}));
    m.trace.unavailable = true;
    CHECK_FALSE(resources.Shader(kGpu, 1));
    m.trace.unavailable = false;
    m.trace.generation = 7;
    auto code = resources.Shader(kGpu + 0xfffc, 4);
    REQUIRE(code);
    CHECK(code->value.pool.description.storage.address == kStorage);
    CHECK(code->value.range == BufferRange{code->value.pool.id, 0xfffc, 4, 7});
    m.Call("nvnMemoryPoolFinalize", {kPool});
    CHECK_FALSE(resources.Shader(kGpu, 4));
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kReadStorage, 0x10000});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    auto replacement = resources.Shader(kGpu, 4);
    REQUIRE(replacement);
    CHECK(replacement->value.pool.id != code->value.pool.id);
    CHECK(replacement->value.pool.description.storage.address == kReadStorage);
    code.reset();
    CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
}

TEST_CASE("Virtual buffer pages resolve checked physical slices in request order") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr u64 page = 0x10000, physical = kFirst, virt = kSecond;
    m.trace.pool_spacing = 4 * page;
    const auto pool = [&](u64 object, u64 storage, u64 size, u64 flags) {
        m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
        m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, storage, size});
        m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, flags});
        return m.Call("nvnMemoryPoolInitialize", {object, kBuilder});
    };
    CHECK(pool(virt, 0, page, 0x21) == 0);
    CHECK(pool(virt, kStorage, page, 0x221) == 0);
    CHECK(pool(virt, 0, page - 1, 0x221) == 0);
    CHECK(pool(virt, 0, page, 0x222) == 0);
    CHECK(pool(virt, 0, page, 0x321) == 0);
    CHECK(pool(physical, kStorage, page, 0x122) == 0);
    REQUIRE(pool(physical, kStorage, 2 * page, 0x10a) == 1);
    REQUIRE(pool(virt, 0, 3 * page, 0x221) == 1);
    m.Call("nvnDeviceGetInteger", {kDevice, 0x3a, kBuilder});
    CHECK(m.arena->Read<u32>(kBuilder) == page);
    CHECK(m.Call("nvnMemoryPoolMap", {physical}) == kStorage);
    CHECK(m.Call("nvnMemoryPoolMap", {virt}) == 0);
    CHECK(m.Call("nvnMemoryPoolGetSize", {virt}) == 3 * page);
    const auto base = m.Call("nvnMemoryPoolGetBufferAddress", {virt});
    REQUIRE(base % page == 0);
    auto& resources = m.guest.Storage();
    CHECK_FALSE(resources.Buffer(base, 1));
    CHECK_FALSE(resources.Buffer(kGpu, 1));
    CHECK_FALSE(resources.IndexRange(base));
    CHECK_FALSE(resources.IndexRange(kGpu));
    constexpr auto map = "nvnMemoryPoolMapVirtual";
    using Request = std::array<u64, 5>;
    const auto apply = [&](Request request) {
        std::memcpy(m.arena->Base() + kBuilder, request.data(), sizeof(request));
        return m.Call(map, {virt, 1, kBuilder});
    };
    for (auto request :
         {Request{physical, 1, 0, page}, Request{physical, 0, 1, page}, Request{physical, 0, 0, page + 1},
          Request{physical, 0, 0, 0}, Request{physical, 0, 0, ~u64{}}, Request{physical, 2 * page, 0, page},
          Request{physical, 0, 3 * page, page}, Request{physical, -page, 0, page},
          Request{physical, 0, -page, page}, Request{virt, 0, 0, page}}) {
        CHECK(apply(request) == 0);
        CHECK_FALSE(resources.Buffer(base, 1));
    }
    m.Run(m.Lookup(map), {virt, 1, kStack - 32});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(m.Lookup(map), {virt, ~u64{}, kBuilder});
    CHECK(m.error == Error::LimitExceeded);
    m.Run(m.Lookup(map), {physical, 1, kBuilder});
    CHECK(m.error == Error::InvalidObject);
    const Request tiled{physical, 0, 0, page, 0x1fe};
    std::memcpy(m.arena->Base() + kBuilder, tiled.data(), sizeof(tiled));
    m.Run(m.Lookup(map), {virt, 1, kBuilder});
    CHECK(m.error == Error::Unsupported);
    CHECK_FALSE(resources.Buffer(base, 1));
    const std::array requests{Request{physical, 0, page, 2 * page}, Request{physical, 0, 3 * page, page}};
    std::memcpy(m.arena->Base() + kBuilder, requests.data(), sizeof(requests));
    CHECK(m.Call(map, {virt, 2, kBuilder}) == 0);
    REQUIRE(resources.Buffer(base + page, 2 * page));
    CHECK_FALSE(resources.Buffer(base + page - 1, 2));
    CHECK_FALSE(resources.Buffer(base + 3 * page - 1, 2));
    REQUIRE(apply({physical, page, 0, page}) == 1);
    const auto alias = resources.Buffer(base + 256, 1024);
    REQUIRE(alias);
    CHECK(alias->value == BufferRange{PoolId{1}, page + 256, 1024, 1});
    const auto tail = resources.IndexRange(base + page - 2);
    REQUIRE(tail);
    CHECK(tail->value == BufferRange{PoolId{1}, 2 * page - 2, 2, 1});
    CHECK_FALSE(resources.Shader(base, 4));
    CHECK_FALSE(resources.Buffer(base + page - 1, 2));
    REQUIRE(apply({0, 0, page, page}) == 1);
    CHECK_FALSE(resources.Buffer(base + page, 1));
    CHECK_FALSE(resources.IndexRange(base + page));
    REQUIRE(resources.Buffer(base + 2 * page, page));
    CHECK(resources.Buffer(base + 2 * page, page)->value.offset == page);
    REQUIRE(apply({physical, 0, page, page}) == 1);
    CHECK(resources.Buffer(base + page, 2 * page));
    REQUIRE(resources.IndexRange(base + page));
    CHECK(resources.IndexRange(base + page)->value.size == 2 * page);
    m.Call("nvnMemoryPoolFinalize", {physical});
    CHECK_FALSE(resources.Buffer(base, 1));
    CHECK_FALSE(resources.IndexRange(base));
    CHECK(apply({physical, 0, 0, page}) == 0);
    REQUIRE(pool(physical, kStorage, 2 * page, 0x10a) == 1);
    CHECK_FALSE(resources.Buffer(base, 1));
    REQUIRE(apply({physical, 0, 0, page}) == 1);
    REQUIRE(resources.Buffer(base, 1));
    CHECK(resources.Buffer(base, 1)->value.pool != alias->value.pool);
    REQUIRE(resources.IndexRange(base));
    CHECK(resources.IndexRange(base)->value.pool != tail->value.pool);
    CHECK(tail->owner == alias->owner);
    constexpr auto other = 0x100000;
    REQUIRE(m.arena->Map(other, 3 * page, T::Normal, P::ReadWrite).Ok());
    REQUIRE(pool(kPool, other, 3 * page, 0x10c) == 1);
    REQUIRE(apply({kPool, 0, 0, 3 * page}) == 1);
    REQUIRE(apply({physical, 0, page, page}) == 1);
    REQUIRE(resources.Buffer(base, page));
    REQUIRE(resources.Buffer(base + page, page));
    REQUIRE(resources.Buffer(base + 2 * page, page));
    CHECK(resources.Buffer(base, page)->value.offset == 0);
    CHECK(resources.Buffer(base + page, page)->value.offset == 0);
    CHECK(resources.Buffer(base + 2 * page, page)->value.offset == 2 * page);
    CHECK_FALSE(resources.Buffer(base, 3 * page));
    REQUIRE(resources.IndexRange(base));
    CHECK(resources.IndexRange(base)->value.size == page);
    REQUIRE(apply({kPool, page, page, page}) == 1);
    REQUIRE(resources.Buffer(base, 3 * page));
    REQUIRE(resources.IndexRange(base));
    CHECK(resources.IndexRange(base)->value.size == 3 * page);
    m.Call("nvnMemoryPoolFinalize", {virt});
    CHECK_FALSE(resources.Buffer(base, 1));
    m.Call("nvnMemoryPoolFinalize", {kPool});
    CHECK(m.arena->Unmap(other, 3 * page).Ok());
}

constexpr u64 kEvent = kSync + 0x100;
constexpr u64 kWord = kStorage + 4092;

void MakeEvent(Machine& m) {
    m.Start();
    m.Initialize();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    m.Call("nvnEventBuilderSetDefaults", {kBuilder});
    m.Call("nvnEventBuilderSetStorage", {kBuilder, kPool, 4092});
    REQUIRE(m.Call("nvnEventInitialize", {kEvent, kBuilder}) == 1);
}

TEST_CASE("An event aliases exactly one checked pool word and rejects stale storage") {
    Machine m;
    MakeEvent(m);
    const auto output = kEvent + 0x100;
    REQUIRE(m.arena->Write(output, ~u64{}));
    CHECK(m.Call("nvnEventBuilderGetStorage", {kBuilder, output}) == kPool);
    CHECK(m.arena->Read<u64>(output) == 4092);
    CHECK(m.Call("nvnEventBuilderGetMemoryPool", {kBuilder}) == kPool);
    CHECK(m.Call("nvnEventBuilderGetMemoryOffset", {kBuilder}) == 4092);
    m.Run(m.Lookup("nvnEventBuilderGetStorage"), {kBuilder, kCode});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Write(kWord - 4, std::array<u32, 3>{17, 0xffffffff, 21}));
    CHECK(m.Call("nvnEventGetValue", {kEvent}) == 0xffffffff);
    m.Call("nvnEventSignal", {kEvent, 1, 2});
    CHECK(m.arena->Read<u32>(kWord) == 1);
    m.Run(m.Lookup("nvnEventSignal"), {kEvent, 2, 10});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.arena->Read<u32>(kWord) == 1);
    m.Call("nvnEventSignal", {kEvent, 0, 88});
    CHECK(m.arena->Read<u32>(kWord - 4) == 17);
    CHECK(m.arena->Read<u32>(kWord) == 88);
    CHECK(m.arena->Read<u32>(kWord + 4) == 21);
    m.Call("nvnEventBuilderSetDefaults", {kBuilder});
    CHECK(m.Call("nvnEventBuilderGetMemoryPool", {kBuilder}) == 0);
    CHECK(m.Call("nvnEventGetMemoryPool", {kEvent}) == kPool);
    CHECK(m.Call("nvnEventGetMemoryOffset", {kEvent}) == 4092);
    m.Call("nvnEventFinalize", {kEvent});
    CHECK(m.Call("nvnEventInitialize", {kEvent, kBuilder}) == 0);
    for (u64 offset : std::array<u64, 4>{~u64{3}, 1, 0xfffe, 0x10000}) {
        m.Call("nvnEventBuilderSetStorage", {kBuilder, kPool, offset});
        CHECK(m.Call("nvnEventInitialize", {kEvent, kBuilder}) == 0);
    }
    m.Call("nvnEventBuilderSetStorage", {kBuilder, kPool, 0xfffc});
    REQUIRE(m.Call("nvnEventInitialize", {kEvent, kBuilder}) == 1);
    m.Call("nvnMemoryPoolFinalize", {kPool});
    m.Run(m.Lookup("nvnEventGetValue"), {kEvent});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnEventFinalize", {kEvent});
    CHECK(m.Call("nvnEventInitialize", {kEvent, kBuilder}) == 0);
}

TEST_CASE("Recorded event operations are ordered, reusable and retain submitted storage") {
    Machine m;
    MakeEvent(m);
    m.Call("nvnCommandBufferAddCommandMemory", {kCommand, kPool, 0x4000, 4096});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSignalEvent", {kCommand, kEvent, 1, 2, 0, 3});
    m.Call("nvnCommandBufferWaitEvent", {kCommand, kEvent, 1, 0xffffffff});
    m.Call("nvnCommandBufferSignalEvent", {kCommand, kEvent, 0, 2, 0, 7});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 72);
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnQueueFlush", {kQueue});
    REQUIRE(m.trace.issued.size() == 1);
    CHECK(m.arena->Read<u32>(kWord) == 0);
    m.Call("nvnEventSignal", {kEvent, 0, 0xffffffff});
    const auto prefix = m.trace.NextCompletion();
    REQUIRE(prefix);
    m.pins.emplace(*m.arena);
    REQUIRE(m.guest.Complete(*prefix));
    CHECK_FALSE(m.guest.Complete(*prefix));
    m.pins.reset();
    CHECK(m.arena->Read<u32>(kWord) == 2);
    m.Drain();
    CHECK(m.arena->Read<u32>(kWord) == 7);
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, list});
    m.Call("nvnEventFinalize", {kEvent});
    m.Call("nvnMemoryPoolFinalize", {kPool});
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    m.Drain();
    CHECK(m.trace.completed.size() == 4);
    CHECK(m.arena->Read<u32>(kWord) == 7);
    CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
}

TEST_CASE("A stale event or unsupported signal cannot publish a prefix") {
    Machine m;
    MakeEvent(m);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    for (auto signal : std::array<std::array<u64, 8>, 3>{
             {{kCommand, kEvent, 0, 1}, {kCommand, kEvent, 0, 2, 1}, {kCommand, kEvent, 2, 2}}}) {
        m.Run(m.Lookup("nvnCommandBufferSignalEvent"), signal);
        CHECK(m.error == Error::Unsupported);
    }
    m.Run(m.Lookup("nvnCommandBufferWaitEvent"), {kCommand, kEvent, 2, 7});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnCommandBufferBarrier", {kCommand, 1});
    m.Call("nvnCommandBufferSignalEvent", {kCommand, kEvent, 1, 2, 0, 1});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnEventFinalize", {kEvent});
    REQUIRE(m.Call("nvnEventInitialize", {kEvent, kBuilder}) == 1);
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    CHECK(m.error == Error::InvalidState);
    m.Drain();
    CHECK(m.trace.issued.empty());
    CHECK(m.trace.barriers == 0);
    CHECK(m.arena->Read<u32>(kWord) == 0);
}

TEST_CASE("A wait gates only its suffix and observes the producer's completed word") {
    Machine m;
    MakeEvent(m);
    constexpr auto producer = kQueue + 0x2000;
    m.Call("nvnQueueBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnQueueBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnQueueInitialize", {producer, kBuilder}) == 1);
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    m.Call("nvnEventSignal", {kEvent, 0, 7});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBarrier", {kCommand, 1});
    m.Call("nvnCommandBufferWaitEvent", {kCommand, kEvent, 0, 9});
    m.Call("nvnCommandBufferBarrier", {kCommand, 1});
    const auto submit = [&](u64 queue) {
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        REQUIRE(m.arena->Write(kBuilder, list));
        m.Call("nvnQueueSubmitCommands", {queue, 1, kBuilder});
    };
    submit(kQueue);
    m.Call("nvnQueueFenceSync", {kQueue, kSync});
    m.Drain();
    REQUIRE(m.trace.barriers == 1);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 2);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSignalEvent", {kCommand, kEvent, 0, 2, 0, 9});
    submit(producer);
    m.Call("nvnQueueFlush", {producer});
    REQUIRE(m.trace.issued.size() == 1);
    CHECK(m.trace.issued.front().queue != m.trace.completed.front().queue);
    CHECK(m.Call("nvnEventGetValue", {kEvent}) == 7);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 2);
    m.Drain();
    CHECK(m.trace.barriers == 2);
    CHECK(m.Call("nvnEventGetValue", {kEvent}) == 9);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 0);
}

TEST_CASE("Lost event memory stops replay before a wait issues or a signal retires") {
    for (bool signal : {false, true}) {
        CAPTURE(signal);
        Machine m;
        m.trace.keep_pins = false;
        MakeEvent(m);
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        if (signal) {
            m.Call("nvnCommandBufferSignalEvent", {kCommand, kEvent, 0, 2, 0, 9});
        } else {
            m.Call("nvnCommandBufferWaitEvent", {kCommand, kEvent, 0, 0});
        }
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        REQUIRE(m.arena->Write(kBuilder, list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
        REQUIRE(m.arena->Unmap(kStorage, 0x10000).Ok());
        m.pins.emplace(*m.arena);
        if (signal) {
            REQUIRE((m.guest.Pump() == 1u));
            const auto done = m.trace.NextCompletion();
            REQUIRE(done);
            CHECK_FALSE(m.guest.Complete(*done));
        } else {
            CHECK_FALSE(m.guest.Pump());
            CHECK(m.trace.issued.empty());
        }
        CHECK_FALSE(m.guest.Pump());
        Frame<u64> frame{{kQueue}};
        CHECK_FALSE(m.guest.Invoke(Function::QueueFinish, frame));
    }
}

struct Screen final : WindowSystem {
    static constexpr u64 kNative = kData + 0x7000;
    i32 binder = 7;
    std::vector<PresentCall> shown;

    std::optional<i32> ResolveWindow(Memory, u64 native) const override {
        if (native != kNative) {
            return {};
        }
        return binder;
    }

    bool Present(i32 id, const PresentCall& call) override {
        if (id != binder) {
            return false;
        }
        shown.push_back(call);
        return true;
    }
};

constexpr u64 kWindow = kData + 0xa000, kIndex = kWindow + 0x400, kList = kWindow + 0x500;

void BuildWindow(Machine& m, u64 device, std::array<u64, 2> textures) {
    REQUIRE(m.arena->Write(kList, textures));
    m.Call("nvnWindowBuilderSetDefaults", {kBuilder});
    m.Call("nvnWindowBuilderSetDevice", {kBuilder, device});
    m.Call("nvnWindowBuilderSetNativeWindow", {kBuilder, Screen::kNative});
    m.Call("nvnWindowBuilderSetTextures", {kBuilder, 2, kList});
    REQUIRE(m.arena->Write(kList, std::array<u64, 2>{}));
    CHECK(m.Call("nvnWindowBuilderGetTexture", {kBuilder, 1}) == textures[1]);
    CHECK(m.Call("nvnWindowBuilderGetNumTextures", {kBuilder}) == 2);
    CHECK(m.Call("nvnWindowBuilderGetDevice", {kBuilder}) == device);
    CHECK(m.Call("nvnWindowBuilderGetNativeWindow", {kBuilder}) == Screen::kNative);
}

TEST_CASE("Window rotation and pins follow completed queue markers, not guest object lifetimes") {
    Screen screen;
    Machine m{&screen};
    CreateTargets(m);
    BuildWindow(m, kDevice, {kFirst, kSecond});
    const auto initialize = m.Lookup("nvnWindowInitialize");
    m.Call("nvnWindowBuilderSetPresentInterval", {kBuilder, 2});
    CHECK(m.Call("nvnWindowBuilderGetPresentInterval", {kBuilder}) == 2);
    m.Run(initialize, {kWindow, kBuilder});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnWindowBuilderSetPresentInterval", {kBuilder, 1});
    REQUIRE(m.Call("nvnWindowInitialize", {kWindow, kBuilder}) == 1);
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnMemoryPoolFinalize", {kPool});
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    SECTION("The last live window blocks device teardown even after VI closes") {
        m.Call("nvnCommandBufferFinalize", {kCommand});
        m.Call("nvnQueueFinalize", {kQueue});
        ++screen.binder;
        m.Run(m.Lookup("nvnDeviceFinalize"), {kDevice});
        REQUIRE(m.error == Error::InvalidState);
        m.Call("nvnWindowFinalize", {kWindow});
        CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
        m.Call("nvnDeviceFinalize", {kDevice});
        return;
    }
    const auto acquire = m.Lookup("nvnWindowAcquireTexture");
    m.Run(acquire, {kWindow, kSync, kIndex});
    CHECK(m.error == Error::InvalidObject);
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    m.Run(acquire, {kWindow, kSync, kStack - 2});
    CHECK(m.error == Error::InvalidMemory);
    CHECK(m.Call("nvnWindowAcquireTexture", {kWindow, kSync, kIndex}) == 0);
    CHECK(m.arena->Read<u32>(kIndex) == 0);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 0);
    CHECK(m.Call("nvnQueueWaitSync", {kQueue, kSync}) == 1);
    m.Run(m.Lookup("nvnQueuePresentTexture"), {kQueue, kWindow, 1});
    CHECK(m.error == Error::InvalidState);
    CHECK(m.Call("nvnQueueAcquireTexture", {kQueue, kWindow, kIndex}) == 0);
    CHECK(m.arena->Read<u32>(kIndex) == 1);
    m.Run(acquire, {kWindow, 0, kIndex});
    CHECK(m.error == Error::InvalidState);
    Frame<u64> frame{{kQueue, kWindow, 0}};
    m.pins.emplace(*m.arena);
    auto result = m.guest.Invoke(Function::QueuePresentTexture, frame);
    m.pins.reset();
    REQUIRE(result);
    REQUIRE(*result);
    REQUIRE((m.guest.Pump() == 1u));
    CHECK(screen.shown.empty());
    CHECK_FALSE(m.guest.Resume(**result, frame, false));
    m.Run(m.Lookup("nvnWindowFinalize"), {kWindow});
    CHECK(m.error == Error::InvalidState);
    const auto completed = m.trace.NextCompletion();
    REQUIRE(completed);
    SECTION("Only the same VI opening may receive a queued image") {
        ++screen.binder;
        CHECK_FALSE(m.guest.Complete(*completed));
        CHECK_FALSE(m.guest.Resume(**result, frame, false));
        CHECK(screen.shown.empty());
    }
    SECTION("Lost storage is not displayed") {
        m.trace.unavailable = true;
        CHECK_FALSE(m.guest.Complete(*completed));
        CHECK(screen.shown.empty());
    }
    SECTION("Completion refreshes the generation and frees exactly one slot") {
        m.trace.generation = 8;
        REQUIRE(m.guest.Complete(*completed));
        REQUIRE(m.guest.Resume(**result, frame, false));
        REQUIRE(screen.shown.size() == 1);
        CHECK(screen.shown.front().image.storage.generation == 8);
        CHECK(screen.shown.front().image.storage.offset == 0);
        CHECK(m.Call("nvnWindowAcquireTexture", {kWindow, 0, kIndex}) == 0);
        CHECK(m.arena->Read<u32>(kIndex) == 0);
        m.Call("nvnQueuePresentTexture", {kQueue, kWindow, 1});
        REQUIRE(screen.shown.size() == 2);
        CHECK(screen.shown.back().image.storage.offset == 4096);
        m.Call("nvnWindowFinalize", {kWindow});
        CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
        m.Run(acquire, {kWindow, 0, kIndex});
        CHECK(m.error == Error::InvalidObject);
    }
}

TEST_CASE("An A64 window builder keeps three named textures without needing a display") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr std::array named{kFirst, kSecond, kSecond + 0x200};
    REQUIRE(m.arena->Write(kList, named));
    m.Call("nvnWindowBuilderSetDefaults", {kBuilder});
    m.Call("nvnWindowBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnWindowBuilderSetNativeWindow", {kBuilder, Screen::kNative});
    m.Call("nvnWindowBuilderSetTextures", {kBuilder, named.size(), kList});
    m.Call("nvnWindowBuilderSetPresentInterval", {kBuilder, 2});
    m.Call("nvnWindowBuilderSetNumActiveTextures", {kBuilder, 2});
    CHECK(m.Call("nvnWindowBuilderGetDevice", {kBuilder}) == kDevice);
    CHECK(m.Call("nvnWindowBuilderGetNativeWindow", {kBuilder}) == Screen::kNative);
    CHECK(m.Call("nvnWindowBuilderGetNumTextures", {kBuilder}) == named.size());
    for (u32 i = 0; i < named.size(); ++i) {
        CHECK(m.Call("nvnWindowBuilderGetTexture", {kBuilder, i}) == named[i]);
    }
    CHECK(m.Call("nvnWindowBuilderGetPresentInterval", {kBuilder}) == 2);
    CHECK(m.Call("nvnWindowBuilderGetNumActiveTextures", {kBuilder}) == 2);
}

TEST_CASE("A64 window changes affect future acquisitions and presentations only") {
    Screen screen;
    Machine m{&screen};
    CreateTargets(m);
    BuildWindow(m, kDevice, {kFirst, kSecond});
    REQUIRE(m.Call("nvnWindowInitialize", {kWindow, kBuilder}) == 1);
    CHECK(m.Call("nvnWindowGetNativeWindow", {kWindow}) == Screen::kNative);
    CHECK(m.Call("nvnWindowGetNumTextures", {kWindow}) == 2);
    const auto crop = [&] {
        m.Call("nvnWindowGetCrop", {kWindow, kList});
        return m.arena->Read<std::array<i32, 4>>(kList);
    };
    CHECK(crop() == std::array{0, 0, 0, 0});
    for (u32 i : {0u, 1u}) {
        REQUIRE(m.Call("nvnQueueAcquireTexture", {kQueue, kWindow, kIndex}) == 0);
        REQUIRE(m.arena->Read<u32>(kIndex) == i);
        m.Call("nvnQueuePresentTexture", {kQueue, kWindow, i});
    }
    REQUIRE(screen.shown.size() == 2);
    CHECK(screen.shown.back().interval == 1);
    CHECK(screen.shown.back().crop.width == 8);
    CHECK(screen.shown.back().crop.height == 6);
    SECTION("Shrinking the rotation does not revoke a previously acquired slot") {
        for (u32 i : {0u, 1u}) {
            REQUIRE(m.Call("nvnQueueAcquireTexture", {kQueue, kWindow, kIndex}) == 0);
            REQUIRE(m.arena->Read<u32>(kIndex) == i);
        }
        m.Call("nvnWindowSetNumActiveTextures", {kWindow, 1});
        m.Call("nvnQueuePresentTexture", {kQueue, kWindow, 1});
        m.Run(m.Lookup("nvnQueueAcquireTexture"), {kQueue, kWindow, kIndex});
        CHECK(m.error == Error::InvalidState);
        m.Call("nvnQueuePresentTexture", {kQueue, kWindow, 0});
        m.Call("nvnWindowSetNumActiveTextures", {kWindow, 0});
        CHECK(m.Call("nvnWindowGetNumActiveTextures", {kWindow}) == 2);
        return;
    }
    m.Call("nvnWindowSetNumActiveTextures", {kWindow, 1});
    CHECK(m.Call("nvnWindowGetNumActiveTextures", {kWindow}) == 1);
    m.Call("nvnWindowSetNumActiveTextures", {kWindow, 2});
    CHECK(m.Call("nvnWindowGetNumActiveTextures", {kWindow}) == 2);
    m.Call("nvnWindowSetPresentInterval", {kWindow, 2});
    CHECK(m.Call("nvnWindowGetPresentInterval", {kWindow}) == 2);
    m.Call("nvnWindowSetCrop", {kWindow, 2, 1, 4, 3});
    CHECK(crop() == std::array{2, 1, 4, 3});
    SECTION("Invalid rectangles and intervals preserve the last settings") {
        for (const auto args : std::array<std::array<u64, 8>, 5>{{{kWindow, ~u64{}, 0, 1, 1},
                                                                  {kWindow, 0, 0, 0, 1},
                                                                  {kWindow, 7, 0, 2, 1},
                                                                  {kWindow, 0, 4, 1, 3},
                                                                  {kWindow, 0x7fffffff, 0, 0x7fffffff, 1}}}) {
            m.Run(m.Lookup("nvnWindowSetCrop"), args);
            REQUIRE(m.error);
        }
        m.Run(m.Lookup("nvnWindowGetCrop"), {kWindow, kStack - 4});
        CHECK(m.error == Error::InvalidMemory);
        CHECK(crop() == std::array{2, 1, 4, 3});
        m.Run(m.Lookup("nvnWindowSetPresentInterval"), {kWindow, 0});
        CHECK(m.error == Error::Unsupported);
        CHECK(m.Call("nvnWindowGetPresentInterval", {kWindow}) == 2);
        return;
    }
    REQUIRE(m.Call("nvnQueueAcquireTexture", {kQueue, kWindow, kIndex}) == 0);
    REQUIRE(m.arena->Read<u32>(kIndex) == 0);
    Frame<u64> frame{{kQueue, kWindow, 0}};
    m.pins.emplace(*m.arena);
    auto result = m.guest.Invoke(Function::QueuePresentTexture, frame);
    m.pins.reset();
    REQUIRE(result);
    REQUIRE(*result);
    m.Call("nvnWindowSetPresentInterval", {kWindow, 1});
    CHECK(m.Call("nvnWindowGetPresentInterval", {kWindow}) == 1);
    m.Call("nvnWindowSetCrop", {kWindow, 0, 0, 8, 6});
    CHECK(crop() == std::array{0, 0, 8, 6});
    CHECK(screen.shown.size() == 2);
    m.Drain();
    REQUIRE(m.guest.Resume(**result, frame, false));
    REQUIRE(screen.shown.size() == 3);
    const auto& shown = screen.shown.back();
    CHECK(shown.interval == 2);
    CHECK(shown.crop.x == 2);
    CHECK(shown.crop.y == 1);
    CHECK(shown.crop.width == 4);
    CHECK(shown.crop.height == 3);
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    REQUIRE(m.Call("nvnWindowAcquireTexture", {kWindow, kSync, kIndex}) == 0);
    REQUIRE(m.arena->Read<u32>(kIndex) == 1);
    REQUIRE(m.Call("nvnSyncWait", {kSync, 10'000'000'000}) == 0);
    m.Call("nvnQueuePresentTexture", {kQueue, kWindow, 1});
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(screen.shown.size() == 4);
    CHECK(screen.shown.back().interval == 1);
    CHECK(screen.shown.back().crop.width == 8);
    CHECK(screen.shown.back().crop.height == 6);
}

TEST_CASE("Amberlith's compiled Acquire rotates a supplied window", "[.amberlith]") {
    constexpr u64 image = 0x400000, acquire = image + 0xe4320;
    constexpr u64 window = image + 0x186b7e8, device = image + 0x186ca08, target = image + 0x1871da8;
    Screen screen;
    Machine m{&screen};
    m.trace.pool_spacing = 0x10000;
    BringUp(m);
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, device});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, device});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 64, 64});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    BuildWindow(m, device, {target, kSecond});
    REQUIRE(m.Call("nvnWindowInitialize", {window, kBuilder}) == 1);
    m.calls.clear();
    REQUIRE(m.Run(acquire, {kName, kIndex, 256}) == 0);
    REQUIRE_FALSE(m.error);
    REQUIRE(m.Run(acquire, {kName, kIndex, 256}) == 1);
    REQUIRE_FALSE(m.error);
    CHECK(m.calls == std::vector{Function::QueueAcquireTexture, Function::QueueAcquireTexture});
    CHECK(screen.shown.empty());
}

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
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Run(m.Lookup("nvnSamplerPoolInitialize"), {kBuilder, kPool, 0, 64}) == kBuilder);
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Run(m.Lookup("nvnSamplerPoolSetDebugLabel"), {kBuilder, kName}) == kBuilder);
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Run(m.Lookup("nvnCommandBufferInsertDebugMarkerGraphics"), {kBuilder, 0, kName}) == kBuilder);
    CHECK(m.error == Error::Unsupported);
    const auto names = UnimplementedCalls();
    CHECK(std::ranges::any_of(names, [](auto call) { return call.name == "nvnMissingGuest"; }));
    CHECK(std::ranges::any_of(
        names, [](auto call) { return call.name == "nvnCommandBufferInsertDebugMarkerGraphics"; }));
}

TEST_CASE("Release debug queries use the guest's domain counter and never invoke callbacks", "[debug]") {
    Machine m;
    m.Start();
    CHECK(m.Call("nvnSetExternalDebuggerEnabledNVX", {1}) == 1);
    m.Initialize();
    constexpr u64 ignored = ~u64{};
    CHECK(m.Call("nvnDeviceIsExternalDebuggerAttached", {kDevice}) == 0);
    CHECK(m.Call("nvnDeviceInstallDebugCallback", {kDevice, ignored, ignored, 1}) == kDevice);
    CHECK(m.Call("nvnDeviceWalkDebugDatabase", {kDevice, 3, ignored, ignored}) == kDevice);
    CHECK(m.Call("nvnDeviceInstallDebugCallback", {kDevice, 0, 0, 0}) == kDevice);
    for (const auto* name :
         {"nvnDeviceSetAutomaticCheckpointsByDebugGroup", "nvnDeviceSetAutomaticCheckpointsEnable",
          "nvnDeviceSetAutomaticCheckpointsMask", "nvnDeviceSetAutomaticCheckpointsSamplingInterval",
          "nvnDeviceSetCheckpointCallStacksEnable", "nvnDeviceSetCheckpointMaxCallStacksDepth"}) {
        CAPTURE(name);
        const auto set = m.Lookup(name);
        CHECK(m.Run(set, {kDevice, 0}) == 1);
        CHECK_FALSE(m.error);
        CHECK(m.Run(set, {kQueue, 1}) == kQueue);
        CHECK(m.error == Error::InvalidObject);
    }
    const auto domain = m.Lookup("nvnDeviceGenerateDebugDomainId");
    CHECK(m.Run(domain, {kDevice, ignored}) == 0);
    CHECK_FALSE(m.error);
    CHECK(m.Run(domain, {kQueue, kName}) == kQueue);
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Run(domain, {kDevice, ignored}) == 1);
    CHECK_FALSE(m.error);
    m.Call("nvnCommandBufferFinalize", {kCommand});
    m.Call("nvnQueueFinalize", {kQueue});
    m.Call("nvnDeviceFinalize", {kDevice});
    m.Run(domain, {kDevice, 0});
    CHECK(m.error == Error::InvalidObject);
    m.Initialize();
    CHECK(m.Run(domain, {kDevice, 0}) == 2);
    CHECK_FALSE(m.error);
}

TEST_CASE("Release labels validate object kinds without reading strings or changing guest bytes", "[debug]") {
    Screen screen;
    Machine m{&screen};
    m.trace.pool_spacing = 0x10000;
    CreateTargets(m);
    BuildWindow(m, kDevice, {kFirst, kSecond});
    REQUIRE(m.Call("nvnWindowInitialize", {kWindow, kBuilder}) == 1);
    constexpr u64 program = kData + 0x1000, sampler = kData + 0x2000, buffer = kData + 0x3000;
    constexpr u64 textures = kData + 0x6000, samplers = textures + 0x100, backing = textures + 0x200;
    REQUIRE(m.Call("nvnProgramInitialize", {program, kDevice}) == 1);
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kReadStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {backing, kBuilder}) == 1);
    REQUIRE(m.Call("nvnTexturePoolInitialize", {textures, backing, 0x4000, 96}) == 1);
    REQUIRE(m.Call("nvnSamplerPoolInitialize", {samplers, backing, 0x6000, 64}) == 1);
    m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnSamplerInitialize", {sampler, kBuilder}) == 1);
    m.Call("nvnBufferBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnBufferBuilderSetDefaults", {kBuilder});
    m.Call("nvnBufferBuilderSetStorage", {kBuilder, kPool, 0x8000, 0x400});
    REQUIRE(m.Call("nvnBufferInitialize", {buffer, kBuilder}) == 1);
    const auto label = [&](std::string_view name, u64 object, u64 wrong) {
        CAPTURE(name);
        const auto set = m.Lookup(name);
        const auto* data = m.arena->Base() + kData;
        const std::vector<u8> before(data, data + 0x30000);
        CHECK(m.Run(set, {object, ~u64{}}) == object);
        CHECK_FALSE(m.error);
        CHECK(m.Run(set, {wrong, kName}) == wrong);
        CHECK(m.error == Error::InvalidObject);
        CHECK(std::equal(before.begin(), before.end(), data));
    };
    label("nvnDeviceSetDebugLabel", kDevice, kQueue);
    label("nvnQueueSetDebugLabel", kQueue, kDevice);
    label("nvnCommandBufferSetDebugLabel", kCommand, kQueue);
    label("nvnWindowSetDebugLabel", kWindow, kQueue);
    label("nvnSyncSetDebugLabel", kSync, kQueue);
    label("nvnMemoryPoolSetDebugLabel", kPool, textures);
    label("nvnTexturePoolSetDebugLabel", textures, samplers);
    label("nvnSamplerPoolSetDebugLabel", samplers, textures);
    label("nvnTextureSetDebugLabel", kFirst, sampler);
    label("nvnSamplerSetDebugLabel", sampler, kFirst);
    label("nvnProgramSetDebugLabel", program, buffer);
    label("nvnBufferSetDebugLabel", buffer, program);
    CHECK(m.Call("nvnBufferGetDebugID", {buffer}) == 0);
    CHECK(m.Call("nvnTextureGetDebugID", {kFirst}) == 0);
    CHECK(m.Call("nvnSamplerGetDebugID", {sampler}) == 0);
    CHECK(m.Call("nvnWindowGetNumActiveTextures", {kWindow}) == 2);
    CHECK(m.Call("nvnCommandBufferIsRecording", {kCommand}) == 0);
    CHECK(screen.shown.empty());
    m.Call("nvnMemoryPoolFinalize", {backing});
    m.Run(m.Lookup("nvnTexturePoolSetDebugLabel"), {textures, kName});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnProgramFinalize", {program});
    m.Run(m.Lookup("nvnProgramSetDebugLabel"), {program, kName});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnBufferFinalize", {buffer});
    m.Run(m.Lookup("nvnBufferGetDebugID"), {buffer});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnTextureFinalize", {kFirst});
    m.Run(m.Lookup("nvnTextureGetDebugID"), {kFirst});
    CHECK(m.error == Error::InvalidObject);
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
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Run(m.Lookup("nvnDlssParametersGetPreExposure"), {kBuilder}) == kBuilder);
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

TEST_CASE("A64 blend states copy by value, including advanced factors", "[state]") {
    Machine m;
    m.Start();
    constexpr u64 s = kStack - 8, out = kStorage;
    CHECK(m.Call("nvnBlendStateSetDefaults", {s}) == s);
    CHECK(m.arena->Read<u64>(s) == 0x480481040410);
    CHECK(m.Call("nvnBlendStateGetAdvancedPremultipliedSrc", {s}) == 1);
    CHECK(m.Call("nvnBlendStateGetAdvancedNormalizedDst", {s}) == 1);
    m.Call("nvnBlendStateSetBlendTarget", {s, 5});
    m.Call("nvnBlendStateSetBlendFunc", {s, 5, 6, 8, 0x63});
    m.Call("nvnBlendStateSetBlendEquation", {s, 3, 5});
    m.Call("nvnBlendStateSetAdvancedMode", {s, 0x2e});
    m.Call("nvnBlendStateSetAdvancedOverlap", {s, 2});
    m.Call("nvnBlendStateSetAdvancedPremultipliedSrc", {s, 0});
    m.Call("nvnBlendStateSetAdvancedNormalizedDst", {s, 0});
    CHECK(m.arena->Read<u64>(s) == 0x25d5e310182d);
    std::memcpy(m.arena->Base() + kFirst, m.arena->Base() + s, 8);
    m.Call("nvnBlendStateSetDefaults", {s});
    CHECK(m.Call("nvnBlendStateGetBlendTarget", {kFirst}) == 5);
    CHECK(m.Call("nvnBlendStateGetAdvancedMode", {kFirst}) == 0x2e);
    CHECK(m.Call("nvnBlendStateGetAdvancedOverlap", {kFirst}) == 2);
    CHECK(m.Call("nvnBlendStateGetAdvancedPremultipliedSrc", {kFirst}) == 0);
    CHECK(m.Call("nvnBlendStateGetAdvancedNormalizedDst", {kFirst}) == 0);
    m.Call("nvnBlendStateGetBlendFunc", {kFirst, out, out + 4, out + 8, out + 12});
    m.Call("nvnBlendStateGetBlendEquation", {kFirst, out + 16, out + 20});
    using Answers = std::array<u32, 6>;
    CHECK((m.arena->Read<Answers>(out) == Answers{5, 6, 8, 0x63, 3, 5}));
    m.Initialize();
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Run(m.Lookup("nvnCommandBufferBindBlendState"), {kCommand, kFirst});
    CHECK(m.error == Error::Unsupported);
}

TEST_CASE("Unrepresentable A64 state does not charge a recording or bind a prefix", "[bind-state]") {
    Machine m;
    CreateTargets(m);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto reject = [&](std::string_view name, u64 a, u64 b = 0) {
        CAPTURE(name, a, b);
        m.Run(m.Lookup("nvnCommandBuffer" + std::string{name}), {kCommand, a, b});
        CHECK(m.error == Error::Unsupported);
    };
    reject("BindVertexAttribState", 33);
    reject("BindVertexStreamState", 17);
    reject("BindVertexStreamState", 0xffffffff);
    reject("BindVertexBuffer", 16);
    reject("BindVertexBuffers", 15, 2);
    reject("BindVertexBuffers", 0x7fffffff, 1);
    constexpr auto state = kStack - 24;
    for (auto [name, bits] : {std::pair{"BindBlendState", 0x480481040411ULL},
                              {"BindBlendState", 0x480481040400ULL},
                              {"BindColorState", 0x8200ULL},
                              {"BindColorState", 0x0300ULL},
                              {"BindColorState", 0x9300ULL},
                              {"BindPolygonState", 0x3cULL},
                              {"BindPolygonState", 0x1cULL},
                              {"BindDepthStencilState", 0ULL},
                              {"BindMultisampleState", 0x4000000000001ULL},
                              {"BindMultisampleState", 0x1000000010001ULL},
                              {"BindMultisampleState", 0x201ULL},
                              {"BindMultisampleState", 0x801ULL}}) {
        REQUIRE(m.arena->Write(state, bits));
        reject(name, state);
    }
    REQUIRE(m.arena->Write(state, std::array<u32, 2>{0x22, 0xff}));
    reject("BindVertexAttribState", 2, state);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
}

TEST_CASE_METHOD(GraphicsFixture<Trace>, "Copied A64 alpha and blend commands stay on their queue",
                 "[bind-state]") {
    constexpr u64 other = kStack - 0x4000;
    m.Call("nvnQueueBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnQueueBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnQueueInitialize", {other, kBuilder}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    constexpr std::array color{0.25f, 0.5f, 0.75f, 1.f};
    REQUIRE(m.arena->Write(kBuilder, color));
    m.Call("nvnCommandBufferSetBlendColor", {kCommand, kBuilder});
    m.Call("nvnCommandBufferSetAlphaRef", {kCommand}, 0.5f);
    REQUIRE(m.arena->Write(kBuilder, 0x7300u));
    m.Call("nvnCommandBufferBindColorState", {kCommand, kBuilder});
    const auto original = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, original));
    m.Call("nvnCommandBufferCopyCommands", {kCommand, 1, kBuilder});
    const auto copy = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, original});
    Submit(copy);
    REQUIRE_FALSE(m.error);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kSecond);
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    const auto draw = m.Call("nvnCommandBufferEndRecording", {kCommand});
    Submit(draw);
    REQUIRE_FALSE(m.error);
    m.Drain();
    Submit(draw, other);
    REQUIRE_FALSE(m.error);
    m.Drain();
    REQUIRE(m.trace.graphics.size() == 2);
    const auto& inherited = m.trace.graphics[0];
    CHECK(inherited.alpha_test == Compare::GreaterEqual);
    CHECK(inherited.alpha_reference == 0.5f);
    CHECK(inherited.blend_constant == color);
    CHECK_FALSE(inherited.color.blend);
    const auto& fresh = m.trace.graphics[1];
    CHECK(fresh.alpha_test == Compare::Always);
    CHECK(fresh.alpha_reference == 0);
    CHECK(fresh.blend_constant == std::array<f32, 4>{});
}

TEST_CASE("A64 validates multisample state at consumption and rolls back the whole submission") {
    Machine m;
    CreateTargets(m);
    constexpr u64 many = kSecond + 0x200;
    m.Call("nvnTextureBuilderSetTarget", {kBuilder, 5});
    m.Call("nvnTextureBuilderSetSamples", {kBuilder, 4});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 8192});
    REQUIRE(m.Call("nvnTextureInitialize", {many, kBuilder}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto bind = [&](u64 target) {
        REQUIRE(m.arena->Write(kBuilder, target));
        m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    };
    const auto clear = [&] {
        REQUIRE(m.arena->Write(kBuilder, std::array{1.f, 0.f, 1.f, 1.f}));
        m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    };
    bind(kFirst);
    m.Call("nvnCommandBufferSetScissor", {kCommand, 0, 0, 8, 6});
    clear();
    REQUIRE(m.arena->Write(kBuilder, 0x401ULL));
    m.Call("nvnCommandBufferBindMultisampleState", {kCommand, kBuilder});
    SECTION("four samples with a single-sample target") {
        clear();
    }
    SECTION("default state with a multisample target") {
        bind(many);
        m.Call("nvnMultisampleStateSetDefaults", {kBuilder});
        m.Call("nvnCommandBufferBindMultisampleState", {kCommand, kBuilder});
        clear();
    }
    SECTION("disabled multisampling with four samples") {
        bind(many);
        REQUIRE(m.arena->Write(kBuilder, 0x400ULL));
        m.Call("nvnCommandBufferBindMultisampleState", {kCommand, kBuilder});
        clear();
    }
    SECTION("multisample geometry") {
        bind(many);
        m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}};
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    }
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    REQUIRE(m.error);
    m.Drain();
    CHECK(m.trace.completed.empty());
    CHECK(m.trace.colors.empty());
}

TEST_CASE("A64 refuses invalid downsample pairs and ordinary copies of multisample storage") {
    Machine m;
    CreateTargets(m);
    constexpr u64 many = kSecond + 0x200, alias = many + 0x200, small = alias + 0x200;
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 512});
    REQUIRE(m.Call("nvnTextureInitialize", {alias, kBuilder}) == 1);
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    m.Call("nvnTextureBuilderSetTarget", {kBuilder, 5});
    m.Call("nvnTextureBuilderSetSamples", {kBuilder, 4});
    REQUIRE(m.Call("nvnTextureInitialize", {many, kBuilder}) == 1);
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 4, 3});
    REQUIRE(m.Call("nvnTextureInitialize", {small, kBuilder}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto reject = [&](std::string_view name, std::array<u64, 8> args) {
        CAPTURE(name, args);
        m.Run(m.Lookup(name), args);
        CHECK(m.error == Error::Unsupported);
    };
    reject("nvnCommandBufferDownsample", {kCommand, kFirst, kSecond});
    reject("nvnCommandBufferDownsample", {kCommand, kFirst, many});
    reject("nvnCommandBufferDownsample", {kCommand, many, many});
    reject("nvnCommandBufferDownsample", {kCommand, many, kFirst});
    reject("nvnCommandBufferDownsample", {kCommand, many, alias});
    reject("nvnCommandBufferTiledDownsample", {kCommand, small, kSecond});
    m.Call("nvnTextureViewSetDefaults", {kBuilder});
    m.Call("nvnTextureViewSetLevels", {kBuilder, 0, 1});
    reject("nvnCommandBufferDownsampleTextureView", {kCommand, many, kBuilder, kSecond, 0});
    reject("nvnCommandBufferTiledDownsampleTextureView", {kCommand, many, 0, kSecond, kBuilder});
    REQUIRE(m.arena->Write(kBuilder, std::array{0, 0, 0, 8, 6, 1}));
    reject("nvnCommandBufferCopyTextureToBuffer", {kCommand, many, 0, kBuilder, kGpu + 8192});
    reject("nvnCommandBufferCopyBufferToTexture", {kCommand, kGpu + 8192, many, 0, kBuilder});
    reject("nvnCommandBufferCopyTextureToTexture", {kCommand, many, 0, kBuilder, kSecond, 0, kBuilder});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
}

TEST_CASE("A64 polygon offsets apply only to the bound polygon mode", "[bind-state]") {
    Machine m;
    CreateTargets(m);
    m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}};
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, kFirst));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
    m.Call("nvnCommandBufferSetPolygonOffsetClamp", {kCommand}, 1.5f);
    for (u32 bits : {0x34u, 0x94u, 0x24u, 0x4cu, 0x14u}) {
        REQUIRE(m.arena->Write(kBuilder, bits));
        m.Call("nvnCommandBufferBindPolygonState", {kCommand, kBuilder});
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    }
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Drain();
    const auto& draws = m.trace.graphics;
    REQUIRE(draws.size() == 5);
    CHECK(draws[0].raster.polygon == PolygonMode::Fill);
    CHECK(draws[0].raster.slope_factor == 0);
    CHECK(draws[1].raster.slope_factor == 1.5f);
    CHECK(draws[2].raster.slope_factor == 1.5f);
    CHECK(draws[3].raster.slope_factor == 1.5f);
    CHECK(draws[4].raster.slope_factor == 0);
}

TEST_CASE("A64 state binds survive scratch reuse, target changes and resubmission", "[bind-state]") {
    Machine m;
    CreateTargets(m);
    m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}};
    constexpr u64 s = kStack - 24;
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnBlendStateSetDefaults", {s});
    m.Call("nvnBlendStateSetBlendFunc", {s, 5, 6, 8, 0x63});
    m.Call("nvnBlendStateSetBlendEquation", {s, 3, 5});
    m.Call("nvnCommandBufferBindBlendState", {kCommand, s});
    m.Call("nvnColorStateSetDefaults", {s});
    m.Call("nvnColorStateSetBlendEnable", {s, 0, 1});
    m.Call("nvnCommandBufferBindColorState", {kCommand, s});
    m.Call("nvnChannelMaskStateSetDefaults", {s});
    m.Call("nvnChannelMaskStateSetChannelMask", {s, 0, 1, 0, 0, 1});
    m.Call("nvnCommandBufferBindChannelMaskState", {kCommand, s});
    m.Call("nvnMultisampleStateSetDefaults", {s});
    m.Call("nvnMultisampleStateSetAlphaToCoverageDither", {s, 0});
    m.Call("nvnMultisampleStateSetAlphaToCoverageEnable", {s, 1});
    m.Call("nvnCommandBufferBindMultisampleState", {kCommand, s});
    m.Call("nvnPolygonStateSetDefaults", {s});
    m.Call("nvnPolygonStateSetCullFace", {s, 2});
    m.Call("nvnPolygonStateSetFrontFace", {s, 0});
    m.Call("nvnPolygonStateSetPolygonMode", {s, 1});
    m.Call("nvnCommandBufferBindPolygonState", {kCommand, s});
    m.Call("nvnDepthStencilStateSetDefaults", {s});
    m.Call("nvnDepthStencilStateSetDepthTestEnable", {s, 1});
    m.Call("nvnDepthStencilStateSetDepthFunc", {s, 7});
    m.Call("nvnDepthStencilStateSetStencilTestEnable", {s, 1});
    m.Call("nvnDepthStencilStateSetStencilFunc", {s, 1, 4});
    m.Call("nvnDepthStencilStateSetStencilOp", {s, 2, 3, 5, 8});
    m.Call("nvnCommandBufferBindDepthStencilState", {kCommand, s});
    m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
    const auto first = m.Image(kFirst);
    REQUIRE(first);
    m.inputs.color = Pinned<ColorTarget>{{first->value}, first->owner};
    const ImageView depth{{PoolId{1}, 12288, 256, 0}, Format::D24UnormS8Uint, {8, 8}, Linear{32}};
    m.inputs.depth = Pinned<ImageView>{depth, first->owner};
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    m.Call("nvnPolygonStateSetDefaults", {s});
    m.Call("nvnCommandBufferBindPolygonState", {kCommand, s});
    m.Call("nvnColorStateSetDefaults", {s});
    m.Call("nvnCommandBufferBindColorState", {kCommand, s});
    std::memcpy(m.arena->Base() + s, &kSecond, sizeof(kSecond));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, s});
    m.Call("nvnCommandBufferDrawElementsBaseVertex", {kCommand, 4, 1, 3, kGpu + 8192, 0});
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memset(m.arena->Base() + s, 0xff, 24);
    std::memcpy(m.arena->Base() + kBuilder, &handle, sizeof(handle));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, handle});
    m.Drain();
    REQUIRE(m.trace.graphics.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& g = m.trace.graphics[i];
        CHECK(g.color.image.storage.offset == (i % 2) * 4096);
        CHECK(g.color.blend == (i % 2 == 0));
        CHECK(g.color.write_mask == 9);
        CHECK(g.color.color.source == BlendFactor::SrcAlpha);
        CHECK(g.color.color.destination == BlendFactor::InvSrcAlpha);
        CHECK(g.color.color.op == BlendOp::ReverseSubtract);
        CHECK(g.color.alpha.source == BlendFactor::InvDstAlpha);
        CHECK(g.color.alpha.destination == BlendFactor::ConstantAlpha);
        CHECK(g.color.alpha.op == BlendOp::Max);
        CHECK(g.raster.cull == (i % 2 ? Cull::None : Cull::Back));
        CHECK(g.raster.polygon == (i % 2 ? PolygonMode::Fill : PolygonMode::Line));
        CHECK(g.raster.clockwise == (i % 2 != 0));
        CHECK(g.raster.alpha_to_coverage);
        if (i % 2) {
            CHECK_FALSE(g.depth.depth_test);
            CHECK_FALSE(g.depth.depth_write);
            CHECK_FALSE(g.depth.stencil_test);
            continue;
        }
        CHECK(g.depth.depth_test == Compare::GreaterEqual);
        CHECK(g.depth.depth_write);
        CHECK(g.depth.stencil_test);
        CHECK(g.depth.front.compare == Compare::LessEqual);
        CHECK(g.depth.front.fail == StencilOp::Keep);
        CHECK(g.depth.back.compare == Compare::Always);
        CHECK(g.depth.back.fail == StencilOp::Replace);
        CHECK(g.depth.back.depth_fail == StencilOp::DecrementClamp);
        CHECK(g.depth.back.pass == StencilOp::DecrementWrap);
    }
}

TEST_CASE("A64 vertex arrays replace previous layouts without leaking across queues", "[bind-state]") {
    Machine m;
    CreateTargets(m);
    m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}};
    constexpr u64 s = kStack - 64, other = kQueue + 0x2000;
    m.Call("nvnQueueBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnQueueBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnQueueInitialize", {other, kBuilder}) == 1);
    const auto begin = [&] {
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        REQUIRE(m.arena->Write(kBuilder, kFirst));
        m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
        m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
    };
    const auto draw = [&] {
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
        return m.Call("nvnCommandBufferEndRecording", {kCommand});
    };
    const auto submit = [&](u64 queue, u64 list) {
        REQUIRE(m.arena->Write(kBuilder, list));
        m.Call("nvnQueueSubmitCommands", {queue, 1, kBuilder});
    };
    begin();
    m.Call("nvnVertexAttribStateSetDefaults", {s});
    m.Call("nvnVertexAttribStateSetDefaults", {s + 4});
    m.Call("nvnVertexAttribStateSetStreamIndex", {s + 4, 1});
    m.Call("nvnVertexAttribStateSetFormat", {s + 4, 0x16, 8});
    m.Call("nvnCommandBufferBindVertexAttribState", {kCommand, 2, s});
    m.Call("nvnVertexStreamStateSetDefaults", {s});
    m.Call("nvnVertexStreamStateSetDefaults", {s + 8});
    m.Call("nvnVertexStreamStateSetStride", {s + 8, 16});
    m.Call("nvnVertexStreamStateSetDivisor", {s + 8, 3});
    m.Call("nvnCommandBufferBindVertexStreamState", {kCommand, 2, s});
    REQUIRE(m.arena->Write(s, std::array<u64, 4>{kGpu + 8192, 256, kGpu + 9216, 64}));
    m.Call("nvnCommandBufferBindVertexBuffers", {kCommand, 0, 2, s});
    const auto original = draw();
    std::memset(m.arena->Base() + s, 0xff, 64);
    begin();
    REQUIRE(m.arena->Write(kBuilder, original));
    m.Call("nvnCommandBufferCopyCommands", {kCommand, 1, kBuilder});
    const auto copy = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, original});
    submit(kQueue, copy);
    begin();
    m.Call("nvnCommandBufferBindVertexStreamState", {kCommand, 0, 0});
    REQUIRE(m.arena->Write(kBuilder, draw()));
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    REQUIRE(m.error == Error::Unsupported);
    begin();
    const auto inherited = draw();
    submit(kQueue, inherited);
    begin();
    m.Call("nvnCommandBufferBindVertexAttribState", {kCommand, 0, 0});
    m.Call("nvnCommandBufferBindVertexStreamState", {kCommand, 0, 0});
    submit(kQueue, draw());
    submit(kQueue, copy);
    m.trace.generation = 11;
    m.Drain();
    submit(other, inherited);
    m.Drain();
    REQUIRE(m.trace.graphics.size() == 5);
    for (std::size_t i : {0u, 1u, 3u}) {
        const auto& g = m.trace.graphics[i];
        REQUIRE(g.attributes.size() == 1);
        CHECK(g.attributes[0].location == 1);
        CHECK(g.attributes[0].stream == 1);
        CHECK(g.attributes[0].offset == 8);
        CHECK(g.attributes[0].format == Format::Rg32Float);
        REQUIRE(g.streams.size() == 1);
        CHECK(g.streams[0].slot == 1);
        CHECK(g.streams[0].stride == 16);
        CHECK(g.streams[0].instance_divisor == 3);
        CHECK(g.streams[0].buffer == BufferRange{PoolId{1}, 9216, 64, 11});
    }
    for (std::size_t i : {2u, 4u}) {
        CHECK(m.trace.graphics[i].attributes.empty());
        CHECK(m.trace.graphics[i].streams.empty());
    }
}

u64 UpperLeftQueue(Machine& m) {
    constexpr u64 queue = kQueue + 0x2000;
    m.Call("nvnDeviceSetWindowOriginMode", {kDevice, 1});
    m.Call("nvnQueueBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnQueueBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnQueueInitialize", {queue, kBuilder}) == 1);
    return queue;
}

TEST_CASE("Front-face conversion uses the queue's initial origin once per draw", "[bind-state]") {
    Machine m;
    CreateTargets(m);
    const auto upper = UpperLeftQueue(m);
    m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}};
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, kFirst));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    m.Call("nvnPolygonStateSetDefaults", {kBuilder});
    m.Call("nvnPolygonStateSetFrontFace", {kBuilder, 0});
    m.Call("nvnCommandBufferBindPolygonState", {kCommand, kBuilder});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    const auto first = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetViewport", {kCommand, 1, 1, 6, 4});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    const auto next = m.Call("nvnCommandBufferEndRecording", {kCommand});
    for (auto queue : {kQueue, upper}) {
        m.Call("nvnDeviceSetWindowOriginMode", {kDevice, queue == kQueue});
        REQUIRE(m.arena->Write(kBuilder, first));
        m.Call("nvnQueueSubmitCommands", {queue, 1, kBuilder});
        m.Call("nvnDeviceSetWindowOriginMode", {kDevice, queue == upper});
        REQUIRE(m.arena->Write(kBuilder, next));
        m.Call("nvnQueueSubmitCommands", {queue, 1, kBuilder});
        m.Drain();
    }
    const auto& draws = m.trace.graphics;
    REQUIRE(draws.size() == 6);
    constexpr std::array expected{true, false, false, false, true, true};
    for (std::size_t i = 0; i < expected.size(); ++i) {
        CAPTURE(i);
        CHECK(draws[i].raster.clockwise == expected[i]);
    }
}

TEST_CASE("Amberlith's draw-path routines bind the scene and instance layouts", "[.amberlith]") {
    Machine m;
    constexpr u64 image = 0x400000, path = kCommand - 0x61b0;
    std::ifstream file("amberlith.nro", std::ios::binary);
    std::vector<u8> code(0x3a2000);
    REQUIRE(file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));
    REQUIRE(m.arena);
    REQUIRE(m.arena->Map(image, 0x400000, T::Code, P::ReadExecute, code).Ok());
    m.Start(cpu::CodeImage{image, 0x1fd000, {}});
    m.Initialize();
    const auto queue = UpperLeftQueue(m);
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x21});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    const auto entry = [&](u64 at, u64 address) { REQUIRE(m.arena->Write<u64>(path + at, address)); };
    entry(0xcb8, m.Lookup("nvnVertexStreamStateSetDivisor"));
    u64 offset = 0xfe8;
    for (auto name :
         {"nvnBlendStateSetDefaults", "nvnChannelMaskStateSetDefaults", "nvnColorStateSetDefaults",
          "nvnDepthStencilStateSetDefaults", "nvnDepthStencilStateSetDepthTestEnable",
          "nvnDepthStencilStateSetDepthWriteEnable", "nvnDepthStencilStateSetDepthFunc",
          "nvnMultisampleStateSetDefaults", "nvnPolygonStateSetDefaults", "nvnPolygonStateSetCullFace",
          "nvnPolygonStateSetFrontFace", "nvnVertexAttribStateSetDefaults", "nvnVertexAttribStateSetFormat",
          "nvnVertexAttribStateSetStreamIndex", "nvnVertexStreamStateSetDefaults",
          "nvnVertexStreamStateSetStride"}) {
        entry(offset, m.Lookup(name));
        offset += 8;
    }
    entry(0x1070, m.Lookup("nvnCommandBufferBindVertexAttribState"));
    entry(0x1078, m.Lookup("nvnCommandBufferBindVertexStreamState"));
    entry(0x1098, kCaller + 4);
    offset = 0x10a8;
    for (auto name : {"nvnCommandBufferBindBlendState", "nvnCommandBufferBindChannelMaskState",
                      "nvnCommandBufferBindColorState", "nvnCommandBufferBindDepthStencilState",
                      "nvnCommandBufferBindMultisampleState", "nvnCommandBufferBindPolygonState"}) {
        entry(offset, m.Lookup(name));
        offset += 8;
    }
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    cpu::Registers regs{};
    regs.pc = image + 0x160d0;
    regs.sp = kStack - 0x70;
    regs.x[19] = path;
    regs.x[20] = kCommand;
    m.calls.clear();
    m.RunRegisters(regs);
    REQUIRE_FALSE(m.error);
    CHECK(regs.x[30] == image + 0x161a0);
    CHECK(std::ranges::count(m.calls, Function::CommandBufferBindDepthStencilState) == 1);
    m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 0, kGpu + 256, 1080});
    m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 1, kGpu + 2048, 256});
    for (u64 instanced : {0u, 1u, 0u}) {
        m.Run(image + 0x15c00, {path, instanced});
        REQUIRE_FALSE(m.error);
        if (instanced) {
            m.Run(image + 0x15b60, {path, 1, 1});
            REQUIRE_FALSE(m.error);
        }
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 6});
    }
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memset(m.arena->Base() + kStack - 128, 0xff, 128);
    m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}};
    const ImageView color{{PoolId{1}, 4096, 256, 0}, Format::Rgba8Unorm, {8, 8}, Linear{32}};
    m.inputs.color = Pinned<ColorTarget>{{color}, std::make_shared<int>()};
    const ImageView depth{{PoolId{1}, 8192, 256, 0}, Format::D32Float, {8, 8}, Linear{32}};
    m.inputs.depth = Pinned<ImageView>{depth, m.inputs.color->owner};
    m.inputs.viewport = Viewport{0, 0, 8, 8, 0, 1, {}};
    std::memcpy(m.arena->Base() + kBuilder, &handle, sizeof(handle));
    m.Call("nvnQueueSubmitCommands", {queue, 1, kBuilder});
    m.trace.generation = 17;
    m.Drain();
    REQUIRE(m.trace.graphics.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& g = m.trace.graphics[i];
        CHECK_FALSE(g.color.blend);
        CHECK(g.color.write_mask == 15);
        CHECK_FALSE(g.raster.clockwise);
        CHECK(g.raster.cull == Cull::None);
        CHECK(g.raster.polygon == PolygonMode::Fill);
        CHECK(g.depth.depth_write == (i != 0));
        CHECK(g.depth.depth_test == (i ? std::optional{Compare::Less} : std::nullopt));
        REQUIRE(g.attributes.size() == (i == 1 ? 5 : 3));
        constexpr std::array formats{Format::Rgb32Float, Format::Rg32Float, Format::Rgba32Float,
                                     Format::Rgba32Float, Format::Rgba32Float};
        constexpr std::array offsets{0u, 12u, 20u, 0u, 16u};
        for (std::size_t j = 0; j < g.attributes.size(); ++j) {
            CHECK(g.attributes[j].location == j);
            CHECK(g.attributes[j].format == formats[j]);
            CHECK(g.attributes[j].offset == offsets[j]);
            CHECK(g.attributes[j].stream == (j >= 3 ? 1 : 0));
        }
        REQUIRE(g.streams.size() == (i == 1 ? 2 : 1));
        CHECK(g.streams[0].slot == 0);
        CHECK(g.streams[0].stride == 36);
        CHECK_FALSE(g.streams[0].instance_divisor);
        CHECK(g.streams[0].buffer == BufferRange{PoolId{1}, 256, 1080, 17});
        if (i == 1) {
            CHECK(g.streams[1].slot == 1);
            CHECK(g.streams[1].stride == 32);
            CHECK(g.streams[1].instance_divisor == 1);
            CHECK(g.streams[1].buffer == BufferRange{PoolId{1}, 2048, 256, 17});
        }
    }
}

TEST_CASE("A64 channel masks use byte outputs and color enables are per target", "[state]") {
    Machine m;
    m.Start();
    constexpr u64 mask = kStack - 4, color = mask - 4, out = kStorage;
    m.Call("nvnChannelMaskStateSetDefaults", {mask});
    m.Call("nvnColorStateSetDefaults", {color});
    CHECK(m.arena->Read<u32>(color) == 0x8300);
    CHECK(m.arena->Read<u32>(mask) == 0xffffffff);
    m.Call("nvnChannelMaskStateSetChannelMask", {mask, 7, 1, 0x100, 2, 0});
    m.Call("nvnChannelMaskStateSetChannelMask", {mask, 8, 0, 0, 0, 0});
    CHECK(m.arena->Read<u32>(mask) == 0x5fffffff);
    std::memset(m.arena->Base() + out, 0xaa, 8);
    m.Call("nvnChannelMaskStateGetChannelMask", {mask, 7, out, out + 1, out + 2, out + 3});
    CHECK(m.arena->Read<u64>(out) == 0xaaaaaaaa00010001);
    m.Call("nvnChannelMaskStateGetChannelMask", {mask, 6, out, out + 1, out + 2, out + 3});
    CHECK(m.arena->Read<u32>(out) == 0x01010101);
    m.Call("nvnChannelMaskStateGetChannelMask", {mask, ~u64{0}, out, out + 1, out + 2, out + 3});
    CHECK(m.arena->Read<u32>(out) == 0);
    m.Call("nvnColorStateSetBlendEnable", {color, 5, 1});
    m.Call("nvnColorStateSetLogicOp", {color, 6});
    m.Call("nvnColorStateSetAlphaTest", {color, 5});
    m.Call("nvnColorStateSetBlendEnable", {color, ~u64{0}, 1});
    CHECK(m.arena->Read<u32>(color) == 0x5620);
    CHECK(m.Call("nvnColorStateGetBlendEnable", {color, 5}) == 1);
    CHECK(m.Call("nvnColorStateGetBlendEnable", {color, 8}) == 0);
    CHECK(m.Call("nvnColorStateGetLogicOp", {color}) == 6);
    CHECK(m.Call("nvnColorStateGetAlphaTest", {color}) == 5);
    m.Call("nvnColorStateSetBlendEnable", {color, 5, 0});
    CHECK(m.arena->Read<u32>(color) == 0x5600);
}

TEST_CASE("A64 stencil operations select front, back or both without changing depth", "[state]") {
    Machine m;
    m.Start();
    constexpr u64 s = kStack - 8, out = kStorage;
    m.Call("nvnDepthStencilStateSetDefaults", {s});
    CHECK(m.arena->Read<u64>(s) == 0x88888c40a);
    m.Call("nvnDepthStencilStateSetDepthTestEnable", {s, 1});
    m.Call("nvnDepthStencilStateSetDepthWriteEnable", {s, 0});
    m.Call("nvnDepthStencilStateSetDepthFunc", {s, 7});
    m.Call("nvnDepthStencilStateSetStencilTestEnable", {s, 1});
    m.Call("nvnDepthStencilStateSetStencilFunc", {s, 1, 3});
    m.Call("nvnDepthStencilStateSetStencilFunc", {s, 2, 6});
    m.Call("nvnDepthStencilStateSetStencilOp", {s, 1, 3, 4, 8});
    m.Call("nvnDepthStencilStateSetStencilOp", {s, 2, 6, 2, 7});
    m.Call("nvnDepthStencilStateSetStencilOp", {s, 0, 1, 1, 1});
    CHECK(m.arena->Read<u64>(s) == 0x393421b1dd);
    using Ops = std::array<u32, 3>;
    const auto operations = [&](u32 face) {
        m.Call("nvnDepthStencilStateGetStencilOp", {s, face, out, out + 4, out + 8});
        return m.arena->Read<Ops>(out);
    };
    CHECK((operations(3) == Ops{3, 4, 8}));
    CHECK((operations(2) == Ops{6, 2, 7}));
    CHECK(m.Call("nvnDepthStencilStateGetStencilFunc", {s, 1}) == 3);
    CHECK(m.Call("nvnDepthStencilStateGetStencilFunc", {s, 2}) == 6);
    m.Call("nvnDepthStencilStateSetStencilFunc", {s, 3, 5});
    m.Call("nvnDepthStencilStateSetStencilOp", {s, 3, 2, 3, 4});
    for (u32 face : {1u, 2u}) {
        CHECK(m.Call("nvnDepthStencilStateGetStencilFunc", {s, face}) == 5);
        CHECK((operations(face) == Ops{2, 3, 4}));
    }
    CHECK(m.Call("nvnDepthStencilStateGetDepthTestEnable", {s}) == 1);
    CHECK(m.Call("nvnDepthStencilStateGetDepthWriteEnable", {s}) == 0);
    CHECK(m.Call("nvnDepthStencilStateGetDepthFunc", {s}) == 7);
    CHECK(m.Call("nvnDepthStencilStateGetStencilTestEnable", {s}) == 1);
}

TEST_CASE("A64 multisample state packs locations and tracks coverage independently", "[state]") {
    Machine m;
    m.Start();
    constexpr u64 s = kStack - 24, xy = kStorage;
    using Words = std::array<u64, 3>;
    m.Call("nvnMultisampleStateSetDefaults", {s});
    CHECK((m.arena->Read<Words>(s) == Words{0x1000000000001, 0x8888888888888888, 0x8888888888888888}));
    m.Call("nvnMultisampleStateSetMultisampleEnable", {s, 0});
    CHECK(m.Call("nvnMultisampleStateGetMultisampleEnable", {s}) == 0);
    m.Call("nvnMultisampleStateSetMultisampleEnable", {s, 1});
    m.Call("nvnMultisampleStateSetSamples", {s, 4});
    m.Call("nvnMultisampleStateSetRasterSamples", {s, 8});
    m.Call("nvnMultisampleStateSetAlphaToCoverageEnable", {s, 1});
    m.Call("nvnMultisampleStateSetCoverageToColorEnable", {s, 1});
    m.Call("nvnMultisampleStateSetCoverageToColorOutput", {s, 3});
    m.Call("nvnMultisampleStateSetCoverageModulationMode", {s, 2});
    m.Call("nvnMultisampleStateSetCoverageTruncationEnable", {s, 1});
    m.Call("nvnMultisampleStateSetSampleLocationsEnable", {s, 1});
    m.Call("nvnMultisampleStateSetSampleLocationsGridEnable", {s, 1});
    constexpr std::array points{0.25f,
                                0.75f,
                                0.5f,
                                0.125f,
                                -1.f,
                                1.f,
                                std::numeric_limits<f32>::quiet_NaN(),
                                std::numeric_limits<f32>::infinity(),
                                0.03125f,
                                0.9375f};
    std::memcpy(m.arena->Base() + xy, points.data(), sizeof(points));
    m.Call("nvnMultisampleStateSetSampleLocations", {s, 2, 5, xy});
    m.Call("nvnMultisampleStateSetSampleLocations", {s, 15, 2, kStack});
    m.Call("nvnMultisampleStateSetSampleLocations", {s, 16, 0, 0});
    m.Call("nvnMultisampleStateSetSampleLocations", {s, ~u64{0}, 1, xy});
    m.Call("nvnMultisampleStateSetSampleLocations", {s, 0, ~u64{0}, xy});
    m.Call("nvnMultisampleStateSetSamples", {s, 3});
    m.Call("nvnMultisampleStateSetRasterSamples", {s, 1});
    m.Call("nvnMultisampleStateSetCoverageToColorOutput", {s, 8});
    m.Call("nvnMultisampleStateSetCoverageModulationMode", {s, 4});
    CHECK((m.arena->Read<Words>(s) == Words{0x1f030208010401, 0x88f1f0f028c48888, 0x8888888888888888}));
    m.Call("nvnMultisampleStateSetAlphaToCoverageDither", {s, 0});
    CHECK(m.Call("nvnMultisampleStateGetSamples", {s}) == 4);
    CHECK(m.Call("nvnMultisampleStateGetRasterSamples", {s}) == 8);
    CHECK(m.Call("nvnMultisampleStateGetAlphaToCoverageDither", {s}) == 0);
    CHECK(m.Call("nvnMultisampleStateGetAlphaToCoverageEnable", {s}) == 1);
    CHECK(m.Call("nvnMultisampleStateGetCoverageToColorEnable", {s}) == 1);
    CHECK(m.Call("nvnMultisampleStateGetCoverageToColorOutput", {s}) == 3);
    CHECK(m.Call("nvnMultisampleStateGetCoverageModulationMode", {s}) == 2);
    CHECK(m.Call("nvnMultisampleStateGetCoverageTruncationEnable", {s}) == 1);
    CHECK(m.Call("nvnMultisampleStateGetSampleLocationsEnable", {s}) == 1);
    CHECK(m.Call("nvnMultisampleStateGetSampleLocationsGridEnable", {s}) == 1);
    const auto grid = [&](u32 samples, u32 raster, u32 width, u32 height) {
        m.Call("nvnMultisampleStateSetSamples", {s, samples});
        m.Call("nvnMultisampleStateSetRasterSamples", {s, raster});
        m.Call("nvnMultisampleStateGetSampleLocationsGrid", {s, xy, xy + 4});
        CHECK(m.arena->Read<u32>(xy) == width);
        CHECK(m.arena->Read<u32>(xy + 4) == height);
    };
    grid(0, 0, 4, 4);
    grid(1, 0, 4, 4);
    grid(2, 0, 2, 4);
    grid(4, 2, 2, 2);
    grid(4, 8, 1, 2);
    grid(16, 4, 1, 1);
}

TEST_CASE("A64 polygon and vertex fields preserve adjacent states and pointer widths", "[state]") {
    Machine m;
    m.Start();
    constexpr u64 polygon = kStack - 16, attrib = polygon + 4, stream = attrib + 4, out = kStorage;
    std::memset(m.arena->Base() + polygon, 0xff, 16);
    m.Call("nvnVertexStreamStateSetDefaults", {stream});
    m.Call("nvnVertexAttribStateSetDefaults", {attrib});
    m.Call("nvnPolygonStateSetDefaults", {polygon});
    CHECK(m.arena->Read<u64>(polygon) == 0x14);
    CHECK(m.arena->Read<u64>(stream) == 0);
    m.Call("nvnPolygonStateSetCullFace", {polygon, 2});
    m.Call("nvnPolygonStateSetFrontFace", {polygon, 0});
    m.Call("nvnPolygonStateSetPolygonMode", {polygon, 1});
    m.Call("nvnPolygonStateSetPolygonOffsetEnables", {polygon, 6});
    CHECK(m.arena->Read<u32>(polygon) == 0xca);
    CHECK(m.Call("nvnPolygonStateGetCullFace", {polygon}) == 2);
    CHECK(m.Call("nvnPolygonStateGetFrontFace", {polygon}) == 0);
    CHECK(m.Call("nvnPolygonStateGetPolygonMode", {polygon}) == 1);
    CHECK(m.Call("nvnPolygonStateGetPolygonOffsetEnables", {polygon}) == 6);
    m.Call("nvnVertexAttribStateSetStreamIndex", {attrib, 31});
    m.Call("nvnVertexAttribStateSetFormat", {attrib, 0x16, 0x1000fffff});
    CHECK(m.arena->Read<u32>(attrib) == 0xffffff16);
    std::memset(m.arena->Base() + out, 0xff, 16);
    m.Call("nvnVertexAttribStateGetFormat", {attrib, out, out + 8});
    CHECK(m.arena->Read<u64>(out) == 0xffffffff00000016);
    CHECK(m.arena->Read<u64>(out + 8) == 0x7ffff);
    CHECK(m.Call("nvnVertexAttribStateGetStreamIndex", {attrib}) == 31);
    m.Call("nvnVertexStreamStateSetStride", {stream, 0x1ffffffff});
    m.Call("nvnVertexStreamStateSetDivisor", {stream, 2});
    CHECK(m.arena->Read<u64>(stream) == 0x2ffffffff);
    CHECK(m.Call("nvnVertexStreamStateGetStride", {stream}) == 0xffffffff);
    CHECK(m.Call("nvnVertexStreamStateGetDivisor", {stream}) == 2);
}

TEST_CASE("A64 state calls validate complete guest ranges before publication", "[state]") {
    Machine m;
    m.Start();
    constexpr u64 s = kFirst, out = kStorage;
    m.Call("nvnMultisampleStateSetDefaults", {s});
    const auto before = m.arena->Read<std::array<u64, 3>>(s);
    std::memset(m.arena->Base() + out, 0xaa, 16);
    const auto reject = [&](std::string_view name, std::array<u64, 8> args) {
        CHECK(m.Run(m.Lookup(name), args) == args[0]);
        CHECK(m.error == Error::InvalidMemory);
        CHECK(m.arena->Read<u64>(out) == 0xaaaaaaaaaaaaaaaa);
        CHECK(m.arena->Read<u64>(out + 8) == 0xaaaaaaaaaaaaaaaa);
    };
    reject("nvnMultisampleStateSetSampleLocations", {s, 0, 2, kStack - 8});
    reject("nvnMultisampleStateSetSampleLocations", {s, 0, 1, 0});
    CHECK((m.arena->Read<std::array<u64, 3>>(s) == before));
    reject("nvnBlendStateSetDefaults", {kStack - 4});
    reject("nvnColorStateSetLogicOp", {kCode, 1});
    reject("nvnVertexStreamStateGetStride", {~u64{0}});
    reject("nvnVertexAttribStateGetFormat", {s, out, kStack - 4});
    reject("nvnBlendStateGetBlendFunc", {s, out, out + 4, out + 8, kCode});
    reject("nvnChannelMaskStateGetChannelMask", {s, 1, out, out + 1, out + 2, kStack});
    reject("nvnDepthStencilStateGetStencilOp", {s, 1, out, out + 4, 0});
    reject("nvnMultisampleStateGetSampleLocationsGrid", {s, out, ~u64{0}});
}

TEST_CASE("A64 sampler builders copy the device and reset state within the native footprint") {
    Machine m;
    m.Start();
    m.Call("nvnDeviceBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnDeviceInitialize", {kDevice, kBuilder}) == 1);
    constexpr u64 builder = kStack - 0x30;
    constexpr u64 out = kStorage;
    std::memset(m.arena->Base() + builder, 0xaa, 0x30);
    m.Call("nvnSamplerBuilderSetDefaults", {builder});
    CHECK(m.Call("nvnSamplerBuilderGetDevice", {builder}) == 0);
    m.Run(m.Lookup("nvnSamplerInitialize"), {kFirst, builder});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnSamplerBuilderSetDevice", {builder, kDevice});
    m.Call("nvnSamplerBuilderSetMinMagFilter", {builder, 5, 0});
    m.Call("nvnSamplerBuilderSetWrapMode", {builder, 6, 5, 7});
    m.Call("nvnSamplerBuilderSetReductionFilter", {builder, 2});
    m.Call("nvnSamplerBuilderSetCompare", {builder, 1, 8});
    std::memcpy(m.arena->Base() + kBuilder, m.arena->Base() + builder, 0x30);
    m.Call("nvnSamplerBuilderSetDefaults", {builder});
    CHECK(m.Call("nvnSamplerBuilderGetDevice", {builder}) == kDevice);
    CHECK(m.Call("nvnSamplerBuilderGetDevice", {kBuilder}) == kDevice);
    m.Call("nvnSamplerBuilderGetMinMagFilter", {builder, out, out + 4});
    m.Call("nvnSamplerBuilderGetWrapMode", {builder, out + 8, out + 12, out + 16});
    m.Call("nvnSamplerBuilderGetCompare", {builder, out + 20, out + 24});
    m.Call("nvnSamplerBuilderGetLodClamp", {builder, out + 28, out + 32});
    for (u64 offset = 0; offset < 20; offset += 4) {
        CHECK(m.arena->Read<u32>(out + offset) == 1);
    }
    CHECK(m.arena->Read<u32>(out + 20) == 0);
    CHECK(m.arena->Read<u32>(out + 24) == 2);
    CHECK(m.arena->Read<u32>(out + 28) == 0);
    CHECK(m.arena->Read<u32>(out + 32) == std::bit_cast<u32>(1000.0f));
    CHECK(m.Call("nvnSamplerBuilderGetReductionFilter", {builder}) == 0);
    REQUIRE(m.Call("nvnSamplerInitialize", {kFirst, kBuilder}) == 1);
    m.Call("nvnSamplerGetMinMagFilter", {kFirst, out, out + 4});
    m.Call("nvnSamplerGetWrapMode", {kFirst, out + 8, out + 12, out + 16});
    m.Call("nvnSamplerGetCompare", {kFirst, out + 20, out + 24});
    constexpr std::array<u32, 7> expected{5, 0, 6, 5, 7, 1, 8};
    CHECK(std::memcmp(m.arena->Base() + out, expected.data(), sizeof(expected)) == 0);
    CHECK(m.Call("nvnSamplerGetReductionFilter", {kFirst}) == 2);
    m.Run(m.Lookup("nvnDeviceFinalize"), {kDevice});
    CHECK(m.error == Error::InvalidState);
    m.Call("nvnSamplerFinalize", {kFirst});
    m.Call("nvnDeviceFinalize", {kDevice});
    m.Call("nvnDeviceBuilderSetDefaults", {out});
    REQUIRE(m.Call("nvnDeviceInitialize", {kDevice, out}) == 1);
    m.Run(m.Lookup("nvnSamplerInitialize"), {kFirst, kBuilder});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
    REQUIRE(m.Call("nvnSamplerInitialize", {kFirst, kBuilder}) == 1);
    m.Call("nvnSamplerFinalize", {kFirst});
    m.Call("nvnDeviceFinalize", {kDevice});
}

TEST_CASE("A64 sampler objects snapshot raw borders and return floats in S0 only") {
    Machine m;
    m.Start();
    m.Initialize();
    const auto scalar = [&](std::string_view name, u64 address, f32 value) {
        cpu::Registers regs{};
        regs.pc = kCaller;
        regs.sp = kStack;
        regs.x[16] = m.Lookup(name);
        regs.x[0] = address;
        regs.v[0].low = 0x12345678deadbeef;
        regs.v[0].high = 0x876543219abcdef0;
        CHECK(m.RunRegisters(regs) == address);
        REQUIRE_FALSE(m.error);
        CHECK(regs.v[0].low == (0x1234567800000000 | std::bit_cast<u32>(value)));
        CHECK(regs.v[0].high == 0x876543219abcdef0);
    };
    m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
    scalar("nvnSamplerBuilderGetMaxAnisotropy", kBuilder, 1);
    m.Call("nvnSamplerBuilderSetMaxAnisotropy", {kBuilder}, 8);
    cpu::Registers clamp{};
    clamp.pc = kCaller;
    clamp.sp = kStack;
    clamp.x[16] = m.Lookup("nvnSamplerBuilderSetLodClamp");
    clamp.x[0] = kBuilder;
    clamp.v[0].low = std::bit_cast<u32>(1.5f);
    clamp.v[1].low = std::bit_cast<u32>(6.25f);
    CHECK(m.RunRegisters(clamp) == kBuilder);
    REQUIRE_FALSE(m.error);
    m.Call("nvnSamplerBuilderSetLodBias", {kBuilder}, -0.75f);
    m.Call("nvnSamplerBuilderSetLodSnap", {kBuilder}, 0.25f);
    scalar("nvnSamplerBuilderGetLodBias", kBuilder, -0.75f);
    scalar("nvnSamplerBuilderGetLodSnap", kBuilder, 0.25f);
    constexpr std::array<u32, 4> border{0x80000000, 0xffffffff, 0x7fa00000, 0x3f800000};
    std::memcpy(m.arena->Base() + kStorage, border.data(), sizeof(border));
    m.Call("nvnSamplerBuilderSetBorderColorui", {kBuilder, kStorage});
    constexpr u64 sampler = kStack - 0x30;
    REQUIRE(m.Call("nvnSamplerInitialize", {sampler, kBuilder}) == 1);
    REQUIRE(m.Call("nvnSamplerInitialize", {kSecond, kBuilder}) == 1);
    CHECK(std::memcmp(m.arena->Base() + sampler, m.arena->Base() + kSecond, 0x30) == 0);
    CHECK(m.Call("nvnSamplerCompare", {sampler, kSecond}) == 1);
    m.Call("nvnSamplerBuilderSetLodSnap", {kBuilder}, 0);
    REQUIRE(m.Call("nvnSamplerInitialize", {kFirst, kBuilder}) == 1);
    CHECK(m.Call("nvnSamplerCompare", {sampler, kFirst}) == 0);
    m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
    scalar("nvnSamplerGetLodBias", sampler, -0.75f);
    scalar("nvnSamplerGetMaxAnisotropy", sampler, 8);
    m.Call("nvnSamplerGetLodClamp", {sampler, kReadback, kReadback + 4});
    CHECK(m.arena->Read<u32>(kReadback) == std::bit_cast<u32>(1.5f));
    CHECK(m.arena->Read<u32>(kReadback + 4) == std::bit_cast<u32>(6.25f));
    m.Call("nvnSamplerGetBorderColori", {sampler, kReadback});
    CHECK(std::memcmp(m.arena->Base() + kReadback, border.data(), sizeof(border)) == 0);
    CHECK(m.Call("nvnSamplerGetDebugID", {sampler}) == 0);
    m.Call("nvnSamplerFinalize", {sampler});
    m.Run(m.Lookup("nvnSamplerCompare"), {kFirst, sampler});
    CHECK(m.error == Error::InvalidObject);
    m.Run(m.Lookup("nvnSamplerFinalize"), {sampler});
    CHECK(m.error == Error::InvalidObject);
}

TEST_CASE("A64 samplers reject bad state and truncated mappings before publishing results") {
    Machine m;
    m.Start();
    m.Initialize();
    m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
    m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
    m.Run(m.Lookup("nvnSamplerBuilderSetDevice"), {kBuilder, kDevice + 8});
    CHECK(m.error == Error::InvalidObject);
    m.Run(m.Lookup("nvnSamplerBuilderSetWrapMode"), {kBuilder, 2, 0x101, 0});
    CHECK(m.error == Error::Unsupported);
    m.Run(m.Lookup("nvnSamplerBuilderSetCompare"), {kBuilder, 0, 0});
    CHECK(m.error == Error::Unsupported);
    m.Run(m.Lookup("nvnSamplerBuilderSetMaxAnisotropy"), {kBuilder}, 17);
    CHECK(m.error == Error::Unsupported);
    m.Run(m.Lookup("nvnSamplerBuilderSetLodBias"), {kBuilder}, std::bit_cast<f32>(0x7fc00000u));
    CHECK(m.error == Error::Unsupported);
    m.Run(m.Lookup("nvnSamplerBuilderSetBorderColor"), {kBuilder, kStack - 12});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(m.Lookup("nvnSamplerBuilderSetDefaults"), {kStack - 40});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(m.Lookup("nvnSamplerInitialize"), {kStack - 40, kBuilder});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.Call("nvnSamplerInitialize", {kFirst, kBuilder}) == 1);
    m.Run(m.Lookup("nvnSamplerInitialize"), {kFirst, kBuilder});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnSamplerGetWrapMode"), {kFirst, kReadback, kReadback + 4, kStack - 2});
    CHECK(m.error == Error::InvalidMemory);
    CHECK(m.arena->Read<u64>(kReadback) == 0);
    m.Run(m.Lookup("nvnSamplerGetBorderColorui"), {kFirst, kStack - 8});
    CHECK(m.error == Error::InvalidMemory);
    m.Call("nvnSamplerGetWrapMode", {kFirst, kReadback, kReadback + 4, kReadback + 8});
    CHECK(m.arena->Read<u32>(kReadback) == 1);
    std::memcpy(m.arena->Base() + kSecond, m.arena->Base() + kFirst, 0x30);
    m.Run(m.Lookup("nvnSamplerGetLodBias"), {kSecond});
    CHECK(m.error == Error::InvalidObject);
    m.arena->Base()[kFirst + 4] ^= 1;
    m.Run(m.Lookup("nvnSamplerGetLodBias"), {kFirst});
    CHECK(m.error == Error::InvalidObject);
}

void MakeDescriptorStorage(Machine& m) {
    m.Start();
    m.Call("nvnDeviceBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnDeviceInitialize", {kDevice, kBuilder}) == 1);
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
}

using Words = std::array<u32, 8>;

TEST_CASE("A64 array binds refuse bad slots, counts and active coverage without charging a prefix",
          "[multi-bind]") {
    Machine m;
    CreateTargets(m);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    for (auto name : {"nvnCommandBufferBindUniformBuffers", "nvnCommandBufferBindUniformBuffersDeferred",
                      "nvnCommandBufferBindTextures", "nvnCommandBufferBindTexturesDeferred"}) {
        const auto call = m.Lookup(name);
        const u64 last = std::string_view{name}.contains("Uniform") ? 13 : 31;
        for (auto first : std::array<u64, 3>{last, 0x7fffffff, 0xffffffff}) {
            m.Run(call, {kCommand, 1, first, 2, kBuilder});
            CHECK(m.error == Error::Unsupported);
        }
        m.Run(call, {kCommand, 0, 0, 0xffffffff, kBuilder});
        CHECK(m.error == Error::Unsupported);
    }
    m.Call("nvnMultisampleStateSetDefaults", {kBuilder});
    m.Call("nvnMultisampleStateSetCoverageModulationMode", {kBuilder, 2});
    m.Run(m.Lookup("nvnCommandBufferBindMultisampleState"), {kCommand, kBuilder});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
}

TEST_CASE("A64 scratch ranges retain their pool identity and deferred arrays need readable guest memory",
          "[multi-bind]") {
    Machine m;
    m.Start();
    m.Initialize();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    const auto submit = m.Lookup("nvnQueueSubmitCommands");
    const auto scratch = m.Lookup("nvnCommandBufferSetShaderScratchMemory");
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    for (auto offset : {1ull, 0x10000ull, ~0xfffull}) {
        m.Run(scratch, {kCommand, kPool, offset, 4096});
        CHECK(m.error == Error::InvalidMemory);
    }
    m.Run(scratch, {kCommand, kPool, 0xf000, 4096});
    REQUIRE_FALSE(m.error);
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    REQUIRE(m.arena->Write(kName + 512, list));
    m.Run(submit, {kQueue, 1, kName + 512});
    REQUIRE_FALSE(m.error);
    m.Call("nvnMemoryPoolFinalize", {kPool});
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kReadStorage, 0x10000});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    m.Run(submit, {kQueue, 1, kName + 512});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Run(scratch, {kCommand, kPool, 0, 4096});
    REQUIRE_FALSE(m.error);
    REQUIRE(m.arena->Write(kName + 512, m.Call("nvnCommandBufferEndRecording", {kCommand})));
    m.Run(submit, {kQueue, 1, kName + 512});
    REQUIRE_FALSE(m.error);
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    m.Drain();
    REQUIRE(m.arena->Unmap(kStorage, 0x10000).Ok());
    for (auto name : {"nvnCommandBufferBindUniformBuffersDeferred", "nvnCommandBufferBindTexturesDeferred"}) {
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        m.Call(name, {kCommand, 1, 0, 2, kStorage - 8});
        REQUIRE(m.arena->Write(kName + 512, m.Call("nvnCommandBufferEndRecording", {kCommand})));
        m.Run(submit, {kQueue, 1, kName + 512});
        CHECK(m.error == Error::InvalidMemory);
    }
}

TEST_CASE("Amberlith binds the same scene inputs singly, in arrays and from deferred guest addresses",
          "[.amberlith][multi-bind]") {
    constexpr u64 image = 0x400000, path = kCommand - 0x61b0;
    constexpr u64 pool = path + 0x6530, textures = path + 0x63d0, samplers = path + 0x63f0;
    constexpr u64 handles = path + 0x76d0, ranges = path + 0x7718;
    Machine m;
    std::ifstream file("amberlith.nro", std::ios::binary);
    std::vector<u8> code(0x3a2000);
    REQUIRE(file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));
    REQUIRE(m.arena->Map(image, 0x400000, T::Code, P::ReadExecute, code).Ok());
    m.Start(cpu::CodeImage{image, 0x1fd000, {}});
    m.Initialize();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {pool, kBuilder}) == 1);
    REQUIRE(m.Call("nvnTexturePoolInitialize", {textures, pool, 0x4000, 512}) == 1);
    REQUIRE(m.Call("nvnSamplerPoolInitialize", {samplers, pool, 0x8000, 512}) == 1);
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 8, 8});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
    for (u64 i : {0u, 1u}) {
        m.Call("nvnTextureBuilderSetStorage", {kBuilder, pool, i * 4096});
        REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
        m.Call("nvnTexturePoolRegisterTexture", {textures, 256 + i, kFirst, 0});
        m.Call("nvnTextureFinalize", {kFirst});
    }
    m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
    m.Call("nvnSamplerPoolRegisterSamplerBuilder", {samplers, 256, kBuilder});
    const auto first = m.Call("nvnDeviceGetTextureHandle", {kDevice, 256, 256});
    const auto second = m.Call("nvnDeviceGetTextureHandle", {kDevice, 257, 256});
    const auto entry = [&](u64 offset, std::string_view name) {
        REQUIRE(m.arena->Write(path + offset, m.Lookup(name)));
    };
    entry(0x270, "nvnCommandBufferBeginRecording");
    REQUIRE(m.arena->Write(path + 0x2a0, kCaller + 4));
    entry(0x1088, "nvnCommandBufferBindUniformBuffer");
    entry(0x1090, "nvnCommandBufferBindTexture");
    entry(0x1168, "nvnCommandBufferBindUniformBuffers");
    entry(0x1170, "nvnCommandBufferBindUniformBuffersDeferred");
    entry(0x1178, "nvnCommandBufferBindTextures");
    entry(0x1180, "nvnCommandBufferBindTexturesDeferred");
    entry(0x1190, "nvnCommandBufferBindCoverageModulationTable");
    entry(0x1198, "nvnCommandBufferSetShaderScratchMemory");
    REQUIRE(m.arena->Write<u64>(path + 0x7b20, 0x3000));
    REQUIRE(m.arena->Write<u32>(path + 0x7710, 1));
    constexpr std::array layout{Descriptor{{ResourceKind::Uniform, 0, 0}, 0, 0},
                                Descriptor{{ResourceKind::Uniform, 1, 0}, 1, 0},
                                Descriptor{{ResourceKind::Texture, 1, 1}, 1, 34}};
    m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}, layout};
    const ImageView color{{PoolId{1}, 0xc000, 256, 0}, Format::Rgba8Unorm, {8, 8}, Linear{32}};
    m.inputs.color = Pinned<ColorTarget>{{color}, std::make_shared<int>()};
    m.inputs.viewport = Viewport{0, 0, 8, 8, 0, 1, {}};
    const auto submit = [&](u64 list) {
        REQUIRE(m.arena->Write(kBuilder, list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    };
    for (u32 mode : {0u, 1u, 2u}) {
        CAPTURE(mode);
        REQUIRE(m.arena->Write(path + 0x28, mode));
        REQUIRE(m.arena->Write(handles, first));
        m.Run(image + 0x16010, {path});
        REQUIRE_FALSE(m.error);
        for (u64 stage : {0u, 1u}) {
            REQUIRE(m.arena->Write(kBuilder + 8, kGpu + 0x2000 + 256 * stage));
            m.Run(image + 0x15f10, {path, stage, 0, kBuilder, 16 + 16 * stage});
            REQUIRE_FALSE(m.error);
        }
        m.Run(image + 0x162d0, {path, 1, 1, 0});
        REQUIRE_FALSE(m.error);
        m.Call("nvnCommandBufferSetTexturePool", {kCommand, textures});
        m.Call("nvnCommandBufferSetSamplerPool", {kCommand, samplers});
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        REQUIRE(m.arena->Write<u64>(kStack - 16, 0));
        if (mode != 2) {
            REQUIRE(m.arena->Write(handles, second));
        }
        submit(list);
        if (mode == 2) {
            CHECK(m.arena->Read<u32>(path + 0x7b18) == 2);
            REQUIRE(m.arena->Write(ranges + 16, kGpu + 0x2200));
            REQUIRE(m.arena->Write(handles, second));
            submit(list);
            REQUIRE(m.arena->Write<u64>(ranges, 0));
            REQUIRE(m.arena->Write<u64>(handles, 0));
        }
    }
    m.Drain();
    REQUIRE(m.trace.sampled.size() == 4);
    REQUIRE(m.trace.draw_buffers.size() == 8);
    for (u32 i = 0; i < 4; ++i) {
        CHECK(m.trace.sampled[i].image.storage.offset == (i == 3 ? 4096 : 0));
        CHECK(m.trace.draw_buffers[i * 2] == BufferRange{PoolId{1}, 0x2000, 16, 1});
        CHECK(m.trace.draw_buffers[i * 2 + 1] == BufferRange{PoolId{1}, i == 3 ? 0x2200u : 0x2100u, 32, 1});
    }
}

TEST_CASE("A64 descriptor handles check each ID before packing the two fields", "[handles]") {
    Machine m;
    MakeDescriptorStorage(m);
    CHECK(m.Call("nvnDeviceGetTextureHandle", {kDevice, 0xabcde, 0x123}) == 0x123abcde);
    CHECK(m.Call("nvnDeviceGetTextureHandle", {kDevice, 0xfffff, 0xfff}) == 0xffffffff);
    CHECK(m.Call("nvnDeviceGetSeparateSamplerHandle", {kDevice, 0xfff}) == 0xfff00000);
    CHECK(m.Call("nvnDeviceGetSeparateTextureHandle", {kDevice, 0xfffff}) == 0x1000fffff);
    CHECK(m.Call("nvnDeviceGetTexelFetchHandle", {kDevice, 0}) == 0x100000000);
    CHECK(m.Call("nvnDeviceGetImageHandle", {kDevice, 0xfffff}) == 0xfffff);
    const auto get = m.Lookup("nvnDeviceGetTextureHandle");
    for (auto id : {0x100000u, 0xffffffffu}) {
        m.Run(get, {kDevice, id, 1});
        CHECK(m.error == Error::InvalidHandle);
        m.Run(m.Lookup("nvnDeviceGetSeparateTextureHandle"), {kDevice, id});
        CHECK(m.error == Error::InvalidHandle);
    }
    for (auto id : {0x1000u, 0xffffffffu}) {
        m.Run(get, {kDevice, 1, id});
        CHECK(m.error == Error::InvalidHandle);
        m.Run(m.Lookup("nvnDeviceGetSeparateSamplerHandle"), {kDevice, id});
        CHECK(m.error == Error::InvalidHandle);
    }
    m.Run(get, {kDevice + 8, 1, 2});
    CHECK(m.error == Error::InvalidObject);
}

TEST_CASE("Amberlith NvTexture registers both descriptors and stores the combined handle",
          "[.amberlith][handles]") {
    constexpr u64 image = 0x400000, path = 0x100000, stack = kStack - 0x200;
    constexpr u64 textures = path + 0x63d0, samplers = path + 0x63f0, sampler = path + 0x74d0;
    Machine m;
    std::ifstream file("amberlith.nro", std::ios::binary);
    std::vector<u8> code(0x190000);
    REQUIRE(file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));
    REQUIRE(m.arena->Map(image, code.size(), T::Code, P::ReadExecute, code).Ok());
    REQUIRE(m.arena->Map(image + 0x2870000, 0x10000, T::Normal, P::ReadWrite).Ok());
    REQUIRE(m.arena->Map(path, 0x10000, T::Normal, P::ReadWrite).Ok());
    m.Start(cpu::CodeImage{image, code.size(), {}});
    m.Initialize();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    REQUIRE(m.Call("nvnTexturePoolInitialize", {textures, kPool, 0x4000, 512}) == 1);
    REQUIRE(m.Call("nvnSamplerPoolInitialize", {samplers, kPool, 0x8000, 512}) == 1);
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 8, 8});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
    m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnSamplerInitialize", {sampler, kBuilder}) == 1);
    REQUIRE(m.arena->Write(path + 0xfc8, m.Lookup("nvnTexturePoolRegisterTexture")));
    REQUIRE(m.arena->Write(path + 0xfe0, m.Lookup("nvnSamplerPoolRegisterSampler")));
    REQUIRE(m.arena->Write(path + 0xf68, m.Lookup("nvnDeviceGetTextureHandle")));
    REQUIRE(m.arena->Write(path + 0x6ad8, std::array<u32, 2>{256, 256}));
    REQUIRE(m.arena->Write(stack + 0x68, kDevice));
    REQUIRE(m.arena->Write(stack + 8, kCaller + 4));
    m.calls.clear();
    cpu::Registers regs{};
    regs.pc = image + 0x172d4;
    regs.sp = stack;
    regs.x[21] = kFirst;
    regs.x[24] = regs.x[27] = path;
    regs.x[25] = path + 0x4000;
    CHECK(m.RunRegisters(regs) == 0);
    REQUIRE_FALSE(m.error);
    CHECK(m.calls == std::vector{Function::TexturePoolRegisterTexture, Function::SamplerPoolRegisterSampler,
                                 Function::DeviceGetTextureHandle});
    CHECK(m.arena->Read<u64>(path + 0x76d0) == 0x10000100);
    CHECK(m.arena->Read<u32>(kStorage + 0x6000) == 0x58d24908);
    CHECK(m.arena->Read<u32>(kStorage + 0xa000) != 0);
}

struct TexturedFixture : GraphicsFixture<Trace> {
    std::array<u64, 2> ProgramTextures() {
        constexpr auto constant = [](u32 reg, u64 bank, u64 word) {
            return 0x4c98078000070000 | bank << 34 | word << 20 | reg;
        };
        REQUIRE(m.arena->Write(kReadStorage + 128 + 9 * sizeof(u64), constant(3, 4, 0)));
        constexpr std::array<u64, 7> fragment{kSchedule,
                                              constant(4, 6, 4),
                                              constant(5, 2, 0),
                                              constant(6, 2, 10),
                                              kSchedule,
                                              0xde800007a0670400,
                                              kExit};
        REQUIRE(m.arena->Write(kReadStorage + 512 + 128, fragment));
        REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
        m.trace.scene = true;
        return RegisterTextures();
    }

    void Begin() {
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        Target(kFirst);
        BindScene();
        m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 0, 1, kGpu + 0x4000, 16});
        m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 1, 3, kGpu + 0x5000, 32});
    }
};

TEST_CASE_METHOD(TexturedFixture, "A64 graphics resolves separate handle words at each draw") {
    const auto combined = ProgramTextures();
    const auto texture = m.Call("nvnDeviceGetSeparateTextureHandle", {kDevice, 8});
    const auto sampler = m.Call("nvnDeviceGetSeparateSamplerHandle", {kDevice, 3});
    constexpr auto op = kReadStorage + 512 + 128 + 5 * sizeof(u64);
    constexpr u64 combine = 0x4c47020800870606;
    REQUIRE(m.arena->Write(op, std::array<u64, 3>{combine, 0xde800007a0670400, kExit}));
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
    Begin();
    const auto bind = [&](u64 slot, u64 handle) {
        m.Call("nvnCommandBufferBindTexture", {kCommand, 1, slot, handle});
    };
    const auto draw = [&] { m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3}); };
    SECTION("missing texture") {
        bind(0, sampler);
    }
    SECTION("missing sampler") {
        bind(1, texture);
        m.Call("nvnCommandBufferBindTexture", {kCommand, 0, 0, sampler});
    }
    SECTION("combined texture") {
        bind(1, combined[1]);
        bind(0, sampler);
    }
    SECTION("sampler with texture bits") {
        bind(1, texture);
        bind(0, combined[0]);
    }
    SECTION("tagged texture with sampler bits") {
        bind(1, texture | sampler);
        bind(0, sampler);
    }
    SECTION("overwritten sampler") {
        bind(1, texture);
        bind(0, sampler);
        REQUIRE(m.arena->Write(kReadStorage + 0x3000 + 3 * 32, DescriptorWords{}));
    }
    SECTION("the sampler comes from slot zero and does not change the original words") {
        bind(1, texture);
        bind(0, sampler);
        draw();
        bind(0, m.Call("nvnDeviceGetSeparateSamplerHandle", {kDevice, 0}));
        draw();
        Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
        REQUIRE_FALSE(m.error);
        m.Drain();
        REQUIRE(m.trace.sampled.size() == 2);
        CHECK(m.trace.sampled[0].image == m.Image(kSecond)->value);
        CHECK(m.trace.sampled[1].image == m.trace.sampled[0].image);
        REQUIRE(m.trace.sampled[0].description);
        REQUIRE(m.trace.sampled[1].description);
        CHECK(m.trace.sampled[0].description->min_filter == SamplerFilter::Nearest);
        CHECK(m.trace.sampled[1].description->min_filter == SamplerFilter::Linear);
        REQUIRE(m.trace.handle_tables.size() == 2);
        CHECK(m.trace.handle_tables[0] == std::array<u32, 12>{0, 1, 2, 3, 4, 5, 6, 7, 3 << 20, 0, 8, 1});
        return;
    }
    draw();
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    CHECK(m.error == Error::Unsupported);
    m.Drain();
    CHECK(m.trace.sampled.empty());
    CHECK(m.trace.empty_samples.empty());
}

TEST_CASE_METHOD(TexturedFixture, "A64 split handles require distinct aligned driver slots") {
    ProgramTextures();
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto bind = m.Lookup("nvnCommandBufferBindProgram");
    for (const auto& [bank, word] : {std::pair{2u, 6u}, {2u, 9u}, {2u, 10u}, {2u, 72u}, {3u, 8u}}) {
        CAPTURE(bank, word);
        const u64 combine = 0x4c47020000070606 | (u64{bank} << 34) | (u64{word} << 20);
        REQUIRE(m.arena->Write(kReadStorage + 512 + 128 + 5 * sizeof(u64),
                               std::array<u64, 3>{combine, 0xde800007a0670400, kExit}));
        REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
        m.Run(bind, {kCommand, kProgram, 3});
        CHECK(m.error == Error::Unsupported);
    }
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
}

TEST_CASE_METHOD(TexturedFixture,
                 "Only an implicit zero handle with an empty header uses the reserved sampler") {
    ProgramTextures();
    Begin();
    constexpr auto tic = kReadStorage + 0x2000, tsc = kReadStorage + 0x3000;
    SECTION("an absent binding snapshots the verified empty slot") {
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        Submit(list);
        REQUIRE_FALSE(m.error);
        REQUIRE(m.arena->Write(tic, 1u));
        Submit(list);
        CHECK(m.error == Error::Unsupported);
        REQUIRE(m.arena->Write(tsc, DescriptorWords{}));
        m.Drain();
        REQUIRE(m.trace.handle_tables.size() == 1);
        CHECK(m.trace.handle_tables.front() == std::array<u32, 12>{0, 1, 2, 3, 4, 5, 6, 7});
        CHECK(m.trace.sampled.empty());
        REQUIRE(m.trace.empty_samples.size() == 1);
        const SamplerDescription reserved{SamplerFilter::Linear,       SamplerFilter::Linear,
                                          SamplerMipFilter::None,      SamplerAddress::ClampToEdge,
                                          SamplerAddress::ClampToEdge, SamplerAddress::ClampToEdge};
        CHECK(m.trace.empty_samples.front() == reserved);
    }
    SECTION("explicit zero resolves a registered image") {
        m.Call("nvnTexturePoolRegisterTexture", {kTextures, 0, kSecond, 0});
        m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, 0});
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
        Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
        REQUIRE_FALSE(m.error);
        m.Drain();
        REQUIRE(m.trace.sampled.size() == 1);
        CHECK(m.trace.sampled.front().image == m.Image(kSecond)->value);
        CHECK(m.trace.empty_samples.empty());
    }
    SECTION("invalid bindings fail before registration") {
        SECTION("explicit zero") {
            m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, 0});
        }
        SECTION("explicit zero in a texture array") {
            REQUIRE(m.arena->Write(kReadStorage + 0x4000, u64{}));
            m.Call("nvnCommandBufferBindTextures", {kCommand, 1, 1, 1, kReadStorage + 0x4000});
        }
        SECTION("deferred texture array changed to zero before submission") {
            REQUIRE(m.arena->Write(kReadStorage + 0x4000, u64{7}));
            m.Call("nvnCommandBufferBindTexturesDeferred", {kCommand, 1, 1, 1, kReadStorage + 0x4000});
            REQUIRE(m.arena->Write(kReadStorage + 0x4000, u64{}));
        }
        SECTION("explicit unregistered image") {
            m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, 9});
        }
        SECTION("a registered header changed to zeros") {
            m.Call("nvnTexturePoolRegisterTexture", {kTextures, 0, kSecond, 0});
            REQUIRE(m.arena->Write(tic, DescriptorWords{}));
        }
        SECTION("a registered storage image changed to zeros") {
            m.Call("nvnTexturePoolRegisterImage", {kTextures, 0, kSecond, 0});
            REQUIRE(m.arena->Write(tic, DescriptorWords{}));
        }
        SECTION("unbound required uniform") {
            m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 1, 3, 0, 0});
        }
        SECTION("another pool initialized a reserved sampler at the same address") {
            REQUIRE(m.Call("nvnSamplerPoolInitialize", {kSamplers + 0x100, kShaders, 0x3000, 32}) == 1);
        }
        SECTION("modified sampler words") {
            REQUIRE(m.arena->Write(tsc, DescriptorWords{}));
        }
        SECTION("guest replacement of the reserved sampler") {
            m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
            m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
            m.Call("nvnSamplerPoolRegisterSamplerBuilder", {kSamplers, 0, kBuilder});
        }
        SECTION("dead texture pool") {
            m.Call("nvnTexturePoolFinalize", {kTextures});
        }
        SECTION("dead sampler pool") {
            m.Call("nvnSamplerPoolFinalize", {kSamplers});
        }
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
        Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
        CHECK(m.error == Error::Unsupported);
        CHECK(m.trace.registered.empty());
        CHECK(m.trace.empty_samples.empty());
    }
}

TEST_CASE_METHOD(TexturedFixture,
                 "Shader metadata selects nonzero slots and keeps each draw's driver table") {
    const auto [first, second] = ProgramTextures();
    const auto begin = [&] {
        Begin();
        m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 0, first});
    };
    const auto draw = [&] { m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3}); };
    REQUIRE(m.arena->Write(kReadStorage + 0x2000 + 28, 1u));
    begin();
    draw();
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    CHECK(m.error == Error::Unsupported);
    CHECK(m.trace.registered.empty());
    begin();
    m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, second});
    m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 1, 3, kGpu + 0x5000, 16});
    draw();
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    CHECK(m.error == Error::Unsupported);
    CHECK(m.trace.registered.empty());
    begin();
    m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, second});
    draw();
    Target(kSecond);
    m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 0, second});
    m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, first});
    m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 1, 3, kGpu + 0x6000, 32});
    draw();
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnProgramFinalize", {kProgram});
    Submit(list);
    REQUIRE_FALSE(m.error);
    Submit(list);
    REQUIRE_FALSE(m.error);
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, list});
    m.Drain();
    REQUIRE(m.trace.registered.size() == 1);
    REQUIRE(m.trace.handle_tables.size() == 4);
    REQUIRE(m.trace.draw_buffers.size() == 8);
    REQUIRE(m.trace.sampled.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) {
        CAPTURE(i);
        const auto decoy = static_cast<u32>(i % 2 ? second : first);
        const auto sampled = static_cast<u32>(i % 2 ? first : second);
        CHECK(m.trace.handle_tables[i] == std::array<u32, 12>{0, 1, 2, 3, 4, 5, 6, 7, decoy, 0, sampled, 0});
        CHECK(m.trace.sampled_bindings[i] == std::pair{1u, 34u});
        CHECK(m.trace.sampled[i].image == m.Image(i % 2 ? kFirst : kSecond)->value);
        CHECK(m.trace.draw_buffers[2 * i].offset == 0x4000);
        CHECK(m.trace.draw_buffers[2 * i + 1].offset == (i % 2 ? 0x6000 : 0x5000));
    }
}

TEST_CASE("A64 draws resolve registered descriptors in queue order and pin submitted snapshots",
          "[handles]") {
    Machine m;
    m.trace.pool_spacing = 0x10000;
    CreateTargets(m);
    constexpr u64 backing = kPool + 0x200, ta = kPool + 0x400, tb = ta + 32, sa = tb + 32, sb = sa + 32;
    const auto initialize = [&] {
        m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
        m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kReadStorage, 0x10000});
        m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {backing, kBuilder}) == 1);
    };
    initialize();
    REQUIRE(m.Call("nvnTexturePoolInitialize", {ta, backing, 0, 32}) == 1);
    REQUIRE(m.Call("nvnTexturePoolInitialize", {tb, backing, 1024, 32}) == 1);
    REQUIRE(m.Call("nvnSamplerPoolInitialize", {sa, backing, 2048, 32}) == 1);
    REQUIRE(m.Call("nvnSamplerPoolInitialize", {sb, backing, 3072, 32}) == 1);
    m.Call("nvnTexturePoolRegisterTexture", {ta, 7, kFirst, 0});
    m.Call("nvnTexturePoolRegisterTexture", {tb, 7, kSecond, 0});
    m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
    m.Call("nvnSamplerPoolRegisterSamplerBuilder", {sa, 3, kBuilder});
    m.Call("nvnSamplerBuilderSetMinMagFilter", {kBuilder, 0, 0});
    m.Call("nvnSamplerBuilderSetWrapMode", {kBuilder, 5, 6, 7});
    REQUIRE(m.arena->Write(kReadback + 4096, std::array{0.f, 1.f, 0.f, 1.f}));
    m.Call("nvnSamplerBuilderSetBorderColor", {kBuilder, kReadback + 4096});
    m.Call("nvnSamplerPoolRegisterSamplerBuilder", {sb, 3, kBuilder});
    const auto handle = m.Call("nvnDeviceGetTextureHandle", {kDevice, 7, 3});
    constexpr std::array layout{Descriptor{{ResourceKind::Texture, 1, 1}, 1, 34}};
    m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}, layout};
    const auto target = m.Image(kFirst);
    REQUIRE(target);
    m.inputs.color = Pinned<ColorTarget>{{target->value}, target->owner};
    m.inputs.viewport = Viewport{0, 0, 8, 6, 0, 1, {}};
    const auto begin = [&] { m.Call("nvnCommandBufferBeginRecording", {kCommand}); };
    const auto bind = [&](u64 value) { m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, value}); };
    const auto select = [&](u64 t, u64 s) {
        m.Call("nvnCommandBufferSetTexturePool", {kCommand, t});
        m.Call("nvnCommandBufferSetSamplerPool", {kCommand, s});
    };
    const auto draw = [&] { m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3}); };
    const auto end = [&] { return m.Call("nvnCommandBufferEndRecording", {kCommand}); };
    const auto submit = [&](u64 list, u64 queue = kQueue) {
        REQUIRE(m.arena->Write(kName + 0x200, list));
        m.Run(m.Lookup("nvnQueueSubmitCommands"), {queue, 1, kName + 0x200});
    };
    SECTION("A handle can be bound before the draw selects its descriptor pools") {
        begin();
        bind(handle);
        select(ta, sa);
        draw();
        submit(end());
        REQUIRE_FALSE(m.error);
        m.Drain();
        REQUIRE(m.trace.sampled.size() == 1);
        CHECK(m.trace.sampled.front().image == m.Image(kFirst)->value);
    }
    SECTION("A pool switch affects an already bound slot only on its own queue") {
        constexpr u64 other = kData + 0x6000;
        m.Call("nvnTexturePoolRegisterTexture", {ta, 8, kSecond, 0});
        m.Call("nvnTexturePoolRegisterTexture", {tb, 8, kFirst, 0});
        const auto decoy = m.Call("nvnDeviceGetTextureHandle", {kDevice, 8, 3});
        m.Call("nvnQueueBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnQueueBuilderSetDefaults", {kBuilder});
        REQUIRE(m.Call("nvnQueueInitialize", {other, kBuilder}) == 1);
        begin();
        select(ta, sa);
        m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 0, decoy});
        bind(handle);
        draw();
        m.Call("nvnCommandBufferSetTexturePool", {kCommand, tb});
        draw();
        m.Call("nvnCommandBufferSetSamplerPool", {kCommand, sb});
        draw();
        submit(end());
        REQUIRE_FALSE(m.error);
        begin();
        draw();
        const auto again = end();
        submit(again, other);
        CHECK(m.error == Error::Unsupported);
        begin();
        select(ta, sa);
        bind(handle);
        submit(end(), other);
        REQUIRE_FALSE(m.error);
        submit(again);
        REQUIRE_FALSE(m.error);
        m.Drain();
        REQUIRE(m.trace.sampled.size() == 4);
        CHECK(m.trace.sampled_bindings == std::vector<std::pair<u32, u32>>(4, {1, 34}));
        const auto& samples = m.trace.sampled;
        CHECK(samples[0].image == m.Image(kFirst)->value);
        CHECK(samples[1].image == m.Image(kSecond)->value);
        CHECK(samples[0].sampler == samples[1].sampler);
        CHECK(samples[2].sampler != samples[1].sampler);
        CHECK(samples[3].sampler == samples[2].sampler);
        CHECK(samples[3].image == samples[1].image);
        CHECK(samples[0].description == SamplerDescription{SamplerFilter::Linear, SamplerFilter::Linear});
        CHECK(samples[2].description == SamplerDescription{.address_u = SamplerAddress::ClampToBorder,
                                                           .address_v = SamplerAddress::MirroredRepeat,
                                                           .address_w = SamplerAddress::ClampToEdge,
                                                           .border_color = {0, 1, 0, 1}});
    }
    SECTION("Registration changes are visible to the next submission only") {
        begin();
        select(ta, sa);
        bind(handle);
        draw();
        const auto list = end();
        submit(list);
        REQUIRE_FALSE(m.error);
        m.Call("nvnTexturePoolRegisterTexture", {ta, 7, kSecond, 0});
        m.Call("nvnSamplerPoolRegisterSamplerBuilder", {sa, 3, kBuilder});
        m.Call("nvnTextureFinalize", {kFirst});
        m.Call("nvnTextureFinalize", {kSecond});
        submit(list);
        REQUIRE_FALSE(m.error);
        m.Call("nvnMemoryPoolFinalize", {backing});
        submit(list);
        REQUIRE(m.error);
        CHECK_FALSE(m.arena->Unmap(kReadStorage, 0x10000).Ok());
        m.trace.generation = 9;
        m.Drain();
        REQUIRE(m.trace.sampled.size() == 2);
        CHECK(m.trace.sampled[0].image.storage == BufferRange{PoolId{1}, 0, 512, 9});
        CHECK(m.trace.sampled[1].image.storage == BufferRange{PoolId{1}, 4096, 512, 9});
        CHECK(m.trace.sampled[0].sampler != m.trace.sampled[1].sampler);
        REQUIRE(m.trace.sampled[0].description);
        REQUIRE(m.trace.sampled[1].description);
        CHECK(m.trace.sampled[0].description->min_filter == SamplerFilter::Linear);
        CHECK(m.trace.sampled[1].description->min_filter == SamplerFilter::Nearest);
        CHECK(m.arena->Unmap(kReadStorage, 0x10000).Ok());
    }
    SECTION("Failed selections, missing registrations and malformed handles do not replace queue state") {
        begin();
        m.Run(m.Lookup("nvnCommandBufferSetTexturePool"), {kCommand, sa});
        CHECK(m.error == Error::InvalidObject);
        select(ta, sa);
        bind(handle);
        submit(end());
        REQUIRE_FALSE(m.error);
        for (u64 invalid : {handle | (u64{1} << 40), handle + 1, handle + (1 << 20), handle + 32}) {
            begin();
            select(tb, sb);
            bind(invalid);
            draw();
            submit(end());
            REQUIRE(m.error);
        }
        begin();
        draw();
        const auto list = end();
        submit(list);
        REQUIRE_FALSE(m.error);
        m.arena->Base()[kReadStorage + 7 * 32] ^= 1;
        submit(list);
        REQUIRE(m.error);
        m.Call("nvnTexturePoolRegisterImage", {ta, 7, kFirst, 0});
        submit(list);
        REQUIRE(m.error);
        m.Drain();
        REQUIRE(m.trace.sampled.size() == 1);
        CHECK(m.trace.sampled.front().image.storage.offset == 0);
    }
    SECTION("Neither a new descriptor object nor reused backing can satisfy an old recording") {
        begin();
        select(ta, sa);
        bind(handle);
        draw();
        const auto list = end();
        m.Call("nvnTexturePoolFinalize", {ta});
        REQUIRE(m.Call("nvnTexturePoolInitialize", {ta, backing, 0, 32}) == 1);
        m.Call("nvnTexturePoolRegisterTexture", {ta, 7, kFirst, 0});
        submit(list);
        REQUIRE(m.error);
        begin();
        select(ta, sa);
        bind(handle);
        draw();
        const auto newer = end();
        m.Call("nvnMemoryPoolFinalize", {backing});
        initialize();
        submit(newer);
        REQUIRE(m.error);
        m.Drain();
        CHECK(m.trace.sampled.empty());
    }
    SECTION("A closed texture backing cannot be revived by reusing its GPU address") {
        constexpr u64 storage = 0x100000, object = kPool + 0x600, image = kPool + 0x800;
        m.trace.pool_spacing = 0x30000;
        REQUIRE(m.arena->Map(storage, 0x10000, T::Normal, P::ReadWrite).Ok());
        m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
        m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, storage, 0x10000});
        m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {object, kBuilder}) == 1);
        const auto address = m.Call("nvnMemoryPoolGetBufferAddress", {object});
        constexpr u64 builder = kBuilder + 0x200;
        m.Call("nvnTextureBuilderSetDevice", {builder, kDevice});
        m.Call("nvnTextureBuilderSetDefaults", {builder});
        m.Call("nvnTextureBuilderSetSize2D", {builder, 8, 8});
        m.Call("nvnTextureBuilderSetFormat", {builder, 0x25});
        m.Call("nvnTextureBuilderSetStorage", {builder, object, 0});
        REQUIRE(m.Call("nvnTextureInitialize", {image, builder}) == 1);
        m.Call("nvnTexturePoolRegisterTexture", {ta, 7, image, 0});
        m.Call("nvnTextureFinalize", {image});
        begin();
        select(ta, sa);
        bind(handle);
        draw();
        const auto list = end();
        submit(list);
        REQUIRE_FALSE(m.error);
        m.Call("nvnMemoryPoolFinalize", {object});
        CHECK_FALSE(m.arena->Unmap(storage, 0x10000).Ok());
        m.Drain();
        REQUIRE(m.trace.sampled.size() == 1);
        CHECK(m.trace.sampled[0].image.storage.pool == PoolId{3});
        REQUIRE(m.arena->Unmap(storage, 0x10000).Ok());
        REQUIRE(m.arena->Map(storage, 0x10000, T::Normal, P::ReadWrite).Ok());
        m.trace.pool_spacing = 0x20000;
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {object, kBuilder}) == 1);
        CHECK(m.Call("nvnMemoryPoolGetBufferAddress", {object}) == address);
        submit(list);
        REQUIRE(m.error);
    }
    SECTION("Modified words and unsupported views or sampler state cannot sample as defaults") {
        begin();
        select(ta, sa);
        bind(handle);
        draw();
        const auto list = end();
        m.arena->Base()[kReadStorage + 2048 + 3 * 32] ^= 1;
        submit(list);
        REQUIRE(m.error);
        m.Call("nvnSamplerBuilderSetMaxAnisotropy", {kBuilder}, 2.f);
        m.Call("nvnSamplerPoolRegisterSamplerBuilder", {sa, 3, kBuilder});
        submit(list);
        REQUIRE(m.error);
        m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
        m.Call("nvnSamplerPoolRegisterSamplerBuilder", {sa, 3, kBuilder});
        m.Call("nvnTextureViewSetDefaults", {kBuilder});
        m.Call("nvnTextureViewSetSwizzle", {kBuilder, 4, 3, 2, 5});
        m.Call("nvnTexturePoolRegisterTexture", {ta, 7, kFirst, kBuilder});
        submit(list);
        REQUIRE(m.error);
        m.Drain();
        CHECK(m.trace.sampled.empty());
    }
}

TEST_CASE("A64 sampler pools write Maxwell words at the pool offset plus the slot stride") {
    Machine m;
    MakeDescriptorStorage(m);
    constexpr auto base = kStorage + 0xf800;
    std::memset(m.arena->Base() + base - 1, 0xa5, 2050);
    REQUIRE(m.Call("nvnSamplerPoolInitialize", {kFirst, kPool, 0xf800, 64}) == 1);
    CHECK(m.Call("nvnSamplerPoolGetMemoryPool", {kFirst}) == kPool);
    CHECK(m.Call("nvnSamplerPoolGetMemoryOffset", {kFirst}) == 0xf800);
    CHECK(m.Call("nvnSamplerPoolGetSize", {kFirst}) == 64);
    CHECK((m.arena->Read<Words>(base) == Words{0x00026492, 0x00000362, 0x00f00000}));
    CHECK((m.arena->Read<Words>(base + 32) == Words{0x00126492, 0x00000362, 0x00f00000}));
    CHECK(m.arena->Read<u8>(base - 1) == 0xa5);
    CHECK(m.arena->Read<u8>(base + 64) == 0xa5);

    m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
    m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnSamplerBuilderSetMinMagFilter", {kBuilder, 3, 1});
    m.Call("nvnSamplerBuilderSetWrapMode", {kBuilder, 1, 6, 5});
    m.Call("nvnSamplerBuilderSetCompare", {kBuilder, 1, 7});
    m.Call("nvnSamplerBuilderSetReductionFilter", {kBuilder, 2});
    cpu::Registers clamp{};
    clamp.pc = kCaller;
    clamp.sp = kStack;
    clamp.x[16] = m.Lookup("nvnSamplerBuilderSetLodClamp");
    clamp.x[0] = kBuilder;
    clamp.v[0].low = std::bit_cast<u32>(1.5f);
    clamp.v[1].low = std::bit_cast<u32>(6.25f);
    m.RunRegisters(clamp);
    REQUIRE_FALSE(m.error);
    m.Call("nvnSamplerBuilderSetLodBias", {kBuilder}, -0.75f);
    m.Call("nvnSamplerBuilderSetLodSnap", {kBuilder}, 0.25f);
    m.Call("nvnSamplerBuilderSetMaxAnisotropy", {kBuilder}, 4);
    REQUIRE(m.arena->Write(kReadback, std::array{0.25f, 0.5f, 0.75f, 1.f}));
    m.Call("nvnSamplerBuilderSetBorderColor", {kBuilder, kReadback});
    REQUIRE(m.Call("nvnSamplerInitialize", {kSecond, kBuilder}) == 1);
    CHECK(m.Call("nvnSamplerPoolRegisterSamplerBuilder", {kFirst, 62, kBuilder}) == kFirst);
    m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
    CHECK(m.Call("nvnSamplerPoolRegisterSampler", {kFirst, 63, kSecond}) == kFirst);
    constexpr Words expected{0x00227ac8, 0x01f40ba2, 0x89640180, 0x0e1bc000,
                             0x3e800000, 0x3f000000, 0x3f400000, 0x3f800000};
    CHECK((m.arena->Read<Words>(base + 62 * 32) == expected));
    CHECK((m.arena->Read<Words>(base + 63 * 32) == expected));
    CHECK(m.arena->Read<u8>(base + 62 * 32 - 1) == 0xa5);
    CHECK(m.arena->Read<u8>(base + 2048) == 0xa5);
    m.Call("nvnSamplerBuilderSetMinMagFilter", {kBuilder, 5, 0});
    m.Call("nvnSamplerBuilderSetWrapMode", {kBuilder, 2, 3, 4});
    m.Call("nvnSamplerBuilderSetCompare", {kBuilder, 0, 1});
    m.Call("nvnSamplerBuilderSetReductionFilter", {kBuilder, 1});
    m.Call("nvnSamplerBuilderSetLodBias", {kBuilder}, 60);
    m.Call("nvnSamplerBuilderSetMaxAnisotropy", {kBuilder}, 16);
    REQUIRE(m.arena->Write(kReadback, std::array{-1.f, 2.f, 0.003f, 0.f}));
    m.Call("nvnSamplerBuilderSetBorderColor", {kBuilder, kReadback});
    m.Call("nvnSamplerPoolRegisterSamplerBuilder", {kFirst, 62, kBuilder});
    constexpr Words saturated{0x007261af, 0x00f007e1, 0x00f00000, 0x00aff000,
                              0xbf800000, 0x40000000, 0x3b449ba6, 0};
    CHECK((m.arena->Read<Words>(base + 62 * 32) == saturated));
    constexpr std::array<u32, 4> raw{0xffffffff, 0x80000000, 0x7f800000, 0x7fa00000};
    REQUIRE(m.arena->Write(kReadback, raw));
    m.Call("nvnSamplerBuilderSetBorderColorui", {kBuilder, kReadback});
    m.Call("nvnSamplerPoolRegisterSamplerBuilder", {kFirst, 62, kBuilder});
    CHECK((m.arena->Read<Words>(base + 62 * 32) ==
           Words{0x007261af, 0x00f007e1, 0x00f00000, 0x0ff00000, raw[0], raw[1], raw[2], raw[3]}));
    m.Call("nvnSamplerFinalize", {kSecond});
    m.Run(m.Lookup("nvnSamplerPoolRegisterSampler"), {kFirst, 63, kSecond});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnSamplerPoolFinalize", {kFirst});
    CHECK((m.arena->Read<Words>(base + 63 * 32) == expected));
}

TEST_CASE("Descriptor pools reject inaccessible storage and stale objects before writing") {
    Machine m;
    m.trace.keep_pins = false;
    MakeDescriptorStorage(m);
    const auto init = m.Lookup("nvnSamplerPoolInitialize");
    const auto write = m.Lookup("nvnSamplerPoolRegisterSamplerBuilder");
    constexpr u64 builder = kBuilder + 0x100;
    m.Call("nvnSamplerBuilderSetDevice", {builder, kDevice});
    m.Call("nvnSamplerBuilderSetDefaults", {builder});
    std::memset(m.arena->Base() + kStorage, 0xa5, 0x10000);
    for (auto [offset, count] : std::array<std::pair<u64, u64>, 7>{
             {{0, 0}, {0, 0xffffffff}, {1, 2}, {~u64{31}, 2}, {1ull << 32, 2}, {0xffe0, 2}, {0, 4097}}}) {
        CAPTURE(offset, count);
        CHECK(m.Call("nvnSamplerPoolInitialize", {kFirst, kPool, offset, count}) == 0);
    }
    m.Run(init, {kStack - 8, kPool, 0, 2});
    CHECK(m.error == Error::InvalidMemory);
    CHECK(m.Call("nvnSamplerPoolInitialize", {kStorage + 32, kPool, 0, 2}) == 0);
    CHECK(m.arena->Read<u8>(kStorage) == 0xa5);
    CHECK(m.arena->Read<u8>(kStorage + 0xffe0) == 0xa5);
    const auto page = m.arena->HostPage();
    REQUIRE(m.arena->Protect(kStorage, page, P::Read).Ok());
    m.Run(init, {kFirst, kPool, 0, 3});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Protect(kStorage, page, P::ReadWrite).Ok());
    REQUIRE(m.Call("nvnSamplerPoolInitialize", {kFirst, kPool, 0, 3}) == 1);
    const auto serial = m.arena->Read<u64>(kFirst);
    REQUIRE(serial);
    m.Run(init, {kFirst, kPool, 0, 4});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnTexturePoolGetSize"), {kFirst});
    CHECK(m.error == Error::InvalidObject);
    m.Run(m.Lookup("nvnTexturePoolFinalize"), {kFirst});
    CHECK(m.error == Error::InvalidObject);
    for (u64 id : {0xffffffffu, 3u}) {
        m.Run(write, {kFirst, id, builder});
        CHECK(m.error == Error::InvalidMemory);
    }
    m.Run(write, {kFirst, 2, kStack - 40});
    CHECK(m.error == Error::InvalidMemory);
    m.Call("nvnSamplerBuilderSetDefaults", {kSecond});
    m.Run(write, {kFirst, 2, kSecond});
    CHECK(m.error == Error::InvalidObject);
    REQUIRE(m.arena->Write(builder, u8{6}));
    m.Run(write, {kFirst, 2, builder});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnSamplerBuilderSetDefaults", {builder});
    REQUIRE(m.arena->Protect(kStorage, page, P::Read).Ok());
    m.Run(write, {kFirst, 2, builder});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Protect(kStorage, page, P::ReadWrite).Ok());
    m.Call("nvnMemoryPoolFinalize", {kPool});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    m.Run(write, {kFirst, 2, builder});
    CHECK(m.error == Error::InvalidObject);
    m.Run(m.Lookup("nvnSamplerPoolGetSize"), {kFirst});
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.arena->Read<u8>(kStorage + 64) == 0xa5);
    CHECK(m.arena->Read<u8>(kStorage + 96) == 0xa5);
    m.Call("nvnSamplerPoolFinalize", {kFirst});
    m.Run(write, {kFirst, 2, builder});
    CHECK(m.error == Error::InvalidObject);
    REQUIRE(m.Call("nvnSamplerPoolInitialize", {kFirst, kPool, 0, 3}) == 1);
    const auto fresh = m.arena->Read<u64>(kFirst);
    REQUIRE(fresh);
    REQUIRE(m.arena->Write(kFirst, *serial));
    m.Run(write, {kFirst, 2, builder});
    CHECK(m.error == Error::InvalidObject);
    REQUIRE(m.arena->Write(kFirst, *fresh));
    m.Call("nvnSamplerPoolRegisterSamplerBuilder", {kFirst, 2, builder});
    CHECK(m.arena->Read<u32>(kStorage + 64) == 0x26400);
    m.Call("nvnMemoryPoolFinalize", {kPool});
    m.Run(m.Lookup("nvnDeviceFinalize"), {kDevice});
    CHECK(m.error == Error::InvalidState);
    m.Call("nvnSamplerPoolFinalize", {kFirst});
    m.Call("nvnDeviceFinalize", {kDevice});
    m.Call("nvnDeviceBuilderSetDefaults", {kSecond});
    REQUIRE(m.Call("nvnDeviceInitialize", {kDevice, kSecond}) == 1);
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x21});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    CHECK(m.Call("nvnSamplerPoolInitialize", {kFirst, kPool, 0, 2}) == 0);
    m.Call("nvnMemoryPoolFinalize", {kPool});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    REQUIRE(m.Call("nvnSamplerPoolInitialize", {kFirst, kPool, 0xffe0, 1}) == 1);
    m.Run(write, {kFirst, 0, builder});
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.arena->Read<u8>(kStorage + 0xffe0) == 0xa5);
}

TEST_CASE("A64 texture pools encode Maxwell parent, layer, mip and swizzle words") {
    Machine m;
    MakeDescriptorStorage(m);
    constexpr auto base = kStorage + 0xffa0, view = kBuilder + 0x100;
    std::memset(m.arena->Base() + base - 1, 0xcc, 98);
    REQUIRE(m.Call("nvnTexturePoolInitialize", {kFirst, kPool, 0xffa0, 3}) == 1);
    CHECK(m.Call("nvnTexturePoolGetSize", {kFirst}) == 3);
    CHECK(m.Call("nvnTexturePoolGetMemoryPool", {kFirst}) == kPool);
    CHECK(m.Call("nvnTexturePoolGetMemoryOffset", {kFirst}) == 0xffa0);
    CHECK(m.arena->Read<u8>(base) == 0xcc);
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetTarget", {kBuilder, 4});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
    m.Call("nvnTextureBuilderSetSize3D", {kBuilder, 16, 16, 4});
    m.Call("nvnTextureBuilderSetLevels", {kBuilder, 3});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0x1000});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    m.Call("nvnTextureViewSetDefaults", {view});
    m.Call("nvnTextureViewSetTarget", {view, 1});
    m.Call("nvnTextureViewSetLayers", {view, 2, 1});
    m.Call("nvnTextureViewSetLevels", {view, 1, 2});
    m.Call("nvnTextureViewSetFormat", {view, 0x9a});
    m.Call("nvnTextureViewSetSwizzle", {view, 3, 4, 1, 0});
    CHECK(m.Call("nvnTexturePoolRegisterTexture", {kFirst, 0, kSecond, 0}) == kFirst);
    m.Call("nvnTexturePoolRegisterTexture", {kFirst, 1, kSecond, view});
    m.Call("nvnTexturePoolRegisterImage", {kFirst, 2, kSecond, view});
    constexpr Words array{0x58d24908, 0x1000,     0x00600001, 0x20070008,
                          0xea80000f, 0x8003000f, 0x03000000, 0x20};
    constexpr Words sampled{0x0e9a4908, 0x2000,     0x00600001, 0x20070008,
                            0xe882000f, 0x8000000f, 0x03000000, 0x21};
    constexpr Words image{0x0e9a4908, 0x2000,     0x01600001, 0x20070008,
                          0xe882000f, 0x8000000f, 0x03000000, 0x21};
    CHECK((m.arena->Read<Words>(base) == array));
    CHECK((m.arena->Read<Words>(base + 32) == sampled));
    CHECK((m.arena->Read<Words>(base + 64) == image));
    CHECK(m.arena->Read<u8>(base - 1) == 0xcc);
    CHECK(m.arena->Read<u8>(base + 96) == 0xcc);
    const auto register_image = m.Lookup("nvnTexturePoolRegisterImage");
    m.Run(register_image, {kFirst, 3, kSecond, 0});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(register_image, {kFirst, 2, kSecond, kStack - 8});
    CHECK(m.error == Error::InvalidMemory);
    m.Call("nvnTextureViewSetFormat", {view, 0x34});
    m.Run(register_image, {kFirst, 2, kSecond, view});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnTextureViewSetFormat", {view, 0x25});
    m.Call("nvnTextureViewSetLayers", {view, 2, 2});
    m.Run(register_image, {kFirst, 2, kSecond, view});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnTextureViewSetLayers", {view, 4, 1});
    m.Run(register_image, {kFirst, 2, kSecond, view});
    CHECK(m.error == Error::InvalidState);
    m.Call("nvnTextureFinalize", {kSecond});
    m.Run(register_image, {kFirst, 2, kSecond, 0});
    CHECK(m.error == Error::InvalidObject);
    constexpr auto source = kPool + 0x400, memory_builder = kBuilder + 0x200;
    m.trace.pool_spacing = 0x10000;
    m.Call("nvnMemoryPoolBuilderSetDefaults", {memory_builder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {memory_builder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {memory_builder, kReadStorage, 0x10000});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {source, memory_builder}) == 1);
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, source, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    m.Call("nvnMemoryPoolFinalize", {source});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {source, memory_builder}) == 1);
    m.Run(register_image, {kFirst, 2, kSecond, 0});
    CHECK(m.error == Error::InvalidObject);
    CHECK((m.arena->Read<Words>(base + 64) == image));
    m.Call("nvnTexturePoolFinalize", {kFirst});
    m.Run(m.Lookup("nvnTexturePoolGetSize"), {kFirst});
    CHECK(m.error == Error::InvalidObject);
}

TEST_CASE("Texture registration retains native pitch, block depth and depth channels") {
    Machine m;
    MakeDescriptorStorage(m);
    REQUIRE(m.Call("nvnTexturePoolInitialize", {kFirst, kPool, 0xffe0, 1}) == 1);
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    const auto check = [&](u64 target, u64 format, u64 h, u64 d, u64 stride, const Words& expected) {
        CAPTURE(target, format, stride);
        m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
        m.Call("nvnTextureBuilderSetTarget", {kBuilder, target});
        m.Call("nvnTextureBuilderSetFormat", {kBuilder, format});
        m.Call("nvnTextureBuilderSetSize3D", {kBuilder, 8, h, d});
        if (stride) {
            m.Call("nvnTextureBuilderSetFlags", {kBuilder, 0x10});
            m.Call("nvnTextureBuilderSetStride", {kBuilder, stride});
        }
        m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, format == 0x34 ? 0u : 0x1000u});
        REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
        m.Call("nvnTexturePoolRegisterTexture", {kFirst, 0, kSecond, 0});
        CHECK((m.arena->Read<Words>(kStorage + 0xffe0) == expected));
        m.Call("nvnTextureFinalize", {kSecond});
    };
    check(1, 0x9a, 6, 1, 64, {0x54e24908, 0x1000, 0x00400001, 2, 0xe3800007, 0x80000005, 0, 0});
    check(2, 0x25, 4, 4, 0, {0x58d24908, 0x1000, 0x00600001, 0x70080, 0xe9000007, 0x80030003, 0x03000000, 0});
    check(0, 0x25, 1, 1, 0, {0x58d24908, 0x1000, 0x00600001, 0x70000, 0xe8000007, 0x80000000, 0x03000000, 0});
    check(1, 0x34, 6, 1, 0, {0x7017ffaf, 0, 0x00600001, 0x70000, 0xe8800007, 0x80000005, 0x03000000, 0});
}

TEST_CASE("Queue status reads a live queue without issuing, retiring or writing fault info") {
    Machine m;
    m.Start();
    m.Initialize();
    const auto query = m.Lookup("nvnQueueGetError");
    constexpr auto info = kBuilder + 0x100;
    constexpr u64 sentinel = 0xdeadbeef01234567;
    REQUIRE(m.arena->Write(info, sentinel));
    CHECK(m.Run(query, {kQueue, 0}) == 0);
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueSubmitCommands", {kQueue, 0, 0});
    CHECK(m.Run(query, {kQueue, info}) == 0);
    REQUIRE_FALSE(m.error);
    CHECK(m.trace.issued.empty());
    m.Call("nvnQueueFlush", {kQueue});
    CHECK(m.Run(query, {kQueue, kCode}) == 0);
    REQUIRE_FALSE(m.error);
    CHECK(m.trace.issued.size() == 1);
    CHECK(m.trace.completed.empty());
    m.Call("nvnQueueFinish", {kQueue});
    CHECK(m.trace.completed.size() == 1);
    CHECK(m.Run(query, {kQueue, info}) == 0);
    REQUIRE_FALSE(m.error);
    const auto old = m.arena->Read<QueueId>(kQueue);
    REQUIRE(old);
    m.Call("nvnQueueFinalize", {kQueue});
    CHECK(m.Run(query, {kQueue, info}) == kQueue);
    CHECK(m.error == Error::InvalidObject);
    REQUIRE(m.Call("nvnQueueInitialize", {kQueue, kBuilder}) == 1);
    CHECK(m.Call("nvnQueueGetError", {kQueue, info}) == 0);
    REQUIRE(m.arena->Write(kQueue, *old));
    CHECK(m.Run(query, {kQueue, info}) == kQueue);
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.arena->Read<u64>(info) == sentinel);
}

TEST_CASE("A failed replay stops queue status instead of reporting a GPU result") {
    Machine m;
    m.trace.pool_spacing = 0x10000;
    RecordColors(m);
    const auto query = m.Lookup("nvnQueueGetError");
    m.trace.unavailable = true;
    const auto pumped = m.guest.Pump();
    REQUIRE_FALSE(pumped);
    CHECK(pumped.error() == Error::InvalidMemory);
    CHECK(m.Run(query, {kQueue, kBuilder}) == kQueue);
    CHECK(m.error == Error::InvalidMemory);
    CHECK(m.trace.issued.empty());
}

TEST_CASE("Queue builder size overrides are independent, including explicit zero") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr auto output = kBuilder + 0x80;
    constexpr auto other = kQueue + 0x1000;
    const auto command = m.Lookup("nvnQueueBuilderGetCommandMemorySize");
    REQUIRE(m.arena->Write(output, ~u64{}));
    CHECK(m.Run(command, {kBuilder, output}) == 0);
    REQUIRE_FALSE(m.error);
    CHECK(m.arena->Read<u64>(output) == 0xffffffff00000000);
    m.Call("nvnQueueBuilderSetCommandMemorySize", {kBuilder, 0});
    m.Call("nvnQueueBuilderSetComputeMemorySize", {kBuilder, 0x1ffffffff});
    CHECK(m.Run(command, {kBuilder, output}) == 1);
    CHECK(m.arena->Read<u32>(output) == 0);
    CHECK(m.Call("nvnQueueBuilderGetComputeMemorySize", {kBuilder, output}) == 1);
    CHECK(m.arena->Read<u32>(output) == 0xffffffff);
    CHECK(m.Call("nvnQueueBuilderGetControlMemorySize", {kBuilder, output}) == 0);
    CHECK(m.arena->Read<u32>(output) == 0);
    CHECK(m.Run(command, {kBuilder, kCode}) == kBuilder);
    CHECK(m.error == Error::InvalidMemory);
    CHECK(m.Run(command, {kStack - 8, output}) == kStack - 8);
    CHECK(m.error == Error::InvalidMemory);
    m.Run(m.Lookup("nvnQueueInitialize"), {other, kBuilder});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnQueueBuilderSetDefaults", {kBuilder});
    CHECK(m.Run(command, {kBuilder, output}) == 0);
    REQUIRE_FALSE(m.error);
    CHECK(m.Call("nvnQueueInitialize", {other, kBuilder}) == 1);
}

TEST_CASE("Queue memory requirements use the device defaults, not the caller's allocation") {
    Machine m;
    m.Start();
    m.Initialize();
    const auto required = m.Lookup("nvnQueueBuilderGetQueueMemorySize");
    CHECK(m.Run(required, {kBuilder}) == 0x5e000);
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueBuilderSetQueueMemory", {kBuilder, kGpu, 0x7000});
    CHECK(m.Call("nvnQueueBuilderGetMemory", {kBuilder}) == kGpu);
    CHECK(m.Call("nvnQueueBuilderGetMemorySize", {kBuilder}) == 0x7000);
    m.Call("nvnQueueBuilderSetQueuePriority", {kBuilder, 37});
    CHECK(m.Call("nvnQueueBuilderGetQueuePriority", {kBuilder}) == 37);
    m.Run(m.Lookup("nvnQueueBuilderSetPrimaryQueue"), {kBuilder, kCommand});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnQueueBuilderSetPrimaryQueue", {kBuilder, kQueue});
    CHECK(m.Run(required, {kBuilder}) == 0x5e000);
    m.Call("nvnQueueBuilderSetFlags", {kBuilder, 2});
    m.Call("nvnQueueBuilderSetCommandMemorySize", {kBuilder, 0x30000});
    m.Call("nvnQueueBuilderSetComputeMemorySize", {kBuilder, 0x507ff});
    m.Call("nvnQueueBuilderSetControlMemorySize", {kBuilder, 0x7000});
    m.Call("nvnQueueBuilderSetCommandFlushThreshold", {kBuilder, 0x9000});
    CHECK(m.Run(required, {kBuilder}) == 0x90000);
    m.Call("nvnQueueBuilderSetFlags", {kBuilder, 0x80});
    CHECK(m.Run(required, {kBuilder}) == kBuilder);
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnQueueBuilderSetDefaults", {kBuilder});
    CHECK(m.Call("nvnQueueBuilderGetMemory", {kBuilder}) == 0);
    CHECK(m.Call("nvnQueueBuilderGetQueuePriority", {kBuilder}) == 100);
    CHECK(m.Run(required, {kBuilder}) == 0x5e000);
    m.Call("nvnQueueFinalize", {kQueue});
    for (auto name : {"nvnQueueResetMemoryUsageCounts", "nvnQueueGetTotalCommandMemoryUsed",
                      "nvnQueueGetTotalComputeMemoryUsed", "nvnQueueGetTotalControlMemoryUsed"}) {
        CAPTURE(name);
        CHECK(m.Run(m.Lookup(name), {kQueue}) == kQueue);
        CHECK(m.error == Error::InvalidObject);
    }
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

void CompleteNext(Machine& m) {
    const auto next = m.trace.NextCompletion();
    REQUIRE(next);
    REQUIRE(m.guest.Complete(*next));
}

TEST_CASE("A recorded fence and wait bind in command order, including on resubmission") {
    Machine m;
    CreateTargets(m);
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    CHECK(m.Call("nvnCommandBufferFenceSync", {kCommand, kSync, 0, 0}) == kCommand);
    CHECK(m.Call("nvnCommandBufferWaitSync", {kCommand, kSync}) == kCommand);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 32);
    const auto inner = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &inner, sizeof(inner));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferCallCommands", {kCommand, 1, kBuilder});
    m.Call("nvnCommandBufferBarrier", {kCommand, 1});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 3);
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, list});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, inner});
    m.Call("nvnQueueFlush", {kQueue});
    CHECK(m.trace.barriers == 0);
    REQUIRE(m.trace.issued.size() == 1);
    CHECK_FALSE(m.guest.Complete({QueueId{1}, SubmissionId{2}}));
    CompleteNext(m);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 2);
    REQUIRE((m.guest.Pump() == 2u));
    CHECK(m.trace.barriers == 1);
    CHECK(m.trace.waits == 1);
    CompleteNext(m);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 2);
    CompleteNext(m);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 0);
    m.Drain();
    CHECK(m.trace.barriers == 2);
    CHECK(m.trace.waits == 2);
}

TEST_CASE("An invalid suffix cannot publish a recorded fence or consume a queue value") {
    Machine m;
    m.Start();
    m.Initialize();
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto fence = m.Lookup("nvnCommandBufferFenceSync");
    m.Run(fence, {kCommand, kSync, 1, 0});
    CHECK(m.error == Error::Unsupported);
    m.Run(fence, {kCommand, kSync, 0, 1});
    CHECK(m.error == Error::Unsupported);
    m.Run(fence, {kCommand, kFirst, 0, 0});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnCommandBufferFenceSync", {kCommand, kSync, 0, 0});
    SECTION("invalid command") {
        m.Call("nvnCommandBufferBarrier", {kCommand, 0x100});
    }
    SECTION("finalized and reinitialized sync") {
        m.Call("nvnSyncFinalize", {kSync});
        REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    }
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    REQUIRE(m.error);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 3);
    CHECK((m.guest.Pump() == 0u));
    m.Call("nvnQueueFenceSync", {kQueue, kSync, 0, 0});
    m.Drain();
    REQUIRE(m.trace.completed.size() == 1);
    CHECK(m.trace.completed.front().id == SubmissionId{1});
}

TEST_CASE("A recorded wait does not stall earlier commands or follow a reused producer") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr auto producer = kStorage;
    REQUIRE(m.Call("nvnQueueInitialize", {producer, kBuilder}) == 1);
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBarrier", {kCommand, 1});
    m.Call("nvnCommandBufferWaitSync", {kCommand, kSync});
    m.Call("nvnCommandBufferBarrier", {kCommand, 1});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    CHECK(m.error == Error::InvalidState);
    CHECK((m.guest.Pump() == 0u));
    const std::array future{Submission{QueueId{1}, SubmissionId{1}}};
    m.inputs.waits = future;
    m.Call("nvnQueueSubmitCommands", {producer, 0, 0});
    m.inputs = {};
    m.Call("nvnQueueFenceSync", {producer, kSync, 0, 0});
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnSyncFinalize", {kSync});
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    REQUIRE((m.guest.Pump() == 1u));
    CHECK(m.trace.barriers == 1);
    CompleteNext(m);
    REQUIRE((m.guest.Pump() == 1u));
    CHECK(m.trace.barriers == 1);
    CompleteNext(m);
    m.Drain();
    CHECK(m.trace.barriers == 2);
    CHECK(m.trace.waits == 2);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 3);
}

TEST_CASE("Without OpenGL, sync interop returns the driver failure and preserves outputs") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr u64 sentinel = 0x5a5a5a5a5a5a5a5a;
    std::memcpy(m.arena->Base() + kSync, &sentinel, sizeof(sentinel));
    CHECK(m.Call("nvnSyncInitializeFromFencedGLSync", {kSync, kDevice, 1, kBuilder}) == 0);
    CHECK(m.arena->Read<i32>(kBuilder) == 4);
    CHECK(m.arena->Read<u64>(kSync) == sentinel);
    CHECK(m.Call("nvnSyncInitializeFromFencedGLSync", {kSync, kDevice, 1, 0}) == 0);
    m.Run(m.Lookup("nvnSyncInitializeFromFencedGLSync"), {kSync, kDevice, 1, kStack - 2});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    std::memcpy(m.arena->Base() + kBuilder, &sentinel, sizeof(sentinel));
    CHECK(m.Call("nvnSyncCreateGLSync", {kSync, kBuilder}) == 4);
    CHECK(m.arena->Read<u64>(kBuilder) == sentinel);
}

TEST_CASE("Generation loss after a completed in-list fence cannot signal the tail") {
    Machine m;
    CreateTargets(m);
    constexpr auto tail = kSync + 0x100;
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    REQUIRE(m.Call("nvnSyncInitialize", {tail, kDevice}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBarrier", {kCommand, 1});
    m.Call("nvnCommandBufferFenceSync", {kCommand, kSync, 0, 0});
    const u32 payload = 0x12345678;
    std::memcpy(m.arena->Base() + kBuilder, &payload, sizeof(payload));
    m.Call("nvnCommandBufferUpdateUniformBuffer", {kCommand, kGpu, 128, 20, 4, kBuilder});
    m.Call("nvnCommandBufferFenceSync", {kCommand, tail, 0, 0});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    REQUIRE((m.guest.Pump() == 1u));
    CompleteNext(m);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 0);
    CHECK(m.Call("nvnSyncWait", {tail, 0}) == 2);
    m.trace.unavailable = true;
    CHECK_FALSE(m.guest.Pump());
    CHECK(m.guest.Storage().Failed());
    CHECK(m.trace.signals == 1);
    CHECK(m.trace.issued.empty());
    CHECK_FALSE(m.guest.Complete({QueueId{1}, SubmissionId{2}}));
    CHECK_FALSE(m.trace.staging.expired());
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

TEST_CASE("A64 pool builders switch storage sources and keep live pool queries independent") {
    Machine m;
    m.Start();
    m.Initialize();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x24});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x100002000});
    CHECK(m.Call("nvnMemoryPoolBuilderGetSize", {kBuilder}) == 0x100002000);
    m.Call("nvnMemoryPoolBuilderSetNativeHandleNVX", {kBuilder, 7});
    CHECK(m.Call("nvnMemoryPoolBuilderGetMemory", {kBuilder}) == 0);
    CHECK(m.Call("nvnMemoryPoolBuilderGetSize", {kBuilder}) == 0);
    CHECK(m.Call("nvnMemoryPoolBuilderGetDevice", {kBuilder}) == kDevice);
    CHECK(m.Call("nvnMemoryPoolBuilderGetFlags", {kBuilder}) == 0x24);
    m.Run(m.Lookup("nvnMemoryPoolInitialize"), {kPool, kBuilder});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x2000});
    CHECK(m.Call("nvnMemoryPoolBuilderGetMemory", {kBuilder}) == kStorage);
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    m.Call("nvnMemoryPoolBuilderSetNativeHandleNVX", {kBuilder, 8});
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    CHECK(m.Call("nvnMemoryPoolBuilderGetDevice", {kBuilder}) == 0);
    CHECK(m.Call("nvnMemoryPoolBuilderGetFlags", {kBuilder}) == 0);
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    CHECK(m.Call("nvnMemoryPoolInitialize", {kSecond, kBuilder}) == 0);
    CHECK(m.Call("nvnMemoryPoolGetSize", {kPool}) == 0x2000);
    CHECK(m.Call("nvnMemoryPoolGetFlags", {kPool}) == 0x24);
    CHECK(m.Call("nvnMemoryPoolMap", {kPool}) == kStorage);
    CHECK(m.Call("nvnMemoryPoolGetBufferAddress", {kPool}) == kGpu);
    m.Run(m.Lookup("nvnMemoryPoolBuilderGetFlags"), {kStack - 8});
    CHECK(m.error == Error::InvalidMemory);
    m.Call("nvnMemoryPoolFinalize", {kPool});
    m.Run(m.Lookup("nvnMemoryPoolGetSize"), {kPool});
    CHECK(m.error == Error::InvalidObject);
}

TEST_CASE("A64 buffer slices check device, serial, pool identity and mapping bounds") {
    Machine m;
    m.Start();
    m.Initialize();
    constexpr u64 builder = kBuilder + 0x100;
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x24});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    m.Run(m.Lookup("nvnBufferBuilderSetDevice"), {builder, kDevice + 8});
    CHECK(m.error == Error::InvalidObject);
    m.Call("nvnBufferBuilderSetDevice", {builder, kDevice});
    m.Call("nvnBufferBuilderSetDefaults", {builder});
    CHECK(m.Call("nvnBufferBuilderGetDevice", {builder}) == kDevice);
    const auto initialize = m.Lookup("nvnBufferInitialize");
    m.Call("nvnBufferBuilderSetStorage", {builder, kPool, 0xf800, 0x800});

    SECTION("Invalid and unresolved slices cannot publish a buffer") {
        m.Run(initialize, {kStack - 4, builder});
        CHECK(m.error == Error::InvalidMemory);
        m.Run(initialize, {kFirst, kStack - 8});
        CHECK(m.error == Error::InvalidMemory);
        m.trace.unavailable = true;
        m.Run(initialize, {kFirst, builder});
        CHECK(m.error == Error::InvalidMemory);
        m.trace.unavailable = false;
        for (const auto& [offset, size] :
             std::array<std::pair<u64, u64>, 4>{{{~u64{}, 1}, {1, ~u64{}}, {0x10000, 1}, {0, 0}}}) {
            m.Call("nvnBufferBuilderSetStorage", {builder, kPool, offset, size});
            m.Run(initialize, {kFirst, builder});
            CHECK(m.error == Error::InvalidMemory);
            CHECK(m.arena->Read<u64>(kFirst) == 0);
        }
        m.Call("nvnBufferBuilderSetStorage", {builder, kPool, 0, 1});
        std::memset(m.arena->Base() + builder, 0, sizeof(u64));
        m.Run(initialize, {kFirst, builder});
        CHECK(m.error == Error::InvalidObject);
        return;
    }

    REQUIRE(m.Call("nvnBufferInitialize", {kFirst, builder}) == 1);
    m.Run(initialize, {kFirst, builder});
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Call("nvnBufferBuilderGetMemoryPool", {builder}) == kPool);
    CHECK(m.Call("nvnBufferBuilderGetMemoryOffset", {builder}) == 0xf800);
    CHECK(m.Call("nvnBufferBuilderGetSize", {builder}) == 0x800);
    CHECK(m.Call("nvnBufferGetMemoryPool", {kFirst}) == kPool);
    CHECK(m.Call("nvnBufferGetMemoryOffset", {kFirst}) == 0xf800);
    CHECK(m.Call("nvnBufferGetSize", {kFirst}) == 0x800);
    CHECK(m.Call("nvnBufferGetAddress", {kFirst}) == kGpu + 0xf800);
    CHECK(m.Call("nvnBufferMap", {kFirst}) == kStorage + 0xf800);

    SECTION("Flush and invalidate use buffer-relative offsets") {
        m.Call("nvnBufferBuilderSetStorage", {builder, kPool, 0x400, 0x800});
        REQUIRE(m.Call("nvnBufferInitialize", {kSecond, builder}) == 1);
        m.Call("nvnBufferBuilderSetDefaults", {builder});
        CHECK(m.Call("nvnBufferBuilderGetMemoryPool", {builder}) == 0);
        CHECK(m.Call("nvnBufferBuilderGetMemoryOffset", {builder}) == 0);
        CHECK(m.Call("nvnBufferBuilderGetSize", {builder}) == 0);
        CHECK(m.Call("nvnBufferMap", {kSecond}) == kStorage + 0x400);
        for (const auto name : {"nvnBufferFlushMappedRange", "nvnBufferInvalidateMappedRange",
                                "nvnMemoryPoolFlushMappedRange", "nvnMemoryPoolInvalidateMappedRange"}) {
            const bool buffer = std::string_view{name}.starts_with("nvnBuffer");
            const auto object = buffer ? kSecond : kPool;
            const u64 size = buffer ? 0x800 : 0x10000;
            CHECK(m.Call(name, {object, size - 1, 1}) == object);
            const auto call = m.Lookup(name);
            for (const auto offset : {size, ~u64{}}) {
                CHECK(m.Run(call, {object, offset, 1}) == object);
                CHECK(m.error == Error::InvalidMemory);
            }
            m.Run(call, {object, 1, ~u64{}});
            CHECK(m.error == Error::InvalidMemory);
        }
    }

    SECTION("Reusing a guest address does not revive its previous serial") {
        const auto old = m.arena->Read<u64>(kFirst);
        REQUIRE(old);
        m.Call("nvnBufferFinalize", {kFirst});
        REQUIRE(m.Call("nvnBufferInitialize", {kFirst, builder}) == 1);
        std::memcpy(m.arena->Base() + kFirst, &*old, sizeof(u64));
        m.Run(m.Lookup("nvnBufferMap"), {kFirst});
        CHECK(m.error == Error::InvalidObject);
        m.Run(m.Lookup("nvnBufferFinalize"), {kFirst});
        CHECK(m.error == Error::InvalidObject);
    }

    SECTION("A retired pool stays pinned but cannot be replaced under a buffer") {
        m.Call("nvnMemoryPoolFinalize", {kPool});
        CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
        m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kReadStorage, 0x10000});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
        m.Run(m.Lookup("nvnBufferGetAddress"), {kFirst});
        CHECK(m.error == Error::InvalidObject);
        m.Run(m.Lookup("nvnBufferMap"), {kFirst});
        CHECK(m.error == Error::InvalidObject);
        m.Run(initialize, {kSecond, builder});
        CHECK(m.error == Error::InvalidObject);
        m.Call("nvnMemoryPoolFinalize", {kPool});
        m.Call("nvnCommandBufferFinalize", {kCommand});
        m.Call("nvnQueueFinalize", {kQueue});
        m.Run(m.Lookup("nvnDeviceFinalize"), {kDevice});
        CHECK(m.error == Error::InvalidState);
        m.Call("nvnBufferFinalize", {kFirst});
        CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
        m.Run(m.Lookup("nvnBufferFinalize"), {kFirst});
        CHECK(m.error == Error::InvalidObject);
        m.Call("nvnDeviceFinalize", {kDevice});
    }

    SECTION("CPU-inaccessible pools give no mapping") {
        m.Call("nvnBufferFinalize", {kFirst});
        m.Call("nvnMemoryPoolFinalize", {kPool});
        m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x21});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
        m.Call("nvnBufferBuilderSetStorage", {builder, kPool, 1, 32});
        REQUIRE(m.Call("nvnBufferInitialize", {kFirst, builder}) == 1);
        CHECK(m.Call("nvnMemoryPoolMap", {kPool}) == 0);
        CHECK(m.Call("nvnBufferMap", {kFirst}) == 0);
        CHECK(m.Call("nvnBufferGetAddress", {kFirst}) == kGpu + 1);
        m.Run(m.Lookup("nvnBufferFlushMappedRange"), {kFirst, 0, 32});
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
    for (auto [item, value] : std::array<std::pair<u32, u32>, 14>{{{0, 55},
                                                                   {1, 8},
                                                                   {0x0f, 32},
                                                                   {0x10, 32},
                                                                   {0x11, 256},
                                                                   {0x12, 256},
                                                                   {0x13, 4},
                                                                   {0x14, 8},
                                                                   {0x15, 512},
                                                                   {0x16, 256},
                                                                   {0x24, 1048576},
                                                                   {0x25, 4096},
                                                                   {0x36, 32},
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

    SECTION("View offsets use the parent chain and exclude the texture's pool offset") {
        constexpr u64 v = tile;
        m.Call("nvnTextureBuilderSetTarget", {b, 4});
        m.Call("nvnTextureBuilderSetDepth", {b, 2});
        REQUIRE(m.Call("nvnTextureBuilderGetStorageSize", {b}) == 49152);
        REQUIRE(m.Call("nvnTextureInitialize", {texture, b}) == 1);
        m.Call("nvnTextureViewSetDefaults", {v});
        CHECK(m.Call("nvnTextureGetViewOffset", {texture, v}) == 0);
        m.Call("nvnTextureViewSetFormat", {v, 0x9a});
        m.Call("nvnTextureViewSetTarget", {v, 4});
        constexpr std::array<u64, 3> offsets{0, 16384, 20480};
        for (u64 layer : {0u, 1u}) {
            m.Call("nvnTextureViewSetLayers", {v, layer, 1});
            for (u64 mip = 0; mip < offsets.size(); ++mip) {
                m.Call("nvnTextureViewSetLevels", {v, mip, 0});
                const auto offset = 24576 * layer + offsets[mip];
                CHECK(m.Call("nvnTextureBuilderGetViewOffset", {b, v}) == offset);
                CHECK(m.Call("nvnTextureGetViewOffset", {texture, v}) == offset);
            }
        }
        m.Call("nvnTextureViewSetLevels", {v, 2, 2});
        m.Run(m.Lookup("nvnTextureGetViewOffset"), {texture, v});
        CHECK(m.error == Error::InvalidState);
        m.Call("nvnTextureViewSetLevels", {v, 1, 2});
        m.Call("nvnTextureViewSetLayers", {v, 1, 2});
        m.Run(m.Lookup("nvnTextureBuilderGetViewOffset"), {b, v});
        CHECK(m.error == Error::InvalidState);
        m.Run(m.Lookup("nvnTextureGetViewOffset"), {texture, kStack - 8});
        CHECK(m.error == Error::InvalidMemory);
        m.Call("nvnTextureFinalize", {texture});
        m.Run(m.Lookup("nvnTextureGetViewOffset"), {texture, v});
        CHECK(m.error == Error::InvalidObject);
    }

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

TEST_CASE("A64 texture views are copied by value and only compare active overrides") {
    Machine m;
    m.Start();
    constexpr u64 v = kStack - 16, other = kBuilder, out = other + 16;
    auto* bytes = m.arena->Base();
    std::memset(bytes + v - 1, 0xee, 17);
    REQUIRE(m.Call("nvnTextureViewSetDefaults", {v}) == v);
    CHECK(bytes[v - 1] == 0xee);
    CHECK(std::ranges::all_of(std::span{bytes + v, 16}, [](u8 x) { return !x; }));
    m.Call("nvnTextureViewSetDefaults", {other});
    CHECK(m.Call("nvnTextureViewCompare", {v, other}) == 1);
    std::array<u32, 4> words{};
    const auto values = [&] {
        std::memcpy(words.data(), bytes + out, sizeof(words));
        return words;
    };
    std::memset(bytes + out, 0xee, sizeof(words));
    CHECK(m.Call("nvnTextureViewGetLevels", {v, out, out + 4}) == 0);
    CHECK(m.Call("nvnTextureViewGetLayers", {v, out + 8, out + 12}) == 0);
    CHECK(values() == std::array<u32, 4>{});
    CHECK(m.Call("nvnTextureViewGetTarget", {v, out}) == 0);
    CHECK(m.Call("nvnTextureViewGetFormat", {v, out}) == 0);
    CHECK(m.Call("nvnTextureViewGetDepthStencilMode", {v, out}) == 0);
    CHECK(m.Call("nvnTextureViewGetSwizzle", {v, out, out + 4, out + 8, out + 12}) == 0);
    m.Call("nvnTextureViewSetTarget", {v, 0});
    CHECK(m.Call("nvnTextureViewCompare", {v, other}) == 0);
    m.Call("nvnTextureViewSetTarget", {v, 4});
    m.Call("nvnTextureViewSetFormat", {v, 0x9a});
    m.Call("nvnTextureViewSetSwizzle", {v, 3, 5, 0, 1});
    m.Call("nvnTextureViewSetDepthStencilMode", {v, 1});
    m.Call("nvnTextureViewSetLevels", {v, 1, 2});
    m.Call("nvnTextureViewSetLayers", {v, 513, 300});
    std::memcpy(bytes + other, bytes + v, 16);
    CHECK(m.Call("nvnTextureViewCompare", {v, other}) == 1);
    CHECK(m.Call("nvnTextureViewGetLevels", {v, out, out + 4}) == 1);
    CHECK(m.Call("nvnTextureViewGetLayers", {v, out + 8, out + 12}) == 1);
    CHECK(values() == std::array<u32, 4>{1, 2, 513, 300});
    CHECK(m.Call("nvnTextureViewGetDepthStencilMode", {v, out}) == 1);
    CHECK(m.Call("nvnTextureViewGetFormat", {v, out + 4}) == 1);
    CHECK(m.Call("nvnTextureViewGetTarget", {v, out + 8}) == 1);
    CHECK(values() == std::array<u32, 4>{1, 0x9a, 4, 300});
    CHECK(m.Call("nvnTextureViewGetSwizzle", {v, out, out + 4, out + 8, out + 12}) == 1);
    CHECK(values() == std::array<u32, 4>{3, 5, 0, 1});
    m.Run(m.Lookup("nvnTextureViewGetLayers"), {v, out, kStack - 2});
    CHECK(m.error == Error::InvalidMemory);
    CHECK(values()[0] == 3);
    m.Run(m.Lookup("nvnTextureViewCompare"), {v, v + 1});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(m.Lookup("nvnTextureViewSetDefaults"), {v + 1});
    CHECK(m.error == Error::InvalidMemory);
    for (const auto bad : {~u64{}, u64{65536}}) {
        m.Run(m.Lookup("nvnTextureViewSetLevels"), {v, bad, 1});
        CHECK(m.error == Error::InvalidState);
        m.Run(m.Lookup("nvnTextureViewSetLayers"), {v, 0, bad});
        CHECK(m.error == Error::InvalidState);
    }
    m.Run(m.Lookup("nvnTextureViewSetSwizzle"), {v, 2, 3, 4, 6});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnTextureViewSetLevels"), {v, 256, 1});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnTextureViewSetFormat"), {v, 0x10025});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnTextureViewSetTarget"), {v, 257});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnTextureViewSetDepthStencilMode"), {v, 2});
    CHECK(m.error == Error::InvalidState);
    CHECK(m.Call("nvnTextureViewCompare", {v, other}) == 1);
    m.Call("nvnTextureViewSetDepthStencilMode", {v, 0});
    CHECK(m.Call("nvnTextureViewCompare", {v, other}) == 0);
    m.Call("nvnTextureViewSetDefaults", {v});
    m.Call("nvnTextureViewSetDefaults", {other});
    bytes[other + 2] = 3;
    CHECK(m.Call("nvnTextureViewCompare", {v, other}) == 1);
}

TEST_CASE("A64 image regions use the selected mip's extent and effective format") {
    Machine m;
    CreateTargets(m);
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x9a});
    m.Call("nvnTextureBuilderSetLevels", {kBuilder, 3});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    constexpr u64 view = kBuilder + 32;
    constexpr std::array<i32, 6> too_wide{0, 0, 0, 5, 3, 1}, fits{0, 0, 0, 4, 3, 1};
    m.Call("nvnTextureViewSetDefaults", {view});
    m.Call("nvnTextureViewSetFormat", {view, 0x25});
    m.Call("nvnTextureViewSetLevels", {view, 1, 2});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, too_wide.data(), sizeof(too_wide));
    const auto copy = m.Lookup("nvnCommandBufferCopyTextureToBuffer");
    m.Run(copy, {kCommand, kSecond, view, kBuilder, kGpu + 8192});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
    std::memcpy(m.arena->Base() + kBuilder, fits.data(), sizeof(fits));
    m.Run(copy, {kCommand, kSecond, view, kBuilder, kGpu + 8192});
    REQUIRE_FALSE(m.error);
    m.Call("nvnTextureViewSetDefaults", {view});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Drain();
    REQUIRE(m.trace.reads.size() == 1);
    const auto& image = m.trace.reads.front().image;
    CHECK(image.format == Format::Rgba8Unorm);
    CHECK(image.extent.width == 4);
    CHECK(image.extent.height == 3);
    CHECK(image.storage.offset == 4096 + 512);
    CHECK(image.storage.size == 512);
    REQUIRE(m.Image(kSecond));
    CHECK(m.Image(kSecond)->value.format == Format::Bgra8Unorm);
    CHECK(m.Image(kSecond)->value.levels == 3);
}

TEST_CASE("A64 NvRm surfaces describe the first level, not the entire allocation") {
    Machine m;
    CreateTargets(m);
    constexpr auto out = kBuilder + 0x100;
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 16, 16});
    m.Call("nvnTextureBuilderSetLevels", {kBuilder, 3});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    std::memset(m.arena->Base() + out, 0xee, 0x60);
    m.Call("nvnTextureGetNvRmSurfaceNVX", {kSecond, 0, out});
    constexpr std::array<u32, 22> words{16,   16, 0x00532120, 2, 3, 64,         0,   4096,
                                        0xfe, 1,  0,          0, 0, 0x80000000, 1024};
    CHECK(m.arena->Read<std::array<u32, 22>>(out) == words);
    CHECK(m.arena->Read<u64>(out + 0x58) == 0xeeeeeeeeeeeeeeee);
    const auto get = m.Lookup("nvnTextureGetNvRmSurfaceNVX");
    m.Run(get, {kSecond, 0, kStack - 0x50});
    CHECK(m.error == Error::InvalidMemory);
    m.Call("nvnMemoryPoolFinalize", {kPool});
    m.Run(get, {kSecond, 0, out});
    CHECK(m.error == Error::InvalidObject);
}

TEST_CASE("A64 API 55.15 reports pitched BGRA8 storage and writes bytes without channel conversion") {
    Machine m{nullptr, 15};
    CreateTargets(m);
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetFlags", {kBuilder, 0x10});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x9a});
    m.Call("nvnTextureBuilderSetStride", {kBuilder, 64});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    constexpr auto out = kBuilder + 128;
    m.Call("nvnTextureGetNvRmSurfaceNVX", {kSecond, 0, out});
    CHECK(m.arena->Read<u64>(out + 8) == 0x201a22120);
    CHECK(m.arena->Read<u32>(out + 16) == 1);
    CHECK(m.arena->Read<u32>(out + 20) == 64);
    CHECK(m.arena->Read<u64>(out + 56) == 384);
    REQUIRE(m.arena->Write(out, std::array<i32, 6>{7, 4, 0, 1, 2, 1}));
    REQUIRE(m.arena->Write(kReadStorage, u64{0x1020304050607080}));
    m.Call("nvnTextureWriteTexels", {kSecond, 0, out, kReadStorage});
    CHECK(m.arena->Read<u32>(kStorage + 4096 + 284) == 0x50607080);
    CHECK(m.arena->Read<u32>(kStorage + 4096 + 288) == 0);
    CHECK(m.arena->Read<u32>(kStorage + 4096 + 348) == 0x10203040);
}

TEST_CASE("A64 strided texels use the selected mip, layer stride and only the addressed bytes") {
    Machine m;
    CreateTargets(m);
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetTarget", {kBuilder, 4});
    m.Call("nvnTextureBuilderSetSize3D", {kBuilder, 32, 32, 3});
    m.Call("nvnTextureBuilderSetLevels", {kBuilder, 2});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
    constexpr auto view = kBuilder + 128, region = view + 16;
    m.Call("nvnTextureViewSetDefaults", {view});
    m.Call("nvnTextureViewSetLevels", {view, 1, 1});
    m.Call("nvnTextureViewSetLayers", {view, 1, 2});
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{3, 7, 0, 6, 2, 2}));
    constexpr auto src = kReadStorage, dst = kStack - 172;
    auto* bytes = m.arena->Base();
    std::memset(bytes + kStorage, 0xcd, 0x5000);
    std::memset(bytes + dst, 0xa5, 172);
    for (u32 i = 0; i < 156; ++i) {
        bytes[src + i] = static_cast<u8>(i);
    }
    m.Call("nvnTextureWriteTexelsStrided", {kFirst, view, region, src, 32, 100});
    m.Call("nvnTextureFlushTexels", {kFirst, view, region});
    m.Call("nvnTextureInvalidateTexels", {kFirst, view, region});
    m.Call("nvnTextureReadTexelsStrided", {kFirst, view, region, dst, 40, 108});
    for (u32 i = 0; i < 172; ++i) {
        const auto y = i % 108 / 40, x = i % 108 % 40;
        CHECK(bytes[dst + i] == (y < 2 && x < 24 ? i / 108 * 100 + y * 32 + x : 0xa5));
    }
    for (u32 layer = 0; layer < 3; ++layer) {
        const auto base = kStorage + layer * 6144 + 4096;
        CHECK(bytes[base + 12 + 208] == (layer ? (layer - 1) * 100 : 0xcd));
        CHECK(bytes[base + 512 + 12] == (layer ? (layer - 1) * 100 + 32 : 0xcd));
        CHECK(bytes[base + 512 + 11] == 0xcd);
        CHECK(bytes[base - 1] == 0xcd);
    }
}

TEST_CASE("A64 texel transfers reject invalid ranges before copying any bytes") {
    Machine m;
    CreateTargets(m);
    constexpr auto region = kBuilder + 128;
    const auto write = m.Lookup("nvnTextureWriteTexelsStrided");
    const auto read = m.Lookup("nvnTextureReadTexels");
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    std::memset(m.arena->Base() + kStorage, 0xc5, 512);
    for (const u64 stride : std::array<u64, 3>{31, ~u64{}, 1ull << 62}) {
        m.Run(write, {kFirst, 0, region, kReadStorage, stride});
        CHECK(m.error == Error::InvalidState);
    }
    m.Run(write, {kFirst, 0, region, kStack - 191});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(read, {kFirst, 0, region, kCode});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(read, {kFirst, 0, region, kStorage + 4});
    CHECK(m.error == Error::InvalidMemory);
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, 1, 8, 6, 1}));
    m.Run(write, {kFirst, 0, region, kReadStorage});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnTextureFlushTexels"), {kFirst, 0, region});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnTextureInvalidateTexels"), {kFirst, 0, kStack - 20});
    CHECK(m.error == Error::InvalidMemory);
    m.Call("nvnMemoryPoolFinalize", {kPool});
    m.Run(read, {kFirst, 0, region, kReadStorage});
    CHECK(m.error == Error::InvalidObject);
    CHECK(std::ranges::all_of(std::span{m.arena->Base() + kStorage, 512}, [](u8 b) { return b == 0xc5; }));
}

TEST_CASE("A64 image routes refuse inaccessible, stale and unsupported arguments before recording") {
    Machine m;
    CreateTargets(m);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto set = m.Lookup("nvnCommandBufferSetRenderTargets");
    m.Run(set, {kCommand, 1, kStack - 4});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(set, {kCommand, 2, kBuilder});
    CHECK(m.error == Error::Unsupported);
    constexpr u64 view = kBuilder + 32;
    std::memcpy(m.arena->Base() + kBuilder, &kFirst, sizeof(kFirst));
    std::memcpy(m.arena->Base() + kBuilder + 8, &view, sizeof(view));
    m.Call("nvnTextureViewSetDefaults", {view});
    m.Call("nvnTextureViewSetFormat", {view, 0x9a});
    m.Run(set, {kCommand, 1, kBuilder, kBuilder + 8});
    CHECK(m.error == Error::Unsupported);
    m.Run(set, {kCommand, 1, kBuilder, kStack - 4});
    CHECK(m.error == Error::InvalidMemory);
    m.Call("nvnTextureViewSetDefaults", {view});
    m.Call("nvnTextureViewSetLayers", {view, 1, 1});
    m.Run(set, {kCommand, 1, kBuilder, kBuilder + 8});
    CHECK(m.error == Error::InvalidState);
    m.Run(m.Lookup("nvnCommandBufferClearColor"), {kCommand, 0, kStack - 12, 15});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(m.Lookup("nvnCommandBufferClearColor"), {kCommand, 0, kBuilder, 7});
    CHECK(m.error == Error::Unsupported);
    const auto copy = m.Lookup("nvnCommandBufferCopyTextureToBuffer");
    m.Run(copy, {kCommand, kFirst, kStack - 8, kBuilder, kGpu});
    CHECK(m.error == Error::InvalidMemory);
    m.Call("nvnTextureViewSetDefaults", {view});
    m.Call("nvnTextureViewSetLevels", {view, 1, 1});
    m.Run(copy, {kCommand, kFirst, view, kBuilder, kGpu});
    CHECK(m.error == Error::InvalidState);
    m.Run(copy, {kCommand, kFirst, 0, kStack - 20, kGpu});
    CHECK(m.error == Error::InvalidMemory);
    const std::array<i32, 6> outside{1, 0, 0, 8, 6, 1};
    std::memcpy(m.arena->Base() + kBuilder, outside.data(), sizeof(outside));
    m.Run(copy, {kCommand, kFirst, 0, kBuilder, kGpu});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnTextureFinalize", {kFirst});
    std::memcpy(m.arena->Base() + kBuilder, &kFirst, sizeof(kFirst));
    m.Run(set, {kCommand, 1, kBuilder});
    CHECK(m.error == Error::InvalidObject);
    m.Run(copy, {kCommand, kFirst, 0, kBuilder, kGpu});
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
}

TEST_CASE("A64 typed clears snapshot values, masks, surfaces and independent rectangles") {
    Machine m;
    CreateTargets(m);
    constexpr u64 sint = kSecond + 0x200, uint = sint + 0x200, region = kBuilder + 32;
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x28});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0x2000});
    REQUIRE(m.Call("nvnTextureInitialize", {sint, kBuilder}) == 1);
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x27});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0x3000});
    REQUIRE(m.Call("nvnTextureInitialize", {uint, kBuilder}) == 1);
    m.Run(m.Lookup("nvnTextureGetNvRmSurfaceNVX"), {uint, 0, kBuilder});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, sint));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    m.Call("nvnCommandBufferSetScissor", {kCommand, 1, 2, 6, 3});
    constexpr std::array<i32, 4> negative{-127, -22, -3, 4};
    constexpr std::array<u32, 4> positive{200, 9, 42, 255};
    REQUIRE(m.arena->Write(kBuilder, negative));
    m.Call("nvnCommandBufferClearColori", {kCommand, 0, kBuilder, 15});
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 1, 0, 4, 5, 1}));
    REQUIRE(m.arena->Write(kBuilder, positive));
    m.Call("nvnCommandBufferClearTextureui", {kCommand, uint, 0, region, kBuilder, 9});
    REQUIRE(m.arena->Write(kBuilder, std::array<f32, 4>{1, 0, 0, 1}));
    m.Call("nvnCommandBufferClearTexture", {kCommand, kFirst, 0, region, kBuilder, 6});
    REQUIRE(m.arena->Write(kBuilder, negative));
    m.Call("nvnCommandBufferClearColori", {kCommand, 0, kBuilder, 10});
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, uint, 0, region, kGpu + 0x8000});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 96 + 12 + 2 * 32 + 2 * 128 + 120);
    m.Call("nvnTextureFinalize", {uint});
    REQUIRE(m.arena->Write(region, list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, region});
    m.Drain();
    const auto& calls = m.trace.color_calls;
    REQUIRE(calls.size() == 4);
    for (u32 i : {0u, 3u}) {
        CHECK(calls[i].first.format == Format::Rgba8Sint);
        CHECK(calls[i].first.storage.offset == 0x2000);
        const auto& color = std::get<gpu::ClearColor>(calls[i].second.value);
        CHECK(std::get<std::array<i32, 4>>(color.value) == negative);
        CHECK(color.mask == (i ? 10 : 15));
        REQUIRE(calls[i].second.region);
        const auto [x, y, w, h] = *calls[i].second.region;
        CHECK(std::array<i64, 4>{x, y, w, h} == std::array<i64, 4>{1, 2, 6, 3});
    }
    REQUIRE(m.trace.reads.size() == 1);
    CHECK(calls[1].first == m.trace.reads.front().image);
    CHECK(calls[1].first.format == Format::Rgba8Uint);
    const auto& color = std::get<gpu::ClearColor>(calls[1].second.value);
    CHECK(std::get<std::array<u32, 4>>(color.value) == positive);
    CHECK(color.mask == 9);
    REQUIRE(calls[1].second.region);
    const auto [x, y, w, h] = *calls[1].second.region;
    CHECK(std::array<i64, 4>{x, y, w, h} == std::array<i64, 4>{0, 1, 4, 5});
    CHECK(calls[2].first.format == Format::Rgba8Unorm);
    CHECK(std::get<gpu::ClearColor>(calls[2].second.value).mask == 6);
}

TEST_CASE("A64 clear routes reject invalid memories, masks, formats and ranges") {
    Machine m;
    CreateTargets(m);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    constexpr u64 region = kBuilder + 32;
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Run(m.Lookup("nvnCommandBufferClearColori"), {kCommand, 0, kStack - 12, 15});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(m.Lookup("nvnCommandBufferClearColorui"), {kCommand, 0, kBuilder, 16});
    CHECK(m.error == Error::Unsupported);
    m.Run(m.Lookup("nvnCommandBufferClearTexturei"), {kCommand, kFirst, 0, region, kBuilder, 1});
    CHECK(m.error == Error::Unsupported);
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{1, 0, 0, 8, 6, 1}));
    m.Run(m.Lookup("nvnCommandBufferClearTexture"), {kCommand, kFirst, 0, region, kBuilder, 1});
    CHECK(m.error == Error::Unsupported);
    const auto fill = m.Lookup("nvnCommandBufferClearBuffer");
    for (auto [address, size] : {GuestRange{kGpu, 0}, GuestRange{kGpu + 1, 4}, GuestRange{kGpu, 7}}) {
        m.Run(fill, {kCommand, address, size, 1});
        CHECK(m.error == Error::Unsupported);
    }
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
    SECTION("A fill must fit entirely inside the mapped pool") {
        m.Call("nvnCommandBufferClearBuffer", {kCommand, kGpu + 0xfffc, 8, 1});
    }
    SECTION("An integer clear needs a matching bound target at submission") {
        REQUIRE(m.arena->Write(kBuilder, kFirst));
        m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
        m.Call("nvnCommandBufferClearColorui", {kCommand, 0, kBuilder, 15});
    }
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    REQUIRE(m.error);
    CHECK(m.trace.issued.empty());
}

TEST_CASE("A64 copy image stride is independent per command buffer and resets to packed") {
    Machine m;
    CreateTargets(m);
    constexpr u64 other = kCommand + 0x200;
    REQUIRE(m.Call("nvnCommandBufferInitialize", {other, kDevice}) == 1);
    const auto set = m.Lookup("nvnCommandBufferSetCopyImageStride");
    m.Run(set, {kCommand, 512});
    CHECK(m.error == Error::InvalidState);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetCopyRowStride", {kCommand, 288});
    m.Call("nvnCommandBufferSetCopyImageStride", {kCommand, 0x4800});
    for (const auto bad : {~u64{}, u64{1} << 32}) {
        m.Run(set, {kCommand, bad});
        CHECK(m.error == Error::Unsupported);
    }
    CHECK(m.Call("nvnCommandBufferGetCopyImageStride", {other}) == 0);
    CHECK(m.Call("nvnCommandBufferGetCopyImageStride", {kCommand}) == 0x4800);
    CHECK(m.Call("nvnCommandBufferGetCopyRowStride", {kCommand}) == 288);
    m.Call("nvnCommandBufferSetCopyImageStride", {kCommand, 0});
    CHECK(m.Call("nvnCommandBufferGetCopyImageStride", {kCommand}) == 0);
    CHECK(m.Call("nvnCommandBufferGetCopyRowStride", {kCommand}) == 288);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 72);
}

TEST_CASE("A64 copy pitch is recorded in queue order and only successful submissions change it") {
    Machine m;
    CreateTargets(m);
    constexpr std::array<i32, 6> region{0, 0, 0, 3, 2, 1};
    constexpr u64 other = kCommand + 0x200;
    REQUIRE(m.Call("nvnCommandBufferInitialize", {other, kDevice}) == 1);
    const auto pitch = m.Lookup("nvnCommandBufferSetCopyRowStride");
    m.Run(pitch, {kCommand, 32});
    CHECK(m.error == Error::InvalidState);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    for (const auto bad : {~u64{}, u64{1} << 32}) {
        m.Run(pitch, {kCommand, bad});
        CHECK(m.error == Error::Unsupported);
    }
    CHECK(m.Call("nvnCommandBufferGetCopyRowStride", {kCommand}) == 0);
    const auto read = [&](u64 address) {
        std::memcpy(m.arena->Base() + kBuilder, region.data(), sizeof(region));
        m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, address});
    };
    const auto submit = [&](bool accepted) {
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
        m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
        REQUIRE(m.error.has_value() != accepted);
    };
    read(kGpu + 0x8000);
    m.Call("nvnCommandBufferSetCopyRowStride", {kCommand, 32});
    CHECK(m.Call("nvnCommandBufferGetCopyRowStride", {other}) == 0);
    read(kGpu + 0x10000 - 44);
    submit(true);
    CHECK(m.Call("nvnCommandBufferGetCopyRowStride", {kCommand}) == 32);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetCopyRowStride", {kCommand, 11});
    read(kGpu + 0x8000);
    submit(false);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    read(kGpu + 0x10000 - 43);
    submit(false);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    read(kGpu + 0x8000);
    submit(true);
    m.Drain();
    REQUIRE(m.trace.copies.size() == 3);
    CHECK(m.trace.copies[0].size == 24);
    CHECK(m.trace.copies[1].size == 44);
    CHECK(m.trace.copies[2].size == 44);
    CHECK(m.trace.signals == 2);
}

TEST_CASE("A64 copy commands refuse invalid images, flags, overlap and unmapped buffers") {
    Machine m;
    CreateTargets(m);
    constexpr std::array<i32, 6> region{0, 0, 0, 8, 6, 1};
    std::memcpy(m.arena->Base() + kBuilder, region.data(), sizeof(region));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    const auto upload = m.Lookup("nvnCommandBufferCopyBufferToTexture");
    constexpr u64 view = kBuilder + 32;
    m.Call("nvnTextureViewSetDefaults", {view});
    m.Call("nvnTextureViewSetFormat", {view, 0x9a});
    m.Run(upload, {kCommand, kGpu, kFirst, view, kBuilder});
    CHECK(m.error == Error::Unsupported);
    m.Run(upload, {kCommand, kGpu, kFirst, 0, kBuilder, 1});
    CHECK(m.error == Error::Unsupported);
    const auto blit = m.Lookup("nvnCommandBufferCopyTextureToTexture");
    m.Run(blit, {kCommand, kFirst, 0, kBuilder, kSecond, 0, kStack - 12});
    CHECK(m.error == Error::InvalidMemory);
    m.Run(blit, {kCommand, kFirst, 0, kBuilder, kSecond, 0, kBuilder, 16});
    CHECK(m.error == Error::Unsupported);
    m.Call("nvnTextureFinalize", {kSecond});
    m.Run(blit, {kCommand, kFirst, 0, kBuilder, kSecond, 0, kBuilder});
    CHECK(m.error == Error::InvalidObject);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
    SECTION("overlapping buffers") {
        m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, kGpu, kGpu + 4, 8});
    }
    SECTION("overflowing source address") {
        m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, ~u64{} - 3, kGpu, 8});
    }
    SECTION("short source mapping") {
        m.Call("nvnCommandBufferCopyBufferToTexture", {kCommand, kGpu + 0xfffc, kFirst, 0, kBuilder});
    }
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    REQUIRE(m.error);
    m.Drain();
    CHECK(m.trace.copies.empty());
    CHECK(m.trace.signals == 0);
}

TEST_CASE("Persistent buffer bindings follow virtual pages only on subsequent submissions") {
    Machine m;
    constexpr u64 page = 0x10000, a = kPool + 0x200, b = a + 0x200, virt = b + 0x200;
    constexpr u64 other = 0x100000;
    m.trace.pool_spacing = page;
    CreateTargets(m);
    const auto pool = [&](u64 object, u64 data, u64 flags) {
        m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
        m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, data, page});
        m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, flags});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {object, kBuilder}) == 1);
    };
    const auto map = [&](u64 physical) {
        const std::array<u64, 5> request{physical, 0, 0, page, 0};
        std::memcpy(m.arena->Base() + kBuilder, request.data(), sizeof(request));
        REQUIRE(m.Call("nvnMemoryPoolMapVirtual", {virt, 1, kBuilder}) == 1);
    };
    constexpr std::array layout{Descriptor{{ResourceKind::Uniform, 0, 1}, 0, 1},
                                Descriptor{{ResourceKind::Storage, 0, 2}, 0, 2}};
    m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}, layout};
    const auto draw = [&](u64 address = 0) {
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        if (address) {
            std::memcpy(m.arena->Base() + kBuilder, &kFirst, sizeof(kFirst));
            m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
            m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
            m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 0, 1, address + 256, 32});
            m.Call("nvnCommandBufferBindStorageBuffer", {kCommand, 0, 2, address + 512, 16});
        }
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
        m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    };
    SECTION("Remap and unmap do not redirect already submitted draws") {
        REQUIRE(m.arena->Map(other, page, T::Normal, P::ReadWrite).Ok());
        pool(a, kReadStorage, 0x10a);
        pool(b, other, 0x10a);
        pool(virt, 0, 0x221);
        map(a);
        draw(m.Call("nvnMemoryPoolGetBufferAddress", {virt}));
        REQUIRE_FALSE(m.error);
        map(b);
        draw();
        REQUIRE_FALSE(m.error);
        map(0);
        draw();
        CHECK(m.error == Error::Unsupported);
        m.Call("nvnMemoryPoolFinalize", {a});
        m.Call("nvnMemoryPoolFinalize", {b});
        CHECK_FALSE(m.arena->Unmap(kReadStorage, page).Ok());
        CHECK_FALSE(m.arena->Unmap(other, page).Ok());
        m.Drain();
        CHECK(m.trace.draw_buffers == std::vector<BufferRange>{{PoolId{2}, 256, 32, 1},
                                                               {PoolId{2}, 512, 16, 1},
                                                               {PoolId{3}, 256, 32, 1},
                                                               {PoolId{3}, 512, 16, 1}});
        CHECK(m.arena->Unmap(kReadStorage, page).Ok());
        CHECK(m.arena->Unmap(other, page).Ok());
    }
    SECTION("Direct bindings retain their queue lease until close") {
        pool(a, kReadStorage, 0x22);
        draw(m.Call("nvnMemoryPoolGetBufferAddress", {a}));
        REQUIRE_FALSE(m.error);
        m.Drain();
        m.Call("nvnMemoryPoolFinalize", {a});
        draw();
        REQUIRE_FALSE(m.error);
        m.Drain();
        REQUIRE(m.trace.draw_buffers.size() == 4);
        CHECK(m.trace.draw_buffers[0] == m.trace.draw_buffers[2]);
        CHECK(m.trace.draw_buffers[1] == m.trace.draw_buffers[3]);
        CHECK_FALSE(m.arena->Unmap(kReadStorage, page).Ok());
        m.Call("nvnQueueFinalize", {kQueue});
        CHECK(m.arena->Unmap(kReadStorage, page).Ok());
    }
    SECTION("A vertex binding follows remaps without changing queued draw snapshots") {
        REQUIRE(m.arena->Map(other, page, T::Normal, P::ReadWrite).Ok());
        pool(a, kReadStorage, 0x10a);
        pool(b, other, 0x10a);
        pool(virt, 0, 0x221);
        map(a);
        m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}};
        const auto address = m.Call("nvnMemoryPoolGetBufferAddress", {virt});
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        REQUIRE(m.arena->Write(kBuilder, kFirst));
        m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
        m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
        m.Call("nvnVertexAttribStateSetDefaults", {kBuilder});
        m.Call("nvnVertexAttribStateSetFormat", {kBuilder, 0x22, 0});
        m.Call("nvnCommandBufferBindVertexAttribState", {kCommand, 1, kBuilder});
        m.Call("nvnVertexStreamStateSetDefaults", {kBuilder});
        m.Call("nvnVertexStreamStateSetStride", {kBuilder, 12});
        m.Call("nvnCommandBufferBindVertexStreamState", {kCommand, 1, kBuilder});
        m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 0, address + 256, 36});
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        REQUIRE(m.arena->Write(kBuilder, list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
        draw();
        REQUIRE_FALSE(m.error);
        map(b);
        draw();
        REQUIRE_FALSE(m.error);
        map(0);
        draw();
        REQUIRE(m.error == Error::Unsupported);
        m.Drain();
        REQUIRE(m.trace.graphics.size() == 2);
        REQUIRE(m.trace.graphics[0].streams.size() == 1);
        REQUIRE(m.trace.graphics[1].streams.size() == 1);
        CHECK(m.trace.graphics[0].streams[0].buffer == BufferRange{PoolId{2}, 256, 36, 1});
        CHECK(m.trace.graphics[1].streams[0].buffer == BufferRange{PoolId{3}, 256, 36, 1});
    }
}

TEST_CASE("Recorded draw state persists per queue and a rejected list cannot replace it") {
    Machine m;
    CreateTargets(m);
    m.inputs.graphics = Pipeline{{ProgramKey{1}, {}}};
    const auto submit = m.Lookup("nvnQueueSubmitCommands");
    const auto send = [&] {
        const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
        std::memcpy(m.arena->Base() + kBuilder, &handle, sizeof(handle));
        m.Run(submit, {kQueue, 1, kBuilder});
    };
    const auto bind = [&](u64 target, u64 width) {
        std::memcpy(m.arena->Base() + kBuilder, &target, sizeof(target));
        m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
        m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, width, 6});
    };
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetScissor", {kCommand, 1, 2, 3, 4});
    bind(kFirst, 8);
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    bind(kSecond, 7);
    send();
    REQUIRE_FALSE(m.error);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    bind(kFirst, 5);
    constexpr std::array<i32, 6> region{0, 0, 0, 8, 6, 1};
    std::memcpy(m.arena->Base() + kBuilder, region.data(), sizeof(region));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 65532});
    send();
    REQUIRE(m.error == Error::Unsupported);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    send();
    REQUIRE_FALSE(m.error);
    m.Drain();
    REQUIRE(m.trace.draws.size() == 2);
    CHECK(m.trace.draws[0].first.offset == 0);
    CHECK(m.trace.draws[0].second.width == 8);
    CHECK(m.trace.draws[1].first.offset == 4096);
    CHECK(m.trace.draws[1].second.width == 7);
    REQUIRE(m.trace.draws[1].second.scissor);
    CHECK(m.trace.draws[1].second.scissor->y == 2);
    CHECK(m.trace.copies.empty());
    CHECK(m.trace.signals == 2);
}

TEST_CASE("A64 target, rectangle and copy records retain distinct snapshots through completion") {
    Machine m;
    m.trace.pool_spacing = 0x10000;
    RecordColors(m);
    REQUIRE_FALSE(m.guest.Storage().Buffer(kGpu, 4));
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    SECTION("A stale execution range cannot issue a clear or signal") {
        m.trace.unavailable = true;
        const auto pumped = m.guest.Pump();
        REQUIRE_FALSE(pumped);
        CHECK(pumped.error() == Error::InvalidMemory);
        CHECK(m.trace.colors.empty());
        CHECK(m.trace.copies.empty());
        CHECK(m.trace.signals == 0);
        CHECK(m.trace.issued.empty());
    }
    SECTION("Changes after recording affect only generation, not selected images or rectangles") {
        m.trace.generation = 9;
        REQUIRE((m.guest.Pump() == 1u));
        const auto& colors = m.trace.colors;
        REQUIRE(colors.size() == 3);
        CHECK(colors[0].target.offset == 0);
        CHECK(colors[0].target.generation == 9);
        CHECK(colors[0].viewport.width == 8);
        REQUIRE(colors[0].viewport.scissor);
        CHECK(colors[0].viewport.scissor->width == 8);
        CHECK(colors[0].rgba == std::array<f32, 4>{1, 0, 0, 1});
        CHECK(colors[1].target == colors[0].target);
        REQUIRE(colors[1].viewport.scissor);
        CHECK(colors[1].viewport.scissor->width == 3);
        CHECK(colors[1].rgba == std::array<f32, 4>{0, 1, 0, 1});
        CHECK(colors[2].target.offset == 4096);
        CHECK(colors[2].viewport.width == 5);
        CHECK(colors[2].rgba == std::array<f32, 4>{0, 0, 1, 1});
        REQUIRE(m.trace.reads.size() == 2);
        CHECK(m.trace.reads[0].image.storage == colors[0].target);
        CHECK(m.trace.reads[1].image.storage == colors[2].target);
        CHECK(m.trace.copies == std::vector<BufferRange>{{PoolId{2}, 128, 96, 9}, {PoolId{2}, 256, 24, 9}});
        CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
        CHECK_FALSE(m.arena->Unmap(kReadStorage, 0x10000).Ok());
        m.Drain();
        CHECK(m.arena->Unmap(kReadStorage, 0x10000).Ok());
        CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
        m.Call("nvnQueueFinalize", {kQueue});
        CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
    }
}

TEST_CASE("Amberlith judges the release debug layer and object labels", "[.amberlith]") {
    Machine m;
    m.trace.pool_spacing = 0x10000;
    BringUp(m);
    constexpr u64 image = 0x400000;
    REQUIRE(m.arena->Map(image + 0x1850000, 0x10000, T::Normal, P::ReadWrite).Ok());
    cpu::Registers regs{};
    regs.pc = image + 0xecd18;
    regs.sp = kStack - 0x1000;
    regs.x[0] = 1;
    regs.x[21] = image + 0x20b000;
    regs.x[22] = image + 0x241d10;
    m.calls.clear();
    m.RunRegisters(regs);
    REQUIRE_FALSE(m.calls.empty());
    CAPTURE(kNames[static_cast<u16>(m.calls.back())]);
    REQUIRE_FALSE(m.error);
    CHECK(regs.x[1] == image + 0x241d10);
    CHECK(regs.x[2] == 1);
    CHECK(regs.x[3] == 1);
    CHECK(regs.x[4] == 0);
    CHECK(std::ranges::count(m.calls, Function::DeviceGenerateDebugDomainId) == 2);
    CHECK(m.calls.back() == Function::TexturePoolFinalize);
}

TEST_CASE("Amberlith judges its compiled queue builder and memory usage queries", "[.amberlith]") {
    Machine m;
    m.trace.pool_spacing = 0x10000;
    BringUp(m);
    constexpr u64 image = 0x400000;
    for (u64 offset : {0xe5e30u, 0xe2a70u}) {
        CAPTURE(offset);
        cpu::Registers regs{};
        regs.pc = image + offset;
        regs.sp = kStack - 0x1000;
        regs.x[24] = image + 0x20b000;
        m.calls.clear();
        m.RunRegisters(regs);
        REQUIRE_FALSE(m.error);
        CHECK(regs.x[2] == 1);
        CHECK(regs.x[3] == 1);
        CHECK(regs.x[4] == 0);
    }
    REQUIRE(m.calls.size() == 14);
    CHECK(m.calls.back() == Function::QueueGetTotalComputeMemoryUsed);
}

TEST_CASE("Amberlith judges its compiled texture builder and view queries", "[.amberlith]") {
    Machine m;
    m.trace.pool_spacing = 0x10000;
    BringUp(m);
    constexpr u64 image = 0x400000;
    for (u64 offset : {0xe63b8u, 0xe8098u}) {
        CAPTURE(offset);
        cpu::Registers regs{};
        regs.pc = image + offset;
        regs.sp = kStack - 0x1000;
        regs.x[23] = regs.x[25] = image + 0x20b000;
        m.calls.clear();
        m.RunRegisters(regs);
        REQUIRE_FALSE(m.error);
        REQUIRE(regs.x[2] == 1);
        REQUIRE(regs.x[3] == 1);
        REQUIRE(regs.x[4] == 0);
    }
    REQUIRE(m.calls.size() == 24);
    CHECK(m.calls.back() == Function::TextureViewCompare);
    CHECK(std::ranges::count(m.calls, Function::TextureViewCompare) == 4);
}

TEST_CASE("Amberlith's compiled BringUp creates a pinned target before the first clear", "[.amberlith]") {
    Machine m;
    m.trace.pool_spacing = 0x10000;
    BringUp(m);
    REQUIRE(m.Image(0x400000 + 0x1871da8)->value.storage.generation == 1);
    const auto pixels = ClearAndRead(m, 0x33da40);
    CHECK(m.arena->Read<u32>(pixels) == 0xa5a5a5a5);
    CHECK(m.trace.completed.size() == 1);
    CHECK(m.trace.barriers == 1);
    REQUIRE(m.trace.colors.size() == 1);
    CHECK(m.trace.colors[0].rgba == std::array<f32, 4>{1, 0, 0, 1});
    REQUIRE(m.trace.reads.size() == 1);
    CHECK(m.trace.reads[0].image.storage == m.trace.colors[0].target);
    CHECK(m.trace.copies == std::vector{BufferRange{PoolId{2}, 0, 16384, 1}});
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
