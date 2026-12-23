#include "session/core/journal.hpp"

#include <format>

#include <catch2/catch_test_macros.hpp>

namespace lichii::session::headless {
namespace {

constexpr auto kMode = "quick notime cpu\n";
const std::string kNotes = R"({"type":"note","text":"Amberlith 1.32.0 (v1.31.0-15-g21c75b5) starting"})"
                           "\n";
const std::string kFirst = "run 1.32.0 v1.31.0-15-g21c75b5 cpu notime\t\nlaunch 1\t\n";
const std::string kStep = std::format("step cpu {} 0 0 0 0\t\n", kNotes.size());
const std::string kFault = kFirst + kStep + "start cpu 0 synthetic\t\n";
const std::string kNext = kFault + "launch 2\t\ncrashed cpu 0 synthetic\t\n";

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
