// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018, 2019, 2020, 2022, 2023 yuzu Emulator Project (GPL-2.0-or-later)
// CPU boost configurations: ScarletNX src/nx/hle/services/misc.c at e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/service/am/register.hpp"

#include <atomic>

#include "os/kernel/kernel.results.hpp"
#include "os/service/am/am.results.hpp"
#include "os/service/am/library.hpp"
#include "os/service/apm/apm.swipc.hpp"

namespace lichii::os::service::am {
namespace {

using namespace nn::am::service;
using result::am::kNotAvailable;

class ReaderLock final : public ILockAccessor {
public:
    ReaderLock() { free_->Signal(); }

    Result GetEvent(Ref<Event>& event) override {
        event = free_;
        return kSuccess;
    }
    Result TryLock(bool return_handle, bool& acquired, Ref<Event>& event) override {
        const std::scoped_lock lock{mutex_};
        acquired = !std::exchange(held_, true);
        if (return_handle) {
            event = free_;
        }
        return kSuccess;
    }
    Result IsLocked(bool& locked) override {
        const std::scoped_lock lock{mutex_};
        locked = held_;
        return kSuccess;
    }
    Result Unlock() override {
        const std::scoped_lock lock{mutex_};
        held_ = false;
        free_->Signal();
        return kSuccess;
    }

private:
    std::mutex mutex_;
    bool held_ = false;
    const Ref<Event> free_ = MakeRef<Event>();
};

class CommonState final : public ICommonStateGetter {
public:
    CommonState(const ServiceRegistry& registry, Process& client)
        : apm_(std::dynamic_pointer_cast<nn::apm::IManager>(registry.Open("apm:am", client))) {}

    Result GetEventHandle(Ref<Event>& event) override {
        event = messages_;
        return kSuccess;
    }
    Result EnableStartupLogoDisappearedMessage() override {
        const std::scoped_lock lock{mutex_};
        logo_pending_ = true;
        messages_->Signal();
        return kSuccess;
    }
    Result ReceiveMessage(u32& message) override {
        const std::scoped_lock lock{mutex_};
        if (!std::exchange(logo_pending_, false)) {
            return result::am::kNoMessages;
        }
        message = 95;
        messages_->Clear();
        return kSuccess;
    }
    Result GetOperationMode(u8& mode) override {
        mode = 0;
        return kSuccess;
    }
    Result GetPerformanceMode(u32& mode) override {
        mode = 0;
        return kSuccess;
    }
    Result SetCpuBoostMode(u32 mode) override {
        constexpr std::array<u32, 3> kConfigurations{0x20003, 0x92220009, 0x9222000b};
        if (mode >= kConfigurations.size()) {
            return result::svc::kInvalidEnumValue;
        }
        if (!apm_) {
            return kNotAvailable;
        }
        std::shared_ptr<nn::apm::ISession> session;
        if (const auto result = apm_->OpenSession(session); !result.Ok()) {
            return result;
        }
        return session->SetPerformanceConfiguration(1, kConfigurations[mode]);
    }
    Result CancelCpuBoostMode() override { return SetCpuBoostMode(0); }
    Result GetCurrentFocusState(u8& state) override {
        state = 1;
        return kSuccess;
    }
    Result GetBootMode(u8& mode) override {
        mode = 0;
        return kSuccess;
    }
    Result IsInControllerFirmwareUpdateSection(bool& in_section) override {
        in_section = false;
        return kSuccess;
    }
    Result GetDefaultDisplayResolution(i32& width, i32& height) override {
        width = 1280;
        height = 720;
        return kSuccess;
    }
    Result GetSettingsPlatformRegion(u32& region) override {
        region = 1;
        return kSuccess;
    }
    Result GetHomeButtonReaderLockAccessor(std::shared_ptr<ILockAccessor>& accessor) override {
        return GetReaderLockAccessorEx(0, accessor);
    }
    Result GetReaderLockAccessorEx(u32 button, std::shared_ptr<ILockAccessor>& accessor) override {
        if (button != 0) {
            return kNotAvailable;
        }
        accessor = std::make_shared<ReaderLock>();
        return kSuccess;
    }
    Result IsVrModeEnabled(bool& enabled) override {
        enabled = vr_;
        return kSuccess;
    }
    Result SetVrModeEnabled(bool enabled) override {
        vr_ = enabled;
        return kSuccess;
    }
    Result BeginVrModeEx() override { return SetVrModeEnabled(true); }
    Result EndVrModeEx() override { return SetVrModeEnabled(false); }
    Result BeginVrMode3d() override {
        vr_3d_ = true;
        return kSuccess;
    }
    Result EndVrMode3d() override {
        vr_3d_ = false;
        return kSuccess;
    }
    Result IsVrModeEnabled3d(bool& enabled) override {
        enabled = vr_3d_;
        return kSuccess;
    }

private:
    const std::shared_ptr<nn::apm::IManager> apm_;
    std::mutex mutex_;
    const Ref<Event> messages_ = MakeRef<Event>();
    bool logo_pending_ = false;
    std::atomic<bool> vr_{false};
    std::atomic<bool> vr_3d_{false};
};

class Resources {
public:
    Resources(const ServiceRegistry& services, std::shared_ptr<applet::Frontend> ui)
        : registry(services), frontend(std::move(ui)) {
        LICHII_ASSERT(budget->SetLimit(LimitableResource::PhysicalMemory, 16 * 1024 * 1024));
    }

