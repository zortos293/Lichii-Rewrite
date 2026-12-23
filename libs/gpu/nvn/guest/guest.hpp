#pragma once

#include "gpu/nvn/guest/program.hpp"
#include "gpu/nvn/guest/sampler.hpp"
#include "gpu/nvn/texture/texture.hpp"

namespace lichii::gpu::nvn {

inline constexpr i32 kMaxTextureDescriptors = 1 << 20, kMaxSamplerDescriptors = 1 << 12;

struct Wait {
    static constexpr u64 kTimeoutExpired = 2;
    Submission target;
    std::optional<u64> timeout_ns;
};

using Outcome = std::expected<std::optional<Wait>, Error>;

class WindowSystem {
public:
    virtual ~WindowSystem() = default;
    virtual std::optional<i32> ResolveWindow(Memory memory, u64 native) const = 0;
    virtual bool Present(i32 binder, const PresentCall& call) = 0;
};

class Guest {
public:
    static constexpr u32 kSvc = 0x4e56;
    [[nodiscard]] static std::span<const u32> Code();

    Guest(u64 code_base, u32 api55_minor, Memory memory, Renderer& renderer, Mappings& mappings,
          WindowSystem* display = nullptr);
    [[nodiscard]] u64 Bootstrap() const;
    [[nodiscard]] std::optional<Function> Trap(u64 next_pc, u32 svc) const;
    [[nodiscard]] Outcome Invoke(Function fn, Frame<u64>& frame, Inputs inputs = {});
    [[nodiscard]] u64 CallbackReturn() const;
    [[nodiscard]] std::optional<Request> TakeCallback() { return recorder_.TakeCallback(); }
    [[nodiscard]] Outcome ResumeRecording(Function fn, Frame<u64>& frame);
    [[nodiscard]] bool Resume(Wait wait, Frame<u64>& frame, bool expired) const;
    [[nodiscard]] std::expected<std::size_t, Error> Pump();
    [[nodiscard]] bool Complete(Submission submission);
    MappedResources& Storage() { return resources_; }
    [[nodiscard]] const GuestProgram* FindProgram(u64 address) const;
    [[nodiscard]] std::optional<Pinned<ImageView>> Image(u64 address) const {
        return textures_.Image(address);
    }

private:
    struct DeviceState {
        u64 address{};
        bool upper_left{};
        bool near_zero{};
    };
    struct Queue {
        QueueId id;
        std::optional<Submission> tail{};
    };
    struct Buffer {
        u64 serial, pool;
        Pinned<BufferRange> storage;
    };
    struct DescriptorPool {
        using Kind = DescriptorKind;
        struct Header {
            u64 serial;
            u32 offset;
            i32 count;
            bool operator==(const Header&) const = default;
        };
        static_assert(sizeof(Header) == 16);
        Header header;
        Kind kind;
        u64 pool;
        PoolId id;

        DescriptorRange Range() const {
            return {header.serial, id, header.offset, static_cast<u32>(header.count)};
        }
    };
    struct Window {
        struct Slot {
            Pinned<ImageView> image;
            bool acquired{};
        };
        u64 address, serial, native;
        i32 binder;
        std::vector<Slot> slots;
        u32 active, next{};
        Rect crop{};
        u32 interval{1};
        std::optional<PresentCall> pending{};
        u32 presenting{};
    };

    Outcome InvokeWindow(Function fn, Frame<u64>& frame);
    Outcome InvokeSampler(Function fn, Frame<u64>& frame);
    const Sampler* FindSampler(u64 address) const;
    std::expected<SamplerState, Error> ReadSamplerBuilder(u64 address) const;
    Outcome InvokeDescriptor(Function fn, Frame<u64>& frame);
    const DescriptorPool* FindDescriptors(DescriptorKind kind, u64 address, bool finalize = false) const;
    Result InitializeDescriptors(DescriptorPool::Kind kind, u64 address, u64 backing, i64 offset, i32 count);
    template <class Binding>
    Result DescriptorCall(const Binding& args);
    template <class Binding>
    Result SamplerCall(const Binding& args);
    template <class Binding>
    Outcome WindowCall(const Binding& args, Frame<u64>& frame);
    bool Present();
    u64 Address(Function fn) const;
    Result Lookup(u64 name) const;
    bool Device(u64 address) const;
    Queue* FindQueue(u64 address);
    Sync* FindSync(u64 address);
    const PoolEvent* FindEvent(u64 address) const;
    Result Submit(Queue& queue, std::span<const Handle> handles, Inputs inputs);
    std::expected<BindProgram, Error> BindGraphics(u64 address, i32 stages);
    std::optional<ShaderHash> SpecializePreRaster(ShaderHash base, shader::ViewportSwizzle axes, bool last);
    std::optional<ProgramKey> RegisterGraphics(const GraphicsShaders& shaders);
    template <class Binding>
    Outcome Execute(const Binding& args, Frame<u64>& frame, Inputs inputs);

    u64 code_base_;
    u32 api55_minor_;
    Memory memory_;
    Recorder recorder_;
    MappedResources resources_;
    Textures textures_{memory_, api55_minor_};
    Replay replay_;
    u32 next_debug_domain_{};
    DeviceState device_{};
    u32 device_generation_{1};
    u64 next_program_{1};
    std::unordered_map<u64, GuestProgram> programs_;
    Renderer& renderer_;
    std::unordered_map<ShaderHash, GraphicsModule> modules_;
    std::map<GraphicsShaders, ProgramKey> graphics_;
    std::unordered_map<u64, Sampler> samplers_;
    u64 next_descriptor_pool_{1};
    std::unordered_map<u64, DescriptorPool> descriptor_pools_;
    u64 next_buffer_{1};
    std::unordered_map<u64, Buffer> buffers_;
    u32 next_queue_{1};
    u64 next_sync_{1};
    std::unordered_map<u64, Queue> queues_;
    std::unordered_map<u64, Sync> syncs_;
    u64 next_event_{1};
    std::unordered_map<u64, PoolEvent> events_;
    WindowSystem* display_;
    u64 next_window_{1};
    std::optional<Window> window_;
    bool present_failed_{};
};

} // namespace lichii::gpu::nvn
