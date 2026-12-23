#include "os/kernel/memory/vm.hpp"

#include <sys/mman.h>
#include <unistd.h>

namespace lichii::os::memory {
namespace {

int Protection(MemoryPermission permission) {
    if (permission == MemoryPermission::None) {
        return PROT_NONE;
    }
    return permission == MemoryPermission::ReadWrite ? PROT_READ | PROT_WRITE : PROT_READ;
}

void* Reserve(void* address, u64 size) {
    const int flags = MAP_PRIVATE | MAP_ANONYMOUS | (address ? MAP_FIXED : 0);
    return mmap(address, size, PROT_NONE, flags, -1, 0);
}

} // namespace

Vm::Vm(u64 size_) : size(size_) {
    void* region = Reserve(nullptr, size + 2 * kGuard);
    if (region != MAP_FAILED) {
        reservation_ = static_cast<u8*>(region);
    }
}

Vm::~Vm() {
    if (reservation_) {
        munmap(reservation_, size + 2 * kGuard);
    }
}

u64 Vm::PageSize() {
    return static_cast<u64>(sysconf(_SC_PAGESIZE));
}

bool Vm::Commit(Region range) {
    return Protect(range, MemoryPermission::ReadWrite);
}

bool Vm::Protect(Region range, MemoryPermission permission) {
    return mprotect(Base() + range.address, range.size, Protection(permission)) == 0;
}

void Vm::Discard(Region range) {
    LICHII_ASSERT(Reserve(Base() + range.address, range.size) != MAP_FAILED);
}

int OpenSection();

Section::Section(u64 size, MemoryPermission max_permission) : maximum(max_permission) {
    const int fd = OpenSection();
    if (fd < 0) {
        return;
    }
    handle_ = fd;
    if (ftruncate(fd, static_cast<off_t>(size)) == 0) {
        auto* view = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (view != MAP_FAILED) {
            bytes_ = {static_cast<u8*>(view), size};
        }
    }
}

Section::~Section() {
    if (!bytes_.empty()) {
        munmap(bytes_.data(), bytes_.size());
    }
    if (handle_ >= 0) {
        close(static_cast<int>(handle_));
    }
}

bool Vm::Attach(Region range, const Section& section, MemoryPermission permission) {
    return mmap(Base() + range.address, range.size, Protection(permission), MAP_SHARED | MAP_FIXED,
                static_cast<int>(section.handle_), 0) != MAP_FAILED;
}

void Vm::Detach(Region range) {
    Discard(range);
}

} // namespace lichii::os::memory
