// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2022, 2024 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
#include "os/service/network/register.hpp"

#include <random>

#include "os/kernel/kernel.results.hpp"
#include "os/service/network/ldn.swipc.hpp"
#include "os/service/network/network.results.hpp"

namespace lichii::os::service::network {
namespace {
using namespace nn::ldn;
using namespace nn::ldn::detail;
using namespace result::ldn;

constexpr u32 kLocalAddress = 0x7f000001;
enum class Phase : u32 { None, Initialized, AccessPoint, Hosting, Station };

class Monitor final : public IClientProcessMonitor {
public:
    explicit Monitor(Process& client) : client_(client) {}

    Result RegisterClient(ipc::ProcessId pid) override {
        const std::scoped_lock lock{mutex_};
        if (pid.value != client_.Info().id || registered_) {
            return kInvalidState;
        }
        registered_ = Ref<Process>{&client_};
        return kSuccess;
    }

private:
    Process& client_;
    std::mutex mutex_;
    Ref<Process> registered_;
};

class Local final : public IUserLocalCommunicationService {
public:
    explicit Local(u64 pid) : pid_(pid) {}

    Result GetState(State& state) override {
        const std::scoped_lock lock{mutex_};
        state = static_cast<u32>(phase_);
        return kSuccess;
    }

    Result Initialize(ipc::ProcessId pid) override {
        const std::scoped_lock lock{mutex_};
        if (pid.value != pid_) {
            return kInvalidState;
        }
        return phase_ == Phase::None ? Enter(Phase::Initialized) : kSuccess;
    }

    Result InitializeWithVersion(i32, ipc::ProcessId pid) override { return Initialize(pid); }

    Result Finalize() override {
        const std::scoped_lock lock{mutex_};
        return phase_ == Phase::None ? kSuccess : Enter(Phase::None);
    }

    Result AttachStateChangeEvent(Ref<Event>& event) override {
        event = changed_;
        return kSuccess;
    }

    Result OpenAccessPoint() override { return Transition(Phase::Initialized, Phase::AccessPoint); }
    Result CloseAccessPoint() override {
        const std::scoped_lock lock{mutex_};
        if (phase_ != Phase::AccessPoint && phase_ != Phase::Hosting) {
            return kInvalidState;
        }
        return Enter(Phase::Initialized);
    }
    Result DestroyNetwork() override { return Transition(Phase::Hosting, Phase::AccessPoint); }
    Result OpenStation() override { return Transition(Phase::Initialized, Phase::Station); }
    Result CloseStation() override { return Transition(Phase::Station, Phase::Initialized); }
    Result Disconnect() override { return kInvalidState; }

    Result CreateNetwork(const CreateNetworkConfig& request) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ != Phase::AccessPoint) {
            return kInvalidState;
        }
        const auto& config = request.network;
        if (!config.capacity || config.capacity > info_.nodes.size()) {
            return kInvalidNodeCount;
        }
        if (config.version < 0 || request.passphrase_size < 16 ||
            request.passphrase_size > request.passphrase.size() || request.security_mode < 1 ||
            request.security_mode > 3 ||
            (config.channel != 0 && config.channel != 1 && config.channel != 6 && config.channel != 11)) {
            return kInvalidArgument;
        }
        NetworkInfo info{};
        try {
            std::random_device random;
            for (size_t i = 0; i < info.session.size(); ++i) {
                info.session[i] = static_cast<u8>(random());
                info.server_random[i] = static_cast<u8>(random());
                constexpr std::string_view hex = "0123456789abcdef";
                info.ssid[2 * i] = static_cast<u8>(hex[info.session[i] >> 4]);
                info.ssid[2 * i + 1] = static_cast<u8>(hex[info.session[i] & 15]);
            }
        } catch (const std::runtime_error&) {
            return result::svc::kOutOfResource;
        }
        info.intent = config.intent;
        info.ssid_length = 32;
        info.bssid.bytes = {2, 0, 127, 0, 0, 1};
        info.channel = config.channel ? config.channel : 6;
        info.link_level = 3;
        info.network_type = 2;
        info.security_mode = request.security_mode;
        info.capacity = config.capacity;
        info.count = 1;
        for (u8 i = 0; i < info.nodes.size(); ++i) {
            info.nodes[i].id = i;
        }
        auto& host = info.nodes.front();
        host.address = kLocalAddress;
        host.mac = info.bssid;
        host.connected = 1;
        host.name = request.name;
        host.name.back() = 0;
        host.version = config.version;
        info_ = info;
        updates_.front().bytes.front() = 1;
        return Enter(Phase::Hosting);
    }