    Result AllocateLayers(u64& display, u64* recording = nullptr) {
        const std::scoped_lock lock{mutex_};
        constexpr u64 kFirstViLayer = 0x10000;
        const u64 count = recording ? 2 : 1;
        if (next_layer_ + count > kFirstViLayer) {
            return kNotAvailable;
        }
        display = next_layer_++;
        if (recording) {
            *recording = next_layer_++;
        }
        return kSuccess;
    }

    const Ref<ResourceLimit> budget = MakeRef<ResourceLimit>();
    const ServiceRegistry& registry;
    const std::shared_ptr<applet::Frontend> frontend;

private:
    std::mutex mutex_;
    u64 next_layer_ = 1;
};

class SelfController final : public ISelfController {
public:
    explicit SelfController(std::shared_ptr<Resources> resources) : resources_(std::move(resources)) {
        launchable_->Signal();
    }

    Result CreateManagedDisplayLayer(u64& layer_id) override { return resources_->AllocateLayers(layer_id); }
    Result CreateManagedDisplaySeparableLayer(u64& layer_id, u64& recording_layer_id) override {
        return resources_->AllocateLayers(layer_id, &recording_layer_id);
    }

    Result GetLibraryAppletLaunchableEvent(Ref<Event>& event) override {
        event = launchable_;
        return kSuccess;
    }
    Result GetAccumulatedSuspendedTickValue(u64& tick) override {
        tick = 0;
        return kSuccess;
    }
    Result GetAccumulatedSuspendedTickChangedEvent(Ref<Event>& event) override {
        event = suspended_;
        return kSuccess;
    }
    Result SetOperationModeChangedNotification(bool enabled) override {
        notify_operation_ = enabled;
        return kSuccess;
    }
    Result SetPerformanceModeChangedNotification(bool enabled) override {
        notify_performance_ = enabled;
        return kSuccess;
    }
    Result SetFocusHandlingMode(bool notify, bool background, bool suspend) override {
        const std::scoped_lock lock{mutex_};
        focus_ = Focus{notify, background, suspend};
        return kSuccess;
    }
    Result SetOutOfFocusSuspendingEnabled(bool enabled) override {
        suspend_unfocused_ = enabled;
        return kSuccess;
    }
    Result SetIdleTimeDetectionExtension(u32 extension) override {
        if (extension > 2) {
            return kNotAvailable;
        }
        idle_ = extension;
        return kSuccess;
    }
    Result GetIdleTimeDetectionExtension(u32& extension) override {
        extension = idle_;
        return kSuccess;
    }
    Result SetAutoSleepDisabled(bool disabled) override {
        sleep_disabled_ = disabled;
        return kSuccess;
    }
    Result IsAutoSleepDisabled(bool& disabled) override {
        disabled = sleep_disabled_;
        return kSuccess;
    }

private:
    struct Focus {
        bool notify, background, suspend;
    };
    const std::shared_ptr<Resources> resources_;
    const Ref<Event> launchable_ = MakeRef<Event>();
    const Ref<Event> suspended_ = MakeRef<Event>();
    std::atomic<bool> notify_operation_{false};
    std::atomic<bool> notify_performance_{false};
    std::mutex mutex_;
    Focus focus_{};
    std::atomic<bool> suspend_unfocused_{false};
    std::atomic<u32> idle_{0};
    std::atomic<bool> sleep_disabled_{false};
};

class WindowController final : public IWindowController {
public:
    explicit WindowController(u64 aruid) : aruid_(aruid) {}

