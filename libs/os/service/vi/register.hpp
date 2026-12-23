#pragma once

#include "os/service/family.hpp"

namespace lichii::os::service::vi {

struct Window {
    u64 layer_id;
    i32 binder_id;
    u32 scaling_mode;
};

class Display {
public:
    virtual ~Display() = default;
    virtual std::optional<Window> FindWindow(i32 binder_id) const = 0;
    virtual bool Presented(i32 binder_id) = 0;
    virtual void Vsync() = 0;
};

std::shared_ptr<Display> Register(ServiceRegistry& registry);

} // namespace lichii::os::service::vi
