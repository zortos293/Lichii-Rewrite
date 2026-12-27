#pragma once

#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <unordered_set>
#include <variant>
#include <vector>

#include "gpu/draw_state/draw_state.hpp"
#include "gpu/nvn/api/abi.hpp"
#include "gpu/nvn/objects/objects.hpp"
#include "gpu/shader/translator.hpp"

namespace lichii::gpu::nvn {

enum class Handle : u64 {};

template <class T>
struct Pinned {
    T value;
    std::shared_ptr<const void> owner;
};

struct SetRenderTargets {
    Pinned<ImageView> color;
    std::optional<Pinned<ImageView>> depth{};
};
enum class DiscardTarget { Color, DepthStencil };
struct SetViewport {
    f32 x, y, width, height;
    bool plural{};
};
struct SetScissor {
    Rect rect;
};
struct ClearTexture {
    Pinned<ImageRegion> image;
    gpu::ClearColor color;
};
struct ClearBuffer {
    u64 address, size;
    u32 word;
};
struct SetCopyStride {
    enum class Kind { Row, Image };
    Kind kind;
    u32 bytes;
};
struct CopyBuffers {
    u64 source, destination, size;
};
struct CopyBufferImage {
    enum class Direction { Upload, Readback };
    Direction direction;
    u64 buffer;
    Pinned<ImageRegion> image;
    bool mirror_y;
};
struct CopyImages {
    Pinned<ImageRegion> source, destination;
    bool mirror_x, mirror_y;
};
struct DrawTexture {
    u64 handle;
    std::array<f32, 4> destination, source;
};
struct SetPointSize {
    f32 size;
};
struct SetLineWidth {
    f32 width;
};
struct DrawArrays {
    i32 primitive, first, count;
};
struct DrawElements {
    i32 primitive, index_type, count;
    u64 index_buffer;
};
struct DrawElementsBaseVertex {
    i32 primitive, index_type, count, base_vertex;
    u64 index_buffer;
};
struct DrawArraysInstanced {
    DrawArrays draw;
    i32 base_instance, instances;
};
struct DrawElementsInstanced {
    DrawElementsBaseVertex draw;
    i32 base_instance, instances;
};
struct DrawIndirect {
    struct Indices {
        i32 type;
        u64 address;
    };
    struct Count {
        u64 address;
        i32 max;
        i64 stride;
    };
    i32 primitive;
    u64 arguments;
    std::optional<Indices> indices{};
    std::optional<Count> count{};
};
struct SetPrimitiveRestart {
    std::optional<u32> index;
};
struct SetRenderEnable {
    bool enabled;
};
struct SetRenderCondition {
    u64 address;
    bool equal;
};
struct DispatchCompute {
    i32 x, y, z;
};
struct Barrier {
    i32 bits;
};
struct ResolveDepthBuffer {};
struct ZCullTransfer {
    enum Operation { Save, Restore };
    Operation operation;
    u64 address, size;

    static constexpr u32 kTile = 32;
    static constexpr u64 Tiles(u32 extent) { return (u64{extent} + kTile - 1) / kTile; }
    static constexpr u64 Capacity(u32 width, u32 height, u32 depth = 1) {
        return 0xe0 + 0x20 * Tiles(width) * Tiles(height) * depth;
    }
};
struct ResetSamples {};
enum class Counter : u32 { Timestamp, SamplesPassed };
struct Report {
    u64 address;
    std::variant<Counter, u32> source;
};
struct Sync {
    struct Available {};
    u64 id;
    std::variant<std::monostate, Available, Submission> fence;
};
struct SyncCommand {
    enum class Kind { Fence, Wait };
    Kind kind;
    u64 address, id;
};
struct EventWord {
    Memory memory;
    Pinned<u64> address;

