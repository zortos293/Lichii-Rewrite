#pragma once

#include <memory>

#include "gpu/nvn/recorder/recorder.hpp"
#include "gpu/renderer.hpp"

namespace lichii::gpu::nvn {

struct DescriptorPools {
    std::optional<DescriptorRange> textures, samplers;
};

struct ReportTarget {
    Memory memory;
    u64 address;
};

struct CounterData {
    u64 value, ticks;
};

constexpr u64 GraphicsTicks(u64 ns) {
    return ns / 625 * 384 + ns % 625 * 384 / 625;
}

constexpr u64 Nanoseconds(u64 ticks) {
    return ticks / 384 * 625 + ticks % 384 * 625 / 384;
}

class Resources {
public:
    virtual ~Resources() = default;
    virtual std::optional<u64> Address(PoolId) const { return {}; }
    virtual std::optional<Pinned<BufferRange>> Buffer(u64 address, u64 size) = 0;
    virtual std::optional<Pinned<BufferRange>> IndexRange(u64) { return {}; }
    virtual std::optional<ReportTarget> ReportAddress(BufferRange) const { return {}; }
    virtual bool IsVirtual(u64, u64) const { return false; }
    virtual bool ValidTextureHandle(u64 handle) const { return (handle >> 32) == 0; }
    virtual std::optional<Pinned<SampledImage>> Texture(u64 handle, const DescriptorPools& pools) = 0;
    virtual std::optional<NullSampledImage> UnboundTexture(const DescriptorPools&) { return {}; }
    virtual std::optional<Pinned<BufferRange>> Upload(std::span<const std::byte> bytes) = 0;
    virtual u64 Generation(BufferRange range) = 0;
    virtual void Written(BufferRange range) = 0;
};

enum class ResourceKind { Uniform, Storage, Texture, DriverHandles, ResolutionScale };

inline constexpr std::array<f32, 4> kNativeResolutionScale{1, 1, 1, 0};
inline constexpr u32 kHandleOffset = 32, kHandleSlots = 32;
inline constexpr u32 kHandleBytes = kHandleOffset + kHandleSlots * sizeof(u64);

struct Slot {
    ResourceKind kind;
    i32 stage, index;
    auto operator<=>(const Slot&) const = default;
};

struct Descriptor {
    Slot slot;
    u32 set, binding, element{};
    bool written{};
    u32 bytes{};
    std::optional<i32> sampler_slot{};
    bool operator==(const Descriptor&) const = default;
};

struct Pipeline {
    Program program;
    std::span<const Descriptor> descriptors{};
    std::span<const std::byte> push_constants{};
    u32 push_bytes{};
};

inline constexpr u32 kGraphicsPushBytes = 128;
using GraphicsPair = std::array<ShaderHash, 2>;
using GraphicsShaders = std::variant<GraphicsPair, std::array<ShaderHash, 3>>;

inline std::span<const ShaderHash> Hashes(const GraphicsShaders& shaders) {
    return std::visit([](const auto& stages) -> std::span<const ShaderHash> { return stages; }, shaders);
}

struct Inputs {
    std::span<const Submission> waits{};
    std::optional<Pipeline> graphics{}, compute{};
    std::optional<Pinned<ImageView>> depth{};
    std::optional<Pinned<ColorTarget>> color{};
    std::optional<Viewport> viewport{};
    std::function<std::optional<ProgramKey>(const GraphicsShaders&)> register_graphics{};
    std::function<std::optional<ShaderHash>(ShaderHash, shader::ViewportSwizzle, bool)>
        specialize_pre_raster{};
    std::function<std::span<const Descriptor>(ShaderHash)> graphics_layout{};
    bool near_zero{}, upper_left{};
};

enum class ReplayError {
    InvalidQueue,
    InvalidWait,
    InvalidHandle,
    InvalidMemory,
    InvalidCommand,
    MissingResource,
    LimitExceeded
};

class Replay {
public:
    Replay(Renderer& renderer, Resources& resources);
    ~Replay();
    Replay(const Replay&) = delete;
    Replay& operator=(const Replay&) = delete;

    [[nodiscard]] bool Open(QueueId queue, SyncpointId point, bool upper_left = true);
    [[nodiscard]] bool Close(QueueId queue);
    [[nodiscard]] std::expected<Submission, ReplayError>
    Submit(QueueId queue, const Recorder& recorder, std::span<const Handle> handles, Inputs inputs = {});
    std::size_t Pump();
    [[nodiscard]] bool Complete(Submission submission);
    [[nodiscard]] bool Finished(Submission submission) const;
    [[nodiscard]] bool Failed() const { return failed_; }

private:
    struct Queue;
    Renderer& renderer_;
    Resources& resources_;
    std::map<QueueId, Queue> queues_;
    bool failed_{};
};

} // namespace lichii::gpu::nvn
