#include "gpu/nvn/replay/replay.hpp"
#include "gpu/memory/arena.test.hpp"
#include "gpu/shader/snx/cache.hpp"
#include "gpu/vk/renderer/renderer.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <xcb/xcb.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <tuple>

namespace lichii::gpu {
namespace {

constexpr QueueId kProducer{1}, kConsumer{2};
constexpr u64 kBase = 0x400000, kGpu = 0x100000000;
constexpr PoolId kPool{17};
constexpr u64 kTarget = 1024, kUpload = 512;
constexpr u32 kWidth = 23, kHeight = 12, kPitch = 112;
constexpr u64 kCb = 0x1100, kData = 0x1500;

struct Fixture final : nvn::Resources {
    std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> display{xcb_connect(nullptr, nullptr),
                                                                         xcb_disconnect};
    test::Changes changes;
    std::unique_ptr<os::memory::Arena> arena =
        os::memory::Arena::Create(32, {.observer = &changes, .direct_cpu = true});
    std::optional<os::memory::Pins> mapping;
    vk::Device* device{};
    std::unique_ptr<vk::VulkanRenderer> gpu;
    std::unique_ptr<nvn::Replay> replay;
    std::array<std::byte, 0x4000> bytes{};
    nvn::Memory memory{0x1000, bytes};
    nvn::Recorder recorder;
    std::weak_ptr<const void> staged;
    std::vector<BufferRange> writes;
    xcb_window_t root{};

    explicit Fixture(nvn::ImageResolver images = {}) : recorder{memory, {}, std::move(images)} {
        REQUIRE(arena);
        REQUIRE_FALSE(xcb_connection_has_error(display.get()));
        root = xcb_setup_roots_iterator(xcb_get_setup(display.get())).data->root;
        const auto window = xcb_generate_id(display.get());
        xcb_create_window(display.get(), XCB_COPY_FROM_PARENT, window, root, 0, 0, kWidth, kHeight, 0,
                          XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr);
        REQUIRE_FALSE(xcb_request_check(display.get(), xcb_map_window_checked(display.get(), window)));
        auto opened = vk::Device::Open(host::XcbSurface{display.get(), window});
        REQUIRE(opened);
        REQUIRE((*opened)->Caps().driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE);
        device = opened->get();
        const auto page = arena->HostPage();
        REQUIRE(arena->Map(kBase, page, os::MemoryType::Normal, os::MemoryPermission::ReadWrite).Ok());
        auto renderer = vk::VulkanRenderer::Create(
            std::move(*opened), memory::Tracker::Create({arena->CpuBase(), 32}, page),
            [&](GuestRange range) { return test::Writable(mapping.emplace(*arena), range); });
        REQUIRE(renderer);
        gpu = std::move(*renderer);
        changes.target = gpu.get();
        gpu->Map(kPool, {kBase, page});
        mapping.reset();
        REQUIRE_FALSE(gpu->Failure());
        replay = std::make_unique<nvn::Replay>(*gpu, *this);
        REQUIRE(replay->Open(kProducer, SyncpointId{11}));
        REQUIRE(replay->Open(kConsumer, SyncpointId{12}));
        Invoke("nvnMemoryPoolBuilderSetDefaults", {{0x1400}});
        Invoke("nvnMemoryPoolBuilderSetStorage", {{0x1400, 0x3000, 0x2000}});
        REQUIRE(Invoke("nvnMemoryPoolInitialize", {{0x1300, 0x1400}}) == 1);
        REQUIRE(Invoke("nvnCommandBufferInitialize", {{kCb, 0x1000}}) == 1);
        Invoke("nvnCommandBufferAddCommandMemory", {{kCb, 0x1300, 0, 0x2000}});
        Invoke("nvnCommandBufferAddControlMemory", {{kCb, 0x2000, 0x1000}});
    }

    ~Fixture() override {
        if (gpu) {
            gpu->LandWrites({});
        }
        changes.target = nullptr;
    }

    u64 Invoke(std::string_view name, nvn::Frame<u64> frame) {
        CAPTURE(name);
        auto result = recorder.Invoke(name, frame);
        REQUIRE(result);
        return *result;
    }

