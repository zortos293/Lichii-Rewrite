// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018, 2019, 2020, 2022, 2023 yuzu Emulator Project (GPL-2.0-or-later)
// Performance configurations: ScarletNX src/nx/hle/services/misc.c at
// e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/service/apm/register.hpp"

#include <atomic>

#include "os/kernel/kernel.results.hpp"
#include "os/service/apm/apm.swipc.hpp"

namespace lichii::os::service::apm {
namespace {

constexpr std::array<u32, 16> kConfigurations{
    0x10000, 0x10001, 0x10002,    0x20000,    0x20001,    0x20002,    0x20003,    0x20004,
    0x20005, 0x20006, 0x92220007, 0x92220008, 0x92220009, 0x9222000a, 0x9222000b, 0x9222000c};

class Modes final : public nn::apm::ISession {
public:
    Result SetPerformanceConfiguration(i32 mode, u32 config) override {
        if (static_cast<u32>(mode) >= modes_.size() || !std::ranges::contains(kConfigurations, config)) {
            return result::svc::kInvalidEnumValue;
        }
        modes_[static_cast<u32>(mode)] = config;
        return kSuccess;
    }
    Result GetPerformanceConfiguration(i32 mode, u32& config) override {
        if (static_cast<u32>(mode) >= modes_.size()) {
            return result::svc::kInvalidEnumValue;
        }
        config = modes_[static_cast<u32>(mode)];
        return kSuccess;
    }

private:
    std::array<std::atomic<u32>, 2> modes_{0x20003, 0x20003};
};

class Manager final : public nn::apm::IManager {
public:
    Result OpenSession(std::shared_ptr<nn::apm::ISession>& session) override {
        session = modes_;
        return kSuccess;
    }
    Result GetPerformanceMode(i32& mode) override {
        mode = 0;
        return kSuccess;
    }
    Result IsCpuOverclockEnabled(bool& enabled) override {
        enabled = false;
        return kSuccess;
    }

private:
    std::shared_ptr<Modes> modes_ = std::make_shared<Modes>();
};

} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(Manager::kInfo, [manager = std::make_shared<Manager>()](Process&) { return manager; });
}

} // namespace lichii::os::service::apm
