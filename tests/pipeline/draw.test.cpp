#include "gpu/shader/snx/cache.hpp"
#include "gpu/vk/device/check.hpp"
#include "gpu/vk/pipeline/pipeline.hpp"

#include <catch2/catch_test_macros.hpp>
#include <xcb/xcb.h>

#include <chrono>
#include <cstring>
#include <future>
#include <iostream>
#include <thread>

#include "kBlue.inc"
#include "kRed.inc"
#include "kVertex.inc"

namespace lichii::gpu::vk {
namespace {

using namespace std::chrono_literals;

class Target {
public:
    explicit Target(const Device& device);
    Target(const Target&) = delete;
    Target& operator=(const Target&) = delete;
    ~Target();

    void Begin();
    void Draw(VkPipeline pipeline, VkPipelineLayout layout, u32 stripe, u32 green);
    std::vector<u32> Read();

    static constexpr u32 kWidth = 16, kHeight = 8;

private:
    VkDeviceMemory Allocate(VkMemoryRequirements requirements, VkMemoryPropertyFlags properties);
    const Device& gpu;
    const VolkDeviceTable& api;
    VkDevice device;
    VkCommandPool pool{};
    VkCommandBuffer commands{};
    VkImage image{};
    VkImageView view{};
    VkBuffer buffer{};
    VkDeviceMemory pixels{}, readback{};
};

constexpr VkExtent3D kExtent{Target::kWidth, Target::kHeight, 1};
constexpr VkImageSubresourceRange kColor{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
constexpr auto kBytes = Target::kWidth * Target::kHeight * sizeof(u32);

VkDeviceMemory Target::Allocate(VkMemoryRequirements requirements, VkMemoryPropertyFlags properties) {
    VkPhysicalDeviceMemoryProperties memory{};
    gpu.Loader().vkGetPhysicalDeviceMemoryProperties(gpu.Physical(), &memory);
    for (u32 i = 0; i < memory.memoryTypeCount; ++i) {
        if ((requirements.memoryTypeBits & (1u << i)) &&
            (memory.memoryTypes[i].propertyFlags & properties) == properties) {
            VkMemoryAllocateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            info.memoryTypeIndex = i;
            info.allocationSize = requirements.size;
            return CreateHandle<VkDeviceMemory>("target memory", api.vkAllocateMemory, device, &info,
                                                nullptr);
        }
    }
    throw Error{"target memory", VK_ERROR_FEATURE_NOT_PRESENT};
}

Target::Target(const Device& owner) : gpu(owner), api(owner.Api()), device(owner.Handle()) {
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = kExtent;
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    image = CreateHandle<VkImage>("target", api.vkCreateImage, device, &info, nullptr);
    VkMemoryRequirements requirements{};
    api.vkGetImageMemoryRequirements(device, image, &requirements);
    pixels = Allocate(requirements, 0);
    Check(api.vkBindImageMemory(device, image, pixels, 0), "bind target");
    VkImageViewCreateInfo attachment{};
    attachment.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    attachment.image = image;
    attachment.viewType = VK_IMAGE_VIEW_TYPE_2D;
    attachment.format = info.format;
    attachment.subresourceRange = kColor;
    view = CreateHandle<VkImageView>("target view", api.vkCreateImageView, device, &attachment, nullptr);
    VkBufferCreateInfo staging{};
    staging.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    staging.size = kBytes;
    staging.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    buffer = CreateHandle<VkBuffer>("readback", api.vkCreateBuffer, device, &staging, nullptr);
    api.vkGetBufferMemoryRequirements(device, buffer, &requirements);
    readback =
        Allocate(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Check(api.vkBindBufferMemory(device, buffer, readback, 0), "bind readback");
    VkCommandPoolCreateInfo setup{};
    setup.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    setup.queueFamilyIndex = gpu.GraphicsFamily();
    pool = CreateHandle<VkCommandPool>("pool", api.vkCreateCommandPool, device, &setup, nullptr);
    VkCommandBufferAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool = pool;
    allocate.commandBufferCount = 1;
    Check(api.vkAllocateCommandBuffers(device, &allocate, &commands), "commands");
}

Target::~Target() {
    api.vkDestroyCommandPool(device, pool, nullptr);
    api.vkDestroyImageView(device, view, nullptr);
    api.vkDestroyImage(device, image, nullptr);
    api.vkDestroyBuffer(device, buffer, nullptr);
    api.vkFreeMemory(device, pixels, nullptr);
    api.vkFreeMemory(device, readback, nullptr);
}

void Target::Begin() {
    Check(api.vkResetCommandPool(device, pool, 0), "reset");
    VkCommandBufferBeginInfo start{};
    start.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    Check(api.vkBeginCommandBuffer(commands, &start), "begin");
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = kColor;
    api.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
    VkRenderingAttachmentInfo color{};
    color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView = view;
    color.imageLayout = barrier.newLayout;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea.extent = {kWidth, kHeight};
    info.layerCount = info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    api.vkCmdBeginRendering(commands, &info);
    constexpr VkViewport viewport{0, 0, kWidth, kHeight, 0, 1};
    api.vkCmdSetViewport(commands, 0, 1, &viewport);
    constexpr float constants[4]{};
    api.vkCmdSetBlendConstants(commands, constants);
}

void Target::Draw(VkPipeline pipeline, VkPipelineLayout layout, u32 stripe, u32 green) {
    const VkRect2D scissor{{static_cast<i32>(stripe * 4), 0}, {4, kHeight}};
    api.vkCmdSetScissor(commands, 0, 1, &scissor);
    api.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    api.vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(green), &green);
    api.vkCmdDraw(commands, 3, 1, 0, 0);
}

std::vector<u32> Target::Read() {
    api.vkCmdEndRendering(commands);
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = kColor;
    api.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = kExtent;
    api.vkCmdCopyImageToBuffer(commands, image, barrier.newLayout, buffer, 1, &region);
    VkMemoryBarrier host{};
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    api.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                             &host, 0, nullptr, 0, nullptr);
    Check(api.vkEndCommandBuffer(commands), "end");
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    Check(api.vkQueueSubmit(gpu.GraphicsQueue(), 1, &submit, VK_NULL_HANDLE), "submit");
    Check(api.vkQueueWaitIdle(gpu.GraphicsQueue()), "idle");
    std::vector<u32> result(kWidth * kHeight);
    void* data{};
    Check(api.vkMapMemory(device, readback, 0, kBytes, 0, &data), "map");
    std::memcpy(result.data(), data, kBytes);
    api.vkUnmapMemory(device, readback);
    return result;
}

template <typename T>
T Must(std::expected<T, Error> result) {
    if (!result) {
        FAIL(result.error().operation << ": " << result.error().result);
    }
    return std::move(*result);
}

struct Probe {
    Probe(Device& device, Pipelines& cache)
        : api(const_cast<VolkDeviceTable&>(device.Api())), original(api), pipelines(cache) {
        g_active = this;
        api.vkCreateGraphicsPipelines = Graphics;
        api.vkCreateComputePipelines = Compute;
        api.vkCreateShaderModule = Module;
    }
    ~Probe() {
        api = original;
        g_active = nullptr;
    }

