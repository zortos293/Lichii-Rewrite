#pragma once

#include "gpu/nvn/recorder/recorder.hpp"

namespace lichii::gpu::nvn {

using StateCall = std::expected<void, Error> (*)(Memory, Frame<u64>&);
[[nodiscard]] StateCall FindStateCall(Function fn);

} // namespace lichii::gpu::nvn
