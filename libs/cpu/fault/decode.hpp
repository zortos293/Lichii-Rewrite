#pragma once

#include <cstring>
#include <optional>
#include <span>

#include "cpu/cpu.hpp"

namespace lichii::cpu::fault {

// Intel SDM vol. 3, #PF: only user mode, present, write and instruction-fetch bits.
constexpr std::optional<Access> X64Access(u64 trap, u64 error) {
    if (trap != 14 || (error & ~u64{0x13}) != 4 || (error & 0x12) == 0x12)
        return {};
    if (error & 0x10)
        return Access::Execute;
    return error & 2 ? Access::Write : Access::Read;
}

// Arm ARM, ESR_EL1: lower-EL translation, access flag and permission faults only.
constexpr std::optional<Access> ArmAccess(u64 esr) {
    const auto fault = esr & 0x3f;
    if (fault < 4 || fault > 15 || (esr & 0x780) != 0)
        return {};
    switch ((esr >> 26) & 0x3f) {
    case 0x20:
        return esr & 0x40 ? std::nullopt : std::optional{Access::Execute};
    case 0x24:
        return esr & 0x40 ? Access::Write : Access::Read;
    default:
        return {};
    }
}

// Linux arm64 UAPI asm/sigcontext.h: aligned extension records end at a zero header.
inline std::optional<Access> ArmSignalAccess(std::span<const std::byte> records) {
    constexpr u32 kEsrMagic = 0x45535201;
    std::optional<u64> esr;
    while (records.size() >= 8) {
        u32 magic, size;
        std::memcpy(&magic, records.data(), 4);
        std::memcpy(&size, records.data() + 4, 4);
        if (magic == 0)
            return size == 0 && esr ? ArmAccess(*esr) : std::nullopt;
        if (size == 0 || size % 16 != 0 || size > records.size())
            return {};
        if (magic == kEsrMagic) {
            if (esr || size != 16)
                return {};
            std::memcpy(&esr.emplace(), records.data() + 8, 8);
        }
        records = records.subspan(size);
    }
    return {};
}

// Windows EXCEPTION_RECORD, EXCEPTION_ACCESS_VIOLATION.
constexpr std::optional<Access> WindowsAccess(u64 operation) {
    switch (operation) {
    case 0:
        return Access::Read;
    case 1:
        return Access::Write;
    case 8:
        return Access::Execute;
    default:
        return {};
    }
}

} // namespace lichii::cpu::fault
