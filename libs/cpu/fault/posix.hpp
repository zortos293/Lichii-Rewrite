#pragma once

#include <signal.h>
#include <sys/ucontext.h>

#include "cpu/fault/platform.hpp"

namespace lichii::cpu::fault {

extern const bool kProtectionUsesBus;
std::optional<Access> Decode(const ucontext_t& context) noexcept;
Action DispatchSignal(Frame& frame, int signal, const siginfo_t* info, const ucontext_t* context) noexcept;

} // namespace lichii::cpu::fault
