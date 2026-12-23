// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// RunVi and judges from Amberlith 21c75b5ff574a4b7; synthetic HIPC, not an NRO boot.
#include "os/service/vi/client.test.hpp"

#include <limits>

#include "os/kernel/kernel.results.hpp"
#include "os/service/vi/register.hpp"
#include "os/service/vi/vi.results.hpp"

namespace lichii::os::service::vi {
namespace {
using namespace display_test;
using result::vi::kOperationFailed;

struct Vi : Client {
    std::shared_ptr<Display> display = Register(registry);
    Handle app = Object(Service("vi:m"), Request(2, 1).Arg(0, 1u));
    Handle relay = Object(app, Request(100));
    Handle system = Object(app, Request(101));
    Handle manager = Object(app, Request(102));
    Handle indirect = Object(app, Request(103));
};

constexpr std::array<u8, 64> kDefault{'D', 'e', 'f', 'a', 'u', 'l', 't'};

TEST_CASE_METHOD(Vi, "Default window: open an applet layer, connect, present, disconnect and close") {
    auto& mem = process->Memory();
    REQUIRE(Send(app, Request(1010, 16).Arg(0, kDefault))[8] == 0);
    const auto open =
        Request(2020, 20).Special(true).Map(kOut, 256).Arg(0, kDefault).Arg(16, 1ULL).Arg(18, 81ULL);
    REQUIRE(Send(app, open)[8] == 0x3c);
    const auto binder = mem.Read<i32>(kOut + 24).value();
    REQUIRE(binder > 0);
    REQUIRE(mem.Read<u64>(kOut + 40) == 0x76726470736964ULL);
    Send(app, Request(2101, 4).Arg(0, 2u).Arg(2, 1ULL));
    REQUIRE(display->FindWindow(binder).value().scaling_mode == 2);
    for (i32 type : {0, 1}) {
        Send(relay, Request(1, 3).Arg(0, binder).Arg(1, 1).Arg(2, type));
    }
    auto available = GetEvent(relay, Request(2, 2).Arg(0, binder).Arg(1, 15u));
    REQUIRE(available->Reset());
    std::array<u32, 27> parcel{92, 16, 0, 108, 0x100, 34};
    std::memcpy(&parcel[6], u"android.gui.IGraphicBufferProducer", 70);
    parcel[25] = 2;
    REQUIRE(mem.Write(kIn, parcel));
    auto connect = Request(3, 3)
                       .Pointer(kIn, 108)
                       .Map(0, 0, true)
                       .Map(0, 0)
                       .Receive(kOut, 0x400)
                       .Arg(0, binder)
                       .Arg(1, 10u);
    REQUIRE(mem.Write(kIn + 4, 0xfffffff0u));
    Send(relay, connect, kOperationFailed);
    REQUIRE(mem.Write(kIn, parcel));
    Send(relay, connect);
    const std::array<u32, 9> expected{20, 16, 0, 36, 1280, 720, 0, 0, 0};
    REQUIRE(mem.Read<std::array<u32, 9>>(kOut) == expected);
    auto presenting = GetEvent(manager, Request(2300, 2).Arg(0, 1ULL));
    auto vsync = GetEvent(app, Request(5202, 2));
    REQUIRE_FALSE(vsync->IsSignaled());
    REQUIRE(display->Presented(binder));
    REQUIRE(presenting->Reset());
    REQUIRE(available->Reset());
    REQUIRE_FALSE(vsync->IsSignaled());
    display->Vsync();
    REQUIRE(vsync->Reset());
    parcel[0] = 84;
    parcel[3] = 100;
    parcel[24] = 2;
    REQUIRE(mem.Write(kIn, parcel));
    Send(relay, Request(0, 3).Map(kIn, 100, true).Map(kOut, 20).Arg(0, binder).Arg(1, 11u));
    REQUIRE(mem.Read<i32>(kOut + 16) == 0);
    for (i32 type : {1, 0}) {
        Send(relay, Request(1, 3).Arg(0, binder).Arg(1, -1).Arg(2, type));
    }
    Send(app, Request(2021, 2).Arg(0, 1ULL));
    REQUIRE(available->Reset());
    REQUIRE_FALSE(display->FindWindow(binder));
    Send(app, open);
    REQUIRE(mem.Read<i32>(kOut + 24).value() != binder);
    REQUIRE_FALSE(display->Presented(binder));
    Send(app, Request(1020, 2));
}

TEST_CASE_METHOD(Vi, "VI reserves managed IDs, bounds layers and rejects stale and foreign binders") {
    Send(app, Request(1011));
    const auto first = Send(manager, Request(2010, 6).Arg(4, 81ULL))[8];
    REQUIRE(first == 0x10000);
    auto open = Request(2020, 20).Special(true).Map(kOut, 256).Arg(0, kDefault).Arg(16, first);
    Send(app, open, kOperationFailed);
    Send(app, open.Arg(18, 81ULL));
    auto binder = process->Memory().Read<i32>(kOut + 24).value();
    auto presenting = GetEvent(manager, Request(2300, 2).Arg(0, first));
    auto available = GetEvent(relay, Request(2, 2).Arg(0, binder).Arg(1, 15u));
    Send(app, Request(2101, 4).Arg(0, 2u).Arg(2, first));
    auto other = Object(Service("vi:u"), Request(0, 1));
    auto foreign = Object(other, Request(100));
    Send(foreign, Request(2, 2).Arg(0, binder).Arg(1, 15u), result::vi::kNotFound);
    Send(relay, Request(1, 3).Arg(0, binder).Arg(1, -1), kOperationFailed);
    Send(app, Request(2021, 2).Arg(0, first));
    REQUIRE_FALSE(display->FindWindow(binder));
    REQUIRE(available->Reset());
    Send(app, open);
    const auto reopened = process->Memory().Read<i32>(kOut + 24).value();
    REQUIRE(reopened != binder);
    REQUIRE(display->Presented(reopened));
    REQUIRE(presenting->Reset());
    REQUIRE_FALSE(available->IsSignaled());
    REQUIRE(display->FindWindow(reopened).value().scaling_mode == 2);
    Send(manager, Request(2011, 2).Arg(0, first));
    Send(app, open, kOperationFailed);
    const auto stray = Request(2012, 4).Map(kOut, 0x3c);
    for (int i = 0; i < 8; ++i) {
        auto reply = Send(manager, stray);
        REQUIRE(reply[8] > first);
        REQUIRE(reply[10] == 0x3c);
    }
    Send(manager, stray, kOperationFailed);
    Send(app, Request(2031, 2).Arg(0, first + 1));
    auto last = Send(app, Request(2030, 4).Map(kOut, 0x3c))[8];
    REQUIRE(last > first + 8);
    auto last_binder = process->Memory().Read<i32>(kOut + 24).value();
    REQUIRE(display->FindWindow(last_binder).value().layer_id == last);
    process->Handles().Clear();
    REQUIRE_FALSE(display->FindWindow(last_binder));
}

TEST_CASE_METHOD(Vi, "VI checks mapped outputs and rejects invalid sizes before publishing a layer") {
    auto& mem = process->Memory();
    REQUIRE(mem.Write(kOut, 0x11223344u));
    REQUIRE(Send(app, Request(1000).Map(kOut, 0x5f))[8] == 0);
    Send(app, Request(1000).Map(0x3ffff, 0x60), kSuccess, result::svc::kInvalidCurrentMemory);
    Send(app, Request(2460, 4).Arg(0, std::numeric_limits<i64>::max()).Arg(2, 2LL), kOperationFailed);
    Send(app, Request(2460, 4).Arg(0, 1280LL).Arg(2, -2LL), kOperationFailed);
    Send(app, Request(1010, 16), kOperationFailed);
    Send(app, Request(1011));
    Send(app, Request(2030, 4).Map(kOut, 0x3b), kOperationFailed);
    REQUIRE(mem.Read<u32>(kOut) == 0x11223344);
    REQUIRE_FALSE(display->FindWindow(1));
    Send(app, Request(2030, 4).Map(kOut, 0x3c));
    REQUIRE(display->FindWindow(1).value().layer_id == 0x10000);
    Send(app, Request(1020, 2));
    REQUIRE_FALSE(display->FindWindow(1));
    Send(app, Request(1020, 2), result::vi::kNotFound);
}

TEST_CASE_METHOD(Vi, "Amberlith vi: ListDisplays returns just Default") {
    auto reply = Send(app, Request(1000).Map(kOut, 4 * 0x60));
    REQUIRE(reply[8] == 1);
    REQUIRE(reply[9] == 0);
    const auto& mem = process->Memory();
    REQUIRE(mem.Read<u64>(kOut) == 0x746c7561666544ull);
    REQUIRE(mem.Read<u8>(kOut + 0x40) == 1);
    REQUIRE(mem.Read<u64>(kOut + 0x48) == 1);
    REQUIRE(mem.Read<u64>(kOut + 0x50) == 1920);
    REQUIRE(mem.Read<u64>(kOut + 0x58) == 1080);
}

TEST_CASE_METHOD(Vi, "Amberlith vi: convert five scaling modes and refuse the sixth") {
    constexpr std::array<u32, 5> kExpected{3, 0, 1, 2, 4};
    for (u32 i = 0; i < kExpected.size(); ++i) {
        auto reply = Send(app, Request(2102, 1).Arg(0, i));
        REQUIRE(reply[8] == kExpected[i]);
        REQUIRE(reply[9] == 0);
    }
    REQUIRE(Send(app, Request(2102, 1).Arg(0, 5u), kOperationFailed)[6] == 0x272);
}

TEST_CASE_METHOD(Vi, "Amberlith vi: indirect layer size and alignment") {
    auto reply = Send(app, Request(2460, 4).Arg(0, 1280LL).Arg(2, 720LL));
    REQUIRE(reply[8] == 0x3a0000);
    REQUIRE(reply[9] == 0);
    REQUIRE(reply[10] == 0x1000);
    REQUIRE(reply[11] == 0);
}

} // namespace
} // namespace lichii::os::service::vi
