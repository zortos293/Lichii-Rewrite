#pragma once

#include <expected>
#include <memory>
#include <string>

#include "cpu/cpu.hpp"
#include "cpu/snx/bridge.h"

namespace lichii::cpu {

// What Process::Create returns, with the parts that only libs/cpu uses.
class RecompiledProcess : public Process {
public:
    static constexpr u64 kJitBudget = 256 * 1024 * 1024;
    static std::expected<std::unique_ptr<RecompiledProcess>, std::string> Create(const ProcessConfig& config,
                                                                                 u64 jit_budget = kJitBudget);

    virtual u64 Generation() const = 0;
    // Take ownership only on success. Read Generation before copying the inputs.
    virtual bool Publish(u64 generation, LxSnxModule* module) = 0;

    // Compiles all code that the entries of ProcessConfig::modules reach, and publishes it. Works once, and
    // blocks.
    virtual std::expected<void, std::string> CompileAhead() = 0;
};

} // namespace lichii::cpu
