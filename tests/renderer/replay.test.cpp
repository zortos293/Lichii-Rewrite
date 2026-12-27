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
#include <limits>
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

TEST_CASE("A narrow GPU clock counts short wraps but refuses ambiguous timestamp intervals") {
    using namespace std::chrono_literals;
    constexpr vk::TimestampClock::Time start{};
    constexpr u64 wrap = u64{1} << 36;
    vk::TimestampClock clock{36, 1.f};
    REQUIRE(clock.Read(wrap - 5, start, start + 1ns) == 0);
    CHECK(clock.Read(3, start + 7ns, start + 9ns) == 8);
    CHECK_FALSE(clock.Read(70'000'000'003 - wrap, start + 70s, start + 70s + 1ns));
    CHECK_FALSE(clock.Read(70'000'000'004 - wrap, start + 70s + 1ns, start + 70s + 2ns));
    vk::TimestampClock slow{36, 2.f};
    REQUIRE(slow.Read(0, start, start + 3ns) == 0);
    CHECK(slow.Read(35'000'000'000, start + 70s, start + 70s + 1ns) == 70'000'000'000);
}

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

TEST_CASE("Partial stencil clears cannot overwrite packed depth or unmasked bits") {
    Fixture f;
    REQUIRE(f.arena->Write<u32>(kBase + kTarget, 0x123456ab));
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 1, 0xff, 0x30}, {1.f}});
    const auto sent = f.Send({.depth = f.Image(Format::D24UnormS8Uint)});
    REQUIRE(f.replay->Pump() == 1);
    CHECK_FALSE(f.gpu->NextCompletion());
    CHECK_FALSE(f.replay->Finished(sent));
    REQUIRE(f.gpu->Failure());
    CHECK(f.gpu->Failure()->result == VK_ERROR_FEATURE_NOT_PRESENT);
    CHECK(f.arena->Read<u32>(kBase + kTarget) == 0x123456ab);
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

TEST_CASE("CPU framebuffer presentation crops the padded block grid without issuing a guest submission") {
    Fixture f;
    PresentProbe probe{*f.device};
    f.gpu->Resize({kWidth, kHeight});
    constexpr Extent storage{32, 128};
    constexpr Rect crop{0, 0, kWidth, kHeight};
    std::array<std::byte, storage.width * storage.height * 4> bytes{};
    const auto plan =
        vk::ImageTransfer::Plan({{{}, 0, bytes.size(), 0}, Format::Rgba8Unorm, storage, BlockLinear{4, 0}});
    REQUIRE(plan);
    std::array<u32, storage.width * storage.height> colors{};
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            colors[y * storage.width + x] = Red(x, y) ? 0xff0000ffu : 0xffff0000u;
        }
    }
    REQUIRE(plan->Download(std::as_bytes(std::span{colors}), bytes));
    f.gpu->PresentFramebuffer(bytes, storage, 4, crop);
    REQUIRE_FALSE(f.gpu->Failure());
    REQUIRE(f.gpu->LastPresent() == vk::Presentation::Presented);
    REQUIRE_FALSE(f.gpu->NextCompletion().value());
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!OnScreen(f)) {
        REQUIRE(std::chrono::steady_clock::now() < end);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    SECTION("Truncated upload never reaches the swapchain") {
        f.gpu->PresentFramebuffer(std::span{bytes}.first(bytes.size() - 1), storage, 4, crop);
        REQUIRE(f.gpu->Failure());
        CHECK_FALSE(f.gpu->LastPresent());
        CHECK(probe.presents == 1);
    }
    SECTION("Rejected present is not reported as the previous success") {
        probe.out_of_date = 2;
        f.gpu->PresentFramebuffer(bytes, storage, 4, crop);
        REQUIRE_FALSE(f.gpu->Failure());
        CHECK(f.gpu->LastPresent() == vk::Presentation::Retry);
        CHECK(probe.presents == 2);
    }
}

TEST_CASE("The renderer exposes the enabled capabilities of each importable stage") {
    Fixture f;
    const Renderer& renderer = *f.gpu;
    const auto& device = f.gpu->Caps();
    using enum shader::Stage;
    CHECK(renderer.ShaderCaps(Vertex) == device.ShaderCaps(VK_SHADER_STAGE_VERTEX_BIT));
    CHECK(renderer.ShaderCaps(Fragment) == device.ShaderCaps(VK_SHADER_STAGE_FRAGMENT_BIT));
    CHECK(renderer.ShaderCaps(Compute) == device.ShaderCaps(VK_SHADER_STAGE_COMPUTE_BIT));
    REQUIRE(device.features.tessellationShader);
    CHECK(renderer.ShaderCaps(TessEvaluation) ==
          device.ShaderCaps(VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT));
    for (const auto stage : {TessControl, Geometry, Task, Mesh}) {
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
    const auto storage = [&](shader::Stage stage, std::span<const u32> header) {
        auto caps = *renderer.ShaderCaps(stage);
        caps.uniform_buffers = 2;
        const auto result = shader::Translate(
            {shader::GuestIsa::Maxwell, stage, std::as_bytes(std::span{uniform}), header, {}, caps});
        REQUIRE(result);
        REQUIRE(std::get<shader::UniformBuffer>(result->resources.at(0).source).storage_descriptor);
        return *result;
    };
    CHECK_FALSE(renderer.RegisterGraphics(program, storage(Vertex, vertex_header), fs, 128));
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, storage(Fragment, fragment_header), 128));
    REQUIRE(renderer.RegisterGraphics({ProgramKey{6}, hashes}, vs_uniform, fs, 128));
    REQUIRE(renderer.RegisterGraphics({ProgramKey{7}, hashes}, vs, fs_uniform, 128));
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

TEST_CASE("D24S8 clears and stencil-only draws preserve the other aspect and row padding") {
    constexpr u64 depth_offset = kTarget + kHeight * kPitch;
    Fixture f{[&](u64 address, u64) -> std::expected<nvn::Pinned<ImageView>, nvn::Error> {
        return address == kTarget ? f.Image(Format::Rgba8Unorm)
                                  : f.Image(Format::D24UnormS8Uint, depth_offset);
    }};
    std::array<f32, 16> push{};
    push[12] = 1;
    const Program program{ProgramKey{1}, {}};
    RegisterTriangle(*f.gpu, program, sizeof(push), 0.5f);
    const auto submit = [&] {
        const auto sent =
            f.Send({.graphics = nvn::Pipeline{program, {}, std::as_bytes(std::span{push}), sizeof(push)}});
        REQUIRE(f.replay->Pump() == 1);
        f.Retire(sent);
    };
    const auto check = [&](u32 depth, u32 outside, u32 inside) {
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kPitch / 4; ++x) {
                CAPTURE(x, y, depth);
                const auto stencil = Red(x, y) ? inside : outside;
                const auto word = x < kWidth ? (depth << 8) | stencil : 0u;
                REQUIRE(f.arena->Read<u32>(kBase + depth_offset + y * kPitch + x * 4) == word);
            }
        }
    };
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    REQUIRE(f.memory.Write(kData, kTarget));
    f.Invoke("nvnCommandBufferSetRenderTargets", {{kCb, 1, kData, 0, depth_offset}});
    f.Invoke("nvnCommandBufferSetViewport", {{kCb, 0, 0, kWidth, kHeight}});
    f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 1, 0x0f, 0xff}, {1.f}});
    submit();
    check(0xffffff, 0x0f, 0x0f);

    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    constexpr u64 kReplace = 0x88888c44c | (2ull << 23) | (2ull << 35);
    REQUIRE(f.memory.Write(kData, kReplace));
    f.Invoke("nvnCommandBufferSetStencilMask", {{kCb, 3, 0x30}});
    f.Invoke("nvnCommandBufferSetStencilRef", {{kCb, 3, 0xff}});
    f.Invoke("nvnCommandBufferBindDepthStencilState", {{kCb, kData}});
    f.Invoke("nvnCommandBufferSetScissor", {{kCb, 2, 0, kWidth - 2, kHeight}});
    f.Invoke("nvnCommandBufferDrawArrays", {{kCb, 4, 0, 3}});
    submit();
    check(0xffffff, 0x0f, 0x3f);

    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferSetScissor", {{kCb, 0, 0, kWidth, kHeight}});
    f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 1}, {0.5f}});
    submit();
    check(0x800000, 0x0f, 0x3f);
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 0, 0x2d, 0xff}});
    submit();
    check(0x800000, 0x2d, 0x2d);
}

