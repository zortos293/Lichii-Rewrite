#include "host/input/switch2.hpp"

#include <algorithm>
#include <cmath>

#include "base/assert.hpp"

using namespace lichii;
using namespace lichii::input;
using namespace lichii::input::switch2;

extern "C" int LLVMFuzzerTestOneInput(const u8* data, size_t size) {
    const Bytes bytes{data, size};
    const auto kind = Identify(bytes).value_or(static_cast<Kind>(size % 3));
    Decoder decoder{kind};
    decoder.Reply(bytes, bytes);
    decoder.Reply(Features(kind, true), bytes);
    const auto request = ReadFlash(kCalibration[size % kCalibration.size()]);
    decoder.Reply(request, bytes);
    auto reply = request;
    reply[1] = 1;
    reply.insert(reply.end(), bytes.begin(), bytes.end());
    decoder.Reply(request, reply);
    auto sample = decoder.Input(bytes, Time{});
    if (size > 63) {
        sample = decoder.Input(bytes.last(63), Time{});
    }
    if (sample) {
        for (const auto& hand : sample->hands) {
            LICHII_ASSERT(std::abs(hand.stick.x) <= 1 && std::abs(hand.stick.y) <= 1);
            if (hand.motion) {
                LICHII_ASSERT(std::ranges::all_of(hand.motion->gyro, [](f32 x) { return std::isfinite(x); }));
            }
        }
    }
    return 0;
}
