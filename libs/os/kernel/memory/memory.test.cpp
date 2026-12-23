// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "os/kernel/memory/memory.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <random>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "os/kernel/kernel.results.hpp"

namespace lichii::os::memory {
namespace {

using namespace result::svc;
using P = MemoryPermission;
using T = MemoryType;

TEST_CASE("A process gets one exact, guarded reservation and an inaccessible end block") {
    CHECK_FALSE(Arena::Create(31));
    CHECK_FALSE(Arena::Create(48));
    CHECK_FALSE(Arena::Create(32, {.minimum_host_page = 24576}));
    for (auto bits : {32u, 36u, 39u}) {
        auto arena = Arena::Create(bits);
        REQUIRE(arena);
        const u64 size = u64{1} << bits;
        REQUIRE(arena->Size() == size);
        CHECK(arena->Query(0).size == size);
        const auto tail = arena->Query(~u64{0});
        CHECK(tail.type == T::Inaccessible);
        CHECK(tail.address == size);
        CHECK(tail.size == 0 - size);
        REQUIRE(arena->Map(size - kPage, kPage, T::Normal, P::ReadWrite).Ok());
        REQUIRE(arena->Write<u32>(size - 4, 12));
        CHECK(arena->Read<u32>(size - 4) == 12);
        CHECK_FALSE(arena->Read<u32>(size - 3));
        CHECK_FALSE(arena->Access(size, 1, P::Read));
        CHECK_FALSE(arena->Access(size - 4, ~u64{0}, P::Read));
        CHECK(arena->Access(~u64{0}, 0, P::Read) == arena->Base());
        CHECK(arena->Unmap(~(kPage - 1), 2 * kPage) == kInvalidCurrentMemory);
        CHECK(arena->Map(1, kPage, T::Normal, P::ReadWrite) == kInvalidAddress);
        CHECK(arena->Map(0, 0, T::Normal, P::ReadWrite) == kInvalidSize);
    }
}

TEST_CASE("Pins hold checked spans and aligned words through concurrent edits") {
    auto arena = Arena::Create(32);
    REQUIRE(arena);
    REQUIRE(arena->Map(kPage, kPage, T::Normal, P::ReadWrite).Ok());
    REQUIRE(arena->Map(2 * kPage, kPage, T::Normal, P::Read).Ok());
    REQUIRE(arena->Map(3 * kPage, kPage, T::Stack, P::ReadWrite).Ok());
    {
        Pins pins{*arena};
        REQUIRE(pins.Access(2 * kPage - 1, 2, P::Read));
        CHECK_FALSE(pins.Access(2 * kPage - 1, 2, P::Write));
        CHECK_FALSE(pins.Access(kPage - 1, 2, P::Read));
        CHECK_FALSE(pins.Word(kPage + 2, P::ReadWrite));
        CHECK_FALSE(pins.Word<u64>(kPage + 4, P::ReadWrite));
        CHECK_FALSE(pins.Word(2 * kPage, P::ReadWrite));
        CHECK(pins.Word<u16>(kPage + 2, P::ReadWrite));
        CHECK(pins.Word<u64>(kPage + 8, P::Read));
        auto* word = pins.Word(kPage, P::ReadWrite);
        REQUIRE(word);
        std::atomic_ref<u32> atomic{*word};
        atomic.store(41);
        Result unmap, protect, other;
        std::thread writer([&] {
            unmap = arena->Unmap(kPage, 2 * kPage);
            protect = arena->Protect(2 * kPage, kPage, P::None);
            other = arena->Unmap(3 * kPage, kPage);
            Pins concurrent{*arena};
            if (auto* w = concurrent.Word(kPage, P::ReadWrite)) {
                ++std::atomic_ref<u32>{*w};
            }
        });
        writer.join();
        CHECK(unmap == kBusy);
        CHECK(protect == kBusy);
        CHECK(other.Ok());
        CHECK(atomic.load() == 42);
    }
    CHECK(arena->Unmap(kPage, 2 * kPage).Ok());
}

TEST_CASE("A transfer retained past teardown restores the exact heap range once") {
    struct Changes final : Observer {
        void Begin(std::span<const Region> regions) noexcept override { last = regions.front(); }
        void End(bool committed) noexcept override { count += committed; }
        void Invalidate(Region) noexcept override {}
        Region last{};
        int count = 0;
    } changes;
    constexpr auto kTransfers = LimitableResource::TransferMemories;
    constexpr u64 kHost = 4 * kPage;
    auto space = Arena::Create(32, {.observer = &changes, .minimum_host_page = kHost, .direct_cpu = true});
    REQUIRE(space);
    auto& arena = *space;
    auto limits = arena.Limits();
    REQUIRE(limits->SetLimit(kTransfers, 1));
    auto process = MakeRef<Process>(ProcessInfo{}, std::move(space), limits);
    REQUIRE(arena.SetHeapSize(2 << 20).Ok());
    const Region source{arena.Regions().heap.address + arena.HostPage(), arena.HostPage()};
    auto partial = arena.CreateTransferMemory(*process, {source.address, kPage}, P::Read);
    REQUIRE_FALSE(partial);
    CHECK(partial.error() == kInvalidMemoryRegion);
    REQUIRE(arena.Write(source.address, 42u));
    const auto usage = arena.Accounting().used;
    auto transfer = arena.CreateTransferMemory(*process, source, P::Read);
    REQUIRE(transfer);
    Ref<KObject> retained{*transfer};
    REQUIRE(process->Handles().Add(std::move(*transfer)));
    process->Handles().Clear();
    CHECK(limits->Current(kTransfers) == 1);
    CHECK(arena.Accounting().used == usage);
    CHECK(arena.SetHeapSize(0) == kInvalidCurrentMemory);
    CHECK(arena.Query(source.address).permission == P::Read);
    CHECK(changes.count == 2);
    {
        Pins pins{arena};
        auto* word = pins.Word(source.address, P::Read);
        REQUIRE(word);
        std::thread closer([copy = std::move(retained)]() mutable { copy = nullptr; });
        closer.join();
        CHECK(*word == 42);
        CHECK(limits->Current(kTransfers) == 0);
        CHECK(changes.count == 3);
        CHECK(changes.last.address == source.address);
        CHECK(changes.last.size == source.size);
        CHECK(arena.Write(source.address, 43u));
        CHECK(arena.SetHeapSize(0) == kBusy);
    }
    CHECK(arena.SetHeapSize(0).Ok());
}

TEST_CASE("The loader installs patched text with zero padding and only guest execute permission") {
    auto arena = Arena::Create(39);
    REQUIRE(arena);
    const std::array<u8, 5> image{4, 3, 2, 1, 5};
    REQUIRE(arena->Map(kGuard, kPage, T::Code, P::ReadExecute, image).Ok());
    CHECK(arena->Read<u32>(kGuard) == 0x01020304);
    CHECK(arena->Read<u32>(kGuard + 4) == 5);
    CHECK(arena->Access(kGuard, kPage, P::Execute));
    CHECK_FALSE(arena->Write<u8>(kGuard, 0));
    CHECK(arena->Accounting().used == kPage);
    const std::array<u8, kPage + 1> large{};
    CHECK(arena->Map(0, kPage, T::Code, P::ReadExecute, large) == kInvalidSize);
    CHECK(arena->Query(0).type == T::Free);
}

TEST_CASE("A checked NVN stack span stays readable across a page boundary") {
    auto arena = Arena::Create(32);
    REQUIRE(arena);
    const u64 stack = arena->Regions().stack.address;
    REQUIRE(arena->Map(stack, 2 * kPage, T::Stack, P::ReadWrite).Ok());
    REQUIRE(arena->Write<u64>(stack + kPage - 4, 0x1234));
    {
        Pins pins{*arena};
        const auto span = pins.Stack(stack + kPage - 4, 8);
        REQUIRE(span);
        REQUIRE(span->size() == 8);
        CHECK(span->front() == std::byte{0x34});
        CHECK_FALSE(pins.Stack(stack + 2 * kPage - 4, 8));
        CHECK(pins.Stack(stack + 2 * kPage, 0)->empty());
        CHECK(arena->Unmap(stack + kPage, kPage) == kBusy);
    }
    CHECK(arena->Unmap(stack, 2 * kPage).Ok());
}

TEST_CASE("One host page can hold free, writable and protected guest pages") {
    for (u64 page : {kPage, 4 * kPage, 16 * kPage}) {
        auto arena = Arena::Create(32, {.minimum_host_page = page});
        REQUIRE(arena);
        REQUIRE(arena->HostPage() >= page);
        REQUIRE(arena->Map(0, kPage, T::Normal, P::ReadWrite).Ok());
        REQUIRE(arena->Map(kPage, kPage, T::Normal, P::ReadWrite).Ok());
        REQUIRE(arena->Write<u32>(0, 111));
        REQUIRE(arena->Write<u32>(kPage, 222));
        REQUIRE(arena->Protect(kPage, kPage, P::Read).Ok());
        CHECK_FALSE(arena->Write<u32>(kPage, 333));
        REQUIRE(arena->Unmap(0, kPage).Ok());
        CHECK_FALSE(arena->Access(0, 1, P::Read));
        CHECK(arena->Read<u32>(kPage) == 222);
        REQUIRE(arena->Map(0, kPage, T::Normal, P::ReadWrite).Ok());
        CHECK(arena->Read<u32>(0) == 0);
        CHECK(arena->Read<u32>(kPage) == 222);
        REQUIRE(arena->Unmap(0, 2 * kPage).Ok());
        REQUIRE(arena->Map(kPage, kPage, T::Normal, P::ReadWrite).Ok());
        CHECK(arena->Read<u32>(kPage) == 0);
    }
}

TEST_CASE("The direct CPU handoff rejects mixed host pages before changing mappings") {
    for (u64 page : {4 * kPage, 16 * kPage}) {
        auto checked = Arena::Create(32, {.minimum_host_page = page});
        REQUIRE(checked);
        REQUIRE(checked->Map(0, kPage, T::Normal, P::ReadWrite).Ok());
        REQUIRE(checked->Map(kPage, kPage, T::Normal, P::Read).Ok());
        CHECK(checked->CpuBase() == nullptr);

        auto arena =
            Arena::Create(32, {.system_resource = kPage, .minimum_host_page = page, .direct_cpu = true});
        REQUIRE(arena);
        page = arena->HostPage();
        REQUIRE(arena->CpuBase() == reinterpret_cast<std::byte*>(arena->Base()));
        const auto regions = arena->Regions();
        const u64 alias = regions.alias.address;
        const u64 stack = regions.stack.address;
        CHECK(arena->Map(0, kPage, T::Normal, P::ReadWrite) == kInvalidMemoryRegion);
        CHECK(arena->Map(kPage, page, T::Normal, P::ReadWrite) == kInvalidMemoryRegion);
        REQUIRE(arena->Map(0, page, T::Normal, P::ReadWrite).Ok());
        REQUIRE(arena->Write<u32>(0, 42));
        CHECK(arena->Protect(0, kPage, P::None) == kInvalidMemoryRegion);
        CHECK(arena->Unmap(kPage, kPage) == kInvalidMemoryRegion);
        CHECK(arena->MapPhysical(alias, kPage) == kInvalidMemoryRegion);
        CHECK(arena->MapMemory(stack, kPage, kPage) == kInvalidMemoryRegion);
        CHECK(arena->MapProcessCode(stack, 0, kPage) == kInvalidMemoryRegion);
        CHECK(arena->Query(0).size == page);
        CHECK(arena->Read<u32>(0) == 42);
        CHECK(arena->Accounting().used == page + kPage);
        REQUIRE(arena->MapProcessCode(stack, 0, page).Ok());
        CHECK(arena->ProtectCode(stack, kPage, P::ReadExecute) == kInvalidMemoryRegion);
        CHECK(arena->UnmapProcessCode(stack, 0, kPage) == kInvalidMemoryRegion);
        CHECK(arena->Query(stack).permission == P::None);
        REQUIRE(arena->ProtectCode(stack, page, P::ReadExecute).Ok());
        CHECK(arena->Read<u32>(stack) == 42);
        REQUIRE(arena->UnmapProcessCode(stack, 0, page).Ok());
        REQUIRE(arena->Unmap(0, page).Ok());
        CHECK(arena->Query(0).size == arena->Size());
    }
}

struct Page {
    T type = T::Free;
    P permission = P::None;
    u32 attribute = 0;
    bool operator==(const Page&) const = default;
};

TEST_CASE("QueryMemory and Access agree with a page oracle after arbitrary splits and joins") {
    constexpr std::size_t kCount = 32;
    constexpr u64 kBase = 16 * kPage;
    for (u64 host : {kPage, 4 * kPage, 16 * kPage}) {
        auto arena = Arena::Create(32, {.minimum_host_page = host});
        REQUIRE(arena);
        std::mt19937 random{4319};
        std::array<Page, kCount> pages{};
        for (int step = 0; step < 1000; ++step) {
            const std::size_t first = random() % kCount;
            const std::size_t count = 1 + random() % std::min(kCount - first, std::size_t{6});
            const Region r{kBase + first * kPage, count * kPage};
            const auto selection = std::span{pages}.subspan(first, count);
            const bool mapped = std::ranges::all_of(selection, [](Page p) { return p.type == T::Normal; });
            const bool free = std::ranges::all_of(selection, [](Page p) { return p.type == T::Free; });
            CAPTURE(host, step, first, count);
            switch (random() % 4) {
            case 0:
                REQUIRE(arena->Map(r.address, r.size, T::Normal, P::ReadWrite).Ok() == free);
                if (free) {
                    std::ranges::fill(selection, Page{T::Normal, P::ReadWrite});
                }
                break;
            case 1:
                REQUIRE(arena->Unmap(r.address, r.size).Ok() == mapped);
                if (mapped) {
                    std::ranges::fill(selection, Page{});
                }
                break;
            case 2: {
                const P permission = std::array{P::ReadWrite, P::Read, P::None}[random() % 3];
                REQUIRE(arena->Protect(r.address, r.size, permission).Ok() == mapped);
                if (mapped) {
                    for (Page& p : selection) {
                        p.permission = permission;
                    }
                }
                break;
            }
            default: {
                const u32 attribute = random() % 2 ? kUncached : 0;
                REQUIRE(arena->SetAttribute(r.address, r.size, kUncached, attribute).Ok() == mapped);
                if (mapped) {
                    for (Page& p : selection) {
                        p.attribute = attribute;
                    }
                }
            }
            }
            const bool readable =
                std::ranges::all_of(selection, [](Page p) { return p.permission != P::None; });
            REQUIRE((arena->Access(r.address + 1, r.size - 2, P::Read) != nullptr) == readable);
            for (std::size_t i = 0; i < kCount;) {
                std::size_t end = i + 1;
                while (end != kCount && pages[end] == pages[i]) {
                    ++end;
                }
                const auto info = arena->Query(kBase + end * kPage - 1);
                const u64 lo = i == 0 && pages[i].type == T::Free ? 0 : kBase + i * kPage;
                const u64 hi =
                    end == kCount && pages[i].type == T::Free ? arena->Size() : kBase + end * kPage;
                REQUIRE(info.address == lo);
                REQUIRE(info.size == hi - lo);
                REQUIRE(Page{info.type, info.permission, info.attribute} == pages[i]);
                i = end;
            }
        }
    }
}

} // namespace
} // namespace lichii::os::memory
