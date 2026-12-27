#pragma once

#include <SDL3/SDL.h>

namespace lichii::input {

class VirtualPad {
public:
    VirtualPad() {
        if (!initialized_) {
            return;
        }
        SDL_VirtualJoystickDesc desc{};
        desc.version = sizeof(desc);
        desc.name = "Virtual session pad";
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.vendor_id = 0x1234;
        desc.product_id = 0x4321;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.userdata = this;
        desc.Update = [](void* self) {
            auto& pad = *static_cast<VirtualPad*>(self);
            pad.main_thread &= SDL_IsMainThread();
            ++pad.updates;
            if (pad.on_update) {
                pad.on_update(pad);
            }
        };
        instance_ = SDL_AttachVirtualJoystick(&desc);
        joystick_ = SDL_OpenJoystick(instance_);
    }

    VirtualPad(const VirtualPad&) = delete;
    VirtualPad& operator=(const VirtualPad&) = delete;

    ~VirtualPad() {
        if (initialized_) {
            Disconnect();
            SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        }
    }

    bool Buttons(bool east, bool south) {
        return joystick_ && SDL_SetJoystickVirtualButton(joystick_, SDL_GAMEPAD_BUTTON_EAST, east) &&
               SDL_SetJoystickVirtualButton(joystick_, SDL_GAMEPAD_BUTTON_SOUTH, south);
    }

    bool Hold(bool down) {
        return Buttons(down, false) &&
               SDL_SetJoystickVirtualAxis(joystick_, SDL_GAMEPAD_AXIS_LEFTY, down ? -32768 : 0) &&
               SDL_SetJoystickVirtualAxis(joystick_, SDL_GAMEPAD_AXIS_RIGHTX, down ? -32768 : 0) &&
               SDL_SetJoystickVirtualAxis(joystick_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, down ? 32767 : -32768);
    }

    bool Opened() const { return SDL_GetGamepadFromID(instance_) != nullptr; }

    bool Disconnect() {
        if (joystick_) {
            SDL_CloseJoystick(joystick_);
            joystick_ = nullptr;
        }
        if (instance_ && !SDL_DetachVirtualJoystick(instance_)) {
            return false;
        }
        instance_ = 0;
        return true;
    }

    bool main_thread = true;
    unsigned updates{};
    void (*on_update)(VirtualPad&){};

private:
    bool initialized_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    SDL_JoystickID instance_{};
    SDL_Joystick* joystick_{};
};

} // namespace lichii::input