    Result GetAppletResourceUserId(u64& aruid) override {
        aruid = aruid_;
        return kSuccess;
    }
    Result AcquireForegroundRights() override {
        foreground_ = true;
        return kSuccess;
    }
    Result ReleaseForegroundRights() override {
        foreground_ = false;
        return kSuccess;
    }

private:
    const u64 aruid_;
    std::atomic<bool> foreground_{false};
};

class AudioController final : public IAudioController {
public:
    Result SetExpectedMasterVolume(f32 main, f32 library) override {
        if (!Valid(main) || !Valid(library)) {
            return kNotAvailable;
        }
        const std::scoped_lock lock{mutex_};
        main_ = main;
        library_ = library;
        return kSuccess;
    }
    Result GetMainAppletExpectedMasterVolume(f32& volume) override {
        const std::scoped_lock lock{mutex_};
        volume = main_;
        return kSuccess;
    }
    Result GetLibraryAppletExpectedMasterVolume(f32& volume) override {
        const std::scoped_lock lock{mutex_};
        volume = library_;
        return kSuccess;
    }
    Result ChangeMainAppletMasterVolume(f32 volume, i64 fade_time_ns) override {
        if (!Valid(volume) || fade_time_ns != 0) {
            return kNotAvailable;
        }
        const std::scoped_lock lock{mutex_};
        main_ = volume;
        return kSuccess;
    }
    Result SetTransparentVolumeRate(f32 rate) override {
        if (!Valid(rate)) {
            return kNotAvailable;
        }
        const std::scoped_lock lock{mutex_};
        transparent_ = rate;
        return kSuccess;
    }

private:
    static bool Valid(f32 value) { return value >= 0 && value <= 1; }

    std::mutex mutex_;
    f32 main_ = 1;
    f32 library_ = 1;
    f32 transparent_ = 1;
};

class Functions final : public IApplicationFunctions {
public:
    Result NotifyRunning(bool& became_running) override {
        became_running = !running_.exchange(true);
        return kSuccess;
    }
    Result GetDesiredLanguage(nn::settings::LanguageCode& code) override {
        code = {{'e', 'n', '-', 'U', 'S'}};
        return kSuccess;
    }
    Result EnsureSaveData(const nn::account::Uid& uid, u64& required) override {
        const std::scoped_lock lock{mutex_};
        if (uid == nn::account::Uid{} || (user_ && *user_ != uid)) {
            return kNotAvailable;
        }
        user_ = uid;
        required = 0;
        return kSuccess;
    }
    Result ExtendSaveData(u8 type, const nn::account::Uid& uid, i64 normal, i64 journal,
                          i64& required) override {
        const std::scoped_lock lock{mutex_};
        if (type != 1 || user_ != uid || normal < normal_ || journal < journal_) {
            return kNotAvailable;
        }
        normal_ = normal;
        journal_ = journal;
        required = 0;
        return kSuccess;
    }
    Result GetSaveDataSize(u8 type, const nn::account::Uid& uid, i64& normal, i64& journal) override {
        const std::scoped_lock lock{mutex_};
        if (type != 1 || user_ != uid) {
            return kNotAvailable;
        }
        normal = normal_;
        journal = journal_;
        return kSuccess;
    }
    Result GetPreviousProgramIndex(i32& index) override {
        index = -1;
        return kSuccess;
    }
    Result UnpopToUserChannel(std::shared_ptr<IStorage> storage) override {
        const std::scoped_lock lock{mutex_};
        if (channel_.size() == 8) {
            return kNotAvailable;
        }
        channel_.push_back(std::move(storage));
        return kSuccess;
    }
    Result PopLaunchParameter(u32 kind, std::shared_ptr<IStorage>& storage) override {
        const std::scoped_lock lock{mutex_};
        if (kind != 1 || channel_.empty()) {
            return kNotAvailable;
        }
        storage = std::move(channel_.back());
        channel_.pop_back();
        return kSuccess;
    }
    Result ClearUserChannel() override {
        const std::scoped_lock lock{mutex_};
        channel_.clear();
        return kSuccess;
    }
    Result GetGpuErrorDetectedSystemEvent(Ref<Event>& event) override {
        event = gpu_error_;
        return kSuccess;
    }
    Result GetFriendInvitationStorageChannelEvent(Ref<Event>& event) override {
        event = invitation_;
        return kSuccess;
    }
    Result GetNotificationStorageChannelEvent(Ref<Event>& event) override {
        event = notification_;
        return kSuccess;
    }
    Result GetHealthWarningDisappearedSystemEvent(Ref<Event>& event) override {
        event = health_;
        return kSuccess;
    }
    Result TryPopFromFriendInvitationStorageChannel(std::shared_ptr<IStorage>&) override {
        return kNotAvailable;
    }
    Result TryPopFromNotificationStorageChannel(std::shared_ptr<IStorage>&) override { return kNotAvailable; }

private:
    std::atomic<bool> running_{false};
    const Ref<Event> gpu_error_ = MakeRef<Event>();
    const Ref<Event> invitation_ = MakeRef<Event>();
    const Ref<Event> notification_ = MakeRef<Event>();
    const Ref<Event> health_ = MakeRef<Event>();
    std::mutex mutex_;
    std::vector<std::shared_ptr<IStorage>> channel_;
    std::optional<nn::account::Uid> user_;
    i64 normal_ = 0;
    i64 journal_ = 0;
};

class Proxy final : public IApplicationProxy {
public:
    Proxy(Process& client, const std::shared_ptr<Resources>& resources)
        : common_(std::make_shared<CommonState>(resources->registry, client)),
          self_(std::make_shared<SelfController>(resources)),
          window_(std::make_shared<WindowController>(client.Info().id)),
          creator_(MakeCreator(client, resources->budget, resources->frontend)) {}

