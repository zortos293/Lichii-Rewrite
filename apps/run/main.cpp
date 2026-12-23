#include <charconv>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <mutex>
#include <print>

#include "base/version.hpp"
#include "session/message.hpp"
#include "session/transport/launcher.hpp"

namespace lichii::session {

int Serve(std::span<char*> arguments);

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kUsage =
    "usage: lichii-run [--in-process] [--set KEY=VALUE]... [--frames N] [--timeout-ms N]\n"
    "                  [--result FILE] [--fake-crash | --fake-hang] FILE\n"
    "       lichii-run --version\n"
    "Runs the fake core only. Defaults: 1 frame, 10000 ms. Results are JSON.\n"
    "Exit codes: 0 completed, 1 failed, 2 bad arguments, 3 crashed, 4 timed out.";

struct Options {
    std::string file;
    std::filesystem::path result;
    std::vector<SetSetting> settings;
    u32 frames = 1;
    u32 timeout_ms = 10000;
    bool local = false;
    std::string fault;
};

bool Positive(std::string_view s, u32& value) {
    const auto [next, error] = std::from_chars(s.data(), s.data() + s.size(), value);
    return error == std::errc{} && next == s.data() + s.size() && value > 0;
}

std::optional<Options> Parse(std::span<char*> args) {
    Options options;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg{args[i]};
        if (arg == "--in-process") {
            options.local = true;
        } else if ((arg == "--fake-crash" || arg == "--fake-hang") && options.fault.empty()) {
            options.fault =
                arg == "--fake-crash" ? R"({"method":"fake.crash"})" : R"({"method":"fake.hang"})";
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
            } else if (arg == "--result" && !value.empty()) {
                options.result = std::u8string{value.begin(), value.end()};
            } else if (arg == "--frames" && Positive(value, options.frames)) {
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
    if (options.file.empty()) {
        return {};
    }
    return options;
}

struct Inbox {
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<ToFrontend> events;

    static void Receive(void* user, const u8* message, size_t size) {
        auto& self = *static_cast<Inbox*>(user);
        std::lock_guard lock{self.mutex};
        self.events.push_back(DecodeToFrontend({message, size}).value());
        self.ready.notify_one();
    }
};

struct Result {
    u32 frames = 0;
    u32 cancelled = 0;
    std::optional<SessionSnapshot> snapshot;
    u32 child_code = 0;

    std::string Json(int code) const {
        return std::format(
            R"({{"core":"fake","exit_code":{},"child_code":{},"frames":{},"cancelled_applets":{},"settings":{},"played_ms":{}}})",
            code, child_code, frames, cancelled, snapshot ? snapshot->settings.size() : 0,
            snapshot ? snapshot->played_ms : 0);
    }
};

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
    for (const auto& setting : options.settings) {
        if (!send(setting)) {
            return 1;
        }
    }
    if (!send(Boot{options.file, 0, {}})) {
        return 1;
    }
    bool failed = false;
    bool fatal_error = false;
    bool ended = false;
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
        if (const auto* request = std::get_if<AppletRequest>(&event)) {
            failed = !send(AppletAnswer{request->id, AppletCancelled{}});
            ++result.cancelled;
        } else if (std::holds_alternative<FrameStats>(event)) {
            ++result.frames;
            if (result.frames == 1 && !options.fault.empty()) {
                failed = !send(DebugRequest{1, options.fault});
            } else if (result.frames == options.frames) {
                failed = !send(Stop{});
            }
        } else if (const auto* fatal = std::get_if<Fatal>(&event)) {
            std::println(stderr, "{}", fatal->message);
            fatal_error = true;
        } else if (auto* snapshot = std::get_if<SessionSnapshot>(&event)) {
            result.snapshot = std::move(*snapshot);
        } else if (const auto* state = std::get_if<State>(&event)) {
            ended = state->state == SessionState::Ended;
        }
    }
    const bool expired = !ended && Clock::now() >= deadline;
    const auto exit = (*client)->Close();
    result.child_code = exit.code;
    if (exit.reason == Reason::Hung || expired) {
        return 4;
    }
    if (exit.reason == Reason::Signal || exit.reason == Reason::Exited) {
        return 3;
    }
    return exit.reason == Reason::Normal && ended && !fatal_error && result.snapshot &&
                   result.frames >= options.frames
               ? 0
               : 1;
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
    }
    Result result;
    int code = Run(*options, result);
    if (!options->result.empty()) {
        std::ofstream stream{options->result};
        stream << result.Json(code) << '\n';
        stream.close();
        if (!stream) {
            std::println(stderr, "Could not write the result file");
            code = 1;
        }
    }
    std::println("{}", result.Json(code));
    return code;
}

} // namespace lichii::session
