#pragma once

#include <memory>

#include "cpu/cpu.hpp"

namespace lichii::test {

// A second backend for the contract test: interprets the instructions in a64.hpp.
std::unique_ptr<cpu::Process> CreateFakeProcess(const cpu::ProcessConfig& config);

} // namespace lichii::test
