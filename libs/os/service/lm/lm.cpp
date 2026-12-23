// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Packet header: Lichii src/core/hle/service/lm/lm.cpp at 594633570716b0b4fe34a395952b26990382266e.
#include "os/service/lm/register.hpp"

#include "base/log.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/service/lm/lm.swipc.hpp"

namespace lichii::os::service::lm {
namespace {

class Logger final : public nn::lm::ILogger {
public:
    explicit Logger(ipc::ProcessId pid) : pid_(pid) {}

    Result Log(ipc::InBuffer<u8> message) override {
        const auto bytes = message.Bytes();
        if (bytes.size() < 0x18) {
            return result::sf_hipc::kInvalidCmifRequest;
        }
        u32 size;
        std::memcpy(&size, &bytes[0x14], sizeof(size));
        if (size > bytes.size() - 0x18) {
            return result::sf_hipc::kInvalidCmifRequest;
        }
        lichii::Log(LogLevel::Debug, "lm", "process {}: severity {}, {} bytes", pid_.value, bytes[0x12],
                    size);
        return kSuccess;
    }

private:
    ipc::ProcessId pid_;
};

class Logs final : public nn::lm::ILogService {
public:
    Result OpenLogger(ipc::ProcessId pid, std::shared_ptr<nn::lm::ILogger>& logger) override {
        logger = std::make_shared<Logger>(pid);
        return kSuccess;
    }
};

} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(Logs::kInfo, [](Process&) { return std::make_shared<Logs>(); });
}

} // namespace lichii::os::service::lm
