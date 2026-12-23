// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#pragma once

#include <cstring>
#include <optional>
#include <span>
#include <type_traits>
#include <unordered_map>

#include "gpu/draw_state/resources.hpp"

namespace lichii::gpu::nvn {

struct Memory {
    class Mapping {
    public:
        virtual ~Mapping() = default;
        virtual std::span<std::byte> Pin(GuestRange range, bool writable) = 0;
    };

    u64 base;
    std::span<std::byte> bytes;
    Mapping* mapping{};

    [[nodiscard]] std::span<std::byte> View(GuestRange range) const { return Access(range, true); }
    [[nodiscard]] std::span<const std::byte> ReadBytes(GuestRange range) const {
        return Access(range, false);
    }

    template <class T>
    [[nodiscard]] std::optional<T> Read(u64 address) const {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto view = ReadBytes({address, sizeof(T)});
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

private:
    [[nodiscard]] std::span<std::byte> Access(GuestRange range, bool writable) const;
};

struct PoolBuilder {
    u64 device;
    GuestRange storage;
    i32 flags;
    u32 native_handle;
};

struct Pool {
    static constexpr i32 kCpuNoAccess = 0x1;
    static constexpr i32 kCpuUncached = 0x2;
    static constexpr i32 kCpuCached = 0x4;
    static constexpr i32 kGpuNoAccess = 0x8;
    static constexpr i32 kGpuUncached = 0x10;
    static constexpr i32 kGpuCached = 0x20;
    static constexpr i32 kShaderCode = 0x40;
    static constexpr i32 kPhysical = 0x100;
    static constexpr i32 kVirtual = 0x200;
    static constexpr u64 kPage = 0x10000;

    PoolId id;
    PoolBuilder description;

    [[nodiscard]] bool Virtual() const { return description.flags & kVirtual; }
    [[nodiscard]] bool Physical() const { return description.flags & kPhysical; }
    [[nodiscard]] std::optional<u64> GpuAddress(u64 next) const;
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
