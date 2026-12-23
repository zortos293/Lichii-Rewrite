// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project (GPL-2.0-or-later)
// Ported from ScarletNX src/nx/hle/services/sm.c at e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/service/sm/register.hpp"

#include <atomic>

#include "os/service/sm/sm.results.hpp"
#include "os/service/sm/sm.swipc.hpp"

namespace lichii::os::service::sm {
namespace {

using nn::sm::ServiceName;
using nn::sm::detail::IUserInterface;

std::string_view Name(const ServiceName& name) {
    const auto& bytes = name.bytes;
    const auto end = std::ranges::find(bytes, 0);
    if (!std::ranges::all_of(end, bytes.end(), [](u8 byte) { return byte == 0; })) {
        return {};
    }
    return {reinterpret_cast<const char*>(bytes.data()), static_cast<std::size_t>(end - bytes.begin())};
}

class Manager final : public IUserInterface {
public:
    Manager(const ServiceRegistry& registry, Process& client) : registry_(registry), client_(client) {}

    Result RegisterClient(ipc::ProcessId pid) override {
        if (pid.value != client_.Info().id) {
            return result::sm::kNotAllowed;
        }
        attached_ = true;
        return kSuccess;
    }

    Result DetachClient(ipc::ProcessId pid) override {
        if (pid.value != client_.Info().id || !attached_.exchange(false)) {
            return result::sm::kNotAllowed;
        }
        return kSuccess;
    }

    Result GetServiceHandle(const ServiceName& name, Ref<ipc::Session>& session) override {
        if (!attached_) {
            return result::sm::kNotAllowed;
        }
        const auto key = Name(name);
        if (key.empty()) {
            return result::sm::kInvalidServiceName;
        }
        auto root = registry_.Open(key, client_);
        if (!root) {
            return result::sm::kNotRegistered;
        }
        session = MakeRef<ipc::Session>(std::move(root));
        return kSuccess;
    }

    Result RegisterService(const ServiceName& name, bool, i32, Ref<KObject>&) override {
        return Name(name).empty() ? result::sm::kInvalidServiceName : result::sm::kNotAllowed;
    }

    Result RegisterServiceTipc(const ServiceName& name, i32 max_sessions, bool light,
                               Ref<KObject>& port) override {
        return RegisterService(name, light, max_sessions, port);
    }

    Result RegisterServiceInSpace(u32, const ServiceName& name, i32 max_sessions, bool light,
                                  Ref<KObject>& port) override {
        return RegisterService(name, light, max_sessions, port);
    }

    Result UnregisterService(const ServiceName& name) override {
        const auto key = Name(name);
        if (key.empty()) {
            return result::sm::kInvalidServiceName;
        }
        return registry_.Contains(key) ? result::sm::kNotAllowed : result::sm::kNotRegistered;
    }

    Result UnregisterServiceInSpace(u32, const ServiceName& name) override { return UnregisterService(name); }

private:
    const ServiceRegistry& registry_;
    Process& client_;
    std::atomic<bool> attached_{true};
};

} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(IUserInterface::kInfo,
                      [&registry](Process& client) { return std::make_shared<Manager>(registry, client); });
}

} // namespace lichii::os::service::sm
