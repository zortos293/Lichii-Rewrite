#pragma once

#include <map>

#include "os/kernel/memory/memory.hpp"

namespace lichii::os::memory {

class Section final : public SharedMemory {
public:
    Section(u64 size, MemoryPermission maximum);
    ~Section() override;
    std::span<u8> Bytes() const override { return bytes_; }
    const MemoryPermission maximum;

private:
    friend class Vm;
    std::intptr_t handle_ = -1;
    std::span<u8> bytes_;
};

class Vm {
public:
    explicit Vm(u64 size);
    ~Vm();
    Vm(const Vm&) = delete;
    Vm& operator=(const Vm&) = delete;
    static u64 PageSize();
    u8* Base() const { return reservation_ ? reservation_ + kGuard : nullptr; }

    bool Commit(Region range);
    bool Protect(Region range, MemoryPermission permission);
    void Discard(Region range);
    bool Attach(Region range, const Section& section, MemoryPermission permission);
    void Detach(Region range);

    const u64 size;

private:
    u8* reservation_ = nullptr;
    struct Allocation {
        u64 size;
        u64 committed;
        bool shared;
    };
    std::map<u64, Allocation> allocations_;
    bool Replace(Region range, const Section* section, MemoryPermission permission);
    void Coalesce(Region range);
};

} // namespace lichii::os::memory
