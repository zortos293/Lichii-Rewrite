#include "gpu/memory/tracker.hpp"

#include "base/assert.hpp"
#include "gpu/memory/protection/page.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <map>
#include <vector>

namespace lichii::gpu::memory {
namespace {

struct Pool {
    PoolId id;
    GuestRange range;
    std::unique_ptr<std::atomic<bool>[]> dirty;
    std::map<u64, u64> versions;
    bool retiring{};

    bool Overlaps(GuestRange other) const {
        return other.size && other.address < range.address + range.size &&
               (other.address >= range.address || range.address - other.address < other.size);
    }

    void Mark(u64 offset, u64 end, u64 version) {
        if (end < range.size) {
            versions.try_emplace(end, std::prev(versions.upper_bound(end))->second);
        }
        versions.erase(versions.lower_bound(offset), versions.lower_bound(end));
        versions.emplace(offset, version);
    }

    u64 Version(u64 offset, u64 size) const {
        u64 result{};
        for (auto it = std::prev(versions.upper_bound(offset));
             it != versions.end() && it->first < offset + size; ++it) {
            result = std::max(result, it->second);
        }
        return result;
    }
};

static_assert(std::atomic<bool>::is_always_lock_free);

} // namespace

struct Tracker::Watches final : cpu::fault::GpuTracker {
    struct Watch {
        GuestRange range;
        std::atomic<bool>* dirty;
    };

    cpu::Arena arena;
    u64 page;
    std::vector<Pool> pools;
    std::vector<Watch> snapshot;
    const Watch* first{};
    std::size_t count{};
    bool active{};

    Watches(cpu::Arena memory, u64 size) : arena{memory}, page{size} {}

    auto Find(PoolId id) { return std::ranges::find(pools, id, &Pool::id); }

    bool Protect(GuestRange range, bool writable) const {
        auto* start = arena.base + range.address;
        if (SetWritable(start, range.size, writable)) {
            return true;
        }
        // VirtualProtect cannot cross reservation boundaries, even for adjacent writable pages.
        for (u64 offset = 0; offset < range.size; offset += page) {
            if (!SetWritable(start + offset, page, writable)) {
                return false;
            }
        }
        return true;
    }

    bool Repair(u64 address, cpu::Access access) noexcept override {
        if (!active || access != cpu::Access::Write) {
            return false;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const auto& pool = first[i];
            const u64 offset = address - pool.range.address;
            if (offset < pool.range.size) {
                if (!SetWritable(arena.base + (address & ~(page - 1)), page, true)) {
                    return false;
                }
                pool.dirty[offset / page].store(true, std::memory_order_relaxed);
                return true;
            }
        }
        return false;
    }
};

Tracker::Tracker(cpu::Arena arena, u64 host_page)
    : watches_{std::make_shared<Watches>(arena, host_page)},
      token_{cpu::fault::RegisterGpu(arena, watches_)} {}

std::unique_ptr<Tracker> Tracker::Create(cpu::Arena arena, u64 host_page) {
    const auto native_page = NativePageSize();
    if (!std::has_single_bit(host_page) || host_page < native_page || host_page > cpu::Arena::kGuard ||
        reinterpret_cast<std::uintptr_t>(arena.base) % native_page) {
        return {};
    }
    std::unique_ptr<Tracker> tracker{new Tracker(arena, host_page)};
    if (!tracker->token_) {
        return {};
    }
    return tracker;
}

Tracker::~Tracker() {
    EndCpu();
}

bool Tracker::Map(PoolId id, GuestRange range, std::span<std::byte> checked_rw) {
    const auto& [address, size] = range;
    const auto& arena = watches_->arena;
    const u64 limit = u64{1} << arena.address_bits;
    const u64 page = watches_->page;
    if (watches_->active || changing_ || id == PoolId{} || !size || address % page || size % page ||
        address >= limit || size > limit - address || checked_rw.size() != size ||
        checked_rw.data() != arena.base + address || Contains(id) ||
        std::ranges::any_of(watches_->pools, [&](const Pool& pool) { return pool.Overlaps(range); })) {
        return false;
    }
    watches_->pools.push_back(
        {id, range, std::make_unique<std::atomic<bool>[]>(size / page), {{0, ++version_}}});
    return true;
}

void Tracker::BeginChange(GuestRange range) {
    EndCpu();
    changing_ = true;
    for (auto& pool : watches_->pools) {
        pool.retiring |= pool.Overlaps(range);
    }
}

void Tracker::EndChange(bool committed) {
    if (committed) {
        std::erase_if(watches_->pools, [](const Pool& pool) { return pool.retiring; });
    } else {
        for (auto& pool : watches_->pools) {
            pool.retiring = false;
        }
    }
    changing_ = false;
}

bool Tracker::Contains(PoolId id) const {
    return watches_->Find(id) != watches_->pools.end();
}

bool Tracker::BeginCpu() {
    if (changing_ || watches_->active) {
        return false;
    }
    auto& snapshot = watches_->snapshot;
    snapshot.clear();
    snapshot.reserve(watches_->pools.size());
    for (const auto& pool : watches_->pools) {
        snapshot.push_back({pool.range, pool.dirty.get()});
        if (!watches_->Protect(pool.range, false)) {
            for (const auto& restore : snapshot) {
                LICHII_ASSERT(watches_->Protect(restore.range, true));
            }
            return false;
        }
    }
    watches_->first = snapshot.data();
    watches_->count = snapshot.size();
    watches_->active = true;
    return true;
}

void Tracker::EndCpu() {
    if (!watches_->active) {
        return;
    }
    watches_->active = false;
    watches_->first = nullptr;
    watches_->count = 0;
    const auto page = watches_->page;
    for (auto& pool : watches_->pools) {
        LICHII_ASSERT(watches_->Protect(pool.range, true));
        for (u64 i = 0; i < pool.range.size / page; ++i) {
            if (pool.dirty[i].exchange(false, std::memory_order_relaxed)) {
                pool.Mark(i * page, (i + 1) * page, ++version_);
            }
        }
    }
}

void Tracker::Invalidate(GuestRange written) {
    for (auto& pool : watches_->pools) {
        if (pool.Overlaps(written)) {
            const auto offset = std::max(written.address, pool.range.address) - pool.range.address;
            const auto skip = pool.range.address + offset - written.address;
            pool.Mark(offset, offset + std::min(written.size - skip, pool.range.size - offset), ++version_);
        }
    }
}

std::optional<BufferRange> Tracker::Resolve(PoolId id, u64 offset, u64 size) const {
    const auto pool = watches_->Find(id);
    if (watches_->active || changing_ || pool == watches_->pools.end() || !size ||
        offset >= pool->range.size || size > pool->range.size - offset) {
        return {};
    }
    return BufferRange{id, offset, size, pool->Version(offset, size)};
}

std::span<const std::byte> Tracker::View(BufferRange range) const {
    if (Resolve(range.pool, range.offset, range.size) != range) {
        return {};
    }
    const auto address = watches_->Find(range.pool)->range.address;
    return {watches_->arena.base + address + range.offset, range.size};
}

bool Tracker::Write(BufferRange range, std::span<const std::byte> bytes) {
    if (bytes.size() != range.size || Resolve(range.pool, range.offset, range.size) != range) {
        return false;
    }
    auto pool = watches_->Find(range.pool);
    std::memmove(watches_->arena.base + pool->range.address + range.offset, bytes.data(), bytes.size());
    pool->Mark(range.offset, range.offset + range.size, ++version_);
    return true;
}

} // namespace lichii::gpu::memory