    [[nodiscard]] std::optional<u32> Read() const { return memory.Read<u32>(address.value); }
    [[nodiscard]] bool Signal(bool add, u32 value) const;
};
struct PoolEvent {
    u64 serial, pool;
    PoolId id;
    i64 offset;
    EventWord word;
};
struct EventCommand {
    enum class Kind { Write, Add, Equal, GreaterEqualWrap };
    Kind kind;
    u64 address, serial;
    u32 value;
};
struct ClearDepthStencil {
    f32 depth;
    bool depth_mask;
    i32 stencil, stencil_mask;
};
struct SetViewportSwizzle {
    shader::ViewportSwizzle axes;
};
struct SetPatchSize {
    u32 points;
};
struct SetInnerLevels {
    std::array<f32, 2> values;
};
struct SetOuterLevels {
    std::array<f32, 4> values;
};
inline constexpr u32 kEvaluationStage = 4;
inline constexpr u32 kGraphicsStageMask = 3 | (1u << kEvaluationStage);
using GraphicsStages = std::array<std::optional<ShaderHash>, kEvaluationStage + 1>;
struct BindProgram {
    u32 mask;
    GraphicsStages stages{};
    u32 feedback_stride{};
};
struct BindTexture {
    i32 stage, slot;
    u64 handle;
};
enum class DescriptorKind { Texture, Sampler };
struct DescriptorRange {
    u64 serial;
    PoolId pool;
    u32 offset, count;
};
struct SetDescriptorPool {
    DescriptorKind kind;
    u64 address, serial;
};
struct BindBuffer {
    i32 stage, index;
    u64 address, size;
    bool storage;
    bool plural{};
};
struct BindTextures {
    i32 stage, first;
    std::vector<u64> handles;
};
struct DeferredBindings {
    i32 stage, first;
    bool textures;
    GuestRange source;
};
struct BindCoverage {
    std::optional<std::array<u8, 16>> values;
};
struct SetScratch {
    PoolId pool;
    u64 offset, size;
};
struct BindBlend {
    BlendEquation color, alpha;
};
struct BindColor {
    bool blend;
    Compare alpha_test;
};
struct SetAlphaRef {
    f32 reference;
};
struct SetBlendColor {
    std::array<f32, 4> rgba;
};
struct BindChannelMask {
    u8 mask;
};
struct BindMultisample {
    bool alpha_to_coverage;
    bool enabled;
    u32 samples;
};
struct SetRasterizerDiscard {
    bool enabled;
};
struct SetDepthClamp {
    bool enabled;
};
struct SetProvokingVertex {
    ProvokingVertex mode;
};
struct BindPolygon {
    PolygonMode polygon;
    Cull cull;
    bool clockwise;
    bool offset;
};
struct SetPolygonOffsetClamp {
    f32 factor, units, clamp;
};
struct SetSampleMask {
    u32 mask;
};
struct SetStencil {
    enum class Field { CompareMask, WriteMask, Reference };
    Field field;
    u8 faces, value;
};
struct BindDepthStencil {
    DepthStencil state;
};
struct SetViewportDepthRange {
    std::array<f32, 2> range;
};
struct SetDepthBounds {
    std::optional<std::array<f32, 2>> bounds;
};
struct SetConservative {
    bool enabled;
};
struct SetDilation {
    Dilation dilation;
};
struct SetSubpixelBias {
    SubpixelBias bias;
};
struct BindAttributes {
    std::vector<Attribute> attributes;
};
struct StreamLayout {
    u32 stride, divisor;
};
struct BindStreams {
    std::vector<StreamLayout> streams;
};
struct VertexRange {
    u64 address, size;
};
struct BindFeedback {
    VertexRange range;
};
enum class FeedbackStep { Begin, Pause, Resume, End };
struct FeedbackControl {
    FeedbackStep step;
    u64 address;
};
struct DrawFeedback {
    i32 primitive;
    u64 address;
};
struct BindVertexBuffers {
    u32 first;
    std::vector<VertexRange> ranges;
    bool single;
};
struct UpdateUniform {
    u64 destination;
    std::vector<std::byte> data;
};
struct Call {
    Handle target;
};
using Command = std::variant<
    DrawArrays, DrawElementsBaseVertex, DispatchCompute, Barrier, ClearDepthStencil, BindCoverage, SetScratch,
    BindTextures, DeferredBindings, BindTexture, BindBuffer, UpdateUniform, Call, SetRenderTargets,
    DiscardTarget, SetViewport, SetScissor, gpu::ClearColor, SetCopyStride, CopyBuffers, CopyBufferImage,
    CopyImages, DrawTexture, SyncCommand, EventCommand, BindBlend, BindColor, BindChannelMask,
    BindMultisample, BindPolygon, BindDepthStencil, BindAttributes, BindStreams, BindVertexBuffers,
    SetDescriptorPool, BindProgram, DrawElements, DrawArraysInstanced, DrawElementsInstanced, DrawIndirect,
    SetPrimitiveRestart, ResetSamples, Report, BindFeedback, FeedbackControl, DrawFeedback, SetRenderEnable,
    SetRenderCondition, ClearTexture, ClearBuffer, SetViewportDepthRange, SetDepthBounds, SetPointSize,
    SetLineWidth, SetRasterizerDiscard, SetDepthClamp, SetProvokingVertex, SetViewportSwizzle,
    ResolveDepthBuffer, SetPolygonOffsetClamp, SetSampleMask, SetStencil, SetAlphaRef, SetBlendColor,
    SetConservative, SetDilation, SetSubpixelBias, SetPatchSize, SetInnerLevels, SetOuterLevels,
    ZCullTransfer>;

enum class Error {
    UnknownFunction,
    Unsupported,
    ShortStack,
    InvalidMemory,
    InvalidObject,
    InvalidState,
    InvalidHandle,
    LimitExceeded
};
using Result = std::expected<u64, Error>;
using ImageResolver = std::function<std::expected<Pinned<ImageView>, Error>(u64 texture, u64 view)>;
using SyncResolver = std::function<Sync*(u64 address)>;
using EventResolver = std::function<const PoolEvent*(u64 address)>;
using DescriptorResolver = std::function<std::optional<DescriptorRange>(DescriptorKind, u64 address)>;
using ProgramResolver = std::function<std::expected<BindProgram, Error>(u64 address, i32 stages)>;
using SubroutineCheck = std::function<std::expected<void, Error>(u64 program, u32 stage)>;

struct SnapshotBudget {
    std::size_t commands, upload_bytes;

