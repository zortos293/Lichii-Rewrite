#include "base/log.hpp"

#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace {

std::vector<std::string> g_lines;

void Collect(lichii::LogLevel, std::string_view area, std::string_view message) {
    g_lines.push_back(std::format("{}: {}", area, message));
}

} // namespace

TEST_CASE("a log line reaches the installed sink, formatted") {
    g_lines.clear();
    lichii::SetLogSink(Collect);
    lichii::Log(lichii::LogLevel::Info, "test", "{} of {}", 1, 2);
    lichii::SetLogSink(nullptr);
    CHECK(g_lines == std::vector<std::string>{"test: 1 of 2"});
}
