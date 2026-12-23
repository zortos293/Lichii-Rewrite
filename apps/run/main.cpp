#include <charconv>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <print>

#include "base/version.hpp"
#include "session/core/headless.hpp"
#include "session/message.hpp"
#include "session/transport/launcher.hpp"

namespace lichii::session {

int Serve(std::span<char*> arguments);

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kUsage =
    "usage: lichii-run [--in-process] [--set KEY=VALUE]... [--frames N | --until-exit [--windowed] [--sdmc "
    "DIR]]\n"
    "                  [--timeout-ms N] [--result FILE] [--fake-crash | --fake-hang | --fake-exit] FILE\n"
    "       lichii-run --until-exit [--windowed] --exefs DIR [--romfs FILE | --romfs-dir DIR]\n"
    "                  [--set KEY=VALUE] [--in-process]\n"
    "                  [--timeout-ms N] [--result FILE]\n"
    "       lichii-run --version\n"
    "Use --until-exit for plain NRO or ExeFS execution. Defaults: 1 fake frame, 10000 ms. Results are JSON.\n"
    "Use --windowed for NVN presentation. The default is headless.\n"
    "Exit codes: 0 completed, 1 failed, 2 bad arguments, 3 crashed, 4 timed out.";

enum class Simulation { None, Crash, Hang, Exit };

struct Options {
    std::string file;
    std::string romfs;
    headless::RomFsKind romfs_kind = headless::RomFsKind::Image;
    std::filesystem::path result;
    std::filesystem::path sdmc;
    std::vector<SetSetting> settings;
    std::optional<u32> frames;
    u32 timeout_ms = 10000;
    bool local = false;
    bool windowed = false;
    bool exefs = false;
    Simulation simulation = Simulation::None;

    bool RunGuest() const { return !frames && simulation == Simulation::None; }
};

bool Positive(std::string_view s, u32& value) {
    const auto [next, error] = std::from_chars(s.data(), s.data() + s.size(), value);
    return error == std::errc{} && next == s.data() + s.size() && value > 0;
}

std::optional<Options> Parse(std::span<char*> args) {
    Options options;
    bool until_exit = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg{args[i]};
        if (arg == "--in-process") {
            options.local = true;
        } else if (arg == "--until-exit" && !until_exit) {
            until_exit = true;
        } else if (arg == "--windowed" && !options.windowed) {
            options.windowed = true;
        } else if (arg == "--fake-crash" && options.simulation == Simulation::None) {
            options.simulation = Simulation::Crash;
        } else if (arg == "--fake-hang" && options.simulation == Simulation::None) {
            options.simulation = Simulation::Hang;
        } else if (arg == "--fake-exit" && options.simulation == Simulation::None) {
            options.simulation = Simulation::Exit;
        } else if (!arg.starts_with('-') && options.file.empty()) {
            options.file = arg;
        } else if (++i < args.size()) {
            const std::string_view value{args[i]};
            if (arg == "--set") {
                const auto equals = value.find('=');
                if (equals == 0 || equals == value.npos || equals + 1 == value.size()) {
                    return {};
                }
                options.settings.push_back(
                    {std::string{value.substr(0, equals)}, std::string{value.substr(equals + 1)}});
            } else if (arg == "--exefs" && !value.empty() && !value.starts_with('-') &&
                       options.file.empty()) {
                options.exefs = true;
                options.file = value;
            } else if ((arg == "--romfs" || arg == "--romfs-dir") && !value.empty() &&
                       !value.starts_with('-') && options.romfs.empty()) {
                options.romfs = value;
                if (arg == "--romfs-dir") {
                    options.romfs_kind = headless::RomFsKind::Directory;
                }
            } else if (arg == "--result" && !value.empty()) {
                options.result = std::u8string{value.begin(), value.end()};
            } else if (arg == "--sdmc" && !value.empty() && options.sdmc.empty()) {
                options.sdmc = std::u8string{value.begin(), value.end()};
            } else if (arg == "--frames" && !options.frames && Positive(value, options.frames.emplace())) {
                continue;
            } else if (arg == "--timeout-ms" && Positive(value, options.timeout_ms)) {
                continue;
            } else {
                return {};
            }
        } else {
            return {};
        }
    }
    if (options.file.empty() || (until_exit && options.frames) ||
        (options.windowed && (!until_exit || !options.RunGuest())) ||
        (!options.exefs && !options.romfs.empty()) ||
        (options.exefs && (!until_exit || options.simulation != Simulation::None || !options.sdmc.empty())) ||
        (!until_exit && (options.simulation == Simulation::Exit || !options.sdmc.empty()))) {
        return {};
    }
    if (!until_exit && !options.frames) {
        options.frames = 1;
    }
    return options;
}

struct Inbox {
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<ToFrontend> events;
    u64 presented_frames = 0;

    static void Receive(void* user, const u8* message, size_t size) {
        auto& self = *static_cast<Inbox*>(user);
        std::lock_guard lock{self.mutex};
        auto event = DecodeToFrontend({message, size}).value();
        if (const auto* reply = std::get_if<DebugReply>(&event);
            reply && reply->id == headless::kRequest && reply->json == headless::kPresented &&
            reply->attachment.size() == sizeof(self.presented_frames)) {
            std::memcpy(&self.presented_frames, reply->attachment.data(), sizeof(self.presented_frames));
            return;
        }
        self.events.push_back(std::move(event));
        self.ready.notify_one();
    }
};

