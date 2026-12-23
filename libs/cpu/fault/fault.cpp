#include "cpu/fault/fault.hpp"

#include <atomic>
#include <limits>
#include <map>
#include <mutex>

#include "cpu/fault/platform.hpp"

namespace lichii::cpu::fault {
namespace {

struct Slot {
    unsigned bits;
    std::size_t active{};
    std::shared_ptr<GpuTracker> tracker{};
};

std::mutex g_mutex;
std::map<std::byte*, Slot> g_slots;
constinit thread_local std::atomic<Frame*> g_frame{};
static_assert(decltype(g_frame)::is_always_lock_free);

bool Valid(Arena arena) {
    const auto base = reinterpret_cast<std::uintptr_t>(arena.base);
    return arena.address_bits >= Arena::kMinAddressBits && arena.address_bits <= Arena::kMaxAddressBits &&
           base >= Arena::kGuard &&
           base <=
               std::numeric_limits<std::uintptr_t>::max() - (u64{1} << arena.address_bits) - Arena::kGuard;
}

} // namespace

std::unique_ptr<Registration> RegisterGpu(Arena arena, std::shared_ptr<GpuTracker> tracker) {
    if (!Valid(arena) || !tracker)
        return {};
    std::unique_ptr<Registration> token(new Registration);
    const std::scoped_lock lock(g_mutex);
    const auto [slot, inserted] = g_slots.try_emplace(arena.base, Slot{.bits = arena.address_bits});
    if (!inserted)
        return {};
    slot->second.tracker = std::move(tracker);
    token->base_ = arena.base;
    return token;
}

Registration::~Registration() {
    if (!base_)
        return;
    std::shared_ptr<GpuTracker> release;
    const std::scoped_lock lock(g_mutex);
    auto slot = g_slots.find(base_);
    release = std::move(slot->second.tracker);
    if (slot->second.active == 0)
        g_slots.erase(slot);
}

Frame* ExchangeFrame(Frame* frame) noexcept {
    return g_frame.exchange(frame, std::memory_order_acq_rel);
}

HostScope::HostScope() noexcept : frame_(ExchangeFrame(nullptr)) {}
HostScope::~HostScope() {
    ExchangeFrame(frame_);
}

Action Dispatch(Frame& frame, std::uintptr_t address, std::optional<Access> access) noexcept {
    const auto base = reinterpret_cast<std::uintptr_t>(frame.arena.base);
    if (!access || address < base || address - base >= (u64{1} << frame.arena.address_bits))
        return Action::Forward;
    const u64 offset = address - base;
    if (*access != Access::Execute && frame.tracker && frame.tracker->Repair(offset, *access))
        return Action::Retry;
    frame.exception = {.kind = *access == Access::Execute ? Exception::Kind::InstructionAbort
                                                          : Exception::Kind::DataAbort,
                       .access = *access,
                       .detail = 0,
                       .address = offset};
    return Action::Exit;
}

std::expected<std::optional<Exception>, Error> Run(Arena arena, Entry entry, void* context) {
    if (!Valid(arena))
        return std::unexpected(Error::InvalidArena);
    if (g_frame.load(std::memory_order_relaxed))
        return std::unexpected(Error::Busy);
    static const bool installed = Install();
    if (!installed)
        return std::unexpected(Error::InstallFailed);
    std::shared_ptr<GpuTracker> tracker;
    {
        const std::scoped_lock lock(g_mutex);
        auto& slot = g_slots.try_emplace(arena.base, Slot{.bits = arena.address_bits}).first->second;
        if (slot.bits != arena.address_bits)
            return std::unexpected(Error::InvalidArena);
        ++slot.active;
        tracker = slot.tracker;
    }
    Frame frame{arena, tracker.get()};
    auto result = Enter(frame, entry, context);
    {
        const std::scoped_lock lock(g_mutex);
        auto slot = g_slots.find(arena.base);
        if (--slot->second.active == 0 && !slot->second.tracker)
            g_slots.erase(slot);
    }
    return result;
}

} // namespace lichii::cpu::fault