    std::optional<nvn::Pinned<BufferRange>> Buffer(u64 address, u64 size) override {
        const auto range = gpu->Resolve(kPool, address - kGpu, size);
        if (!range) {
            return {};
        }
        auto pin = std::make_shared<os::memory::Pins>(*arena);
        REQUIRE_FALSE(test::Writable(*pin, {kBase + range->offset, size}).empty());
        return nvn::Pinned<BufferRange>{*range, pin};
    }
    std::optional<nvn::Pinned<SampledImage>> Texture(u64, const nvn::DescriptorPools&) override { return {}; }
    std::optional<nvn::Pinned<BufferRange>> Upload(std::span<const std::byte> data) override {
        REQUIRE(staged.expired());
        REQUIRE(data.size() <= kTarget - kUpload);
        REQUIRE(gpu->WillWrite({kBase + kUpload, data.size()}));
        std::memcpy(arena->CpuBase() + kBase + kUpload, data.data(), data.size());
        auto result = Buffer(kGpu + kUpload, data.size());
        REQUIRE(result);
        staged = result->owner;
        return result;
    }
    u64 Generation(BufferRange range) override {
        const auto refreshed = gpu->Resolve(range.pool, range.offset, range.size);
        REQUIRE(refreshed);
        return refreshed->generation;
    }
    void Written(BufferRange range) override { writes.push_back(range); }

    nvn::Pinned<ImageView> Image(Format format, u64 offset = kTarget) {
        auto pin = Buffer(kGpu + offset, kHeight * kPitch);
        REQUIRE(pin);
        return {{pin->value, format, {kWidth, kHeight}, Linear{kPitch}}, pin->owner};
    }

    Submission Send(nvn::Inputs inputs) {
        const std::array lists{nvn::Handle{Invoke("nvnCommandBufferEndRecording", {{kCb}})}};
        const auto sent = replay->Submit(kProducer, recorder, lists, inputs);
        REQUIRE(sent);
        Invoke("nvnDeviceFinalizeCommandHandle", {{0x1000, static_cast<u64>(lists[0])}});
        return *sent;
    }

    void Retire(Submission expected) {
        REQUIRE_FALSE(replay->Finished(expected));
        auto result = gpu->NextCompletion();
        if (!result) {
            FAIL(result.error().operation << ": " << result.error().result);
        }
        REQUIRE(*result);
        CHECK((**result).queue == expected.queue);
        CHECK((**result).id == expected.id);
        REQUIRE(replay->Complete(**result));
        CHECK(replay->Finished(expected));
    }
};

TEST_CASE("Recorded Switch 1 uniform update and depth clear retire after Vulkan writeback") {
    Fixture f;
    const std::array waits{Submission{kProducer, SubmissionId{1}}};
    const auto consumer = f.replay->Submit(kConsumer, f.recorder, {}, {.waits = waits});
    REQUIRE(consumer);
    CHECK(f.replay->Pump() == 0);
    constexpr u32 kPayload = 0x1234abcd;
    REQUIRE(f.memory.Write(kData, kPayload));
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferUpdateUniformBuffer", {{kCb, kGpu, 128, 20, 4, kData}});
    f.Invoke("nvnCommandBufferBarrier", {{kCb, 0x10}});
    f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 1, 0, 0}, {0.625f}});
    const auto producer = f.Send({.depth = f.Image(Format::D32Float)});
    REQUIRE(f.memory.Write(kData, u32{}));
    CHECK(f.replay->Pump() == 1);
    REQUIRE_FALSE(f.gpu->Failure());
    CHECK_FALSE(f.staged.expired());
    CHECK(f.writes.size() == 2);
    CHECK(f.arena->Read<u32>(kBase + kTarget) == 0);
    CHECK(f.replay->Pump() == 0);
    f.Retire(producer);
    CHECK(f.staged.expired());
    CHECK(f.arena->Read<u32>(kBase + 20) == kPayload);
    CHECK(f.arena->Read<u32>(kBase + 16) == 0);
    CHECK(f.arena->Read<u32>(kBase + 24) == 0);
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kPitch / 4; ++x) {
            const auto actual = f.arena->Read<u32>(kBase + kTarget + y * kPitch + x * 4);
            REQUIRE(actual == (x < kWidth ? std::bit_cast<u32>(0.625f) : 0));
        }
    }
    CHECK(f.replay->Pump() == 1);
    f.Retire(*consumer);
    REQUIRE(f.replay->Close(kProducer));
    REQUIRE(f.replay->Close(kConsumer));
    REQUIRE(f.arena->Unmap(kBase, f.arena->HostPage()).Ok());
    CHECK_FALSE(f.gpu->Resolve(kPool, 0, 4));
}

