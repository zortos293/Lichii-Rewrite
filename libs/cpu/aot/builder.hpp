#pragma once

#include <functional>
#include <thread>

#include "cpu/cpu.hpp"
#include "cpu/snx/aot.h"

namespace lichii::cpu::aot {

// True transfers the module to the process. Stop and join before destroying the publication target.
using Publish = std::function<bool(u64 generation, LxSnxModule*)>;

// After process validation, before any guest runs. Cache hits publish here; misses return a worker.
[[nodiscard]] std::jthread Start(const ProcessConfig& config, u64 generation, Publish publish);

} // namespace lichii::cpu::aot
