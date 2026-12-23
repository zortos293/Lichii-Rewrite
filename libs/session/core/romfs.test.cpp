#include "session/core/romfs.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>

#include <catch2/catch_test_macros.hpp>

namespace lichii::session::headless {
namespace {

TEST_CASE("RomFS directory mounts own their bytes, not host names or live file handles") {
    namespace fs = std::filesystem;
    const fs::path root{"synthetic-romfs-" +
                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())};
    REQUIRE(fs::create_directory(root));
    const auto path = root / "data";
    std::ofstream{path} << "first";
    const RomFsInput input{root, RomFsKind::Directory};
    auto load = [&] { return MountRomFs(input, [] { return true; }); };
    auto first = load();
    REQUIRE(first);
    std::ofstream{path} << "other";
    auto second = load();
    REQUIRE(second);
    fs::remove(path);
    std::ofstream{path} << "last";
    auto third = load();
    REQUIRE(third);
    REQUIRE(fs::remove_all(root) == 2);
    std::array<u8, 5> bytes{};
    REQUIRE(first->Read(0x200, bytes));
    CHECK(std::ranges::equal(bytes, std::string_view{"first"}));
    REQUIRE(second->Read(0x200, bytes));
    CHECK(std::ranges::equal(bytes, std::string_view{"other"}));
    REQUIRE(third->Read(0x200, std::span(bytes).first(4)));
    CHECK(std::ranges::equal(std::span(bytes).first(4), std::string_view{"last"}));
    CHECK_FALSE(load());
}

} // namespace
} // namespace lichii::session::headless
