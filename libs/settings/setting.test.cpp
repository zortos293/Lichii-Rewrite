#include "settings/setting.hpp"

#include <limits>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

using namespace lichii;
using namespace lichii::settings;

namespace {

struct Audio {
    i32 volume;
    bool muted;
    static constexpr std::tuple kSettings{
        Bind(&Audio::volume, {"audio.volume", 100, 0, 200, Scope::PerGame, Apply::Now}),
        Bind(&Audio::muted, {"audio.muted", false, Scope::Global, Apply::Now}),
    };
};

enum class Backend : u8 { Auto, Vulkan };
constexpr std::array<std::string_view, 2> kBackendNames{"auto", "vulkan"};

struct Graphics {
    Backend backend;
    f32 scale;
    std::string device;
    static constexpr std::tuple kSettings{
        Bind(&Graphics::backend,
             {"graphics.backend", Backend::Vulkan, kBackendNames, Scope::Global, Apply::Restart}),
        Bind(&Graphics::scale, {"graphics.scale", 1.0f, 0.5f, 8.0f, Scope::PerGame, Apply::NextGame}),
        Bind(&Graphics::device, {"graphics.device", "", Scope::Global, Apply::Restart}),
    };
};

struct SameKey {
    bool other;
    static constexpr std::tuple kSettings{
        Bind(&SameKey::other, {"audio.volume", false, Scope::Global, Apply::Now}),
    };
};

struct OutOfRange {
    i32 value;
    static constexpr std::tuple kSettings{
        Bind(&OutOfRange::value, {"test.value", 11, 0, 10, Scope::Global, Apply::Now}),
    };
};

struct BadKey {
    bool value;
    static constexpr std::tuple kSettings{
        Bind(&BadKey::value, {"Test Value", false, Scope::Global, Apply::Now}),
    };
};

struct Undeclared {
    bool declared;
    bool forgotten;
    static constexpr std::tuple kSettings{
        Bind(&Undeclared::declared, {"test.declared", false, Scope::Global, Apply::Now}),
    };
};

struct SameValue {
    i32 first;
    i32 second;
    static constexpr std::tuple kSettings{
        Bind(&SameValue::first, {"test.first", 1, 0, 10, Scope::Global, Apply::Now}),
        Bind(&SameValue::first, {"test.second", 2, 0, 10, Scope::Global, Apply::Now}),
    };
};

static_assert(Problem<Audio, Graphics>() == "");
static_assert(Problem<SameValue>() == "two settings share one value, the second is test.second");
static_assert(Problem<Audio, SameKey>() == "two settings share the key audio.volume");
static_assert(Problem<Audio, Audio>() == "two settings share the key audio.volume");
static_assert(Problem<OutOfRange>() == "the initial value is out of range: test.value");
static_assert(Problem<BadKey>() == "a key is not in the form area.name: Test Value");
static_assert(Problem<Undeclared>() == "a group has a value without a setting, before the key test.declared");

} // namespace

TEST_CASE("values start as declared") {
    const SettingValues<Audio, Graphics> values;
    CHECK(values.Get<Audio>().volume == 100);
    CHECK_FALSE(values.Get<Audio>().muted);
    CHECK(values.Get<Graphics>().backend == Backend::Vulkan);
    CHECK(values.Get<Graphics>().scale == 1.0f);
    CHECK(values.Get<Graphics>().device.empty());
}

TEST_CASE("a visitor sees every setting with its value, in order") {
    SettingValues<Audio, Graphics> values;
    values.Get<Audio>().volume = 30;

    std::vector<std::string_view> keys;
    std::vector<std::string_view> changed;
    values.ForEach([&](const auto& setting, auto& value) {
        keys.push_back(setting.key);
        if (value != setting.initial) {
            changed.push_back(setting.key);
            value = setting.initial;
        }
    });
    CHECK(keys == std::vector<std::string_view>{"audio.volume", "audio.muted", "graphics.backend",
                                                "graphics.scale", "graphics.device"});
    CHECK(changed == std::vector<std::string_view>{"audio.volume"});
    CHECK(values.Get<Audio>().volume == 100);
}

TEST_CASE("a setting accepts only what its declaration allows") {
    constexpr auto volume = std::get<0>(Audio::kSettings).setting;
    CHECK(volume.Accepts(0));
    CHECK(volume.Accepts(200));
    CHECK_FALSE(volume.Accepts(-1));
    CHECK_FALSE(volume.Accepts(201));

    constexpr auto backend = std::get<0>(Graphics::kSettings).setting;
    CHECK(backend.Accepts(Backend::Vulkan));
    CHECK_FALSE(backend.Accepts(static_cast<Backend>(2)));

    constexpr auto scale = std::get<1>(Graphics::kSettings).setting;
    CHECK_FALSE(scale.Accepts(std::numeric_limits<f32>::quiet_NaN()));
}
