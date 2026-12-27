#include "gpu/nvn/recorder/recorder.hpp"

#include <algorithm>
#include <array>
#include <limits>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"

namespace lichii::gpu::nvn {
namespace {

template <class Word = u64>
struct Fixture {
    static constexpr Word kBase = sizeof(Word) == 8 ? static_cast<Word>(0x100000000) : 0x10000;
    static constexpr Word kBuffer = kBase + 0x100;
    static constexpr Word kPool = kBase + 0x300;
    static constexpr Word kBuilder = kBase + 0x400;
    static constexpr Word kHandles = kBase + 0x500;
    static constexpr Word kData = kBase + 0x600;
    static constexpr Word kControl = kBase + 0x1000;
    static constexpr Word kCommands = kBase + 0x2000;
    std::array<std::byte, 0x4000> bytes{};
    Memory memory{kBase, bytes};
    std::vector<Request> requests;
    Refill respond;
    Recorder recorder{memory, [this](Request request) {
                          requests.push_back(request);
                          if (respond) {
                              respond(request);
                          }
                      }};

    u64 Run(std::string_view name, Frame<Word> frame) {
        CAPTURE(name);
        const auto result = recorder.Invoke(name, frame);
        REQUIRE(result);
        return *result;
    }

    u64 Cmd(std::string_view op, Word a = 0, Word b = 0, Word c = 0) {
        return Run("nvnCommandBuffer" + std::string{op}, {{kBuffer, a, b, c}});
    }

    void Init(Word commands = 0x400, Word control = 0x100) {
        Run("nvnMemoryPoolBuilderSetDefaults", {{kBuilder}});
        Run("nvnMemoryPoolBuilderSetDevice", {{kBuilder, kBase}});
        Run("nvnMemoryPoolBuilderSetFlags", {{kBuilder, 7}});
        Run("nvnMemoryPoolBuilderSetStorage", {{kBuilder, kCommands, 0x2000}});
        REQUIRE(Run("nvnMemoryPoolInitialize", {{kPool, kBuilder}}) == 1);
        REQUIRE(Run("nvnMemoryPoolGetFlags", {{kPool}}) == 7);
        REQUIRE(Cmd("Initialize", kBase) == 1);
        Cmd("AddCommandMemory", kPool, 0, commands);
        Cmd("AddControlMemory", kControl, control);
    }

    void Counts(u64 command, u64 control, u64 command_size = 0x400, u64 control_size = 0x100) {
        CHECK(Cmd("GetCommandMemorySize") == command_size);
        CHECK(Cmd("GetCommandMemoryUsed") == command);
        CHECK(Cmd("GetCommandMemoryFree") == command_size - command);
        CHECK(Cmd("GetControlMemorySize") == control_size);
        CHECK(Cmd("GetControlMemoryUsed") == control);
        CHECK(Cmd("GetControlMemoryFree") == control_size - std::min(control_size, control));
    }
};

TEST_CASE("Stencil charges each selected face and raster setters retain their operands") {
    Fixture<> f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Cmd("SetStencilValueMask", 3, 0x1ff);
    f.Cmd("SetStencilMask", 1, 0x130);
    f.Cmd("SetStencilRef", 2, 0x13f);
    f.Cmd("SetStencilRef", 0, 0x80);
    f.Counts(16, 16);
    f.Cmd("SetSampleMask", 0xfffffffe);
    f.Run("nvnCommandBufferSetPolygonOffsetClamp", {{f.kBuffer}, {-2.f, 3.f, .125f}});
    f.Counts(16 + 16 + 24, 16);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 6);
    CHECK(std::get<SetStencil>((*list)[0]).value == 0xff);
    CHECK(std::get<SetStencil>((*list)[1]).value == 0x30);
    CHECK(std::get<SetStencil>((*list)[2]).value == 0x3f);
    CHECK(std::get<SetSampleMask>((*list)[4]).mask == 0xfffffffe);
    const auto& offset = std::get<SetPolygonOffsetClamp>(list->back());
    CHECK(offset.factor == -2);
    CHECK(offset.units == 3);
    CHECK(offset.clamp == .125f);
}

TEST_CASE("A32 depth range and bounds commands charge by slot and enable") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Run("nvnCommandBufferSetDepthRange", {{f.kBuffer}, {1.f, 0.f}});
    f.Counts(28, 16);
    REQUIRE(f.memory.Write(f.kData, std::array{0.25f, 0.75f}));
    f.Cmd("SetDepthRanges", 0, 1, f.kData);
    f.Counts(56, 16);
    f.Run("nvnCommandBufferSetDepthBounds", {{f.kBuffer, 1}, {0.5f, 0.5f}});
    f.Counts(72, 16);
    f.Cmd("SetDepthBounds", 0);
    f.Counts(76, 16);
    const auto records = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(records);
    REQUIRE(records->size() == 4);
}

template <class Word>
void ConservativeCommands() {
    Fixture<Word> f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Cmd("SetConservativeRasterEnable", 1);
    f.Counts(24, 16);
    f.Cmd("SetSubpixelPrecisionBias", 8, 2);
    f.Counts(152, 16);
    constexpr std::array values{
        -1.f, std::numeric_limits<f32>::quiet_NaN(), 0.f, .001f, .25f, .25001f, .5f, .50001f, 5.f};
    using enum Dilation;
    constexpr std::array expected{None,
                                  None,
                                  None,
                                  QuarterPixel,
                                  QuarterPixel,
                                  HalfPixel,
                                  HalfPixel,
                                  ThreeQuarterPixel,
                                  ThreeQuarterPixel};
    for (auto value : values) {
        f.Run("nvnCommandBufferSetConservativeRasterDilate", {{f.kBuffer}, {value}});
    }
    f.Cmd("SetConservativeRasterEnable", 0);
    f.Counts(152 + 24 * (values.size() + 1), 16);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == values.size() + 3);
    CHECK(std::get<SetConservative>(list->front()).enabled);
    CHECK((std::get<SetSubpixelBias>(list->at(1)).bias == SubpixelBias{8, 2}));
    for (size_t i = 0; i < values.size(); ++i) {
        CHECK(std::get<SetDilation>(list->at(i + 2)).dilation == expected[i]);
    }
    CHECK_FALSE(std::get<SetConservative>(list->back()).enabled);
}

TEST_CASE("Both guest ABIs quantize dilation and charge independent precision and enable commands") {
    ConservativeCommands<u32>();
    ConservativeCommands<u64>();
}

TEST_CASE("A32 depth visibility adds no guest command or control bytes") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Cmd("ResolveDepthBuffer");
    f.Counts(0, 16);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    CHECK(list->size() == 1);
    f.Counts(0, 24);

    f.Cmd("BeginRecording");
    f.Cmd("ResolveDepthBuffer");
    f.Cmd("AddCommandMemory", f.kPool, 0, 0x400);
    f.Cmd("DrawArrays", 4, 0, 3);
    f.Cmd("ResolveDepthBuffer");
    f.Counts(32, 40);
    const Handle draws{f.Cmd("EndRecording")};
    f.Counts(32, 80);
    REQUIRE(f.recorder.Snapshot(draws));
    REQUIRE(f.memory.Write(f.kCommands + 4, u32{}));
    CHECK_FALSE(f.recorder.Snapshot(draws));
}

