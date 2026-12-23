#include "base/log.hpp"

#include <atomic>
#include <cstdio>
#include <string>
#include <utility>

namespace lichii {
namespace {

std::string_view Name(LogLevel level) {
    switch (level) {
    case LogLevel::Debug:
        return "debug";
    case LogLevel::Info:
        return "info";
    case LogLevel::Warning:
        return "warning";
    case LogLevel::Error:
        return "error";
    }
    std::unreachable();
}

void WriteToStderr(LogLevel level, std::string_view area, std::string_view message) {
    const std::string line = std::format("{} [{}] {}\n", Name(level), area, message);
    std::fwrite(line.data(), 1, line.size(), stderr);
}

std::atomic<LogSink> g_sink{WriteToStderr};

} // namespace

void SetLogSink(LogSink sink) {
    g_sink = sink ? sink : WriteToStderr;
}

void WriteLog(LogLevel level, std::string_view area, std::string_view message) {
    g_sink.load()(level, area, message);
}

} // namespace lichii