TEST_CASE("An unsupported recorded clear cannot signal a completed fence") {
    Fixture f;
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 1, 2, 0xff}, {0.75f}});
    const auto producer = f.Send({.depth = f.Image(Format::D32Float)});
    REQUIRE(f.replay->Pump() == 1);
    CHECK_FALSE(f.gpu->NextCompletion());
    CHECK_FALSE(f.replay->Finished(producer));
    REQUIRE(f.gpu->Failure());
    CHECK(f.gpu->Failure()->result == VK_ERROR_FEATURE_NOT_PRESENT);
}

TEST_CASE("A scissored D32Float clear must cover the full attachment") {
    Fixture f;
    Rect scissor{0, 0, kWidth, kHeight};
    SECTION("Exact coverage") {}
    SECTION("The scissor extends past the attachment") {
        scissor = {-1, -2, kWidth + 1, kHeight + 3};
    }
    SECTION("One column missing") {
        scissor.width--;
    }
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 1}, {0.375f}});
    const auto producer = f.Send(
        {.depth = f.Image(Format::D32Float), .viewport = Viewport{0, 0, kWidth, kHeight, 0, 1, scissor}});
    REQUIRE(f.replay->Pump() == 1);
    if (scissor.width < kWidth) {
        CHECK_FALSE(f.gpu->NextCompletion());
        CHECK_FALSE(f.replay->Finished(producer));
        CHECK(f.arena->Read<u32>(kBase + kTarget) == 0);
        return;
    }
    f.Retire(producer);
    CHECK(f.arena->Read<u32>(kBase + kTarget) == std::bit_cast<u32>(0.375f));
    CHECK(f.arena->Read<u32>(kBase + kTarget + (kHeight - 1) * kPitch + (kWidth - 1) * 4) ==
          std::bit_cast<u32>(0.375f));
}

TEST_CASE("A submitted depth view pins the real mapping until replay retirement") {
    Fixture f;
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 1, 0, 0}, {0.5f}});
    const auto producer = f.Send({.depth = f.Image(Format::D32Float)});
    REQUIRE(f.replay->Pump() == 1);
    REQUIRE_FALSE(f.arena->Unmap(kBase, f.arena->HostPage()).Ok());
    CHECK_FALSE(f.replay->Finished(producer));
    f.gpu->WillRead({kBase + kTarget, 4});
    CHECK_FALSE(f.replay->Finished(producer));
    REQUIRE(f.arena->Read<u32>(kBase + kTarget) == std::bit_cast<u32>(0.5f));
    REQUIRE_FALSE(f.arena->Unmap(kBase, f.arena->HostPage()).Ok());
    f.Retire(producer);
    REQUIRE(f.arena->Read<u32>(kBase + kTarget) == std::bit_cast<u32>(0.5f));
    REQUIRE(f.arena->Unmap(kBase, f.arena->HostPage()).Ok());
    CHECK_FALSE(f.gpu->Resolve(kPool, kTarget, 4));
}

TEST_CASE("A stale neutral view cannot overwrite a newer CPU store") {
    Fixture f;
    const auto stale = f.Image(Format::D32Float);
    REQUIRE(f.gpu->WillWrite({kBase + kTarget, 4}));
    REQUIRE(f.arena->Write<u32>(kBase + kTarget, 17));
    const Submission sent{kProducer, SubmissionId{1}};
    f.gpu->Clear({.submission = sent, .depth = stale.value}, {ClearDepthStencil{0.25f, {}}});
    f.gpu->Submit(sent);
    REQUIRE_FALSE(f.gpu->NextCompletion());
    REQUIRE(f.arena->Read<u32>(kBase + kTarget) == 17);
}

TEST_CASE("An unissued source cannot be presented") {
    Fixture f;
    f.gpu->Resize({kWidth, kHeight});
    const auto image = f.Image(Format::Rgba8Unorm);
    f.gpu->Present({{kProducer, SubmissionId{1}}, DisplayId{1}, image.value, {0, 0, kWidth, kHeight}});
    CHECK(f.gpu->Failure());
    CHECK_FALSE(f.gpu->LastPresent());
}

