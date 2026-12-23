#pragma once

#include <array>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "base/types.hpp"

namespace lichii::gpu::nvn {

enum class Function : u16;
[[nodiscard]] std::expected<Function, std::string> Resolve(std::string_view name);

template <class Word, class T>
struct GuestPointer {
    Word address;
};

template <class Word>
struct Frame {
    std::array<Word, sizeof(Word) == 4 ? 4 : 8> core{};
    std::array<f32, sizeof(Word) == 4 ? 16 : 8> fp{};
    std::span<const std::byte> stack{};

    u64 Pair(std::size_t index) const
        requires(sizeof(Word) == 4)
    {
        return core[index] | (u64{core[index + 1]} << 32);
    }

    template <class T>
    T Load(std::size_t offset) const {
        T value;
        std::memcpy(&value, stack.data() + offset, sizeof(T));
        return value;
    }
};

} // namespace lichii::gpu::nvn
