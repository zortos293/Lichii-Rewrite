#pragma once

#include <algorithm>
#include <map>
#include <vector>

#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/vm.hpp"

namespace lichii::os::memory {

using Permission = MemoryPermission;
using Type = MemoryType;

enum class Kind { Free, Private, Heap, Physical, Alias, ProcessCode, Shared, CodeView, Padding };

struct Block {
    Type type = Type::Free;
    Permission permission = Permission::None;
    Kind kind = Kind::Free;
    u32 attribute = 0;
    u64 offset = 0;
    Ref<Section> section{};
    const TransferMemory* loan = nullptr;

    bool SameInfo(const Block& b) const {
        return type == b.type && permission == b.permission && attribute == b.attribute;
    }
    bool operator==(const Block&) const = default;
};

struct CodeViews {
    Ref<Section> section;
    std::array<Region, 2> views{};
    bool closing = false;
};

class Change {
public:
    Change(Observer* observer, std::initializer_list<Region> regions) : observer_(observer) {
        if (observer_) {
            observer_->Begin(regions);
        }
    }
    ~Change() {
        if (observer_) {
            observer_->End(committed_);
        }
    }
    Result Done() {
        committed_ = true;
        return kSuccess;
    }

private:
    Observer* observer_;
    bool committed_ = false;
};

class Tables {
public:
    Tables(u64 size, Options options);
    ~Tables();

    Result Check(Region r) const;
    bool Accessible(Region r, Permission needed) const;
    bool Pinned(Region r) const;
    bool Free(Region r) const;
    bool Normal(Region r) const;
    bool Reserve(u64 amount);
    void Release(u64 amount);
    bool Commit(Region r);
    void Discard(Region r);
    bool Protect(Region r, Permission permission);
    void Invalidate(Region r) const;
    Result Allocate(Region r, Block block, std::span<const u8> initial = {});
    Result Physical(Region r, bool map);
    Result View(Region dst, Region src, bool code, bool map);
    Result Attach(Region r, Ref<Section> section, Type type, Permission permission, Kind kind);
    void Detach(Region r);
    void ReapClosed();

    auto At(u64 address) const { return std::prev(blocks.upper_bound(address)); }

    template <typename F>
    bool All(Region r, F check) const {
        if (!r.size) {
            return true;
        }
        for (auto it = At(r.address); it->first < r.End(); ++it) {
            if (!check(it->second)) {
                return false;
            }
        }
        return true;
    }

    template <typename F>
    void Edit(Region r, F change) {
        const auto end = Split(r.End());
        for (auto it = Split(r.address); it != end;) {
            change(it->second);
            Merge(it++);
        }
        Merge(end);
    }

    void Set(Region r, const Block& block) {
        Edit(r, [&](Block& b) { b = block; });
    }

    Vm vm;
    const Options options;
    const u64 host_page;
    const Layout layout;
    const Ref<ResourceLimit> limits;
    mutable std::mutex mutex;
    std::map<u64, Block> blocks;
    std::multimap<const Pins*, Region> pins;
    std::map<u64, CodeViews> code;
    u64 used = 0;
    u64 heap = 0;
    u64 physical = 0;

private:
    std::map<u64, Block>::iterator Split(u64 address) {
        return blocks.try_emplace(address, At(address)->second).first;
    }
    void Merge(std::map<u64, Block>::iterator it) {
        if (it != blocks.begin() && it->first != vm.size && it->second == std::prev(it)->second) {
            blocks.erase(it);
        }
    }
    Permission HostPermission(Region page, Region replace, Permission permission) const;
    void Restore(Region r);
};

} // namespace lichii::os::memory