struct PresentProbe {
    explicit PresentProbe(vk::Device& device)
        : api(const_cast<VolkDeviceTable&>(device.Api())), original(api) {
        g_active = this;
        api.vkCreateSwapchainKHR = Create;
        api.vkQueuePresentKHR = Present;
        api.vkCmdBlitImage = Blit;
    }
    ~PresentProbe() {
        api = original;
        g_active = nullptr;
    }

    static VkResult Create(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                           const VkAllocationCallbacks* alloc, VkSwapchainKHR* swapchain) {
        g_active->modes.push_back(info->presentMode);
        return g_active->original.vkCreateSwapchainKHR(device, info, alloc, swapchain);
    }
    static VkResult Present(VkQueue queue, const VkPresentInfoKHR* info) {
        auto& probe = *g_active;
        const auto result = probe.original.vkQueuePresentKHR(queue, info);
        return ++probe.presents == probe.out_of_date && result == VK_SUCCESS ? VK_ERROR_OUT_OF_DATE_KHR
                                                                             : result;
    }
    static void Blit(VkCommandBuffer commands, VkImage src, VkImageLayout src_layout, VkImage dst,
                     VkImageLayout dst_layout, u32 count, const VkImageBlit* regions, VkFilter filter) {
        for (u32 i = 0; i < count; ++i) {
            const auto& [a, b] = regions[i].srcOffsets;
            g_active->blits.emplace_back(src, a.x, a.y, b.x, b.y);
        }
        g_active->original.vkCmdBlitImage(commands, src, src_layout, dst, dst_layout, count, regions, filter);
    }

    static inline PresentProbe* g_active;
    VolkDeviceTable& api;
    VolkDeviceTable original;
    u32 presents{}, out_of_date{};
    std::vector<VkPresentModeKHR> modes;
    std::vector<std::tuple<VkImage, i32, i32, i32, i32>> blits;
};

TEST_CASE("Interval two needs both cropped FIFO presents before reporting success") {
    Fixture f;
    PresentProbe probe{*f.device};
    const Submission sent{kProducer, SubmissionId{1}};
    f.gpu->Submit(sent);
    REQUIRE(f.gpu->NextCompletion().value().has_value());
    f.gpu->Resize({kWidth, kHeight});
    const auto image = f.Image(Format::Rgba8Unorm);
    const PresentCall call{sent, DisplayId{1}, image.value, {3, 2, 10, 6}, ColorSpace::Srgb, 2};
    SECTION("One upload supplies two identical source blits") {
        f.gpu->Present(call);
        REQUIRE_FALSE(f.gpu->Failure());
        CHECK(f.gpu->LastPresent() == vk::Presentation::Presented);
        CHECK(probe.modes == std::vector{VK_PRESENT_MODE_FIFO_KHR});
        CHECK(probe.presents == 2);
        REQUIRE(probe.blits.size() == 2);
        CHECK(probe.blits[0] == probe.blits[1]);
        const auto& [source, x, y, right, bottom] = probe.blits[0];
        CHECK(source != VK_NULL_HANDLE);
        CHECK(std::array{x, y, right, bottom} == std::array{3, 2, 13, 8});
    }
    SECTION("A simulated out-of-date result stops the pair and forces recreation") {
        SECTION("First present") {
            probe.out_of_date = 1;
        }
        SECTION("Second present") {
            probe.out_of_date = 2;
        }
        f.gpu->Present(call);
        REQUIRE_FALSE(f.gpu->Failure());
        CHECK(f.gpu->LastPresent() == vk::Presentation::Retry);
        CHECK(probe.presents == probe.out_of_date);
        f.gpu->Present(call);
        REQUIRE_FALSE(f.gpu->Failure());
        CHECK(f.gpu->LastPresent() == vk::Presentation::Presented);
        CHECK(probe.presents == probe.out_of_date + 2);
        CHECK(probe.modes == std::vector{VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_FIFO_KHR});
    }
}

constexpr u64 kSchedule = 0x001fbc00fde007ef;
constexpr u64 kExit = 0xe30000000007000f;

constexpr u64 Mov(u32 reg, f32 value) {
    return 0x010000000007f000 | u64{std::bit_cast<u32>(value)} << 20 | reg;
}

