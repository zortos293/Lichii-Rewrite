// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project, GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project, GPL-2.0-or-later
#include "os/service/network/register.hpp"

#include <bit>
#include <set>

#include "os/kernel/kernel.results.hpp"
#include "os/service/network/bsd.swipc.hpp"

namespace lichii::os::service::network {
namespace {
using namespace nn::socket::sf;

// Horizon uses FreeBSD socket constants but Linux errno numbers.
constexpr i32 kInet = 2;
constexpr i32 kDatagram = 2;
constexpr i32 kRaw = 3;
constexpr i32 kSeqPacket = 5;
constexpr i32 kUdp = 17;
constexpr i32 kSocketLevel = 0xffff;
constexpr i32 kSendTimeout = 0x1005;
constexpr i32 kReceiveTimeout = 0x1006;
enum class Error : u32 {
    None,
    BadFd = 9,
    Invalid = 22,
    TooManyFiles = 24,
    Domain = 33,
    NoOption = 92,
    Protocol = 93,
    Family = 97,
    InUse = 98,
    NotAvailable = 99
};

Result Reply(i32& ret, u32& error, Error code = Error::None, i32 value = 0) {
    ret = code == Error::None ? value : -1;
    error = static_cast<u32>(code);
    return kSuccess;
}

struct Timeval {
    i64 seconds;
    i64 microseconds;
};
using Address = std::array<u8, 16>;
struct Datagram {
    Address address{16, kInet};
    Timeval send{};
    Timeval receive{};

    Timeval* Timeout(i32 level, i32 name) {
        if (level != kSocketLevel) {
            return nullptr;
        }
        if (name == kSendTimeout) {
            return &send;
        }
        return name == kReceiveTimeout ? &receive : nullptr;
    }
};

struct Registrations {
    std::mutex mutex;
    std::set<Process*> active;
};

class Client final : public IClient {
public:
    Client(Process& client, std::shared_ptr<Registrations> registrations)
        : client_(client), registrations_(std::move(registrations)) {}

    ~Client() override {
        if (memory_) {
            const std::scoped_lock lock{registrations_->mutex};
            registrations_->active.erase(&client_);
        }
    }

    Result RegisterClient(const LibraryConfigData& config, ipc::ProcessId pid, u64 size,
                          Ref<TransferMemory> memory, u32& error) override {
        const std::scoped_lock lock{mutex_, registrations_->mutex};
        if (memory_ || monitor_ || pid.value != client_.Info().id) {
            return result::svc::kInvalidState;
        }
        if (!memory || &memory->Owner() != &client_ || memory->OwnerPermission() != MemoryPermission::None) {
            return result::svc::kInvalidHandle;
        }
        const u64 tx = config.tcp_tx_buf_max_size ? config.tcp_tx_buf_max_size : config.tcp_tx_buf_size;
        const u64 rx = config.tcp_rx_buf_max_size ? config.tcp_rx_buf_max_size : config.tcp_rx_buf_size;
        const auto required = (tx + rx + config.udp_tx_buf_size + config.udp_rx_buf_size + 4095) & ~u64{4095};
        if (!size || size != memory->Size() || (size | memory->Address()) % 4096 || !config.sb_efficiency ||
            required > size / config.sb_efficiency) {
            return result::svc::kInvalidSize;
        }
        if (!client_.Memory().Access(memory->Address(), size, MemoryPermission::None)) {
            return result::svc::kInvalidCurrentMemory;
        }
        if (!registrations_->active.insert(&client_).second) {
            return result::svc::kInvalidState;
        }
        memory_ = std::move(memory);
        error = 0;
        return kSuccess;
    }

    Result StartMonitoring(ipc::ProcessId pid) override {
        const std::scoped_lock lock{mutex_, registrations_->mutex};
        if (memory_ || monitor_ || pid.value != client_.Info().id ||
            !registrations_->active.contains(&client_)) {
            return result::svc::kInvalidState;
        }
        monitor_ = Ref<Process>{&client_};
        return kSuccess;
    }

    Result Socket(i32 domain, i32 type, i32 protocol, i32& ret, u32& error) override {
        const std::scoped_lock lock{mutex_};
        if (!memory_) {
            return result::svc::kInvalidState;
        }
        if (domain != kInet) {
            return Reply(ret, error, Error::Family);
        }
        if (type != kDatagram) {
            return Reply(ret, error, type == kRaw || type == kSeqPacket ? Error::Invalid : Error::Protocol);
        }
        if (protocol != 0 && protocol != kUdp) {
            return Reply(ret, error, Error::Protocol);
        }
        for (size_t i = 0; i < sockets_.size(); ++i) {
            if (!sockets_[i]) {
                sockets_[i].emplace();
                return Reply(ret, error, Error::None, static_cast<i32>(i));
            }
        }
        return Reply(ret, error, Error::TooManyFiles);
    }

