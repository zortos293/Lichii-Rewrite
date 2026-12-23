#pragma once

#include <functional>
#include <type_traits>

#include "gpu/nvn/api/abi.hpp"

namespace lichii::gpu::nvn {

template <class Binding>
void ReturnA64(u64& x0, u64 bits) {
    using T = typename std::function<typename Binding::Signature>::result_type;
    if constexpr (std::is_void_v<T>) {
        return;
    } else if constexpr (std::is_same_v<T, bool>) {
        x0 = bits != 0;
    } else if constexpr (std::is_enum_v<T> || std::is_same_v<T, i32> || std::is_same_v<T, u32>) {
        static_assert(sizeof(T) == 4);
        x0 = static_cast<u32>(bits);
    } else if constexpr (std::is_same_v<T, u64> || std::is_same_v<T, i64> || requires(T t) { t.address; }) {
        static_assert(sizeof(T) == 8);
        x0 = bits;
    } else {
        static_assert(false, "NVN return class needs its own A64 register placement");
    }
}

} // namespace lichii::gpu::nvn