constexpr u64 Position(u32 component, u32 reg) {
    return 0xeff07f800007ff00 | u64{0x70 + 4 * component} << 20 | reg;
}

const shader::Translated& Specialize(Renderer& renderer, shader::ShaderCache& cache, shader::Stage stage,
                                     std::span<const u64> code, std::span<const u32> header = {}) {
    const auto caps = renderer.ShaderCaps(stage);
    REQUIRE(caps);
    const auto key = cache.Intern(shader::GuestIsa::Maxwell, stage, std::as_bytes(code), header);
    const auto module = cache.Specialize(key, {}, *caps);
    if (!module) {
        FAIL(module.error().instruction << " at " << module.error().offset << ": " << module.error().reason);
    }
    return (*module)->Module();
}

bool Red(u32 x, u32 y) {
    return x >= 2 && (2 * x + 1) * kHeight + (2 * y + 1) * kWidth < 2 * kWidth * kHeight;
}

bool OnScreen(Fixture& f) {
    const auto cookie =
        xcb_get_image(f.display.get(), XCB_IMAGE_FORMAT_Z_PIXMAP, f.root, 0, 0, kWidth, kHeight, 0xffffff);
    std::unique_ptr<xcb_get_image_reply_t, decltype(&std::free)> image{
        xcb_get_image_reply(f.display.get(), cookie, nullptr), std::free};
    REQUIRE(image);
    REQUIRE(xcb_get_image_data_length(image.get()) == static_cast<int>(4 * kWidth * kHeight));
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            u32 pixel{};
            std::memcpy(&pixel, xcb_get_image_data(image.get()) + 4 * (y * kWidth + x), 4);
            if ((pixel & 0xffffff) != (Red(x, y) ? 0xff0000u : 0xffu)) {
                return false;
            }
        }
    }
    return true;
}

TEST_CASE("The renderer exposes the enabled capabilities of each importable stage") {
    Fixture f;
    const Renderer& renderer = *f.gpu;
    const auto& device = f.gpu->Caps();
    using enum shader::Stage;
    CHECK(renderer.ShaderCaps(Vertex) == device.ShaderCaps(VK_SHADER_STAGE_VERTEX_BIT));
    CHECK(renderer.ShaderCaps(Fragment) == device.ShaderCaps(VK_SHADER_STAGE_FRAGMENT_BIT));
    CHECK(renderer.ShaderCaps(Compute) == device.ShaderCaps(VK_SHADER_STAGE_COMPUTE_BIT));
    for (const auto stage : {TessControl, TessEvaluation, Geometry, Task, Mesh}) {
        CHECK_FALSE(renderer.ShaderCaps(stage));
    }
}

TEST_CASE("Refused graphics registrations leave the program key available for retry") {
    Fixture f;
    Renderer& renderer = *f.gpu;
    shader::ShaderCache cache;
    constexpr std::array<u32, 20> vertex_header{0x481};
    std::array<u32, 20> fragment_header{0x1481};
    fragment_header[18] = 15;
    constexpr std::array code{kSchedule, Mov(1, 1), kExit};
    constexpr std::array uniform{kSchedule, u64{0x4c98078800170001}, kExit};
    using enum shader::Stage;
    const auto& vs = Specialize(renderer, cache, Vertex, code, vertex_header);
    const auto& fs = Specialize(renderer, cache, Fragment, code, fragment_header);
    const auto& vs_uniform = Specialize(renderer, cache, Vertex, uniform, vertex_header);
    const auto& fs_uniform = Specialize(renderer, cache, Fragment, uniform, fragment_header);
    REQUIRE_FALSE(vs_uniform.resources.empty());
    REQUIRE_FALSE(fs_uniform.resources.empty());
    constexpr std::array hashes{ShaderHash{7}, ShaderHash{8}};
    const Program program{ProgramKey{5}, hashes};
    CHECK_FALSE(renderer.RegisterGraphics(program, vs_uniform, fs, 128));
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, fs_uniform, 128));
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, fs, 3));
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, fs, 132));
    CHECK_FALSE(renderer.RegisterGraphics(program, {}, fs, 128));
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, vs, 128));
    REQUIRE(renderer.RegisterGraphics(program, vs, fs, 128));
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, fs, 128));
    const auto& cs = Specialize(renderer, cache, Compute, code);
    CHECK_FALSE(f.gpu->RegisterCompute(program, cs, 0));
    CHECK_FALSE(f.gpu->Failure());
}

