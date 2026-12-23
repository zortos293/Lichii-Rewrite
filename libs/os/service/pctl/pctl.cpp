// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Unrestricted profile: ScarletNX src/nx/hle/services/misc.swipc at 3e55ae453d8ce31449e508785bdd5f0dd98e35e5.
#include "os/service/pctl/register.hpp"

#include <atomic>

#include "os/kernel/kernel.results.hpp"
#include "os/service/pctl/pctl.swipc.hpp"

namespace lichii::os::service::pctl {
namespace {

using nn::pctl::detail::ipc::IParentalControlService;
using nn::pctl::detail::ipc::IParentalControlServiceFactory;

class Control final : public IParentalControlService {
public:
    explicit Control(bool initialized) : initialized_(initialized) {}

    Result Initialize() override {
        initialized_ = true;
        return kSuccess;
    }
    Result CheckFreeCommunicationPermission() override {
        return initialized_ ? kSuccess : result::svc::kInvalidState;
    }
    Result IsFreeCommunicationAvailable() override { return CheckFreeCommunicationPermission(); }
    Result IsRestrictionEnabled(bool& enabled) override {
        if (!initialized_) {
            return result::svc::kInvalidState;
        }
        enabled = false;
        return kSuccess;
    }
    Result GetSafetyLevel(i32& safety_level) override {
        if (!initialized_) {
            return result::svc::kInvalidState;
        }
        safety_level = 0;
        return kSuccess;
    }

private:
    std::atomic<bool> initialized_;
};

class Factory final : public IParentalControlServiceFactory {
public:
    explicit Factory(u64 pid) : pid_(pid) {}

    Result CreateService(ipc::ProcessId pid, std::shared_ptr<IParentalControlService>& service) override {
        return Create(pid, true, service);
    }
    Result CreateServiceWithoutInitialize(ipc::ProcessId pid,
                                          std::shared_ptr<IParentalControlService>& service) override {
        return Create(pid, false, service);
    }

private:
    Result Create(ipc::ProcessId pid, bool initialized,
                  std::shared_ptr<IParentalControlService>& service) const {
        if (pid.value != pid_) {
            return result::svc::kInvalidState;
        }
        service = std::make_shared<Control>(initialized);
        return kSuccess;
    }

    const u64 pid_;
};

} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(Factory::kInfo,
                      [](Process& client) { return std::make_shared<Factory>(client.Info().id); });
}

} // namespace lichii::os::service::pctl