TEST_CASE("ZCull host records keep aligned A32 pairs, stacked sizes and wide A64 sizes") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    constexpr u32 size = 352;
    Frame<u32> frame{{f.kBuffer, 0xfeed, 0x120, 0x43}};
    for (auto name : {"nvnCommandBufferSaveZCullData", "nvnCommandBufferRestoreZCullData"}) {
        frame.stack = std::as_bytes(std::span{&size, 1}).first(3);
        const auto result = f.recorder.Invoke(name, frame);
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::ShortStack);
        frame.stack = std::as_bytes(std::span{&size, 1});
        f.Run(name, frame);
    }
    f.Counts(0, 16);
    const auto records = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(records);
    REQUIRE(records->size() == 2);
    f.Counts(0, 24);
    const auto& save = std::get<ZCullTransfer>(records->front());
    const auto& restore = std::get<ZCullTransfer>(records->back());
    CHECK(save.operation == ZCullTransfer::Save);
    CHECK(restore.operation == ZCullTransfer::Restore);
    CHECK(save.address == 0x4300000120);
    CHECK(restore.address == save.address);
    CHECK(save.size == size);
    CHECK(restore.size == size);

    Fixture<> wide;
    wide.Init();
    wide.Cmd("BeginRecording");
    wide.Cmd("SaveZCullData", 0x120, 0x100000100);
    const auto list = wide.recorder.Snapshot(Handle{wide.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 1);
    CHECK(std::get<ZCullTransfer>(list->front()).size == 0x100000100);
}

TEST_CASE("Report records keep their GPU addresses and charge the driver's command bytes") {
    Fixture<> f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Counts(0, 16);
    f.Cmd("ResetCounter", 1);
    f.Cmd("ReportCounter", 1, f.kData);
    f.Cmd("ReportValue", 0xdeadbeef, f.kData + 16);
    f.Counts(8 + 24 + 24, 16);
    const auto records = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(records);
    REQUIRE(records->size() == 3);
    CHECK(std::holds_alternative<ResetSamples>(records->front()));
    const auto& counter = std::get<Report>((*records)[1]);
    CHECK(counter.address == f.kData);
    CHECK(std::get<Counter>(counter.source) == Counter::SamplesPassed);
    const auto& value = std::get<Report>(records->back());
    CHECK(value.address == f.kData + 16);
    CHECK(std::get<u32>(value.source) == 0xdeadbeef);
}

TEST_CASE("A32 render enables retain the full report address and charge the driver bytes") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Cmd("SetRenderEnable", 0);
    f.Counts(4, 16);
    f.Cmd("SetRenderEnableConditional", 1, 0x12345670, 0x89abcdef);
    f.Counts(20, 16);
    const auto commands = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(commands);
    REQUIRE(commands->size() == 2);
    CHECK_FALSE(std::get<SetRenderEnable>(commands->front()).enabled);
    const auto& condition = std::get<SetRenderCondition>(commands->back());
    CHECK_FALSE(condition.equal);
    CHECK(condition.address == 0x89abcdef12345670);
}

TEST_CASE("A32 immediate rendering policies consume no command or control bytes", "[policy]") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Cmd("SetTiledCacheTileSize", 16, 16384);
    for (u32 action = 1; action <= 6; ++action) {
        f.Cmd("SetTiledCacheAction", action);
    }
    for (u32 format = 0; format < 6; ++format) {
        f.Cmd("SetColorReductionThresholds", format, 0, 255);
    }
    for (u32 on : {1u, 0u}) {
        f.Cmd("OverrideSubtileSize", on, on ? 8 : 0);
        f.Cmd("SetColorReductionEnable", on);
        f.Cmd("SetZCullZF32CompressionEnable", on);
    }
    f.Cmd("SetStencilCullCriteria", 1, 255, 0);
    f.Counts(0, 16);
    const auto commands = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(commands);
    CHECK(commands->empty());
    f.Counts(0, 24);
    CHECK(f.requests.empty());
}

TEST_CASE("Array binds account for ranges, handles and zero counts without reading empty arrays") {
    Fixture<> f;
    f.Init();
    f.Cmd("BeginRecording");
    constexpr u64 end = f.kBase + 0x4000;
    for (auto name : {"nvnCommandBufferBindUniformBuffers", "nvnCommandBufferBindUniformBuffersDeferred",
                      "nvnCommandBufferBindTextures", "nvnCommandBufferBindTexturesDeferred"}) {
        CAPTURE(name);
        f.Run(name, {{f.kBuffer, 1, 0, 0, 0}});
        for (auto args : {Frame<u64>{{f.kBuffer, 1, 0, 2, 0}}, Frame<u64>{{f.kBuffer, 1, 0, 2, ~u64{3}}}}) {
            CHECK_FALSE(f.recorder.Invoke(name, args));
        }
    }
    f.Counts(64, 16);
    CHECK_FALSE(
        f.recorder.Invoke("nvnCommandBufferBindUniformBuffers", Frame<u64>{{f.kBuffer, 0, 0, 2, end - 31}}));
    CHECK_FALSE(
        f.recorder.Invoke("nvnCommandBufferBindTextures", Frame<u64>{{f.kBuffer, 0, 0, 2, end - 15}}));
    f.Counts(64, 16);
    f.Run("nvnCommandBufferBindUniformBuffers", {{f.kBuffer, 0, 2, 2, f.kData}});
    f.Run("nvnCommandBufferBindUniformBuffersDeferred", {{f.kBuffer, 1, 0, 2, f.kData}});
    f.Run("nvnCommandBufferBindTextures", {{f.kBuffer, 1, 30, 2, f.kData}});
    f.Run("nvnCommandBufferBindTexturesDeferred", {{f.kBuffer, 1, 1, 2, f.kData}});
    f.Counts(256, 16);
    f.Run("nvnCommandBufferBindTexturesDeferred", {{f.kBuffer, 5, 0, 2, f.kData}});
    f.Counts(304, 80);
    f.Run("nvnCommandBufferBindUniformBuffersDeferred", {{f.kBuffer, 5, 0, 2, f.kData}});
    f.Counts(336, 160);
}

TEST_CASE("The coverage table is quantized at bind, removable and inactive without modulation") {
    Fixture<> f;
    f.Init();
    f.Cmd("BeginRecording");
    constexpr std::array<f32, 16> values{-1, 0, 0.04f, 0.5f, 1, 2};
    REQUIRE(f.memory.Write(f.kData, values));
    f.Cmd("BindCoverageModulationTable", f.kData);
    REQUIRE(f.memory.Write(f.kData, std::array<u64, 3>{1ULL << 32}));
    CHECK_FALSE(f.recorder.Invoke("nvnCommandBufferBindCoverageModulationTable",
                                  Frame<u64>{{f.kBuffer, f.kBase + 0x4000 - 63}}));
    f.Cmd("BindCoverageModulationTable", 0);
    f.Counts(28, 16);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 2);
    const std::array<u8, 16> expected{0, 0, 1, 8, 16, 16};
    CHECK(std::get<BindCoverage>(list->front()).values == expected);
    CHECK_FALSE(std::get<BindCoverage>(list->back()).values);
}

