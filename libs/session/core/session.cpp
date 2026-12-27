#include "session/core/session.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

#include "os/service/fs/register.hpp"
#include "session/core/audio.hpp"
#include "session/core/card.hpp"
#include "session/core/fake.hpp"
#include "session/core/guest.hpp"
#include "session/core/input.hpp"
#include "session/core/romfs.hpp"
#include "session/desktop.hpp"
#include "settings/store.hpp"

namespace lichii::session {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct ConfiguredBoot {
    settings::Store overrides;
    GuestOptions options;
    std::optional<headless::RomFsInput> romfs;
    std::optional<Audio> desktop_audio;

    bool Supports(std::string_view key) const {
        return desktop_audio ? homebrew::Supports(key) : key == "core.memory";
    }

    void Prepare(bool verify) {
        const auto values = overrides.Values();
        constexpr std::array<u32, settings::kMemoryNames.size()> sizes{4, 4, 6, 8, 10, 12};
        options.memory_gb = sizes[std::to_underlying(values.Get<settings::Core>().memory)];
        if (verify) {
            options.input = GuestInput::Amberlith;
        }
        if (desktop_audio) {
            desktop_audio->Set(values.Get<settings::Audio>());
            desktop_audio->Initialize();
        }
    }

    void Record(SessionSnapshot& snapshot) const {
        for (const auto& entry : settings::Descriptions()) {
            if (!Supports(entry.key)) {
                continue;
            }
            const auto resolved = overrides.Inspect(entry.key);
            if (resolved->value != entry.initial) {
                snapshot.settings.push_back({std::string(entry.key), settings::ToToml(resolved->value)});
            }
        }
    }
};

class Session {
public:
    explicit Session(LxHost host) : host_{host}, pulse_{}, worker_{[this] { Run(); }} {}
    Session(LxHost host, Pulse pulse) : host_{host}, pulse_{pulse} {}

    ~Session() { Close(); }

    void Close() {
        std::lock_guard lock{mutex_};
        closing_ = true;
        StopGame();
        changed_.notify_one();
    }

    LxStatus Send(ToEmulator message) {
        std::lock_guard lock{mutex_};
        if (closing_ || state_ == SessionState::Ended || state_ == SessionState::Stopping ||
            fault_ != Fault::None) {
            return LX_REFUSED;
        }
        const bool accepted = std::visit([&](auto& command) { return Apply(command); }, message);
        changed_.notify_one();
        return accepted ? LX_OK : LX_REFUSED;
    }

private:
    enum class Fault { None, Crash, Hang };

    void Transition(SessionState next) {
        state_ = next;
        events_.emplace_back(State{state_});
    }

    bool Apply(Boot& boot) {
        if (state_ != SessionState::Idle) {
            return false;
        }
        boot_ = std::move(boot);
        Transition(SessionState::Loading);
        events_.emplace_back(Progress{ProgressStage::Loading, 0, 1});
        return true;
    }

    bool Apply(Pause) {
        if (guest_ || state_ != SessionState::Running) {
            return false;
        }
        Transition(SessionState::Paused);
        return true;
    }

    bool Apply(Resume) {
        if (state_ != SessionState::Paused) {
            return false;
        }
        Transition(SessionState::Running);
        return true;
    }

    bool Apply(Stop) { return StopGame(); }

    bool StopGame() {
        if (state_ == SessionState::Idle || state_ == SessionState::Stopping ||
            state_ == SessionState::Ended) {
            return false;
        }
        Transition(SessionState::Stopping);
        return true;
    }

    bool Apply(const SetSetting& setting) {
        if (configured_) {
            return state_ == SessionState::Idle && configured_->Supports(setting.key) &&
                   setting.value.size() <= 4096 &&
                   configured_->overrides.Set(settings::Source::CommandLine, setting.key, setting.value);
        }
        return !guest_ && state_ != SessionState::Loading && fake_.Set(setting);
    }

