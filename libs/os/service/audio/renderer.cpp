#include "os/service/audio/services.hpp"

#include "os/audio/renderer.hpp"

namespace lichii::os::service::audio {
namespace {
using Parameters = api::AudioRendererParameterInternal;
using DeviceRef = std::shared_ptr<api::IAudioDevice>;
using RendererRef = std::shared_ptr<api::IAudioRenderer>;

dsp::Config Configure(const Parameters& p) {
    return {p.revision, p.voice_count, p.effect_count, p.sub_mix_count + 1, p.mix_buffer_count, p.sink_count};
}

class Renderer final : public api::IAudioRenderer, public dsp::Source {
public:
    Renderer(const Parameters& params, Ref<TransferMemory> work)
        : work_(std::move(work)), params_(params), graph_(Configure(params)) {}

    Result GetSampleRate(u32& rate) override {
        rate = params_.sample_rate;
        return kSuccess;
    }
    Result GetSampleCount(u32& count) override {
        count = params_.sample_count;
        return kSuccess;
    }
    Result GetMixBufferCount(u32& count) override {
        count = params_.mix_buffer_count;
        return kSuccess;
    }
    Result GetState(u32& state) override {
        std::lock_guard lock(mutex_);
        state = !playing_;
        return kSuccess;
    }
    Result RequestUpdate(InBuffer<u8> input, OutBuffer<u8> output, OutBuffer<u8>) override {
        std::lock_guard lock(mutex_);
        const auto rc = graph_.Update(work_->Owner().Memory(), input.Bytes(), output.Bytes());
        if (rc.Ok()) {
            event_->Clear();
        }
        return rc;
    }
    Result RequestUpdateAuto(InBuffer<u8> input, OutBuffer<u8> output, OutBuffer<u8> perf) override {
        return RequestUpdate(input, output, perf);
    }
    Result Start() override {
        std::lock_guard lock(mutex_);
        playing_ = true;
        return kSuccess;
    }
    Result Stop() override {
        std::lock_guard lock(mutex_);
        playing_ = false;
        return kSuccess;
    }
    Result QuerySystemEvent(Ref<Event>& event) override {
        event = event_;
        return kSuccess;
    }
    Result SetRenderingTimeLimit(u32 percent) override {
        if (percent > 100 || !percent) {
            return errors::kOperationFailed;
        }
        limit_ = percent;
        return kSuccess;
    }
    Result GetRenderingTimeLimit(u32& percent) override {
        percent = limit_;
        return kSuccess;
    }
    Result SetVoiceDropParameter(f32 parameter) override {
        if (!(parameter >= 0 && parameter <= 1)) {
            return errors::kOperationFailed;
        }
        drop_ = parameter;
        return kSuccess;
    }
    Result GetVoiceDropParameter(f32& parameter) override {
        parameter = drop_;
        return kSuccess;
    }
    Result ExecuteAudioRendererRendering() override {
        return Unsupported("nn::audio::detail::IAudioRenderer::ExecuteAudioRendererRendering");
    }
    bool Render(dsp::Block& mix) override {
        std::lock_guard lock(mutex_);
        if (playing_) {
            graph_.Render(mix);
            event_->Signal();
        }
        return playing_;
    }

private:
    Ref<TransferMemory> work_;
    Parameters params_;
    dsp::Renderer graph_;
    Ref<Event> event_ = MakeRef<Event>();
    std::mutex mutex_;
    bool playing_ = false;
    std::atomic<u32> limit_{100};
    std::atomic<f32> drop_{1};
};

class Manager final : public api::IAudioRendererManager {
public:
    Manager(Process& owner, std::shared_ptr<dsp::Mixer> mixer) : owner_(&owner), mixer_(std::move(mixer)) {}

    Result GetWorkBufferSize(const Parameters& p, u64& size) override {
        if ((p.revision & 0xffffff) != 0x564552 || p.revision < 0x34564552 || p.revision > 0x3f564552) {
            return errors::kInvalidRevision;
        }
        if (p.sample_rate != 48000 || p.sample_count != dsp::kFrames || p.execution_mode ||
            p.rendering_device || p.splitter_count || p.splitter_send_channel_count ||
            p.performance_frame_count || p.external_context_size) {
            return Unsupported("nn::audio::detail::IAudioRendererManager::GetWorkBufferSize");
        }
        if (!p.voice_count || p.voice_count > 1024 || !p.mix_buffer_count || p.mix_buffer_count > 256 ||
            p.sub_mix_count >= 256 || !p.sink_count || p.sink_count > 256 || p.effect_count > 256) {
            return errors::kInvalidUpdateInfo;
        }
        size = Configure(p).WorkSize();
        return kSuccess;
    }
    Result OpenAudioRenderer(const Parameters& p, u64 size, AppletResourceUserId, Ref<TransferMemory> work,
                             Ref<Process> process, RendererRef& out) override {
        u64 required;
        if (auto rc = GetWorkBufferSize(p, required); !rc.Ok()) {
            return rc;
        }
        if (process != owner_ || !work || &work->Owner() != owner_.Get()) {
            return errors::kInvalidHandle;
        }
        if (size < required || size > work->Size()) {
            return errors::kInsufficientBuffer;
        }
        auto renderer = std::make_shared<Renderer>(p, std::move(work));
        if (!mixer_->Add(renderer)) {
            return errors::kTooManyOpen;
        }
        out = std::move(renderer);
        return kSuccess;
    }
    Result OpenAudioRendererForManualExecution(const Parameters&, u64, Ref<Process>, u64,
                                               AppletResourceUserId, RendererRef&) override {
        return Unsupported("nn::audio::detail::IAudioRendererManager::OpenAudioRendererForManualExecution");
    }
    Result GetAudioDeviceService(nn::applet::AppletResourceUserId, DeviceRef& out) override {
        out = Device(mixer_);
        return kSuccess;
    }
    Result GetAudioDeviceServiceWithRevisionInfo(nn::applet::AppletResourceUserId id, u32,
                                                 DeviceRef& out) override {
        return GetAudioDeviceService(id, out);
    }

private:
    Ref<Process> owner_;
    std::shared_ptr<dsp::Mixer> mixer_;
};

} // namespace

std::shared_ptr<api::IAudioRendererManager> RendererManager(Process& client,
                                                            std::shared_ptr<dsp::Mixer> mixer) {
    return std::make_shared<Manager>(client, std::move(mixer));
}

} // namespace lichii::os::service::audio