TEST_CASE("D24S8 sample zero and polygon offset units control stored depth across rebinds") {
    Fixture f;
    constexpr u64 depth_offset = kTarget + kHeight * kPitch;
    const Program program{ProgramKey{1}, {}};
    std::array<f32, 16> push{};
    push[12] = 1;
    RegisterTriangle(*f.gpu, program, sizeof(push), .5f);
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferSetViewport", {{kCb, 0, 0, kWidth, kHeight}});
    f.Invoke("nvnCommandBufferClearDepthStencil", {{kCb, 1, 0x71, 0xff}, {0.f}});
    REQUIRE(f.memory.Write(kData, u64{0x88888c40a}));
    f.Invoke("nvnCommandBufferBindDepthStencilState", {{kCb, kData}});
    f.Invoke("nvnCommandBufferSetPolygonOffsetClamp", {{kCb}, {0, 0x1p21f, 0}});
    f.Invoke("nvnCommandBufferSetScissor", {{kCb, 2, 0, kWidth - 2, kHeight}});
    const auto draw = [&](u32 polygon, u32 expected) {
        REQUIRE(f.memory.Write(kData, polygon));
        f.Invoke("nvnCommandBufferBindPolygonState", {{kCb, kData}});
        f.Invoke("nvnCommandBufferDrawArrays", {{kCb, 4, 0, 3}});
        const auto color = f.Image(Format::Rgba8Unorm);
        const auto sent =
            f.Send({.graphics = nvn::Pipeline{program, {}, std::as_bytes(std::span{push}), sizeof(push)},
                    .depth = f.Image(Format::D24UnormS8Uint, depth_offset),
                    .color = nvn::Pinned<ColorTarget>{{color.value}, color.owner}});
        REQUIRE(f.replay->Pump() == 1);
        f.Retire(sent);
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                CAPTURE(x, y, polygon, expected);
                const auto word = (Red(x, y) ? expected << 8 : 0u) | 0x71;
                REQUIRE(f.arena->Read<u32>(kBase + depth_offset + y * kPitch + x * 4) == word);
            }
        }
    };
    f.Invoke("nvnCommandBufferSetSampleMask", {{kCb, 0xfffe}});
    draw(0x94, 0);
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferSetSampleMask", {{kCb, 1}});
    draw(0x34, 0x800000);
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    draw(0x94, 0xc00000);
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferSetPolygonOffsetClamp", {{kCb}, {0, 0x1p22f, .05f}});
    draw(0x94, 0x8ccccc);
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

