#include "session/core/card.hpp"

#include <chrono>
#include <fstream>

#include <catch2/catch_test_macros.hpp>

#include "os/service/fs/client.test.hpp"

namespace lichii::session::headless {
namespace {

namespace fs = std::filesystem;
using os::fs::vfs::Kind;

TEST_CASE("only the selected SD mode and synthetic report cross the session boundary") {
    const fs::path root{"synthetic-sd-" +
                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())};
    REQUIRE(fs::create_directory(root));
    REQUIRE(fs::create_directory(root / "amberlith"));
    std::ofstream{root / "amberlith/mode", std::ios::binary} << "cpu\n";
    std::ofstream{root / "unrelated"} << "not imported";
    const auto request = ReadMode(root);
    REQUIRE(request);
    const auto command = DecodeToEmulator(Encode(ToEmulator{*request}).value());
    REQUIRE(command);
    const auto card = Card::Prepare(std::get<DebugRequest>(*command).json);
    REQUIRE(card);
    using os::service::fs::test::Request;
    os::service::fs::test::Client client({.sd = card->sd});
    const auto sd = client.Object(client.proxy, Request(18));
    client.Send(sd, Request(7).Path("/amberlith/mode"));
    CHECK_FALSE(card->sd->Open("/unrelated", 1));
    auto mode = card->sd->Open("/amberlith/mode", 1);
    REQUIRE(mode);
    std::array<u8, 4> buffer{};
    i64 count{};
    REQUIRE((*mode)->Read(0, buffer, count).Ok());
    CHECK(count == 4);
    CHECK(buffer == std::array<u8, 4>{'c', 'p', 'u', '\n'});
    CHECK_FALSE(card->Report(false));
    REQUIRE(card->sd->Create("/amberlith/runs", Kind::Directory).Ok());
    REQUIRE(card->sd->Create("/amberlith/runs/21c75b5", Kind::Directory).Ok());
    REQUIRE(card->sd->Create("/amberlith/last-run", Kind::File).Ok());
    constexpr auto path = "/amberlith/runs/21c75b5/report.jsonl";
    REQUIRE(card->sd->Create(path, Kind::File, 3).Ok());
    auto file = card->sd->Open(path, 2);
    REQUIRE(file);
    REQUIRE((*file)->Write(0, std::array<u8, 3>{'{', '}', '\n'}).Ok());
    file->reset();
    CHECK_FALSE(card->Report(true));
    const auto report = card->Report(false);
    REQUIRE(report);
    const auto event = DecodeToFrontend(Encode(ToFrontend{*report}).value());
    REQUIRE(event);
    const auto& reply = std::get<DebugReply>(*event);
    REQUIRE(reply.id == request->id);
    REQUIRE(reply.json == kReport);
    CHECK_FALSE(WriteReport(root, {}));
    REQUIRE(WriteReport(root, reply.attachment));
    CHECK_FALSE(fs::exists(root / "amberlith/last-run"));
    CHECK_FALSE(ReadMode(root));
    CHECK_FALSE(WriteReport(root, std::array<u8, 1>{'X'}));
    std::ifstream output{root / "amberlith/runs/21c75b5/report.jsonl", std::ios::binary};
    const std::string text{std::istreambuf_iterator<char>{output}, {}};
    CHECK(text == "{}\n");
    output.close();
    fs::remove_all(root);
}

TEST_CASE("the worker refuses malformed or oversized mode data") {
    for (const auto& value :
         {std::string{}, std::string{"f"}, std::string{"zz"}, std::string(2 * kMaxMode + 2, '0')}) {
        CHECK_FALSE(Card::Prepare(std::string{kModePrefix} + value + R"("})"));
    }
}

} // namespace
} // namespace lichii::session::headless
