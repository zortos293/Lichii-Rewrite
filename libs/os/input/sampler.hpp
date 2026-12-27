#pragma once

#include <bitset>

#include "os/input/frame.hpp"
#include "os/kernel/types.hpp"

namespace lichii::os::input {

struct Layout;

enum class JoyHold : u32 { Vertical = 0, Horizontal = 1 };

class Sampler {
public:
    static constexpr u64 kSize = 0x40000;
    static constexpr std::size_t kSlots = 10;

    explicit Sampler(SharedMemory& memory);
    void Publish(const Frame& frame);

    bool active = false;
    bool touch_active = false;
    JoyHold hold = JoyHold::Vertical;
    u32 styles = 0x1f;
    std::bitset<kSlots> ids = std::bitset<kSlots>{}.set();
    std::array<Ref<Event>, kSlots> changes;

private:
    Layout& layout_;
    u64 sample_ = 0;
    std::optional<Touch> previous_touch_;
};

} // namespace lichii::os::input