TEST_CASE("Depth bounds use stored D32F after earlier writes and count only passing samples") {
    constexpr u64 depth_offset = kTarget + kHeight * kPitch;
    Fixture f;
    constexpr std::array initial{0.f, 0.25f, 0.75f, 1.f};
    REQUIRE(f.gpu->WillWrite({kBase + depth_offset, kHeight * kPitch}));
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            REQUIRE(f.arena->Write(kBase + depth_offset + y * kPitch + x * 4, initial[x % 4]));
        }
    }
    std::array<f32, 16> push{};
    push[12] = 1;
    const Program program{ProgramKey{1}, {}};
    RegisterTriangle(*f.gpu, program, sizeof(push), 0.125f);
    const auto color = f.Image(Format::Rgba8Unorm);
    const auto depth = f.Image(Format::D32Float, depth_offset);
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferSetViewport", {{kCb, 0, 0, kWidth, kHeight}});
    f.Invoke("nvnCommandBufferSetScissor", {{kCb, 4, 0, 1, kHeight}});
    f.Invoke("nvnCommandBufferSetDepthRange", {{kCb}, {0.5f, 0.5f}});
    REQUIRE(f.memory.Write(kData, u64{0x88888c40a}));
    f.Invoke("nvnCommandBufferBindDepthStencilState", {{kCb, kData}});
    f.Invoke("nvnCommandBufferDrawArrays", {{kCb, 4, 0, 3}});
    f.Invoke("nvnCommandBufferSetScissor", {{kCb, 2, 0, kWidth - 2, kHeight}});
    f.Invoke("nvnCommandBufferSetDepthBounds", {{kCb, 1}, {0.25f, 0.75f}});
    REQUIRE(f.memory.Write(kData, u64{0x88888c409}));
    f.Invoke("nvnCommandBufferBindDepthStencilState", {{kCb, kData}});
    REQUIRE(f.memory.Write(kData, std::array{0.f, 1.f}));
    f.Invoke("nvnCommandBufferSetDepthRanges", {{kCb, 0, 1, kData}});
    f.Invoke("nvnCommandBufferDrawArrays", {{kCb, 4, 0, 3}});
    f.Invoke("nvnCommandBufferSetDepthBounds", {{kCb, 0}, {0.5f, 1.f}});
    f.Invoke("nvnCommandBufferSetScissor", {{kCb, 3, 0, 1, kHeight}});
    f.Invoke("nvnCommandBufferDrawArrays", {{kCb, 4, 0, 3}});
    const auto sent =
        f.Send({.graphics = nvn::Pipeline{program, {}, std::as_bytes(std::span{push}), sizeof(push)},
                .depth = depth,
                .color = nvn::Pinned<ColorTarget>{{color.value}, color.owner}});
    REQUIRE(f.replay->Pump() == 1);
    f.Retire(sent);
    u64 samples{};
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kPitch / 4; ++x) {
            CAPTURE(x, y);
            const auto offset = y * kPitch + x * 4;
            const bool written = x == 4 && Red(x, y);
            const auto stored = written ? 0.5f : x < kWidth ? initial[x % 4] : 0.f;
            const bool bounded = Red(x, y) && stored >= 0.25f && stored <= 0.75f;
            const bool unbounded = x == 3 && Red(x, y);
            samples += u64{written} + u64{bounded} + u64{unbounded};
            REQUIRE(f.arena->Read<u32>(kBase + kTarget + offset) ==
                    ((bounded || unbounded) ? 0xff0000ffu : 0u));
            REQUIRE(f.arena->Read<f32>(kBase + depth_offset + offset) == stored);
        }
    }
    CHECK(f.gpu->SamplesPassed(kProducer) == samples);
    CHECK(std::ranges::count(f.writes, depth_offset, &BufferRange::offset) == 1);
}

