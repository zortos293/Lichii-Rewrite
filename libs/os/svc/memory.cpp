// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
#include "os/svc/kernel.hpp"

#include "base/unimplemented.hpp"

namespace lichii::os::svc {
using namespace result::svc;
using result::svc::kInvalidHandle;
namespace {

struct QueryResult {
    u64 base, size;
    u32 type, attribute, permission, ipc_count, device_count, padding;
};
static_assert(sizeof(QueryResult) == 0x28);

Result Limit(Thread& thread, i64& out, Handle handle, LimitableResource which,
             i64 (ResourceLimit::*read)(LimitableResource) const) {
    auto limits = thread.Find<ResourceLimit>(handle);
    if (!limits) {
        return kInvalidHandle;
    }
    if (static_cast<u32>(which) >= kLimitableResourceCount) {
        return kInvalidEnumValue;
    }
    out = ((*limits).*read)(which);
    return kSuccess;
}

} // namespace

Result Host::Edit(const std::function<Result(memory::Arena&)>& change) {
    kernel_.scheduler.Release(self_);
    const std::scoped_lock lock{kernel_.edits};
    if (!kernel_.scheduler.Pause(Clock::now() + std::chrono::seconds{1})) {
        return kBusy;
    }
    struct Resume {
        Scheduler& scheduler;
        ~Resume() { scheduler.Resume(); }
    } resume{kernel_.scheduler};
    return change(*kernel_.arena);
}

Result Host::SetHeapSize(Thread&, u64& address, u64 size) {
    auto result = Edit([&](auto& arena) { return arena.SetHeapSize(size); });
    if (result.Ok()) {
        address = kernel_.arena->Regions().heap.address;
    }
    return result;
}

Result Host::SetMemoryPermission(Thread&, u64 address, u64 size, MemoryPermission permission) {
    return Edit([&](auto& arena) { return arena.Protect(address, size, permission); });
}

Result Host::SetMemoryAttribute(Thread&, u64 address, u64 size, u32 mask, u32 value) {
    return Edit([&](auto& arena) { return arena.SetAttribute(address, size, mask, value); });
}

Result Host::MapMemory(Thread&, u64 destination, u64 source, u64 size) {
    return Edit([&](auto& arena) { return arena.MapMemory(destination, source, size); });
}

Result Host::UnmapMemory(Thread&, u64 destination, u64 source, u64 size) {
    return Edit([&](auto& arena) { return arena.UnmapMemory(destination, source, size); });
}

Result Host::MapPhysicalMemory(Thread&, u64 address, u64 size) {
    return Edit([&](auto& arena) { return arena.MapPhysical(address, size); });
}

Result Host::UnmapPhysicalMemory(Thread&, u64 address, u64 size) {
    return Edit([&](auto& arena) { return arena.UnmapPhysical(address, size); });
}

Result Host::MapSharedMemory(Thread&, Handle handle, u64 address, u64 size, MemoryPermission permission) {
    auto shared = self_.Find<SharedMemory>(handle);
    if (!shared) {
        return kInvalidHandle;
    }
    return Edit([&](auto& arena) { return arena.MapShared(shared, address, size, permission); });
}

Result Host::UnmapSharedMemory(Thread&, Handle handle, u64 address, u64 size) {
    auto shared = self_.Find<SharedMemory>(handle);
    if (!shared) {
        return kInvalidHandle;
    }
    return Edit([&](auto& arena) { return arena.UnmapShared(*shared, address, size); });
}

Result Host::CreateTransferMemory(Thread& thread, Handle& handle, u64 address, u64 size,
                                  MemoryPermission permission) {
    return Edit([&](auto& arena) {
        auto& owner = thread.Owner();
        auto loan = arena.CreateTransferMemory(owner, {address, size}, permission);
        if (!loan) {
            return loan.error();
        }
        auto added = owner.Handles().Add(std::move(*loan));
        if (!added) {
            return added.error();
        }
        handle = *added;
        return kSuccess;
    });
}

Result Host::QueryMemory(Thread&, u64 destination, u32& page, u64 address) {
    memory::Pins pins{self_.Owner().Memory()};
    auto* bytes = pins.Access(destination, sizeof(QueryResult), MemoryPermission::Write);
    if (!bytes) {
        return kInvalidPointer;
    }
    const auto info = kernel_.arena->Query(address);
    const QueryResult data{info.address,
                           info.size,
                           static_cast<u32>(info.type),
                           info.attribute,
                           static_cast<u32>(info.permission),
                           0,
                           0,
                           0};
    std::memcpy(bytes, &data, sizeof(data));
    page = 0;
    return kSuccess;
}

Result Host::GetInfo(Thread& thread, u64& out, InfoType type, Handle handle, u64 subtype) {
    auto& process = thread.Owner();
    if (type == InfoType::DebuggerAttached) {
        out = 0;
        return kSuccess;
    }
    constexpr auto kProcessHandle = static_cast<InfoType>(65001);
    if (type == InfoType::ResourceLimit || type == kProcessHandle || type == InfoType::RandomEntropy ||
        type == InfoType::IsSvcPermitted) {
        if (handle != os::kInvalidHandle) {
            return kInvalidHandle;
        }
        if (type == InfoType::RandomEntropy) {
            if (subtype >= kernel_.entropy.size()) {
                return kInvalidCombination;
            }
            out = kernel_.entropy[subtype];
            return kSuccess;
        }
        if (type == InfoType::IsSvcPermitted) {
            if (subtype != 0x36) {
                return kInvalidCombination;
            }
            out = 1;
            return kSuccess;
        }
        if (subtype) {
            return kInvalidCombination;
        }
        auto added = process.Handles().Add(type == kProcessHandle ? Ref<KObject>{&process}
                                                                  : Ref<KObject>{&process.Limits()});
        if (!added) {
            return added.error();
        }
        out = added->value;
        return kSuccess;
    }
    if (subtype) {
        return kInvalidEnumValue;
    }
    if (thread.Find<Process>(handle).Get() != &process) {
        return kInvalidHandle;
    }
    const auto& regions = kernel_.arena->Regions();
    const auto usage = kernel_.arena->Accounting();
    constexpr u64 kAslrStart = 0x8000000;
    switch (type) {
    case InfoType::CoreMask:
        out = kernel_.core_mask;
        break;
    case InfoType::PriorityMask:
        out = ~u64{0};
        break;
    case InfoType::AliasRegionAddress:
        out = regions.alias.address;
        break;
    case InfoType::AliasRegionSize:
        out = regions.alias.size;
        break;
    case InfoType::HeapRegionAddress:
        out = regions.heap.address;
        break;
    case InfoType::HeapRegionSize:
        out = regions.heap.size;
        break;
    case InfoType::TotalMemorySize:
        out = usage.total;
        break;
    case InfoType::UsedMemorySize:
        out = usage.used;
        break;
    case InfoType::AslrRegionAddress:
        out = kAslrStart;
        break;
    case InfoType::AslrRegionSize:
    case InfoType::AddressSpaceSize:
        out = kernel_.arena->Size() - kAslrStart;
        break;
    case InfoType::StackRegionAddress:
        out = regions.stack.address;
        break;
    case InfoType::StackRegionSize:
        out = regions.stack.size;
        break;
    case InfoType::SystemResourceSizeTotal:
        out = usage.system_resource;
        break;
    case InfoType::ProgramId:
        out = process.Info().program_id;
        break;
    case InfoType::UserExceptionContextAddress:
        out = regions.kernel.address;
        break;
    case InfoType::TotalNonSystemMemorySize:
        out = usage.total - usage.system_resource;
        break;
    case InfoType::UsedNonSystemMemorySize:
        out = usage.used - usage.system_resource;
        break;
    case InfoType::IsApplication:
        out = 1;
        break;
    case InfoType::FreeThreadCount:
        out = static_cast<u64>(process.Limits().Limit(LimitableResource::Threads) -
                               process.Limits().Current(LimitableResource::Threads));
        break;
    case InfoType::ProcessPageSize:
        out = memory::kPage;
        break;
    case InfoType::AliasRegionExtraSize:
    case InfoType::Nx2RegionAddress:
    case InfoType::Nx2RegionSize:
    case InfoType::Nx2RemoteMemorySize:
    case InfoType::Nx2RemoteMemoryUsed:
    case InfoType::ShadowStackAddress:
    case InfoType::ShadowStackSize:
        out = 0;
        break;
    default:
        Unimplemented("svc::GetInfo");
        return kInvalidEnumValue;
    }
    return kSuccess;
}

Result Host::GetResourceLimitLimitValue(Thread& thread, i64& out, Handle handle, LimitableResource which) {
    return Limit(thread, out, handle, which, &ResourceLimit::Limit);
}

Result Host::GetResourceLimitCurrentValue(Thread& thread, i64& out, Handle handle, LimitableResource which) {
    return Limit(thread, out, handle, which, &ResourceLimit::Current);
}

Result Host::GetResourceLimitPeakValue(Thread& thread, i64& out, Handle handle, LimitableResource which) {
    return Limit(thread, out, handle, which, &ResourceLimit::Peak);
}

} // namespace lichii::os::svc
