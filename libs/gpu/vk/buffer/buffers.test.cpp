#include "gpu/vk/buffer/buffers.hpp"

#include "cpu/testing/a64.hpp"
#include "cpu/testing/guest.hpp"
#include "gpu/memory/arena.test.hpp"

#include <catch2/catch_test_macros.hpp>
#include <xcb/xcb.h>

#include <array>
#include <bit>

namespace lichii::gpu::vk {
namespace {

TEST_CASE("Guest stores, Vulkan copies and mapping changes agree on one page") {
    std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> display{xcb_connect(nullptr, nullptr),
                                                                         xcb_disconnect};
    auto* connection = display.get();
    REQUIRE_FALSE(xcb_connection_has_error(connection));
    const auto root = xcb_setup_roots_iterator(xcb_get_setup(connection)).data->root;
    const auto window = xcb_generate_id(connection);
    xcb_create_window(connection, XCB_COPY_FROM_PARENT, window, root, 0, 0, 128, 96, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr);
    REQUIRE_FALSE(xcb_request_check(connection, xcb_map_window_checked(connection, window)));
    const auto opened = Device::Open(host::XcbSurface{connection, window});
    REQUIRE(opened);
    auto& device = **opened;
    REQUIRE(device.Caps().driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE);
    test::Changes changes;
    auto arena = os::memory::Arena::Create(32, {.observer = &changes, .direct_cpu = true});
    REQUIRE(arena);
    const auto page = arena->HostPage();
    const cpu::Arena memory{arena->CpuBase(), 32};
    auto buffers = Buffers::Create(device, memory::Tracker::Create(memory, page));
    REQUIRE(buffers);
    auto& gpu = **buffers;
    changes.target = &gpu;
    constexpr u64 kBase = 0x40'0000;
    const GuestRange a{kBase + page, page}, b{kBase + 2 * page, page};
    using P = os::MemoryPermission;
    using T = os::MemoryType;
    constexpr u64 kCode = 0x20'0000;
    using namespace lichii::test::a64;
    constexpr std::array program{Load(2, 1), Store(0, 1), Svc(0), kReturn};
    constexpr auto bytes = std::bit_cast<std::array<u8, sizeof(program)>>(program);
    REQUIRE(arena->Map(kCode, page, T::Code, P::ReadExecute, bytes).Ok());
    const std::array entries{kCode};
    const std::array modules{cpu::CodeImage{kCode, bytes.size(), entries}};
    auto process = cpu::Process::Create({cpu::Model::CortexA57, cpu::Isa::A64, memory, modules});
    REQUIRE(process);
    lichii::test::ScriptedHost host;
    auto thread = (*process)->NewThread(host);
    REQUIRE(thread);
    REQUIRE(arena->Map(kBase, 3 * page, T::Normal, P::ReadWrite).Ok());
    PoolId first{}, second{};
    {
        os::memory::Pins pins{*arena};
        nvn::Pools pools{{kBase, test::Writable(pins, {kBase, 3 * page})}};
        REQUIRE(pools.Initialize(kBase, {1, a, 0, 0}));
        REQUIRE(pools.Initialize(kBase + 256, {1, b, 0, 0}));
        first = pools.Find(kBase)->id;
        second = pools.Find(kBase + 256)->id;
        REQUIRE(gpu.Map(first, a, test::Writable(pins, a)));
        REQUIRE(gpu.Map(second, b, test::Writable(pins, b)));
        CHECK_FALSE(gpu.Map(first, b, test::Writable(pins, b)));
    }

    auto word = [&](PoolId id, u64 offset) {
        const auto range = gpu.Resolve(id, offset, 8);
        REQUIRE(range);
        return *range;
    };
    auto exchange = [&](u64 address, u64 value) {
        cpu::Registers registers{.x = {value, address}, .pc = kCode};
        REQUIRE(gpu.BeginCpu());
        thread->Run(registers);
        gpu.EndCpu();
        REQUIRE_FALSE(host.exception);
        return registers.x[2];
    };
    const auto old = word(first, 0);
    CHECK(exchange(a.address, 1) == 0);
    CHECK_FALSE(gpu.Copy(old, word(first, 8)));
    CHECK_FALSE(gpu.Copy(word(first, 0), word(first, 0)));
    REQUIRE(gpu.Copy(word(first, 0), word(first, 8)));
    REQUIRE(gpu.LandWrites());
    CHECK(arena->Read<u64>(a.address + 8) == 1);

    u64 previous = 1;
    for (u64 i = 2; i <= 65; ++i) {
        CHECK(exchange(a.address, i) == previous);
        const auto src = word(first, 0);
        const auto dst = word(first, 8);
        REQUIRE(gpu.Copy(src, dst));
        previous = i + 100;
        CHECK(exchange(a.address + 8, previous) == i);
        REQUIRE(gpu.Copy(word(first, 8), word(first, 0)));
        REQUIRE(gpu.LandWrites());
        CHECK(arena->Read<u64>(a.address) == previous);
        CHECK(arena->Read<u64>(a.address + 8) == previous);
    }
    REQUIRE(gpu.Copy(word(first, 0), word(second, 0)));
    REQUIRE(gpu.WillWrite({a.address, 4}));
    REQUIRE(arena->Write<u32>(a.address, 2026));
    REQUIRE(gpu.Copy(word(first, 0), word(second, 0)));
    const auto presented = device.PresentClear({128, 96}, {.float32 = {0, 1, 0, 1}});
    REQUIRE(presented);
    CHECK(*presented == Presentation::Presented);
    REQUIRE_FALSE(arena->Map(b.address, page, T::Normal, P::ReadWrite).Ok());
    CHECK(changes.aborted == 1);
    CHECK(arena->Read<u32>(b.address) == 2026);
    REQUIRE(gpu.Copy(word(second, 0), word(first, 8)));
    REQUIRE(arena->Protect(a.address, page, P::Read).Ok());
    CHECK(arena->Read<u64>(a.address + 8) == 2026);
    CHECK_FALSE(gpu.Resolve(first, 0, 4));
    REQUIRE(gpu.BeginCpu());
    cpu::Registers denied{.x = {0, a.address}, .pc = kCode};
    thread->Run(denied);
    gpu.EndCpu();
    REQUIRE(host.exception);
    CHECK(host.exception->kind == cpu::Exception::Kind::DataAbort);
    CHECK(host.exception->access == cpu::Access::Write);
    CHECK(host.exception->address == a.address);
    CHECK(arena->Read<u64>(a.address) == 2026);
    REQUIRE(arena->Unmap(a.address, page).Ok());
    REQUIRE(arena->Map(a.address, page, T::Normal, P::ReadWrite).Ok());
    CHECK(arena->Read<u64>(a.address + 8) == 0);
    CHECK_FALSE(gpu.Resolve(first, 0, 4));
    REQUIRE(gpu.Copy(word(second, 0), word(second, 8)));
    gpu.Unmap(b);
    CHECK(arena->Read<u64>(b.address + 8) == 2026);
    CHECK_FALSE(gpu.Resolve(second, 0, 4));
    CHECK_FALSE(gpu.Failure());
    changes.target = nullptr;
}

} // namespace
} // namespace lichii::gpu::vk
