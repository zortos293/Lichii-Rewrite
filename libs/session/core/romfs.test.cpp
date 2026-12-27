#include "session/core/romfs.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <semaphore>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "session/core/romfs_snapshot.hpp"

namespace lichii::session::headless {
namespace {

TEST_CASE("A pending RomFS flush keeps the loading thread responsive without publishing early") {
    struct Disk {
        std::binary_semaphore resume{0};
        bool success = true;

        bool Flush() { return resume.try_acquire_for(std::chrono::seconds{5}) && success; }
    } disk;
    const auto loader = std::this_thread::get_id();
    int pulses = 0;
    bool cancel = false;
    auto progress = [&] {
        if (++pulses == 2) {
            disk.resume.release();
        }
        return std::this_thread::get_id() == loader && (!cancel || pulses < 2);
    };
    SECTION("Success") {
        CHECK(FlushSnapshot(disk, progress));
    }
    SECTION("Disk error") {
        disk.success = false;
        CHECK_FALSE(FlushSnapshot(disk, progress));
    }
    SECTION("Cancelled while flushing") {
        cancel = true;
        CHECK_FALSE(FlushSnapshot(disk, progress));
    }
    CHECK(pulses >= 2);
}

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
