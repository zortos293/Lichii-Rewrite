#include "os/audio/opus.hpp"

#include <opus.h>

namespace lichii::os::audio {

u32 Decoder::WorkSize(u32 channels) {
    return (static_cast<u32>(opus_decoder_get_size(static_cast<int>(channels))) + 4095u) & ~4095u;
}

Decoder::Decoder(u32 rate, u32 channels)
    : channels_(channels),
      decoder_(opus_decoder_create(static_cast<int>(rate), static_cast<int>(channels), nullptr),
               opus_decoder_destroy) {}

int Decoder::Decode(std::span<const u8> packet, std::span<i16> pcm, bool reset) {
    if (reset) {
        opus_decoder_ctl(decoder_.get(), OPUS_RESET_STATE);
    }
    return opus_decode(decoder_.get(), packet.data(), static_cast<int>(packet.size()), pcm.data(),
                       static_cast<int>(pcm.size() / channels_), 0);
}

} // namespace lichii::os::audio
