#pragma once

#include <windows.h>

#include "cpu/fault/platform.hpp"

namespace lichii::cpu::fault {

Action DispatchException(Frame& frame, const EXCEPTION_POINTERS* pointers) noexcept;

} // namespace lichii::cpu::fault
