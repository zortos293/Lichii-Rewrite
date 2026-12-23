#pragma once

#include <format>
#include <string_view>
#include <utility>

#include "base/types.hpp"

namespace lichii {

enum class LogLevel : u8 { Debug, Info, Warning, Error };

// Called from any thread, one line at a time and without a trailing newline.
using LogSink = void (*)(LogLevel level, std::string_view area, std::string_view message);

// Null restores the default sink, which writes to stderr.
void SetLogSink(LogSink sink);

void WriteLog(LogLevel level, std::string_view area, std::string_view message);

template <class... Args>
void Log(LogLevel level, std::string_view area, std::format_string<Args...> format, Args&&... args) {
    WriteLog(level, area, std::format(format, std::forward<Args>(args)...));
}

} // namespace lichii