    [[nodiscard]] bool Charge(std::size_t count, std::size_t bytes) {
        if (count > commands || bytes > upload_bytes) {
            return false;
        }
        commands -= count;
        upload_bytes -= bytes;
        return true;
    }
};

enum class Event : u32 { Command = 0, Control = 1 };
struct Request {
    u64 callback, buffer, data;
    Event event;
    u64 minimum;
};
using Refill = std::function<void(Request)>;
struct GuestRefill {
    std::optional<Request> request;
};
using RefillHandler = std::variant<Refill, GuestRefill>;

class Recorder {
public:
    explicit Recorder(Memory memory, RefillHandler refill = {}, ImageResolver image = {},
                      SyncResolver sync = {}, EventResolver event = {}, DescriptorResolver descriptors = {},
                      ProgramResolver program = {}, SubroutineCheck subroutines = {})
        : memory_{memory}, pools_{memory}, refill_{std::move(refill)}, image_{std::move(image)},
          sync_{std::move(sync)}, event_{std::move(event)}, descriptors_{std::move(descriptors)},
          program_{std::move(program)}, subroutines_{std::move(subroutines)} {}

    template <class Word>
    [[nodiscard]] Result Invoke(std::string_view name, const Frame<Word>& frame);
    [[nodiscard]] std::expected<void, Error> InvokeA64(Function fn, Frame<u64>& frame);
    [[nodiscard]] Result ResumeRecording(u64 address);
    [[nodiscard]] std::optional<Request> TakeCallback();
    [[nodiscard]] std::expected<std::vector<Command>, Error> Snapshot(Handle handle) const;
    [[nodiscard]] std::expected<std::vector<Command>, Error> Snapshot(Handle handle,
                                                                      SnapshotBudget& remaining) const;
    [[nodiscard]] const Pool* FindPool(u64 address) const { return pools_.Find(address); }
    [[nodiscard]] std::span<const std::byte> ReadBindings(const DeferredBindings& bind) const {
        return bind.source.size ? memory_.ReadBytes(bind.source) : std::span<const std::byte>{};
    }
    [[nodiscard]] Sync* FindSync(u64 address) const { return sync_ ? sync_(address) : nullptr; }
    [[nodiscard]] const PoolEvent* FindEvent(u64 address) const { return event_ ? event_(address) : nullptr; }
    [[nodiscard]] std::optional<DescriptorRange> FindDescriptors(DescriptorKind kind, u64 address) const {
        return descriptors_ ? descriptors_(kind, address) : std::nullopt;
    }
    [[nodiscard]] bool HasBuffers() const { return !buffers_.empty(); }
    void RetireLists() {
        occupied_.clear();
        lists_.clear();
    }

private:
    struct Window {
        GuestRange range{};
        u64 used{};
        bool callback{true};

