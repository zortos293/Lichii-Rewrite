#include "mods/profile.hpp"

#include <format>
#include <fstream>
#include <random>

#include <catch2/catch_test_macros.hpp>

using namespace lichii;
using namespace lichii::mods;
using namespace lichii::settings;
namespace fs = std::filesystem;

namespace {

std::string Fixture() {
    static constexpr unsigned char data[] = {
#embed "../../data/profiles/fixtures/synthetic.toml"
    };
    return {reinterpret_cast<const char*>(data), sizeof(data)};
}

struct User {
    fs::path root = fs::current_path() / std::format("profiles-{}", std::random_device{}());

    User() { REQUIRE(fs::create_directory(root)); }
    ~User() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

} // namespace

TEST_CASE("Every shipped profile parses and applies to an empty user store") {
    User user;
    const auto profiles = ShippedProfiles();
    if (!profiles) {
        FAIL(profiles.error());
    }
    for (const auto& [build, profile] : *profiles) {
        CAPTURE(profile.evidence, profile.credit);
        const auto store = LoadSettings(user.root, build, *profiles);
        if (!store) {
            FAIL(store.error().key);
        }
        for (const auto& [key, value] : profile.settings) {
            CAPTURE(key);
            const auto setting = store->Inspect(key);
            REQUIRE(setting);
            CHECK(setting->source == Source::Profile);
            CHECK(setting->value == value);
        }
    }
}

TEST_CASE("A profile matches only its original title and full main build ID") {
    User user;
    const auto profiles = ParseProfiles(Fixture());
    REQUIRE(profiles);
    REQUIRE(profiles->size() == 1);
    const auto& [build, profile] = *profiles->begin();
    CHECK(profile.credit == "Lichii synthetic settings test");
    for (std::size_t i = 0; i < build.build_id.size(); ++i) {
        CHECK(build.build_id[i] == i);
    }
    const auto match = LoadSettings(user.root, build, *profiles);
    REQUIRE(match);
    CHECK(match->Inspect("audio.volume")->source == Source::Profile);
    const auto values = match->Values();
    CHECK(values.Get<Audio>().volume == 45);
    CHECK(values.Get<Audio>().sound == Sound::Mono);
    CHECK_FALSE(values.Get<Core>().limit_speed);

    auto other = build;
    SECTION("different title") {
        other.title ^= 1;
    }
    SECTION("different build suffix") {
        other.build_id.back() ^= 1;
    }
    const auto miss = LoadSettings(user.root, other, *profiles);
    REQUIRE(miss);
    CHECK(miss->Inspect("audio.volume")->source == Source::Default);
    CHECK(miss->Values().Get<Audio>().volume == 100);
    CHECK(fs::is_empty(user.root));
}

TEST_CASE("Explicit user settings and CLI win without changing the profile") {
    User user;
    const auto profiles = ParseProfiles(Fixture());
    REQUIRE(profiles);
    const auto build = profiles->begin()->first;
    REQUIRE(fs::create_directory(user.root / "games"));
    std::ofstream(user.root / "settings.toml") << "audio.volume = 100";
    std::ofstream(user.root / "games" / std::format("{:016X}.toml", build.title)) << "audio.volume = 65";
    auto store = LoadSettings(user.root, build, *profiles);
    REQUIRE(store);
    REQUIRE(store->Set(Source::CommandLine, "audio.volume", "75"));
    for (const auto [source, volume] : {std::pair{Source::CommandLine, 75}, std::pair{Source::Game, 65},
                                        std::pair{Source::Global, 100}, std::pair{Source::Profile, 45}}) {
        CHECK(store->Inspect("audio.volume")->source == source);
        CHECK(store->Values().Get<Audio>().volume == volume);
        REQUIRE(store->Reset(source, "audio.volume"));
    }
    CHECK(store->Inspect("audio.volume")->source == Source::Default);
}

TEST_CASE("Incomplete, ambiguous and malformed profile records are refused") {
    CHECK_FALSE(ParseProfiles("profile = ["));
    CHECK_FALSE(ParseProfiles(Fixture() + Fixture()));
    CHECK_FALSE(ParseProfiles(Fixture() + "\n\"audio.extra\" = 1.5"));
    auto evidence = Fixture();
    evidence.insert(evidence.find("github.com"), "/");
    CHECK_FALSE(ParseProfiles(evidence));
    for (const auto field : {"title", "build_id", "credit", "evidence"}) {
        CAPTURE(field);
        auto text = Fixture();
        const auto start = text.find(std::format("{} =", field));
        REQUIRE(start != std::string::npos);
        const auto end = text.find('\n', start);
        CHECK_FALSE(ParseProfiles(std::string(text).erase(start, end - start)));
        CHECK_FALSE(ParseProfiles(text.replace(start, end - start, std::format("{} = ' '", field))));
    }
    auto id = Fixture();
    const auto start = id.find("00010203");
    REQUIRE(start != std::string::npos);
    CHECK_FALSE(ParseProfiles(std::string(id).replace(start, 64, 64, '0')));
    CHECK_FALSE(ParseProfiles(std::string(id).replace(start, 64, 16, 'a')));
    CHECK_FALSE(ParseProfiles(id.replace(start + 63, 1, "z")));
}

TEST_CASE("Two versions of one title resolve independently") {
    User user;
    auto update = Fixture();
    update.replace(update.find("1e1f"), 4, "1eFF");
    update.replace(update.find("45"), 2, "60");
    const auto profiles = ParseProfiles(Fixture() + update);
    REQUIRE(profiles);
    REQUIRE(profiles->size() == 2);
    for (const auto& [build, profile] : *profiles) {
        const auto store = LoadSettings(user.root, build, *profiles);
        REQUIRE(store);
        CHECK(store->Values().Get<Audio>().volume == (build.build_id.back() == 0xff ? 60 : 45));
    }
}

TEST_CASE("P2 rejects unsupported profile keys, scopes, types, ranges and enum values") {
    User user;
    for (const auto& [setting, failure] : {std::pair{"\"future.mode\" = 0", Failure::UnknownKey},
                                           std::pair{"\"audio.muted\" = true", Failure::WrongScope},
                                           std::pair{"\"audio.volume\" = true", Failure::InvalidValue},
                                           std::pair{"\"audio.volume\" = 201", Failure::InvalidValue},
                                           std::pair{"\"audio.sound\" = 'future'", Failure::InvalidValue}}) {
        CAPTURE(setting);
        auto text = Fixture();
        text.erase(text.find("\"audio.volume\""));
        const auto profiles = ParseProfiles(text + setting);
        REQUIRE(profiles);
        const auto result = LoadSettings(user.root, profiles->begin()->first, *profiles);
        REQUIRE_FALSE(result);
        CHECK(result.error().source == Source::Profile);
        CHECK(result.error().failure == failure);
        CHECK(fs::is_empty(user.root));
    }
}
