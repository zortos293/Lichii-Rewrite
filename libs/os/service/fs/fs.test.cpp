// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The two SD mounts follow Amberlith 21c75b5ff574, source/hooks.c and source/sdk_fs.c.
#include "os/service/fs/client.test.hpp"

#include <random>

#include "base/unimplemented.hpp"
#include "os/fs/vfs/romfs.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/service/fs/fs.results.hpp"
#include "os/service/time/register.hpp"

namespace lichii::os::service::fs::test {
namespace {

using namespace result::fs;
namespace vfs = os::fs::vfs;
namespace container = os::fs::container;

struct Root {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() / ("lichii-save-" + std::to_string(std::random_device{}()));
    Root() { REQUIRE(std::filesystem::create_directory(path)); }
    ~Root() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

Request Save(u8 user, u64 program = 0, bool read_only = false) {
    return Request(read_only ? 53 : 51, 18).Arg(0, 1u).Arg(2, program).Arg(4, user).Arg(10, 1u);
}

TEST_CASE("Failed RomFS reads clear partial data and reject invalid ranges before I/O") {
    u32 calls{};
    RomFs image{u64{1} << 34, [&](u64 offset, std::span<u8> bytes) {
                    ++calls;
                    CHECK(offset == (u64{1} << 34) - 4);
                    bytes[0] = 42;
                    return false;
                }};
    Client client({.romfs = image});
    const auto storage = client.Object(client.proxy, Request(200));
    const auto end = client.Number(storage, Request(4));
    CHECK(end == (i64{1} << 34));
    client.Send(storage, Request(0, 4).Map(4).Arg(0, i64{-1}).Arg(2, 4u), kInvalidOffset);
    client.Send(storage, Request(0, 4).Map(4).Arg(2, i64{-1}), kInvalidSize);
    client.Send(storage, Request(0, 4).Map(4).Arg(2, 5u), kInvalidSize);
    client.Send(storage, Request(0, 4).Map(4).Arg(0, end).Arg(2, 1u), kOutOfRange);
    client.Send(storage, Request(0, 4).Map(4).Arg(0, end));
    REQUIRE(calls == 0);
    client.Send(storage, Request(0, 4).Map(4).Arg(0, end - 4).Arg(2, 4u), kReadUnpermitted);
    CHECK(calls == 1);
    CHECK(std::ranges::equal(client.buffer.first(4), std::array<u8, 4>{}));
}

TEST_CASE("Temporary storage survives remounts but not a new launch on the same SD") {
    const Mounts mounts{.sd = vfs::Volume::Card()};
    const auto temporary = [](u32 command = 51) { return Request(command, 18).Arg(0, 3u).Arg(10, 4u); };
    {
        Client client(mounts, 0);
        const auto temp = client.Object(client.proxy, temporary());
        client.Create(temp, "/marker", 1);
        const auto file = client.Open(temp, "/marker", 2);
        client.buffer[0] = 71;
        client.Write(file, 0, 1);
        client.Close(file);
        client.Send(temp, Request(10));
        client.Close(temp);
        client.Close(client.proxy);

        const auto proxy = client.Service("fsp-srv");
        client.Send(proxy, Request(1, 2).Pid());
        const auto reopened = client.Object(proxy, temporary());
        const auto view = client.Object(proxy, temporary(53));
        client.Send(view, Request(7).Path("/marker"));
        client.Send(view, Request(1).Path("/marker"), kWriteUnpermitted);
        client.Send(view, Request(10), kWriteUnpermitted);
        const auto reader = client.Open(reopened, "/marker", 1);
        client.buffer[0] = 0;
        REQUIRE(client.Read(reader, 0, 1) == 1);
        CHECK(client.buffer[0] == 71);
        const auto sd = client.Object(proxy, Request(18));
        client.Send(sd, Request(7).Path("/marker"), kPathNotFound);
        client.Create(sd, "/promise", 1);
        client.Send(reopened, Request(7).Path("/promise"), kPathNotFound);
    }
    Client next(mounts, 0);
    const auto temp = next.Object(next.proxy, temporary());
    next.Send(temp, Request(7).Path("/marker"), kPathNotFound);
    next.Send(next.Object(next.proxy, Request(18)), Request(7).Path("/promise"));
    next.Send(next.proxy, temporary().Arg(0, 1u), kUnsupportedOperation);
    next.Send(next.proxy, temporary().Arg(10, 1u), kUnsupportedOperation);
    next.Send(next.proxy, temporary().Arg(10, 0x10004u), kUnsupportedOperation);
    next.Send(next.proxy, temporary().Arg(2, 42u), kTargetNotFound);
    next.Send(next.proxy, temporary().Arg(4, 1u), kTargetNotFound);
}

TEST_CASE("SD timestamps track creation, modification and access on the registered guest clock") {
    using namespace std::chrono_literals;
    auto ticks = 10s;
    const auto card = vfs::Volume::Card();
    REQUIRE(card->Create("/seed", vfs::Kind::File).Ok());
    Client client({.sd = card});
    time::Register(client.registry, [&] { return ticks; });
    const auto clock = client.Object(client.Service("time:u"), Request(0));
    const auto before = client.process->Handles().Count();
    const auto proxy = client.Service("fsp-srv");
    client.Send(proxy, Request(1, 2).Pid());
    const auto sd = client.Object(proxy, Request(18));
    client.Close(proxy);
    REQUIRE(client.process->Handles().Count() == before + 1);
    const i64 start = client.Number(clock, Request(0));
    REQUIRE(start > 0);
    const auto stamp = [&](std::string_view path) {
        const auto words = client.Send(sd, Request(14).Path(path));
        REQUIRE(words[1] == 16);
        std::array<i64, 4> times{};
        std::memcpy(times.data(), &words[8], sizeof(times));
        return times;
    };
    CHECK(stamp("/seed") == std::array<i64, 4>{});
    client.Create(sd, "/stamp", 1);
    const auto file = client.Open(sd, "/stamp", 3);
    ticks += 15s;
    client.Write(file, 0, 1);
    ticks += 5s;
    CHECK(stamp("/stamp") == std::array<i64, 4>{start, start + 15, start, 1});
    REQUIRE(client.Read(file, 0, 1) == 1);
    ticks += 8s;
    client.Send(file, Request(3, 2).Arg(0, i64{3}));
    ticks += 20s;
    client.Send(file, Request(1, 6).Map(1, true).Arg(2, i64{3}).Arg(4, i64{1}),
                kFileExtensionWithoutOpenModeAllowAppend);
    client.Close(file);
    client.Send(sd, Request(5).Path("/stamp").Path("/renamed"));
    client.Send(sd, Request(14).Path("/stamp"), kPathNotFound);
    CHECK(stamp("/renamed") == std::array<i64, 4>{start, start + 28, start + 20, 1});
    CHECK(client.process->Handles().Count() == before + 1);
}

TEST_CASE("Amberlith mode probe and IPC startup both mount SD in fresh fsp-srv domains") {
    const auto sd = vfs::Volume::Card();
    REQUIRE(sd->Create("/amberlith", vfs::Kind::Directory).Ok());
    REQUIRE(sd->Create("/amberlith/mode", vfs::Kind::File, 3).Ok());
    constexpr std::array<u8, 3> mode{'i', 'p', 'c'};
    auto seed = sd->Open("/amberlith/mode", 2);
    REQUIRE(seed.has_value());
    REQUIRE((*seed)->Write(0, mode).Ok());
    seed->reset();
    Client client({.sd = sd});
    client.Close(client.proxy);
    const auto probe = [&] {
        const auto proxy = client.Service("fsp-srv");
        Request control(0);
        control.words[0] = 5;
        const u32 root = client.Send(proxy, control)[8];
        REQUIRE(root == 1);
        client.Domain(proxy, root, Request(1, 2).Pid());
        control.command = 2;
        const auto clone = client.Object(proxy, control);
        const auto mounted = client.Domain(clone, root, Request(18));
        REQUIRE(mounted[4] == 1);
        const u32 card = mounted[12];
        REQUIRE(card > root);
        const auto opened = client.Domain(proxy, card, Request(8, 1).Path("/amberlith/mode").Arg(0, 1u));
        REQUIRE(opened[4] == 1);
        const auto read = client.Domain(clone, opened[12], Request(0, 6).Map(8).Arg(4, 8u));
        REQUIRE(read[12] == 3);
        REQUIRE(std::ranges::equal(client.buffer.first(3), mode));
        client.Close(clone);
        client.Close(proxy);
    };
    probe();
    const auto time = client.Service("time:u");
    probe();
    client.Close(time);
    REQUIRE(std::ranges::none_of(UnimplementedCalls(), [](const auto& call) {
        return call.name.ends_with("::SetCurrentProcess") || call.name.ends_with("::OpenSdCardFileSystem");
    }));
}

TEST_CASE("Account saves publish only at commit, then reopen by title and all 16 user bytes") {
    Root root;
    const Mounts mounts{.save_root = root.path, .user = {7}};
    {
        Client client(mounts);
        client.Send(client.proxy, Save(8), kTargetNotFound);
        client.Send(client.proxy, Save(7, 43), kTargetNotFound);
        client.Send(client.proxy, Save(7).Arg(10, 3u), kUnsupportedOperation);
        const auto save = client.Object(client.proxy, Save(7));
        client.Send(save, Request(2).Path("/slots"));
        client.Create(save, "/slots/a", 0);
        const auto file = client.Open(save, "/slots/a", 6);
        client.buffer[0] = 91;
        client.Write(file, 2, 1);
        client.Send(file, Request(2));
        client.Send(save, Request(10), kWriteModeFileNotClosed);
        client.Close(file);
        client.Send(save, Request(10));
        const auto view = client.Object(client.proxy, Save(7, 42, true));
        client.Send(view, Request(8, 1).Path("/slots/a").Arg(0, 2u), kWriteUnpermitted);
        client.Send(view, Request(1).Path("/slots/a"), kWriteUnpermitted);
        client.Send(view, Request(10), kWriteUnpermitted);
        client.Send(save, Request(1).Path("/slots/a"));
        client.Close(view);
        client.Close(save);
        const auto reopened = client.Object(client.proxy, Save(7));
        REQUIRE(client.Send(reopened, Request(7).Path("/slots/a"))[8] == 1);
        REQUIRE_FALSE(vfs::Volume::Save(root.path, 42, {7}));
    }
    {
        Client client(mounts);
        const auto save = client.Object(client.proxy, Save(7));
        const auto file = client.Open(save, "/slots/a", 1);
        REQUIRE(client.Read(file, 0, 4) == 3);
        REQUIRE(client.buffer[0] == 0);
        REQUIRE(client.buffer[1] == 0);
        REQUIRE(client.buffer[2] == 91);
    }
    for (const bool other_user : {false, true}) {
        auto isolated = mounts;
        isolated.user.back() = other_user ? 1 : 0;
        Client client(isolated, other_user ? 42 : 43);
        const auto save = client.Object(client.proxy, Save(7).Arg(7, other_user ? 1u << 24 : 0u));
        client.Send(save, Request(7).Path("/slots"), kPathNotFound);
        client.Create(save, "/unique", 4);
        client.Send(save, Request(10));
    }
    Client original(mounts);
    const auto save = original.Object(original.proxy, Save(7));
    original.Send(save, Request(7).Path("/unique"), kPathNotFound);
    REQUIRE(original.Send(save, Request(7).Path("/slots/a"))[8] == 1);
}

TEST_CASE("An invalid snapshot refuses a mount instead of losing the save") {
    Root root;
    {
        auto save = vfs::Volume::Save(root.path, 42, {7});
        REQUIRE(save);
        REQUIRE(save->Create("/test", vfs::Kind::File, 4).Ok());
        REQUIRE(save->Commit().Ok());
    }
    for (const auto& entry : std::filesystem::directory_iterator(root.path)) {
        if (entry.path().extension() == ".save") {
            std::filesystem::resize_file(entry.path(), entry.file_size() - 1);
        }
    }
    Client client({.save_root = root.path, .user = {7}});
    client.Send(client.proxy, Save(7), kTargetNotFound);
}

TEST_CASE("Directory listings, cursor, recursive operations and report exchange use the virtual card") {
    auto card = vfs::Volume::Card();
    Client client({.sd = card});
    const auto sd = client.Object(client.proxy, Request(18));
    client.Send(sd, Request(2).Path("/dir"));
    client.Create(sd, "/dir/report.jsonl", 1);
    const auto file = client.Open(sd, "/dir/report.jsonl", 2);
    client.Send(sd, Request(6).Path("/dir").Path("/new"));
    client.buffer[0] = 42;
    client.Write(file, 0, 1);
    client.Close(file);
    auto host = card->Open("/new/report.jsonl", 1);
    REQUIRE(host.has_value());
    std::array<u8, 1> report{};
    i64 count = 0;
    REQUIRE((*host)->Read(0, report, count).Ok());
    REQUIRE(report[0] == 42);
    host->reset();
    client.Send(sd, Request(3).Path("/new"), kDirectoryNotEmpty);
    const auto dir = client.Object(sd, Request(9, 1).Path("/new").Arg(0, 3u));
    REQUIRE(client.Number(dir, Request(1)) == 1);
    REQUIRE(client.Number(dir, Request(0).Map(0x310)) == 1);
    REQUIRE(std::memcmp(client.buffer.data(), "report.jsonl", 13) == 0);
    REQUIRE(client.buffer[0x304] == 1);
    REQUIRE(client.buffer[0x308] == 1);
    REQUIRE(client.Number(dir, Request(0).Map(0x310)) == 0);
    client.Send(sd, Request(13).Path("/new"));
    client.Send(sd, Request(3).Path("/new"));
    REQUIRE(client.Number(sd, Request(11).Path("/")) == vfs::Volume::kCapacity);
}

TEST_CASE("The IPC boundary checks paths, permissions, lengths, quotas and missing commands") {
    Client client;
    const auto sd = client.Object(client.proxy, Request(18));
    for (const auto path : {"../x", "/../x", "C:/x", "/x/./a", "//x", "/x\\..\\x"}) {
        client.Send(sd, Request(2).Path(path), kInvalidArgument);
    }
    client.Send(sd, Request(2).Path(std::string(0x301, 'a')), kInvalidArgument);
    client.Send(sd, Request(0, 4).Path("/bad").Arg(2, i64{-1}), kInvalidSize);
    client.Send(sd, Request(0, 4).Path("/bad").Arg(2, ~u64{0} >> 1), kUsableSpaceNotEnough);
    client.Create(sd, "/data", 4);
    client.Send(sd, Request(8, 1).Path("/data"), kInvalidModeForFileOpen);
    const auto file = client.Open(sd, "/data", 2);
    client.Send(file, Request(1, 6).Map(1, true).Arg(4, i64{2}), kInvalidSize);
    client.Send(file, Request(1, 6).Map(1, true).Arg(2, i64{-1}).Arg(4, i64{1}), kInvalidOffset);
    client.Send(file, Request(1, 6).Map(5, true).Arg(4, i64{5}), kFileExtensionWithoutOpenModeAllowAppend);
    client.Send(file, Request(0, 6).Map(1).Arg(4, i64{1}), kReadUnpermitted);
    client.Send(file, Request(3, 2).Arg(0, i64{7}));
    REQUIRE(client.Number(file, Request(4)) == 7);
    client.Send(client.proxy, Request(19), result::sf::kUnknownMethodId);
    client.Send(sd, Request(16), result::sf::kUnknownMethodId);
    REQUIRE(std::ranges::any_of(UnimplementedCalls(), [](const auto& call) {
        return call.name == "nn::fssrv::sf::IFileSystemProxy::FormatSdCardFileSystem" && call.count;
    }));
}

TEST_CASE("Selected U5 plain NUP members become read-only RomFS storage over IPC") {
    constexpr std::array<u8, 3> bytes{'a', 'b', 'c'};
    constexpr std::array<u8, 32> digest{0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
                                        0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
                                        0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    constexpr std::array<u8, 32> toc_digest{0xac, 0x2c, 0x99, 0xea, 0x1b, 0xc7, 0xd2, 0x21, 0x6d, 0x85, 0xa0,
                                            0xe7, 0x28, 0x98, 0x26, 0x92, 0x4c, 0x66, 0xbc, 0xc8, 0x42, 0xd1,
                                            0xaa, 0x94, 0x7f, 0xf5, 0x44, 0xf4, 0x9a, 0x32, 0x57, 0x7d};
    std::array<u8, 419> package{};
    const auto put = [&](u32 at, const auto& value) {
        std::memcpy(package.data() + at, &value, sizeof(value));
    };
    put(0, "NUP\1");
    put(4, 0x10080u);
    put(8, 128u);
    put(16, 288u);
    put(24, toc_digest);
    put(56, 416u);
    put(64, 419u);
    put(72, 1u);
    put(128, "TOC\1");
    put(132, 1u);
    put(136, 3u);
    put(144, 1u);
    put(152, 276u);
    put(160, 12u);
    put(176, 42u);
    put(188, ~u32{0});
    put(192, 1u);
    put(240, std::array<u32, 4>{0, 0, 0, 1});
    put(264, std::array<u32, 4>{0, 5, 1, 1});
    put(288, std::array<u32, 4>{5, 3, 2, 1});
    put(312, std::array<u32, 8>{8, 4, 3, 0, 416, 0, 3, 0});
    put(344, digest);
    put(392, std::array<u32, 3>{1, 2, 3});
    put(404, "romfsdirtext");
    put(416, bytes);
    auto nup = container::OpenNup(package);
    REQUIRE(nup.has_value());
    const auto root = nup->packages.front().romfs.value();
    auto built = vfs::BuildRomFs(*nup, root);
    REQUIRE(built.has_value());
    const auto image = std::make_shared<const std::vector<u8>>(std::move(*built));
    Client client({.romfs = image});
    const auto storage = client.Object(client.proxy, Request(200));
    const auto size = client.Number(storage, Request(4));
    REQUIRE(size == static_cast<i64>(image->size()));
    client.Send(storage, Request(0, 4).Map(static_cast<u32>(size)).Arg(2, size));
    const auto word = [&](u64 at) {
        REQUIRE(at + sizeof(u32) <= image->size());
        u32 value;
        std::memcpy(&value, client.buffer.data() + at, sizeof(value));
        return value;
    };
    REQUIRE(word(0) == 0x50);
    const auto dirs = word(24);
    const auto child = word(dirs + 8);
    REQUIRE(child == 24);
    REQUIRE(std::memcmp(client.buffer.data() + dirs + child + 24, "dir", 3) == 0);
    const auto entry = word(56) + word(dirs + child + 12);
    REQUIRE(word(entry) == child);
    REQUIRE(std::memcmp(client.buffer.data() + entry + 32, "text", 4) == 0);
    const auto offset = word(72) + word(entry + 8);
    REQUIRE(word(entry + 16) == 3);
    client.Send(storage, Request(0, 4).Map(3).Arg(0, offset).Arg(2, 3u));
    REQUIRE(std::ranges::equal(bytes, client.buffer.first(3)));
    client.Send(storage, Request(0, 4).Map(3).Arg(0, size).Arg(2, 3u), kOutOfRange);
    client.Send(storage, Request(1, 4).Map(3, true).Arg(2, 3u), kWriteUnpermitted);
    client.Send(client.proxy, Request(201, 2).Arg(0, 43u), kTargetNotFound);
    package.back() ^= 1;
    REQUIRE((vfs::BuildRomFs(*nup, root) == std::unexpected(container::ContainerError::Integrity)));
    nup->directories[root].directories = {root};
    REQUIRE((vfs::BuildRomFs(*nup, root) == std::unexpected(container::ContainerError::InvalidLayout)));
}

} // namespace
} // namespace lichii::os::service::fs::test
