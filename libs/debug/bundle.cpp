// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "debug/diagnostics.hpp"

#include <algorithm>
#include <format>
#include <memory>
#include <numeric>

#include <miniz.h>
#include <nlohmann/json.hpp>

#include "base/version.hpp"
#include "debug/fixture.hpp"

namespace lichii::debug {
namespace {

using Json = nlohmann::json;
using Archive = std::expected<std::vector<u8>, std::string>;
constexpr size_t kLimit = 19 * 1024 * 1024;

struct Part {
    const char* path;
    std::string bytes;
};

Archive Pack(const std::vector<Part>& parts, const std::string& manifest) {
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 0)) {
        return std::unexpected("cannot initialize ZIP writer");
    }
    const std::unique_ptr<mz_zip_archive, decltype(&mz_zip_writer_end)> cleanup{&zip, mz_zip_writer_end};
    for (const auto& [path, bytes] : parts) {
        if (!mz_zip_writer_add_mem(&zip, path, bytes.data(), bytes.size(), MZ_NO_COMPRESSION)) {
            return std::unexpected(std::format("cannot add {}", path));
        }
    }
    void* data{};
    size_t size{};
    if (!mz_zip_writer_add_mem(&zip, "bundle.json", manifest.data(), manifest.size(), MZ_NO_COMPRESSION) ||
        !mz_zip_writer_finalize_heap_archive(&zip, &data, &size)) {
        return std::unexpected("cannot finalize ZIP");
    }
    const std::unique_ptr<void, decltype(&mz_free)> bytes{data, mz_free};
    if (size > kLimit) {
        return std::unexpected("bundle exceeds 19 MiB");
    }
    const auto* start = static_cast<const u8*>(data);
    return std::vector<u8>{start, start + size};
}

Json KeyList(const std::vector<u64>& keys) {
    auto result = Json::array();
    for (auto key : keys) {
        result.push_back(std::format("{:016X}", key));
    }
    return result;
}

} // namespace

Archive FixtureDiagnostics::Bundle(const CacheKeys& keys) const {
    if (keys.modules.size() > 4096 || keys.shaders.size() > 4096) {
        return std::unexpected("too many fixture cache keys");
    }
    const auto session = [&] {
        std::lock_guard lock{mutex_};
        return record_;
    }();
    std::string log;
    for (const auto& line : session.lines) {
        log += line + '\n';
    }
    std::vector<f32> intervals;
    for (const Frame& frame : session.frames) {
        intervals.push_back(frame.ms);
    }
    Json times{{"synthetic", true}, {"frames", intervals.size()}, {"intervals_ms", intervals}};
    if (!intervals.empty()) {
        const auto seconds = std::accumulate(intervals.begin(), intervals.end(), 0.0) / 1000;
        std::ranges::sort(intervals);
        times["seconds"] = seconds;
        times["fps"] = seconds > 0 ? static_cast<double>(intervals.size()) / seconds : 0;
        times["p99_ms"] = intervals[(intervals.size() * 99 - 1) / 100];
        times["longest_ms"] = intervals.back();
    }
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const Json system{{"synthetic", true}, {"os", ""}, {"cpu", ""}};
    Json manifest{
        {"format", "lichii-bug-bundle"},
        {"version", 1},
        {"synthetic", true},
        {"created", std::format("{:%FT%TZ}", now)},
        {"trigger", "fixture"},
        {"build", {{"name", "Lichii"}, {"version", kVersion}, {"tag", kVersion}}},
        {"game", {{"title", kTitle}, {"program_id", std::format("{:016X}", session.title_id)}}},
        {"system", system},
        {"gpu", {{"renderer", "synthetic test pattern"}}},
        {"frame", {{"captured", false}, {"error", "No GPU in the P3 test core"}}},
        {"presents", session.presents},
        {"module_keys", KeyList(keys.modules)},
        {"shader_keys", KeyList(keys.shaders)},
        {"size_limit", kLimit},
        {"dropped", Json::array()},
        {"bytes", 0},
    };
    if (session.played_ms) {
        manifest["played_ms"] = *session.played_ms;
    }
    std::vector<Part> parts{
        {"README.md", "Synthetic P3 fixture. The TEST pattern is generated, not a GPU capture.\n"},
        {"logs/eden_log.txt", log},
        {"settings.txt", "Synthetic fixture. Raw overrides omitted.\n"},
        {"system.json", system.dump()},
        {"mods.json", "[]"},
        {"frame_times.json", times.dump()},
    };
    times.erase("intervals_ms");
    manifest["frame_times"] = times;
    if (session.presents > 0) {
        const auto png = TestPattern(kHeight);
        if (png.empty()) {
            return std::unexpected("PNG encoding failed");
        }
        parts.push_back({"screenshot.png", {reinterpret_cast<const char*>(png.data()), png.size()}});
    } else {
        manifest["screenshot_error"] = "No fixture frame presented";
    }
    for (const auto& [path, bytes] : parts) {
        manifest["parts"].push_back({{"path", path}, {"bytes", bytes.size()}});
    }
    auto archive = Pack(parts, manifest.dump());
    while (archive && manifest["bytes"] != archive->size()) {
        manifest["bytes"] = archive->size();
        archive = Pack(parts, manifest.dump());
    }
    return archive;
}

} // namespace lichii::debug
