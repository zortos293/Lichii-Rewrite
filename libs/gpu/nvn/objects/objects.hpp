#pragma once

#include <cstring>
#include <optional>
#include <span>
#include <type_traits>
#include <unordered_map>

#include "gpu/draw_state/resources.hpp"

namespace lichii::gpu::nvn {

struct Memory {
    u64 base;
    std::span<std::byte> bytes;

    [[nodiscard]] std::span<std::byte> View(GuestRange range) const;

    template <class T>
    [[nodiscard]] std::optional<T> Read(u64 address) const {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto view = View({address, sizeof(T)});
        if (view.empty()) {
            return {};
        }
        T value;
        std::memcpy(&value, view.data(), sizeof(T));
        return value;
    }

    template <class T>
    [[nodiscard]] bool Write(u64 address, const T& value) const {
        static_assert(std::is_trivially_copyable_v<T>);
        auto view = View({address, sizeof(T)});
        if (view.empty()) {
            return false;
        }
        std::memcpy(view.data(), &value, sizeof(T));
        return true;
    }
};

struct PoolBuilder {
    u64 device;
    GuestRange storage;
    i32 flags;
    u32 reserved;
};

struct Pool {
    PoolId id;
    PoolBuilder description;

    [[nodiscard]] std::optional<GuestRange> Slice(i64 offset, u64 size) const;
};

class Pools {
public:
    explicit Pools(Memory memory) : memory_{memory} {}
    [[nodiscard]] bool Initialize(u64 address, const PoolBuilder& builder);
    [[nodiscard]] const Pool* Find(u64 address) const;
    [[nodiscard]] std::optional<Pool> Finalize(u64 address);

private:
    Memory memory_;
    u64 next_{1};
    std::unordered_map<u64, Pool> pools_;
};

} // namespace lichii::gpu::nvn
