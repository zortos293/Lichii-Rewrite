#include "session/core/guest.hpp"

#include <bit>
#include <filesystem>
#include <fstream>

#include <catch2/catch_test_macros.hpp>

#include "os/fs/vfs/romfs.hpp"
#include "os/service/family.hpp"
#include "os/service/fs/client.test.hpp"
#include "os/service/fs/fs.results.hpp"
#include "session/core/romfs.hpp"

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

std::vector<u8> Assets(u8 value) {
    using Tables = os::fs::vfs::RomFsTables;
    Tables tables;
    auto root = tables.Root();
    tables.AddFile(root, "data", Tables::kStart, 4);
    std::vector<u8> image(Tables::kStart + 4);
    image[Tables::kStart] = value;
    image.append_range(tables.Finish(image, image.size()));
    const std::array<u64, 7> header{0x54455341, 0, 0, 0, 0, 0x38, image.size()};
    std::vector<u8> assets;
    assets.append_range(std::bit_cast<std::array<u8, sizeof(header)>>(header));
    assets.append_range(image);
    return assets;
}

TEST_CASE("NRO storage keeps its own snapshot alive until the last reader closes") {
    Homebrew app{kExitProcess};
    std::ifstream file{app.boot.path, std::ios::binary};
    std::vector<u8> source{std::istreambuf_iterator<char>{file}, {}};
    source.append_range(Assets(42));
    std::weak_ptr<const std::vector<u8>> lifetime;
    os::service::fs::RomFs reader;
    {
        auto bytes = std::make_shared<const std::vector<u8>>(std::move(source));
        lifetime = bytes;
        auto first = headless::MountNroRomFs(std::move(bytes));
        REQUIRE(first);
        reader = *first;
    }
    REQUIRE_FALSE(lifetime.expired());
    std::array<u8, 1> byte{};
    REQUIRE(reader.Read(os::fs::vfs::RomFsTables::kStart, byte));
    CHECK(byte[0] == 42);
    reader = {};
    CHECK(lifetime.expired());
}

TEST_CASE("Repeated NRO starts replace storage without replacing the selected card") {
    using os::service::fs::test::Request;
    auto client = std::make_shared<os::service::fs::test::Client>();
    Homebrew app{kExitProcess};
    const auto size = std::filesystem::file_size(app.boot.path);
    auto sd = os::fs::vfs::Volume::Card();
    REQUIRE(sd->Create("/marker", os::fs::vfs::Kind::File).Ok());
    auto launch = [&](u8 value) {
        std::filesystem::resize_file(app.boot.path, size);
        if (value) {
            const auto assets = Assets(value);
            std::ofstream file{app.boot.path, std::ios::binary | std::ios::app};
            REQUIRE(file.write(reinterpret_cast<const char*>(assets.data()),
                               static_cast<std::streamsize>(assets.size())));
        }
        REQUIRE_FALSE(app.guest.Start(app.boot, {client, &client->registry}, {.sd = sd}));
        REQUIRE(app.guest.WaitUntil(Clock::now() + 10s));
        REQUIRE_FALSE(app.guest.Join());
        const auto proxy = client->Service("fsp-srv");
        client->Send(proxy, Request(1, 2).Pid());
        client->Send(client->Object(proxy, Request(18)), Request(7).Path("/marker"));
        return proxy;
    };
    const auto first = client->Object(launch(42), Request(200));
    const auto second = client->Object(launch(73), Request(200));
    client->Send(launch(0), Request(200), os::result::fs::kTargetNotFound);
    for (const auto& [handle, value] : {std::pair{first, 42}, std::pair{second, 73}}) {
        client->Send(handle, Request(0, 4).Map(1).Arg(0, u64{0x200}).Arg(2, 1u));
        CHECK(client->buffer[0] == value);
    }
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

TEST_CASE("an NRO of the pinned size cannot claim journal recovery by faulting") {
    Homebrew app{kBreakpoint};
    std::ofstream{app.boot.path, std::ios::binary | std::ios::app} << "ASET";
    std::filesystem::resize_file(app.boot.path, 3950232);
    const auto rejected = app.guest.Start(app.boot, app.services, {.input = GuestInput::Amberlith});
    REQUIRE(rejected);
    CHECK(rejected->kind == FatalKind::CannotLoad);
    CHECK_FALSE(app.guest.IsAmberlith());
    REQUIRE_FALSE(app.guest.Start(app.boot, app.services));
    REQUIRE(app.guest.WaitUntil(Clock::now() + 10s));
    const auto fault = app.guest.Join();
    REQUIRE(fault);
    CHECK(fault->kind == FatalKind::GuestCrash);
    CHECK(app.guest.Restart(app.services));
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