TEST_CASE("A32 records blend color and alpha reference at independent command costs") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    const auto bad =
        f.recorder.Invoke("nvnCommandBufferSetBlendColor", Frame<u32>{{f.kBuffer, f.kBase + 0x4000 - 15}});
    REQUIRE_FALSE(bad);
    CHECK(bad.error() == Error::InvalidMemory);
    f.Counts(0, 16);
    REQUIRE(f.memory.Write(f.kData, std::array{0.25f, 0.5f, 0.75f, 1.f}));
    f.Cmd("SetBlendColor", f.kData);
    f.Counts(20, 16);
    f.Run("nvnCommandBufferSetAlphaRef", {{f.kBuffer}, {0.125f}});
    f.Counts(28, 16);
}

TEST_CASE("State binds preflight whole objects and arrays before charging Switch command bytes") {
    Fixture<> f;
    f.Init();
    constexpr auto end = f.kBase + 0x4000;
    f.Cmd("BeginRecording");
    const auto reject = [&](std::string_view name, u64 a, u64 b = 0, u64 c = 0) {
        CAPTURE(name, a, b, c);
        const auto result =
            f.recorder.Invoke("nvnCommandBuffer" + std::string{name}, Frame<u64>{{f.kBuffer, a, b, c}});
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::InvalidMemory);
    };
    for (auto [name, size] : {std::pair{"BindBlendState", 8u},
                              {"BindColorState", 4u},
                              {"BindChannelMaskState", 4u},
                              {"BindMultisampleState", 24u},
                              {"BindPolygonState", 4u},
                              {"BindDepthStencilState", 8u}}) {
        reject(name, end - size + 1);
    }
    reject("BindVertexAttribState", 2, end - 7);
    reject("BindVertexStreamState", 2, end - 15);
    reject("BindVertexBuffers", 0, 2, end - 31);
    reject("BindVertexAttribState", 1, ~u64{1});
    f.Counts(0, 16);
    REQUIRE(f.memory.Write(f.kData, 0x480481040410ULL));
    f.Cmd("BindBlendState", f.kData);
    REQUIRE(f.memory.Write(f.kData, 0x8300u));
    f.Cmd("BindColorState", f.kData);
    f.Cmd("BindChannelMaskState", end - 4);
    REQUIRE(f.memory.Write(end - 24, 0x1000000000001ULL));
    f.Cmd("BindMultisampleState", end - 24);
    f.Cmd("BindPolygonState", end - 4);
    REQUIRE(f.memory.Write(end - 8, 0x88888c40aULL));
    f.Cmd("BindDepthStencilState", end - 8);
    f.Counts(140, 16);
    f.Cmd("BindVertexAttribState", 32, f.kData + 128);
    f.Cmd("BindVertexStreamState", 16, f.kData + 128);
    f.Cmd("BindVertexBuffer", 15, 0, 0);
    f.Cmd("BindVertexBuffers", 12, 4, f.kData + 128);
    f.Counts(440, 16);
    f.Cmd("BindVertexAttribState", 0);
    f.Cmd("BindVertexStreamState", 0);
    const Handle handle{f.Cmd("EndRecording")};
    SnapshotBudget short_budget{12, 207};
    const auto short_list = f.recorder.Snapshot(handle, short_budget);
    REQUIRE_FALSE(short_list);
    CHECK(short_list.error() == Error::LimitExceeded);
    SnapshotBudget budget{12, 208};
    const auto list = f.recorder.Snapshot(handle, budget);
    REQUIRE(list);
    CHECK(list->size() == 12);
    f.Counts(572, 56);
}

template <class Word>
void ExerciseBindings() {
    Fixture<Word> f;
    f.Init();
    f.Counts(0, 0);
    CHECK_FALSE(f.Cmd("IsRecording"));
    f.Cmd("BeginRecording");
    CHECK(f.Cmd("IsRecording"));
    f.Counts(0, 16);
    f.Cmd("DrawArrays", 4, 2, 3);
    f.Counts(32, 16);
    Frame<Word> indexed{{f.kBuffer, 4, 1, 6}};
    Frame<Word> bind{{f.kBuffer, 5, 7}};
    const u32 stack[]{0x1234, 0x56, 0xfffffffe};
    if constexpr (sizeof(Word) == 4) {
        indexed.stack = std::as_bytes(std::span{stack});
        bind.stack = indexed.stack.first(8);
        auto short_frame = indexed;
        short_frame.stack = indexed.stack.first(11);
        CHECK(f.recorder.Invoke("nvnCommandBufferDrawElementsBaseVertex", short_frame).error() ==
              Error::ShortStack);
        f.Counts(32, 16);
    } else {
        indexed.core[4] = 0x5600001234;
        indexed.core[5] = 0xfffffffe;
        bind.core[3] = 0x5600001234;
    }
    f.Run("nvnCommandBufferDrawElementsBaseVertex", indexed);
    f.Run("nvnCommandBufferBindTexture", bind);
    f.Counts(80, 64);
    f.Run("nvnCommandBufferClearDepthStencil", {{f.kBuffer, 0x180, 9, 255}, {0.625f}});
    f.Cmd("DispatchCompute", 3, 4, 5);
    f.Counts(120, 80);
    const Handle handle{f.Cmd("EndRecording")};
    f.Counts(120, 120);
    REQUIRE(f.memory.Write(f.kHandles, handle));
    f.Cmd("SetMemoryCallback", 1);
    f.Cmd("SetMemoryCallbackData", 2);
    f.Cmd("SetControlMemoryCallbackEnabled", 0);
    f.Cmd("SetCommandMemoryCallbackEnabled", 0);
    f.Cmd("BeginRecording");
    f.Cmd("CallCommands", 1, f.kHandles);
    f.Cmd("CopyCommands", 1, f.kHandles);
    f.Cmd("Barrier", 7);
    const auto second = f.Cmd("EndRecording");
    f.Counts(252, 200);
    auto second_list = f.recorder.Snapshot(Handle{second});
    REQUIRE(second_list);
    REQUIRE(second_list->size() == 7);
    CHECK(std::get<Call>(second_list->front()).target == handle);
    CHECK(std::get<Barrier>(second_list->back()).bits == 7);
    if constexpr (sizeof(Word) == 4) {
        f.Run("nvnDeviceFinalizeCommandHandle",
              {{f.kBase, 0xbad, static_cast<u32>(second), static_cast<u32>(second >> 32)}});
    } else {
        f.Run("nvnDeviceFinalizeCommandHandle", {{f.kBase, second}});
    }
    CHECK_FALSE(f.recorder.Snapshot(Handle{second}));
    f.Cmd("Finalize");
    const auto list = f.recorder.Snapshot(handle);
    REQUIRE(list);
    REQUIRE(list->size() == 5);
    CHECK(std::get<DrawArrays>((*list)[0]).first == 2);
    const auto draw = std::get<DrawElementsBaseVertex>((*list)[1]);
    CHECK(draw.base_vertex == -2);
    CHECK(draw.index_buffer == 0x5600001234);
    CHECK(std::get<BindTexture>((*list)[2]).handle == 0x5600001234);
    const auto clear = std::get<ClearDepthStencil>((*list)[3]);
    CHECK(clear.depth == 0.625f);
    CHECK(clear.depth_mask);
    CHECK(clear.stencil == 9);
    CHECK(std::get<DispatchCompute>((*list)[4]).z == 5);
    f.Run("nvnMemoryPoolFinalize", {{f.kPool}});
    CHECK_FALSE(f.recorder.Snapshot(handle));
    CHECK(std::get<DrawArrays>((*list)[0]).count == 3);
}

