// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "debug/diagnostics.hpp"

#include <algorithm>
#include <array>
#include <format>

#include <nlohmann/json.hpp>

#include "base/version.hpp"
#include "debug/fixture.hpp"

namespace lichii::debug {
namespace {

using namespace std::chrono_literals;
using Json = nlohmann::json;
using State = session::SessionState;

constexpr std::array kStates{"idle", "loading", "running", "paused", "stopping", "ended"};

bool InRange(const Json& params, const char* name, u64 low, u64 high) {
    const auto it = params.find(name);
    return it == params.end() ||
           (it->is_number_unsigned() && low <= it->get<u64>() && it->get<u64>() <= high);
}

bool Only(const Json& params, std::initializer_list<std::string_view> names) {
    for (const auto& item : params.items()) {
        if (!std::ranges::contains(names, item.key())) {
            return false;
        }
    }
    return true;
}

} // namespace

void FixtureDiagnostics::Log(std::string_view text) {
    if (record_.lines.size() == 256) {
        record_.lines.pop_front();
    }
    ++record_.sequence;
    record_.lines.push_back(std::format("[{}] {}", kTitle, text));
}

void FixtureDiagnostics::Observe(const session::ToFrontend& event) {
    std::lock_guard lock{mutex_};
    if (const auto* state = std::get_if<session::State>(&event)) {
        record_.state = state->state;
        Log(kStates[static_cast<size_t>(record_.state)]);
    } else if (const auto* frame = std::get_if<session::FrameStats>(&event)) {
        if (++record_.presents == 1) {
            Log("first frame");
        }
        if (record_.frames.size() == 600) {
            record_.frames.pop_front();
        }
        record_.frames.push_back({Clock::now(), frame->frame_ms});
    } else if (const auto* snapshot = std::get_if<session::SessionSnapshot>(&event)) {
        record_.played_ms = snapshot->played_ms;
        record_.title_id = snapshot->title_id;
        Log("session snapshot");
    } else if (std::holds_alternative<session::Fatal>(event)) {
        Log("fatal");
    }
    changed_.notify_all();
}

std::optional<u16> FixtureDiagnostics::Listen(u16 port) {
    return server_.Listen(port,
                          [this](std::stop_token stop, std::string_view line) { return Reply(stop, line); });
}

std::string FixtureDiagnostics::Reply(std::stop_token stop, std::string_view line) {
    const auto request = Json::parse(line, nullptr, false);
    if (!request.is_object() || !request.contains("id") || !request["id"].is_number_unsigned()) {
        return R"({"id":null,"error":"expected a JSON request with an unsigned id"})";
    }
    const auto& id = request["id"];
    const auto error = [&](std::string_view message) { return Json{{"id", id}, {"error", message}}.dump(); };
    const auto success = [&](Json result) {
        result["synthetic"] = true;
        return Json{{"id", id}, {"result", std::move(result)}}.dump();
    };
    const auto empty = Json::object();
    const auto& params = request.contains("params") ? request["params"] : empty;
    if (!request.contains("method") || !request["method"].is_string() || !params.is_object()) {
        return error("expected a method and object params");
    }
    const auto& method = request["method"];
    if (method == "status") {
        if (!Only(params, {"fps_window_ms"}) || !InRange(params, "fps_window_ms", 0, 5000)) {
            return error("invalid fps_window_ms");
        }
        std::lock_guard lock{mutex_};
        const auto now = Clock::now();
        const auto since =
            std::max(record_.started, now - std::chrono::milliseconds{params.value("fps_window_ms", 500)});
        const auto count =
            std::ranges::count_if(record_.frames, [&](const Frame& f) { return f.time > since; });
        const auto seconds = std::chrono::duration<double>(now - since).count();
        return success({{"title", kTitle},
                        {"program_id", std::format("{:016X}", record_.title_id)},
                        {"build", kVersion},
                        {"renderer", "synthetic test pattern"},
                        {"state", kStates[static_cast<size_t>(record_.state)]},
                        {"powered_on", record_.state == State::Running || record_.state == State::Paused},
                        {"paused", record_.state == State::Paused},
                        {"presents", record_.presents},
                        {"fps", seconds > 0 ? static_cast<double>(count) / seconds : 0},
                        {"uptime_s", std::chrono::duration<double>(now - record_.started).count()}});
    }
    if (method == "log_tail") {
        if (!Only(params, {"limit", "after", "contains"}) || !InRange(params, "limit", 1, 5000) ||
            (params.contains("after") && !params["after"].is_number_unsigned()) ||
            (params.contains("contains") && !params["contains"].is_string())) {
            return error("invalid log_tail parameters");
        }
        const auto after = params.value("after", u64{});
        const auto limit = params.value("limit", size_t{200});
        const auto filter = params.value("contains", "");
        std::lock_guard lock{mutex_};
        std::deque<std::string> lines;
        u64 index = record_.sequence - record_.lines.size();
        u64 next = after;
        bool more = false;
        for (const auto& text : record_.lines) {
            if (++index <= after) {
                continue;
            }
            if (text.contains(filter)) {
                if (lines.size() == limit) {
                    more = true;
                    if (after != 0) {
                        break;
                    }
                    lines.pop_front();
                }
                lines.push_back(text);
            }
            next = index;
        }
        return success({{"lines", lines}, {"next", next}, {"more", more}});
    }
    if (method == "screenshot") {
        if (!Only(params, {"height", "timeout_s", "save"}) || !InRange(params, "height", 144, 2160) ||
            !InRange(params, "timeout_s", 1, 30) || (params.contains("save") && params["save"] != false)) {
            return error("expected height 144..2160 and timeout_s 1..30; server-side save is disabled");
        }
        const auto timeout = std::chrono::seconds{params.value("timeout_s", 5)};
        std::unique_lock lock{mutex_};
        const auto previous = record_.presents;
        changed_.wait_for(lock, stop, timeout,
                          [&] { return record_.presents != previous || record_.state == State::Ended; });
        if (record_.presents == previous) {
            return error("no fixture frame presented");
        }
        const auto frame = record_.presents;
        lock.unlock();
        const auto height = params.value("height", kHeight);
        const auto png = TestPattern(height);
        if (png.empty()) {
            return error("PNG encoding failed");
        }
        return success({{"width", height * 16 / 9},
                        {"height", height},
                        {"frame", frame},
                        {"source", kTitle},
                        {"png_base64", Base64(png)}});
    }
    return error("unsupported method");
}

} // namespace lichii::debug
