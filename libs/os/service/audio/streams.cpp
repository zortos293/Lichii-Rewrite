#include "os/service/audio/services.hpp"

#include <cmath>
#include <deque>

#include "os/kernel/memory/memory.hpp"

namespace lichii::os::service::audio {
namespace {

constexpr Name MakeName(std::string_view text) {
    Name name{};
    std::ranges::copy(text, name.bytes.begin());
    return name;
}
constexpr Name kOutput = MakeName("DeviceOut");
constexpr Name kSpeaker = MakeName("AudioBuiltInSpeakerOutput");

bool Matches(const Name& name, const Name& expected) {
    const auto end = std::ranges::find(expected.bytes, 0);
    return std::equal(expected.bytes.begin(), end + 1, name.bytes.begin());
}

class Out final : public api::IAudioOut, public dsp::Source {
    struct Buffer {
        u64 tag;
        std::unique_ptr<memory::Pins> pin;
        std::span<const u8> data;
    };

public:
    explicit Out(Ref<Process> process) : owner_(std::move(process)) {}

    Result GetAudioOutState(u32& state) override {
        std::lock_guard lock(mutex_);
        state = !playing_;
        return kSuccess;
    }
    Result Start() override {
        std::lock_guard lock(mutex_);
        if (playing_) {
            return errors::kOperationFailed;
        }
        playing_ = true;
        return kSuccess;
    }
    Result Stop() override {
        std::lock_guard lock(mutex_);
        if (playing_) {
            playing_ = false;
            Release(queue_.size());
        }
        return kSuccess;
    }
    Result AppendAudioOutBuffer(u64 tag, InBuffer<nn::audio::AudioOutBuffer> buffer) override {
        const auto info = buffer.Read();
        if (!info || !info->data_size || info->data_size % 4 || info->data_offset > info->buffer_capacity ||
            info->data_size > info->buffer_capacity - info->data_offset ||
            info->buffer > owner_->Memory().Size() ||
            info->data_offset > owner_->Memory().Size() - info->buffer) {
            return errors::kInsufficientBuffer;
        }
        std::lock_guard lock(mutex_);
        if (queue_.size() + released_.size() >= 32) {
            return errors::kBufferRingFull;
        }
        auto pin = std::make_unique<memory::Pins>(owner_->Memory());
        auto* data = pin->Access(info->buffer + info->data_offset, info->data_size, MemoryPermission::Read);
        if (!data) {
            return errors::kInsufficientBuffer;
        }
        queue_.push_back({tag, std::move(pin), {data, info->data_size}});
        return kSuccess;
    }
    Result AppendAudioOutBufferAuto(u64 tag, InBuffer<nn::audio::AudioOutBuffer> buffer) override {
        return AppendAudioOutBuffer(tag, buffer);
    }
    Result RegisterBufferEvent(Ref<Event>& event) override {
        event = event_;
        return kSuccess;
    }
    Result GetReleasedAudioOutBuffers(OutBuffer<u64> tags, u32& count) override {
        std::lock_guard lock(mutex_);
        count = 0;
        while (!released_.empty() && tags.Write(released_.front(), count)) {
            released_.pop_front();
            ++count;
        }
        if (released_.empty()) {
            event_->Clear();
        }
        return kSuccess;
    }
    Result GetReleasedAudioOutBuffersAuto(OutBuffer<u64> tags, u32& count) override {
        return GetReleasedAudioOutBuffers(tags, count);
    }
    Result ContainsAudioOutBuffer(u64 tag, bool& contains) override {
        std::lock_guard lock(mutex_);
        contains = std::ranges::contains(queue_, tag, &Buffer::tag);
        return kSuccess;
    }
    Result GetAudioOutBufferCount(u32& count) override {
        std::lock_guard lock(mutex_);
        count = static_cast<u32>(queue_.size());
        return kSuccess;
    }
    Result GetAudioOutPlayedSampleCount(u64& count) override {
        std::lock_guard lock(mutex_);
        count = played_;
        return kSuccess;
    }
    Result FlushAudioOutBuffers(bool& released) override {
        std::lock_guard lock(mutex_);
        released = playing_ && !queue_.empty();
        if (released) {
            Release(queue_.size());
        }
        return kSuccess;
    }
    Result SetAudioOutVolume(f32 volume) override {
        if (!std::isfinite(volume)) {
            return errors::kOperationFailed;
        }
        std::lock_guard lock(mutex_);
        volume_ = volume;
        return kSuccess;
    }
    Result GetAudioOutVolume(f32& volume) override {
        std::lock_guard lock(mutex_);
        volume = volume_;
        return kSuccess;
    }
    bool Render(dsp::Block& mix) override {
        std::lock_guard lock(mutex_);
        if (!playing_) {
            return false;
        }
        std::size_t pos = 0;
        while (!queue_.empty() && pos < mix.size()) {
            auto& data = queue_.front().data;
            const auto n = std::min(mix.size() - pos, data.size() / sizeof(i16));
            for (std::size_t i = 0; i < n; ++i) {
                i16 sample;
                std::memcpy(&sample, data.data() + i * sizeof(i16), sizeof(i16));
                mix[pos++] += volume_ * sample;
            }
            played_ += n / 2;
            data = data.subspan(n * sizeof(i16));
            if (data.empty()) {
                Release(1);
            }
        }
        return true;
    }

private:
    void Release(std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            released_.push_back(queue_.front().tag);
            queue_.pop_front();
        }
        if (count) {
            event_->Signal();
        }
    }

