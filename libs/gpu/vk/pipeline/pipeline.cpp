#include "gpu/vk/pipeline/pipeline.hpp"

#include "gpu/vk/device/check.hpp"
#include "gpu/vk/pipeline/patch.hpp"
#include "gpu/vk/pipeline/spans.hpp"
#include "gpu/vk/pipeline/state.hpp"

#include <spirv/unified1/spirv.hpp11>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <future>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <utility>

namespace lichii::gpu::vk {
namespace {

std::optional<VkShaderStageFlagBits> StageFlag(shader::Stage stage) {
    switch (stage) {
    case shader::Stage::Vertex:
        return VK_SHADER_STAGE_VERTEX_BIT;
    case shader::Stage::TessEvaluation:
        return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
    case shader::Stage::Fragment:
        return VK_SHADER_STAGE_FRAGMENT_BIT;
    case shader::Stage::Compute:
        return VK_SHADER_STAGE_COMPUTE_BIT;
    default:
        return std::nullopt;
    }
}

} // namespace

bool pipeline::HasMain(std::span<const u32> words, VkShaderStageFlagBits stage, const Capabilities& caps) {
    if (words.size() < 5 || words.front() != 0x07230203) {
        return false;
    }
    const u32 model = stage == VK_SHADER_STAGE_VERTEX_BIT                    ? 0u
                      : stage == VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT ? 2u
                      : stage == VK_SHADER_STAGE_FRAGMENT_BIT                ? 4u
                                                                             : 5u;
    u32 entry{};
    words = words.subspan(5);
    while (!words.empty()) {
        const auto count = words.front() >> 16;
        if (!count || count > words.size()) {
            return false;
        }
        const auto op = spv::Op(words.front() & spv::OpCodeMask);
        if (op == spv::Op::OpCapability && count == 2) {
            const auto capability = spv::Capability(words[1]);
            if (capability == spv::Capability::DemoteToHelperInvocation &&
                !caps.v13.shaderDemoteToHelperInvocation) {
                throw Error{"shader demote to helper invocation", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            if (capability == spv::Capability::DenormFlushToZero &&
                !caps.driver.shaderDenormFlushToZeroFloat32) {
                throw Error{"shader float32 flush to zero", VK_ERROR_FEATURE_NOT_PRESENT};
            }
        }
        // SPIR-V OpEntryPoint: execution model, id and nul-terminated name.
        if (op == spv::Op::OpEntryPoint && count >= 5 && words[1] == model && words[3] == 0x6e69616d &&
            words[4] == 0) {
            if (stage != VK_SHADER_STAGE_COMPUTE_BIT) {
                return true;
            }
            entry = words[2];
        }
        // Both translators emit OpExecutionMode LocalSize with literal dimensions.
        if (op == spv::Op::OpExecutionMode && count == 6 && entry && words[1] == entry && words[2] == 17) {
            const auto& limits = caps.properties.limits;
            auto remaining = limits.maxComputeWorkGroupInvocations;
            for (u32 axis = 0; axis < 3; ++axis) {
                const auto size = words[3 + axis];
                if (!size || size > limits.maxComputeWorkGroupSize[axis] || size > remaining) {
                    throw Error{"compute workgroup size", VK_ERROR_FEATURE_NOT_PRESENT};
                }
                remaining /= size;
            }
            return true;
        }
        words = words.subspan(count);
    }
    return false;
}

namespace {

struct Descriptor {
    u32 set, binding;
    VkDescriptorType type;
    u32 count;
    auto operator<=>(const Descriptor&) const = default;
};

VkDescriptorType StorageType(const Device& device, const shader::StorageImage& image) {
    constexpr std::array formats{VK_FORMAT_UNDEFINED,           VK_FORMAT_R32G32B32A32_SFLOAT,
                                 VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT,
                                 VK_FORMAT_R8G8B8A8_UNORM,      VK_FORMAT_R8G8B8A8_SNORM,
                                 VK_FORMAT_R32G32B32A32_SINT,   VK_FORMAT_R16G16B16A16_SINT,
                                 VK_FORMAT_R8G8B8A8_SINT,       VK_FORMAT_R32_SINT,
                                 VK_FORMAT_R32G32B32A32_UINT,   VK_FORMAT_R16G16B16A16_UINT,
                                 VK_FORMAT_R8G8B8A8_UINT,       VK_FORMAT_R32_UINT};
    const auto format = formats.at(std::to_underlying(image.format));
    if (!format) {
        throw Error{"storage image needs a specialized format", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    VkFormatProperties props{};
    device.Loader().vkGetPhysicalDeviceFormatProperties(device.Physical(), format, &props);
    if (image.dimension == 1) {
        if (props.bufferFeatures & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT) {
            return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        }
    } else if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) {
        return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    }
    throw Error{"storage format features", VK_ERROR_FORMAT_NOT_SUPPORTED};
}

Descriptor Describe(const Device& device, const shader::Resource& resource) {
    using enum shader::Auxiliary;
    Descriptor slot{resource.set, resource.binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    if (const auto* uniform = std::get_if<shader::UniformBuffer>(&resource.source)) {
        if (!uniform->storage_descriptor) {
            slot.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        }
    } else if (const auto* texture = std::get_if<shader::Texture>(&resource.source)) {
        slot.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        slot.count = texture->count;
    } else if (const auto* image = std::get_if<shader::StorageImage>(&resource.source)) {
        slot.type = StorageType(device, *image);
    } else if (const auto* aux = std::get_if<shader::Auxiliary>(&resource.source)) {
        if (*aux == RootTable || *aux == ResolutionScale || *aux == BufferBases || *aux == ImageFormats) {
            slot.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        }
    }
    if (!slot.count || slot.set >= device.Caps().properties.limits.maxBoundDescriptorSets) {
        throw Error{"descriptor count or set", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    return slot;
}

struct Source {
    VkShaderStageFlagBits stage;
    std::vector<u32> words;
    std::vector<Descriptor> slots;
    auto operator<=>(const Source&) const = default;
};

struct Counts {
    u64 uniform{}, storage{}, textures{}, images{};

    void Add(const VkDescriptorSetLayoutBinding& slot) {
        switch (slot.descriptorType) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
            uniform += slot.descriptorCount;
            break;
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
            storage += slot.descriptorCount;
            break;
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
            textures += slot.descriptorCount;
            break;
        default:
            images += slot.descriptorCount;
            break;
        }
    }

    void CheckStage(const VkPhysicalDeviceLimits& limits) const {
        if (uniform > limits.maxPerStageDescriptorUniformBuffers ||
            storage > limits.maxPerStageDescriptorStorageBuffers ||
            textures > limits.maxPerStageDescriptorSampledImages ||
            textures > limits.maxPerStageDescriptorSamplers ||
            images > limits.maxPerStageDescriptorStorageImages ||
            uniform + storage + textures + images > limits.maxPerStageResources) {
            throw Error{"stage descriptor limits", VK_ERROR_FEATURE_NOT_PRESENT};
        }
    }
};

bool Compatible(const Device& device, std::span<const std::byte> bytes) {
    VkPipelineCacheHeaderVersionOne header{};
    if (bytes.size() < sizeof(header)) {
        return false;
    }
    std::memcpy(&header, bytes.data(), sizeof(header));
    const auto& props = device.Caps().properties;
    return header.headerSize == sizeof(header) &&
           header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           header.vendorID == props.vendorID && header.deviceID == props.deviceID &&
           std::ranges::equal(header.pipelineCacheUUID, props.pipelineCacheUUID);
}

} // namespace

class PipelineShader {
public:
    const Pipelines* owner;
    VkShaderModule module;
    VkShaderStageFlagBits stage;
    std::span<const Descriptor> slots;
    std::span<const u32> words{};
};

namespace {

struct Key {
    const PipelineShader* first;
    const PipelineShader* fragment;
    u32 push_bytes;
    pipeline::State state;
    const PipelineShader* evaluation{};
    auto operator<=>(const Key&) const = default;
};

struct Product {
    explicit Product(const Device& owner) : device(owner) {}
    Pipeline View() const { return {pipeline, layout, sets, stages, spans ? &*spans : nullptr}; }
    ~Product() {
        const auto& api = device.Api();
        api.vkDestroyPipeline(device.Handle(), pipeline, nullptr);
        api.vkDestroyPipelineLayout(device.Handle(), layout, nullptr);
        for (auto set : sets) {
            api.vkDestroyDescriptorSetLayout(device.Handle(), set, nullptr);
        }
    }

    void MakeLayout(const Key& key, const PipelineShader* control) {
        const auto& limits = device.Caps().properties.limits;
        std::map<std::pair<u32, u32>, VkDescriptorSetLayoutBinding> slots;
        for (const auto* shader : {key.first, control, key.evaluation, key.fragment}) {
            if (!shader) {
                continue;
            }
            stages |= shader->stage;
            Counts counts;
            for (const auto& slot : shader->slots) {
                auto& binding = slots[{slot.set, slot.binding}];
                if (binding.stageFlags &&
                    (binding.descriptorType != slot.type || binding.descriptorCount != slot.count ||
                     (binding.stageFlags & shader->stage))) {
                    throw Error{"conflicting shader bindings", VK_ERROR_FEATURE_NOT_PRESENT};
                }
                binding = {slot.binding, slot.type, slot.count, binding.stageFlags | shader->stage, nullptr};
                counts.Add(binding);
            }
            counts.CheckStage(limits);
        }
        if (key.state.spans) {
            if (!slots.empty() && slots.rbegin()->first.first >= pipeline::SpanPlan::kStatusSet) {
                throw Error{"reserved span status set", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            spans = pipeline::InspectSpans(key.first->words, key.fragment->words);
            slots[{pipeline::SpanPlan::kStatusSet, 0}] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                                          VK_SHADER_STAGE_GEOMETRY_BIT, nullptr};
        }
        std::vector<std::vector<VkDescriptorSetLayoutBinding>> groups;
        Counts total;
        for (const auto& [location, slot] : slots) {
            groups.resize(location.first + 1);
            groups.back().push_back(slot);
            total.Add(slot);
        }
        if (total.uniform > limits.maxDescriptorSetUniformBuffers ||
            total.storage > limits.maxDescriptorSetStorageBuffers ||
            total.textures > limits.maxDescriptorSetSampledImages ||
            total.textures > limits.maxDescriptorSetSamplers ||
            total.images > limits.maxDescriptorSetStorageImages) {
            throw Error{"pipeline descriptor limits", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        sets.reserve(groups.size());
        for (const auto& group : groups) {
            VkDescriptorSetLayoutCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            info.bindingCount = static_cast<u32>(group.size());
            info.pBindings = group.data();
            sets.push_back(CreateHandle<VkDescriptorSetLayout>("pipeline set layout",
                                                               device.Api().vkCreateDescriptorSetLayout,
                                                               device.Handle(), &info, nullptr));
        }
        const VkPushConstantRange range{stages, 0, key.push_bytes};
        VkPipelineLayoutCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        info.setLayoutCount = static_cast<u32>(sets.size());
        info.pSetLayouts = sets.data();
        info.pushConstantRangeCount = key.push_bytes ? 1u : 0u;
        info.pPushConstantRanges = &range;
        layout = CreateHandle<VkPipelineLayout>("pipeline layout", device.Api().vkCreatePipelineLayout,
                                                device.Handle(), &info, nullptr);
    }

    const Device& device;
    std::vector<VkDescriptorSetLayout> sets;
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkShaderStageFlags stages{};
    std::optional<pipeline::SpanPlan> spans;
};

VkPipelineShaderStageCreateInfo StageInfo(const PipelineShader& shader) {
    VkPipelineShaderStageCreateInfo stage{};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = shader.stage;
    stage.module = shader.module;
    stage.pName = "main";
    return stage;
}

} // namespace

struct Pipelines::Cache {
    explicit Cache(const Device& owner) : device(owner) {}
    ~Cache() {
        entries.clear();
        for (auto& [source, shader] : shaders) {
            device.Api().vkDestroyShaderModule(device.Handle(), shader.module, nullptr);
        }
        device.Api().vkDestroyPipelineCache(device.Handle(), driver, nullptr);
    }

    const Device& device;
    VkPipelineCache driver{};
    std::shared_mutex driver_access;
    std::mutex mutex;
    std::map<Source, PipelineShader> shaders;
    std::map<Key, std::shared_future<std::unique_ptr<Product>>> entries;
    PipelineStats stats;

    const PipelineShader* Intern(const Pipelines* owner, Source source) {
        const std::lock_guard lock{mutex};
        auto [it, inserted] = shaders.try_emplace(std::move(source));
        auto& shader = it->second;
        if (!shader.module) {
            VkShaderModuleCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            info.codeSize = it->first.words.size() * sizeof(u32);
            info.pCode = it->first.words.data();
            const auto module = CreateHandle<VkShaderModule>(
                "shader module", device.Api().vkCreateShaderModule, device.Handle(), &info, nullptr);
            shader = {owner, module, it->first.stage, it->first.slots, it->first.words};
            ++stats.shader_modules;
        }
        return &shader;
    }

    std::unique_ptr<Product> Build(const Key& key) {
        auto result = std::make_unique<Product>(device);
        if (key.fragment) {
            pipeline::CheckVertexInputs(key.first->words, key.state.inputs);
            if (key.state.alpha_test != Compare::Always) {
                pipeline::CheckAlphaTest(key.fragment->words, key.push_bytes);
            }
        }
        pipeline::CheckFormats(device, key.state);
        const PipelineShader* control{};
        if (key.evaluation) {
            const auto points = key.state.patch_control_points;
            const auto locations =
                pipeline::PatchLocations(device.Caps().properties.limits, points, key.first->words,
                                         key.evaluation->words, key.fragment->words);
            control = Intern(
                key.first->owner,
                {VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, pipeline::ControlShader(points, locations), {}});
        }
        result->MakeLayout(key, control);
        const auto* geometry =
            key.state.spans
                ? Intern(key.first->owner, {VK_SHADER_STAGE_GEOMETRY_BIT, pipeline::SpanShader(device), {}})
                : nullptr;
        VkPipelineCreationFeedback feedback{};
        VkPipelineCreationFeedbackCreateInfo report{};
        report.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO;
        report.pPipelineCreationFeedback = &feedback;
        const std::shared_lock access{driver_access};
        static std::mutex compiler;
        std::unique_lock serial{compiler, std::defer_lock};
        if (device.Policy().Applies("vkCreateGraphicsPipelines")) {
            serial.lock();
        }
        {
            const std::lock_guard lock{mutex};
            ++stats.pipeline_calls;
        }
        if (geometry) {
            result->pipeline =
                pipeline::CreateSpans(device, driver, result->layout, key.state, StageInfo(*key.first),
                                      StageInfo(*geometry), StageInfo(*key.fragment), report);
        } else if (key.fragment) {
            std::array<VkPipelineShaderStageCreateInfo, 4> stages;
            std::size_t count{};
            const u32 comparison = std::to_underlying(key.state.alpha_test);
            constexpr VkSpecializationMapEntry entry{pipeline::kAlphaSpecId, 0, sizeof(comparison)};
            const VkSpecializationInfo alpha{1, &entry, sizeof(comparison), &comparison};
            const auto* fragment = key.state.discard ? nullptr : key.fragment;
            for (const auto* shader : {key.first, control, key.evaluation, fragment}) {
                if (shader) {
                    auto& stage = stages[count++];
                    stage = StageInfo(*shader);
                    if (shader == fragment && key.state.alpha_test != Compare::Always) {
                        stage.pSpecializationInfo = &alpha;
                    }
                }
            }
            result->pipeline = pipeline::CreateGraphics(device, driver, result->layout, key.state,
                                                        {stages.data(), count}, report);
        } else {
            VkComputePipelineCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            info.pNext = &report;
            info.stage = StageInfo(*key.first);
            info.layout = result->layout;
            result->pipeline =
                CreateHandle<VkPipeline>("compute pipeline", device.Api().vkCreateComputePipelines,
                                         device.Handle(), driver, 1u, &info, nullptr);
        }
        if (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) {
            const std::lock_guard lock{mutex};
            ++stats.valid_feedback;
            if (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) {
                ++stats.driver_cache_hits;
            }
        }
        return result;
    }

    Pipeline Get(Key key, const Bindings& bindings) {
        const auto bytes = bindings.push_constants.size();
        if (bytes % 4 || bytes > device.Caps().properties.limits.maxPushConstantsSize ||
            (key.fragment && bytes > 128 && device.Policy().Applies("maxPushConstantsSize"))) {
            throw Error{"push constant range", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        key.push_bytes = static_cast<u32>(bytes);
        std::unique_lock lock{mutex};
        if (auto it = entries.find(key); it != entries.end()) {
            auto ready = it->second;
            ++stats.lookups_reused;
            if (ready.wait_for(std::chrono::seconds::zero()) != std::future_status::ready) {
                ++stats.pending_joins;
            }
            lock.unlock();
            return ready.get()->View();
        }
        std::promise<std::unique_ptr<Product>> promise;
        const auto it = entries.emplace(std::move(key), promise.get_future().share()).first;
        lock.unlock();
        try {
            auto built = Build(it->first);
            const auto view = built->View();
            promise.set_value(std::move(built));
            return view;
        } catch (...) {
            lock.lock();
            entries.erase(it);
            promise.set_exception(std::current_exception());
            throw;
        }
    }
};

Pipelines::Pipelines(const Device& device) : cache(std::make_unique<Cache>(device)) {}
Pipelines::~Pipelines() = default;

std::expected<std::unique_ptr<Pipelines>, Error> Pipelines::Open(const Device& device,
                                                                 std::span<const std::byte> initial) try {
    std::unique_ptr<Pipelines> result{new Pipelines(device)};
    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    if (Compatible(device, initial)) {
        info.initialDataSize = initial.size();
        info.pInitialData = initial.data();
    }
    result->cache->driver = CreateHandle<VkPipelineCache>(
        "pipeline cache", device.Api().vkCreatePipelineCache, device.Handle(), &info, nullptr);
    return result;
} catch (Error error) {
    return std::unexpected(error);
}

std::optional<shader::HostCaps> Pipelines::ShaderCaps(shader::Stage stage) const {
    const auto flag = StageFlag(stage);
    if (!flag ||
        (stage == shader::Stage::TessEvaluation && (!cache->device.Caps().features.tessellationShader ||
                                                    cache->device.Policy().Applies("tessellationShader")))) {
        return std::nullopt;
    }
    return cache->device.Caps().ShaderCaps(*flag);
}

std::expected<const PipelineShader*, Error> Pipelines::Import(shader::Stage stage,
                                                              const shader::HostCaps& caps,
                                                              const shader::Translated& translated) try {
    const auto& device = cache->device;
    const auto flag = StageFlag(stage);
    const auto available = ShaderCaps(stage);
    if (!flag || !available) {
        throw Error{"unsupported pipeline stage", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    if (caps != *available) {
        throw Error{"shader capabilities mismatch", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    if (!pipeline::HasMain(translated.spirv, *flag, device.Caps())) {
        throw Error{"missing SPIR-V stage entry point", VK_ERROR_INITIALIZATION_FAILED};
    }
    Source source{*flag, translated.spirv, {}};
    for (const auto& resource : translated.resources) {
        source.slots.push_back(Describe(device, resource));
    }
    std::ranges::sort(source.slots);
    return cache->Intern(this, std::move(source));
} catch (Error error) {
    return std::unexpected(error);
}

std::expected<Pipeline, Error> Pipelines::Graphics(const PipelineShader& vertex,
                                                   const PipelineShader& fragment, const DrawState& state,
                                                   Topology topology, const PipelineShader* evaluation) try {
    if (vertex.owner != this || fragment.owner != this || vertex.stage != VK_SHADER_STAGE_VERTEX_BIT ||
        fragment.stage != VK_SHADER_STAGE_FRAGMENT_BIT ||
        (topology == Topology::Patches) != bool(evaluation) ||
        (evaluation &&
         (evaluation->owner != this || evaluation->stage != VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT ||
          state.bindings.push_constants.size() < 80))) {
        throw Error{"graphics stages", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    return cache->Get(
        {&vertex, &fragment, 0, pipeline::Describe(cache->device.Caps(), state, topology), evaluation},
        state.bindings);
} catch (Error error) {
    return std::unexpected(error);
}

std::expected<Pipeline, Error> Pipelines::Compute(const PipelineShader& compute,
                                                  const Bindings& bindings) try {
    if (compute.owner != this || compute.stage != VK_SHADER_STAGE_COMPUTE_BIT) {
        throw Error{"compute stage", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    return cache->Get({&compute, nullptr, 0, {}}, bindings);
} catch (Error error) {
    return std::unexpected(error);
}

PipelineStats Pipelines::Stats() const {
    const std::lock_guard lock{cache->mutex};
    return cache->stats;
}

std::expected<std::vector<std::byte>, Error> Pipelines::Snapshot() const try {
    const std::unique_lock lock{cache->driver_access};
    const auto& device = cache->device;
    const auto get = device.Api().vkGetPipelineCacheData;
    std::size_t size{};
    Check(get(device.Handle(), cache->driver, &size, nullptr), "pipeline cache size");
    std::vector<std::byte> data(size);
    Check(get(device.Handle(), cache->driver, &size, data.data()), "pipeline cache data");
    data.resize(size);
    return data;
} catch (Error error) {
    return std::unexpected(error);
}

} // namespace lichii::gpu::vk
