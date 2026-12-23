#include "os/service/audio/services.hpp"

#include <bit>
#include <chrono>
#include <semaphore>

#include "os/audio/opus.hpp"

namespace lichii::os::service::audio {
namespace {

namespace codec = nn::codec::detail;
using Params = codec::HardwareOpusDecoderParameterInternal;
using Extended = codec::HardwareOpusDecoderParameterInternalEx;
using Multi = codec::HardwareOpusMultiStreamDecoderParameterInternal;
using MultiEx = codec::HardwareOpusMultiStreamDecoderParameterInternalEx;
using Slots = std::counting_semaphore<24>;
using DecoderRef = std::shared_ptr<codec::IHardwareOpusDecoder>;

Result UnsupportedCodec(std::string_view name) {
    Unimplemented(name);
    return result::codec::kBadArgument;
}

class Decoder final : public codec::IHardwareOpusDecoder {
public:
    Decoder(Params params, Ref<TransferMemory> work, std::shared_ptr<Slots> slots)
        : codec(params.sample_rate, params.channel_count), channels_(params.channel_count),
          work_(std::move(work)), slots_(std::move(slots)) {}
    ~Decoder() override { slots_->release(); }

    dsp::Decoder codec;

    Result DecodeInterleaved(bool reset, InBuffer<u8> input, OutBuffer<i16> output, u32& consumed,
                             u32& samples, u64& perf) override {
        if (input.Count() < 8 || !output.Count()) {
            return result::codec::kBadArgument;
        }
        u32 header;
        std::memcpy(&header, input.Bytes().data(), sizeof(header));
        const u32 size = std::byteswap(header);
        if (!size || size > 65536 || size > input.Count() - 8) {
            return result::codec::kLibOpusInvalidPacket;
        }
        const auto data = input.Bytes().subspan(8, size);
        std::vector<u8> packet(data.begin(), data.end());
        std::vector<i16> pcm(std::min<std::size_t>(output.Count(), channels_ * 5760));
        std::lock_guard lock(mutex_);
        const auto start = std::chrono::steady_clock::now();
        const int count = codec.Decode(packet, pcm, reset);
        if (count < 0) {
            return result::codec::kLibOpusInvalidPacket;
        }
        perf = static_cast<u64>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start)
                .count());
        consumed = size + 8;
        samples = static_cast<u32>(count);
        output.WriteAll(std::span{pcm}.first(samples * channels_));
        return kSuccess;
    }
    Result DecodeInterleavedOld(InBuffer<u8> input, OutBuffer<i16> output, u32& used, u32& samples) override {
        u64 perf;
        return DecodeInterleaved(false, input, output, used, samples, perf);
    }
    Result DecodeInterleavedWithPerfOld(InBuffer<u8> input, OutBuffer<i16> output, u32& used, u32& samples,
                                        u64& perf) override {
        return DecodeInterleaved(false, input, output, used, samples, perf);
    }
    Result DecodeInterleavedWithPerfAndResetOld(bool reset, InBuffer<u8> input, OutBuffer<i16> output,
                                                u32& used, u32& samples, u64& perf) override {
        return DecodeInterleaved(reset, input, output, used, samples, perf);
    }
    Result SetContext(InBuffer<u8>) override {
        return UnsupportedCodec("nn::codec::detail::IHardwareOpusDecoder::SetContext");
    }
    Result SetContextForMultiStream(InBuffer<u8>) override {
        return UnsupportedCodec("nn::codec::detail::IHardwareOpusDecoder::SetContextForMultiStream");
    }
    Result DecodeInterleavedForMultiStreamOld(InBuffer<u8>, OutBuffer<i16>, u32&, u32&) override {
        return UnsupportedCodec(
            "nn::codec::detail::IHardwareOpusDecoder::DecodeInterleavedForMultiStreamOld");
    }
    Result DecodeInterleavedForMultiStreamWithPerfOld(InBuffer<u8>, OutBuffer<i16>, u32&, u32&,
                                                      u64&) override {
        return UnsupportedCodec(
            "nn::codec::detail::IHardwareOpusDecoder::DecodeInterleavedForMultiStreamWithPerfOld");
    }
    Result DecodeInterleavedForMultiStreamWithPerfAndResetOld(bool, InBuffer<u8>, OutBuffer<i16>, u32&, u32&,
                                                              u64&) override {
        return UnsupportedCodec(
            "nn::codec::detail::IHardwareOpusDecoder::DecodeInterleavedForMultiStreamWithPerfAndResetOld");
    }
    Result DecodeInterleavedForMultiStream(bool, InBuffer<u8>, OutBuffer<i16>, u32&, u32&, u64&) override {
        return UnsupportedCodec("nn::codec::detail::IHardwareOpusDecoder::DecodeInterleavedForMultiStream");
    }

private:
    std::mutex mutex_;
    u32 channels_;
    Ref<TransferMemory> work_;
    std::shared_ptr<Slots> slots_;
};

