#include <cstddef>

#include <scarletnx/snx_recompiler.h>

#include "cpu/cpu.hpp"

// The bridge hands out the start of ScarletNX's CPU as Registers.
namespace lichii::cpu {

static_assert(offsetof(Registers, x) == offsetof(CPU, x));
static_assert(offsetof(Registers, sp) == offsetof(CPU, x) + 31 * sizeof(u64));
static_assert(offsetof(Registers, pc) == offsetof(CPU, pc));
static_assert(offsetof(Registers, negative) == offsetof(CPU, n));
static_assert(offsetof(Registers, zero) == offsetof(CPU, z));
static_assert(offsetof(Registers, carry) == offsetof(CPU, cf));
static_assert(offsetof(Registers, overflow) == offsetof(CPU, vf));
static_assert(offsetof(Registers, v) == offsetof(CPU, v) && sizeof(Registers::v) == sizeof(CPU::v));
static_assert(offsetof(Registers, fpcr) == offsetof(CPU, fpcr));
static_assert(offsetof(Registers, fpsr) == offsetof(CPU, fpsr));
static_assert(offsetof(Registers, tpidr) == offsetof(CPU, tpidr));
static_assert(offsetof(Registers, tpidrro) == offsetof(CPU, tpidrro));
static_assert(sizeof(Registers) == offsetof(CPU, excl_addr) && alignof(Registers) <= alignof(CPU));

static_assert(Arena::kGuard >= SNX_MEM_REACH);
static_assert(u64{1} << Arena::kMinAddressBits >= SNX_MEM_MIN);

} // namespace lichii::cpu