TEST_CASE("Packed depth bounds fail submission without poisoning the next D24S8 draw") {
    Fixture f;
    const Program program{ProgramKey{1}, {}};
    std::array<f32, 16> push{};
    push[12] = 1;
    RegisterTriangle(*f.gpu, program, sizeof(push), 0.5f);
    const auto color = f.Image(Format::Rgba8Unorm);
    const nvn::Inputs inputs{.graphics =
                                 nvn::Pipeline{program, {}, std::as_bytes(std::span{push}), sizeof(push)},
                             .depth = f.Image(Format::D24UnormS8Uint, kTarget + kHeight * kPitch),
                             .color = nvn::Pinned<ColorTarget>{{color.value}, color.owner},
                             .viewport = Viewport{0, 0, kWidth, kHeight, 0, 1, {}}};
    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferSetDepthBounds", {{kCb, 1}, {0.25f, 0.75f}});
    f.Invoke("nvnCommandBufferDrawArrays", {{kCb, 4, 0, 3}});
    const std::array lists{nvn::Handle{f.Invoke("nvnCommandBufferEndRecording", {{kCb}})}};
    const auto rejected = f.replay->Submit(kProducer, f.recorder, lists, inputs);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error() == nvn::ReplayError::InvalidCommand);
    CHECK(f.replay->Pump() == 0);
    CHECK_FALSE(f.gpu->Failure());

    f.Invoke("nvnCommandBufferBeginRecording", {{kCb}});
    f.Invoke("nvnCommandBufferDrawArrays", {{kCb, 4, 0, 3}});
    const auto sent = f.Send(inputs);
    REQUIRE(f.replay->Pump() == 1);
    f.Retire(sent);
    CHECK(f.arena->Read<u32>(kBase + kTarget) == 0xff0000ffu);
}

