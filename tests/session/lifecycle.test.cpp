#include <atomic>
#include <bit>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "session/desktop.hpp"
#include "session/transport/pipe.hpp"

namespace lichii {

bool Kill(u32 pid);
bool WatchChildren();
bool Reaped(u32 pid);

} // namespace lichii

using namespace std::chrono_literals;
using namespace lichii;
using namespace lichii::session;

namespace {

#include "programs.inc"

struct Frontend {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<ToFrontend> events;
    LxStatus answer = LX_REFUSED;
    bool cancel = true;
    std::unique_ptr<Client> client;

    static void Event(void* user, const u8* message, size_t size) {
        auto& self = *static_cast<Frontend*>(user);
        auto event = DecodeToFrontend({message, size}).value();
        std::lock_guard lock{self.mutex};
        if (const auto* applet = std::get_if<AppletRequest>(&event); applet && self.cancel) {
            self.answer = self.Send(AppletAnswer{applet->id, AppletCancelled{}});
        }
        self.events.push_back(std::move(event));
        self.changed.notify_one();
    }

    LxHost Host() { return {LX_API_VERSION, this, Event}; }

    void Start(bool local, std::chrono::milliseconds timeout = 5s) {
        auto result = local ? InProcess(Host()) : Launch(kRunner, Host(), timeout);
        REQUIRE(result);
        client = std::move(*result);
    }

    LxStatus Send(const ToEmulator& message) { return client->Send(Encode(message).value()); }

    template <class T>
    bool WaitFor(size_t count = 1, std::chrono::milliseconds timeout = 3s) {
        std::unique_lock lock{mutex};
        return changed.wait_for(lock, timeout, [&] {
            size_t seen = 0;
            for (const auto& event : events) {
                seen += std::holds_alternative<T>(event);
            }
            return seen >= count;
        });
    }

    std::optional<Exit> WaitForExit() const {
        for (int i = 0; i < 300; ++i) {
            if (auto exit = client->Poll()) {
                return exit;
            }
            std::this_thread::sleep_for(10ms);
        }
        return {};
    }
};

const Boot kBoot{"fake input.bin", 7, {}};

} // namespace

TEST_CASE("desktop ExeFS and card verification are mutually exclusive") {
    const DebugRequest exefs{homebrew::kSelect, homebrew::kDesktopExeFs};
    const DebugRequest card{homebrew::kCard, R"({"method":"session.sd","mode_hex":"61"})"};
    const DebugRequest mount{homebrew::kRomFs, R"({"method":"session.romfs","path_hex":"61"})"};
    Frontend frontend;
    frontend.Start(false);
    CHECK(frontend.Send(mount) == LX_REFUSED);
    SECTION("ExeFS accepts desktop settings and one explicit mount") {
        REQUIRE(frontend.Send(exefs) == LX_OK);
        REQUIRE(frontend.WaitFor<DebugReply>());
        CHECK(frontend.Send(exefs) == LX_REFUSED);
        CHECK(frontend.Send(card) == LX_REFUSED);
        CHECK(frontend.Send(SetSetting{"audio.volume", "75"}) == LX_OK);
        CHECK(frontend.Send(mount) == LX_OK);
        CHECK(frontend.Send(mount) == LX_REFUSED);
    }
    SECTION("a prepared card excludes ExeFS") {
        REQUIRE(frontend.Send(card) == LX_OK);
        CHECK(frontend.Send(exefs) == LX_REFUSED);
    }
    SECTION("desktop NRO accepts a card, not RomFS") {
        REQUIRE(frontend.Send(DebugRequest{homebrew::kSelect, homebrew::kDesktop}) == LX_OK);
        CHECK(frontend.Send(mount) == LX_REFUSED);
        CHECK(frontend.Send(card) == LX_OK);
    }
    CHECK(frontend.client->Close() == Exit{Reason::Normal});
}

