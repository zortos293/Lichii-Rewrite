// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018, 2019, 2020, 2022, 2023 yuzu Emulator Project (GPL-2.0-or-later)
// No-device profile: ScarletNX src/nx/hle/services/misc.c at e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/service/nfc/register.hpp"

#include <atomic>

#include "os/kernel/kernel.results.hpp"
#include "os/service/nfc/nfc.results.hpp"
#include "os/service/nfc/nfc.swipc.hpp"

namespace lichii::os::service::nfc {
namespace {

using nn::nfc::DeviceHandle;

class User final : public nn::nfp::detail::IUser {
public:
    explicit User(u64 pid) : pid_(pid) {}

    Result Initialize(u64 aruid, ipc::ProcessId pid, ipc::InBuffer<u8>) override {
        if (pid.value != pid_ || aruid != pid_) {
            return result::svc::kInvalidState;
        }
        initialized_ = true;
        return kSuccess;
    }
    Result Finalize() override {
        initialized_ = false;
        return kSuccess;
    }
    Result GetState(u32& state) override {
        state = initialized_ ? 1 : 0;
        return kSuccess;
    }
    Result GetDeviceState(const DeviceHandle&, u32& state) override {
        constexpr u32 kFinalized = 6;
        state = kFinalized;
        return kSuccess;
    }
    Result AttachAvailabilityChangeEvent(Ref<Event>& event) override {
        event = availability_;
        return kSuccess;
    }
    Result ListDevices(ipc::OutBuffer<DeviceHandle>, i32&) override { return NoDevice(); }
    Result StartDetection(const DeviceHandle&) override { return NoDevice(); }
    Result StartDetectionWithFilter(const DeviceHandle& device) override { return StartDetection(device); }
    Result StopDetection(const DeviceHandle&) override { return NoDevice(); }
    Result Mount(const DeviceHandle&, u32, u32) override { return NoDevice(); }
    Result Unmount(const DeviceHandle&) override { return NoDevice(); }
    Result OpenApplicationArea(const DeviceHandle&, u32) override { return NoDevice(); }
    Result GetApplicationArea(const DeviceHandle&, ipc::OutBuffer<u8>, u32&) override { return NoDevice(); }
    Result SetApplicationArea(const DeviceHandle&, ipc::InBuffer<u8>) override { return NoDevice(); }
    Result Flush(const DeviceHandle&) override { return NoDevice(); }
    Result Restore(const DeviceHandle&) override { return NoDevice(); }
    Result CreateApplicationArea(const DeviceHandle&, u32, ipc::InBuffer<u8>) override { return NoDevice(); }
    Result RecreateApplicationArea(const DeviceHandle&, u32, ipc::InBuffer<u8>) override {
        return NoDevice();
    }
    Result GetTagInfo(const DeviceHandle&, ipc::OutBuffer<nn::nfp::TagInfo>) override { return NoDevice(); }
    Result GetRegisterInfo(const DeviceHandle&, ipc::OutBuffer<nn::nfp::RegisterInfo>) override {
        return NoDevice();
    }
    Result GetCommonInfo(const DeviceHandle&, ipc::OutBuffer<nn::nfp::CommonInfo>) override {
        return NoDevice();
    }
    Result GetModelInfo(const DeviceHandle&, ipc::OutBuffer<nn::nfp::ModelInfo>) override {
        return NoDevice();
    }
    Result GetNpadId(const DeviceHandle&, u32&) override { return NoDevice(); }
    Result GetApplicationAreaSize(const DeviceHandle&, u32&) override { return NoDevice(); }
    Result AttachActivateEvent(const DeviceHandle&, Ref<Event>&) override { return NoDevice(); }
    Result AttachDeactivateEvent(const DeviceHandle&, Ref<Event>&) override { return NoDevice(); }

private:
    Result NoDevice() const {
        return initialized_ ? result::nfp::kDeviceNotFound : result::nfp::kNfcDisabled;
    }

    const u64 pid_;
    std::atomic<bool> initialized_{false};
    const Ref<Event> availability_ = MakeRef<Event>();
};

class Manager final : public nn::nfp::detail::IUserManager {
public:
    explicit Manager(u64 pid) : pid_(pid) {}

    Result CreateUserInterface(std::shared_ptr<nn::nfp::detail::IUser>& user) override {
        user = std::make_shared<User>(pid_);
        return kSuccess;
    }

private:
    const u64 pid_;
};

} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(Manager::kInfo,
                      [](Process& client) { return std::make_shared<Manager>(client.Info().id); });
}

} // namespace lichii::os::service::nfc