TEST_CASE("Both NVN ABIs decode checked registers, stack arguments and floating lanes") {
    ExerciseBindings<u32>();
    ExerciseBindings<u64>();
}

TEST_CASE("Both A32 instanced draws require the final stack word and write only their own bytes") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    const u32 stack[]{0x1234, 0x56, 0xfffffffe, 7, 3};
    Frame<u32> frame{{f.kBuffer, 4, 1, 6}};
    const auto call = [&](std::string_view name, std::span<const u32> words) {
        frame.stack = std::as_bytes(words);
        auto short_frame = frame;
        short_frame.stack = frame.stack.first(frame.stack.size() - 1);
        const auto result = f.recorder.Invoke(name, short_frame);
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::ShortStack);
        f.Run(name, frame);
    };
    call("nvnCommandBufferDrawArraysInstanced", std::span{stack}.last(2));
    f.Counts(32, 16);
    REQUIRE(f.memory.Write(f.kCommands + 76, 0xbadbad00u));
    call("nvnCommandBufferDrawElementsInstanced", stack);
    f.Counts(76, 16);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 2);
    const auto& arrays = std::get<DrawArraysInstanced>(list->front());
    CHECK(arrays.draw.first == 1);
    CHECK(arrays.base_instance == 7);
    CHECK(arrays.instances == 3);
    const auto& indexed = std::get<DrawElementsInstanced>(list->back());
    CHECK(indexed.draw.index_buffer == 0x5600001234);
    CHECK(indexed.draw.base_vertex == -2);
    CHECK(indexed.base_instance == 7);
    CHECK(indexed.instances == 3);
    CHECK(f.memory.Read<u32>(f.kCommands + 76) == 0xbadbad00u);
}

TEST_CASE("A32 indirect arguments retain full addresses and the signed stride") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    const u32 stack[]{0x1234, 0x56, 0x2000, 0x78, 0x3000, 0x9a, 3, 24};
    Frame<u32> draw{{f.kBuffer, 4, 1}};
    draw.stack = std::as_bytes(std::span{stack}).first(31);
    auto result = f.recorder.Invoke("nvnCommandBufferMultiDrawElementsIndirectCount", draw);
    REQUIRE_FALSE(result);
    CHECK(result.error() == Error::ShortStack);
    f.Counts(0, 16);
    draw.stack = std::as_bytes(std::span{stack});
    f.Run("nvnCommandBufferMultiDrawElementsIndirectCount", draw);
    f.Run("nvnCommandBufferDrawArraysIndirect", {{f.kBuffer, 4, 0x4000, 0xbc}});
    f.Counts(104, 16);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 2);
    const auto& indexed = std::get<DrawIndirect>(list->front());
    REQUIRE(indexed.indices);
    CHECK(indexed.indices->address == 0x5600001234);
    CHECK(indexed.arguments == 0x7800002000);
    REQUIRE(indexed.count);
    CHECK(indexed.count->address == 0x9a00003000);
    CHECK(indexed.count->max == 3);
    CHECK(indexed.count->stride == 24);
    const auto& arrays = std::get<DrawIndirect>(list->back());
    CHECK_FALSE(arrays.indices);
    CHECK_FALSE(arrays.count);
    CHECK(arrays.arguments == 0xbc00004000);
}

TEST_CASE("Counted draws with no capacity leave room for restart state") {
    Fixture<u64> f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Run("nvnCommandBufferMultiDrawArraysIndirectCount", {{f.kBuffer, 4, 0, 0, 0, 16}});
    f.Run("nvnCommandBufferMultiDrawElementsIndirectCount", {{f.kBuffer, 4, 1, 0, 0, 0, ~0u, 20}});
    f.Counts(0, 16);
    f.Cmd("SetPrimitiveRestart", 1, ~0u);
    f.Counts(12, 16);
    f.Cmd("SetPrimitiveRestart", 0, 64);
    f.Counts(16, 16);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 2);
    CHECK(std::get<SetPrimitiveRestart>(list->front()).index == ~0u);
    CHECK_FALSE(std::get<SetPrimitiveRestart>(list->back()).index);
}

TEST_CASE("Raster switches charge separate command costs on both ABIs") {
    const auto check = []<class Word>(Fixture<Word>& f) {
        f.Init();
        f.Cmd("BeginRecording");
        f.Cmd("SetRasterizerDiscard", 1);
        f.Counts(4, 16);
        f.Cmd("SetDepthClamp", 1);
        f.Counts(12, 16);
        f.Cmd("SetProvokingVertexMode", 0);
        f.Counts(28, 16);
        f.Cmd("SetProvokingVertexMode", 1);
        f.Counts(44, 16);
        const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
        REQUIRE(list);
        REQUIRE(list->size() == 4);
        CHECK(std::get<SetRasterizerDiscard>(list->at(0)).enabled);
        CHECK(std::get<SetDepthClamp>(list->at(1)).enabled);
        CHECK(std::get<SetProvokingVertex>(list->at(2)).mode == ProvokingVertex::First);
        CHECK(std::get<SetProvokingVertex>(list->at(3)).mode == ProvokingVertex::Last);
    };
    Fixture<u32> a32;
    Fixture<u64> a64;
    check(a32);
    check(a64);
}

TEST_CASE("Plain indexed draws read the full A32 address and charge only 24 command bytes") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    const u32 stack[]{0x1234, 0x56};
    Frame<u32> draw{{f.kBuffer, 4, 2, 6}};
    draw.stack = std::as_bytes(std::span{stack}).first(7);
    const auto result = f.recorder.Invoke("nvnCommandBufferDrawElements", draw);
    REQUIRE_FALSE(result);
    CHECK(result.error() == Error::ShortStack);
    f.Counts(0, 16);
    draw.stack = std::as_bytes(std::span{stack});
    REQUIRE(f.memory.Write(f.kCommands + 24, 0xbadbad00u));
    f.Run("nvnCommandBufferDrawElements", draw);
    f.Counts(24, 16);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 1);
    CHECK(std::get<DrawElements>(list->front()).index_buffer == 0x5600001234);
    CHECK(f.memory.Read<u32>(f.kCommands + 24) == 0xbadbad00u);
}

TEST_CASE("A32 point size and line width read the float register and each cost twelve bytes") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Run("nvnCommandBufferSetPointSize", {{f.kBuffer}, {2.5f}});
    f.Counts(12, 16);
    f.Run("nvnCommandBufferSetLineWidth", {{f.kBuffer}, {3.5f}});
    f.Counts(24, 16);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 2);
    CHECK(std::get<SetPointSize>(list->front()).size == 2.5f);
    CHECK(std::get<SetLineWidth>(list->back()).width == 3.5f);
}

