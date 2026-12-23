#include <chrono>
#include <fstream>
#include <future>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "host/input/virtual.test.hpp"
#include "runner.inc"
#include "session/core/headless.hpp"
#include "session/core/input.hpp"
#include "session/core/session.hpp"
#include "session/desktop.hpp"
#include "session/transport/pipe.hpp"

namespace lichii::session {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using os::input::Style;

TEST_CASE("Players keep their slots through hotplug, pairing and profile changes") {
    using enum input::Kind;
    Players players;
    input::Hub hub;
    hub.Key(14, true, Clock::now());
    CHECK(players.Sample(hub).players[0].style == Style::None);
    const auto pad = hub.Attach(Gamepad, "Pad", "pad");
    const auto left = hub.Attach(Left, "Left", "left");
    const auto right = hub.Attach(Right, "Right", "right");
    input::State state{.at = Clock::now(), .buttons = input::Mask(input::Button::B)};
    state.hands[0].stick = {0.25f, 0.f};
    state.hands[1].trigger = 0.6f;
    hub.Publish(pad, state);
    auto frame = players.Sample(hub);
    CHECK(frame.players[0].style == Style::FullKey);
    CHECK(frame.players[0].buttons == 0x202);
    CHECK(frame.players[0].left.x > 0);
    CHECK(frame.players[1].style == Style::JoyLeft);
    CHECK(frame.players[2].style == Style::JoyRight);
    REQUIRE(
        hub.Configure(pad, input::Profile::Parse("button b x\nleft 0.25 0 1 1 1 1 0\ntrigger 0.7").value()));
    frame = players.Sample(hub);
    CHECK(frame.players[0].buttons == 4);
    CHECK(frame.players[0].left.x == 0);
    hub.Detach(pad);
    frame = players.Sample(hub);
    CHECK(frame.players[0].style == Style::None);
    CHECK(frame.players[0].buttons == 0);
    CHECK(frame.players[1].style == Style::JoyLeft);
    CHECK(frame.players[2].style == Style::JoyRight);
    REQUIRE(hub.Pair(left, right));
    frame = players.Sample(hub);
    CHECK(frame.players[0].style == Style::JoyDual);
    CHECK(frame.players[1].style == Style::None);
    CHECK(frame.players[2].style == Style::None);
    hub.Detach(left);
    CHECK(players.Sample(hub).players[0].style == Style::JoyRight);
}

TEST_CASE("Each P8 button maps to its named npad bit, leaving stick directions to HID") {
    using enum input::Button;
    constexpr std::array buttons{A,     B,    X,      Y,      LeftStick, RightStick, L,
                                 R,     ZL,   ZR,     Plus,   Minus,     Left,       Up,
                                 Right, Down, LeftSL, LeftSR, RightSL,   RightSR};
    Players players;
    input::Hub hub;
    const auto id = hub.Attach(input::Kind::Gamepad, "Pad", "pad");
    for (size_t i = 0; i < buttons.size(); ++i) {
        CAPTURE(i);
        hub.Publish(id, {.at = Clock::now(),
                         .buttons = input::Mask(buttons[i]) | input::Mask(Home) | input::Mask(Capture)});
        CHECK(players.Sample(hub).players[0].buttons == u64{1} << (i < 16 ? i : i + 8));
    }
}

enum class Scenario : char { Release = 0, Idle = 1, Headless = 2, StopHeld = 3 };

struct Worker {
    Scenario scenario;
    input::VirtualPad& pad;
    LxSession* session{};
    std::promise<void> ended{};
    bool sent{}, finished{}, running{}, injected{true};
    unsigned pulses{};
    Clock::time_point transition{};
    Clock::duration latency{};
    std::string error{};

    bool Send(const ToEmulator& message) const {
        const auto bytes = Encode(message).value();
        return lx_session_send(session, bytes.data(), bytes.size()) == LX_OK;
    }

    static void Event(void* user, const u8* bytes, size_t size) {
        auto& self = *static_cast<Worker*>(user);
        const auto event = DecodeToFrontend({bytes, size}).value();
        if (const auto* fatal = std::get_if<Fatal>(&event)) {
            self.error = fatal->message + ": " + fatal->details;
        }
        if (const auto* state = std::get_if<State>(&event)) {
            self.running = state->state == SessionState::Running;
            if (state->state == SessionState::Ended) {
                self.latency = Clock::now() - self.transition;
                self.ended.set_value();
            }
        }
    }

