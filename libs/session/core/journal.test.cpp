#include "session/core/journal.hpp"

#include <format>

#include <catch2/catch_test_macros.hpp>

#include "session/core/card.hpp"

namespace lichii::session::headless {
namespace {

constexpr auto kMode = "quick notime cpu\n";
const std::string kNotes = R"({"type":"note","text":"Amberlith 1.32.0 (v1.31.0-15-g21c75b5) starting"})"
                           "\n";
const std::string kFirst = "run 1.32.0 v1.31.0-15-g21c75b5 cpu notime\t\nlaunch 1\t\n";
const std::string kStep = std::format("step cpu {} 0 0 0 0\t\n", kNotes.size());
const std::string kFault = kFirst + kStep + "start cpu 0 synthetic\t\n";
const std::string kNext = kFault + "launch 2\t\ncrashed cpu 0 synthetic\t\n";

std::string Fault(std::string_view key) {
    return std::format("run 1.32.0 v1.31.0-15-g21c75b5 {}\t\nlaunch 1\t\n{}start cpu 0 synthetic\t\n", key,
                       kStep);
}

TEST_CASE("pinned automatic modes resume only their own canonical journal") {
    struct Selection {
        std::string_view mode;
        std::string_view key;
    };
    constexpr Selection selections[] = {
        {"quick notime cpu audio", "audio cpu notime"},
        {"quick notime cpu clocks", "clocks cpu notime"},
        {"quick notime cpu display", "cpu display notime"},
        {"quick notime cpu graphics", "cpu graphics notime"},
        {"quick notime cpu music", "cpu music notime"},
        {"quick notime cpu video", "cpu notime video"},
        {"quick costboth notime cpu", "costboth cpu notime"},
        {"quick notime cpu service skip=ldn skip=bsd-local skip=set-sys skip=time-perm",
         "cpu notime service skip=bsd-local skip=ldn skip=set-sys skip=time-perm"},
        {"quick notime cpu fs kernel service", "cpu fs kernel notime service"},
        {"quick notime cpu fs kernel service nvn", "cpu fs kernel notime nvn service"},
    };
    for (const auto& [mode, key] : selections) {
        CAPTURE(mode);
        const auto fault = Fault(key);
        CHECK(Journal{}.Resume(mode, fault, kNotes));
        CHECK(Journal{}.Resume(std::string{mode} + '\n', fault, kNotes));
        CHECK_FALSE(Journal{}.Resume(mode, kFault, kNotes));
        CHECK_FALSE(Journal{}.Resume(kMode, fault, kNotes));
    }
}

TEST_CASE("new selections do not compose with other suites or arbitrary mode words") {
    for (const auto* mode :
         {"quick notime cpu audio audio", "quick notime cpu audio unknown", "quick notime cpu audio retry",
          "quick notime cpu audio unban", "quick notime cpu audio hooks", "quick notime cpu audio ",
          "quick notime cpu  audio", "quick notime cpu audio\r\n", "quick notime cpu audio\n\n",
          "quick notime audio", "quick cpu notime audio"}) {
        CAPTURE(mode);
        CHECK_FALSE(Journal{}.Resume(mode, Fault("audio cpu notime"), kNotes));
    }
    CHECK_FALSE(Journal{}.Resume("quick notime cpu ", kFault, kNotes));
    CHECK_FALSE(Journal{}.Resume("quick notime cpu audio", Fault("cpu notime audio"), kNotes));
    CHECK_FALSE(Journal{}.Resume("quick notime cpu audio music", Fault("audio cpu music notime"), kNotes));
    CHECK_FALSE(Journal{}.Resume("quick notime cpu fs audio", Fault("audio cpu fs notime"), kNotes));
    CHECK_FALSE(Journal{}.Resume("quick notime cpu net", Fault("cpu net notime"), kNotes));
    CHECK_FALSE(Journal{}.Resume("quick notime cpu fs fs", Fault("cpu fs notime"), kNotes));
    CHECK_FALSE(
        Journal{}.Resume("quick notime cpu service skip=ldn", Fault("cpu notime service skip=ldn"), kNotes));
    CHECK_FALSE(
        Journal{}.Resume("quick costboth notime cpu video", Fault("costboth cpu notime video"), kNotes));
    Journal journal;
    const auto fault = Fault("audio cpu notime");
    REQUIRE(journal.Resume("quick notime cpu audio", fault, kNotes));
    const auto next = fault + "launch 2\t\ncrashed cpu 0 synthetic\t\n" + kStep + "start cpu 0 other\t\n";
    CHECK_FALSE(journal.Resume("quick notime cpu music", next, kNotes));
    CHECK(journal.Resume("quick notime cpu audio", next, kNotes));
}

TEST_CASE("every relaunch requires the original virtual card mode bytes") {
    using os::fs::vfs::Kind;
    constexpr std::string_view mode = "quick notime cpu audio\n";
    std::string json{kModePrefix};
    for (char c : mode) {
        std::format_to(std::back_inserter(json), "{:02x}", static_cast<u8>(c));
    }
    const auto card = Card::Prepare(json + R"("})");
    REQUIRE(card);
    REQUIRE(card->sd->Create("/amberlith/runs", Kind::Directory).Ok());
    REQUIRE(card->sd->Create("/amberlith/runs/21c75b5", Kind::Directory).Ok());
    const auto write = [&](std::string_view path, std::string_view text) {
        auto file = card->sd->Open(path, 2);
        REQUIRE(file);
        REQUIRE((*file)->SetSize(static_cast<i64>(text.size())).Ok());
        REQUIRE((*file)->Write(0, {reinterpret_cast<const u8*>(text.data()), text.size()}).Ok());
    };
    constexpr auto report = "/amberlith/runs/21c75b5/report.jsonl";
    constexpr auto journal = "/amberlith/runs/21c75b5/journal";
    const auto fault = Fault("audio cpu notime");
    REQUIRE(card->sd->Create(report, Kind::File).Ok());
    REQUIRE(card->sd->Create(journal, Kind::File).Ok());
    write(report, kNotes);
    write(journal, fault);
    REQUIRE(card->Resume());
    write(journal, fault + "launch 2\t\ncrashed cpu 0 synthetic\t\n" + kStep + "start cpu 0 other\t\n");
    write("/amberlith/mode", "quick notime cpu audio");
    CHECK_FALSE(card->Resume());
    write("/amberlith/mode", mode);
    REQUIRE(card->Resume());
    CHECK_FALSE(card->Report(true));
}

TEST_CASE("a restart needs new guest progress and a complete case-start record") {
    Journal journal;
    CHECK_FALSE(journal.Resume("quick nojournal cpu", kFault, kNotes));
    CHECK_FALSE(journal.Resume(kMode, kFirst, kNotes));
    CHECK_FALSE(journal.Resume(kMode, kFault, {}));
    CHECK_FALSE(journal.Resume(kMode, kFault, kNotes + R"({"type":"summary","passed":0})"));
    CHECK_FALSE(journal.Resume(kMode, kFault.substr(0, kFault.size() - 1), kNotes));
    CHECK_FALSE(journal.Resume(kMode, kFirst + "step cpu 999 0 0 0 0\t\nstart cpu 0 bad\t\n", kNotes));
    CHECK_FALSE(journal.Resume(kMode, kFirst + "bad\t\n" + kStep + "start cpu 0 bad\t\n", kNotes));
    CHECK_FALSE(journal.Resume(kMode, kFault + "stopped\t\n", kNotes));
    REQUIRE(journal.Resume(kMode, kFault, kNotes));
    CHECK_FALSE(journal.Resume(kMode, kFault, kNotes));
    CHECK_FALSE(journal.Resume(kMode, kNext, kNotes));
    CHECK_FALSE(journal.Resume(kMode, kNext + kStep + "start cpu 0 synthetic\t\n", kNotes));
    CHECK_FALSE(journal.Resume(kMode, kFault + "launch 2\t\n" + kStep + "start cpu 0 other\t\n", kNotes));
    CHECK_FALSE(journal.Finished(kNext, kNotes));
    const auto finished = kNext + kStep + "end cpu 0 crashed synthetic\t\ndone cpu\t\nfinished 0 0 0 1\t\n";
    const auto report = kNotes + R"({"type":"summary","passed":0,"failed":0,"skipped":0,"crashed":1})"
                                 "\n";
    CHECK(journal.Finished(finished, report));
    CHECK_FALSE(journal.Finished(finished, kNotes));
    CHECK_FALSE(journal.Finished(finished, report + "partial"));
    CHECK_FALSE(journal.Finished(kFirst + "finished 0 0 0 1\t\n", report));
}

TEST_CASE("the pinned runner permits sixteen relaunches, not seventeen") {
    Journal journal;
    auto text = kFirst;
    for (int i = 1; i <= 17; ++i) {
        text += kStep + std::format("start cpu 0 test {}\t\n", i);
        CHECK(journal.Resume(kMode, text, kNotes) == (i <= 16));
        text += std::format("launch {}\t\ncrashed cpu 0 test {}\t\n", i + 1, i);
    }
}

TEST_CASE("support rehearsals and overlapping starts leave the last interrupted case active") {
    Journal journal;
    const auto support = std::format("step support {} 0 0 0 0\t\n", kNotes.size());
    const auto text = kFirst + support +
                      "end support 3 muted rehearsal\t\n"
                      "start support 0 first\t\nstart support 0 second\t\n"
                      "end support 0 muted second\t\nend support 10 pass verdict\t\ndone support\t\n" +
                      kStep + "start cpu 0 interrupted\t\n";
    CHECK(journal.Resume(kMode, text, kNotes));
}

} // namespace
} // namespace lichii::session::headless
