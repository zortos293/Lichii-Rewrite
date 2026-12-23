// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Record format: Amberlith 21c75b5ff574, source/journal.h and source/runner.c.
#include "session/core/journal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>

namespace lichii::session::headless {
namespace {

constexpr std::string_view kBuild = "run 1.32.0 v1.31.0-15-g21c75b5 ";
constexpr std::string_view kReportStart =
    R"({"type":"note","text":"Amberlith 1.32.0 (v1.31.0-15-g21c75b5) starting"})"
    "\n";
constexpr size_t kRelaunches = 16;

std::string_view Take(std::string_view& text, std::string_view delimiter) {
    const auto end = text.find(delimiter);
    const auto value = text.substr(0, end);
    text.remove_prefix(end == text.npos ? text.size() : end + delimiter.size());
    return value;
}

bool Number(std::string_view& text, size_t& value) {
    const auto word = Take(text, " ");
    const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
    return error == std::errc{} && end == word.data() + word.size();
}

bool Counts(std::string_view text, std::array<size_t, 4>& counts) {
    return std::ranges::all_of(counts, [&](size_t& n) { return Number(text, n); }) && text.empty();
}

std::string RunKey(std::string_view mode) {
    if (mode.ends_with('\n')) {
        mode.remove_suffix(1);
    }
    if (Take(mode, " ") != "quick" || Take(mode, " ") != "notime" || Take(mode, " ") != "cpu") {
        return {};
    }
    std::vector<std::string_view> words{"cpu", "notime"};
    while (!mode.empty()) {
        const auto word = Take(mode, " ");
        if ((word != "fs" && word != "kernel" && word != "nvn" && word != "service") ||
            std::ranges::contains(words, word)) {
            return {};
        }
        words.push_back(word);
    }
    std::ranges::sort(words);
    std::string key{kBuild};
    for (auto word : words) {
        key += word;
        key += ' ';
    }
    key.pop_back();
    return key;
}

bool Step(std::string_view text, std::string_view report) {
    const auto name = Take(text, " ");
    size_t offset{};
    std::array<size_t, 4> counts;
    return !name.empty() && Number(text, offset) && offset >= kReportStart.size() &&
           offset <= report.size() && report[offset - 1] == '\n' && Counts(text, counts);
}

bool Start(std::string_view text) {
    const auto suite = Take(text, " ");
    size_t pass{};
    return !suite.empty() && suite.size() < 32 && Number(text, pass) && !text.empty() && text.size() < 160;
}

bool End(std::string_view text, std::string_view active) {
    const auto suite = Take(text, " ");
    const auto pass = Take(text, " ");
    const auto result = Take(text, " ");
    if (result != "pass" && result != "fail" && result != "skip" && result != "crashed" &&
        result != "muted") {
        return false;
    }
    if (suite.empty() || pass.empty() || pass.find_first_not_of("0123456789") != pass.npos || text.empty()) {
        return false;
    }
    return active.empty() || (Take(active, " ") == suite && Take(active, " ") == pass && active == text);
}

} // namespace

bool Journal::Resume(std::string_view mode, std::string_view journal, std::string_view report) {
    if (crashes_.size() >= kRelaunches || !report.starts_with(kReportStart) ||
        report.contains(R"({"type":"summary",)") || !journal.ends_with("\t\n") ||
        !journal.starts_with(previous_)) {
        return false;
    }
    auto added = journal.substr(previous_.size());
    if (previous_.empty()) {
        const auto key = RunKey(mode);
        if (key.empty() || Take(added, "\t\n") != key) {
            return false;
        }
    }
    if (Take(added, "\t\n") != std::format("launch {}", crashes_.size() + 1) ||
        (!crashes_.empty() && Take(added, "\t\n") != "crashed " + crashes_.back())) {
        return false;
    }
    std::string_view step;
    std::string_view active;
    while (!added.empty()) {
        auto line = Take(added, "\t\n");
        if (line.empty() || line.size() >= 744 || line.find_first_of("\r\n\t\0", 0, 4) != line.npos) {
            return false;
        }
        const auto record = Take(line, " ");
        if (record == "step" && step.empty() && Step(line, report)) {
            step = Take(line, " ");
        } else if (record == "start" && !step.empty() && Start(line)) {
            active = line;
        } else if (record == "end" && !step.empty() && End(line, active)) {
            active = {};
        } else if (record == "done" && !step.empty() && active.empty() && line == step) {
            step = {};
        } else {
            return false;
        }
    }
    if (active.empty() || std::ranges::contains(crashes_, active)) {
        return false;
    }
    crashes_.emplace_back(active);
    previous_ = journal;
    return true;
}

bool Journal::Finished(std::string_view journal, std::string_view report) const {
    if (!report.starts_with(kReportStart) || !journal.starts_with(previous_) || !journal.ends_with("\t\n")) {
        return false;
    }
    if (!crashes_.empty() &&
        !journal.substr(previous_.size())
             .starts_with(std::format("launch {}\t\ncrashed {}\t\n", crashes_.size() + 1, crashes_.back()))) {
        return false;
    }
    constexpr std::string_view marker = "\t\nfinished ";
    const auto pos = journal.rfind(marker);
    std::array<size_t, 4> counts;
    if (pos == journal.npos ||
        !Counts(journal.substr(pos + marker.size(), journal.size() - pos - marker.size() - 2), counts) ||
        counts[3] != crashes_.size()) {
        return false;
    }
    return report.ends_with(
        std::format(R"({{"type":"summary","passed":{},"failed":{},"skipped":{},"crashed":{}}})"
                    "\n",
                    counts[0], counts[1], counts[2], counts[3]));
}

} // namespace lichii::session::headless
