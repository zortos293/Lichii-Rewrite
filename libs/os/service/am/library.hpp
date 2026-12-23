#pragma once

#include "os/applet/foreground.hpp"
#include "os/service/am/am.swipc.hpp"

namespace lichii::os::service::am {

std::shared_ptr<nn::am::service::ILibraryAppletCreator>
MakeCreator(Process& client, Ref<ResourceLimit> budget, std::shared_ptr<applet::Frontend> frontend);

} // namespace lichii::os::service::am
