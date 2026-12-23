#include "session/transport/launcher.hpp"

#include <bit>
#include <latch>
#include <mutex>
#include <thread>

#include "session/transport/pipe.hpp"

namespace lichii::session {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

class Remote final : public Client {
public:
    Remote(LxHost host, std::chrono::milliseconds timeout) : host_{host}, timeout_{timeout} {}
    ~Remote() override { Close(); }

    std::optional<Exit> Start(const std::filesystem::path& program) {
        std::latch ready{1};
        monitor_ = std::jthread{[&] {
            child_ = Child::Spawn(program);
            last_event_ = Clock::now();
            ready.count_down();
            if (child_) {
                Monitor();
            }
        }};
        ready.wait();
        if (!child_) {
            return Exit{Reason::LaunchFailed};
        }
        const auto& channel = child_->channel;
        if (!channel.output.WriteWord(host_.api_version)) {
            return Exit{Reason::LaunchFailed};
        }
        const auto version = channel.input.ReadWord();
        if (!version) {
            const auto exit = Close();
            return exit.reason == Reason::Hung ? exit : Exit{Reason::LaunchFailed, exit.code};
        }
        if (*version != LX_API_VERSION || host_.api_version != *version) {
            return Exit{Reason::VersionMismatch};
        }
        events_ = std::jthread{[this] { Events(); }};
        return {};
    }

    LxStatus Send(std::span<const u8> message) override {
        const auto command = DecodeToEmulator(message);
        if (!command) {
            return command.error() == MessageError::WrongVersion ? LX_BAD_VERSION : LX_BAD_MESSAGE;
        }
        if (const auto* surface = std::get_if<SetSurface>(&*command);
            surface && (surface->kind == LX_SURFACE_ANDROID || surface->kind == LX_SURFACE_METAL_LAYER)) {
            return LX_REFUSED;
        }
        std::lock_guard sending{send_};
        {
            std::lock_guard lock{mutex_};
            if (closing_ || exit_) {
                return LX_REFUSED;
            }
            request_ = Clock::now();
        }
        const auto& channel = child_->channel;
        const auto word = channel.output.Write(message) ? channel.input.ReadWord() : std::nullopt;
        std::lock_guard lock{mutex_};
        request_.reset();
        if (!word) {
            return LX_REFUSED;
        }
        const auto status = std::bit_cast<LxStatus>(*word);
        if (status < LX_REFUSED || status > LX_OK) {
            failure_ = Reason::ProtocolError;
            return LX_BAD_MESSAGE;
        }
        return status;
    }

    std::optional<Exit> Poll() const override {
        std::lock_guard lock{mutex_};
        return exit_;
    }

    Exit Close() override {
        if (!child_) {
            return {Reason::LaunchFailed};
        }
        std::call_once(close_, [&] {
            {
                std::lock_guard sending{send_};
                {
                    std::lock_guard lock{mutex_};
                    closing_ = true;
                    request_ = Clock::now();
                }
                child_->channel.output.WriteWord(0);
            }
            monitor_.join();
            if (events_.joinable()) {
                events_.join();
            }
        });
        return *exit_;
    }

    u32 Pid() const override { return child_->pid; }

private:
    void Events() {
        for (;;) {
            const auto bytes = child_->channel.events.Receive();
            if (!bytes) {
                if (bytes.error().reason != Reason::Exited) {
                    std::lock_guard lock{mutex_};
                    failure_ = bytes.error().reason;
                }
                return;
            }
            if (!bytes->empty()) {
                if (!DecodeToFrontend(*bytes)) {
                    std::lock_guard lock{mutex_};
                    failure_ = Reason::ProtocolError;
                    return;
                }
                {
                    std::lock_guard lock{mutex_};
                    in_callback_ = true;
                }
                host_.on_event(host_.user, bytes->data(), bytes->size());
            }
            std::lock_guard lock{mutex_};
            in_callback_ = false;
            last_event_ = Clock::now();
        }
    }

    void Monitor() {
        bool killed = false;
        for (;;) {
            auto exit = child_->Wait(20ms);
            std::lock_guard lock{mutex_};
            if (exit) {
                if (failure_) {
                    exit->reason = *failure_;
                } else if (!closing_ && exit->reason == Reason::Normal) {
                    exit->reason = Reason::Exited;
                }
                exit_ = exit;
                return;
            }
            const auto now = Clock::now();
            if (!failure_ && ((!in_callback_ && now - last_event_ >= timeout_) ||
                              (request_ && now - *request_ >= timeout_))) {
                failure_ = Reason::Hung;
            }
            if (failure_ && !killed) {
                child_->Kill();
                killed = true;
            }
        }
    }

    LxHost host_;
    std::chrono::milliseconds timeout_;
    std::unique_ptr<Child> child_;
    std::once_flag close_;
    std::mutex send_;
    mutable std::mutex mutex_;
    Clock::time_point last_event_;
    std::optional<Clock::time_point> request_;
    std::optional<Reason> failure_;
    std::optional<Exit> exit_;
    bool closing_ = false;
    bool in_callback_ = false;
    std::jthread monitor_;
    std::jthread events_;
};

} // namespace

LaunchResult Launch(const std::filesystem::path& program, LxHost host, std::chrono::milliseconds timeout) {
    if (program.empty() || !host.on_event || timeout <= 0ms) {
        return std::unexpected{Exit{Reason::LaunchFailed}};
    }
    auto client = std::make_unique<Remote>(host, timeout);
    if (const auto error = client->Start(program)) {
        return std::unexpected{*error};
    }
    return client;
}

} // namespace lichii::session
