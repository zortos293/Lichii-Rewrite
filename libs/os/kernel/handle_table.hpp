#pragma once

#include <expected>
#include <mutex>
#include <vector>

#include "os/kernel/object.hpp"
#include "os/kernel/result.hpp"

namespace lichii::os {

// A guest's name for a kernel object, valid in one process.
struct Handle {
    u32 value = 0;

    bool operator==(const Handle&) const = default;
};

inline constexpr Handle kInvalidHandle{0};
inline constexpr Handle kCurrentThread{0xFFFF8000};
inline constexpr Handle kCurrentProcess{0xFFFF8001};

// Safe to use from any thread. An object is always let go of outside the lock.
class HandleTable {
public:
    static constexpr u32 kMaxHandles = 1024;

    explicit HandleTable(u32 capacity = kMaxHandles);

    // kOutOfHandles when it is full. The object must not be null.
    std::expected<Handle, Result> Add(Ref<KObject> object);

    // False for a handle that names nothing.
    bool Close(Handle handle);

    // Every handle, at the end of the process. Objects that hold the process are freed by this.
    void Clear();

    // Null for a handle that names nothing or another kind of object. kCurrentThread and kCurrentProcess are
    // not in the table: Thread::Find takes them.
    template <class T>
    Ref<T> Find(Handle handle) const {
        return Cast<T>(FindObject(handle));
    }

    u32 Count() const;

private:
    struct Slot {
        Ref<KObject> object;
        u16 serial = 0;
    };

    Ref<KObject> FindObject(Handle handle) const;
    const Slot* FindSlot(Handle handle) const;

    mutable std::mutex mutex_;
    std::vector<Slot> slots_;
    std::vector<u16> free_;
    u16 next_serial_ = 1;
};

} // namespace lichii::os
