// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Enum values from Lichii src/core/hle/kernel/svc_types.h at 576fbf6934fc9cdca91e9b936fc01a081bd917c9.
#pragma once

#include <array>
#include <span>
#include <string_view>

#include "os/kernel/types.hpp"

namespace lichii::os::svc {

enum class ThreadActivity : u32 { Runnable, Paused };
enum class ArbitrationType : u32 { WaitIfLessThan, DecrementAndWaitIfLessThan, WaitIfEqual, WaitIfEqual64 };
enum class SignalType : u32 { Signal, SignalAndIncrementIfEqual, SignalAndModifyByWaitingCountIfEqual };
enum class CodeMemoryOperation : u32 { Map, MapToOwner, Unmap, UnmapFromOwner };
enum class InfoType : u32 {
    CoreMask = 0,
    PriorityMask = 1,
    AliasRegionAddress = 2,
    AliasRegionSize = 3,
    HeapRegionAddress = 4,
    HeapRegionSize = 5,
    TotalMemorySize = 6,
    UsedMemorySize = 7,
    DebuggerAttached = 8,
    ResourceLimit = 9,
    IdleTickCount = 10,
    RandomEntropy = 11,
    AslrRegionAddress = 12,
    AslrRegionSize = 13,
    StackRegionAddress = 14,
    StackRegionSize = 15,
    SystemResourceSizeTotal = 16,
    SystemResourceSizeUsed = 17,
    ProgramId = 18,
    InitialProcessIdRange = 19,
    UserExceptionContextAddress = 20,
    TotalNonSystemMemorySize = 21,
    UsedNonSystemMemorySize = 22,
    IsApplication = 23,
    FreeThreadCount = 24,
    ThreadTickCount = 25,
    IsSvcPermitted = 26,
    IoRegionHint = 27,
    AliasRegionExtraSize = 28,
    Nx2RegionAddress = 29,
    Nx2RegionSize = 30,
    Nx2RemoteMemorySize = 31,
    Nx2RemoteMemoryUsed = 32,
    ProcessPageSize = 33,
    TransferMemoryHint = 34,
    AddressSpaceSize = 36,
    ShadowStackAddress = 37,
    ShadowStackSize = 38,
};

class SvcHandlers;
inline constexpr std::size_t kSvcCount = 0x100;
using SvcRegisters = std::span<u64, 8>;
using SvcTable = std::array<void (*)(SvcHandlers&, Thread&, u32, SvcRegisters), kSvcCount>;

struct SvcInfo {
    std::string_view name;
    bool quiet;
    bool no_warning;
};

// The CPU has already advanced the guest PC. Only x0..x7 (r0..r7 for a 32-bit guest) carry parameters.
void Dispatch(SvcHandlers& handlers, Thread& thread, u32 number, SvcRegisters registers);

} // namespace lichii::os::svc
