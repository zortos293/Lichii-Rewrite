#include "session/core/guest.hpp"

#include <filesystem>
#include <fstream>

#include <catch2/catch_test_macros.hpp>

#include "os/service/family.hpp"

namespace lichii::session {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr u32 kExitProcess = 0xd40000e1;
constexpr u32 kBreakpoint = 0xd4200000;
constexpr u32 kLoop = 0x14000000;

struct Homebrew {
    explicit Homebrew(u32 instruction) {
        constexpr u32 segment = 65536;
        std::vector<u32> words(3 * segment / sizeof(u32));
        words[0] = 0x14000020;
        words[0x10 / 4] = 0x304f524e;
        words[0x18 / 4] = 3 * segment;
        for (u32 i = 0; i < 3; ++i) {
            words[0x20 / 4 + 2 * i] = i * segment;
            words[0x24 / 4 + 2 * i] = segment;
        }
        words[0x38 / 4] = segment;
        words[0x40 / 4] = 0x12ab;
        words[0x80 / 4] = instruction;
        std::ofstream file{boot.path, std::ios::binary};
        REQUIRE(file.write(reinterpret_cast<const char*>(words.data()), 3 * segment));
        os::service::InstallFamilies(*services);
    }

    ~Homebrew() {
        std::error_code error;
        std::filesystem::remove(boot.path, error);
    }

    Boot boot{"guest-" + std::to_string(Clock::now().time_since_epoch().count()) + ".nro", 0, {}};
    std::shared_ptr<os::service::ServiceRegistry> services = std::make_shared<os::service::ServiceRegistry>();
    Guest guest;
};

TEST_CASE("The session runs an NRO to ExitProcess and retains its snapshot") {
    Homebrew app{kExitProcess};
    REQUIRE_FALSE(app.guest.Start(app.boot, app.services));
    REQUIRE(app.guest.WaitUntil(Clock::now() + 10s));
    REQUIRE_FALSE(app.guest.Join());
    const auto snapshot = app.guest.Snapshot();
    CHECK(snapshot.title_id == 0);
    CHECK(snapshot.title_name == "Homebrew");
    REQUIRE(snapshot.build_ids.size() == 1);
    CHECK(snapshot.build_ids.front() == "AB12" + std::string(60, '0'));
    CHECK_FALSE(snapshot.lichii_version.empty());
    CHECK_FALSE(app.guest.Join());
    CHECK(snapshot == app.guest.Snapshot());
}

TEST_CASE("A guest breakpoint is not a successful exit") {
    Homebrew app{kBreakpoint};
    REQUIRE_FALSE(app.guest.Start(app.boot, app.services));
    REQUIRE(app.guest.WaitUntil(Clock::now() + 10s));
    const auto fatal = app.guest.Join();
    REQUIRE(fatal);
    CHECK(fatal->kind == FatalKind::GuestCrash);
    CHECK(fatal->message.contains("breakpoint"));
    CHECK(app.guest.Join() == fatal);
}

TEST_CASE("The worker can time out and stop a guest that never exits") {
    Homebrew app{kLoop};
    REQUIRE_FALSE(app.guest.Start(app.boot, app.services));
    CHECK_FALSE(app.guest.WaitUntil(Clock::now() + 20ms));
    app.guest.Stop();
    REQUIRE(app.guest.WaitUntil(Clock::now() + 10s));
    CHECK_FALSE(app.guest.Join());
}

TEST_CASE("The real backend rejects invalid input before starting a thread") {
    Homebrew app{kExitProcess};
    auto other = app.boot;
    other.title_id = 1;
    const auto wrong_title = app.guest.Start(other, app.services);
    REQUIRE(wrong_title);
    CHECK(wrong_title->kind == FatalKind::CannotLoad);
    std::ofstream{app.boot.path, std::ios::binary} << "invalid";
    const auto malformed = app.guest.Start(app.boot, app.services);
    REQUIRE(malformed);
    CHECK(malformed->kind == FatalKind::CannotLoad);
    CHECK(app.guest.WaitUntil(Clock::now()));
    CHECK_FALSE(app.guest.Join());
}

} // namespace
} // namespace lichii::session
