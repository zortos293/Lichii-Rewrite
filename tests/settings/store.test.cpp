#include "settings/store.hpp"

#include <fstream>
#include <random>
#include <set>
#include <sstream>

#include <catch2/catch_test_macros.hpp>

using namespace lichii;
using namespace lichii::settings;
namespace fs = std::filesystem;

namespace {

struct Folder {
    fs::path root = fs::current_path() / ("settings-" + std::to_string(std::random_device{}()));
    fs::path global = root / "settings.toml";
    fs::path game = root / "games" / "00000000000000AB.toml";

    Folder() { REQUIRE(fs::create_directory(root)); }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

std::string Read(const fs::path& path) {
    std::ifstream input(path);
    REQUIRE(input);
    return {std::istreambuf_iterator<char>(input), {}};
}

Value Alternate(const Description& entry) {
    if (entry.range) {
        return std::get<i64>(entry.initial) == entry.range->high ? entry.range->low : entry.range->high;
    }
    if (!entry.choices.empty()) {
        const auto& initial = std::get<std::string>(entry.initial);
        return std::string(entry.choices.front() == initial ? entry.choices.back() : entry.choices.front());
    }
    if (const auto* flag = std::get_if<bool>(&entry.initial)) {
        return !*flag;
    }
    return std::string("quoted \"text\" \\ ' 日本語\nnext line\t");
}

} // namespace

TEST_CASE("every keep row has a declaration or an explicit exclusion") {
    std::ifstream inventory("inventory.tsv");
    REQUIRE(inventory);
    std::set<std::string> declared;
    std::set<std::string> excluded;
    std::set<std::string> rows;
    for (std::string line; std::getline(inventory, line);) {
        std::istringstream fields(line);
        std::string row, kind, item, key;
        REQUIRE(std::getline(fields, row, '\t'));
        REQUIRE(std::getline(fields, kind, '\t'));
        REQUIRE(std::getline(fields, item, '\t'));
        REQUIRE(std::getline(fields, key));
        CAPTURE(row, item, key);
        REQUIRE(rows.insert(row).second);
        if (kind != "setting") {
            REQUIRE(key.starts_with("omit:"));
        } else if (key == "omit:credential store") {
            REQUIRE(excluded.insert(item).second);
        } else {
            REQUIRE(declared.insert(key).second);
        }
    }
    CHECK(rows.size() == 293);
    CHECK(excluded == std::set<std::string>{"eden_token", "steamgriddb_api_key"});
    REQUIRE(declared.size() == 232);
    for (const auto& entry : Descriptions()) {
        CAPTURE(entry.key);
        CHECK(declared.erase(std::string(entry.key)) == 1);
    }
    CHECK(declared.empty());
}

TEST_CASE("each description can drive a TOML edit and a typed round trip") {
    Folder folder;
    auto store = Store::Load(folder.root);
    REQUIRE(store);
    for (const auto& entry : Descriptions()) {
        CAPTURE(entry.key);
        REQUIRE(store->Inspect(entry.key)->value == entry.initial);
        REQUIRE(store->Set(Source::Global, entry.key, ToToml(Alternate(entry))));
    }
    REQUIRE(store->Save(Source::Global));
    auto loaded = Store::Load(folder.root);
    REQUIRE(loaded);
    const auto values = loaded->Values();
    values.ForEach([&]<class T>(const Setting<T>& setting, const T& value) {
        CAPTURE(setting.key);
        CHECK(value != setting.initial);
        CHECK(setting.Accepts(value));
    });
    for (const auto& entry : Descriptions()) {
        CAPTURE(entry.key);
        const auto got = loaded->Inspect(entry.key);
        REQUIRE(got);
        CHECK(got->value == Alternate(entry));
        CHECK(got->source == Source::Global);
        CHECK(got->apply == entry.apply);
    }
}

TEST_CASE("precedence does not depend on edit order and only the requested user layer is saved") {
    Folder folder;
    auto store = Store::Load(folder.root, 0xAB);
    REQUIRE(store);
    const auto check = [&](Source source, i32 volume) {
        CHECK(store->Inspect("audio.volume")->source == source);
        CHECK(store->Values().Get<Audio>().volume == volume);
    };
    check(Source::Default, 100);
    REQUIRE(store->Set(Source::CommandLine, "audio.volume", "10"));
    REQUIRE(store->Set(Source::Game, "audio.volume", "100"));
    REQUIRE(store->Set(Source::Global, "audio.volume", "30"));
    REQUIRE(store->Set(Source::Profile, "audio.volume", "40"));
    check(Source::CommandLine, 10);
    REQUIRE_FALSE(store->Save(Source::Profile));
    REQUIRE_FALSE(store->Save(Source::CommandLine));
    REQUIRE(store->Save(Source::Global));
    CHECK_FALSE(fs::exists(folder.game));
    REQUIRE(store->Save(Source::Game));
    CHECK(Read(folder.global) == "[audio]\nvolume = 30\n");
    CHECK(Read(folder.game) == "[audio]\nvolume = 100\n");
    store = Store::Load(folder.root, 0xAB);
    REQUIRE(store);
    REQUIRE(store->Set(Source::Profile, "audio.volume", "40"));
    check(Source::Game, 100);
    REQUIRE(store->Reset(Source::Game, "audio.volume"));
    check(Source::Global, 30);
    REQUIRE(store->Reset(Source::Global, "audio.volume"));
    check(Source::Profile, 40);
    REQUIRE(store->Reset(Source::Profile, "audio.volume"));
    check(Source::Default, 100);
    REQUIRE(store->Save(Source::Game));
    REQUIRE(store->Save(Source::Global));
    CHECK(Read(folder.game).find("volume") == std::string::npos);
    CHECK(Read(folder.global).find("volume") == std::string::npos);
}

TEST_CASE("inheriting an unchanged value does not pin it or leak other layers") {
    Folder folder;
    auto store = Store::Load(folder.root, 0xAB);
    REQUIRE(store);
    REQUIRE(store->Set(Source::Global, "audio.volume", "100"));
    REQUIRE(store->Save(Source::Global));
    CHECK(Read(folder.global).find("audio") == std::string::npos);
    REQUIRE(store->Reset(Source::Global, "audio.volume"));
    REQUIRE(store->Set(Source::Profile, "audio.volume", "40"));
    REQUIRE(store->Set(Source::Game, "audio.volume", "40"));
    REQUIRE(store->Set(Source::CommandLine, "audio.muted", "true"));
    REQUIRE(store->Save(Source::Global));
    REQUIRE(store->Save(Source::Game));
    CHECK(Read(folder.global).find("audio") == std::string::npos);
    CHECK(Read(folder.game).find("audio") == std::string::npos);
    REQUIRE(store->Set(Source::Global, "audio.volume", "100"));
    REQUIRE(store->Save(Source::Global));
    CHECK(Read(folder.global) == "[audio]\nvolume = 100\n");
    auto other = Store::Load(folder.root, 0xAC);
    REQUIRE(other);
    REQUIRE(other->Set(Source::Global, "audio.muted", "true"));
    REQUIRE(other->Save(Source::Global));
    store = Store::Load(folder.root, 0xAB);
    REQUIRE(store);
    REQUIRE(store->Set(Source::Profile, "audio.volume", "40"));
    CHECK(store->Inspect("audio.volume")->source == Source::Global);
    CHECK(store->Values().Get<Audio>().volume == 100);
}

TEST_CASE("application timing, scope, type and range come from the catalog") {
    Folder folder;
    auto store = Store::Load(folder.root, 0xAB);
    REQUIRE(store);
    CHECK(store->Inspect("audio.volume")->apply == Apply::Now);
    CHECK_FALSE(store->Inspect("audio.volume")->NeedsRestart());
    CHECK(store->Inspect("graphics.device")->apply == Apply::NextGame);
    CHECK_FALSE(store->Inspect("graphics.device")->NeedsRestart());
    CHECK(store->Inspect("desktop.language")->NeedsRestart());
    CHECK_FALSE(store->Inspect("unknown.key"));
    CHECK_FALSE(store->Set(Source::Default, "audio.volume", "10"));
    CHECK_FALSE(store->Set(Source::Game, "audio.muted", "true"));
    CHECK_FALSE(store->Set(Source::Profile, "desktop.language", "'fr'"));
    CHECK_FALSE(store->Set(Source::CommandLine, "unknown.key", "1"));
    for (const auto* bad : {"-1", "201", "true", "'5'", "3.0", "[]", "3\nother = 0", ""}) {
        CAPTURE(bad);
        CHECK_FALSE(store->Set(Source::CommandLine, "audio.volume", bad));
    }
    CHECK_FALSE(store->Set(Source::Global, "audio.muted", "1"));
    CHECK_FALSE(store->Set(Source::Global, "display.vsync", "'not_a_mode'"));
    REQUIRE(store->Set(Source::CommandLine, "display.vsync", "'mailbox'"));
    CHECK(store->Values().Get<Display>().vsync == Vsync::Mailbox);
    CHECK(store->Values().Get<Audio>().volume == 100);
    auto global = Store::Load(folder.root);
    REQUIRE(global);
    CHECK_FALSE(global->Set(Source::Game, "audio.volume", "42"));
    CHECK_FALSE(global->Save(Source::Game));
}

TEST_CASE("damaged files are rejected as a whole without overwriting them") {
    Folder folder;
    for (const auto* text : {"[audio]\nvolume = 40\nmuted = ", "audio.volume = 999", "audio = 1",
                             "audio.volume = '40'", "audio.volume = 7\naudio.volume = 9"}) {
        CAPTURE(text);
        std::ofstream(folder.global) << text;
        const auto store = Store::Load(folder.root);
        REQUIRE_FALSE(store);
        CHECK(store.error().source == Source::Global);
        CHECK(Read(folder.global) == text);
    }
    std::ofstream(folder.global) << "audio.volume = 40";
    fs::create_directory(folder.game.parent_path());
    std::ofstream(folder.game) << "audio.muted = true";
    auto bad_game = Store::Load(folder.root, 0xAB);
    REQUIRE_FALSE(bad_game);
    CHECK(bad_game.error().failure == Failure::WrongScope);
    CHECK(bad_game.error().source == Source::Game);
    CHECK(Store::Load(folder.root, 0xAC));
}

TEST_CASE("unknown values survive an edit and a stale temporary file is ignored") {
    Folder folder;
    std::ofstream(folder.root / "settings.toml.123.tmp") << "[audio]\nvolume = ";
    std::ofstream(folder.global) << "audio.volume = 40\naudio.future = [1, 2]\n[other.nested]\nx = true";
    auto store = Store::Load(folder.root);
    REQUIRE(store);
    CHECK(store->Values().Get<Audio>().volume == 40);
    REQUIRE(store->Set(Source::Global, "audio.volume", "80"));
    REQUIRE(store->Save(Source::Global));
    const auto text = Read(folder.global);
    CHECK(text.contains("future = [ 1, 2 ]"));
    CHECK(text.contains("[other.nested]"));
    CHECK(text.contains("x = true"));
    auto loaded = Store::Load(folder.root);
    REQUIRE(loaded);
    CHECK(loaded->Values().Get<Audio>().volume == 80);
    REQUIRE(loaded->Save(Source::Global));
    CHECK(Read(folder.global) == text);
}

TEST_CASE("failed replacement leaves the destination intact and removes the temporary file") {
    Folder folder;
    auto store = Store::Load(folder.root);
    REQUIRE(store);
    fs::create_directory(folder.global);
    std::ofstream(folder.global / "sentinel") << "intact";
    CHECK_FALSE(store->Save(Source::Global));
    CHECK(Read(folder.global / "sentinel") == "intact");
    CHECK(std::ranges::distance(fs::directory_iterator(folder.root)) == 1);
}