TEST_CASE("one session: load, cancel from the callback, pause, resume, stop and snapshot") {
    const bool local = GENERATE(true, false);
    CAPTURE(local);
    Frontend frontend;
    frontend.Start(local);
    REQUIRE(frontend.Send(Pause{}) == LX_REFUSED);
    REQUIRE(frontend.Send(SetSetting{"audio.volume", "100"}) == LX_OK);
    REQUIRE(frontend.Send(SetSetting{"audio.volume", "80"}) == LX_OK);
    REQUIRE(frontend.Send(kBoot) == LX_OK);
    REQUIRE(frontend.Send(kBoot) == LX_REFUSED);
    REQUIRE(frontend.WaitFor<FrameStats>(2));
    CHECK(frontend.answer == LX_OK);
    REQUIRE(frontend.Send(Pause{}) == LX_OK);
    REQUIRE(frontend.WaitFor<State>(3));
    REQUIRE(frontend.Send(Pause{}) == LX_REFUSED);
    size_t paused;
    {
        std::lock_guard lock{frontend.mutex};
        paused = frontend.events.size();
        CHECK(std::get<State>(frontend.events.back()).state == SessionState::Paused);
    }
    std::this_thread::sleep_for(150ms);
    {
        std::lock_guard lock{frontend.mutex};
        CHECK(frontend.events.size() == paused);
    }
    REQUIRE(frontend.Send(Resume{}) == LX_OK);
    REQUIRE(frontend.WaitFor<FrameStats>(3));
    REQUIRE(frontend.Send(Stop{}) == LX_OK);
    REQUIRE(frontend.WaitFor<State>(6));
    CHECK(frontend.Send(Resume{}) == LX_REFUSED);
    CHECK(frontend.client->Close() == Exit{Reason::Normal});
    CHECK(frontend.client->Close() == Exit{Reason::Normal});
    const auto& events = frontend.events;
    CHECK(std::get<State>(events[0]).state == SessionState::Loading);
    CHECK(std::get<Progress>(events[1]).done == 0);
    CHECK(std::get<Progress>(events[2]).done == 1);
    CHECK(std::get<State>(events[3]).state == SessionState::Running);
    CHECK(std::get<State>(events[paused]).state == SessionState::Running);
    CHECK(std::get<State>(events[events.size() - 3]).state == SessionState::Stopping);
    const auto& snapshot = std::get<SessionSnapshot>(events[events.size() - 2]);
    CHECK(snapshot.title_id == kBoot.title_id);
    CHECK(snapshot.settings == std::vector<NamedValue>{{"audio.volume", "80"}});
    CHECK(std::get<State>(events.back()).state == SessionState::Ended);
}

TEST_CASE("closing with an unanswered applet still delivers the last two events") {
    Frontend frontend;
    frontend.cancel = false;
    frontend.Start(GENERATE(true, false));
    REQUIRE(frontend.Send(kBoot) == LX_OK);
    REQUIRE(frontend.WaitFor<AppletRequest>());
    CHECK(frontend.Send(AppletAnswer{42, AppletCancelled{}}) == LX_REFUSED);
    CHECK(frontend.Send(AppletAnswer{1, ErrorAnswer{}}) == LX_REFUSED);
    CHECK_FALSE(frontend.WaitFor<FrameStats>(1, 50ms));
    REQUIRE(frontend.client->Close() == Exit{Reason::Normal});
    const auto& events = frontend.events;
    REQUIRE(events.size() >= 2);
    CHECK(std::holds_alternative<SessionSnapshot>(events[events.size() - 2]));
    CHECK(std::get<State>(events.back()).state == SessionState::Ended);
}

TEST_CASE("failed load is fatal and still ends with the snapshot") {
    Frontend frontend;
    frontend.Start(GENERATE(true, false));
    REQUIRE(frontend.Send(Boot{"no-such-file", 0, {}}) == LX_OK);
    REQUIRE(frontend.WaitFor<State>(3));
    REQUIRE(frontend.client->Close() == Exit{Reason::Normal});
    CHECK(std::get<Fatal>(frontend.events[2]).kind == FatalKind::CannotLoad);
    CHECK(std::holds_alternative<SessionSnapshot>(frontend.events[4]));
    CHECK(std::get<State>(frontend.events[5]).state == SessionState::Ended);
}

TEST_CASE("both clients reject incompatible versions and invalid frames") {
    const bool local = GENERATE(true, false);
    Frontend frontend;
    auto wrong = frontend.Host();
    ++wrong.api_version;
    auto mismatch = local ? InProcess(wrong) : Launch(kRunner, wrong);
    REQUIRE_FALSE(mismatch);
    CHECK(mismatch.error().reason == Reason::VersionMismatch);
    frontend.Start(local);
    auto bytes = Encode(ToEmulator{Pause{}}).value();
    ++bytes[4];
    CHECK(frontend.client->Send(bytes) == LX_BAD_VERSION);
    --bytes[4];
    bytes[3] = 4;
    CHECK(frontend.client->Send(bytes) == LX_BAD_MESSAGE);
    bytes[3] = 0;
    bytes[6] = LX_MESSAGE_BOOT;
    CHECK(frontend.client->Send(bytes) == LX_BAD_MESSAGE);
    CHECK(frontend.Send(SetSurface{LX_SURFACE_ANDROID, 1, 1, 1, 1}) == (local ? LX_OK : LX_REFUSED));
    CHECK(frontend.Send(SetSetting{"test.large", std::string(256 * 1024, 'a')}) == LX_OK);
    CHECK(frontend.Send(kBoot) == LX_OK);
    REQUIRE(frontend.WaitFor<FrameStats>());
    CHECK(frontend.client->Close() == Exit{Reason::Normal});
    REQUIRE(frontend.WaitFor<SessionSnapshot>());
}