    static VkResult Graphics(VkDevice device, VkPipelineCache cache, u32 count,
                             const VkGraphicsPipelineCreateInfo* info, const VkAllocationCallbacks* alloc,
                             VkPipeline* output) {
        auto& probe = *g_active;
        if (++probe.graphics == 1) {
            probe.entered.set_value();
            const auto end = std::chrono::steady_clock::now() + 5s;
            while (!probe.pipelines.Stats().pending_joins) {
                if (std::chrono::steady_clock::now() >= end) {
                    return VK_TIMEOUT;
                }
                std::this_thread::yield();
            }
        }
        return probe.original.vkCreateGraphicsPipelines(device, cache, count, info, alloc, output);
    }

    static VkResult Compute(VkDevice device, VkPipelineCache cache, u32 count,
                            const VkComputePipelineCreateInfo* info, const VkAllocationCallbacks* alloc,
                            VkPipeline* output) {
        ++g_active->compute;
        return g_active->original.vkCreateComputePipelines(device, cache, count, info, alloc, output);
    }

    static VkResult Module(VkDevice device, const VkShaderModuleCreateInfo* info,
                           const VkAllocationCallbacks* alloc, VkShaderModule* output) {
        ++g_active->modules;
        return g_active->original.vkCreateShaderModule(device, info, alloc, output);
    }

    static inline Probe* g_active;
    VolkDeviceTable& api;
    VolkDeviceTable original;
    Pipelines& pipelines;
    std::promise<void> entered;
    u32 graphics{}, compute{}, modules{};
};

std::vector<std::byte> Exercise(Device& device, std::span<const std::byte> initial) {
    auto cache = Must(Pipelines::Open(device, initial));
    Probe probe(device, *cache);
    Target target(device);
    const auto& caps = device.Caps();
    const auto vertex_caps = caps.ShaderCaps(VK_SHADER_STAGE_VERTEX_BIT);
    const auto fragment_caps = caps.ShaderCaps(VK_SHADER_STAGE_FRAGMENT_BIT);
    const auto compute_caps = caps.ShaderCaps(VK_SHADER_STAGE_COMPUTE_BIT);
    const auto module = [](std::span<const u32> words) {
        return shader::Translated{{words.begin(), words.end()}, {}};
    };
    using enum shader::Stage;
    auto wrong = fragment_caps;
    wrong.float64 = !wrong.float64;
    REQUIRE_FALSE(cache->Import(Fragment, wrong, module(kRed)));
    REQUIRE_FALSE(cache->Import(Mesh, {}, module(kVertex)));
    REQUIRE_FALSE(cache->Import(Vertex, vertex_caps, {}));
    REQUIRE_FALSE(cache->Import(Vertex, vertex_caps, module(kRed)));
    shader::ShaderCache shaders;
    constexpr std::array<u64, 3> code{0x001fbc00fde007ef, 0x4c98078800170001, 0xe30000000007000f};
    const auto key = shaders.Intern(shader::GuestIsa::Maxwell, Compute, std::as_bytes(std::span(code)));
    const auto bad = shaders.Intern(shader::GuestIsa::Maxwell, Vertex, std::as_bytes(std::span(code)));
    const auto refused = shaders.Specialize(bad, {}, vertex_caps);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().instruction == "SPH");
    CHECK(probe.modules == 0);

