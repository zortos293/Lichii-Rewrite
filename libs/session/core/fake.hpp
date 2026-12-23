#pragma once

#include <chrono>
#include <optional>

#include "session/core/headless.hpp"

namespace lichii::session {

class Fake {
public:
    static constexpr auto kIdentity = headless::kFake;
    std::optional<Fatal> Load(const Boot& boot);
    bool Set(const SetSetting& setting);
    FrameStats Frame() const;
    SessionSnapshot Snapshot();

private:
    static constexpr size_t kSettingsLimit = LX_MAX_MESSAGE_SIZE / 2;
    size_t settings_size_ = 0;
    SessionSnapshot snapshot_{};
    std::chrono::steady_clock::time_point start_{};
};

} // namespace lichii::session
