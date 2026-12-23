#include "host/input/hub.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace lichii::input;
using namespace std::chrono_literals;

TEST_CASE("Profiles round trip, calibrate asymmetrically and reject bad data at the line") {
    const auto profile = Profile::Parse("left 0.1 0 0.8 1 0.6 1 0.2\nbutton b a\ntrigger 0.25\n");
    REQUIRE(profile);
    CHECK(Profile::Parse(profile->Serialize()).value() == *profile);
    State sample{};
    sample.hands[0].trigger = 0.25f;
    sample.hands[0].stick = {0.46f, 0};
    sample.hands[1].stick = {0.04f, 0.08f};
    sample.buttons = Mask(Button::B);
    profile->Apply(sample);
    CHECK(sample.buttons == (Mask(Button::A) | Mask(Button::ZL)));
    CHECK(sample.hands[0].stick.x == Catch::Approx(0.5));
    CHECK(sample.hands[1].stick == Stick{});
    sample.hands[0].stick.x = -0.8f;
    profile->Apply(sample);
    CHECK(sample.hands[0].stick.x == Catch::Approx(-1));
    for (const auto line : {"key 256 a", "key -1 y", "mouse 0 b", "left 0 0 1 1 1 1 1", "trigger nan",
                            "right 0 0 0 1 1 1 0", "button home typo", "key 12 b x", "swap_sticks 2"}) {
        const auto result = Profile::Parse(std::string{"# header\n"} + line);
        REQUIRE_FALSE(result);
        CHECK(result.error() == 2);
    }
}

TEST_CASE("Desktop controls share bindings, release on focus loss and recenter without another event") {
    Hub hub;
    const auto at = Clock::now();
    hub.Key(26, true, at);
    hub.MouseButton(1, true, at);
    hub.Move(25, 0, at);
    hub.Touch({123, 0.2f, 0.3f, 1}, true, at);
    const auto first = hub.Read(Id::Desktop, at);
    REQUIRE(first);
    CHECK(first->at == at);
    CHECK(first->hands[0].stick.y == 1);
    CHECK(first->hands[1].stick.x == 1);
    CHECK(first->Pressed(Button::ZR));
    REQUIRE(first->touches[0]);
    CHECK(first->touches[0]->finger == 123);
    CHECK(hub.Read(Id::Desktop, at + 30ms)->hands[1].stick == Stick{});
    auto profile = Profile::Parse("mouse 1 a\nkey 26 a\n");
    REQUIRE(profile);
    CHECK(Profile::Parse(profile->Serialize()).value() == *profile);
    REQUIRE(hub.Configure(Id::Desktop, *profile));
    hub.Key(26, false, at + 31ms);
    CHECK(hub.Read(Id::Desktop)->buttons == Mask(Button::A));
    hub.ReleaseDesktop(at + 32ms);
    CHECK(hub.Read(Id::Desktop)->buttons == 0);
    CHECK_FALSE(hub.Read(Id::Desktop)->touches[0]);
}

TEST_CASE("Pairing follows physical bindings, routes output by hand and forgets disconnected devices") {
    Hub hub;
    auto l = hub.Attach(Kind::Left, "Left", "l");
    auto r = hub.Attach(Kind::Right, "Right", "r");
    auto pad = hub.Attach(Kind::Gamepad, "Other", "other");
    REQUIRE_FALSE(hub.Pair(l, pad));
    REQUIRE_FALSE(hub.Pair(r, l));
    REQUIRE(hub.Configure(l, Profile::Parse("button up x").value()));
    const auto pair = hub.Pair(l, r);
    REQUIRE(pair);
    CHECK_FALSE(hub.Pair(l, r));
    CHECK(hub.Devices().size() == 3);
    const auto at = Clock::now();
    hub.Publish(l, {.at = at, .buttons = Mask(Button::Up)});
    hub.Publish(r, {.at = at + 1ms, .buttons = Mask(Button::B)});
    const auto sample = hub.Read(*pair);
    REQUIRE(sample);
    CHECK(sample->at == at + 1ms);
    CHECK(sample->buttons == (Mask(Button::X) | Mask(Button::B)));
    CHECK(hub.Read(pad)->buttons == 0);
    Output out;
    out.rumble[0].low = {0.5f, 180};
    out.rumble[1].high = {0.7f, 320};
    out.player = 2;
    REQUIRE(hub.SetOutput(*pair, out));
    CHECK(hub.Requested(l)->rumble[1].Silent());
    CHECK(hub.Requested(r)->rumble[0].Silent());
    CHECK(hub.Read(*pair)->output == out);
    REQUIRE(hub.Split(*pair));
    CHECK(hub.Read(l)->buttons == Mask(Button::X));
    REQUIRE(hub.Pair(l, r));
    hub.Detach(r);
    CHECK_FALSE(hub.Read(r));
    CHECK_FALSE(hub.Read(*pair));
    CHECK(hub.Read(l)->output == Output{});
    auto replacement = hub.Attach(Kind::Right, "Right", "r");
    CHECK(replacement != r);
    CHECK_FALSE(hub.SetOutput(r, out));
    CHECK(hub.Read(replacement)->buttons == 0);
}

TEST_CASE("Joining Joy-Con preserves mapped stick destinations without swapping the sensors") {
    Hub hub;
    const auto l = hub.Attach(Kind::Left, "Left", "l");
    const auto r = hub.Attach(Kind::Right, "Right", "r");
    State left{.at = Clock::now()};
    left.hands[0].stick.x = 1;
    left.hands[0].battery.percent = 74;
    State right{.at = Clock::now()};
    right.hands[1].stick.y = -1;
    right.hands[1].battery.percent = 31;
    hub.Publish(l, left);
    hub.Publish(r, right);
    const auto swap = Profile::Parse("swap_sticks 1").value();
    REQUIRE(hub.Configure(l, swap));
    REQUIRE(hub.Configure(r, swap));
    const auto pair = hub.Pair(l, r).value();
    const auto state = hub.Read(pair).value();
    CHECK(state.hands[0].stick == right.hands[1].stick);
    CHECK(state.hands[1].stick == left.hands[0].stick);
    CHECK(state.hands[0].battery.percent == 74);
    CHECK(state.hands[1].battery.percent == 31);
    REQUIRE(hub.Configure(r, Profile{}));
    right.hands[1].stick = {};
    hub.Publish(r, right);
    CHECK(hub.Read(pair)->hands[1].stick == left.hands[0].stick);
    CHECK(hub.Read(pair)->hands[0].stick == Stick{});
}