TEST_CASE("The depth bounds fallback rejects writes, stencil and multisampling") {
    Fixture f;
    if (f.device->Caps().features.depthBounds) {
        SKIP("native depth bounds");
    }
    const Program program{ProgramKey{1}, {}};
    RegisterTriangle(*f.gpu, program, 0, 0.125f);
    const std::array views{Viewport{0, 0, kWidth, kHeight, 0, 1, {}}};
    const auto color = f.Image(Format::Rgba8Unorm);
    const std::array colors{std::optional{ColorTarget{color.value}}};
    DrawState state{.submission = {},
                    .bindings = {program, {}, {}},
                    .colors = colors,
                    .depth = f.Image(Format::D32Float, kTarget + kHeight * kPitch).value,
                    .viewports = views};
    state.depth_stencil.depth_bounds = std::array{0.f, 1.f};
    SECTION("depth writes") {
        state.depth_stencil.depth_write = true;
    }
    SECTION("stencil") {
        state.depth_stencil.stencil_test = true;
    }
    SECTION("a guest stencil plane cannot store the private bounds mask") {
        state.depth->format = Format::D24UnormS8Uint;
    }
    SECTION("multiple samples") {
        state.depth->samples = 4;
    }
    f.gpu->Draw(state, {Topology::Triangles, Direct{3}});
    REQUIRE(f.gpu->Failure());
    CHECK(f.gpu->Failure()->operation == "depth bounds");
}

constexpr u64 Constant(u32 reg, u64 bank, u64 word) {
    return 0x4c98078000070000 | bank << 34 | word << 20 | reg;
}

shader::CachedShader RegisterTextured(Renderer& renderer, Program program) {
    shader::ShaderCache cache;
    constexpr std::array<u32, 20> vertex_header{0x481};
    std::array<u32, 20> fragment_header{0x1481};
    fragment_header[18] = 15;
    constexpr std::array<u64, 18> vertex{kSchedule,          0xefd87f802fc7ff00, 0x3848000001f70001,
                                         0x0400000000270002, kSchedule,          0x3848000001e70202,
                                         0x044bf80000070101, 0x044bf80000070202, kSchedule,
                                         Constant(3, 3, 0),  Mov(4, 1),          Position(0, 1),
                                         kSchedule,          Position(1, 2),     Position(2, 3),
                                         Position(3, 4),     kSchedule,          kExit};
    constexpr std::array<u64, 7> fragment{
        kSchedule, Constant(4, 3, 4), Constant(5, 2, 0), Constant(6, 2, 10), kSchedule, 0xde800007a0670400,
        kExit};
    const auto& vs = Specialize(renderer, cache, shader::Stage::Vertex, vertex, vertex_header);
    const auto& fs = Specialize(renderer, cache, shader::Stage::Fragment, fragment, fragment_header);
    REQUIRE(vs.resources.size() == 1);
    REQUIRE(fs.resources.size() == 3);
    const auto texture = std::ranges::find(fs.resources, 34, &shader::Resource::binding);
    REQUIRE(texture != fs.resources.end());
    const auto& handle = std::get<shader::Texture>(texture->source).handle;
    REQUIRE(handle.bank == 2);
    REQUIRE(handle.byte_offset == 40);
    const auto integer = shader::Translate({shader::GuestIsa::Maxwell,
                                            shader::Stage::Fragment,
                                            std::as_bytes(std::span{fragment}),
                                            fragment_header,
                                            {.integer_textures = 1},
                                            *renderer.ShaderCaps(shader::Stage::Fragment)});
    REQUIRE(integer);
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, *integer, 128));
    auto unsupported = fs;
    auto& sampled = *std::ranges::find(unsupported.resources, 34, &shader::Resource::binding);
    auto& source = sampled.source;
    std::get<shader::Texture>(source).count = 2;
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, unsupported, 128));
    source = shader::Auxiliary::RootTable;
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, unsupported, 128));
    sampled = vs.resources.front();
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, unsupported, 128));
    REQUIRE(renderer.RegisterGraphics(program, vs, fs, 128));
    CHECK_FALSE(renderer.RegisterGraphics(program, vs, fs, 0));
    return shader::CachedShader{fs};
}

