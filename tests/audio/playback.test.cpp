#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <thread>

#include "host/audio/driver.test.hpp"
#include "os/service/audio/client.test.hpp"
#include "session/core/audio.hpp"

namespace lichii::os::service::audio::test {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Samples = std::array<i16, dsp::kFrames * 2 * 3>;

struct Capture {
    std::string path = std::format("playback-{}.raw", Clock::now().time_since_epoch().count());

    Capture() { host::audio::test::Disk(path.c_str()); }
    ~Capture() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }

    std::vector<i16> Read() const {
        std::ifstream file{path, std::ios::binary};
        REQUIRE(file);
        REQUIRE(std::filesystem::file_size(path) > 0);
        std::vector<i16> samples;
        std::array<i16, 2> frame;
        while (file.read(reinterpret_cast<char*>(frame.data()), sizeof(frame))) {
            if (frame[0] || frame[1]) {
                samples.insert(samples.end(), frame.begin(), frame.end());
            }
        }
        REQUIRE(file.eof());
        REQUIRE(file.gcount() == 0);
        return samples;
    }
};

bool Await(auto ready) {
    const auto deadline = Clock::now() + 5s;
    while (!ready()) {
        if (Clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

Samples Play(Client& client, i16 start) {
    const auto out =
        client.Object(client.Open("audout:u"),
                      {1, {48000, 2, 0, 0}, true, {kCurrentProcess}, {}, {{kIn, 256}}, {{kOut, 256}}});
    const auto event = client.EventFor(out, 4);
    Samples samples;
    for (size_t i = 0; i < samples.size(); i += 2) {
        samples[i] = static_cast<i16>(start + static_cast<i32>(i));
        samples[i + 1] = static_cast<i16>(-2 * samples[i]);
    }
    REQUIRE(client.arena->Write(kPool, samples));
    REQUIRE(client.arena->Write(kIn, nn::audio::AudioOutBuffer{0, kPool, 4096, sizeof(samples), 0}));
    client.Call(out, {.command = 3, .data = {42, 0}, .send = {{kIn, 40}}});
    client.Call(out, {1});
    REQUIRE(Await([&] { return event->IsSignaled(); }));
    REQUIRE(client.Call(out, {10})[8] == samples.size() / 2);
    REQUIRE(client.Call(out, {.command = 5, .receive = {{kOut, 8}}})[8] == 1);
    REQUIRE(client.arena->Read<u64>(kOut) == 42);
    return samples;
}

TEST_CASE("guest audout reaches the SDL disk driver in stereo order across output restarts") {
    Capture disk;
    session::Audio audio;
    REQUIRE(audio.Initialize());
    Client first{dsp::Clock::Realtime};
    REQUIRE(std::async(std::launch::async, [&] { return audio.Start(first.registry); }).get());
    const auto samples = Play(first, 1000);
    REQUIRE(Await([&] { return audio.Statistics().submitted >= 5; }));
    CHECK(audio.Statistics().errors == 0);
    std::async(std::launch::async, [&] { audio.Stop(); }).get();
    audio.Stop();
    CHECK(std::ranges::equal(disk.Read(), samples));

    Client second{dsp::Clock::Realtime};
    auto settings = settings::SettingValues<settings::Audio>{}.Get<settings::Audio>();
    settings.engine = settings::AudioEngine::Sdl3;
    settings.output_device = "System audio playback device";
    audio.Set(settings);
    REQUIRE(audio.Start(second.registry));
    settings.volume = 50;
    audio.Set(settings);
    for (int i = 0; i < 4; ++i) {
        Play(first, 3000);
    }
    auto half = Play(second, 5000);
    REQUIRE(Await([&] { return audio.Statistics().submitted >= 5; }));
    audio.Stop();
    for (auto& sample : half) {
        sample /= 2;
    }
    CHECK(std::ranges::equal(disk.Read(), half));
}

TEST_CASE("muted output consumes guest blocks without sending audible samples") {
    Capture disk;
    Client client{dsp::Clock::Realtime};
    session::Audio audio;
    auto settings = settings::SettingValues<settings::Audio>{}.Get<settings::Audio>();
    settings.muted = true;
    audio.Set(settings);
    REQUIRE(audio.Initialize());
    REQUIRE(audio.Start(client.registry));
    Play(client, 1000);
    REQUIRE(Await([&] { return audio.Statistics().submitted >= 5; }));
    audio.Stop();
    CHECK(disk.Read().empty());
}

TEST_CASE("guest releases buffers on its own clock without host playback") {
    Capture disk;
    session::Audio audio;
    Client client{dsp::Clock::Realtime};
    auto settings = settings::SettingValues<settings::Audio>{}.Get<settings::Audio>();
    SECTION("null engine") {
        settings.engine = settings::AudioEngine::Null;
        audio.Set(settings);
        REQUIRE_FALSE(audio.Initialize());
    }
    SECTION("unavailable engine") {
        settings.engine = settings::AudioEngine::Cubeb;
        audio.Set(settings);
        REQUIRE_FALSE(audio.Initialize());
    }
    SECTION("missing output") {
        settings.output_device = "unavailable";
        audio.Set(settings);
        REQUIRE(audio.Initialize());
    }
    SECTION("no audio backend") {
        host::audio::test::Unavailable();
        REQUIRE_FALSE(audio.Initialize());
    }
    REQUIRE_FALSE(audio.Start(client.registry));
    Play(client, 1000);
    CHECK_FALSE(std::filesystem::exists(disk.path));
}

} // namespace
} // namespace lichii::os::service::audio::test