TEST_CASE("A32 numbered bounds read a complete rectangle before charging command bytes") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    for (auto name : {"nvnCommandBufferSetScissors", "nvnCommandBufferSetViewports"}) {
        CAPTURE(name);
        const auto result = f.recorder.Invoke(name, Frame<u32>{{f.kBuffer, 0, 1, f.kBase + 0x4000 - 15}});
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::InvalidMemory);
    }
    f.Counts(0, 16);
    f.Cmd("DiscardColor", 0);
    f.Cmd("DiscardDepthStencil");
    f.Counts(8, 16);
    REQUIRE(f.memory.Write(f.kData, std::array<i32, 4>{2, 1, 3, 4}));
    f.Cmd("SetScissors", 0, 1, f.kData);
    f.Counts(20, 16);
    REQUIRE(f.memory.Write(f.kData, std::array<f32, 4>{0.5f, 2, 8, 6}));
    f.Cmd("SetViewports", 0, 1, f.kData);
    f.Counts(60, 16);
}

template <class Word>
void CheckViewportSwizzles() {
    Fixture<Word> f;
    f.Init();
    f.Cmd("BeginRecording");
    constexpr auto name = "nvnCommandBufferSetViewportSwizzles";
    const auto result = f.recorder.Invoke(name, Frame<Word>{{f.kBuffer, 0, 1, f.kBase + 0x4000 - 15}});
    REQUIRE_FALSE(result);
    CHECK(result.error() == Error::InvalidMemory);
    f.Counts(0, 16);
    REQUIRE(f.memory.Write(f.kData, std::array<u32, 4>{7, 4, 1, 1}));
    f.Cmd("SetViewportSwizzles", 0, 1, f.kData);
    REQUIRE(f.memory.Write(f.kData, std::array<u32, 4>{0, 2, 4, 6}));
    f.Counts(80, 16);
    const auto records = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(records);
    REQUIRE(records->size() == 1);
    using enum shader::ViewportAxis;
    CHECK(std::get<SetViewportSwizzle>(records->front()).axes ==
          shader::ViewportSwizzle{NegativeW, PositiveZ, NegativeX, NegativeX});
}

TEST_CASE("Viewport swizzles snapshot signed axes on both guest ABIs") {
    CheckViewportSwizzles<u32>();
    CheckViewportSwizzles<u64>();
}

template <class Word>
void CheckPatchLevels() {
    Fixture<Word> f;
    f.Init();
    f.Cmd("BeginRecording");
    for (const auto& [name, bytes] : {std::pair{"nvnCommandBufferSetInnerTessellationLevels", 8u},
                                      std::pair{"nvnCommandBufferSetOuterTessellationLevels", 16u}}) {
        const Word address = f.kBase + 0x4000 - bytes + 1;
        const auto result = f.recorder.Invoke(name, Frame<Word>{{f.kBuffer, address}});
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::InvalidMemory);
    }
    f.Counts(0, 16);
    f.Cmd("SetPatchSize", 32);
    f.Counts(4, 16);
    constexpr std::array inner{2.f, 4.5f};
    constexpr std::array outer{3.f, 0.f, 7.f, 6.f};
    REQUIRE(f.memory.Write(f.kData, inner));
    f.Cmd("SetInnerTessellationLevels", f.kData);
    f.Counts(16, 16);
    REQUIRE(f.memory.Write(f.kData, outer));
    f.Cmd("SetOuterTessellationLevels", f.kData);
    REQUIRE(f.memory.Write(f.kData, std::array<f32, 4>{}));
    f.Counts(36, 16);
    const auto records = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(records);
    REQUIRE(records->size() == 3);
    CHECK(std::get<SetPatchSize>((*records)[0]).points == 32);
    CHECK(std::get<SetInnerLevels>((*records)[1]).values == inner);
    CHECK(std::get<SetOuterLevels>((*records)[2]).values == outer);
}

TEST_CASE("Both guest ABIs copy complete tessellation levels before charging command bytes") {
    CheckPatchLevels<u32>();
    CheckPatchLevels<u64>();
}

TEST_CASE("DrawTexture checks both rectangles before charging a 48-byte record") {
    Fixture f;
    f.Init();
    f.Cmd("BeginRecording");
    constexpr auto dst = f.kData, src = dst + 16, short_region = f.kBase + 0x4000 - 15;
    constexpr u64 handle = 0x00300007;
    for (const auto& args : {Frame<u64>{{f.kBuffer, handle, dst, short_region}},
                             Frame<u64>{{f.kBuffer, handle, short_region, src}}}) {
        const auto result = f.recorder.Invoke("nvnCommandBufferDrawTexture", args);
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::InvalidMemory);
    }
    f.Counts(0, 16);
    constexpr std::array destination{2.f, 3.f, 10.f, 15.f}, source{5.f, 7.f, 1.f, 1.f};
    REQUIRE(f.memory.Write(dst, destination));
    REQUIRE(f.memory.Write(src, source));
    REQUIRE(f.memory.Write(f.kCommands + 48, 0x12345678u));
    f.Cmd("DrawTexture", handle, dst, src);
    f.Counts(48, 16);
    CHECK(f.memory.Read<u32>(f.kCommands + 48) == 0x12345678u);
    CHECK(f.memory.Read<u64>(f.kCommands + 8) == handle);
    CHECK(f.memory.Read<std::array<f32, 4>>(f.kCommands + 16) == destination);
    CHECK(f.memory.Read<std::array<f32, 4>>(f.kCommands + 32) == source);
    REQUIRE(f.memory.Write(dst, std::array<f32, 8>{}));
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 1);
    const auto& draw = std::get<DrawTexture>(list->front());
    CHECK(draw.handle == handle);
    CHECK(draw.destination == destination);
    CHECK(draw.source == source);
}

TEST_CASE("Recording writes only charged command bytes and snapshots inline values") {
    Fixture f;
    f.Init(116);
    std::ranges::fill(f.memory.View({f.kCommands, 128}), std::byte{0xcd});
    const u64 value = 0x123456789abcdef0;
    REQUIRE(f.memory.Write(f.kData, value));
    f.Cmd("BeginRecording");
    f.Cmd("DispatchCompute", 1, 2, 3);
    f.Run("nvnCommandBufferUpdateUniformBuffer", {{f.kBuffer, 0x1000, 256, 20, 5, f.kData}});
    f.Cmd("DrawArrays", 2, 3, 4);
    REQUIRE(f.memory.Write(f.kData, u64{}));
    f.Counts(116, 32, 116);
    f.Cmd("Barrier", 13);
    const Handle handle{f.Cmd("EndRecording")};
    f.Counts(116, 72, 116);
    CHECK(f.bytes[0x2000] != std::byte{0xcd});
    CHECK(f.bytes[0x2000 + 116] == std::byte{0xcd});
    const auto list = f.recorder.Snapshot(handle);
    REQUIRE(list);
    REQUIRE(list->size() == 4);
    const auto& update = std::get<UpdateUniform>((*list)[1]);
    CHECK(update.destination == 0x1014);
    CHECK(std::ranges::equal(update.data, std::as_bytes(std::span{&value, 1}).first(5)));
    CHECK(std::get<Barrier>(list->back()).bits == 13);
    REQUIRE(f.memory.Write(f.kCommands + 40 + 16, ~u64{}));
    CHECK(f.recorder.Snapshot(handle).error() == Error::InvalidMemory);
}