TEST_CASE("Translated graphics descriptors feed uniforms and a filtered image through the draw fence") {
    Fixture f;
    constexpr std::array hashes{ShaderHash{1}, ShaderHash{2}};
    const Program program{ProgramKey{7}, hashes};
    const auto fragment = RegisterTextured(*f.gpu, program);
    constexpr u32 red = 0xff0000fe, blue = 0xfffe0000, white = 0xffffffff, green = 0xff00ff00;
    REQUIRE(f.gpu->WillWrite({kBase, 128}));
    REQUIRE(f.arena->Write<u32>(kBase, red));
    REQUIRE(f.arena->Write<u32>(kBase + 4, blue));
    REQUIRE(f.arena->Write<u32>(kBase + 8, green));
    REQUIRE(f.arena->Write<u32>(kBase + 12, green));
    constexpr std::array<u64, 2> addresses{kGpu + 8, kGpu};
    std::array<f32, 32> push{0, 1};
    push[12] = 1;
    const std::array viewports{Viewport{0, 0, kWidth, kHeight, 0, 1, Rect{2, 0, kWidth - 2, kHeight}}};
    const auto draw = [&](f32 depth, f32 u, SamplerDescription sampler, u32 expected, u32 slot = 1,
                          f32 v = 0.5f) {
        std::array<u32, 12> table{std::bit_cast<u32>(v)};
        table[8] = 1 - slot;
        table[10] = slot;
        const auto selected = fragment.ReadHandle({1, 34}, 0, 0, [&](u32 bank, u32 offset) {
            REQUIRE(bank == 2);
            return table.at(offset / 4);
        });
        REQUIRE(selected == slot);
        REQUIRE(f.gpu->WillWrite({kBase + 20, 48}));
        REQUIRE(f.arena->Write<f32>(kBase + 20, depth));
        REQUIRE(f.arena->Write<f32>(kBase + 36 + 16, u));
        const auto vertex_data = f.Buffer(kGpu + 20, 16);
        const auto coords = f.Buffer(kGpu + 36, 32);
        const auto texture_data = f.Buffer(addresses.at(*selected), 8);
        REQUIRE(vertex_data);
        REQUIRE(coords);
        REQUIRE(texture_data);
        const ImageView image{texture_data->value, Format::Rgba8Unorm, {2, 1}, Linear{8}};
        const auto pinned = f.Image(Format::Rgba8Unorm);
        const std::array colors{std::optional{ColorTarget{pinned.value}}};
        std::array resources{
            Binding{1, 34, 0, SampledImage{image, SamplerId{7}, sampler}}, Binding{1, 3, 0, coords->value},
            Binding{1, 2, 0, std::as_bytes(std::span{table})}, Binding{0, 3, 0, vertex_data->value}};
        DrawState state{.submission = {},
                        .bindings = {program, resources, std::as_bytes(std::span{push})},
                        .colors = colors,
                        .viewports = viewports};
        f.gpu->Draw(state, {Topology::Triangles, Direct{3}});
        table.fill(0);
        resources[0].resource = SamplerId{};
        f.gpu->LandWrites({});
        if (auto failure = f.gpu->Failure()) {
            FAIL(failure->operation << ": " << failure->result);
        }
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                CAPTURE(x, y, depth, u);
                const auto pixel = f.arena->Read<u32>(kBase + kTarget + y * kPitch + x * 4);
                REQUIRE(pixel);
                REQUIRE(*pixel == (Red(x, y) ? expected : 0u));
            }
        }
    };
    for (int i = 0; i < 8; ++i) {
        draw(0, 0.25f, {}, red);
    }
    draw(0, 0.25f, {}, green, 0);
    draw(0, 0.25f, {}, red, 1);
    draw(-4, 0.75f, {}, red);
    draw(0, 0.75f, {}, blue);
    draw(0, 1.25f, {}, red);
    draw(0, 1.25f, {.address_u = SamplerAddress::ClampToEdge}, blue);
    draw(0, 1.25f, {.address_u = SamplerAddress::ClampToBorder, .border_color = {1, 1, 1, 1}}, white);
    draw(0, 0.5f, {.min_filter = SamplerFilter::Linear, .mag_filter = SamplerFilter::Linear}, 0xff7f007f);
    if (f.gpu->Caps().max_custom_border_color_samplers) {
        draw(0, 1.25f, {.address_u = SamplerAddress::ClampToBorder, .border_color = {0, 1, 0, 1}}, green);
    }
    const auto previous = f.gpu->Resolve(kPool, 0, 8);
    REQUIRE(previous);
    REQUIRE(f.gpu->WillWrite({kBase, 4}));
    REQUIRE(f.arena->Write<u32>(kBase, white));
    const auto refreshed = f.gpu->Resolve(kPool, 0, 8);
    REQUIRE(refreshed);
    REQUIRE(refreshed->generation != previous->generation);
    draw(0, 0.25f, {}, white);
    draw(0, 0.75f, {.address_v = SamplerAddress::ClampToBorder, .border_color = {0, 0, 0, 1}}, 0xff000000, 1,
         1.25f);
}