TEST_CASE("the server checks the stream header before reading or allocating the body") {
    const bool version = GENERATE(true, false);
    auto child = Child::Spawn(kRunner);
    REQUIRE(child);
    REQUIRE(child->channel.output.WriteWord(LX_API_VERSION));
    REQUIRE(child->channel.input.ReadWord() == LX_API_VERSION);
    const LxMessageHeader malformed{8, LX_API_VERSION, LX_MESSAGE_BOOT};
    REQUIRE(child->channel.output.Write(std::bit_cast<std::array<u8, 8>>(malformed)));
    REQUIRE(child->channel.input.ReadWord() == static_cast<u32>(LX_BAD_MESSAGE));
    const LxMessageHeader header{static_cast<u32>(LX_MAX_MESSAGE_SIZE) + !version,
                                 static_cast<u16>(LX_API_VERSION + version), LX_MESSAGE_BOOT};
    REQUIRE(child->channel.output.Write(std::bit_cast<std::array<u8, 8>>(header)));
    const auto result = child->Wait(3s);
    REQUIRE(result);
    CHECK(result->reason == Reason::Exited);
}

TEST_CASE("concurrent sends receive their own status") {
    Frontend frontend;
    frontend.Start(GENERATE(true, false));
    std::atomic<int> failures{};
    {
        std::jthread accepted{[&] {
            for (int i = 0; i < 50; ++i) {
                if (frontend.Send(SetSetting{"audio.volume", std::to_string(i)}) != LX_OK) {
                    ++failures;
                }
            }
        }};
        for (int i = 0; i < 50; ++i) {
            if (frontend.Send(Resume{}) != LX_REFUSED) {
                ++failures;
            }
        }
    }
    CHECK(failures.load() == 0);
}

TEST_CASE("a missing runner fails before the frontend can send commands") {
    Frontend frontend;
    const auto result = Launch("./nonexistent-lichii-run", frontend.Host());
    REQUIRE_FALSE(result);
    CHECK(result.error().reason == Reason::LaunchFailed);
}

TEST_CASE("a dead or unresponsive emulator is reaped and the reason survives close") {
    const int fault = GENERATE(0, 1, 2);
    CAPTURE(fault);
    Frontend frontend;
    frontend.Start(false, 1200ms);
    REQUIRE(frontend.Send(kBoot) == LX_OK);
    REQUIRE(frontend.WaitFor<FrameStats>());
    if (fault == 0) {
        REQUIRE(Kill(frontend.client->Pid()));
    } else {
        frontend.Send(
            DebugRequest{1, fault == 1 ? R"({"method":"fake.crash"})" : R"({"method":"fake.hang"})"});
    }
    const auto exit = frontend.WaitForExit();
    REQUIRE(exit);
    CHECK(frontend.client->Close() == *exit);
    if (fault == 0) {
        CHECK((exit->reason == Reason::Signal || exit->reason == Reason::Exited));
        CHECK(exit->code != 0);
    } else if (fault == 1) {
        CHECK(*exit == Exit{Reason::Exited, 86});
    } else {
        CHECK(exit->reason == Reason::Hung);
    }
}

TEST_CASE("killing the frontend takes its hung emulator with it") {
    REQUIRE(WatchChildren());
    auto frontend = Child::Spawn(kFrontend);
    REQUIRE(frontend);
    REQUIRE(frontend->channel.output.WriteWord(0));
    const auto emulator = frontend->channel.input.ReadWord();
    REQUIRE(emulator);
    REQUIRE(*emulator != 0);
    frontend->Kill();
    REQUIRE(frontend->Wait(2s));
    CHECK(Reaped(*emulator));
}

TEST_CASE(
    "a frontend worker can launch, set an independent window and close without sending local pointers") {
    auto task = std::async(std::launch::async, [] {
        Frontend frontend;
        auto client = Launch(kFrontend, frontend.Host());
        if (!client) {
            return false;
        }
        frontend.client = std::move(*client);
        return frontend.Send(SetSurface{LX_SURFACE_ANDROID, 800, 600, 1, 123}) == LX_REFUSED &&
               frontend.Send(SetSurface{LX_SURFACE_METAL_LAYER, 800, 600, 1, 456}) == LX_REFUSED &&
               frontend.Send(SetSurface{LX_SURFACE_OWN_WINDOW, 800, 600, 1, 0}) == LX_OK &&
               frontend.client->Close() == Exit{Reason::Normal};
    });
    REQUIRE(task.get());
}

TEST_CASE("C API validates the host and surface") {
    Frontend frontend;
    auto host = frontend.Host();
    LxSession* session = nullptr;
    CHECK(lx_api_version() == LX_API_VERSION);
    CHECK(lx_session_create(nullptr, &session) == LX_BAD_MESSAGE);
    CHECK(lx_session_create(&host, nullptr) == LX_BAD_MESSAGE);
    REQUIRE(lx_session_create(&host, &session) == LX_OK);
    CHECK(lx_session_send(session, nullptr, 10) == LX_BAD_MESSAGE);
    LxSurface surface{LX_SURFACE_X11, 100, 100, 0, 1};
    CHECK(lx_session_set_surface(session, &surface) == LX_BAD_MESSAGE);
    surface.scale = 1;
    CHECK(lx_session_set_surface(session, &surface) == LX_OK);
    lx_session_destroy(session);
}