    bool Apply(const SetSurface& surface) {
        if (guest_ ||
            (pulse_ && (surface.kind == LX_SURFACE_ANDROID || surface.kind == LX_SURFACE_METAL_LAYER))) {
            return false;
        }
        surface_ = {surface.kind, surface.width, surface.height, surface.scale, surface.handle};
        return true;
    }

    bool Apply(const AppletAnswer& answer) {
        if (!awaiting_user_ || answer.id != kRequest ||
            (!std::holds_alternative<AppletCancelled>(answer.answer) &&
             !std::holds_alternative<UserAnswer>(answer.answer))) {
            return false;
        }
        awaiting_user_ = false;
        return true;
    }

    bool Apply(KeyInput) { return false; }
    bool Apply(TouchInput) { return false; }

    bool Apply(const DebugRequest& request) {
        if ((request.json == headless::kSelectGuest || request.json == headless::kSelectExeFs) &&
            surface_.kind != LX_SURFACE_NONE && surface_.kind != LX_SURFACE_OWN_WINDOW) {
            return false;
        }
        const bool desktop_exefs = request.json == homebrew::kDesktopExeFs;
        if ((request.json == homebrew::kDesktop || (desktop_exefs && !card_)) &&
            state_ == SessionState::Idle && pulse_ && !guest_ && !fake_exit_) {
            configured_.emplace().options.input = desktop_exefs ? GuestInput::ExeFs : GuestInput::Nro;
            configured_->desktop_audio.emplace();
            guest_.emplace(surface_);
            events_.emplace_back(DebugReply{request.id, headless::kReal, {}});
        } else if (request.json == headless::kSelectExeFs && state_ == SessionState::Idle && !guest_ &&
                   !fake_exit_ && !card_) {
            configured_.emplace().options.input = GuestInput::ExeFs;
            guest_.emplace(surface_, WindowPolicy::RequireIfRequested);
            cli_request_ = request.id;
            events_.emplace_back(DebugReply{request.id, headless::kReal, {}});
        } else if (state_ == SessionState::Idle &&
                   (request.json == headless::kIdentify || request.json == headless::kSelectGuest)) {
            if (request.json == headless::kSelectGuest && !guest_ && !fake_exit_) {
                guest_.emplace(surface_, WindowPolicy::RequireIfRequested);
                cli_request_ = request.id;
            }
            events_.emplace_back(DebugReply{request.id, guest_ ? headless::kReal : fake_.kIdentity, {}});
        } else if (request.id == homebrew::kRomFs && state_ == SessionState::Idle && configured_ &&
                   configured_->options.input == GuestInput::ExeFs && !configured_->romfs) {
            auto input = headless::RomFsPath(request.json);
            if (!input || (configured_->desktop_audio && input->kind == headless::RomFsKind::Directory)) {
                return false;
            }
            configured_->romfs = std::move(input);
            return true;
        } else if (request.id == headless::kCard && request.json.starts_with(headless::kModePrefix) &&
                   state_ == SessionState::Idle && !card_ &&
                   (!configured_ || configured_->options.input == GuestInput::Nro)) {
            card_ = headless::Card::Prepare(request.json);
            return card_ != nullptr;
        } else if (guest_) {
            return false;
        } else if (request.json == headless::kFakeExit && state_ == SessionState::Idle) {
            fake_exit_ = true;
        } else if (request.json == R"({"method":"fake.crash"})") {
            fault_ = Fault::Crash;
        } else if (request.json == R"({"method":"fake.hang"})") {
            fault_ = Fault::Hang;
        } else {
            return false;
        }
        return true;
    }