TEST_CASE("An explicit null texture samples transparent black with its own sampler between real images") {
    Fixture f;
    constexpr std::array hashes{ShaderHash{1}, ShaderHash{2}};
    const Program program{ProgramKey{7}, hashes};
    RegisterTextured(*f.gpu, program);
    constexpr u32 red = 0xff0000ff;
    REQUIRE(f.gpu->WillWrite({kBase, 4}));
    REQUIRE(f.arena->Write<u32>(kBase, red));
    const auto texture = f.Buffer(kGpu, 4);
    REQUIRE(texture);
    const ImageView image{texture->value, Format::Rgba8Unorm, {1, 1}, Linear{4}};
    const SamplerDescription linear{.min_filter = SamplerFilter::Linear,
                                    .mag_filter = SamplerFilter::Linear,
                                    .address_u = SamplerAddress::ClampToEdge,
                                    .address_v = SamplerAddress::ClampToEdge,
                                    .address_w = SamplerAddress::ClampToEdge};
    const SampledImage real{image, SamplerId{7}, linear};
    const NullSampledImage empty{linear};
    const std::array viewports{Viewport{0, 0, kWidth, kHeight, 0, 1, Rect{2, 0, kWidth - 2, kHeight}}};
    std::array<f32, 32> push{0, 1};
    push[12] = 1;
    const auto draw = [&](auto sampled, f32 u, u32 expected) {
        const std::array<f32, 4> vertex{};
        const std::array<f32, 8> coords{0, 0, 0, 0, u};
        const std::array<f32, 12> table{0.5f};
        const auto pinned = f.Image(Format::Rgba8Unorm);
        const std::array colors{std::optional{ColorTarget{pinned.value}}};
        std::array bindings{Binding{0, 3, 0, std::as_bytes(std::span{vertex})},
                            Binding{1, 3, 0, std::as_bytes(std::span{coords})},
                            Binding{1, 2, 0, std::as_bytes(std::span{table})}, Binding{1, 34, 0, sampled}};
        const DrawState state{.submission = {},
                              .bindings = {program, bindings, std::as_bytes(std::span{push})},
                              .colors = colors,
                              .viewports = viewports};
        f.gpu->Draw(state, {Topology::Triangles, Direct{3}});
        bindings.back().resource = SamplerId{};
        f.gpu->LandWrites({});
        if (auto failure = f.gpu->Failure()) {
            FAIL(failure->operation << ": " << failure->result);
        }
        for (u32 y = 0; y < kHeight; ++y) {
            for (u32 x = 0; x < kWidth; ++x) {
                CAPTURE(x, y, u, expected);
                const auto pixel = f.arena->Read<u32>(kBase + kTarget + y * kPitch + x * 4);
                REQUIRE(pixel);
                REQUIRE(*pixel == (Red(x, y) ? expected : 0u));
            }
        }
    };
    draw(real, 0.5f, red);
    draw(empty, 0.5f, 0);
    draw(empty, 2, 0);
    auto border = empty;
    border.description.address_u = SamplerAddress::ClampToBorder;
    border.description.border_color = {1, 1, 1, 1};
    draw(border, 2, 0xffffffff);
    draw(empty, 2, 0);
    draw(real, 2, red);
}

