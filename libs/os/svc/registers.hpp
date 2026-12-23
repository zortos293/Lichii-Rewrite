#pragma once

#include <bit>
#include <type_traits>

#include "base/unimplemented.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/svc/svc.hpp"

namespace lichii::os::svc {

void AnswerNotImplemented(SvcHandlers&, Thread&, u32 number, SvcRegisters registers);

template <class T>
constexpr T FromRegisters(u64 value) {
    if constexpr (std::same_as<T, Handle> || std::same_as<T, Result>) {
        return T{static_cast<u32>(value)};
    } else if constexpr (std::same_as<T, bool>) {
        return (value & 1) != 0;
    } else {
        return static_cast<T>(value);
    }
}

template <class T>
constexpr T FromRegisters(u32 low, u32 high) {
    return FromRegisters<T>(low | (u64{high} << 32));
}

template <class Width, class T>
constexpr Width ToRegister(T value, u32 shift = 0) {
    if constexpr (std::same_as<T, Handle>) {
        return value.value;
    } else if constexpr (std::same_as<T, Result>) {
        return value.raw;
    } else {
        const auto bits = static_cast<std::make_unsigned_t<T>>(value);
        return static_cast<Width>(bits >> shift);
    }
}

} // namespace lichii::os::svc
