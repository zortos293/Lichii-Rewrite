// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "os/kernel/memory/memory.hpp"

#include <catch2/catch_test_macros.hpp>

#include "os/kernel/kernel.results.hpp"

namespace lichii::os::memory {
namespace {

using namespace result::svc;
using P = MemoryPermission;
using T = MemoryType;
constexpr u64 kMiB = 1 << 20;

struct Changes final : Observer {
    int begins = 0;
    int ends = 0;
    int aborted = 0;
    bool balanced = true;
    Region last{};
    Region invalidated{};

    void Begin(std::span<const Region> regions) noexcept override {
        balanced &= begins == ends;
        ++begins;
        last = regions.back();
    }
    void End(bool committed) noexcept override {
        ++ends;
        balanced &= begins == ends;
        aborted += !committed;
    }
    void Invalidate(Region code) noexcept override {
        balanced &= begins == ends + 1;
        invalidated = code;
    }
};

TEST_CASE("MapMemory lends pages to a stack or an alias without charging them twice") {
    Changes events;
    auto arena = Arena::Create(39, {.observer = &events});
    REQUIRE(arena);
    const auto layout = arena->Regions();
    const u64 src = layout.heap.address + 3 * kPage;
    REQUIRE(arena->SetHeapSize(4 * kMiB).Ok());
    CHECK(arena->MapMemory(layout.heap.address, src, kPage) == kInvalidMemoryRegion);
    CHECK(arena->MapMemory(layout.stack.address + 1, src, kPage) == kInvalidAddress);
    for (auto dst : {layout.stack.address, layout.alias.address}) {
        REQUIRE(arena->Write<u32>(src, 123));
        REQUIRE(arena->MapMemory(dst, src, 2 * kPage).Ok());
        CHECK(events.last.address == dst);
        CHECK(events.last.size == 2 * kPage);
        CHECK(arena->Accounting().used == 4 * kMiB);
        CHECK(arena->Query(dst).type == (dst == layout.stack.address ? T::Stack : T::Normal));
        CHECK(arena->Query(src).attribute == kLocked);
        CHECK(arena->Query(src).permission == P::None);
        CHECK_FALSE(arena->Read<u32>(src));
        CHECK(arena->Read<u32>(dst) == 123);
        CHECK(arena->SetHeapSize(0) == kInvalidCurrentMemory);
        REQUIRE(arena->Write<u32>(dst + kPage, 456));
        REQUIRE(arena->UnmapMemory(dst, src, 2 * kPage).Ok());
        CHECK(arena->Read<u32>(src + kPage) == 456);
        CHECK(arena->Query(src).attribute == 0);
    }
    const u64 tail = layout.heap.address + 2 * kMiB;
    REQUIRE(arena->Protect(tail, kPage, P::Read).Ok());
    CHECK(arena->SetHeapSize(2 * kMiB) == kInvalidCurrentMemory);
    REQUIRE(arena->Protect(tail, kPage, P::ReadWrite).Ok());
    REQUIRE(arena->SetHeapSize(2 * kMiB).Ok());
    CHECK(arena->Map(src, kPage, T::Normal, P::ReadWrite) == kInvalidCurrentMemory);
    CHECK(events.aborted == 1);
    CHECK(events.begins == events.ends);
    CHECK(events.balanced);
}

TEST_CASE("Stack views lock writable image data and restore its original state on unmap") {
    auto arena = Arena::Create(39);
    REQUIRE(arena);
    constexpr u64 src = 0x8000000;
    const u64 dst = arena->Regions().stack.address;
    REQUIRE(arena->Map(src, 2 * kPage, T::CodeData, P::ReadWrite).Ok());
    REQUIRE(arena->Write<u32>(src, 123));
    REQUIRE(arena->MapMemory(dst, src, 2 * kPage).Ok());
    CHECK(arena->Query(src).type == T::CodeData);
    CHECK(arena->Query(src).attribute == kLocked);
    CHECK_FALSE(arena->Read<u32>(src));
    CHECK(arena->Read<u32>(dst) == 123);
    CHECK(arena->Unmap(src, kPage) == kInvalidCurrentMemory);
    CHECK(arena->MapMemory(dst + 2 * kPage, src, kPage) == kInvalidCurrentMemory);
    CHECK(arena->UnmapMemory(dst, src + kPage, kPage) == kInvalidMemoryRegion);
    REQUIRE(arena->Write<u32>(dst, 456));
    REQUIRE(arena->UnmapMemory(dst, src, kPage).Ok());
    CHECK(arena->Query(dst).type == T::Free);
    CHECK(arena->Query(src).type == T::CodeData);
    CHECK(arena->Query(src).permission == P::ReadWrite);
    CHECK(arena->Query(src).attribute == 0);
    CHECK(arena->Read<u32>(src) == 456);
    CHECK(arena->Query(src + kPage).attribute == kLocked);
    REQUIRE(arena->UnmapMemory(dst + kPage, src + kPage, kPage).Ok());
    REQUIRE(arena->Unmap(src, 2 * kPage).Ok());
}

TEST_CASE("Stack views require one aliasable data state, read-write permission and no attributes") {
    auto arena = Arena::Create(39);
    REQUIRE(arena);
    constexpr u64 src = 0x8000000;
    const u64 dst = arena->Regions().stack.address;
    REQUIRE(arena->Map(src, kPage, T::Code, P::ReadExecute).Ok());
    CHECK(arena->MapMemory(dst, src, kPage) == kInvalidCurrentMemory);
    REQUIRE(arena->ProtectCode(src, kPage, P::ReadWrite).Ok());
    CHECK(arena->MapProcessCode(dst, src, kPage) == kInvalidCurrentMemory);
    REQUIRE(arena->Protect(src, kPage, P::Read).Ok());
    CHECK(arena->MapMemory(dst, src, kPage) == kInvalidCurrentMemory);
    REQUIRE(arena->Protect(src, kPage, P::ReadWrite).Ok());
    REQUIRE(arena->SetAttribute(src, kPage, kUncached, kUncached).Ok());
    CHECK(arena->MapMemory(dst, src, kPage) == kInvalidCurrentMemory);
    REQUIRE(arena->SetAttribute(src, kPage, kUncached, 0).Ok());
    REQUIRE(arena->Map(src + kPage, kPage, T::Normal, P::ReadWrite).Ok());
    CHECK(arena->MapMemory(dst, src, 2 * kPage) == kInvalidCurrentMemory);
    CHECK(arena->Query(dst).type == T::Free);
    CHECK(arena->Query(src).attribute == 0);
}

TEST_CASE("Borrowed alias code data must return before its process view can close") {
    auto arena = Arena::Create(39);
    REQUIRE(arena);
    const auto heap = arena->Regions().heap.address;
    const auto view = arena->Regions().stack.address;
    const auto stack = view + kPage;
    REQUIRE(arena->SetHeapSize(2 * kMiB).Ok());
    REQUIRE(arena->MapProcessCode(view, heap, kPage).Ok());
    CHECK(arena->MapMemory(stack, view, kPage) == kInvalidCurrentMemory);
    REQUIRE(arena->ProtectCode(view, kPage, P::ReadWrite).Ok());
    REQUIRE(arena->MapMemory(stack, view, kPage).Ok());
    CHECK(arena->UnmapProcessCode(view, heap, kPage) == kInvalidCurrentMemory);
    REQUIRE(arena->Write<u32>(stack, 789));
    REQUIRE(arena->UnmapMemory(stack, view, kPage).Ok());
    CHECK(arena->Query(view).type == T::AliasCodeData);
    REQUIRE(arena->UnmapProcessCode(view, heap, kPage).Ok());
    CHECK(arena->Read<u32>(heap) == 789);
}

TEST_CASE("Process code views preserve the source lock, permission transitions and invalidations") {
    Changes events;
    auto arena = Arena::Create(39, {.observer = &events});
    REQUIRE(arena);
    const auto layout = arena->Regions();
    const u64 src = layout.heap.address + 16 * kPage;
    const u64 dst = layout.stack.address + 16 * kPage;
    constexpr u64 size = 2 * kPage;
    REQUIRE(arena->SetHeapSize(2 * kMiB).Ok());
    REQUIRE(arena->Write<u32>(src, 42));
    CHECK(arena->MapProcessCode(dst + 1, src, size) == kInvalidAddress);
    CHECK(arena->MapProcessCode(dst, src + 1, size) == kInvalidAddress);
    CHECK(arena->MapProcessCode(dst, src, 0) == kInvalidSize);
    CHECK(arena->MapProcessCode(dst, src, kPage + 1) == kInvalidSize);
    CHECK(arena->MapProcessCode(dst, 0 - kPage, size) == kInvalidCurrentMemory);
    CHECK(arena->MapProcessCode(0 - kPage, src, size) == kInvalidCurrentMemory);
    CHECK(arena->MapProcessCode(dst, src + 3 * kMiB, size) == kInvalidCurrentMemory);
    for (u64 invalid : {layout.heap.address + 3 * kMiB, layout.alias.address, layout.kernel.address}) {
        CHECK(arena->MapProcessCode(invalid, src, size) == kInvalidCurrentMemory);
    }
    REQUIRE(arena->Map(dst - kPage, kPage, T::Stack, P::ReadWrite).Ok());
    REQUIRE(arena->Map(dst + size, kPage, T::Stack, P::ReadWrite).Ok());
    REQUIRE(arena->MapProcessCode(dst, src, size).Ok());
    CHECK(arena->Query(dst).type == T::AliasCode);
    CHECK(arena->Query(dst).permission == P::None);
    CHECK(arena->Query(src).attribute == kLocked);
    CHECK(arena->MapProcessCode(dst + kMiB, src, size) == kInvalidCurrentMemory);
    CHECK(arena->SetHeapSize(0) == kInvalidCurrentMemory);
    CHECK(arena->SetAttribute(src, kPage, kUncached, kUncached) == kInvalidCurrentMemory);
    for (P invalid : {P::Execute, P::Write, P::DontCare}) {
        CHECK(arena->ProtectCode(dst, size, invalid) == kInvalidNewMemoryPermission);
    }
    REQUIRE(arena->ProtectCode(dst, size, P::ReadExecute).Ok());
    CHECK(events.invalidated.address == dst);
    CHECK(events.invalidated.size == size);
    CHECK(arena->Read<u32>(dst) == 42);
    CHECK_FALSE(arena->Write<u32>(dst, 43));
    CHECK(arena->Protect(dst, size, P::ReadWrite) == kInvalidCurrentMemory);
    REQUIRE(arena->ProtectCode(dst, size, P::ReadWrite).Ok());
    CHECK(arena->Query(dst).type == T::AliasCodeData);
    CHECK(arena->ProtectCode(dst, size, P::ReadExecute) == kInvalidCurrentMemory);
    REQUIRE(arena->Write<u32>(dst, 43));
    CHECK(arena->UnmapProcessCode(dst, src + kPage, kPage) == kInvalidMemoryRegion);
    CHECK(arena->UnmapProcessCode(dst, src + kPage, size) == kInvalidCurrentMemory);
    REQUIRE(arena->SetAttribute(dst, kPage, kUncached, kUncached).Ok());
    CHECK(arena->UnmapProcessCode(dst, src, size) == kInvalidCurrentMemory);
    REQUIRE(arena->SetAttribute(dst, kPage, kUncached, 0).Ok());
    events.invalidated = {};
    REQUIRE(arena->UnmapProcessCode(dst, src, size).Ok());
    CHECK(events.invalidated.address == dst);
    CHECK(arena->Query(dst).type == T::Free);
    CHECK(arena->Query(dst - kPage).type == T::Stack);
    CHECK(arena->Query(dst + size).type == T::Stack);
    CHECK(arena->Read<u32>(src) == 43);
    REQUIRE(arena->Write<u32>(src, 44));
    REQUIRE(arena->MapProcessCode(dst, src, size).Ok());
    REQUIRE(arena->ProtectCode(dst, size, P::ReadExecute).Ok());
    CHECK(arena->Read<u32>(dst) == 44);
    REQUIRE(arena->UnmapProcessCode(dst, src, size).Ok());
    CHECK(events.balanced);
    CHECK(events.begins == events.ends);
    REQUIRE(arena->Map(dst, size, T::Code, P::ReadExecute).Ok());
    REQUIRE(arena->ProtectCode(dst, size, P::Read).Ok());
    REQUIRE(arena->ProtectCode(dst, size, P::ReadWrite).Ok());
    CHECK(arena->Query(dst).type == T::CodeData);
    CHECK(arena->ProtectCode(dst, size, P::None) == kInvalidCurrentMemory);
}

TEST_CASE("A hole punched through a view unlocks only the matching source pages") {
    auto arena = Arena::Create(32, {.minimum_host_page = 4 * kPage});
    REQUIRE(arena);
    const u64 src = arena->Regions().heap.address;
    const u64 dst = arena->Regions().stack.address;
    REQUIRE(arena->SetHeapSize(2 * kMiB).Ok());
    REQUIRE(arena->MapProcessCode(dst, src, 3 * kPage).Ok());
    REQUIRE(arena->UnmapProcessCode(dst + kPage, src + kPage, kPage).Ok());
    CHECK(arena->Query(dst + kPage).type == T::Free);
    CHECK(arena->Query(src + kPage).permission == P::ReadWrite);
    for (auto offset : {2 * kPage, u64{0}}) {
        CHECK(arena->Query(src + offset).attribute == kLocked);
        CHECK(arena->Query(dst + offset).type == T::AliasCode);
        REQUIRE(arena->UnmapProcessCode(dst + offset, src + offset, kPage).Ok());
    }
    CHECK(arena->Query(src).size == 2 * kMiB);
    CHECK(arena->SetHeapSize(0).Ok());
}

TEST_CASE("Generated code has simultaneous writable and readable views until the last pin") {
    auto arena = Arena::Create(39);
    REQUIRE(arena);
    const u64 src = arena->Regions().heap.address;
    const u64 write = 1024 * kMiB;
    const u64 read = write + 256 * kMiB;
    const u64 size = 4 * kPage;
    REQUIRE(arena->SetHeapSize(2 * kMiB).Ok());
    REQUIRE(arena->Write<u32>(src, 17));
    auto limits = arena->Limits();
    auto process = MakeRef<Process>(ProcessInfo{}, std::move(arena), limits);
    auto& memory = process->Memory();
    auto handle = CodeMemory::Create(process, src, size);
    REQUIRE(handle);
    auto code = std::move(*handle);
    REQUIRE(code->Map(read, size, P::ReadExecute, true).Ok());
    REQUIRE(code->Map(write, size, P::ReadWrite, false).Ok());
    CHECK(memory.Read<u32>(read) == 17);
    REQUIRE(memory.Write<u32>(write + 2 * kPage, 99));
    CHECK(memory.Read<u32>(read + 2 * kPage) == 99);
    CHECK_FALSE(memory.Write<u32>(read, 1));
    REQUIRE(code->Unmap(write, size, false).Ok());
    CHECK(memory.Query(write).type == T::Free);
    REQUIRE(code->Map(write + kGuard, size, P::ReadWrite, false).Ok());
    CHECK(code->Map(write, size, P::ReadWrite, false) == kInvalidState);
    {
        Pins pins{memory};
        auto* word = pins.Word(write + kGuard, P::ReadWrite);
        REQUIRE(word);
        CHECK(code->Unmap(write + kGuard, size, false) == kBusy);
        code = {};
        *word = 34;
        CHECK(memory.Read<u32>(read) == 34);
        CHECK(memory.Query(src).attribute == kLocked);
    }
    CHECK(memory.Query(write + kGuard).type == T::Free);
    CHECK(memory.Query(read).type == T::Free);
    CHECK(memory.Query(src).attribute == 0);
    CHECK(memory.Read<u32>(src) == 34);
    CHECK(memory.Read<u32>(src + 2 * kPage) == 99);
}

TEST_CASE("Shared sections keep the service view and different processes coherent") {
    auto first = Arena::Create(32);
    auto second = Arena::Create(32);
    REQUIRE(first);
    REQUIRE(second);
    const u64 size = 4 * kPage;
    auto section = CreateShared(size, P::ReadWrite);
    REQUIRE(section);
    section->Bytes()[17] = 37;
    REQUIRE(first->MapShared(section, kGuard, size, P::ReadWrite).Ok());
    REQUIRE(second->MapShared(section, 2 * kGuard, size, P::Read).Ok());
    CHECK(second->Read<u8>(2 * kGuard + 17) == 37);
    REQUIRE(first->Write<u8>(kGuard + 17, 11));
    CHECK(section->Bytes()[17] == 11);
    CHECK(second->Read<u8>(2 * kGuard + 17) == 11);
    CHECK_FALSE(second->Write<u8>(2 * kGuard + 17, 12));
    CHECK(second->UnmapShared(*section, 2 * kGuard, kPage) == kInvalidCurrentMemory);
    REQUIRE(second->UnmapShared(*section, 2 * kGuard, size).Ok());
    CHECK(first->Read<u8>(kGuard + 17) == 11);
    CHECK(first->UnmapShared(*section, kGuard, size).Ok());
}

TEST_CASE("A checked read-only shared page on a 16 KiB host exposes only the 4 KiB guest view") {
    constexpr u64 host = 4 * kPage;
    constexpr u64 start = kGuard;
    constexpr u64 tail = start + kPage;
    auto arena = Arena::Create(32, {.minimum_host_page = host});
    auto direct = Arena::Create(32, {.minimum_host_page = host, .direct_cpu = true});
    auto section = CreateShared(kPage, P::Read);
    REQUIRE(arena);
    REQUIRE(direct);
    REQUIRE(section);
    REQUIRE_FALSE(arena->CpuBase());
    CHECK(direct->MapShared(section, start, kPage, P::Read) == kInvalidMemoryRegion);
    CHECK(arena->MapShared(section, tail, kPage, P::Read) == kInvalidMemoryRegion);
    CHECK(arena->MapShared(section, start, host, P::Read) == kInvalidSize);
    CHECK(arena->MapShared(section, start, kPage, P::ReadWrite) == kInvalidNewMemoryPermission);
    auto writable = CreateShared(kPage, P::ReadWrite);
    REQUIRE(writable);
    CHECK(arena->MapShared(writable, start, kPage, P::ReadWrite) == kInvalidMemoryRegion);

    REQUIRE(arena->MapShared(section, start, kPage, P::Read).Ok());
    CHECK(arena->Query(start).type == T::Shared);
    CHECK(arena->Query(start).size == kPage);
    CHECK(arena->Query(start).permission == P::Read);
    CHECK(arena->Query(tail).type == T::Inaccessible);
    CHECK(arena->Query(tail).size == host - kPage);
    CHECK(arena->Query(tail).permission == P::None);
    CHECK_FALSE(arena->Read<u8>(tail));
    CHECK_FALSE(arena->Read<u16>(tail - 1));
    CHECK_FALSE(arena->Write<u8>(start, 1));
    CHECK_FALSE(arena->Access(tail, 1, P::None));
    CHECK(arena->Map(tail, kPage, T::Normal, P::ReadWrite) == kInvalidCurrentMemory);
    CHECK(arena->Protect(tail, kPage, P::ReadWrite) == kInvalidCurrentMemory);
    {
        Pins pins{*arena};
        auto* bytes = pins.Access(start, kPage, P::Read);
        REQUIRE(bytes);
        CHECK_FALSE(pins.Access(start, kPage + 1, P::Read));
        CHECK_FALSE(pins.Access(start, kPage, P::ReadWrite));
        CHECK(arena->UnmapShared(*section, start, kPage) == kBusy);
        section->Bytes().back() = 42;
        CHECK(bytes[kPage - 1] == 42);
        CHECK(arena->Read<u8>(tail - 1) == 42);
    }
    REQUIRE(arena->UnmapShared(*section, start, kPage).Ok());
    CHECK(arena->Query(tail).type == T::Free);
    REQUIRE(arena->Map(tail, kPage, T::Normal, P::ReadWrite).Ok());
    REQUIRE(arena->Write<u32>(tail, 1234));
    REQUIRE(arena->Protect(tail, kPage, P::Read).Ok());
    CHECK(arena->MapShared(section, start, kPage, P::Read) == kInvalidCurrentMemory);
    CHECK(arena->Read<u32>(tail) == 1234);
    CHECK_FALSE(arena->Write<u32>(tail, 42));
    CHECK_FALSE(arena->Read<u8>(start));
    REQUIRE(arena->Unmap(tail, kPage).Ok());
    REQUIRE(arena->MapShared(section, start, kPage, P::Read).Ok());
    CHECK(arena->Read<u8>(tail - 1) == 42);
}

TEST_CASE("Shared views can use free ASLR pages beside thread locals") {
    auto arena = Arena::Create(39, {.direct_cpu = true});
    REQUIRE(arena);
    const auto layout = arena->Regions();
    const u64 tls = layout.kernel.address;
    constexpr u64 local_size = 64 * 1024;
    constexpr u64 size = 17 * kMiB;
    REQUIRE(arena->Map(tls, local_size, T::ThreadLocal, P::ReadWrite).Ok());
    REQUIRE(arena->Write<u32>(tls, 42));
    auto section = CreateShared(size, P::Read);
    REQUIRE(section);
    section->Bytes().back() = 17;

    for (const u64 start : {layout.alias.address - kGuard, layout.heap.End() - kGuard}) {
        CHECK(arena->MapShared(section, start, size, P::Read) == kInvalidMemoryRegion);
    }
    CHECK(arena->MapShared(section, tls, size, P::Read) == kInvalidCurrentMemory);
    for (const u64 start :
         {tls + local_size + kGuard, layout.kernel.End() - kGuard, layout.kernel.End() + kGuard}) {
        const auto free = arena->Query(start - kPage);
        REQUIRE(free.type == T::Free);
        REQUIRE(free.address + free.size >= start + size + kPage);
        REQUIRE(arena->MapShared(section, start, size, P::Read).Ok());
        CHECK(arena->Query(start).type == T::Shared);
        CHECK(arena->Read<u8>(start + size - 1) == 17);
        CHECK_FALSE(arena->Write<u8>(start, 1));
        CHECK(arena->MapShared(section, start, size, P::Read) == kInvalidCurrentMemory);
        REQUIRE(arena->UnmapShared(*section, start, size).Ok());
        CHECK(arena->Query(start).address == free.address);
        CHECK(arena->Query(start).size == free.size);
        CHECK_FALSE(arena->Read<u8>(start));
    }
    CHECK(arena->Query(tls).type == T::ThreadLocal);
    CHECK(arena->Read<u32>(tls) == 42);
}

} // namespace
} // namespace lichii::os::memory
