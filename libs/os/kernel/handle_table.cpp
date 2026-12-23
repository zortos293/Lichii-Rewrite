#include "os/kernel/handle_table.hpp"

#include "os/kernel/kernel.results.hpp"

namespace lichii::os {
namespace {

// Mesosphere's layout: the slot in bits 0 to 14 and a serial, never 0, in bits 15 to 29.
constexpr u32 kSerialShift = 15;
constexpr u32 kSlotMask = (1 << kSerialShift) - 1;
constexpr u16 kMaxSerial = (1 << 15) - 1;

} // namespace

HandleTable::HandleTable(u32 capacity) : slots_(capacity) {
    LICHII_ASSERT(capacity <= kMaxHandles);
    free_.reserve(capacity);
    for (u32 slot = capacity; slot > 0; --slot) {
        free_.push_back(static_cast<u16>(slot - 1));
    }
}

std::expected<Handle, Result> HandleTable::Add(Ref<KObject> object) {
    LICHII_ASSERT(object);
    const std::scoped_lock lock{mutex_};
    if (free_.empty()) {
        return std::unexpected{result::svc::kOutOfHandles};
    }
    const u16 slot = free_.back();
    free_.pop_back();
    slots_[slot] = {std::move(object), next_serial_};
    const Handle handle{static_cast<u32>(next_serial_) << kSerialShift | slot};
    next_serial_ = next_serial_ == kMaxSerial ? 1 : static_cast<u16>(next_serial_ + 1);
    return handle;
}

bool HandleTable::Close(Handle handle) {
    Ref<KObject> closed;
    const std::scoped_lock lock{mutex_};
    const Slot* const found = FindSlot(handle);
    if (!found) {
        return false;
    }
    const auto slot = static_cast<u16>(found - slots_.data());
    closed = std::exchange(slots_[slot].object, nullptr);
    free_.push_back(slot);
    return true;
}

void HandleTable::Clear() {
    std::vector<Ref<KObject>> closed;
    const std::scoped_lock lock{mutex_};
    for (u32 slot = 0; slot < slots_.size(); ++slot) {
        if (slots_[slot].object) {
            closed.push_back(std::exchange(slots_[slot].object, nullptr));
            free_.push_back(static_cast<u16>(slot));
        }
    }
}

u32 HandleTable::Count() const {
    const std::scoped_lock lock{mutex_};
    return static_cast<u32>(slots_.size() - free_.size());
}

Ref<KObject> HandleTable::FindObject(Handle handle) const {
    const std::scoped_lock lock{mutex_};
    const Slot* const slot = FindSlot(handle);
    return slot ? slot->object : nullptr;
}

const HandleTable::Slot* HandleTable::FindSlot(Handle handle) const {
    const u32 slot = handle.value & kSlotMask;
    if (slot >= slots_.size() || !slots_[slot].object ||
        handle.value >> kSerialShift != slots_[slot].serial) {
        return nullptr;
    }
    return &slots_[slot];
}

} // namespace lichii::os
