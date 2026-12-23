#include <print>
#include <string_view>

#include "base/version.hpp"

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view{argv[1]} == "--version") {
        std::println("lichii-run {}", lichii::kVersion);
        return 0;
    }
    std::println(stderr, "lichii-run {} cannot run anything yet.\nusage: lichii-run --version",
                 lichii::kVersion);
    return 2;
}
