#pragma once

#include <functional>
#include <memory>

#include "cpu/aot/builder.hpp"
#include "cpu/cpu.hpp"

namespace lichii::cpu::images {

std::unique_ptr<Process> Attach(std::unique_ptr<Process> process, const ProcessConfig& config,
                                std::function<u64()> generation, aot::Publish publish);

} // namespace lichii::cpu::images