    std::array<std::optional<ColorTarget>, 1> colors{};
    auto& color = colors[0].emplace();
    color.image.format = Format::Rgba8Unorm;
    color.image.extent = {Target::kWidth, Target::kHeight};
    std::array<u32, 2> constants{};
    const auto bytes = std::as_bytes(std::span(constants));
    DrawState draw{};
    draw.colors = colors;
    const shader::CachedShader* translated{};
    for (u32 run = 0; run < 2; ++run) {
        CAPTURE(run);
        const auto* vertex = Must(cache->Import(Vertex, vertex_caps, module(kVertex)));
        const auto* red = Must(cache->Import(Fragment, fragment_caps, module(kRed)));
        const auto* blue = Must(cache->Import(Fragment, fragment_caps, module(kBlue)));
        const auto specialized = shaders.Specialize(key, {}, compute_caps);
        REQUIRE(specialized);
        if (run) {
            CHECK(*specialized == translated);
        }
        translated = *specialized;
        const auto* compute = Must(cache->Import(Compute, compute_caps, translated->Module()));
        const auto dispatch = Must(cache->Compute(*compute, {}));
        CHECK_FALSE(dispatch.sets.empty());
        shader::PipelineFacts wider;
        wider.local_size[0] = 4;
        const auto variant = shaders.Specialize(key, wider, compute_caps);
        REQUIRE(variant);
        const auto* wide = Must(cache->Import(Compute, compute_caps, (*variant)->Module()));
        REQUIRE(wide != compute);
        CHECK(Must(cache->Compute(*wide, {})).handle != dispatch.handle);
        CHECK_FALSE(cache->Graphics(*vertex, *compute, draw, Topology::Triangles));

        target.Begin();
        draw.bindings.push_constants = bytes.first(4);
        color.write_mask = 15;
        auto pipeline = [&](const PipelineShader* fragment) {
            return cache->Graphics(*vertex, *fragment, draw, Topology::Triangles);
        };
        std::future<std::expected<Pipeline, Error>> preload;
        if (!run) {
            preload = std::async(std::launch::async, pipeline, red);
            REQUIRE(probe.entered.get_future().wait_for(5s) == std::future_status::ready);
        }
        const auto first = Must(pipeline(red));
        if (!run) {
            REQUIRE(first.handle == Must(preload.get()).handle);
            CHECK(cache->Stats().pending_joins == 1);
        }
        target.Draw(first.handle, first.layout, 0, 0);
        const auto second = Must(pipeline(blue));
        target.Draw(second.handle, second.layout, 1, 1);
        color.write_mask = 10;
        const auto third = Must(pipeline(blue));
        target.Draw(third.handle, third.layout, 2, 1);
        color.write_mask = 15;
        draw.bindings.push_constants = bytes;
        const auto fourth = Must(pipeline(red));
        CHECK(fourth.handle != first.handle);
        target.Draw(fourth.handle, fourth.layout, 3, 1);
        const auto pixels = target.Read();
        constexpr std::array expected{0xff0000ffu, 0xffffff00u, 0xff00ff00u, 0xff00ffffu};
        for (u32 i = 0; i < pixels.size(); ++i) {
            CAPTURE(i);
            REQUIRE(pixels[i] == expected[(i % Target::kWidth) / 4]);
        }
        color.image.format = Format::Bc1RgbUnorm;
        const auto unsupported = pipeline(red);
        REQUIRE_FALSE(unsupported);
        CHECK(unsupported.error().result == VK_ERROR_FORMAT_NOT_SUPPORTED);
        color.image.format = Format::Rgba8Unorm;
        const std::array<std::byte, 224> windows{};
        draw.bindings.push_constants = windows;
        REQUIRE(device.Policy().Applies("maxPushConstantsSize"));
        CHECK_FALSE(pipeline(red));
        CHECK(probe.modules == 5);
        CHECK(probe.graphics == 4);
        CHECK(probe.compute == 2);
        const auto stats = cache->Stats();
        CHECK(stats.pending_joins == 1);
        CHECK(stats.lookups_reused == 1 + run * 6);
        CHECK(stats.shader_modules == probe.modules);
        CHECK(stats.pipeline_calls == probe.graphics + probe.compute);
        std::cout << "seed bytes=" << initial.size() << " run=" << run
                  << " cumulative modules=" << probe.modules << " graphics=" << probe.graphics
                  << " compute=" << probe.compute << " feedback=" << stats.valid_feedback
                  << " application cache hits=" << stats.driver_cache_hits
                  << " checked pixels=" << pixels.size() << '\n';
    }
    const auto& limits = caps.properties.limits;
    for (auto size : {std::array{1u, 1u, limits.maxComputeWorkGroupSize[2] + 1},
                      std::array{limits.maxComputeWorkGroupSize[0], limits.maxComputeWorkGroupSize[1], 1u}}) {
        CAPTURE(size);
        shader::PipelineFacts excessive;
        excessive.local_size = size;
        const auto variant = shaders.Specialize(key, excessive, compute_caps);
        REQUIRE(variant);
        const auto imported = cache->Import(Compute, compute_caps, (*variant)->Module());
        REQUIRE_FALSE(imported);
        CHECK(imported.error().result == VK_ERROR_FEATURE_NOT_PRESENT);
    }
    CHECK(probe.modules == 5);
    return Must(cache->Snapshot());
}

void CheckAlphaPipelines(Device& device) {
    auto cache = Must(Pipelines::Open(device));
    using enum shader::Stage;
    const auto* vertex = Must(
        cache->Import(Vertex, *cache->ShaderCaps(Vertex), {{std::begin(kVertex), std::end(kVertex)}, {}}));
    const auto caps = *cache->ShaderCaps(Fragment);
    const auto* plain = Must(cache->Import(Fragment, caps, {{std::begin(kRed), std::end(kRed)}, {}}));
    constexpr std::array<u64, 2> code{0x001fbc00fde007ef, 0xe30000000007000f};
    std::array<u32, 20> header{0x1462};
    header[18] = 15;
    const auto translated = shader::Translate(
        {shader::GuestIsa::Maxwell, Fragment, std::as_bytes(std::span{code}), header, {}, caps});
    REQUIRE(translated);
    const auto* fragment = Must(cache->Import(Fragment, caps, *translated));
    std::array<std::optional<ColorTarget>, 1> colors{};
    colors[0].emplace().image.format = Format::Rgba8Unorm;
    const std::array<std::byte, 128> push{};
    DrawState draw{.submission = {}, .colors = colors};
    draw.alpha_test = Compare::Greater;
    const auto pipeline = [&] { return cache->Graphics(*vertex, *fragment, draw, Topology::Triangles); };
    REQUIRE_FALSE(pipeline());
    draw.bindings.push_constants = push;
    REQUIRE_FALSE(cache->Graphics(*vertex, *plain, draw, Topology::Triangles));
    draw.alpha_reference = 0.5f;
    const auto greater = Must(pipeline()).handle;
    draw.alpha_test = Compare::Always;
    CHECK(Must(pipeline()).handle != greater);
    draw.alpha_test = Compare::Greater;
    draw.alpha_reference = 0.125f;
    CHECK(Must(pipeline()).handle == greater);
    draw.blend_constant[0] = 0.75f;
    CHECK(Must(pipeline()).handle == greater);
    CHECK(cache->Stats().pipeline_calls == 2);
}

TEST_CASE("Draws join prewarming and reuse live pipelines, independent of Vulkan cache feedback") {
    std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> connection{xcb_connect(nullptr, nullptr),
                                                                            xcb_disconnect};
    REQUIRE_FALSE(xcb_connection_has_error(connection.get()));
    const auto root = xcb_setup_roots_iterator(xcb_get_setup(connection.get())).data->root;
    const auto window = xcb_generate_id(connection.get());
    xcb_create_window(connection.get(), XCB_COPY_FROM_PARENT, window, root, 0, 0, 64, 64, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr);
    REQUIRE_FALSE(xcb_request_check(connection.get(), xcb_map_window_checked(connection.get(), window)));
    auto open = [&] { return Must(Device::Open(host::XcbSurface{connection.get(), window})); };
    auto device = open();
    REQUIRE(device->Caps().driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE);
    CheckAlphaPipelines(*device);
    const auto bytes = Exercise(*device, {});
    REQUIRE(bytes.size() >= sizeof(VkPipelineCacheHeaderVersionOne));
    device.reset();
    device = open();
    Exercise(*device, bytes);
}

} // namespace
} // namespace lichii::gpu::vk
