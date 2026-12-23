#pragma once

#include <memory>
#include <span>

#include "base/types.hpp"

struct OpusDecoder;

namespace lichii::os::audio {

class Decoder {
public:
    static u32 WorkSize(u32 channels);
    Decoder(u32 rate, u32 channels);
    explicit operator bool() const { return decoder_ != nullptr; }
    int Decode(std::span<const u8> packet, std::span<i16> pcm, bool reset);

private:
    u32 channels_;
    std::unique_ptr<OpusDecoder, void (*)(OpusDecoder*)> decoder_;
};

} // namespace lichii::os::audio
