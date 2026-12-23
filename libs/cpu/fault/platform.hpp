#pragma once

#include "cpu/fault/fault.hpp"

namespace lichii::cpu::fault {

struct Frame {
    Arena arena;
    GpuTracker* tracker;
    Exception exception{};
    void* jump{};
};

enum class Action { Forward, Retry, Exit };

Action Dispatch(Frame& frame, std::uintptr_t address, std::optional<Access> access) noexcept;
Frame* ExchangeFrame(Frame* frame) noexcept;
bool Install() noexcept;
std::optional<Exception> Enter(Frame& frame, Entry entry, void* context) noexcept;

} // namespace lichii::cpu::fault
