// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project (GPL-2.0-or-later)
// Profile and context behavior: ScarletNX src/nx/hle/services/acc.c at
// e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/service/acc/register.hpp"

#include <atomic>
#include <map>

#include "os/service/acc/acc.results.hpp"
#include "os/service/acc/acc.swipc.hpp"

namespace lichii::os::service::acc {
namespace {

using ipc::OutBuffer;
using ipc::ProcessId;
using nn::account::Uid;
using nn::account::baas::IManagerForApplication;
using nn::account::profile::IProfile;
using nn::account::profile::ProfileBase;
using nn::account::profile::UserData;
using namespace result::account;

constexpr Uid kPlayer{{1}};
constexpr ProfileBase kProfile{kPlayer, 0, {{'P', 'l', 'a', 'y', 'e', 'r'}}};
constexpr u8 kPicture[] = {
#embed "player.jpg"
};
static_assert(sizeof(kPicture) <= 0x20000);

class Profile final : public IProfile {
public:
    Result Get(OutBuffer<UserData> data, ProfileBase& base) override {
        if (!data.Write({})) {
            return kInvalidArrayLength;
        }
        return GetBase(base);
    }
    Result GetBase(ProfileBase& base) override {
        base = kProfile;
        return kSuccess;
    }
    Result GetImageSize(u32& size) override {
        size = sizeof(kPicture);
        return kSuccess;
    }
    Result LoadImage(OutBuffer<u8> image, u32& size) override {
        image.WriteAll(kPicture);
        return GetImageSize(size);
    }
};

struct Application {
    explicit Application(bool locked) : switch_locked(locked) {}
    const bool switch_locked;
    std::atomic<bool> stored{false};
    std::mutex mutex;
    std::vector<u8> thumbnail;
};

struct Applications {
    std::mutex mutex;
    std::map<u64, std::shared_ptr<Application>> by_program;
};

class Manager final : public IManagerForApplication {
public:
    explicit Manager(std::shared_ptr<Application> app) : app_(std::move(app)) {}

    Result CheckAvailability() override { return kMembershipRequired; }
    Result GetAccountId(u64&) override { return kMembershipRequired; }
    Result StoreOpenContext() override {
        app_->stored = true;
        return kSuccess;
    }

private:
    std::shared_ptr<Application> app_;
};

class Account final : public nn::account::IAccountServiceForApplication {
public:
    Account(u64 pid, std::shared_ptr<Application> app) : pid_(pid), app_(std::move(app)) {}

    Result GetUserCount(i32& count) override {
        count = 1;
        return kSuccess;
    }
    Result GetUserExistence(const Uid& uid, bool& exists) override {
        exists = uid == kPlayer;
        return kSuccess;
    }
    Result ListAllUsers(OutBuffer<Uid> users) override { return List(users, true); }
    Result ListOpenUsers(OutBuffer<Uid> users) override { return List(users, true); }
    Result ListQualifiedUsers(OutBuffer<Uid> users) override { return List(users, true); }
    Result ListOpenContextStoredUsers(OutBuffer<Uid> users) override { return List(users, app_->stored); }
    Result ListOpenContextStoredUsersOld(OutBuffer<Uid> users) override {
        return ListOpenContextStoredUsers(users);
    }
    Result GetLastOpenedUser(Uid& uid) override {
        uid = kPlayer;
        return kSuccess;
    }
    Result GetProfile(const Uid& uid, std::shared_ptr<IProfile>& profile) override {
        if (uid != kPlayer) {
            return kInvalidUserId;
        }
        profile = std::make_shared<Profile>();
        return kSuccess;
    }
    Result IsUserRegistrationRequestPermitted(ProcessId, bool& permitted) override {
        permitted = false;
        return kSuccess;
    }
    Result TrySelectUserWithoutInteraction(bool network_required, Uid& uid) override {
        uid = network_required ? Uid{} : kPlayer;
        return kSuccess;
    }
    Result TrySelectUserWithoutInteractionDeprecated(bool network_required, Uid& uid) override {
        return TrySelectUserWithoutInteraction(network_required, uid);
    }
    Result InitializeApplicationInfoV0(ProcessId pid) override { return InitializeApplicationInfo(pid); }
    Result InitializeApplicationInfoV2(ProcessId pid) override { return InitializeApplicationInfo(pid); }
    Result InitializeApplicationInfo(ProcessId pid) override {
        if (pid.value != pid_) {
            return kInvalidApplication;
        }
        initialized_ = true;
        return kSuccess;
    }
    Result IsUserAccountSwitchLocked(bool& locked) override {
        if (!initialized_) {
            return kInvalidApplication;
        }
        locked = app_->switch_locked;
        return kSuccess;
    }
    Result GetBaasAccountManagerForApplication(const Uid& uid,
                                               std::shared_ptr<IManagerForApplication>& manager) override {
        if (!initialized_) {
            return kInvalidApplication;
        }
        if (uid != kPlayer) {
            return kInvalidUserId;
        }
        manager = std::make_shared<Manager>(app_);
        return kSuccess;
    }
    Result LoadOpenContext(const Uid& uid, std::shared_ptr<IManagerForApplication>& manager) override {
        if (!app_->stored) {
            return kUserNotExist;
        }
        return GetBaasAccountManagerForApplication(uid, manager);
    }
    Result StoreSaveDataThumbnail(const Uid& uid, ipc::InBuffer<u8> image) override {
        if (uid != kPlayer) {
            return kInvalidUserId;
        }
        if (image.Count() != 0x24000) {
            return kInvalidArrayLength;
        }
        std::scoped_lock lock{app_->mutex};
        app_->thumbnail = image.ReadAll();
        return kSuccess;
    }
    Result ClearSaveDataThumbnail(const Uid& uid) override {
        if (uid != kPlayer) {
            return kInvalidUserId;
        }
        std::scoped_lock lock{app_->mutex};
        app_->thumbnail.clear();
        return kSuccess;
    }

private:
    static Result List(OutBuffer<Uid> users, bool include) {
        if (users.Count() == 0) {
            return kInvalidArrayLength;
        }
        std::ranges::fill(users.Bytes(), 0);
        if (include) {
            users.Write(kPlayer);
        }
        return kSuccess;
    }

    u64 pid_;
    std::shared_ptr<Application> app_;
    std::atomic<bool> initialized_{false};
};

} // namespace

void Register(ServiceRegistry& registry, bool switch_locked) {
    registry.Register(Account::kInfo,
                      [apps = std::make_shared<Applications>(), switch_locked](Process& client) {
                          std::scoped_lock lock{apps->mutex};
                          auto& app = apps->by_program[client.Info().program_id];
                          if (!app) {
                              app = std::make_shared<Application>(switch_locked);
                          }
                          return std::make_shared<Account>(client.Info().id, app);
                      });
}

} // namespace lichii::os::service::acc