    Result Close(i32 fd, i32& ret, u32& error) override {
        const std::scoped_lock lock{mutex_};
        if (!Find(fd)) {
            return Reply(ret, error, Error::BadFd);
        }
        sockets_[static_cast<size_t>(fd)].reset();
        return Reply(ret, error);
    }

    Result Bind(i32 fd, ipc::InBuffer<u8> input, i32& ret, u32& error) override {
        const std::scoped_lock lock{mutex_};
        auto* socket = Find(fd);
        if (!socket) {
            return Reply(ret, error, Error::BadFd);
        }
        if (input.Count() < 8 || socket->address[2] || socket->address[3]) {
            return Reply(ret, error, Error::Invalid);
        }
        Address address{};
        std::copy_n(input.Bytes().begin(), 8, address.begin());
        address[0] = 16;
        if (address[1] != kInet) {
            return Reply(ret, error, Error::Family);
        }
        if (address[4] != 127 && (address[4] || address[5] || address[6] || address[7])) {
            return Reply(ret, error, Error::NotAvailable);
        }
        if (!address[2] && !address[3]) {
            for (u32 port = 49152; port <= 65535; ++port) {
                address[2] = static_cast<u8>(port >> 8);
                address[3] = static_cast<u8>(port);
                if (!InUse(address)) {
                    break;
                }
            }
        }
        if (InUse(address)) {
            return Reply(ret, error, Error::InUse);
        }
        socket->address = address;
        return Reply(ret, error);
    }

    Result GetSockName(i32 fd, ipc::OutBuffer<u8> output, i32& ret, u32& error, u32& length) override {
        const std::scoped_lock lock{mutex_};
        const auto* socket = Find(fd);
        if (!socket) {
            return Reply(ret, error, Error::BadFd);
        }
        length = static_cast<u32>(output.WriteAll(socket->address));
        return Reply(ret, error);
    }

    Result SetSockOpt(i32 fd, i32 level, i32 name, ipc::InBuffer<u8> value, i32& ret, u32& error) override {
        const std::scoped_lock lock{mutex_};
        auto* socket = Find(fd);
        if (!socket) {
            return Reply(ret, error, Error::BadFd);
        }
        auto* timeout = socket->Timeout(level, name);
        if (!timeout) {
            return Reply(ret, error, Error::NoOption);
        }
        Timeval input{};
        if (value.Count() < sizeof(input)) {
            return Reply(ret, error, Error::Invalid);
        }
        std::memcpy(&input, value.Bytes().data(), sizeof(input));
        if (input.seconds < 0 || input.microseconds < 0 || input.microseconds >= 1000000) {
            return Reply(ret, error, Error::Domain);
        }
        *timeout = input;
        return Reply(ret, error);
    }

    Result GetSockOpt(i32 fd, i32 level, i32 name, ipc::OutBuffer<u8> value, i32& ret, u32& error,
                      u32& length) override {
        const std::scoped_lock lock{mutex_};
        auto* socket = Find(fd);
        if (!socket) {
            return Reply(ret, error, Error::BadFd);
        }
        const auto* timeout = socket->Timeout(level, name);
        if (!timeout) {
            return Reply(ret, error, Error::NoOption);
        }
        length = static_cast<u32>(value.WriteAll(std::bit_cast<std::array<u8, sizeof(Timeval)>>(*timeout)));
        return Reply(ret, error);
    }

private:
    Datagram* Find(i32 fd) {
        const auto index = static_cast<size_t>(fd);
        return index < sockets_.size() && sockets_[index] ? &*sockets_[index] : nullptr;
    }
    bool InUse(const Address& address) const {
        return std::ranges::any_of(sockets_, [&](const auto& entry) {
            if (!entry) {
                return false;
            }
            const auto& bound = entry->address;
            return bound[2] == address[2] && bound[3] == address[3] &&
                   (!bound[4] || !address[4] || bound == address);
        });
    }

    Process& client_;
    const std::shared_ptr<Registrations> registrations_;
    std::mutex mutex_;
    Ref<TransferMemory> memory_;
    Ref<Process> monitor_;
    std::array<std::optional<Datagram>, 128> sockets_{};
};
} // namespace

void RegisterBsd(ServiceRegistry& registry) {
    auto info = Client::kInfo;
    constexpr std::array<std::string_view, 1> names{"bsd:u"};
    info.services = names;
    registry.Register(info, [registrations = std::make_shared<Registrations>()](Process& client) {
        return std::make_shared<Client>(client, registrations);
    });
}
} // namespace lichii::os::service::network
