#include "gpu/vk/renderer/renderer.hpp"

#include "gpu/vk/device/check.hpp"
#include "gpu/vk/renderer/target.hpp"

#include <algorithm>
#include <limits>

namespace lichii::gpu::vk {
namespace {

VkClearColorValue ClearValue(Format format, const ClearColor& color) {
    if (const auto* floats = std::get_if<std::array<f32, 4>>(&color.value);
        floats && format == Format::Rgba8Unorm) {
        const auto [r, g, b, a] = *floats;
        return {.float32 = {r, g, b, a}};
    }
    if (const auto* uints = std::get_if<std::array<u32, 4>>(&color.value);
        uints && format == Format::Rgba8Uint) {
        const auto [r, g, b, a] = *uints;
        return {.uint32 = {r, g, b, a}};
    }
    if (const auto* ints = std::get_if<std::array<i32, 4>>(&color.value);
        ints && format == Format::Rgba8Sint) {
        const auto [r, g, b, a] = *ints;
        return {.int32 = {r, g, b, a}};
    }
    throw Error{"RGBA8 clear type", VK_ERROR_FEATURE_NOT_PRESENT};
}

void ResolveColor(Buffers& buffers, const ImageRegion& from, const ImageRegion& to) {
    const auto whole = [](const ImageRegion& region) {
        const auto& image = region.image;
        const auto [x, y, width, height] = region.region;
        return !image.base_layer && image.layers == 1 && !image.base_mip && image.levels == 1 && !x && !y &&
               width == image.extent.width && height == image.extent.height;
    };
    const auto& source = from.image.storage;
    const auto& destination = to.image.storage;
    const auto input = buffers.View(source);
    const auto previous = buffers.View(destination);
    const auto read = ImageTransfer::Plan(from.image);
    const auto write = ImageTransfer::Plan(to.image);
    if (!whole(from) || !whole(to) || from.image.extent != to.image.extent || !read || !write ||
        input.empty() || previous.empty() ||
        (source.pool == destination.pool && source.offset < destination.offset + destination.size &&
         destination.offset < source.offset + source.size)) {
        throw Error{"RGBA8 resolve surfaces", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    std::vector<std::byte> samples(read->StagingBytes());
    if (!read->Upload(input, samples)) {
        throw Error{"read RGBA8 samples", VK_ERROR_UNKNOWN};
    }
    const u64 pitch = u64{from.region.width} * 8;
    std::vector<std::byte> pixels(write->StagingBytes());
    for (u64 y = 0; y < from.region.height; ++y) {
        for (u64 x = 0; x < from.region.width; ++x) {
            for (u32 channel = 0; channel < 4; ++channel) {
                const auto index = 2 * y * pitch + x * 8 + channel;
                const auto sum = std::to_integer<u32>(samples[index]) +
                                 std::to_integer<u32>(samples[index + 4]) +
                                 std::to_integer<u32>(samples[index + pitch]) +
                                 std::to_integer<u32>(samples[index + pitch + 4]);
                const auto nearest_even = (sum + 1 + ((sum / 4) & 1)) / 4;
                pixels[(y * from.region.width + x) * 4 + channel] = static_cast<std::byte>(nearest_even);
            }
        }
    }
    const auto range = buffers.Resolve(destination.pool, destination.offset, write->GuestBytes());
    const auto original = previous.first(write->GuestBytes());
    std::vector<std::byte> output(original.begin(), original.end());
    if (!range || !write->Download(pixels, output) || !buffers.Write(*range, output)) {
        throw Error{"land RGBA8 resolve", VK_ERROR_UNKNOWN};
    }
}

} // namespace

VulkanRenderer::VulkanRenderer(std::unique_ptr<Device> device, CheckedMapping mapping)
    : device_{std::move(device)}, mapping_{std::move(mapping)} {}

std::expected<std::unique_ptr<VulkanRenderer>, Error>
VulkanRenderer::Create(std::unique_ptr<Device> device, std::unique_ptr<memory::Tracker> tracker,
                       CheckedMapping mapping) try {
    if (!device || !mapping) {
        return std::unexpected(Error{"renderer configuration", VK_ERROR_INITIALIZATION_FAILED});
    }
    std::unique_ptr<VulkanRenderer> result{new VulkanRenderer(std::move(device), std::move(mapping))};
    auto buffers = Buffers::Create(*result->device_, std::move(tracker));
    if (!buffers) {
        return std::unexpected(buffers.error());
    }
    result->buffers_ = std::move(*buffers);
    auto pipelines = Pipelines::Open(*result->device_);
    if (!pipelines) {
        return std::unexpected(pipelines.error());
    }
    result->pipelines_ = std::move(*pipelines);
    const auto handle = result->device_->Handle();
    const auto& api = result->device_->Api();
    VkCommandPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.queueFamilyIndex = result->device_->GraphicsFamily();
    result->pool_ =
        CreateHandle<VkCommandPool>("renderer pool", api.vkCreateCommandPool, handle, &pool, nullptr);
    VkCommandBufferAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocation.commandPool = result->pool_;
    allocation.commandBufferCount = 1;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    Check(api.vkAllocateCommandBuffers(handle, &allocation, &result->commands_), "renderer commands");
    VkFenceCreateInfo fence{};
    fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    result->fence_ = CreateHandle<VkFence>("renderer fence", api.vkCreateFence, handle, &fence, nullptr);
    result->CreateQueries();
    return result;
} catch (const Error& error) {
    return std::unexpected(error);
}

VulkanRenderer::~VulkanRenderer() {
    CheckOwner();
    if (buffers_) {
        LandWrites({});
    }
    device_->Api().vkDestroyQueryPool(device_->Handle(), timestamps_, nullptr);
    device_->Api().vkDestroyQueryPool(device_->Handle(), occlusion_, nullptr);
    device_->Api().vkDestroyFence(device_->Handle(), fence_, nullptr);
    device_->Api().vkDestroyCommandPool(device_->Handle(), pool_, nullptr);
}

void VulkanRenderer::Send(VkCommandBuffer commands) {
    const auto& api = device_->Api();
    VkCommandBufferSubmitInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    buffer.commandBuffer = commands;
    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    if (commands) {
        Check(api.vkEndCommandBuffer(commands), "end renderer commands");
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &buffer;
    }
    Check(api.vkResetFences(device_->Handle(), 1, &fence_), "reset renderer fence");
    Check(api.vkQueueSubmit2(device_->GraphicsQueue(), 1, &submit, fence_), "submit renderer commands");
    pending_ = true;
}

void VulkanRenderer::Drain() {
    if (pending_) {
        Check(device_->Api().vkWaitForFences(device_->Handle(), 1, &fence_, VK_TRUE,
                                             std::numeric_limits<u64>::max()),
              "wait for renderer");
        pending_ = false;
        quad_indices_.reset();
        if (descriptors_) {
            descriptors_->CheckSpans();
        }
        if (feedback_) {
            feedback_->Commit(*buffers_);
            feedback_.reset();
        }
        if (sample_queue_) {
            samples_[*sample_queue_] += QueryResult(occlusion_);
            sample_queue_.reset();
        }
        if (target_) {
            target_->Commit(*buffers_);
            target_.reset();
            if (depth_target_) {
                depth_target_->Commit(*buffers_);
                depth_target_.reset();
            }
            copy_source_.reset();
        }
    }
    if (!buffers_->LandWrites()) {
        throw Error{"land buffer copy", VK_ERROR_UNKNOWN};
    }
}

std::expected<std::optional<Submission>, Error> VulkanRenderer::NextCompletion() {
    LandWrites({});
    if (failure_) {
        return std::unexpected(*failure_);
    }
    if (issued_.empty()) {
        return std::nullopt;
    }
    const auto submission = issued_.front();
    issued_.pop_front();
    completed_[submission.queue] = submission.id;
    return submission;
}

void VulkanRenderer::Map(PoolId pool, GuestRange range) {
    Run([&] {
        if (!buffers_->Map(pool, range, mapping_(range))) {
            throw Error{"map checked GPU pool", VK_ERROR_MEMORY_MAP_FAILED};
        }
    });
}

void VulkanRenderer::LandWrites(GuestRange) {
    Run([&] { Drain(); });
}

void VulkanRenderer::WillRead(GuestRange range) {
    LandWrites(range);
}

void VulkanRenderer::BeginChange(GuestRange range) {
    LandWrites(range);
    buffers_->BeginChange(range);
}

void VulkanRenderer::EndChange(bool committed) {
    CheckOwner();
    buffers_->EndChange(committed);
}

void VulkanRenderer::Unmap(GuestRange range) {
    BeginChange(range);
    EndChange(true);
}

bool VulkanRenderer::BeginCpu() {
    LandWrites({});
    return !failure_ && buffers_->BeginCpu();
}

void VulkanRenderer::EndCpu() {
    CheckOwner();
    buffers_->EndCpu();
}

bool VulkanRenderer::WillWrite(GuestRange range) {
    LandWrites(range);
    return !failure_ && buffers_->WillWrite(range);
}

std::optional<BufferRange> VulkanRenderer::Resolve(PoolId id, u64 offset, u64 size) {
    LandWrites({});
    return failure_ ? std::nullopt : buffers_->Resolve(id, offset, size);
}

void VulkanRenderer::BeginTarget(const ImageView& view, VkImageUsageFlags usage) {
    Drain();
    target_ = std::make_unique<Target>(*device_);
    target_->Create(*buffers_, view, usage);
    Begin();
}

void VulkanRenderer::Begin() {
    const auto& api = device_->Api();
    Check(api.vkResetCommandPool(device_->Handle(), pool_, 0), "reset renderer commands");
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Check(api.vkBeginCommandBuffer(commands_, &begin), "begin renderer commands");
}

void VulkanRenderer::Clear(const DrawState& state, const ClearCall& call) {
    Run([&] {
        if (const auto* color = std::get_if<ClearColor>(&call.value)) {
            if (color->target || color->mask > 0xf || state.colors.size() != 1 || !state.colors[0]) {
                throw Error{"RGBA8 slot zero clear", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            const auto& image = state.colors[0]->image;
            const auto rgba = ClearValue(image.format, *color);
            const auto [width, height, depth] = image.extent;
            const auto& limits = Caps().properties.limits;
            if (!width || !height || width > limits.maxFramebufferWidth ||
                height > limits.maxFramebufferHeight) {
                throw Error{"clear area", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            const auto clip = call.region.value_or(Rect{0, 0, width, height});
            const auto x = std::max(0, clip.x);
            const auto y = std::max(0, clip.y);
            const auto right = std::min<i64>(width, i64{clip.x} + clip.width);
            const auto bottom = std::min<i64>(height, i64{clip.y} + clip.height);
            if (!color->mask || right <= x || bottom <= y) {
                return;
            }
            auto grid = image;
            const u32 scale = image.samples == 4 ? 2 : 1;
            if (scale == 2) {
                if (image.format != Format::Rgba8Unorm ||
                    !std::holds_alternative<BlockLinear>(image.layout) ||
                    width > limits.maxFramebufferWidth / 2 || height > limits.maxFramebufferHeight / 2) {
                    throw Error{"RGBA8 sample grid", VK_ERROR_FEATURE_NOT_PRESENT};
                }
                grid.samples = 1;
                grid.extent.width *= scale;
                grid.extent.height *= scale;
            }
            BeginTarget(grid, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
            if (x || y || right != width || bottom != height) {
                target_->Upload(*buffers_, commands_);
            }
            const VkExtent2D extent{static_cast<u32>(right - x) * scale,
                                    static_cast<u32>(bottom - y) * scale};
            const VkOffset2D offset{x * static_cast<i32>(scale), y * static_cast<i32>(scale)};
            target_->BeginColor(commands_, {offset, extent}, &rgba);
            device_->Api().vkCmdEndRendering(commands_);
            target_->Readback(commands_, color->mask);
            Send(commands_);
            return;
        }
        const auto* depth = std::get_if<ClearDepthStencil>(&call.value);
        const bool packed = state.depth && state.depth->format == Format::D24UnormS8Uint;
        if (!depth || !state.depth || (!packed && state.depth->format != Format::D32Float) ||
            (!depth->depth && !depth->stencil) ||
            (depth->depth && !(*depth->depth >= 0 && *depth->depth <= 1)) ||
            (depth->stencil && (!packed || (depth->stencil_mask & 0xff) != 0xff))) {
            throw Error{"full depth or stencil clear", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        if (call.region) {
            const auto [x, y, width, height] = *call.region;
            const auto extent = state.depth->extent;
            if (x > 0 || y > 0 || i64{x} + width < extent.width || i64{y} + height < extent.height) {
                throw Error{"partial depth clear", VK_ERROR_FEATURE_NOT_PRESENT};
            }
        }
        BeginTarget(*state.depth, 0);
        auto range = target_->Range();
        if (packed && (!depth->depth || !depth->stencil)) {
            target_->Upload(*buffers_, commands_);
            range.aspectMask = depth->depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
        }
        target_->Transition(commands_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkClearDepthStencilValue value{depth->depth.value_or(0), depth->stencil.value_or(0)};
        device_->Api().vkCmdClearDepthStencilImage(commands_, target_->Image(),
                                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
        target_->Readback(commands_);
        Send(commands_);
    });
}

void VulkanRenderer::Copy(const CopyCall& call) {
    Run([&] {
        Drain();
        const auto* src = std::get_if<BufferRange>(&call.source);
        const auto* dst = std::get_if<BufferRange>(&call.destination);
        if (call.linear_filter) {
            throw Error{"filtered copy", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        if (src && dst) {
            if (call.buffer_row_stride || call.mirror_x || call.mirror_y || !buffers_->Copy(*src, *dst)) {
                throw Error{"mapped buffer copy", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            return;
        }
        const auto check = [dst](const ImageRegion& image) {
            const auto [x, y, width, height] = image.region;
            const auto extent = image.image.extent;
            const auto format = image.image.format;
            const bool integer_readback = dst && (format == Format::Rgba8Uint || format == Format::Rgba8Sint);
            if ((format != Format::Rgba8Unorm && !integer_readback) || image.z >= extent.depth || x < 0 ||
                y < 0 || !width || !height || u64(x) + width > extent.width ||
                u64(y) + height > extent.height) {
                throw Error{"RGBA8 copy region", VK_ERROR_FEATURE_NOT_PRESENT};
            }
        };
        if (!src && !dst) {
            const auto& from = std::get<ImageRegion>(call.source);
            const auto& to = std::get<ImageRegion>(call.destination);
            check(from);
            check(to);
            if (from.image.extent.depth != 1 || to.image.extent.depth != 1 || call.buffer_row_stride) {
                throw Error{"2D image blit", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            if (from.image.samples != 1 || to.image.samples != 1) {
                if (from.image.samples != 4 || to.image.samples != 1 || call.mirror_x || call.mirror_y) {
                    throw Error{"RGBA8 resolve parameters", VK_ERROR_FEATURE_NOT_PRESENT};
                }
                ResolveColor(*buffers_, from, to);
                return;
            }
            BeginTarget(to.image, 0);
            copy_source_ = std::make_unique<Target>(*device_);
            copy_source_->Create(*buffers_, from.image, 0);
            copy_source_->Upload(*buffers_, commands_);
            target_->Upload(*buffers_, commands_);
            target_->Blit(commands_, *copy_source_, from.region, to.region, call.mirror_x, call.mirror_y);
            target_->Readback(commands_);
        } else {
            const auto& image = std::get<ImageRegion>(src ? call.destination : call.source);
            check(image);
            const auto& buffer = src ? *src : *dst;
            const auto row = u64{image.region.width} * 4;
            const auto pitch = call.buffer_row_stride ? call.buffer_row_stride : row;
            if (call.mirror_x || (src && call.mirror_y) || pitch < row || buffer.size < row ||
                (buffer.size - row) % pitch || (buffer.size - row) / pitch != image.region.height - 1 ||
                buffers_->View(buffer).empty()) {
                throw Error{"RGBA8 buffer layout", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            const BufferRows rows{buffer, pitch, call.mirror_y, image.z};
            BeginTarget(image.image, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            if (src) {
                target_->Upload(*buffers_, commands_, image.region, rows);
                target_->Readback(commands_);
            } else {
                target_->Upload(*buffers_, commands_);
                target_->Readback(commands_, image.region, rows);
            }
        }
        Send(commands_);
    });
}

void VulkanRenderer::Barrier(Submission, BarrierKind) {
    LandWrites({});
}

void VulkanRenderer::Wait(Submission, SyncpointId point, u64 value) {
    Run([&] {
        Drain();
        if (signals_[point] < value) {
            throw Error{"unsatisfied queue wait", VK_ERROR_UNKNOWN};
        }
    });
}

void VulkanRenderer::Signal(Submission, SyncpointId point, u64 value) {
    Run([&] { signals_[point] = value; });
}

void VulkanRenderer::Submit(Submission submission) {
    Run([&] {
        if (!pending_) {
            Send({});
        }
        issued_.push_back(submission);
    });
}

void VulkanRenderer::Resize(VkExtent2D pixels) {
    CheckOwner();
    pixels_ = pixels;
}

void VulkanRenderer::Present(const PresentCall& call) {
    Run([&] {
        presented_.reset();
        if ((display_ && *display_ != call.display) || call.submission.id == SubmissionId{} ||
            completed_[call.submission.queue] < call.submission.id) {
            throw Error{"display or incomplete source submission", VK_ERROR_UNKNOWN};
        }
        display_ = call.display;
        const auto& [x, y, width, height] = call.crop;
        if (call.image.format != Format::Rgba8Unorm || call.color_space != ColorSpace::Srgb ||
            (call.interval != 1 && call.interval != 2) || x < 0 || y < 0 || !width || !height ||
            u64(x) + width > call.image.extent.width || u64(y) + height > call.image.extent.height) {
            throw Error{"SDR RGBA8 present crop", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        BeginTarget(call.image, 0);
        target_->Upload(*buffers_, commands_);
        PresentTarget(call.crop, call.interval);
    });
}

void VulkanRenderer::PresentFramebuffer(std::span<const std::byte> bytes, Extent storage,
                                        u8 block_height_log2, Rect crop) {
    Run([&] {
        presented_.reset();
        if (storage.depth != 1 || crop.x < 0 || crop.y < 0 || !crop.width || !crop.height ||
            u64(crop.x) + crop.width > storage.width || u64(crop.y) + crop.height > storage.height) {
            throw Error{"framebuffer crop", VK_ERROR_FORMAT_NOT_SUPPORTED};
        }
        Drain();
        target_ = std::make_unique<Target>(*device_);
        Begin();
        const ImageView image{
            {{}, 0, bytes.size(), 0}, Format::Rgba8Unorm, storage, BlockLinear{block_height_log2, 0}};
        target_->UploadFramebuffer(commands_, image, bytes);
        PresentTarget(crop, 1);
    });
}

void VulkanRenderer::PresentTarget(Rect crop, u32 interval) {
    VkFormatProperties support{};
    device_->Loader().vkGetPhysicalDeviceFormatProperties(device_->Physical(), VK_FORMAT_R8G8B8A8_UNORM,
                                                          &support);
    if (!(support.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) {
        throw Error{"blit source", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    target_->Transition(commands_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Send(commands_);
    const PresentImageSource source{target_->Image(), {{crop.x, crop.y}, {crop.width, crop.height}}};
    auto result = device_->PresentImage(pixels_, source);
    if (interval == 2 && result == Presentation::Presented) {
        result = device_->PresentImage(pixels_, source);
    }
    if (!result) {
        throw result.error();
    }
    Drain();
    presented_ = *result;
}

std::expected<Capture, std::string> VulkanRenderer::CaptureFrame(CaptureKind) {
    return std::unexpected("Vulkan frame capture unavailable");
}

void VulkanRenderer::RejectShader(ShaderHash shader, bool reject) {
    CheckOwner();
    if (reject) {
        rejected_.insert(shader);
    } else {
        rejected_.erase(shader);
    }
}

} // namespace lichii::gpu::vk