struct Result {
    bool real = false;
    u32 relaunches = 0;
    u64 frames = 0;
    u32 cancelled = 0;
    std::optional<SessionSnapshot> snapshot;
    u32 child_code = 0;

    std::string Json(int code, bool exefs) const {
        std::string identity;
        if (exefs && snapshot && !snapshot->build_ids.empty()) {
            identity = std::format(R"(,"title_id":"{:016X}","build_ids":{})", snapshot->title_id,
                                   snapshot->build_ids);
        }
        return std::format(
            R"({{"core":"{}","exit_code":{},"child_code":{},"relaunches":{},"frames":{},"cancelled_applets":{},"settings":{},"played_ms":{}{}}})",
            real ? "real" : "fake", code, child_code, relaunches, frames, cancelled,
            snapshot ? snapshot->settings.size() : 0, snapshot ? snapshot->played_ms : 0, identity);
    }
};

bool Start(const Options& options, Result& result, const ToFrontend& event, const auto& send) {
    const auto* reply = std::get_if<DebugReply>(&event);
    if (!reply || reply->id != headless::kRequest ||
        (reply->json != headless::kFake && reply->json != headless::kReal)) {
        return false;
    }
    result.real = reply->json == headless::kReal;
    if (result.real != options.RunGuest()) {
        std::println(stderr, "The worker did not select the requested backend");
        return false;
    }
    if (result.real && !options.exefs && !options.settings.empty()) {
        std::println(stderr, "NRO execution does not support --set");
        return false;
    }
    if (!options.romfs.empty() && !send(headless::RomFsRequest(options.romfs, options.romfs_kind))) {
        std::println(stderr, "Invalid RomFS path");
        return false;
    }
    if (!options.sdmc.empty()) {
        const auto request = headless::ReadMode(options.sdmc);
        if (!request || !send(*request)) {
            std::println(stderr, "Expected a fresh SD directory with a readable amberlith/mode file");
            return false;
        }
    }
    for (const auto& setting : options.settings) {
        if (!send(setting)) {
            std::println(stderr, "Invalid or unsupported setting");
            return false;
        }
    }
    if (options.simulation == Simulation::Exit &&
        !send(DebugRequest{headless::kSimulation, headless::kFakeExit})) {
        return false;
    }
    return send(Boot{options.file, 0, {}});
}

int Run(const Options& options, Result& result) {
    Inbox inbox;
    const LxHost host{LX_API_VERSION, &inbox, Inbox::Receive};
    const std::chrono::milliseconds timeout{options.timeout_ms};
    const auto deadline = Clock::now() + timeout;
    auto client = options.local ? InProcess(host) : Launch(CurrentProgram(), host, std::min(timeout, 5000ms));
    if (!client) {
        std::println(stderr, "Could not start lichii-run");
        return client.error().reason == Reason::Hung ? 4 : 1;
    }
    auto send = [&](const ToEmulator& command) {
        const auto bytes = Encode(command);
        return bytes && (*client)->Send(*bytes) == LX_OK;
    };
    const auto method = options.exefs        ? headless::kSelectExeFs
                        : options.RunGuest() ? headless::kSelectGuest
                                             : headless::kIdentify;
    if (options.windowed && !send(SetSurface{LX_SURFACE_OWN_WINDOW, 1280, 720, 1, 0})) {
        std::println(stderr, "The worker refused a presentation window");
        return 1;
    }
    bool failed = !send(DebugRequest{headless::kRequest, method});
    bool booted = false;
    bool fatal_error = false;
    bool ended = false;
    std::vector<u8> report;
    while (!ended && !failed && Clock::now() < deadline) {
        std::unique_lock lock{inbox.mutex};
        inbox.ready.wait_until(lock, std::min(deadline, Clock::now() + 20ms),
                               [&] { return !inbox.events.empty(); });
        if (inbox.events.empty()) {
            if ((*client)->Poll()) {
                break;
            }
            continue;
        }
        auto event = std::move(inbox.events.front());
        inbox.events.pop_front();
        lock.unlock();
        if (!booted) {
            booted = Start(options, result, event, send);
            failed = !booted;
        } else if (const auto* request = std::get_if<AppletRequest>(&event)) {
            failed = !send(AppletAnswer{request->id, AppletCancelled{}});
            ++result.cancelled;
        } else if (!result.real && std::holds_alternative<FrameStats>(event)) {
            ++result.frames;
            if (result.frames == 1 && options.simulation == Simulation::Crash) {
                failed = !send(DebugRequest{headless::kSimulation, R"({"method":"fake.crash"})"});
            } else if (result.frames == 1 && options.simulation == Simulation::Hang) {
                failed = !send(DebugRequest{headless::kSimulation, R"({"method":"fake.hang"})"});
            } else if (result.frames == options.frames) {
                failed = !send(Stop{});
            }
        } else if (const auto* fatal = std::get_if<Fatal>(&event)) {
            std::println(stderr, "{}", fatal->message);
            if (options.windowed && !fatal->details.empty()) {
                std::println(stderr, "{}", fatal->details);
            }
            fatal_error = true;
        } else if (auto* reply = std::get_if<DebugReply>(&event)) {
            if (!result.real || options.sdmc.empty() || reply->id != headless::kCard || !report.empty()) {
                break;
            }
            if (reply->json == headless::kRelaunch) {
                ++result.relaunches;
                const std::string reason(reply->attachment.begin(), reply->attachment.end());
                std::println(stderr, "Amberlith: launch {} faulted ({}); resuming from the journal",
                             result.relaunches, reason);
            } else if (reply->json == headless::kReport && !reply->attachment.empty()) {
                report = std::move(reply->attachment);
            } else {
                break;
            }
        } else if (auto* snapshot = std::get_if<SessionSnapshot>(&event)) {
            result.snapshot = std::move(*snapshot);
        } else if (const auto* state = std::get_if<State>(&event)) {
            ended = state->state == SessionState::Ended;
        }
    }
    const bool expired = !ended && Clock::now() >= deadline;
    const auto exit = (*client)->Close();
    if (result.real) {
        result.frames = inbox.presented_frames;
    }
    result.child_code = exit.code;
    if (exit.reason == Reason::Hung || expired) {
        return 4;
    }
    if (exit.reason == Reason::Signal || exit.reason == Reason::Exited) {
        return 3;
    }
    if (exit.reason != Reason::Normal || !ended || fatal_error || !result.snapshot ||
        (options.frames && result.frames < *options.frames)) {
        return 1;
    }
    if (result.real && !options.sdmc.empty() && !headless::WriteReport(options.sdmc, report)) {
        std::println(stderr, "Missing guest report or could not publish it to the SD directory");
        return 1;
    }
    return 0;
}

} // namespace