    std::optional<Fatal> Load(const std::optional<Boot>& boot) {
        if (!guest_) {
            return fake_.Load(*boot);
        }
        auto services = std::make_shared<os::service::ServiceRegistry>();
        os::service::InstallFamilies(*services);
        if (configured_ && boot) {
            configured_->Prepare(card_ != nullptr);
        }
        auto options = configured_ ? configured_->options : GuestOptions{};
        if (card_) {
            options.sd = card_->sd;
        }
        if (configured_ && configured_->romfs) {
            options.mount_romfs = [this, services]() -> std::optional<Fatal> {
                auto image = headless::MountRomFs(*configured_->romfs, [this, next = Clock::now()]() mutable {
                    if (Clock::now() < next) {
                        return true;
                    }
                    next = Clock::now() + 100ms;
                    if (pulse_) {
                        pulse_(host_.user);
                    }
                    std::lock_guard lock{mutex_};
                    return state_ == SessionState::Loading;
                });
                if (!image) {
                    return image.error();
                }
                os::service::fs::Register(*services, {.romfs = std::move(*image)});
                return {};
            };
        }
        if (configured_ && configured_->desktop_audio) {
            configured_->desktop_audio->Start(*services);
            if (!card_) {
                controllers_.emplace(*services);
            }
        }
        if (!boot) {
            return guest_->Restart(std::move(services));
        }
        return guest_->Start(*boot, std::move(services), std::move(options));
    }

public:
    void Run() noexcept {
        auto pulse = Clock::now() + 100ms;
        auto frame = Clock::now();
        bool completed = false;
        std::unique_lock lock{mutex_};
        for (;;) {
            if (fault_ == Fault::Crash) {
                std::_Exit(86);
            }
            if (fault_ == Fault::Hang) {
                changed_.wait(lock, [&] { return closing_; });
                return;
            }
            if (pulse_ && Clock::now() >= pulse) {
                lock.unlock();
                pulse_(host_.user);
                lock.lock();
                pulse = Clock::now() + 100ms;
            } else if (!events_.empty()) {
                auto event = std::move(events_.front());
                events_.pop_front();
                lock.unlock();
                const auto bytes = Encode(event).value();
                host_.on_event(host_.user, bytes.data(), bytes.size());
                lock.lock();
            } else if (state_ == SessionState::Loading) {
                const auto boot = std::exchange(boot_, {});
                lock.unlock();
                auto error = Load(boot);
                lock.lock();
                if (state_ != SessionState::Stopping) {
                    if (error) {
                        events_.emplace_back(std::move(*error));
                        StopGame();
                    } else {
                        events_.emplace_back(Progress{ProgressStage::Loading, 1, 1});
                        if (configured_ && configured_->desktop_audio) {
                            events_.emplace_back(guest_->Snapshot());
                        }
                        Transition(SessionState::Running);
                        awaiting_user_ = !guest_ && boot->user == UserId{};
                        if (awaiting_user_) {
                            events_.emplace_back(AppletRequest{kRequest, UserRequest{}});
                        }
                    }
                }
            } else if (state_ == SessionState::Stopping) {
                if (guest_) {
                    lock.unlock();
                    if (!completed) {
                        guest_->Stop();
                        guest_->Join();
                    }
                    controllers_.reset();
                    lock.lock();
                    if (cli_request_ && guest_->PresentedFrames()) {
                        const auto count =
                            std::bit_cast<std::array<u8, sizeof(u64)>>(guest_->PresentedFrames());
                        events_.emplace_back(
                            DebugReply{*cli_request_, headless::kPresented, {count.begin(), count.end()}});
                    }
                }
                if (configured_ && configured_->desktop_audio) {
                    configured_->desktop_audio->Stop();
                }
                if (completed && card_ && !closing_) {
                    if (auto report = card_->Report(guest_->IsAmberlith())) {
                        events_.emplace_back(std::move(*report));
                    }
                }
                auto snapshot = guest_ ? guest_->Snapshot() : fake_.Snapshot();
                if (configured_) {
                    configured_->Record(snapshot);
                }
                events_.emplace_back(std::move(snapshot));
                Transition(SessionState::Ended);
            } else if (closing_) {
                return;
            } else if (guest_ && state_ == SessionState::Running) {
                lock.unlock();
                if (controllers_) {
                    controllers_->Tick();
                }
                const bool exited = guest_->WaitUntil(Clock::now() + (controllers_ ? 4ms : 20ms));
                auto error = exited ? guest_->Join() : std::nullopt;
                lock.lock();
                if (!exited || state_ != SessionState::Running) {
                    continue;
                }
                if (error && error->kind == FatalKind::GuestCrash && card_ && guest_->IsAmberlith() &&
                    card_->Resume()) {
                    const auto reason = error->message + ": " + error->details;
                    events_.emplace_back(
                        DebugReply{headless::kCard, headless::kRelaunch, {reason.begin(), reason.end()}});
                    Transition(SessionState::Loading);
                    continue;
                }
                completed = !error;
                if (error) {
                    events_.emplace_back(std::move(*error));
                }
                StopGame();
            } else {
                const bool playing = state_ == SessionState::Running && !awaiting_user_;
                if (playing && fake_exit_) {
                    StopGame();
                } else if (playing && Clock::now() >= frame) {
                    events_.emplace_back(fake_.Frame());
                    frame = Clock::now() + 16667us;
                } else {
                    auto deadline = pulse_ ? pulse : Clock::time_point::max();
                    if (playing) {
                        deadline = std::min(deadline, frame);
                    }
                    if (deadline == Clock::time_point::max()) {
                        changed_.wait(lock);
                    } else {
                        changed_.wait_until(lock, deadline);
                    }
                }
            }
        }
    }

private:
    static constexpr u32 kRequest = 1;
    LxHost host_;
    Pulse pulse_;
    Fake fake_;
    std::optional<ConfiguredBoot> configured_;
    std::optional<Controllers> controllers_;
    std::optional<Guest> guest_;
    std::optional<u32> cli_request_;
    std::unique_ptr<headless::Card> card_;
    std::mutex mutex_;
    std::condition_variable changed_;
    SessionState state_ = SessionState::Idle;
    std::optional<Boot> boot_;
    LxSurface surface_{};
    bool awaiting_user_ = false;
    bool fake_exit_ = false;
    bool closing_ = false;
    Fault fault_ = Fault::None;
    std::deque<ToFrontend> events_;
    std::jthread worker_;
};

} // namespace
} // namespace lichii::session

