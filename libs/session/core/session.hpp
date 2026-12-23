#pragma once

#include "session/lichii.h"

namespace lichii::session {

using Pulse = void (*)(void*);

LxStatus CreateWorker(const LxHost* host, LxSession** out, Pulse pulse);

} // namespace lichii::session
