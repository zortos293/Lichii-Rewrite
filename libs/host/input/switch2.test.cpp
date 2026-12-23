// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic report 05 and flash data. Pro field values follow Lichii tests/input_common/switch2_protocol.cpp.

#include "host/input/switch2.hpp"
#include "host/input/bluetooth.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <limits>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace {
using namespace lichii;
using namespace lichii::input;
using namespace lichii::input::switch2;
using namespace std::chrono_literals;

void Put(Packet& report, size_t offset, auto value) {
    const auto bytes = std::bit_cast<std::array<u8, sizeof(value)>>(value);
    std::ranges::copy(bytes, report.begin() + static_cast<std::ptrdiff_t>(offset));
}

void StickData(Packet& packet, size_t offset, u16 x, u16 y) {
    packet[offset] = static_cast<u8>(x);
    packet[offset + 1] = static_cast<u8>((x >> 8) | (y << 4));
    packet[offset + 2] = static_cast<u8>(y >> 4);
}

Packet Frame(u32 count, u32 buttons) {
    Packet report(63);
    Put(report, 0, count);
    Put(report, 4, buttons);
    StickData(report, 10, 1967, 2116);
    StickData(report, 13, 2095, 2131);
    Put(report, 31, u16{3375});
    Put(report, 42, u32{175031});
    Put(report, 48, i16{-89});
    Put(report, 50, i16{589});
    Put(report, 52, i16{4149});
    Put(report, 54, i16{-18});
    Put(report, 56, i16{3});
    Put(report, 58, i16{20});
    return report;
}

Packet Flash(u32 address) {
    auto reply = ReadFlash(address);
    reply[1] = 1;
    reply.resize(80);
    return reply;
}

TEST_CASE("BLE advertising rejects unknown products, other vendors and console-bound controllers") {
    Packet data(16);
    Put(data, 3, u16{0x057e});
    for (const auto [id, kind] :
         {std::pair{0x2066, Kind::Right}, std::pair{0x2067, Kind::Left}, std::pair{0x2069, Kind::Gamepad}}) {
        Put(data, 5, static_cast<u16>(id));
        CHECK(Identify(data) == kind);
    }
    data[15] = 1;
    CHECK_FALSE(Identify(data));
    data[15] = 0;
    data[3] = 0;
    CHECK_FALSE(Identify(data));
    data[3] = 0x7e;
    data[5] = 0xff;
    CHECK_FALSE(Identify(data));
    CHECK_FALSE(Identify(Bytes{data}.first(15)));
}

