// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Lichii src/input_common/drivers/switch2_ble.cpp.

#include "host/input/bluetooth.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <format>

#include "base/log.hpp"
#include "host/input/switch2.hpp"

namespace lichii::input {
namespace {
using namespace std::chrono_literals;
using namespace switch2;

struct Report {
    Time at;
    std::array<u8, 63> bytes;
};

struct Inbox {
    std::mutex mutex;
    std::condition_variable_any available;
    std::deque<Report> reports;
    std::deque<Packet> replies;

    void Push(Bytes bytes, bool reply) {
        std::scoped_lock lock{mutex};
        if (reply) {
            if (bytes.size() < 8 || bytes.size() > 512 || replies.size() == 8) {
                return;
            }
            replies.emplace_back(bytes.begin(), bytes.end());
        } else {
            if (bytes.size() != 63) {
                return;
            }
            if (reports.size() == 64) {
                reports.pop_front();
            }
            auto& report = reports.emplace_back();
            report.at = Clock::now();
            std::ranges::copy(bytes, report.bytes.begin());
        }
        available.notify_one();
    }
};

bool Initialize(Kind kind, Gatt& gatt, const std::shared_ptr<Inbox>& inbox, Decoder& decoder,
                std::stop_token stop) {
    const auto notify = [weak = std::weak_ptr{inbox}](bool reply) {
        return [weak, reply](Bytes bytes) {
            if (auto queue = weak.lock()) {
                queue->Push(bytes, reply);
            }
        };
    };
    if (!gatt.Subscribe(notify(true), notify(false))) {
        return false;
    }
    const auto command = [&](Packet request) {
        if (stop.stop_requested() || !gatt.Write(Channel::Command, request)) {
            return false;
        }
        std::unique_lock lock{inbox->mutex};
        const auto deadline = Clock::now() + 3s;
        while (inbox->available.wait_until(lock, stop, deadline, [&] { return !inbox->replies.empty(); })) {
            const bool accepted = decoder.Reply(request, inbox->replies.front());
            inbox->replies.pop_front();
            if (accepted) {
                return true;
            }
            if (stop.stop_requested() || Clock::now() >= deadline) {
                break;
            }
        }
        return false;
    };
    for (auto address : kCalibration) {
        if (kind != Kind::Gamepad && (address == kCalibration[2] || address == kCalibration[4])) {
            continue;
        }
        if (!command(ReadFlash(address)) && !stop.stop_requested()) {
            Log(LogLevel::Warning, "input", "Using default Switch 2 calibration for block {:x}", address);
        }
    }
    return command(Features(kind, false)) && command(Features(kind, true));
}

#if defined(_WIN32) || defined(LICHII_BLUEZ)
struct Connections {
    struct Worker {
        std::atomic<bool> finished{};
        Time retry{};
        std::jthread thread;
    };
    std::mutex mutex;
    std::map<u64, Worker> workers;
    bool stopping{};

    void Offer(Hub& hub, u64 address, Kind kind) {
        std::scoped_lock lock{mutex};
        const auto now = Clock::now();
        std::erase_if(workers,
                      [now](const auto& item) { return item.second.finished && now >= item.second.retry; });
        if (stopping || workers.contains(address) || workers.size() >= 16) {
            return;
        }
        auto& worker = workers[address];
        worker.thread = std::jthread([&hub, &worker, address, kind](std::stop_token stop) {
            if (auto gatt = Connect(stop, address)) {
                RunController(hub, kind, address, *gatt, stop);
            }
            worker.retry = Clock::now() + 5s;
            worker.finished = true;
        });
    }
    void Stop() {
        std::scoped_lock lock{mutex};
        stopping = true;
        for (auto& [address, worker] : workers) {
            worker.thread.request_stop();
        }
        workers.clear();
    }
};
#endif
} // namespace

void RunController(Hub& hub, Kind kind, u64 address, Gatt& gatt, std::stop_token stop) {
    Decoder decoder{kind};
    auto inbox = std::make_shared<Inbox>();
    if (!Initialize(kind, gatt, inbox, decoder, stop)) {
        if (!stop.stop_requested()) {
            Log(LogLevel::Warning, "input", "Switch 2 notifications or feature commands failed");
        }
        return;
    }
    std::optional<Id> id;
    Output sent;
    u8 sequence{};
    auto last = Clock::now();
    auto next_output = last;
    std::deque<Report> batch;
    while (!stop.stop_requested() && gatt.Connected() && Clock::now() - last < 5s) {
        {
            std::unique_lock lock{inbox->mutex};
            inbox->available.wait_until(lock, stop, next_output, [&] { return !inbox->reports.empty(); });
            batch.swap(inbox->reports);
        }
        for (const auto& report : batch) {
            if (auto state = decoder.Input(report.bytes, report.at)) {
                if (!id) {
                    const auto* name = kind == Kind::Left    ? "Joy-Con 2 (L)"
                                       : kind == Kind::Right ? "Joy-Con 2 (R)"
                                                             : "Switch 2 Pro";
                    id = hub.Attach(kind, name, std::format("ble:{:012x}", address));
                }
                hub.Publish(*id, *state);
                last = report.at;
            }
        }
        batch.clear();
        const auto now = Clock::now();
        if (now < next_output) {
            continue;
        }
        next_output = now + 12ms;
        if (!id) {
            continue;
        }
        const auto out = hub.Requested(*id);
        if (!out) {
            break;
        }
        if (out->player != sent.player && gatt.Write(Channel::Command, Player(out->player))) {
            sent.player = out->player;
        }
        if (out->rumble != sent.rumble || !out->rumble[0].Silent() || !out->rumble[1].Silent()) {
            if (gatt.Write(Channel::Vibration, Vibration(kind, sequence++, *out))) {
                sent.rumble = out->rumble;
            }
        }
    }
    if (id) {
        hub.Detach(*id);
        if (!sent.rumble[0].Silent() || !sent.rumble[1].Silent()) {
            gatt.Write(Channel::Vibration, Vibration(kind, sequence, {}));
        }
    }
}

std::jthread StartBluetooth(Hub& hub) {
#if defined(_WIN32) || defined(LICHII_BLUEZ)
    return std::jthread([&hub](std::stop_token stop) {
        auto connections = std::make_shared<Connections>();
        Scan(stop, [weak = std::weak_ptr{connections}, &hub](u64 address, Bytes data) {
            if (const auto kind = Identify(data)) {
                if (auto active = weak.lock()) {
                    active->Offer(hub, address, *kind);
                }
            }
        });
        connections->Stop();
    });
#else
    static_cast<void>(hub);
    Log(LogLevel::Warning, "input", "No Bluetooth LE backend in this build");
    return {};
#endif
}

} // namespace lichii::input
