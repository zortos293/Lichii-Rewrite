// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project

#include "os/kernel/memory/tables.hpp"

#include <bit>
#include <new>

namespace lichii::os::memory {
using namespace result::svc;
namespace {

constexpr u64 kMiB = 1 << 20;
constexpr u64 kGiB = 1 << 30;
constexpr auto kPhysical = LimitableResource::PhysicalMemory;
constexpr auto kTransfers = LimitableResource::TransferMemories;

class Loan final : public TransferMemory {
public:
    using TransferMemory::TransferMemory;

    ~Loan() override {
        if (locked) {
            const Region source{Address(), Size()};
            const std::scoped_lock lock{locked->mutex};
            Change change{locked->options.observer, {source}};
            LICHII_ASSERT(locked->Protect(source, Permission::ReadWrite));
            locked->Edit(source, [](Block& b) {
                b.permission = Permission::ReadWrite;
                b.attribute = 0;
                b.loan = nullptr;
            });
            static_cast<void>(change.Done());
        }
        Owner().Limits().Release(kTransfers, 1);
    }

    Tables* locked = nullptr;
};

u64 Pool(const Options& options) {
    if (options.platform == Platform::Switch2) {
        return 9152 * kMiB;
    }
    u64 pool = 3285 * kMiB;
    if (options.memory_gb >= 12) {
        pool = 10 * kGiB;
    } else if (options.memory_gb >= 8) {
        pool = 6964 * kMiB;
    } else if (options.memory_gb >= 6) {
        pool = 4916 * kMiB;
    }
    return std::clamp(options.fit_budget.value_or(pool), 3285 * kMiB, pool);
}

Layout MakeLayout(u64 size, const Options& options) {
    const u64 code = 128 * kMiB;
    if (size < 16 * kGiB) {
        const u64 alias = options.alias32 ? kGiB : 0;
        return {{kGiB + alias, 2 * kGiB - alias}, {kGiB, alias}, {code, kGiB - code}, {size - kGiB, kGiB}};
    }
    if (size == 16 * kGiB) {
        return {{6 * kGiB, 4 * kGiB}, {4 * kGiB, 2 * kGiB}, {10 * kGiB, kGiB}, {11 * kGiB, kGiB}};
    }
    const bool large = options.platform == Platform::Switch2 || options.memory_gb >= 12;
    const u64 heap = (large ? 12 : 8) * kGiB;
    const u64 alias = std::min(64 * kGiB, size - 7 * kGiB - heap);
    const u64 stack = 4 * kGiB + alias + heap;
    return {{4 * kGiB + alias, heap}, {4 * kGiB, alias}, {stack, 2 * kGiB}, {stack + 2 * kGiB, kGiB}};
}

template <typename F>
bool HostRanges(Region r, u64 page, F visit) {
    u64 address = r.address;
    while (address < r.End()) {
        const u64 start = address & ~(page - 1);
        const u64 end = start == address ? std::max(start + page, r.End() & ~(page - 1)) : start + page;
        const Region part{address, std::min(r.End(), end) - address};
        if (!visit(Region{start, end - start}, part)) {
            return false;
        }
        address = end;
    }
    return true;
}

bool CanProtect(const Block& b) {
    return (b.type == Type::Normal || b.type == Type::CodeData || b.type == Type::AliasCodeData) &&
           !(b.attribute & kLocked);
}

} // namespace

u64 FitBudget(u64 available, u64 footprint) {
    const u64 reserve = std::max(256 * kMiB, 700 * kMiB - std::min(footprint, 700 * kMiB));
    return available > reserve + kGiB ? available - reserve : kGiB;
}

Tables::Tables(u64 size, Options config)
    : vm(size), options(std::move(config)), host_page(std::max(Vm::PageSize(), options.minimum_host_page)),
      layout(MakeLayout(size, options)), limits(options.limits ? options.limits : MakeRef<ResourceLimit>()),
      blocks{{0, {}}, {size, {Type::Inaccessible}}} {
    if (!options.limits) {
        LICHII_ASSERT(limits->SetLimit(kPhysical, static_cast<i64>(Pool(options))));
    }
}

Tables::~Tables() {
    LICHII_ASSERT(pins.empty() && code.empty());
    Release(used);
}

std::unique_ptr<Arena> Arena::Create(unsigned address_bits, Options options) {
    if (address_bits < 32 || address_bits > 47 || !std::has_single_bit(options.minimum_host_page) ||
        options.minimum_host_page > kGuard || options.system_resource % kPage != 0 ||
        options.system_resource > Pool(options)) {
        return {};
    }
    auto tables = std::make_unique<Tables>(u64{1} << address_bits, std::move(options));
    if (!tables->vm.Base() || tables->host_page > kGuard || !std::has_single_bit(tables->host_page) ||
        !tables->Reserve(tables->options.system_resource)) {
        return {};
    }
    return std::unique_ptr<Arena>(new Arena(std::move(tables)));
}

Arena::Arena(std::unique_ptr<Tables> tables)
    : AddressSpace(tables->vm.Base(), tables->vm.size), tables_(std::move(tables)) {}
Arena::~Arena() = default;

const Layout& Arena::Regions() const {
    return tables_->layout;
}
Ref<ResourceLimit> Arena::Limits() const {
    return tables_->limits;
}
u64 Arena::HostPage() const {
    return tables_->host_page;
}

std::byte* Arena::CpuBase() const {
    if (HostPage() > kPage && !tables_->options.direct_cpu) {
        return nullptr;
    }
    return reinterpret_cast<std::byte*>(Base());
}

Usage Arena::Accounting() const {
    const auto& t = *tables_;
    const std::scoped_lock lock{t.mutex};
    const u64 limit = static_cast<u64>(t.limits->Limit(kPhysical));
    const u64 total = std::min({limit, Pool(t.options), t.layout.heap.size});
    return {std::max(total, t.used), t.used, t.options.system_resource, t.heap, t.physical};
}

bool Tables::Reserve(u64 amount) {
    if (amount > Pool(options) - used || !limits->Reserve(kPhysical, static_cast<i64>(amount))) {
        return false;
    }
    used += amount;
    return true;
}

void Tables::Release(u64 amount) {
    limits->Release(kPhysical, static_cast<i64>(amount));
    used -= amount;
}

Result Tables::Check(Region r) const {
    if (r.address % kPage) {
        return kInvalidAddress;
    }
    if (!r.size || r.size % kPage) {
        return kInvalidSize;
    }
    if (r.address >= vm.size || r.size > vm.size - r.address) {
        return kInvalidCurrentMemory;
    }
    if (options.direct_cpu && (r.address % host_page || r.size % host_page)) {
        return kInvalidMemoryRegion;
    }
    return kSuccess;
}

MemoryInfo Arena::Query(u64 address) const {
    if (address >= Size()) {
        return {Size(), 0 - Size(), Type::Inaccessible};
    }
    const auto& t = *tables_;
    const std::scoped_lock lock{t.mutex};
    auto first = t.At(address);
    const auto& b = first->second;
    auto end = std::next(first);
    while (first != t.blocks.begin() && b.SameInfo(std::prev(first)->second)) {
        --first;
    }
    while (end->first < Size() && b.SameInfo(end->second)) {
        ++end;
    }
    return {first->first, end->first - first->first, b.type, b.permission, b.attribute};
}

bool Tables::Accessible(Region r, Permission needed) const {
    return All(r, [needed](const Block& b) {
        return b.kind != Kind::Free && b.kind != Kind::Padding &&
               (std::to_underlying(b.permission) & std::to_underlying(needed)) == std::to_underlying(needed);
    });
}

bool Arena::IsAccessible(u64 address, u64 size, Permission needed) const {
    const std::scoped_lock lock{tables_->mutex};
    return tables_->Accessible({address, size}, needed);
}

u8* Pins::Access(u64 address, u64 size, Permission needed) {
    auto* arena = dynamic_cast<Arena*>(&memory_);
    if (!arena || !size) {
        return memory_.Access(address, size, needed);
    }
    auto& t = *arena->tables_;
    const std::scoped_lock lock{t.mutex};
    const Region r{address, size};
    if (address >= arena->Size() || size > arena->Size() - address || !t.Accessible(r, needed)) {
        return nullptr;
    }
    t.pins.emplace(this, r);
    active_ = true;
    return arena->Base() + address;
}

Pins::~Pins() {
    if (active_) {
        auto& t = *static_cast<Arena&>(memory_).tables_;
        const std::scoped_lock lock{t.mutex};
        t.pins.erase(this);
        t.ReapClosed();
    }
}

bool Tables::Pinned(Region r) const {
    return std::ranges::any_of(pins, [r](const auto& pin) { return r.Overlaps(pin.second); });
}

bool Tables::Free(Region r) const {
    return All(r, [](const Block& b) { return b.kind == Kind::Free; });
}

bool Tables::Normal(Region r) const {
    return All(r, [](const Block& b) {
        return b.type == Type::Normal && b.permission == Permission::ReadWrite && b.attribute == 0 &&
               b.kind != Kind::Alias;
    });
}

Permission Tables::HostPermission(Region page, Region replace, Permission permission) const {
    if (page.size == replace.size) {
        return permission;
    }
    auto combine = [&](const Block& b) {
        if (b.permission == Permission::ReadWrite || permission == Permission::None) {
            permission = b.permission;
        }
        return true;
    };
    All({page.address, replace.address - page.address}, combine);
    All({replace.End(), page.End() - replace.End()}, combine);
    return permission;
}

void Tables::Restore(Region r) {
    for (u64 a = r.address; a < r.End();) {
        auto it = At(a);
        const u64 end = std::min(std::next(it)->first, r.End());
        HostRanges({a, end - a}, host_page, [&](Region page, Region part) {
            LICHII_ASSERT(vm.Protect(page, HostPermission(page, part, it->second.permission)));
            return true;
        });
        a = end;
    }
}

bool Tables::Protect(Region r, Permission permission) {
    if (!HostRanges(r, host_page, [&](Region page, Region part) {
            return vm.Protect(page, HostPermission(page, part, permission));
        })) {
        Restore(r);
        return false;
    }
    return true;
}

bool Tables::Commit(Region r) {
    u64 done = 0;
    const bool ok = HostRanges(r, host_page, [&](Region page, Region part) {
        if (page.size == part.size || Free(page)) {
            if (!vm.Commit(page)) {
                return false;
            }
        } else {
            if (!vm.Protect(page, Permission::ReadWrite)) {
                return false;
            }
            std::memset(vm.Base() + part.address, 0, part.size);
        }
        done += part.size;
        return true;
    });
    if (!ok) {
        Discard({r.address, done});
    }
    return ok;
}

void Tables::Discard(Region r) {
    HostRanges(r, host_page, [&](Region page, Region part) {
        if (page.size == part.size || (Free({page.address, part.address - page.address}) &&
                                       Free({part.End(), page.End() - part.End()}))) {
            vm.Discard(page);
        } else {
            LICHII_ASSERT(vm.Protect(page, Permission::ReadWrite));
            std::memset(vm.Base() + part.address, 0, part.size);
            LICHII_ASSERT(vm.Protect(page, HostPermission(page, part, Permission::None)));
        }
        return true;
    });
}

void Tables::Invalidate(Region r) const {
    if (options.observer) {
        options.observer->Invalidate(r);
    }
}

Result Tables::Allocate(Region r, Block block, std::span<const u8> initial) {
    if (!Free(r)) {
        return kInvalidCurrentMemory;
    }
    if (!Reserve(r.size)) {
        return kLimitReached;
    }
    if (!Commit(r)) {
        Release(r.size);
        return kOutOfMemory;
    }
    if (!initial.empty()) {
        std::memcpy(vm.Base() + r.address, initial.data(), initial.size());
    }
    if (block.permission != Permission::ReadWrite && !Protect(r, block.permission)) {
        Discard(r);
        Release(r.size);
        return kOutOfMemory;
    }
    Set(r, block);
    return kSuccess;
}

Result Arena::Map(u64 address, u64 size, Type type, Permission permission, std::span<const u8> initial) {
    auto& t = *tables_;
    const Region r{address, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return result;
    }
    if (initial.size() > size) {
        return kInvalidSize;
    }
    if (type != Type::Normal && type != Type::Stack && type != Type::ThreadLocal && type != Type::Code &&
        type != Type::CodeData) {
        return kInvalidCurrentMemory;
    }
    if (permission != Permission::None && permission != Permission::Read &&
        permission != (type == Type::Code ? Permission::ReadExecute : Permission::ReadWrite)) {
        return kInvalidNewMemoryPermission;
    }
    const std::scoped_lock lock{t.mutex};
    Change change{t.options.observer, {r}};
    auto result = t.Allocate(r, {type, permission, Kind::Private}, initial);
    return result.Ok() ? change.Done() : result;
}

Result Arena::Unmap(u64 address, u64 size) {
    auto& t = *tables_;
    const Region r{address, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return result;
    }
    const std::scoped_lock lock{t.mutex};
    if (!t.All(r, [](const Block& b) { return b.kind == Kind::Private && !(b.attribute & kLocked); })) {
        return kInvalidCurrentMemory;
    }
    if (t.Pinned(r)) {
        return kBusy;
    }
    Change change{t.options.observer, {r}};
    t.Discard(r);
    t.Set(r, {});
    t.Release(size);
    t.Invalidate(r);
    return change.Done();
}

Result Arena::Protect(u64 address, u64 size, Permission permission) {
    auto& t = *tables_;
    const Region r{address, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return result;
    }
    if (permission != Permission::None && permission != Permission::Read &&
        permission != Permission::ReadWrite) {
        return kInvalidNewMemoryPermission;
    }
    const std::scoped_lock lock{t.mutex};
    if (!t.All(r, CanProtect)) {
        return kInvalidCurrentMemory;
    }
    if (t.Pinned(r)) {
        return kBusy;
    }
    Change change{t.options.observer, {r}};
    if (!t.Protect(r, permission)) {
        return kOutOfMemory;
    }
    t.Edit(r, [&](Block& b) { b.permission = permission; });
    return change.Done();
}

std::expected<Ref<TransferMemory>, Result> Arena::CreateTransferMemory(Process& owner, Region source,
                                                                       Permission permission) {
    auto& t = *tables_;
    if (&owner.Memory() != this) {
        return std::unexpected{result::svc::kInvalidHandle};
    }
    if (auto result = t.Check(source); !result.Ok()) {
        return std::unexpected{result};
    }
    if (permission != Permission::None && permission != Permission::Read &&
        permission != Permission::ReadWrite) {
        return std::unexpected{kInvalidNewMemoryPermission};
    }
    if (!owner.Limits().Reserve(kTransfers, 1)) {
        return std::unexpected{kLimitReached};
    }
    Ref<Loan> loan{new (std::nothrow) Loan(Ref<Process>{&owner}, source.address, source.size, permission)};
    if (!loan) {
        owner.Limits().Release(kTransfers, 1);
        return std::unexpected{kOutOfResource};
    }
    const std::scoped_lock lock{t.mutex};
    const auto type = t.At(source.address)->second.type;
    if (!t.All(source, [type](const Block& b) {
            return b.type == type && CanProtect(b) && b.attribute == 0 &&
                   b.permission == Permission::ReadWrite;
        })) {
        return std::unexpected{kInvalidCurrentMemory};
    }
    if (t.Pinned(source)) {
        return std::unexpected{kBusy};
    }
    Change change{t.options.observer, {source}};
    if (!t.Protect(source, permission)) {
        return std::unexpected{kOutOfMemory};
    }
    try {
        t.Edit(source, [&](Block& b) {
            b.permission = permission;
            b.attribute = kLocked;
            b.loan = loan.Get();
        });
    } catch (const std::bad_alloc&) {
        LICHII_ASSERT(t.Protect(source, Permission::ReadWrite));
        return std::unexpected{kOutOfResource};
    }
    loan->locked = &t;
    static_cast<void>(change.Done());
    return loan;
}

Result Arena::SetAttribute(u64 address, u64 size, u32 mask, u32 value) {
    auto& t = *tables_;
    const Region r{address, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return result;
    }
    if ((value & ~mask) || (mask & ~kUncached)) {
        return kInvalidCombination;
    }
    const std::scoped_lock lock{t.mutex};
    if (!t.All(r, CanProtect)) {
        return kInvalidCurrentMemory;
    }
    Change change{t.options.observer, {r}};
    t.Edit(r, [&](Block& b) { b.attribute = (b.attribute & ~mask) | value; });
    return change.Done();
}

Result Arena::SetHeapSize(u64 size) {
    auto& t = *tables_;
    const std::scoped_lock lock{t.mutex};
    const Region heap = t.layout.heap;
    if (size % (2 * kMiB) || size >= std::max(heap.size, 8 * kGiB)) {
        return kInvalidSize;
    }
    const u64 other = t.used - t.options.system_resource - t.physical - t.heap;
    if (size == t.heap) {
        return kSuccess;
    }
    if (size > t.heap) {
        if (size > heap.size || other > heap.size - size ||
            (t.options.heap_max && size > t.options.heap_max)) {
            return kOutOfMemory;
        }
        const Region r{heap.address + t.heap, size - t.heap};
        Change change{t.options.observer, {r}};
        auto result = t.Allocate(r, {Type::Normal, Permission::ReadWrite, Kind::Heap});
        if (!result.Ok()) {
            return result;
        }
        t.heap = size;
        return change.Done();
    }
    const Region r{heap.address + size, t.heap - size};
    if (!t.Normal(r)) {
        return kInvalidCurrentMemory;
    }
    if (t.Pinned(r)) {
        return kBusy;
    }
    Change change{t.options.observer, {r}};
    t.Discard(r);
    t.Set(r, {});
    t.Release(r.size);
    t.heap = size;
    return change.Done();
}

Result Tables::Physical(Region r, bool map) {
    if (auto result = Check(r); !result.Ok() && result != kInvalidCurrentMemory) {
        return result;
    }
    if (r.End() <= r.address) {
        return kInvalidMemoryRegion;
    }
    if (!options.system_resource) {
        return kInvalidState;
    }
    if (!layout.alias.Contains(r)) {
        return kInvalidMemoryRegion;
    }
    const std::scoped_lock lock{mutex};
    std::vector<Region> changes;
    for (auto it = At(r.address); it->first < r.End(); ++it) {
        const auto& b = it->second;
        if (b.kind != Kind::Free && (b.kind != Kind::Physical || b.attribute != 0)) {
            return kInvalidCurrentMemory;
        }
        if (map == (b.kind == Kind::Free)) {
            const u64 address = std::max(it->first, r.address);
            const Region part{address, std::min(std::next(it)->first, r.End()) - address};
            if (Pinned(part)) {
                return kBusy;
            }
            changes.push_back(part);
        }
    }
    Change change{options.observer, {r}};
    u64 added = 0;
    for (Region part : changes) {
        if (map) {
            auto result = Allocate(part, {Type::Normal, Permission::ReadWrite, Kind::Physical});
            if (!result.Ok()) {
                for (Region rollback : changes) {
                    if (rollback.address == part.address) {
                        break;
                    }
                    Discard(rollback);
                    Set(rollback, {});
                }
                Release(added);
                return result;
            }
            added += part.size;
        } else {
            Discard(part);
            Set(part, {});
            Release(part.size);
            physical -= part.size;
        }
    }
    physical += added;
    return change.Done();
}

Result Arena::MapPhysical(u64 address, u64 size) {
    return tables_->Physical({address, size}, true);
}
Result Arena::UnmapPhysical(u64 address, u64 size) {
    return tables_->Physical({address, size}, false);
}

} // namespace lichii::os::memory