TEST_CASE("Switch 2 Pro BLE replay applies factory, user and IMU calibration, including tick wrap") {
    Decoder decoder{Kind::Gamepad};
    auto factory = Flash(0x13080);
    StickData(factory, 56, 1962, 2198);
    StickData(factory, 59, 1574, 1514);
    StickData(factory, 62, 1596, 1593);
    REQUIRE(decoder.Reply(ReadFlash(0x13080), factory));
    const auto start = Clock::now();
    auto report = Frame(0xffff'ffff, 1u << 24);
    Put(report, 42, u32{0xffff'0000});
    auto sample = decoder.Input(report, start);
    REQUIRE(sample);
    CHECK(sample->buttons == Mask(Button::GR));
    CHECK(sample->hands[0].stick.x == Catch::Approx(5.f / 1574));
    CHECK(sample->hands[0].stick.y == Catch::Approx(-82.f / 1593));
    CHECK(sample->hands[1].stick.y == Catch::Approx(83.f / 2047));
    CHECK(sample->hands[0].battery.millivolts == 3375);
    const auto& motion = sample->hands[0].motion;
    REQUIRE(motion);
    CHECK(motion->at == start);
    CHECK(motion->acceleration[1] == Catch::Approx(9.934).margin(0.001));
    CHECK(motion->gyro[2] == Catch::Approx(-3.f * 34.8f / 32767));
    CHECK_FALSE(decoder.Input(report, start + 1ms));
    auto user = Flash(0x1fc040);
    Put(user, 16, u16{0xa1b2});
    StickData(user, 18, 1967, 2116);
    StickData(user, 21, 1600, 1600);
    StickData(user, 24, 1600, 1600);
    user.insert(user.begin(), 14, 0);
    REQUIRE(decoder.Reply(ReadFlash(0x1fc040), user));
    auto gyro = Flash(0x13040);
    Put(gyro, 20, 0.01f);
    REQUIRE(decoder.Reply(ReadFlash(0x13040), gyro));
    Put(gyro, 20, std::numeric_limits<f32>::quiet_NaN());
    CHECK_FALSE(decoder.Reply(ReadFlash(0x13040), gyro));
    report = Frame(0, 0);
    Put(report, 42, u32{500000 - 65536});
    sample = decoder.Input(report, start + 1s);
    REQUIRE(sample);
    CHECK(sample->hands[0].stick == Stick{});
    REQUIRE(sample->hands[0].motion);
    CHECK(sample->hands[0].motion->gyro[0] == Catch::Approx(-18.f * 40 / 32767 - 0.01f));
    CHECK_FALSE(decoder.Input(Frame(0xffff'fffe, 0), start + 2s));
}

TEST_CASE("Joy-Con 2 replay keeps swipes, reversal, lift and landing separate for each reader") {
    Hub hub;
    const auto left = hub.Attach(Kind::Left, "L", "l");
    const auto right = hub.Attach(Kind::Right, "R", "r");
    const auto pair = hub.Pair(left, right).value();
    Decoder l{Kind::Left}, r{Kind::Right};
    const auto start = Clock::now();
    auto frame = Frame(0, 0xffff'ffff);
    StickData(frame, 13, 4095, 2048);
    hub.Publish(right, r.Input(frame, start).value());
    auto publish = [&](u32 count, u16 x, u8 quality) {
        auto data = Frame(count, 1u << 23);
        Put(data, 16, x);
        data[20] = quality;
        hub.Publish(left, l.Input(data, start + std::chrono::milliseconds{count}).value());
    };
    publish(1, 65530, 50);
    const auto cursor = hub.ReadMouse(pair, 0, 0, start + 1ms).value().sequence;
    publish(2, 6, 50);
    publish(3, 3, 50);
    publish(4, 800, 255);
    publish(5, 200, 40);
    publish(6, 207, 40);
    const auto now = start + 7ms;
    const auto sample = hub.Read(pair, now).value();
    CHECK(sample.at == start + 6ms);
    CHECK(sample.hands[1].stick.x > 0.99f);
    CHECK(sample.hands[0].trigger == 1);
    CHECK(sample.Pressed(Button::RightSR));
    CHECK(sample.Pressed(Button::C));
    CHECK_FALSE(sample.Pressed(Button::Minus));
    CHECK(sample.hands[0].motion);
    CHECK(sample.hands[1].motion);
    const auto first = hub.ReadMouse(pair, 0, cursor, now).value();
    CHECK(first.dx == 12);
    CHECK(hub.ReadMouse(pair, 0, cursor, now)->dx == 12);
    const auto back = hub.ReadMouse(pair, 0, first.sequence, now).value();
    CHECK(back.dx == -3);
    const auto lift = hub.ReadMouse(pair, 0, back.sequence, now).value();
    CHECK_FALSE(lift.on_surface);
    CHECK(lift.dx == 0);
    const auto land = hub.ReadMouse(pair, 0, lift.sequence, now).value();
    CHECK(land.on_surface);
    CHECK(land.dx == 0);
    CHECK(hub.ReadMouse(pair, 0, land.sequence, now)->dx == 7);
    CHECK_FALSE(hub.ReadMouse(pair, 0, cursor, now + 100ms));
    hub.Detach(left);
    CHECK_FALSE(hub.ReadMouse(pair, 0, cursor, now));
}

TEST_CASE("BLE replies require the right address, subcommand and complete payload") {
    Decoder decoder{Kind::Right};
    const auto report = Frame(0, 0);
    for (size_t n = 0; n < report.size(); ++n) {
        CHECK_FALSE(decoder.Input(Bytes{report}.first(n), Clock::now()));
    }
    CHECK_FALSE(decoder.Input(Packet(64), Clock::now()));
    const auto read = ReadFlash(0x13080);
    CHECK(read == Packet{2, 0x91, 1, 4, 0, 8, 0, 0, 64, 0x7e, 0, 0, 0x80, 0x30, 1, 0});
    auto reply = Flash(0x13080);
    for (size_t n = 0; n < reply.size(); ++n) {
        CHECK_FALSE(decoder.Reply(read, Bytes{reply}.first(n)));
    }
    CHECK_FALSE(decoder.Reply(read, Flash(0x130c0)));
    reply[3] = 1;
    CHECK_FALSE(decoder.Reply(read, reply));
    CHECK_FALSE(decoder.Reply(read, read));
    CHECK_FALSE(decoder.Reply(Features(Kind::Right, true), Packet{12, 1, 1, 2, 16, 120, 0, 0, 0, 0, 0, 0}));
}

TEST_CASE("HD rumble uses different frequency and amplitude fields for each hand") {
    Output out;
    out.rumble[0] = {{1, 40}, {0.5f, 80}};
    out.rumble[1] = {{0.25f, 80}, {1, 160}};
    const auto pro = Vibration(Kind::Gamepad, 0x12, out);
    REQUIRE(pro.size() == 33);
    CHECK(pro[0] == 0);
    CHECK(pro[1] == 0x52);
    CHECK(pro[17] == 0x52);
    CHECK((pro[2] | ((pro[3] & 3) << 8)) == 288);
    CHECK((pro[18] | ((pro[19] & 3) << 8)) == 384);
    CHECK(((pro[19] >> 2) | ((pro[20] & 15) << 6)) == 450);
    const auto right = Vibration(Kind::Right, 2, out);
    REQUIRE(right.size() == 17);
    CHECK(std::ranges::equal(Bytes{right}.subspan(1), Bytes{pro}.subspan(17)));
    CHECK(Player(4)[8] == 9);
    CHECK(Player({})[8] == 0);
}

struct Replay final : Gatt {
    Notification response, input;
    std::atomic<bool> connected{true};
    std::vector<Packet> commands;
    std::atomic<bool> vibrated{};
    bool Subscribe(Notification ack, Notification data) override {
        response = std::move(ack);
        input = std::move(data);
        return true;
    }
    bool Connected() const override { return connected; }
    bool Write(Channel channel, Bytes data) override {
        if (channel == Channel::Vibration) {
            if (data.size() == 17 && data[6]) {
                vibrated = true;
            }
            return true;
        }
        commands.emplace_back(data.begin(), data.end());
        if (data[0] == 2) {
            auto packet = commands.back();
            packet.resize(80);
            packet[1] = 1;
            response(packet);
        } else if (data[0] == 12) {
            response(Packet{12, 1, 1, data[3], 16, 120, 0, 0, 0, 0, 0, 0});
            if (data[3] == 4) {
                input(Frame(0, 8));
            }
        }
        return true;
    }
};

TEST_CASE("GATT replay goes from calibration and notification to a live pad, output and disconnect") {
    Replay transport;
    Hub hub;
    std::jthread worker([&](std::stop_token stop) { RunController(hub, Kind::Right, 1, transport, stop); });
    const auto deadline = Clock::now() + 3s;
    while (hub.Devices().size() == 1 && Clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    const auto devices = hub.Devices();
    REQUIRE(devices.size() == 2);
    auto id = devices.back().id;
    Output out;
    out.player = 3;
    out.rumble[1].low.amplitude = 1;
    REQUIRE(hub.SetOutput(id, out));
    while (!transport.vibrated && Clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(transport.vibrated);
    REQUIRE(hub.Read(id)->Pressed(Button::A));
    transport.connected = false;
    worker.join();
    CHECK_FALSE(hub.Read(id));
    CHECK(transport.commands == std::vector<Packet>{ReadFlash(0x13040), ReadFlash(0x13080),
                                                    ReadFlash(0x1fc040), Features(Kind::Right, false),
                                                    Features(Kind::Right, true), Player(3)});
    CHECK(transport.commands[3][8] == 0x37);
    transport.input(Frame(1, 8));
    CHECK(hub.Devices().size() == 1);
}
} // namespace
