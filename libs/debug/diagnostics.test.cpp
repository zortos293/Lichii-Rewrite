#include "debug/diagnostics.hpp"

#include <memory>

#include <catch2/catch_test_macros.hpp>
#include <miniz.h>
#include <nlohmann/json.hpp>

namespace lichii::debug {
namespace {

TEST_CASE("A failed boot has no screenshot or invented frame and omits free text") {
    FixtureDiagnostics fixture;
    fixture.Observe(session::State{session::SessionState::Loading});
    fixture.Observe(session::Fatal{session::FatalKind::CannotLoad, "omit-message", "omit-details"});
    session::SessionSnapshot snapshot{};
    snapshot.title_name = "omit-name";
    snapshot.settings.push_back({"omit-key", "omit-value"});
    fixture.Observe(snapshot);
    fixture.Observe(session::State{session::SessionState::Ended});
    const auto bundle = fixture.Bundle({});
    REQUIRE(bundle);
    mz_zip_archive zip{};
    REQUIRE(mz_zip_reader_init_mem(&zip, bundle->data(), bundle->size(), 0));
    const std::unique_ptr<mz_zip_archive, decltype(&mz_zip_reader_end)> cleanup{&zip, mz_zip_reader_end};
    REQUIRE(mz_zip_reader_locate_file(&zip, "screenshot.png", nullptr, 0) < 0);
    const auto index = mz_zip_reader_locate_file(&zip, "bundle.json", nullptr, 0);
    REQUIRE(index >= 0);
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
        size_t size{};
        std::unique_ptr<void, decltype(&mz_free)> part{mz_zip_reader_extract_to_heap(&zip, i, &size, 0),
                                                       mz_free};
        REQUIRE(part);
        const std::string_view text{static_cast<char*>(part.get()), size};
        CHECK_FALSE(text.contains("omit-"));
        if (i == static_cast<mz_uint>(index)) {
            const auto manifest = nlohmann::json::parse(text);
            CHECK(manifest.at("presents") == 0);
            CHECK(manifest.contains("screenshot_error"));
        }
    }
}

TEST_CASE("Fixture cache key lists are bounded before packing") {
    CacheKeys keys;
    keys.shaders.resize(4097);
    REQUIRE_FALSE(FixtureDiagnostics{}.Bundle(keys));
}

} // namespace
} // namespace lichii::debug