TEST_CASE("NVN A32 uniform updates and buffer binds read aligned guest pairs") {
    Fixture<u32> f;
    f.Init();
    f.Cmd("BeginRecording");
    const u32 update[]{256, 4, 8, f.kData};
    f.Run("nvnCommandBufferUpdateUniformBuffer",
          {{f.kBuffer, 0xbad, 6, 7}, {}, std::as_bytes(std::span{update})});
    const u32 bind[]{9, 1, 64};
    f.Run("nvnCommandBufferBindUniformBuffer",
          {{f.kBuffer, 5, 2, 0xbad}, {}, std::as_bytes(std::span{bind})});
    f.Run("nvnCommandBufferBindStorageBuffer",
          {{f.kBuffer, 0, 3, 0xbad}, {}, std::as_bytes(std::span{bind})});
    const Handle handle{f.Cmd("EndRecording")};
    f.Counts(64, 112);
    const auto list = f.recorder.Snapshot(handle);
    REQUIRE(list);
    CHECK(std::get<UpdateUniform>((*list)[0]).destination == 0x70000000a);
    CHECK(std::get<BindBuffer>((*list)[1]).address == 0x100000009);
    CHECK(std::get<BindBuffer>((*list)[2]).storage);
}

TEST_CASE("NVN counts command ranges, not callee entries, across calls and copies") {
    Fixture f;
    f.Init(0x400, 0x200);
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 1, 3, 4);
    f.Run("nvnCommandBufferBindUniformBuffer", {{f.kBuffer, 1, 2, 0x100000004, 128}});
    f.Run("nvnCommandBufferBindStorageBuffer", {{f.kBuffer, 5, 2, 32, 16}});
    const Handle source{f.Cmd("EndRecording")};
    f.Counts(52, 80, 0x400, 0x200);
    REQUIRE(f.memory.Write(f.kHandles, std::array{source, source}));

    f.Cmd("BeginRecording");
    f.Cmd("Barrier", 1);
    f.Cmd("CallCommands", 2, f.kHandles);
    f.Counts(64, 176, 0x400, 0x200);
    f.Cmd("DrawArrays", 1, 2, 3);
    const Handle caller{f.Cmd("EndRecording")};
    f.Counts(96, 208, 0x400, 0x200);
    const auto calls = f.recorder.Snapshot(caller);
    REQUIRE(calls);
    CHECK(std::get<Call>((*calls)[1]).target == source);
    CHECK(std::get<Call>((*calls)[2]).target == source);

    f.Cmd("BeginRecording");
    f.Cmd("CopyCommands", 2, f.kHandles);
    const Handle copy{f.Cmd("EndRecording")};
    f.Counts(200, 264, 0x400, 0x200);
    f.Run("nvnDeviceFinalizeCommandHandle", {{f.kBase, static_cast<u64>(source)}});
    CHECK_FALSE(f.recorder.Snapshot(source));
    const auto copied = f.recorder.Snapshot(copy);
    REQUIRE(copied);
    REQUIRE(copied->size() == 6);
    CHECK(std::get<DrawArrays>((*copied)[3]).first == 3);
    CHECK(std::get<BindBuffer>((*copied)[4]).address == 0x100000004);
    CHECK(std::get<BindBuffer>((*copied)[5]).storage);
}

TEST_CASE("Release annotations accept checkpoints without consuming list memory or retaining text") {
    Fixture f;
    f.Init();
    constexpr u64 ignored = ~u64{};
    constexpr u64 domain = 17;
    f.Cmd("BeginRecording");
    f.Cmd("InsertDebugMarker", ignored);
    f.Cmd("PushDebugGroup", domain, ignored);
    f.Cmd("DrawArrays", 4, 9, 3);
    const auto bytes = f.bytes;
    f.Cmd("PushDebugGroupDynamic", domain, ignored);
    f.Cmd("InsertDebugMarkerDynamic", domain, ignored);
    CHECK(f.Cmd("InsertCheckpointDynamic", ignored) == 1);
    f.Cmd("PopDebugGroupId", domain);
    f.Cmd("PushDebugGroupStatic", domain, ignored);
    f.Cmd("InsertDebugMarkerStatic", domain, ignored);
    CHECK(f.Cmd("InsertCheckpointStatic", ignored) == 1);
    f.Cmd("PopDebugGroup");
    f.Cmd("PopDebugGroup");
    CHECK(std::ranges::equal(f.bytes, bytes));
    f.Counts(32, 16);
    f.Cmd("DrawArrays", 4, 12, 3);
    const auto list = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(list);
    REQUIRE(list->size() == 2);
    CHECK(std::get<DrawArrays>(list->front()).first == 9);
    CHECK(std::get<DrawArrays>(list->back()).first == 12);
    CHECK(f.requests.empty());
    const auto closed = f.recorder.Invoke("nvnCommandBufferInsertCheckpointDynamic", Frame<u64>{{f.kBuffer}});
    REQUIRE_FALSE(closed);
    CHECK(closed.error() == Error::InvalidState);
    f.Cmd("Finalize");
    for (auto name : {"nvnCommandBufferInsertCheckpointStatic", "nvnCommandBufferPushDebugGroup",
                      "nvnCommandBufferInsertDebugMarker", "nvnCommandBufferPopDebugGroupId"}) {
        CAPTURE(name);
        const auto result = f.recorder.Invoke(name, Frame<u64>{{f.kBuffer, domain, ignored}});
        REQUIRE_FALSE(result);
        CHECK(result.error() == Error::InvalidObject);
    }
}

TEST_CASE("NVN checks 32 bytes for a pending range but only charges 24 in an open block") {
    for (const u64 capacity : {88u, 95u, 96u}) {
        Fixture f;
        f.Init();
        f.Cmd("BeginRecording");
        const Handle empty{f.Cmd("EndRecording")};
        f.Counts(0, 24);
        REQUIRE(f.memory.Write(f.kHandles, empty));
        f.Cmd("AddControlMemory", f.kControl + 0x200, capacity);
        f.Cmd("BeginRecording");
        f.Cmd("CallCommands", 1, f.kHandles);
        f.Cmd("Barrier", 1);
        f.Cmd("EndRecording");
        f.Counts(12, capacity < 96 ? 56 : 80, 0x400, capacity);
    }
}

TEST_CASE("Control-only recordings keep four command bytes if available but live by control reuse") {
    for (const u64 capacity : {0u, 3u, 4u, 20u}) {
        Fixture f;
        f.Init(capacity);
        f.Cmd("BeginRecording");
        f.Cmd("BindTexture", 5, 3, 4);
        const Handle first{f.Cmd("EndRecording")};
        f.Counts(capacity < 4 ? 0 : 4, 40, capacity);
        CHECK(f.requests.empty());
        f.Cmd("AddCommandMemory", f.kPool, 0, 64);
        f.Cmd("BeginRecording");
        f.Cmd("DrawArrays");
        const Handle later{f.Cmd("EndRecording")};
        REQUIRE(f.recorder.Snapshot(first));
        f.Cmd("AddControlMemory", f.kControl, 0x100);
        REQUIRE(f.recorder.Snapshot(first));
        f.Cmd("BeginRecording");
        CHECK_FALSE(f.recorder.Snapshot(first));
        f.Cmd("EndRecording");
        REQUIRE(f.recorder.Snapshot(later));
    }
}