TEST_CASE("Invalid descriptors stop the draw without submitting or changing the target") {
    Fixture f;
    constexpr std::array hashes{ShaderHash{3}, ShaderHash{4}};
    const Program program{ProgramKey{8}, hashes};
    RegisterTextured(*f.gpu, program);
    const auto texture = f.Buffer(kGpu, 8);
    REQUIRE(texture);
    const ImageView image{texture->value, Format::Rgba8Unorm, {2, 1}, Linear{8}};
    REQUIRE(f.gpu->WillWrite({kBase + kTarget, 4}));
    REQUIRE(f.arena->Write<u32>(kBase + kTarget, 0x12345678));
    const auto pinned = f.Image(Format::Rgba8Unorm);
    const std::array colors{std::optional{ColorTarget{pinned.value}}};
    const std::array viewports{Viewport{0, 0, kWidth, kHeight, 0, 1, {}}};
    const std::array<std::byte, 128> bytes{};
    std::array bindings{Binding{0, 3, 0, std::span<const std::byte>{bytes}},
                        Binding{1, 3, 0, std::span<const std::byte>{bytes}},
                        Binding{1, 2, 0, std::span<const std::byte>{bytes}},
                        Binding{1, 34, 0, SampledImage{image, SamplerId{4}, SamplerDescription{}}}};
    auto& sampled = std::get<SampledImage>(bindings[3].resource);
    SECTION("missing texture binding") {
        bindings[3].binding = 35;
    }
    SECTION("bare image instead of a combined sampler") {
        bindings[3].resource = image;
    }
    SECTION("null image in a uniform slot") {
        bindings[0].resource = NullSampledImage{};
    }
    SECTION("null image with invalid LOD limits") {
        bindings[3].resource = NullSampledImage{{.lod_min = 2, .lod_max = 1}};
    }
    SECTION("null image with unsupported border") {
        SamplerDescription sampler{.address_u = SamplerAddress::ClampToBorder, .border_color = {0, 1, 0, 1}};
        if (f.gpu->Caps().max_custom_border_color_samplers) {
            sampler.border_color[1] = std::numeric_limits<f32>::infinity();
        }
        bindings[3].resource = NullSampledImage{sampler};
    }
    SECTION("missing sampler state") {
        sampled.description.reset();
    }
    SECTION("non-finite sampler LOD") {
        sampled.description->lod_min = std::numeric_limits<f32>::quiet_NaN();
    }
    SECTION("unrepresentable custom border") {
        sampled.description->address_u = SamplerAddress::ClampToBorder;
        sampled.description->border_color = {0, 1, 0, 1};
        if (f.gpu->Caps().max_custom_border_color_samplers) {
            sampled.description->border_color[1] = std::numeric_limits<f32>::infinity();
        }
    }
    SECTION("array element") {
        bindings[3].element = 1;
    }
    SECTION("duplicate location") {
        bindings[0] = bindings[1];
    }
    SECTION("short mapped uniform") {
        bindings[1].resource = texture->value;
    }
    SECTION("wrong descriptor kind") {
        bindings[0].resource = sampled;
    }
    SECTION("unsupported image format") {
        sampled.image.format = Format::Rgba8Uint;
    }
    SECTION("stale image") {
        REQUIRE(f.gpu->WillWrite({kBase, 4}));
    }
    const DrawState state{
        .submission = {}, .bindings = {program, bindings, bytes}, .colors = colors, .viewports = viewports};
    f.gpu->Draw(state, {Topology::Triangles, Direct{3}});
    REQUIRE(f.gpu->Failure());
    CHECK(f.arena->Read<u32>(kBase + kTarget) == 0x12345678);
}

} // namespace
} // namespace lichii::gpu
