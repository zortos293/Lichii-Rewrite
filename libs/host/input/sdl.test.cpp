#include "host/input/sdl.hpp"

#include <SDL3/SDL.h>
#include <algorithm>
#include <catch2/catch_test_macros.hpp>

using namespace lichii;
using namespace lichii::input;

TEST_CASE("SDL replays a virtual pad through the gamepad mapping, sensors, output and unplug") {
    struct Feedback {
        u16 low{}, high{};
        std::array<u8, 3> rgb{};
        int player{-1};
    } feedback;
    Hub hub;
    Sdl driver{hub};
    REQUIRE(driver.Ready());
    const auto original = hub.Devices().size();
    SDL_VirtualJoystickDesc desc{};
    desc.version = sizeof(desc);
    desc.name = "P8 virtual pad";
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    const SDL_VirtualJoystickTouchpadDesc touch{2, {}};
    desc.ntouchpads = 1;
    desc.touchpads = &touch;
    const SDL_VirtualJoystickSensorDesc sensor{SDL_SENSOR_GYRO, 100};
    desc.nsensors = 1;
    desc.sensors = &sensor;
    desc.userdata = &feedback;
    desc.Rumble = [](void* self, u16 low, u16 high) {
        static_cast<Feedback*>(self)->low = low;
        static_cast<Feedback*>(self)->high = high;
        return true;
    };
    desc.SetLED = [](void* self, u8 r, u8 g, u8 b) {
        static_cast<Feedback*>(self)->rgb = {r, g, b};
        return true;
    };
    desc.SetPlayerIndex = [](void* self, int player) { static_cast<Feedback*>(self)->player = player; };
    const auto instance = SDL_AttachVirtualJoystick(&desc);
    REQUIRE(instance != 0);
    driver.Pump();
    auto* joystick = SDL_GetJoystickFromID(instance);
    REQUIRE(joystick);
    auto devices = hub.Devices();
    auto found = std::ranges::find(devices, desc.name, &Device::name);
    REQUIRE(found != devices.end());
    const auto id = found->id;
    const auto start = Clock::now();
    struct Frame {
        i16 axis;
        bool east;
        bool contact;
        f32 gyro;
    };
    u64 ns = 0;
    for (const auto frame :
         {Frame{0, false, false, 0}, Frame{-32768, true, true, 3}, Frame{32767, false, false, -2}}) {
        REQUIRE(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTY, frame.axis));
        REQUIRE(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_EAST, frame.east));
        REQUIRE(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
                                           frame.east ? 32767 : -32768));
        REQUIRE(SDL_SetJoystickVirtualTouchpad(joystick, 0, 1, frame.contact, 0.25f, 0.5f, 1));
        const Vector gyro{frame.gyro, 0, 0};
        ns += 10'000'000;
        REQUIRE(SDL_SendJoystickVirtualSensorData(joystick, SDL_SENSOR_GYRO, ns, gyro.data(), 3));
        driver.Pump();
        const auto state = hub.Read(id);
        REQUIRE(state);
        CHECK(state->at >= start);
        CHECK(state->Pressed(Button::A) == frame.east);
        CHECK(state->Pressed(Button::ZR) == frame.east);
        CHECK(state->hands[0].stick.y == (frame.axis < 0 ? 1.f : frame.axis > 0 ? -1.f : 0.f));
        REQUIRE(state->hands[0].motion);
        CHECK(state->hands[0].motion->gyro == gyro);
        CHECK(state->touches[0].has_value() == frame.contact);
    }
    Output out;
    out.rumble[0].low = {1, 80};
    out.rumble[1].high = {0.5f, 480};
    out.rgb = {20, 40, 60};
    out.player = 3;
    REQUIRE(hub.SetOutput(id, out));
    driver.Pump();
    CHECK(feedback.low == 65535);
    CHECK(feedback.high == 32767);
    CHECK(feedback.rgb == *out.rgb);
    CHECK(feedback.player == 3);
    REQUIRE(SDL_DetachVirtualJoystick(instance));
    driver.Pump();
    CHECK_FALSE(hub.Read(id));
    CHECK(hub.Devices().size() == original);
}

TEST_CASE("SDL keyboard and pointer presses clear on focus loss") {
    Hub hub;
    Sdl driver{hub};
    REQUIRE(driver.Ready());
    SDL_Event event{};
    event.key.type = SDL_EVENT_KEY_DOWN;
    event.key.scancode = SDL_SCANCODE_K;
    event.key.down = true;
    REQUIRE(SDL_PushEvent(&event));
    event = {};
    event.button.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.down = true;
    REQUIRE(SDL_PushEvent(&event));
    driver.Pump();
    CHECK(hub.Read(Id::Desktop)->buttons == (Mask(Button::A) | Mask(Button::ZR)));
    event = {};
    event.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    REQUIRE(SDL_PushEvent(&event));
    driver.Pump();
    CHECK(hub.Read(Id::Desktop)->buttons == 0);
}

TEST_CASE("A second controller replays recorded SDL button edges independently of the first") {
    Hub hub;
    Sdl driver{hub};
    REQUIRE(driver.Ready());
    SDL_VirtualJoystickDesc desc{};
    desc.version = sizeof(desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.name = "P8 replay";
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    const auto first = SDL_AttachVirtualJoystick(&desc);
    const auto second = SDL_AttachVirtualJoystick(&desc);
    REQUIRE(first != 0);
    REQUIRE(second != 0);
    driver.Pump();
    std::vector<Id> ids;
    for (const auto& device : hub.Devices()) {
        if (device.name == desc.name) {
            ids.push_back(device.id);
        }
    }
    REQUIRE(ids.size() == 2);
    std::vector<SDL_GamepadButtonEvent> edges;
    for (const bool down : {true, false, true}) {
        REQUIRE(SDL_SetJoystickVirtualButton(SDL_GetJoystickFromID(first), SDL_GAMEPAD_BUTTON_SOUTH, down));
        SDL_PumpEvents();
        SDL_Event event{};
        while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_GAMEPAD_BUTTON_DOWN,
                              SDL_EVENT_GAMEPAD_BUTTON_UP) == 1) {
            if (event.gbutton.which == first) {
                edges.push_back(event.gbutton);
            }
        }
        driver.Pump();
        CHECK(hub.Read(ids[0])->Pressed(Button::B) == down);
        CHECK_FALSE(hub.Read(ids[1])->Pressed(Button::B));
    }
    REQUIRE(edges.size() == 3);
    REQUIRE(SDL_DetachVirtualJoystick(first));
    for (const auto& edge : edges) {
        REQUIRE(SDL_SetJoystickVirtualButton(SDL_GetJoystickFromID(second), edge.button, edge.down));
        driver.Pump();
        CHECK_FALSE(hub.Read(ids[0]));
        CHECK(hub.Read(ids[1])->Pressed(Button::B) == edge.down);
    }
    REQUIRE(SDL_DetachVirtualJoystick(second));
    driver.Pump();
}