TEST_CASE("A reused command ring retires only overwritten ranges, never on add") {
    Fixture f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Cmd("BindTexture", 1, 2, 3);
    const Handle spilled{f.Cmd("EndRecording")};
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays");
    const Handle next{f.Cmd("EndRecording")};
    f.Cmd("AddCommandMemory", f.kPool, 0, 52);
    REQUIRE(f.recorder.Snapshot(spilled));
    f.Cmd("BeginRecording");
    f.Cmd("BindTexture", 1, 3, 4);
    f.Cmd("EndRecording");
    f.Counts(20, 168, 52);
    CHECK_FALSE(f.recorder.Snapshot(spilled));
    REQUIRE(f.recorder.Snapshot(next));
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays");
    CHECK_FALSE(f.recorder.Snapshot(next));
    const Handle replacement{f.Cmd("EndRecording")};
    f.Cmd("Initialize", f.kBase);
    f.Counts(0, 0, 0, 0);
    REQUIRE(f.recorder.Snapshot(replacement));
    f.Run("nvnMemoryPoolFinalize", {{f.kPool}});
    CHECK_FALSE(f.recorder.Snapshot(replacement));
}

TEST_CASE("Replacing memory mid-recording keeps both segments live until either is overwritten") {
    Fixture f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays", 1, 2, 3);
    f.Cmd("AddCommandMemory", f.kPool, 256, 64);
    f.Cmd("AddControlMemory", f.kControl + 256, 64);
    f.Counts(0, 0, 64, 64);
    f.Cmd("DrawArrays", 4, 5, 6);
    const Handle split{f.Cmd("EndRecording")};
    f.Counts(32, 40, 64, 64);
    const auto snapshot = f.recorder.Snapshot(split);
    REQUIRE(snapshot);
    REQUIRE(snapshot->size() == 2);
    CHECK(std::get<DrawArrays>(snapshot->back()).count == 6);
    f.Cmd("AddControlMemory", f.kControl + 16, 128);
    f.Cmd("BeginRecording");
    CHECK_FALSE(f.recorder.Snapshot(split));
    f.Cmd("DrawArrays");
    const Handle next{f.Cmd("EndRecording")};
    f.Cmd("AddCommandMemory", f.kPool, 0, 512);
    f.Cmd("AddControlMemory", f.kControl + 512, 128);
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays");
    REQUIRE(f.recorder.Snapshot(next));
    f.Cmd("AddCommandMemory", f.kPool, 296, 64);
    f.Cmd("Barrier", 1);
    CHECK_FALSE(f.recorder.Snapshot(next));
    f.Cmd("EndRecording");
}

TEST_CASE("One buffer cannot publish a recording overwritten by another buffer") {
    Fixture f;
    f.Init();
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays");
    const u64 other = f.kBuffer + 0x100;
    f.Run("nvnCommandBufferInitialize", {{other, f.kBase}});
    f.Run("nvnCommandBufferAddCommandMemory", {{other, f.kPool, 8, 32}});
    f.Run("nvnCommandBufferBeginRecording", {{other}});
    f.Run("nvnCommandBufferDrawArrays", {{other, 1, 2, 3}});
    const Handle live{f.Run("nvnCommandBufferEndRecording", {{other}})};
    const auto stale = f.recorder.Invoke("nvnCommandBufferEndRecording", Frame<u64>{{f.kBuffer}});
    REQUIRE_FALSE(stale);
    CHECK(stale.error() == Error::InvalidMemory);
    CHECK_FALSE(f.Cmd("IsRecording"));
    REQUIRE(f.recorder.Snapshot(live));
}

TEST_CASE("A callback replacing control memory at Begin does not link an unopened list") {
    Fixture f;
    f.Init(32, 16);
    f.Cmd("SetMemoryCallback", 1);
    f.respond = [&](Request request) {
        REQUIRE(request.event == Event::Control);
        const auto nested = f.recorder.Invoke("nvnCommandBufferFinalize", Frame<u64>{{f.kBuffer}});
        REQUIRE_FALSE(nested);
        CHECK(nested.error() == Error::InvalidState);
        f.Cmd("AddControlMemory", f.kControl, 256);
    };
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays");
    const Handle handle{f.Cmd("EndRecording")};
    REQUIRE(f.recorder.Snapshot(handle));
    f.Counts(32, 56, 32, 256);
}

TEST_CASE("NVN refill events carry the request minimum, not a reserved capacity") {
    Fixture f;
    f.Init(31, 40);
    f.Cmd("SetMemoryCallback", 99);
    f.Cmd("SetMemoryCallbackData", 42);
    f.respond = [&](Request request) {
        CHECK(request.buffer == f.kBuffer);
        CHECK(request.callback == 99);
        CHECK(request.data == 42);
        if (request.event == Event::Command) {
            f.Cmd("AddCommandMemory", f.kPool, 512, 32);
        } else {
            f.Cmd("AddControlMemory", f.kControl + 256, 256);
        }
    };
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays");
    f.Cmd("EndRecording");
    REQUIRE(f.requests.size() == 2);
    CHECK(f.requests[0].event == Event::Command);
    CHECK(f.requests[0].minimum == 0x200);
    CHECK(f.requests[1].event == Event::Control);
    CHECK(f.requests[1].minimum == 0x100);
    f.Counts(32, 40, 32, 256);

    f.respond = {};
    f.Cmd("BeginRecording");
    f.Run("nvnCommandBufferUpdateUniformBuffer", {{f.kBuffer, 1, 1024, 0, 513, f.kData}});
    f.Cmd("EndRecording");
    REQUIRE(f.requests.size() == 3);
    CHECK(f.requests.back().minimum == 36 + 516);
    f.Counts(32, 64, 32, 256);
}

