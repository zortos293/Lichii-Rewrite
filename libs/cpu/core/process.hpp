#pragma once

#include <expected>
#include <memory>
#include <string>

#include "cpu/cpu.hpp"

namespace lichii::cpu {

// What Process::Create returns, with the parts that only libs/cpu uses.
class RecompiledProcess : public Process {
public:
    static std::expected<std::unique_ptr<RecompiledProcess>, std::string> Create(const ProcessConfig& config);

    // Compiles all code that the entries of ProcessConfig::modules reach, and publishes it. Works once, and
    // blocks.
    virtual std::expected<void, std::string> CompileAhead() = 0;
};

} // namespace lichii::cpu