struct LxSession {
    lichii::session::Session session;
};

void lichii::session::RunWorker(LxHost host, Pulse pulse, const std::function<void(LxSession*)>& receive) {
    LxSession worker{{host, pulse}};
    std::jthread reader{[&] {
        receive(&worker);
        worker.session.Close();
    }};
    worker.session.Run();
}

uint32_t lx_api_version() {
    return LX_API_VERSION;
}

LxStatus lx_session_create(const LxHost* host, LxSession** out) {
    if (!out) {
        return LX_BAD_MESSAGE;
    }
    *out = nullptr;
    if (!host || !host->on_event) {
        return LX_BAD_MESSAGE;
    }
    if (host->api_version != LX_API_VERSION) {
        return LX_BAD_VERSION;
    }
    try {
        *out = new LxSession{lichii::session::Session{*host}};
        return LX_OK;
    } catch (...) {
        return LX_REFUSED;
    }
}

LxStatus lx_session_send(LxSession* session, const uint8_t* message, size_t size) {
    using namespace lichii::session;
    if (!session || !message) {
        return LX_BAD_MESSAGE;
    }
    try {
        auto decoded = DecodeToEmulator({message, size});
        if (!decoded) {
            return decoded.error() == MessageError::WrongVersion ? LX_BAD_VERSION : LX_BAD_MESSAGE;
        }
        return session->session.Send(std::move(*decoded));
    } catch (...) {
        return LX_REFUSED;
    }
}

LxStatus lx_session_set_surface(LxSession* session, const LxSurface* surface) {
    if (!session || !surface) {
        return LX_BAD_MESSAGE;
    }
    using namespace lichii::session;
    const SetSurface command{surface->kind, surface->width, surface->height, surface->scale, surface->handle};
    if (!command.IsValid() || !std::isfinite(surface->scale)) {
        return LX_BAD_MESSAGE;
    }
    return session->session.Send(command);
}

void lx_session_destroy(LxSession* session) {
    delete session;
}