TEST_CASE("An interrupted copy keeps its decoded suffix across multiple guest refills") {
    Fixture<> f;
    f.recorder = Recorder{f.memory, GuestRefill{}};
    f.Init();
    f.Cmd("BeginRecording");
    for (u64 first : {3u, 6u, 9u}) {
        f.Cmd("DrawArrays", 4, first, 3);
    }
    const auto source = f.Cmd("EndRecording");
    REQUIRE(f.memory.Write(f.kHandles, source));
    f.Cmd("SetMemoryCallback", f.kData);
    f.Cmd("SetMemoryCallbackData", f.kData + 8);
    f.Cmd("AddCommandMemory", f.kPool, 256, 32);
    f.Cmd("BeginRecording");
    f.Cmd("CopyCommands", 1, f.kHandles);
    f.Run("nvnDeviceFinalizeCommandHandle", {{f.kBase, source}});
    REQUIRE(f.memory.Write(f.kHandles, u64{}));
    for (u64 offset : {512u, 768u}) {
        const auto request = f.recorder.TakeCallback();
        REQUIRE(request);
        CHECK(request->buffer == f.kBuffer);
        CHECK(request->event == Event::Command);
        CHECK(request->minimum == 512);
        CHECK(request->callback == f.kData);
        CHECK(request->data == f.kData + 8);
        CHECK_FALSE(f.recorder.TakeCallback());
        CHECK_FALSE(f.recorder.Invoke("nvnCommandBufferFinalize", Frame<u64>{{f.kBuffer}}));
        CHECK_FALSE(f.recorder.Invoke("nvnCommandBufferInitialize", Frame<u64>{{f.kBuffer, f.kBase}}));
        f.Cmd("AddCommandMemory", f.kPool, offset, 32);
        REQUIRE(f.recorder.ResumeRecording(f.kBuffer));
    }
    CHECK_FALSE(f.recorder.TakeCallback());
    CHECK_FALSE(f.recorder.ResumeRecording(f.kBuffer));
    const auto copy = f.recorder.Snapshot(Handle{f.Cmd("EndRecording")});
    REQUIRE(copy);
    REQUIRE(copy->size() == 3);
    CHECK(std::get<DrawArrays>(copy->at(0)).first == 3);
    CHECK(std::get<DrawArrays>(copy->at(1)).first == 6);
    CHECK(std::get<DrawArrays>(copy->at(2)).first == 9);
}

TEST_CASE("Control callbacks can supply exactly the requested bytes for a large array") {
    for (const bool flush : {false, true}) {
        CAPTURE(flush);
        Fixture<> f;
        f.recorder = Recorder{f.memory, GuestRefill{}};
        f.Init(1024, 32);
        f.Cmd("SetMemoryCallback", f.kData);
        f.Cmd("BeginRecording");
        if (flush) {
            f.Cmd("DrawArrays");
        }
        f.Run("nvnCommandBufferBindTexturesDeferred", {{f.kBuffer, 5, 0, 32, f.kData}});
        const auto supply = [&](u64 offset, u64 minimum) {
            const auto request = f.recorder.TakeCallback();
            REQUIRE(request);
            REQUIRE(request->event == Event::Control);
            CHECK(request->minimum == minimum);
            f.Cmd("AddControlMemory", f.kControl + offset, request->minimum);
            REQUIRE(f.recorder.ResumeRecording(f.kBuffer));
        };
        if (flush) {
            supply(256, 256);
        }
        supply(512, 528);
        CHECK_FALSE(f.recorder.TakeCallback());
        f.Counts(flush ? 320u : 288u, 512, 1024, 528);
    }
}

TEST_CASE("A guest callback must provide room for the interrupted command") {
    Fixture<> f;
    f.recorder = Recorder{f.memory, GuestRefill{}};
    f.Init(32, 16);
    f.Cmd("SetMemoryCallback", f.kData);
    f.Cmd("BeginRecording");
    const auto begin = f.recorder.TakeCallback();
    REQUIRE(begin);
    REQUIRE(begin->event == Event::Control);
    f.Cmd("AddControlMemory", f.kControl, 256);
    REQUIRE(f.recorder.ResumeRecording(f.kBuffer));
    f.Counts(0, 16, 32, 256);
    f.Cmd("DrawArrays");
    f.Cmd("DrawArrays");
    REQUIRE(f.recorder.TakeCallback());
    f.Cmd("AddCommandMemory", f.kPool, 64, 31);
    const auto result = f.recorder.ResumeRecording(f.kBuffer);
    REQUIRE_FALSE(result);
    CHECK(result.error() == Error::InvalidMemory);
    CHECK_FALSE(f.recorder.TakeCallback());
}

TEST_CASE("NVN callback switches are independent; unchecked control is accounting only") {
    Fixture f;
    f.Init(3, 16);
    f.Cmd("SetMemoryCallback", 1);
    f.Cmd("SetCommandMemoryCallbackEnabled", 0);
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays");
    f.Cmd("EndRecording");
    REQUIRE(f.requests.size() == 2);
    CHECK(f.requests[0].event == Event::Control);
    CHECK(f.requests[1].event == Event::Control);
    f.Counts(0, 0, 3, 16);
    f.Cmd("SetControlMemoryCallbackEnabled", 0);
    f.Cmd("SetCommandMemoryCallbackEnabled", 1);
    f.Cmd("BeginRecording");
    f.Cmd("DrawArrays");
    f.Cmd("EndRecording");
    REQUIRE(f.requests.size() == 3);
    CHECK(f.requests.back().event == Event::Command);
    f.Counts(0, 24, 3, 16);
    CHECK(f.memory.Read<u64>(f.kControl) == 0);
}

TEST_CASE("Failed NVN resolution, unsupported adapters and bad guest ranges stop before mutation") {
    Fixture f;
    f.Init();
    const Frame<u64> frame{{f.kBuffer}};
    const auto bad = [&](std::string_view name, const Frame<u64>& args, Error error) {
        const auto result = f.recorder.Invoke(name, args);
        REQUIRE_FALSE(result);
        CHECK(result.error() == error);
    };
    bad("nvnNotACommand", frame, Error::UnknownFunction);
    bad("nvnCommandBufferBindProgram", frame, Error::Unsupported);
    CHECK(UnimplementedCalls() ==
          std::vector<UnimplementedCall>{{"nvnCommandBufferBindProgram", 1}, {"nvnNotACommand", 1}});
    bad("nvnCommandBufferEndRecording", frame, Error::InvalidState);
    bad("nvnCommandBufferAddCommandMemory", {{f.kBuffer, f.kPool, ~u64{}, 1}}, Error::InvalidMemory);
    bad("nvnCommandBufferAddControlMemory", {{f.kBuffer, ~u64{}, 1}}, Error::InvalidMemory);
    f.Cmd("BeginRecording");
    bad("nvnCommandBufferBeginRecording", frame, Error::InvalidState);
    bad("nvnCommandBufferSetStencilRef", {{f.kBuffer, 4, 7}}, Error::Unsupported);
    for (auto mode : {2u, ~0u}) {
        bad("nvnCommandBufferSetProvokingVertexMode", {{f.kBuffer, mode}}, Error::Unsupported);
    }
    for (auto size : {0u, 33u, ~0u}) {
        bad("nvnCommandBufferSetPatchSize", {{f.kBuffer, size}}, Error::Unsupported);
    }
    bad("nvnCommandBufferCallCommands", {{f.kBuffer, 2, f.kHandles}}, Error::InvalidHandle);
    bad("nvnCommandBufferCopyCommands", {{f.kBuffer, ~u64{}, f.kHandles}}, Error::InvalidMemory);
    bad("nvnCommandBufferUpdateUniformBuffer", {{f.kBuffer, 6, 256, 250, 8, f.kData}}, Error::InvalidMemory);
    bad("nvnCommandBufferUpdateUniformBuffer", {{f.kBuffer, 6, 256, 0, 8, ~u64{}}}, Error::InvalidMemory);
    f.Counts(0, 16);
    f.Cmd("Finalize");
    bad("nvnCommandBufferBeginRecording", frame, Error::InvalidObject);
}

} // namespace
} // namespace lichii::gpu::nvn
