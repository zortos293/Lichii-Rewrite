#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>

#include "os/kernel/types.hpp"

namespace lichii::os::memory {

inline constexpr u64 kPage = 4096;
inline constexpr u64 kGuard = 65536;
inline constexpr u32 kLocked = 1;
inline constexpr u32 kUncached = 8;

struct Region {
    u64 address = 0;
    u64 size = 0;

    u64 End() const { return address + size; }
    bool Contains(Region r) const { return r.address >= address && r.End() <= End(); }
    bool Overlaps(Region r) const { return address < r.End() && r.address < End(); }
};

struct Layout {
    Region heap;
    Region alias;
    Region stack;
    Region kernel;
};

struct Usage {
    u64 total;
    u64 used;
    u64 system_resource;
    u64 heap;
    u64 physical;
};

class Observer {
public:
    virtual ~Observer() = default;
    virtual void Begin(std::span<const Region> regions) noexcept = 0;
    virtual void End(bool committed) noexcept = 0;
    virtual void Invalidate(Region code) noexcept = 0;
};

struct Options {
    Platform platform = Platform::Switch;
    u32 memory_gb = 4;
    bool alias32 = true;
    u64 system_resource = 0;
    u64 heap_max = 0;
    std::optional<u64> fit_budget{};
    Ref<ResourceLimit> limits{};
    Observer* observer = nullptr;
    u64 minimum_host_page = kPage;
    bool direct_cpu = false;
};

[[nodiscard]] u64 FitBudget(u64 available, u64 footprint);

class Tables;
class CodeMemory;

class Arena final : public AddressSpace {
public:
    [[nodiscard]] static std::unique_ptr<Arena> Create(unsigned address_bits, Options options = {});
    ~Arena() override;

    const Layout& Regions() const;
    Ref<ResourceLimit> Limits() const;
    Usage Accounting() const;
    u64 HostPage() const;
    [[nodiscard]] std::byte* CpuBase() const;
    MemoryInfo Query(u64 address) const override;

    Result Map(u64 address, u64 size, MemoryType type, MemoryPermission permission,
               std::span<const u8> initial = {});
    Result Unmap(u64 address, u64 size);
    Result Protect(u64 address, u64 size, MemoryPermission permission);
    Result SetAttribute(u64 address, u64 size, u32 mask, u32 value);
    Result SetHeapSize(u64 size);
    Result MapPhysical(u64 address, u64 size);
    Result UnmapPhysical(u64 address, u64 size);

    Result MapMemory(u64 destination, u64 source, u64 size);
    Result UnmapMemory(u64 destination, u64 source, u64 size);
    Result MapProcessCode(u64 destination, u64 source, u64 size);
    Result UnmapProcessCode(u64 destination, u64 source, u64 size);
    Result ProtectCode(u64 address, u64 size, MemoryPermission permission);

    Result MapShared(Ref<SharedMemory> memory, u64 address, u64 size, MemoryPermission permission);
    Result UnmapShared(const SharedMemory& memory, u64 address, u64 size);
    std::expected<Ref<TransferMemory>, Result> CreateTransferMemory(Process& owner, Region source,
                                                                    MemoryPermission permission);

private:
    friend class Pins;
    friend class CodeMemory;
    explicit Arena(std::unique_ptr<Tables> tables);
    bool IsAccessible(u64 address, u64 size, MemoryPermission needed) const override;
    std::unique_ptr<Tables> tables_;
};

class Pins final {
public:
    explicit Pins(AddressSpace& memory) : memory_(memory) {}
    ~Pins();
    Pins(const Pins&) = delete;
    Pins& operator=(const Pins&) = delete;

    [[nodiscard]] u8* Access(u64 address, u64 size, MemoryPermission needed);

    [[nodiscard]] std::optional<std::span<const std::byte>> Stack(u64 sp, u64 size) {
        if (const auto* bytes = Access(sp, size, MemoryPermission::Read)) {
            return std::as_bytes(std::span{bytes, size});
        }
        return std::nullopt;
    }

    template <class T = u32>
        requires(std::same_as<T, u16> || std::same_as<T, u32> || std::same_as<T, u64>)
    [[nodiscard]] T* Word(u64 address, MemoryPermission needed) {
        if (address % sizeof(T) != 0 ||
            (needed != MemoryPermission::Read && needed != MemoryPermission::ReadWrite)) {
            return nullptr;
        }
        auto* bytes = Access(address, sizeof(T), needed);
        return reinterpret_cast<std::uintptr_t>(bytes) % sizeof(T) == 0 ? reinterpret_cast<T*>(bytes)
                                                                        : nullptr;
    }

private:
    AddressSpace& memory_;
    bool active_ = false;
};

[[nodiscard]] Ref<SharedMemory> CreateShared(u64 size, MemoryPermission maximum);

class CodeMemory final : public KObject {
public:
    static constexpr ObjectType kType = ObjectType::CodeMemory;
    static std::expected<Ref<CodeMemory>, Result> Create(Ref<Process> process, u64 source, u64 size);
    ~CodeMemory() override;

    Result Map(u64 address, u64 size, MemoryPermission permission, bool to_owner);
    Result Unmap(u64 address, u64 size, bool from_owner);

private:
    CodeMemory(Ref<Process> process, u64 source)
        : KObject(kType), process_(std::move(process)), source_(source) {}
    Tables& Memory() const;
    Ref<Process> process_;
    u64 source_;
};

} // namespace lichii::os::memory
