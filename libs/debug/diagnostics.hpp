#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>

#include "debug/loopback/server.hpp"
#include "session/message.hpp"

namespace lichii::debug {

struct CacheKeys {
    std::vector<u64> modules;
    std::vector<u64> shaders;
};

class FixtureDiagnostics {
public:
    void Observe(const session::ToFrontend& event);
    std::optional<u16> Listen(u16 port);
    std::expected<std::vector<u8>, std::string> Bundle(const CacheKeys& keys) const;

private:
    using Clock = std::chrono::steady_clock;
    struct Frame {
        Clock::time_point time;
        f32 ms;
    };
    struct Record {
        session::SessionState state = session::SessionState::Idle;
        Clock::time_point started = Clock::now();
        u64 presents{};
        std::deque<Frame> frames;
        u64 sequence{};
        std::deque<std::string> lines;
        std::optional<u64> played_ms;
        u64 title_id{};
    };

    void Log(std::string_view text);
    std::string Reply(std::stop_token stop, std::string_view line);

    mutable std::mutex mutex_;
    std::condition_variable_any changed_;
    Record record_;
    loopback::Server server_;
};

} // namespace lichii::debug
