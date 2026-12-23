// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018, 2019, 2020, 2022, 2023 yuzu Emulator Project (GPL-2.0-or-later)
// ScarletNX src/nx/hle/services/misc.c and src/common/utilities/common.c at
// e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/service/aoc/register.hpp"

#include "os/kernel/kernel.results.hpp"
#include "os/service/am/am.results.hpp"
#include "os/service/aoc/aoc.swipc.hpp"

namespace lichii::os::service::aoc {
namespace {

class Content final : public nn::aocsrv::detail::IAddOnContentManager {
public:
    Content(const ProcessInfo& client, std::shared_ptr<const std::vector<i32>> mounted)
        : pid_(client.id), base_id_((client.program_id & ~u64{0x1fff}) + 0x1000),
          mounted_(std::move(mounted)) {}

    Result CountAddOnContent(ipc::ProcessId pid, i32& count) override {
        if (const auto status = CheckAddOnContentMountStatus(pid); !status.Ok()) {
            return status;
        }
        count = static_cast<i32>(mounted_->size());
        return kSuccess;
    }
    Result ListAddOnContent(i32 offset, i32 count, ipc::ProcessId pid, ipc::OutBuffer<i32> indices,
                            i32& written) override {
        if (const auto status = CheckAddOnContentMountStatus(pid); !status.Ok()) {
            return status;
        }
        if (static_cast<u32>(offset) > mounted_->size()) {
            return result::am::kTitleIdNotFound;
        }
        if (count < 0) {
            return result::svc::kOutOfRange;
        }
        auto available = std::span{*mounted_}.subspan(static_cast<u32>(offset));
        written = static_cast<i32>(indices.WriteAll(
            available.first(std::min<std::size_t>(static_cast<u32>(count), available.size()))));
        return kSuccess;
    }
    Result GetAddOnContentBaseId(ipc::ProcessId pid, u64& base_id) override {
        if (pid.value != pid_) {
            return result::svc::kInvalidState;
        }
        base_id = base_id_;
        return kSuccess;
    }
    Result PrepareAddOnContent(i32 index, ipc::ProcessId pid) override {
        if (index < 1 || index > 2047) {
            return result::svc::kOutOfRange;
        }
        return CheckAddOnContentMountStatus(pid);
    }
    Result CheckAddOnContentMountStatus(ipc::ProcessId pid) override {
        return pid.value == pid_ && std::ranges::all_of(*mounted_, [](i32 index) { return index >= 0; })
                   ? kSuccess
                   : result::svc::kInvalidState;
    }

private:
    const u64 pid_;
    const u64 base_id_;
    std::shared_ptr<const std::vector<i32>> mounted_;
};

} // namespace

void Register(ServiceRegistry& registry, std::vector<i32> mounted) {
    std::ranges::sort(mounted);
    mounted.erase(std::unique(mounted.begin(), mounted.end()), mounted.end());
    auto list = std::make_shared<const std::vector<i32>>(std::move(mounted));
    registry.Register(Content::kInfo,
                      [list](Process& client) { return std::make_shared<Content>(client.Info(), list); });
}

} // namespace lichii::os::service::aoc