    static void Pulse(void* user) {
        auto& self = *static_cast<Worker*>(user);
        if (!self.running) {
            return;
        }
        ++self.pulses;
        if (self.scenario == Scenario::Release) {
            if (self.pulses == 2) {
                self.injected &= self.pad.Hold(true);
            } else if (self.pulses == 5) {
                self.injected &= self.pad.Hold(false);
            } else if (self.pulses == 8) {
                self.transition = Clock::now();
                self.injected &= self.pad.Disconnect();
            }
        } else if (self.scenario == Scenario::StopHeld && self.pulses == 4) {
            self.transition = Clock::now();
            self.injected &= self.pad.Opened() && self.Send(Stop{});
        }
    }

    void Run() {
        std::ifstream file{"reader.nro", std::ios::binary};
        std::string bytes{std::istreambuf_iterator<char>{file}, {}};
        REQUIRE(bytes.size() == 0x30000);
        const bool cli = scenario == Scenario::Headless;
        bytes[0x10000] = std::to_underlying(scenario);
        std::ofstream{"pad.nro", std::ios::binary} << bytes;
        RunWorker({LX_API_VERSION, this, Event}, Pulse, [&](LxSession* worker) {
            session = worker;
            sent = Send(DebugRequest{1, cli ? headless::kSelectGuest : homebrew::kDesktop}) &&
                   Send(Boot{"pad.nro", 0, {}});
            finished = sent && ended.get_future().wait_for(10s) == std::future_status::ready;
        });
        CAPTURE(error, pulses, pad.updates);
        REQUIRE(sent);
        REQUIRE(error.empty());
        REQUIRE(finished);
        REQUIRE(injected);
        REQUIRE(pad.main_thread);
        REQUIRE_FALSE(pad.Opened());
    }
};

TEST_CASE("A64 maps HID and sees a virtual pad press, two signed sticks, release and unplug") {
    input::VirtualPad pad;
    REQUIRE(pad.Hold(false));
    Worker worker{Scenario::Release, pad};
    worker.Run();
    CHECK(worker.pulses >= 8);
    CHECK(worker.latency < 2s);
}

TEST_CASE("Stopping while held releases the driver; a new A64 reader sees fresh idle samples") {
    input::VirtualPad pad;
    REQUIRE(pad.Hold(true));
    Worker worker{Scenario::StopHeld, pad};
    worker.Run();
    CHECK(worker.pulses >= 4);
    CHECK(worker.latency < 2s);
    REQUIRE(pad.Hold(false));
    Worker{Scenario::Idle, pad}.Run();
    REQUIRE(pad.Hold(true));
    const auto updates = pad.updates;
    Worker{Scenario::Headless, pad}.Run();
    CHECK(pad.updates == updates);
}

TEST_CASE("The desktop worker receives stop, close and EOF while the reader waits for a pad") {
    const bool eof = GENERATE(false, true);
    auto child = Child::Spawn(kRunner);
    REQUIRE(child);
    auto& pipe = child->channel;
    REQUIRE(pipe.output.WriteWord(LX_API_VERSION));
    REQUIRE(pipe.input.ReadWord() == LX_API_VERSION);
    const auto send = [&](const ToEmulator& message) {
        REQUIRE(pipe.output.Write(Encode(message).value()));
        REQUIRE(pipe.input.ReadWord() == LX_OK);
    };
    send(DebugRequest{1, homebrew::kDesktop});
    send(Boot{"reader.nro", 0, {}});
    unsigned pulses{};
    bool running = false;
    while (pulses < 3) {
        const auto bytes = pipe.events.Receive();
        REQUIRE(bytes);
        if (bytes->empty()) {
            pulses += running;
        } else {
            const auto event = DecodeToFrontend(*bytes).value();
            REQUIRE_FALSE(std::holds_alternative<Fatal>(event));
            if (const auto* state = std::get_if<State>(&event)) {
                REQUIRE(state->state != SessionState::Ended);
                running = state->state == SessionState::Running;
            }
        }
    }
    if (eof) {
        pipe.output = Pipe{};
    } else {
        send(Stop{});
        REQUIRE(pipe.output.WriteWord(0));
    }
    const auto exit = child->Wait(3s);
    REQUIRE(exit);
    CHECK(exit->reason == (eof ? Reason::Exited : Reason::Normal));
}

} // namespace
} // namespace lichii::session