TEST_CASE("A Maxwell compute dispatch retires on the same queue as graphics") {
    Fixture f;
    shader::ShaderCache cache;
    constexpr std::array code{kSchedule, Mov(0, 1), kExit};
    const auto& cs = Specialize(*f.gpu, cache, shader::Stage::Compute, code);
    constexpr std::array hashes{ShaderHash{8}};
    const Program compute{ProgramKey{4}, hashes};
    REQUIRE(f.gpu->RegisterCompute(compute, cs, 0));
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferDispatchCompute", {{kCb, 1, 2, 3}});
    const auto sent = f.Send({.compute = nvn::Pipeline{compute}});
    REQUIRE(f.replay->Pump() == 1);
    f.Retire(sent);
}

void RegisterTriangle(Renderer& renderer, Program program, u32 push_bytes, f32 z = -1, f32 green = 0) {
    shader::ShaderCache cache;
    constexpr std::array<u32, 20> vertex_header{0x481};
    std::array<u32, 20> fragment_header{0x1481};
    fragment_header[18] = 15;
    const std::array<u64, 18> vertex{kSchedule,          0xefd87f802fc7ff00, 0x3848000001f70001,
                                     0x0400000000270002, kSchedule,          0x3848000001e70202,
                                     0x044bf80000070101, 0x044bf80000070202, kSchedule,
                                     Mov(3, z),          Mov(4, 1),          Position(0, 1),
                                     kSchedule,          Position(1, 2),     Position(2, 3),
                                     Position(3, 4),     kSchedule,          kExit};
    const std::array fragment{kSchedule, Mov(0, 1 - green), Mov(1, green), Mov(2, 0),
                              kSchedule, Mov(3, 1),         kExit};
    const auto& vs = Specialize(renderer, cache, shader::Stage::Vertex, vertex, vertex_header);
    const auto& fs = Specialize(renderer, cache, shader::Stage::Fragment, fragment, fragment_header);
    REQUIRE(renderer.RegisterGraphics(program, vs, fs, push_bytes));
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, fs, 128));
}

