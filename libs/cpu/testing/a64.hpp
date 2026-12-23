#pragma once

#include "base/types.hpp"

// Encodings of the few instructions that the tests write by hand.
namespace lichii::test::a64 {

constexpr u32 Movz(unsigned d, u32 value) {
    return 0xD2800000 | value << 5 | d;
}
constexpr u32 AddImmediate(unsigned d, unsigned n, u32 value) {
    return 0x91000000 | value << 10 | n << 5 | d;
}
constexpr u32 SubImmediate(unsigned d, unsigned n, u32 value) {
    return 0xD1000000 | value << 10 | n << 5 | d;
}
constexpr u32 Load(unsigned t, unsigned n, u32 offset = 0) {
    return 0xF9400000 | offset / 8 << 10 | n << 5 | t;
}
constexpr u32 Store(unsigned t, unsigned n, u32 offset = 0) {
    return 0xF9000000 | offset / 8 << 10 | n << 5 | t;
}
constexpr u32 LoadExclusive(unsigned t, unsigned n) {
    return 0xC85F7C00 | n << 5 | t;
}
constexpr u32 StoreExclusive(unsigned s, unsigned t, unsigned n) {
    return 0xC8007C00 | s << 16 | n << 5 | t;
}

// Branch offsets count instructions.
constexpr u32 Branch(i32 offset) {
    return 0x14000000 | (static_cast<u32>(offset) & 0x3FFFFFF);
}
constexpr u32 BranchLink(i32 offset) {
    return 0x94000000 | (static_cast<u32>(offset) & 0x3FFFFFF);
}
constexpr u32 BranchEqual(i32 offset) {
    return 0x54000000 | (static_cast<u32>(offset) & 0x7FFFF) << 5;
}
constexpr u32 BranchNonzero(unsigned t, i32 offset) {
    return 0xB5000000 | (static_cast<u32>(offset) & 0x7FFFF) << 5 | t;
}
constexpr u32 BranchRegister(unsigned n) {
    return 0xD61F0000 | n << 5;
}

constexpr u32 Svc(u32 number) {
    return 0xD4000001 | number << 5;
}
constexpr u32 Brk(u32 number) {
    return 0xD4200000 | number << 5;
}
constexpr u32 ReadCounter(unsigned t) {
    return 0xD53BE040 | t;
}
constexpr u32 ReadFrequency(unsigned t) {
    return 0xD53BE000 | t;
}
constexpr u32 ReadThreadPointer(unsigned t) {
    return 0xD53BD060 | t;
}
constexpr u32 InvalidateLine(unsigned t) {
    return 0xD50B7520 | t;
}

inline constexpr u32 kReturn = 0xD65F03C0;
inline constexpr u32 kUndefined = 0x00000000;
inline constexpr unsigned kLink = 30;

} // namespace lichii::test::a64
