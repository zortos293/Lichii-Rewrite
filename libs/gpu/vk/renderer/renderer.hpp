#pragma once

#include "base/assert.hpp"
#include "gpu/renderer.hpp"
#include "gpu/vk/buffer/buffers.hpp"
#include "gpu/vk/renderer/descriptors.hpp"
#include "gpu/vk/renderer/feedback.hpp"

#include <chrono>
#include <deque>
#include <set>
#include <thread>

namespace lichii::gpu::vk {

class Target;
class HostBuffer;

class TimestampClock {
public:
    using Time = std::chrono::steady_clock::time_point;
    TimestampClock(u32 valid_bits, f32 period);
    [[nodiscard]] std::optional<u64> Read(u64 tick, Time submitted, Time completed);

private:
    u64 mask_;
    double period_;
    u64 elapsed_{}, last_tick_{};
    std::optional<Time> last_submission_;
};

class VulkanRenderer final : public Renderer, public memory::MappingObserver {
public:
    using CheckedMapping = std::function<std::span<std::byte>(GuestRange)>;
    static std::expected<std::unique_ptr<VulkanRenderer>, Error>
    Create(std::unique_ptr<Device> device, std::unique_ptr<memory::Tracker> tracker, CheckedMapping mapping);
    ~VulkanRenderer() override;
    VulkanRenderer(const VulkanRenderer&) = delete;
    VulkanRenderer& operator=(const VulkanRenderer&) = delete;

    [[nodiscard]] std::expected<std::optional<Submission>, Error> NextCompletion();
    [[nodiscard]] std::optional<BufferRange> Resolve(PoolId id, u64 offset, u64 size);
    [[nodiscard]] const std::optional<Error>& Failure() const { return failure_; }
    [[nodiscard]] std::optional<Presentation> LastPresent() const { return presented_; }
    [[nodiscard]] const Capabilities& Caps() const { return device_->Caps(); }
    [[nodiscard]] std::optional<shader::HostCaps> ShaderCaps(shader::Stage stage) const override;
    [[nodiscard]] std::expected<void, std::string> RegisterGraphics(Program program,
                                                                    const shader::Translated& vertex,
                                                                    const shader::Translated& fragment,
                                                                    u32 push_bytes) override;
    [[nodiscard]] std::expected<void, std::string>
    RegisterPatches(Program program, const shader::Translated& vertex, const shader::Translated& evaluation,
                    const shader::Translated& fragment, u32 push_bytes) override;
    [[nodiscard]] std::expected<void, Error>
    RegisterCompute(Program program, const shader::Translated& compute, u32 push_bytes);
    void Resize(VkExtent2D pixels);
    void PresentFramebuffer(std::span<const std::byte> bytes, Extent storage, u8 block_height_log2,
                            Rect crop);
    void BeginChange(GuestRange range) override;
    void EndChange(bool committed) override;
    [[nodiscard]] bool BeginCpu();
    void EndCpu();
    [[nodiscard]] bool WillWrite(GuestRange range);

    void Map(PoolId pool, GuestRange range) override;
    void LandWrites(GuestRange range) override;
    void WillRead(GuestRange range) override;
    void Unmap(GuestRange range) override;
    void Draw(const DrawState& state, const DrawCall& call) override;
    void Dispatch(const DispatchState& state) override;
    void Clear(const DrawState& state, const ClearCall& call) override;
    void Copy(const CopyCall& call) override;
    void Barrier(Submission submission, BarrierKind kind) override;
    void Wait(Submission submission, SyncpointId point, u64 value) override;
    void Signal(Submission submission, SyncpointId point, u64 value) override;
    void Submit(Submission submission) override;
    void Present(const PresentCall& call) override;
    [[nodiscard]] std::optional<u64> SamplesPassed(QueueId queue) override;
    [[nodiscard]] std::optional<u64> TimestampNanoseconds() override;
    std::expected<Capture, std::string> CaptureFrame(CaptureKind kind) override;
    void RejectShader(ShaderHash shader, bool reject) override;

private:
    VulkanRenderer(std::unique_ptr<Device> device, CheckedMapping mapping);
    void CheckOwner() const { LICHII_ASSERT(owner_ == std::this_thread::get_id()); }
    void Run(auto&& work) {
        CheckOwner();
        if (!failure_) {
            try {
                work();
            } catch (const Error& error) {
                failure_ = buffers_->Failure().value_or(error);
                device_->Api().vkDeviceWaitIdle(device_->Handle());
            }
        }
    }
    void Drain();
    void Begin();
    void BeginTarget(const ImageView& view, VkImageUsageFlags usage);
    void Send(VkCommandBuffer commands);
    void PresentTarget(Rect crop, u32 interval);
    void CreateQueries();
    u64 QueryResult(VkQueryPool pool);
    struct Stages {
        const PipelineShader* first;
        const PipelineShader* fragment;
        u32 push_bytes;
        std::vector<ShaderHash> hashes;
        DescriptorPlan descriptors{};
        u32 feedback_stride{};
        const PipelineShader* evaluation{};
    };
    std::expected<void, std::string> RegisterStages(Program program, const shader::Translated& vertex,
                                                    const shader::Translated* evaluation,
                                                    const shader::Translated& fragment, u32 push_bytes);
    const Stages& Lookup(const Bindings& bindings, bool graphics) const;
    void Bind(Pipeline pipeline, const Bindings& bindings, VkPipelineBindPoint point);
    void DrawIndirect(DrawState state, Topology topology, const Indirect& args);

    const std::thread::id owner_{std::this_thread::get_id()};
    std::unique_ptr<Device> device_;
    std::unique_ptr<Buffers> buffers_;
    std::unique_ptr<Pipelines> pipelines_;
    std::map<ProgramKey, Stages> programs_;
    Target null_sample_{*device_};
    std::unique_ptr<Descriptors> descriptors_;
    CheckedMapping mapping_;
    VkCommandPool pool_{};
    VkCommandBuffer commands_{};
    VkFence fence_{};
    bool pending_{};
    VkQueryPool occlusion_{}, timestamps_{};
    std::optional<QueueId> sample_queue_;
    std::map<QueueId, u64> samples_;
    std::optional<TimestampClock> clock_;
    std::unique_ptr<Target> target_, depth_target_, copy_source_;
    std::unique_ptr<HostBuffer> quad_indices_;
    std::optional<FeedbackCapture> feedback_;
    std::map<SyncpointId, u64> signals_;
    std::deque<Submission> issued_;
    std::map<QueueId, SubmissionId> completed_;
    std::optional<DisplayId> display_;
    std::optional<Error> failure_;
    std::optional<Presentation> presented_;
    VkExtent2D pixels_{};
    std::set<ShaderHash> rejected_;
};

} // namespace lichii::gpu::vk