    Result GetApplicationFunctions(std::shared_ptr<IApplicationFunctions>& functions) override {
        functions = functions_;
        return kSuccess;
    }
    Result GetLibraryAppletCreator(std::shared_ptr<ILibraryAppletCreator>& creator) override {
        creator = creator_;
        return kSuccess;
    }
    Result GetCommonStateGetter(std::shared_ptr<ICommonStateGetter>& getter) override {
        getter = common_;
        return kSuccess;
    }
    Result GetSelfController(std::shared_ptr<ISelfController>& controller) override {
        controller = self_;
        return kSuccess;
    }
    Result GetWindowController(std::shared_ptr<IWindowController>& controller) override {
        controller = window_;
        return kSuccess;
    }
    Result GetAudioController(std::shared_ptr<IAudioController>& controller) override {
        controller = audio_;
        return kSuccess;
    }
    Result GetDisplayController(std::shared_ptr<IDisplayController>& controller) override {
        controller = std::make_shared<IDisplayController>();
        return kSuccess;
    }
    Result GetDebugFunctions(std::shared_ptr<IDebugFunctions>& functions) override {
        functions = std::make_shared<IDebugFunctions>();
        return kSuccess;
    }

private:
    const std::shared_ptr<Functions> functions_ = std::make_shared<Functions>();
    const std::shared_ptr<CommonState> common_;
    const std::shared_ptr<SelfController> self_;
    const std::shared_ptr<AudioController> audio_ = std::make_shared<AudioController>();
    const std::shared_ptr<WindowController> window_;
    const std::shared_ptr<ILibraryAppletCreator> creator_;
};

class Service final : public IApplicationProxyService {
public:
    Service(Process& client, const std::shared_ptr<Resources>& resources)
        : client_(client), proxy_(std::make_shared<Proxy>(client, resources)) {}

    Result OpenApplicationProxy(ipc::ProcessId pid, Ref<Process> process,
                                std::shared_ptr<IApplicationProxy>& proxy) override {
        if (process.Get() != &client_ || pid.value != client_.Info().id) {
            return result::svc::kInvalidHandle;
        }
        proxy = proxy_;
        return kSuccess;
    }
    Result OpenApplicationProxy2(u32, ipc::ProcessId pid, Ref<Process> process,
                                 std::shared_ptr<IApplicationProxy>& proxy) override {
        return OpenApplicationProxy(pid, std::move(process), proxy);
    }

private:
    Process& client_;
    const std::shared_ptr<Proxy> proxy_;
};

} // namespace

void Register(ServiceRegistry& registry, std::shared_ptr<applet::Frontend> frontend) {
    auto resources = std::make_shared<Resources>(registry, std::move(frontend));
    registry.Register(IApplicationProxyService::kInfo,
                      [resources](Process& client) { return std::make_shared<Service>(client, resources); });
}

} // namespace lichii::os::service::am