    Result GetNetworkInfo(ipc::OutBuffer<NetworkInfo> info) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ != Phase::Hosting) {
            return kInvalidState;
        }
        return info.Write(info_) ? kSuccess : kInvalidArgument;
    }

    Result GetNetworkInfoLatestUpdate(ipc::OutBuffer<NetworkInfo> info,
                                      ipc::OutBuffer<NodeLatestUpdate> updates) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ != Phase::Hosting) {
            return kInvalidState;
        }
        if (updates.Count() > updates_.size()) {
            return kInvalidBufferCount;
        }
        if (!updates.Count() || updates.Bytes().size() % sizeof(NodeLatestUpdate) || !info.Write(info_)) {
            return kInvalidArgument;
        }
        const auto copied = updates.WriteAll(updates_);
        std::fill_n(updates_.begin(), copied, NodeLatestUpdate{});
        return kSuccess;
    }

    Result GetNetworkConfig(NetworkConfig& config) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ != Phase::Hosting) {
            return kInvalidState;
        }
        config = {.intent = info_.intent,
                  .channel = info_.channel,
                  .capacity = info_.capacity,
                  .padding = 0,
                  .version = info_.nodes.front().version,
                  .reserved = {}};
        return kSuccess;
    }

    Result GetSecurityParameter(SecurityParameter& parameter) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ != Phase::Hosting) {
            return kInvalidState;
        }
        parameter = {{info_.server_random}, info_.session};
        return kSuccess;
    }

    Result GetIpv4Address(Ipv4Address& address, Ipv4Address& mask) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ == Phase::None) {
            return kNoIpAddress;
        }
        address = kLocalAddress;
        mask = 0xff000000;
        return kSuccess;
    }

    Result GetDisconnectReason(DisconnectReason& reason) override {
        reason = 0;
        return kSuccess;
    }

    Result SetAdvertiseData(ipc::InBuffer<u8> data) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ != Phase::Hosting) {
            return kInvalidState;
        }
        if (data.Count() > info_.advertise.size()) {
            return kAdvertiseDataTooLarge;
        }
        info_.advertise.fill(0);
        std::ranges::copy(data.Bytes(), info_.advertise.begin());
        info_.advertise_size = static_cast<u16>(data.Count());
        changed_->Signal();
        return kSuccess;
    }

    Result Scan(WifiChannel, const ScanFilter&, ipc::OutBuffer<NetworkInfo> networks, i16& count) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ == Phase::None) {
            return kInvalidState;
        }
        if (!networks.Count()) {
            return kInvalidArgument;
        }
        count = 0;
        return kSuccess;
    }

    Result ScanPrivate(WifiChannel channel, const ScanFilter& filter, ipc::OutBuffer<NetworkInfo> networks,
                       i16& count) override {
        return Scan(channel, filter, networks, count);
    }

    Result Connect(const ConnectNetworkData&, ipc::InBuffer<NetworkInfo> info) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ != Phase::Station) {
            return kInvalidState;
        }
        auto target = info.Read();
        if (!target) {
            return kInvalidArgument;
        }
        if (!target->count || target->count > target->nodes.size() || target->count > target->capacity) {
            return kInvalidNodeCount;
        }
        return kConnectionTimeout;
    }

private:
    Result Enter(Phase phase) {
        if (phase_ == Phase::Hosting) {
            info_ = {};
            updates_ = {};
        }
        phase_ = phase;
        changed_->Signal();
        return kSuccess;
    }

    Result Transition(Phase from, Phase to) {
        const std::scoped_lock lock{mutex_};
        return phase_ == from ? Enter(to) : kInvalidState;
    }

    const u64 pid_;
    const Ref<Event> changed_ = MakeRef<Event>();
    std::mutex mutex_;
    Phase phase_{};
    NetworkInfo info_{};
    std::array<NodeLatestUpdate, 8> updates_{};
};

struct Creator final : IUserServiceCreator {
    explicit Creator(Process& owner) : client(owner) {}
    Result
    CreateUserLocalCommunicationService(std::shared_ptr<IUserLocalCommunicationService>& service) override {
        service = std::make_shared<Local>(client.Info().id);
        return kSuccess;
    }
    Result CreateClientProcessMonitor(std::shared_ptr<IClientProcessMonitor>& monitor) override {
        monitor = std::make_shared<Monitor>(client);
        return kSuccess;
    }
    Process& client;
};
} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(Creator::kInfo, [](Process& client) { return std::make_shared<Creator>(client); });
    RegisterBsd(registry);
}
} // namespace lichii::os::service::network
