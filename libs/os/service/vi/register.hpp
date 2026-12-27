#pragma once

#include "os/service/family.hpp"

namespace lichii::os::service::vi {

struct Window {
    u64 layer_id;
    i32 binder_id;
    u32 scaling_mode;
};

struct Framebuffer {
    i32 binder;
    u32 slot;
    u32 width, height, stride, rows;
    u8 block_height_log2;
    std::vector<std::byte> bytes;
};

class Display {
public:
    virtual ~Display() = default;
    virtual std::optional<Window> FindWindow(i32 binder_id) const = 0;
    virtual bool Presented(i32 binder_id) = 0;
    virtual std::shared_ptr<const Framebuffer> Acquire() = 0;
    virtual bool Complete(const Framebuffer& frame, bool presented) = 0;
    virtual void Vsync() = 0;
};

std::shared_ptr<Display> Register(ServiceRegistry& registry, bool consume_frames = false);

} // namespace lichii::os::service::vi
