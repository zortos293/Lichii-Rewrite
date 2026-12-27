#include <cstdlib>
#include <filesystem>
#include <span>
#include <string_view>

#include "host/input/virtual.test.hpp"

namespace lichii::session {
int Serve(std::span<char*> arguments);
}

int main(int argc, char** argv) {
    if (argc < 2 || std::string_view{argv[1]} != "--session") {
        return 2;
    }
    lichii::input::VirtualPad pad;
    if (!pad.Buttons(false, false)) {
        return 1;
    }
    pad.on_update = [](auto& device) {
        if (!device.Buttons(std::filesystem::exists("east"), std::filesystem::exists("south"))) {
            std::_Exit(1);
        }
    };
    return lichii::session::Serve(std::span{argv, static_cast<std::size_t>(argc)}.subspan(2));
}
