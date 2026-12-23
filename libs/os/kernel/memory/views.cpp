// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project

#include "os/kernel/memory/tables.hpp"

namespace lichii::os::memory {
using namespace result::svc;
namespace {

bool CanPlace(const Layout& layout, Region view, Type type) {
    return !view.Overlaps(layout.alias) && !view.Overlaps(layout.heap) &&
           (type == Type::Shared || !view.Overlaps(layout.kernel));
}

Region HostFootprint(Region view, u64 page) {
    return {view.address, (view.size + page - 1) & ~(page - 1)};
}

void Lock(Block& b) {
    b.attribute = kLocked;
    b.permission = Permission::None;
}

void Unlock(Block& b) {
    b.attribute = 0;
    b.permission = Permission::ReadWrite;
}

} // namespace

Result Arena::ProtectCode(u64 address, u64 size, Permission permission) {
    auto& t = *tables_;
    const Region r{address, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return result;
    }
    if (permission != Permission::ReadExecute && permission != Permission::ReadWrite &&
        permission != Permission::Read && permission != Permission::None) {
        return kInvalidNewMemoryPermission;
    }
    const std::scoped_lock lock{t.mutex};
    if (!t.All(r, [](const Block& b) {
            return (b.type == Type::Code || b.type == Type::AliasCode) && b.attribute == 0;
        })) {
        return kInvalidCurrentMemory;
    }
    if (t.Pinned(r)) {
        return kBusy;
    }
    Change change{t.options.observer, {r}};
    if (!t.Protect(r, permission)) {
        return kOutOfMemory;
    }
    t.Edit(r, [&](Block& b) {
        b.permission = permission;
        if (permission == Permission::ReadWrite) {
            b.type = b.type == Type::Code ? Type::CodeData : Type::AliasCodeData;
        }
    });
    t.Invalidate(r);
    return change.Done();
}

Result Tables::View(Region dst, Region src, bool executable, bool map) {
    if (auto result = Check(dst); !result.Ok()) {
        return result;
    }
    if (auto result = Check(src); !result.Ok()) {
        return result;
    }
    Type type = Type::AliasCode;
    if (executable) {
        if (!CanPlace(layout, dst, type)) {
            return kInvalidCurrentMemory;
        }
    } else if (layout.alias.Contains(dst)) {
        type = Type::Normal;
    } else if (layout.stack.Contains(dst)) {
        type = Type::Stack;
    } else {
        return kInvalidMemoryRegion;
    }
    const auto kind = executable ? Kind::ProcessCode : Kind::Alias;
    const std::scoped_lock lock{mutex};
    if (Pinned(src) || Pinned(dst)) {
        return kBusy;
    }
    const auto& source = At(src.address)->second;
    const bool image_data = source.type == Type::CodeData || source.type == Type::AliasCodeData;
    if (source.type != Type::Normal && (executable || !image_data)) {
        return kInvalidCurrentMemory;
    }
    if (source.permission != (map ? Permission::ReadWrite : Permission::None) ||
        source.attribute != (map ? 0 : kLocked) ||
        !All(src, [&](const Block& b) { return b.SameInfo(source) && b.kind != Kind::Alias; })) {
        return kInvalidCurrentMemory;
    }
    if (map) {
        if (!Free(dst)) {
            return kInvalidCurrentMemory;
        }
        Change change{options.observer, {src, dst}};
        if (!Commit(dst)) {
            return kOutOfMemory;
        }
        std::memcpy(vm.Base() + dst.address, vm.Base() + src.address, src.size);
        const auto permission = executable ? Permission::None : Permission::ReadWrite;
        Set(dst, {type, permission, kind, 0, src.address - dst.address});
        if (!Protect(dst, permission) || !Protect(src, Permission::None)) {
            Discard(dst);
            Set(dst, {});
            return kOutOfMemory;
        }
        Edit(src, Lock);
        return change.Done();
    }
    if (!All(dst, [kind](const Block& b) { return b.kind == kind && b.attribute == 0; })) {
        return kInvalidCurrentMemory;
    }
    if (!All(dst, [&](const Block& b) { return b.offset == src.address - dst.address; })) {
        return kInvalidMemoryRegion;
    }
    Change change{options.observer, {src, dst}};
    if (!Protect(src, Permission::ReadWrite)) {
        return kOutOfMemory;
    }
    Edit(src, Unlock);
    if (!Protect(dst, Permission::Read)) {
        Edit(src, Lock);
        Restore(src);
        return kOutOfMemory;
    }
    std::memcpy(vm.Base() + src.address, vm.Base() + dst.address, src.size);
    Discard(dst);
    Set(dst, {});
    if (executable) {
        Invalidate(src);
        Invalidate(dst);
    }
    return change.Done();
}

Result Arena::MapMemory(u64 destination, u64 source, u64 size) {
    return tables_->View({destination, size}, {source, size}, false, true);
}
Result Arena::UnmapMemory(u64 destination, u64 source, u64 size) {
    return tables_->View({destination, size}, {source, size}, false, false);
}
Result Arena::MapProcessCode(u64 destination, u64 source, u64 size) {
    return tables_->View({destination, size}, {source, size}, true, true);
}
Result Arena::UnmapProcessCode(u64 destination, u64 source, u64 size) {
    return tables_->View({destination, size}, {source, size}, true, false);
}

Ref<SharedMemory> CreateShared(u64 size, Permission maximum) {
    if (!size || size % kPage || size > (u64{1} << 47) ||
        (maximum != Permission::Read && maximum != Permission::ReadWrite)) {
        return {};
    }
    auto memory = MakeRef<Section>(size, maximum);
    if (memory->Bytes().empty()) {
        return {};
    }
    return memory;
}

Result Tables::Attach(Region r, Ref<Section> section, Type type, Permission permission, Kind kind) {
    if (r.size != section->Bytes().size()) {
        return kInvalidSize;
    }
    const auto footprint = HostFootprint(r, host_page);
    const bool partial = footprint.size != r.size;
    if (!CanPlace(layout, footprint, type) || r.address % host_page ||
        (partial && (kind != Kind::Shared || permission != Permission::Read))) {
        return kInvalidMemoryRegion;
    }
    if (!Free(footprint)) {
        return kInvalidCurrentMemory;
    }
    Change change{options.observer, {footprint}};
    if (!vm.Attach(r, *section, permission)) {
        return kOutOfMemory;
    }
    Set(r, {type, permission, kind, 0, r.address, std::move(section)});
    if (partial) {
        Set({r.End(), footprint.size - r.size}, {Type::Inaccessible, Permission::None, Kind::Padding});
    }
    if (permission == Permission::ReadExecute) {
        Invalidate(r);
    }
    return change.Done();
}

void Tables::Detach(Region r) {
    const auto footprint = HostFootprint(r, host_page);
    Change change{options.observer, {footprint}};
    vm.Detach(r);
    Set(footprint, {});
    Invalidate(r);
    static_cast<void>(change.Done());
}

Result Arena::MapShared(Ref<SharedMemory> memory, u64 address, u64 size, Permission permission) {
    auto& t = *tables_;
    const Region r{address, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return result;
    }
    auto* section = dynamic_cast<Section*>(memory.Get());
    if (!section) {
        return result::svc::kInvalidHandle;
    }
    if (permission != Permission::Read &&
        (permission != Permission::ReadWrite || section->maximum != Permission::ReadWrite)) {
        return kInvalidNewMemoryPermission;
    }
    const std::scoped_lock lock{t.mutex};
    return t.Attach(r, Ref<Section>{section}, Type::Shared, permission, Kind::Shared);
}

Result Arena::UnmapShared(const SharedMemory& memory, u64 address, u64 size) {
    auto& t = *tables_;
    const Region r{address, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return result;
    }
    const std::scoped_lock lock{t.mutex};
    const auto& b = t.At(address)->second;
    if (b.kind != Kind::Shared || b.section.Get() != &memory || b.offset != address ||
        size != memory.Bytes().size()) {
        return kInvalidCurrentMemory;
    }
    if (t.Pinned(r)) {
        return kBusy;
    }
    t.Detach(r);
    return kSuccess;
}

std::expected<Ref<CodeMemory>, Result> CodeMemory::Create(Ref<Process> process, u64 source, u64 size) {
    auto* arena = process ? dynamic_cast<Arena*>(&process->Memory()) : nullptr;
    if (!arena) {
        return std::unexpected{result::svc::kInvalidHandle};
    }
    auto& t = *arena->tables_;
    const Region r{source, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return std::unexpected{result};
    }
    const std::scoped_lock lock{t.mutex};
    if (!t.Normal(r)) {
        return std::unexpected{kInvalidCurrentMemory};
    }
    if (t.Pinned(r)) {
        return std::unexpected{kBusy};
    }
    auto section = MakeRef<Section>(size, Permission::ReadWrite);
    if (section->Bytes().empty()) {
        return std::unexpected{kOutOfMemory};
    }
    Change change{t.options.observer, {r}};
    std::memcpy(section->Bytes().data(), arena->Base() + source, size);
    if (!t.Protect(r, Permission::None)) {
        return std::unexpected{kOutOfMemory};
    }
    t.Edit(r, Lock);
    t.code.emplace(source, CodeViews{std::move(section)});
    static_cast<void>(change.Done());
    return Ref<CodeMemory>{new CodeMemory(std::move(process), source)};
}

Tables& CodeMemory::Memory() const {
    return *static_cast<Arena&>(process_->Memory()).tables_;
}

Result CodeMemory::Map(u64 address, u64 size, Permission permission, bool to_owner) {
    auto& t = Memory();
    const Region r{address, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return result;
    }
    if (to_owner ? (permission != Permission::Read && permission != Permission::ReadExecute)
                 : permission != Permission::ReadWrite) {
        return kInvalidNewMemoryPermission;
    }
    const std::scoped_lock lock{t.mutex};
    auto& entry = t.code.at(source_);
    auto& view = entry.views[to_owner];
    if (view.size) {
        return kInvalidState;
    }
    const auto type = to_owner ? Type::CodeOut : Type::GeneratedCode;
    auto result = t.Attach(r, entry.section, type, permission, Kind::CodeView);
    if (result.Ok()) {
        view = r;
    }
    return result;
}

Result CodeMemory::Unmap(u64 address, u64 size, bool from_owner) {
    auto& t = Memory();
    const Region r{address, size};
    if (auto result = t.Check(r); !result.Ok()) {
        return result;
    }
    const std::scoped_lock lock{t.mutex};
    auto& view = t.code.at(source_).views[from_owner];
    if (!view.size || view.address != address || view.size != size) {
        return kInvalidCurrentMemory;
    }
    if (t.Pinned(r)) {
        return kBusy;
    }
    t.Detach(r);
    view = {};
    return kSuccess;
}

CodeMemory::~CodeMemory() {
    auto& t = Memory();
    const std::scoped_lock lock{t.mutex};
    t.code.at(source_).closing = true;
    t.ReapClosed();
}

void Tables::ReapClosed() {
    std::erase_if(code, [&](const auto& pair) {
        const auto& [source, entry] = pair;
        const Region src{source, entry.section->Bytes().size()};
        if (!entry.closing || Pinned(src) ||
            std::ranges::any_of(entry.views, [&](Region r) { return r.size && Pinned(r); })) {
            return false;
        }
        for (Region view : entry.views) {
            if (view.size) {
                Detach(view);
            }
        }
        const auto bytes = entry.section->Bytes();
        Change change{options.observer, {src}};
        LICHII_ASSERT(Protect(src, Permission::ReadWrite));
        std::memcpy(vm.Base() + source, bytes.data(), bytes.size());
        Edit(src, Unlock);
        Invalidate(src);
        static_cast<void>(change.Done());
        return true;
    });
}

} // namespace lichii::os::memory