int Main(std::span<char*> args) {
    if (!args.empty() && std::string_view{args.front()} == "--session") {
        return Serve(args.subspan(1));
    }
    if (args.size() == 1 && std::string_view{args.front()} == "--version") {
        std::println("lichii-run {}", kVersion);
        return 0;
    }
    if (args.size() == 1 && std::string_view{args.front()} == "--help") {
        std::println("{}", kUsage);
        return 0;
    }
    const auto options = Parse(args);
    if (!options) {
        std::println(stderr, "{}", kUsage);
        return 2;
    }
    if (!options->result.empty()) {
        std::error_code error;
        const std::filesystem::path input{std::u8string{options->file.begin(), options->file.end()}};
        if (std::filesystem::equivalent(input, options->result, error)) {
            std::println(stderr, "The result file cannot be the input file");
            return 2;
        }
        if (options->exefs) {
            if (!options->romfs.empty()) {
                const std::filesystem::path romfs{
                    std::u8string{options->romfs.begin(), options->romfs.end()}};
                const auto relative = std::filesystem::relative(options->result, romfs, error);
                if (error || relative == ".") {
                    std::println(stderr, "The result file cannot be the RomFS input");
                    return 2;
                }
                if (options->romfs_kind == headless::RomFsKind::Directory) {
                    auto dir = std::filesystem::canonical(
                        options->result.parent_path().empty() ? "." : options->result.parent_path(), error);
                    while (!error) {
                        if (std::filesystem::equivalent(dir, romfs, error)) {
                            std::println(stderr, "Keep the result file outside the RomFS directory");
                            return 2;
                        }
                        if (dir == dir.root_path()) {
                            break;
                        }
                        dir = dir.parent_path();
                    }
                    if (error) {
                        std::println(stderr, "Cannot verify the RomFS and result directories");
                        return 2;
                    }
                }
            }
            const auto relative = std::filesystem::relative(options->result, input, error);
            if (error || (!relative.empty() && *relative.begin() != "..") ||
                std::filesystem::symlink_status(options->result, error).type() !=
                    std::filesystem::file_type::not_found) {
                std::println(stderr, "Use a new result file outside the ExeFS directory");
                return 2;
            }
        }
        if (!options->sdmc.empty()) {
            const auto relative = std::filesystem::relative(options->result, options->sdmc, error);
            if ((!relative.empty() && *relative.begin() != "..") ||
                std::filesystem::equivalent(options->result, options->sdmc / "amberlith/mode", error) ||
                std::filesystem::equivalent(options->result,
                                            options->sdmc / "amberlith/runs/21c75b5/report.jsonl", error)) {
                std::println(stderr, "Keep the result file outside the SD directory");
                return 2;
            }
        }
    }
    Result result;
    int code = Run(*options, result);
    if (!options->result.empty()) {
        std::ofstream stream{options->result, options->exefs ? std::ios::noreplace : std::ios::out};
        stream << result.Json(code, options->exefs) << '\n';
        stream.close();
        if (!stream) {
            std::println(stderr, "Could not write the result file");
            code = 1;
        }
    }
    std::println("{}", result.Json(code, options->exefs));
    return code;
}

} // namespace lichii::session
