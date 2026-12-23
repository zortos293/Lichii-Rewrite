#include "os/kernel/memory/vm.hpp"

#include <algorithm>
#include <windows.h>

namespace lichii::os::memory {
namespace {

DWORD Protection(MemoryPermission permission) {
    if (permission == MemoryPermission::None) {
        return PAGE_NOACCESS;
    }
    return permission == MemoryPermission::ReadWrite ? PAGE_READWRITE : PAGE_READONLY;
}

} // namespace

Vm::Vm(u64 size_) : size(size_) {
    reservation_ =
        static_cast<u8*>(VirtualAlloc2(nullptr, nullptr, size + 2 * kGuard,
                                       MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0));
}

Vm::~Vm() {
    if (reservation_) {
        while (!allocations_.empty()) {
            const auto [address, block] = *allocations_.begin();
            if (block.shared) {
                Detach({address, block.size});
            } else {
                LICHII_ASSERT(
                    VirtualFree(Base() + address, block.size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER));
                allocations_.erase(address);
                Coalesce({address, block.size});
            }
        }
        LICHII_ASSERT(VirtualFree(reservation_, 0, MEM_RELEASE));
    }
}

u64 Vm::PageSize() {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwPageSize;
}

void Vm::Coalesce(Region range) {
    const auto next = allocations_.lower_bound(range.address);
    auto* begin = reservation_;
    if (next != allocations_.begin()) {
        const auto& [address, block] = *std::prev(next);
        begin = Base() + address + block.size;
    }
    auto* end = Base() + (next == allocations_.end() ? size + kGuard : next->first);
    if (static_cast<u64>(end - begin) != range.size) {
        LICHII_ASSERT(
            VirtualFree(begin, static_cast<u64>(end - begin), MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS));
    }
}

bool Vm::Replace(Region range, const Section* section, MemoryPermission permission) {
    auto* address = Base() + range.address;
    const auto next = allocations_.lower_bound(range.address);
    if (next != allocations_.end() && next->first < range.End()) {
        return false;
    }
    bool exact = false;
    if (next != allocations_.begin()) {
        const auto& [start, block] = *std::prev(next);
        if (start + block.size > range.address) {
            return false;
        }
        exact =
            start + block.size == range.address && next != allocations_.end() && next->first == range.End();
    }
    if (!exact && !VirtualFree(address, range.size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
        return false;
    }
    auto* view =
        section
            ? MapViewOfFile3(reinterpret_cast<HANDLE>(section->handle_), nullptr, address, 0, range.size,
                             MEM_REPLACE_PLACEHOLDER, Protection(permission), nullptr, 0)
            : VirtualAlloc2(nullptr, address, range.size, MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER,
                            PAGE_READWRITE, nullptr, 0);
    if (!view) {
        Coalesce(range);
        return false;
    }
    allocations_.emplace(range.address, Allocation{range.size, range.size, section != nullptr});
    return true;
}

bool Vm::Commit(Region range) {
    for (u64 address = range.address; address < range.End();) {
        auto next = allocations_.upper_bound(address);
        u64 end = next == allocations_.end() ? range.End() : std::min(range.End(), next->first);
        bool ok = false;
        if (next != allocations_.begin() && std::prev(next)->first + std::prev(next)->second.size > address) {
            auto& [base, block] = *std::prev(next);
            end = std::min(end, base + block.size);
            ok = VirtualAlloc(Base() + address, end - address, MEM_COMMIT, PAGE_READWRITE) != nullptr;
            if (ok) {
                block.committed += end - address;
            }
        } else {
            ok = Replace({address, end - address}, nullptr, MemoryPermission::ReadWrite);
        }
        if (!ok) {
            Discard({range.address, address - range.address});
            return false;
        }
        address = end;
    }
    return true;
}

bool Vm::Protect(Region range, MemoryPermission permission) {
    for (u64 address = range.address; address < range.End();) {
        const auto& [start, block] = *std::prev(allocations_.upper_bound(address));
        const u64 end = std::min(range.End(), start + block.size);
        DWORD previous;
        if (!VirtualProtect(Base() + address, end - address, Protection(permission), &previous)) {
            return false;
        }
        address = end;
    }
    return true;
}

void Vm::Discard(Region range) {
    for (u64 address = range.address; address < range.End();) {
        auto it = std::prev(allocations_.upper_bound(address));
        auto& [start, block] = *it;
        const u64 end = std::min(range.End(), start + block.size);
        block.committed -= end - address;
        if (block.committed == 0) {
            LICHII_ASSERT(VirtualFree(Base() + start, block.size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER));
            const Region hole{start, block.size};
            allocations_.erase(it);
            Coalesce(hole);
        } else {
            LICHII_ASSERT(VirtualFree(Base() + address, end - address, MEM_DECOMMIT));
        }
        address = end;
    }
}

Section::Section(u64 size, MemoryPermission max_permission) : maximum(max_permission) {
    HANDLE handle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                       static_cast<DWORD>(size >> 32), static_cast<DWORD>(size), nullptr);
    if (handle) {
        handle_ = reinterpret_cast<std::intptr_t>(handle);
        if (auto* view = MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, size)) {
            bytes_ = {static_cast<u8*>(view), size};
        }
    }
}

Section::~Section() {
    if (!bytes_.empty()) {
        UnmapViewOfFile(bytes_.data());
    }
    if (handle_ != -1) {
        CloseHandle(reinterpret_cast<HANDLE>(handle_));
    }
}

bool Vm::Attach(Region range, const Section& section, MemoryPermission permission) {
    return Replace(range, &section, permission);
}

void Vm::Detach(Region range) {
    LICHII_ASSERT(UnmapViewOfFile2(GetCurrentProcess(), Base() + range.address, MEM_PRESERVE_PLACEHOLDER));
    allocations_.erase(range.address);
    Coalesce(range);
}

} // namespace lichii::os::memory
