#pragma once

#include "gpu/memory/tracker.hpp"
#include "gpu/nvn/objects/objects.hpp"
#include "os/kernel/memory/memory.hpp"

namespace lichii::gpu::test {

struct Changes final : os::memory::Observer {
    memory::MappingObserver* target{};
    unsigned aborted{};
    unsigned invalidated{};

    void Begin(std::span<const os::memory::Region> regions) noexcept override {
        if (target) {
            for (auto region : regions) {
                target->BeginChange({region.address, region.size});
            }
        }
    }
    void End(bool committed) noexcept override {
        if (target) {
            target->EndChange(committed);
            aborted += !committed;
        }
    }
    void Invalidate(os::memory::Region) noexcept override { ++invalidated; }
};

inline std::span<std::byte> Writable(os::memory::Pins& pins, GuestRange range) {
    auto* data = pins.Access(range.address, range.size, os::MemoryPermission::ReadWrite);
    if (!data) {
        return {};
    }
    return std::as_writable_bytes(std::span{data, range.size});
}

struct Store {
    std::byte* address;
    u32 value;

    static void Execute(void* data) noexcept {
        const auto& store = *static_cast<Store*>(data);
        *reinterpret_cast<volatile u32*>(store.address) = store.value;
    }
};

inline auto Write(cpu::Arena arena, u64 address, u32 value) {
    Store store{arena.base + address, value};
    return cpu::fault::Run(arena, Store::Execute, &store);
}

} // namespace lichii::gpu::test