        u64 Free() const { return used < range.size ? range.size - used : 0; }
    };
    struct GuestRecord {
        Function function;
        GuestRange bytes;
    };
    struct Recording {
        std::vector<std::variant<GuestRecord, Command>> records;
        std::vector<GuestRange> commands, controls;
        std::unordered_set<PoolId> images;
    };
    struct ControlEntry {
        u64 bytes, need;
    };
    struct RefillWork {
        std::vector<std::variant<ControlEntry, Command>> entries;
        std::size_t next{};
        bool closing{};
    };
    struct Open {
        Recording list;
        bool started{}, pending{}, block{}, spilled{}, overwritten{};
        std::unique_ptr<RefillWork> refill;
    };
    struct Buffer {
        u64 address, id, device;
        PoolId pool{};
        Window command{}, control{};
        u64 callback{}, data{};
        u32 row_stride{}, image_stride{};
        std::optional<Open> open{};
    };
    struct Reservation {
        u64 end;
        Handle handle;
    };

    template <class Binding>
    Result Execute(const Binding& args);
    template <class Word>
    Result Dispatch(Function fn, const Frame<Word>& frame, u64* x0);
    std::expected<Command, Error> ReadState(Function fn, u64 address, i32 count = 1, i32 first = 0) const;
    Result BindArray(Buffer& buffer, Function fn, i32 stage, i32 first, i32 count, u64 address);
    Result AddCommand(Buffer& buffer, u64 pool, i64 offset, u64 size);
    Result AddControl(Buffer& buffer, GuestRange range);
    bool Release(Handle handle);
    void Retire(GuestRange range);
    void Retire(const Pool& pool);
    void Charge(Window& window, std::vector<GuestRange>& ranges, u64 bytes);
    void Ask(Buffer& buffer, Event event, u64 required);
    void Control(Buffer& buffer, u64 bytes, u64 need = 0);
    void ChargeControl(Buffer& buffer, u64 bytes);
    void Flush(Buffer& buffer);
    Result Append(Buffer& buffer, Command command, bool copy = false);
    Result Store(Buffer& buffer, Command command, u64 size);
    Result End(Buffer& buffer);
    Result Close(Buffer& buffer);
    Result Lists(Buffer& buffer, u64 address, i32 count, bool copy);

    Memory memory_;
    Pools pools_;
    RefillHandler refill_;
    ImageResolver image_;
    SyncResolver sync_;
    EventResolver event_;
    DescriptorResolver descriptors_;
    ProgramResolver program_;
    SubroutineCheck subroutines_;
    u64 next_id_{1}, next_handle_{1};
    std::unordered_map<u64, Buffer> buffers_;
    std::unordered_map<Handle, Recording> lists_;
    std::map<u64, Reservation> occupied_;
    std::optional<u64> refilling_;
};

} // namespace lichii::gpu::nvn