    Ref<Process> owner_;
    std::mutex mutex_;
    Ref<Event> event_ = MakeRef<Event>();
    std::deque<Buffer> queue_;
    std::deque<u64> released_;
    bool playing_ = false;
    f32 volume_ = 1;
    u64 played_ = 0;
};

class Outputs final : public api::IAudioOutManager {
public:
    Outputs(Process& owner, std::shared_ptr<dsp::Mixer> mixer) : owner_(&owner), mixer_(std::move(mixer)) {}
    Result ListAudioOuts(OutBuffer<Name> names, u32& count) override {
        count = names.Write(kOutput);
        return kSuccess;
    }
    Result ListAudioOutsAuto(OutBuffer<Name> names, u32& count) override {
        return ListAudioOuts(names, count);
    }
    Result OpenAudioOut(const nn::audio::AudioOutParameter& p, AppletResourceUserId, Ref<Process> process,
                        InBuffer<Name> name, OutBuffer<Name> opened, u32& rate, u32& channels, u32& format,
                        u32& state, std::shared_ptr<api::IAudioOut>& out) override {
        if (process != owner_) {
            return errors::kInvalidHandle;
        }
        const auto requested = name.Read();
        if (!requested || !opened.Count()) {
            return errors::kInsufficientBuffer;
        }
        if (requested->bytes[0] && !Matches(*requested, kOutput)) {
            return errors::kNotFound;
        }
        if ((p.sample_rate && p.sample_rate != 48000) || (p.channel_count && p.channel_count != 2)) {
            return errors::kNotSupported;
        }
        auto stream = std::make_shared<Out>(std::move(process));
        if (!mixer_->Add(stream)) {
            return errors::kTooManyOpen;
        }
        opened.Write(kOutput);
        rate = 48000;
        channels = 2;
        format = 2;
        state = 1;
        out = std::move(stream);
        return kSuccess;
    }
    Result OpenAudioOutAuto(const nn::audio::AudioOutParameter& p, AppletResourceUserId id,
                            Ref<Process> process, InBuffer<Name> name, OutBuffer<Name> opened, u32& rate,
                            u32& channels, u32& format, u32& state,
                            std::shared_ptr<api::IAudioOut>& out) override {
        return OpenAudioOut(p, id, std::move(process), name, opened, rate, channels, format, state, out);
    }

private:
    Ref<Process> owner_;
    std::shared_ptr<dsp::Mixer> mixer_;
};

class Inputs final : public api::IAudioInManager {
public:
    Result ListAudioIns(OutBuffer<Name>, u32& count) override {
        count = 0;
        return kSuccess;
    }
    Result ListAudioInsAuto(OutBuffer<Name> names, u32& count) override { return ListAudioIns(names, count); }
    Result ListAudioInsAutoFiltered(OutBuffer<Name> names, u32& count) override {
        return ListAudioIns(names, count);
    }
    Result OpenAudioIn(const nn::audio::AudioInParameter&, AppletResourceUserId, Ref<Process>, InBuffer<Name>,
                       OutBuffer<Name>, u32&, u32&, u32&, u32&, std::shared_ptr<api::IAudioIn>&) override {
        return errors::kNotFound;
    }
    Result OpenAudioInAuto(const nn::audio::AudioInParameter&, AppletResourceUserId, Ref<Process>,
                           InBuffer<Name>, OutBuffer<Name>, u32&, u32&, u32&, u32&,
                           std::shared_ptr<api::IAudioIn>&) override {
        return errors::kNotFound;
    }
    Result OpenAudioInProtocolSpecified(const nn::audio::AudioInProtocol&, const nn::audio::AudioInParameter&,
                                        AppletResourceUserId, Ref<Process>, InBuffer<Name>, OutBuffer<Name>,
                                        u32&, u32&, u32&, u32&, std::shared_ptr<api::IAudioIn>&) override {
        return errors::kNotFound;
    }
};

class Speaker final : public api::IAudioDevice {
public:
    explicit Speaker(std::shared_ptr<dsp::Mixer> mixer) : mixer_(std::move(mixer)) {}
    Result ListAudioDeviceName(OutBuffer<Name> names, i32& count) override {
        count = names.Write(kSpeaker);
        return kSuccess;
    }
    Result ListAudioDeviceNameAuto(OutBuffer<Name> names, i32& count) override {
        return ListAudioDeviceName(names, count);
    }
    Result ListAudioOutputDeviceName(OutBuffer<Name> names, i32& count) override {
        return ListAudioDeviceName(names, count);
    }
    Result GetActiveAudioDeviceName(OutBuffer<Name> name) override {
        return name.Write(kSpeaker) ? kSuccess : errors::kInsufficientBuffer;
    }
    Result GetActiveAudioDeviceNameAuto(OutBuffer<Name> name) override {
        return GetActiveAudioDeviceName(name);
    }
    Result GetActiveAudioOutputDeviceName(OutBuffer<Name> name) override {
        return GetActiveAudioDeviceName(name);
    }
    Result GetActiveChannelCount(u32& count) override {
        count = 2;
        return kSuccess;
    }
    Result SetAudioDeviceOutputVolume(InBuffer<Name> name, f32 volume) override {
        if (!Matches(name.Read().value_or(Name{}), kSpeaker)) {
            return errors::kNotFound;
        }
        if (!std::isfinite(volume)) {
            return errors::kOperationFailed;
        }
        mixer_->volume = volume;
        return kSuccess;
    }
    Result GetAudioDeviceOutputVolume(InBuffer<Name> name, f32& volume) override {
        if (!Matches(name.Read().value_or(Name{}), kSpeaker)) {
            return errors::kNotFound;
        }
        volume = mixer_->volume;
        return kSuccess;
    }
    Result SetAudioDeviceOutputVolumeAuto(InBuffer<Name> name, f32 volume) override {
        return SetAudioDeviceOutputVolume(name, volume);
    }
    Result GetAudioDeviceOutputVolumeAuto(InBuffer<Name> name, f32& volume) override {
        return GetAudioDeviceOutputVolume(name, volume);
    }
    Result QueryAudioDeviceSystemEvent(Ref<Event>& event) override {
        event = system_;
        return kSuccess;
    }
    Result QueryAudioDeviceInputEvent(Ref<Event>& event) override {
        event = input_;
        return kSuccess;
    }
    Result QueryAudioDeviceOutputEvent(Ref<Event>& event) override {
        event = output_;
        return kSuccess;
    }
    Result AcquireAudioInputDeviceNotification(u64, Ref<Event>&) override {
        return Unsupported("nn::audio::detail::IAudioDevice::AcquireAudioInputDeviceNotification");
    }
    Result ReleaseAudioInputDeviceNotification(u64) override {
        return Unsupported("nn::audio::detail::IAudioDevice::ReleaseAudioInputDeviceNotification");
    }
    Result AcquireAudioOutputDeviceNotification(u64, Ref<Event>&) override {
        return Unsupported("nn::audio::detail::IAudioDevice::AcquireAudioOutputDeviceNotification");
    }
    Result ReleaseAudioOutputDeviceNotification(u64) override {
        return Unsupported("nn::audio::detail::IAudioDevice::ReleaseAudioOutputDeviceNotification");
    }
    Result SetAudioDeviceOutputVolumeAutoTuneEnabled(bool) override {
        return Unsupported("nn::audio::detail::IAudioDevice::SetAudioDeviceOutputVolumeAutoTuneEnabled");
    }
    Result IsAudioDeviceOutputVolumeAutoTuneEnabled(bool&) override {
        return Unsupported("nn::audio::detail::IAudioDevice::IsAudioDeviceOutputVolumeAutoTuneEnabled");
    }

private:
    std::shared_ptr<dsp::Mixer> mixer_;
    Ref<Event> system_ = MakeRef<Event>();
    Ref<Event> input_ = MakeRef<Event>();
    Ref<Event> output_ = MakeRef<Event>();
};

class Managers final : public api::INativeAudioManager {
public:
    Managers(Process& owner, std::shared_ptr<dsp::Mixer> mixer) : owner_(&owner), mixer_(std::move(mixer)) {}
    Result GetAudioInManager(std::shared_ptr<api::IAudioInManager>& manager) override {
        manager = std::make_shared<Inputs>();
        return kSuccess;
    }
    Result GetAudioOutManager(std::shared_ptr<api::IAudioOutManager>& manager) override {
        manager = std::make_shared<Outputs>(*owner_, mixer_);
        return kSuccess;
    }
    Result GetAudioRendererManager(std::shared_ptr<api::IAudioRendererManager>& manager) override {
        manager = RendererManager(*owner_, mixer_);
        return kSuccess;
    }

private:
    Ref<Process> owner_;
    std::shared_ptr<dsp::Mixer> mixer_;
};

} // namespace

std::shared_ptr<api::IAudioDevice> Device(std::shared_ptr<dsp::Mixer> mixer) {
    return std::make_shared<Speaker>(std::move(mixer));
}

void Register(ServiceRegistry& registry, std::shared_ptr<dsp::Mixer> mixer) {
    if (!mixer) {
        mixer = std::make_shared<dsp::Mixer>();
    }
    registry.Register(Outputs::kInfo, [mixer](Process& p) { return std::make_shared<Outputs>(p, mixer); });
    registry.Register(Inputs::kInfo, [](Process&) { return std::make_shared<Inputs>(); });
    registry.Register(Managers::kInfo, [mixer](Process& p) { return std::make_shared<Managers>(p, mixer); });
    registry.Register(api::IAudioRendererManager::kInfo,
                      [mixer](Process& p) { return RendererManager(p, mixer); });
    RegisterOpus(registry);
}

} // namespace lichii::os::service::audio
