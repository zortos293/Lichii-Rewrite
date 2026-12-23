#pragma once

#include <chrono>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>

#include "base/types.hpp"
#include "session/lichii.h"

namespace lichii::session {

enum class Reason { Normal, LaunchFailed, VersionMismatch, ProtocolError, Exited, Signal, Hung };

struct Exit {
    Reason reason;
    u32 code = 0;
    bool operator==(const Exit&) const = default;
};

class Client {
public:
    virtual ~Client() = default;
    virtual LxStatus Send(std::span<const u8> message) = 0;
    virtual std::optional<Exit> Poll() const = 0;
    virtual Exit Close() = 0;
    virtual u32 Pid() const = 0;
};

using LaunchResult = std::expected<std::unique_ptr<Client>, Exit>;

std::filesystem::path CurrentProgram();
LaunchResult Launch(const std::filesystem::path& program, LxHost host,
                    std::chrono::milliseconds timeout = std::chrono::seconds{5});
LaunchResult InProcess(LxHost host);

} // namespace lichii::session