class Opus final : public codec::IHardwareOpusDecoderManager {
public:
    Opus(Process& owner, std::shared_ptr<Slots> slots) : owner_(&owner), slots_(std::move(slots)) {}

    Result GetWorkBufferSize(const Params& p, u32& size) override {
        constexpr std::array<u32, 5> rates{8000, 12000, 16000, 24000, 48000};
        if (!std::ranges::contains(rates, p.sample_rate)) {
            return result::codec::kInvalidOpusSampleRate;
        }
        if (p.channel_count != 1 && p.channel_count != 2) {
            return result::codec::kInvalidOpusChannelCount;
        }
        size = dsp::Decoder::WorkSize(p.channel_count);
        return kSuccess;
    }
    Result OpenHardwareOpusDecoder(const Params& p, u32 size, Ref<TransferMemory> work,
                                   DecoderRef& out) override {
        u32 required;
        if (auto rc = GetWorkBufferSize(p, required); !rc.Ok()) {
            return rc;
        }
        if (!work || &work->Owner() != owner_.Get() || size < required || size > work->Size()) {
            return result::codec::kBadArgument;
        }
        if (!slots_->try_acquire()) {
            return result::codec::kOutOfOpusDecoders;
        }
        auto decoder = std::make_shared<Decoder>(p, std::move(work), slots_);
        if (!decoder->codec) {
            return result::codec::kBadState;
        }
        out = std::move(decoder);
        return kSuccess;
    }
    Result OpenHardwareOpusDecoderEx(const Extended& p, u32 size, Ref<TransferMemory> work,
                                     DecoderRef& out) override {
        if (p.flags) {
            return UnsupportedCodec(
                "nn::codec::detail::IHardwareOpusDecoderManager::OpenHardwareOpusDecoderEx");
        }
        return OpenHardwareOpusDecoder({p.sample_rate, p.channel_count}, size, std::move(work), out);
    }
    Result GetWorkBufferSizeEx(const Extended& p, u32& size) override {
        if (p.flags) {
            return UnsupportedCodec("nn::codec::detail::IHardwareOpusDecoderManager::GetWorkBufferSizeEx");
        }
        return GetWorkBufferSize({p.sample_rate, p.channel_count}, size);
    }
    Result GetWorkBufferSizeExEx(const Extended& p, u32& size) override {
        return GetWorkBufferSizeEx(p, size);
    }
    Result OpenHardwareOpusDecoderForMultiStream(InBuffer<Multi>, u32, Ref<TransferMemory>,
                                                 DecoderRef&) override {
        return UnsupportedCodec(
            "nn::codec::detail::IHardwareOpusDecoderManager::OpenHardwareOpusDecoderForMultiStream");
    }
    Result GetWorkBufferSizeForMultiStream(InBuffer<Multi>, u32&) override {
        return UnsupportedCodec(
            "nn::codec::detail::IHardwareOpusDecoderManager::GetWorkBufferSizeForMultiStream");
    }
    Result OpenHardwareOpusDecoderForMultiStreamEx(InBuffer<MultiEx>, u32, Ref<TransferMemory>,
                                                   DecoderRef&) override {
        return UnsupportedCodec(
            "nn::codec::detail::IHardwareOpusDecoderManager::OpenHardwareOpusDecoderForMultiStreamEx");
    }
    Result GetWorkBufferSizeForMultiStreamEx(InBuffer<MultiEx>, u32&) override {
        return UnsupportedCodec(
            "nn::codec::detail::IHardwareOpusDecoderManager::GetWorkBufferSizeForMultiStreamEx");
    }
    Result GetWorkBufferSizeForMultiStreamExEx(InBuffer<MultiEx>, u32&) override {
        return UnsupportedCodec(
            "nn::codec::detail::IHardwareOpusDecoderManager::GetWorkBufferSizeForMultiStreamExEx");
    }

private:
    Ref<Process> owner_;
    std::shared_ptr<Slots> slots_;
};

} // namespace

void RegisterOpus(ServiceRegistry& registry) {
    registry.Register(Opus::kInfo, [slots = std::make_shared<Slots>(24)](Process& client) {
        return std::make_shared<Opus>(client, slots);
    });
}

} // namespace lichii::os::service::audio