TEST_CASE("A recorded Maxwell draw preserves its push values through replay, readback and present") {
    const auto push_bytes = GENERATE(64u, 128u);
    CAPTURE(push_bytes);
    Fixture f;
    constexpr std::array hashes{ShaderHash{1}, ShaderHash{2}};
    const Program graphics{ProgramKey{3}, hashes};
    std::array<f32, 32> push{0, 1};
    push[12] = 1;
    auto registered_hashes = hashes;
    RegisterTriangle(*f.gpu, {graphics.key, registered_hashes}, push_bytes);
    registered_hashes.fill(ShaderHash{});
    const auto pinned = f.Image(Format::Rgba8Unorm);
    const nvn::Pinned<ColorTarget> color{{pinned.value}, pinned.owner};
    const Viewport viewport{0, 0, kWidth, kHeight, 0, 1, Rect{2, 0, kWidth - 2, kHeight}};
    const std::array<std::byte, 132> oversized{};
    for (const auto size : {3u, 32u, 132u}) {
        const nvn::Pipeline invalid{graphics, {}, std::span{oversized}.first(size), size == 32 ? 64u : size};
        CHECK_FALSE(f.replay->Submit(kProducer, f.recorder, {}, {.graphics = invalid}));
    }
    CHECK_FALSE(
        f.replay->Submit(kProducer, f.recorder, {}, {.color = nvn::Pinned<ColorTarget>{color.value, {}}}));
    REQUIRE(f.gpu->WillWrite({kBase + kTarget, kHeight * kPitch}));
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            REQUIRE(f.arena->Write<u32>(kBase + kTarget + y * kPitch + x * 4, 0xffff0000));
        }
    }
    Submission sent{};
    for (const bool adjust_depth : {false, true}) {
        f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
        f.Invoke("nvnCommandBufferDrawArrays", {{kCb, 4, 0, 3}});
        push[1] = adjust_depth ? 1 : 0;
        sent = f.Send(
            {.graphics =
                 nvn::Pipeline{graphics, {}, std::as_bytes(std::span{push}).first(push_bytes), push_bytes},
             .color = color,
             .viewport = viewport});
        push[1] = adjust_depth ? 0 : 1;
        CHECK(f.replay->Pump() == 1);
        f.Retire(sent);
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                CAPTURE(x, y, adjust_depth);
                const auto pixel = f.arena->Read<u32>(kBase + kTarget + y * kPitch + x * 4);
                REQUIRE(pixel == (adjust_depth && Red(x, y) ? 0xff0000ffu : 0xffff0000u));
            }
        }
    }
    CHECK(f.writes.size() == 2);
    f.gpu->Resize({kWidth, kHeight});
    const auto image = f.Image(Format::Rgba8Unorm);
    f.gpu->Present({sent, DisplayId{1}, image.value, {0, 0, kWidth, kHeight}});
    REQUIRE_FALSE(f.gpu->Failure());
    REQUIRE(f.gpu->LastPresent() == vk::Presentation::Presented);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!OnScreen(f)) {
        REQUIRE(std::chrono::steady_clock::now() < end);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

TEST_CASE("D32F writes occlude a later triangle across Vulkan submissions") {
    constexpr u64 depth_offset = kTarget + kHeight * kPitch;
    Fixture f{[&](u64 address, u64 view) -> std::expected<nvn::Pinned<ImageView>, nvn::Error> {
        REQUIRE_FALSE(view);
        if (address == kTarget) {
            return f.Image(Format::Rgba8Unorm);
        }
        REQUIRE(address == depth_offset);
        return f.Image(Format::D32Float, depth_offset);
    }};
    std::array<f32, 16> push{};
    push[12] = 1;
    const Program near{ProgramKey{1}, {}}, far{ProgramKey{2}, {}};
    RegisterTriangle(*f.gpu, near, sizeof(push), 0.25f);
    RegisterTriangle(*f.gpu, far, sizeof(push), 0.75f, 1);
    for (bool write : {true, false}) {
        CAPTURE(write);
        f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
        REQUIRE(f.memory.Write(kData, kTarget));
        f.Invoke("nvnCommandBufferSetRenderTargets", {{kCb, 1, kData, 0, depth_offset}});
        f.Invoke("nvnCommandBufferSetViewport", {{kCb, 0, 0, kWidth, kHeight}});
        f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 1}, {1.f}});
        const auto clear = f.Send({});
        REQUIRE(f.replay->Pump() == 1);
        f.Retire(clear);
        const auto draw = [&](Program shader, bool enable, u32 left) {
            f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
            constexpr u64 kDepthTestLess = 0x88888c409;
            REQUIRE(f.memory.Write(kData, kDepthTestLess | (enable ? 2u : 0u)));
            f.Invoke("nvnCommandBufferBindDepthStencilState", {{kCb, kData}});
            f.Invoke("nvnCommandBufferSetScissor", {{kCb, left, 0, kWidth - left, kHeight}});
            f.Invoke("nvnCommandBufferDrawArrays", {{kCb, 4, 0, 3}});
            const auto sent =
                f.Send({.graphics = nvn::Pipeline{shader, {}, std::as_bytes(std::span{push}), sizeof(push)}});
            REQUIRE(f.replay->Pump() == 1);
            f.Retire(sent);
        };
        const auto depth = f.Image(Format::D32Float, depth_offset).value.storage;
        draw(near, write, 2);
        CHECK((f.Generation(depth) != depth.generation) == write);
        draw(far, true, 0);
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kPitch / 4; ++x) {
                CAPTURE(x, y);
                const auto offset = y * kPitch + x * 4;
                const bool inside = (2 * x + 1) * kHeight + (2 * y + 1) * kWidth < 2 * kWidth * kHeight;
                const bool red = write && Red(x, y);
                const auto rgba = red ? 0xff0000ffu : inside ? 0xff00ff00u : 0u;
                const auto z = red ? 0.25f : inside ? 0.75f : x < kWidth ? 1.f : 0.f;
                REQUIRE(f.arena->Read<u32>(kBase + kTarget + offset) == rgba);
                REQUIRE(f.arena->Read<f32>(kBase + depth_offset + offset) == z);
            }
        }
    }
}

} // namespace
} // namespace lichii::gpu
