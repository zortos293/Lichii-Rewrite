#pragma once

#include <functional>

#include "session/lichii.h"

namespace lichii::session {

using Pulse = void (*)(void*);

void RunWorker(LxHost host, Pulse pulse, const std::function<void(LxSession*)>& receive);

} // namespace lichii::session
