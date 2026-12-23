#include "mods/module.hpp"

#include <format>
#include <vector>

#include <catch2/catch_test_macros.hpp>

using namespace lichii;
using namespace lichii::mods;

namespace {

std::string Hex(const ModuleKey& key) {
    std::string result;
    for (const auto byte : key.digest) {
        result += std::format("{:02x}", byte);
    }
    return result;
}

} // namespace

TEST_CASE("Only edits inside the final executable span change the module key") {
    std::array image{'[', 'a', 'b', 'c', ']'};
    const auto executable = std::as_bytes(std::span(image).subspan(1, 3));
    const auto original = IdentifyModule(executable);
    CHECK(Hex(original) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    image.back() = ')';
    CHECK(IdentifyModule(executable) == original);
    image[3] = 'd';
    const auto edited = IdentifyModule(executable);
    CHECK(edited != original);
    CHECK(Hex(edited) == "a52d159f262b2c6ddb724a61840befc36eb30c88877a4030b65cbe86298449c9");
    image[3] = 'c';
    CHECK(IdentifyModule(executable) == original);
}

TEST_CASE("Module identity includes the tail after a full hash chunk") {
    std::vector<std::byte> image(257 * 256);
    for (std::size_t i = 0; i < image.size(); ++i) {
        image[i] = static_cast<std::byte>(i % 256);
    }
    CHECK(Hex(IdentifyModule(image)) == "120c518a83325c66464701a6ee080302f332bc768ea3f60473b209f1bfb091df");
}
