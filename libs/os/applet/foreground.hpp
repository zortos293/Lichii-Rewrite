#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "base/types.hpp"

namespace lichii::os::applet {

enum class Id : u32 { Controller = 0x0c, Keyboard = 0x11 };

struct Keyboard {
    std::u16string header;
    std::u16string initial;
    u32 minimum;
    u32 maximum;
};

struct Controllers {
    u8 minimum;
    u8 maximum;
    bool single;
    u32 styles;
};

struct Selection {
    u8 players;
    u32 selected_id;
};

class Frontend {
public:
    virtual ~Frontend() = default;
    virtual std::optional<std::u16string> EnterText(const Keyboard& request) = 0;
    virtual std::optional<Selection> SelectControllers(const Controllers& request) = 0;
};

using Inputs = std::array<std::vector<u8>, 3>;

std::optional<std::vector<u8>> Run(Frontend& frontend, Id id, const Inputs& inputs);

} // namespace lichii::os::applet
