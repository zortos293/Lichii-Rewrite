// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project (GPL-2.0-or-later)
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project (GPL-2.0-or-later)
// Command behavior adapted from ScarletNX e1ceb81 src/nx/hle/services/hid.c.
#include "os/service/hid/register.hpp"

#include <thread>

#include "os/input/sampler.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/hid/hid.results.hpp"
#include "os/service/hid/hid.swipc.hpp"

namespace lichii::os::service::hid {
namespace {

using ipc::AppletResourceUserId;
using nn::hid::IAppletResource;
using nn::hid::IHidServer;
constexpr std::size_t kMaxResources = 32;

std::optional<std::size_t> Slot(u32 id) {
    if (id < 8) {
        return id;
    }
    if (id == 0x20) {
        return 8;
    }
    if (id == 0x10) {
        return 9;
    }
    return std::nullopt;
}

class Resource final : public IAppletResource {
    Ref<SharedMemory> memory_;

public:
    explicit Resource(Ref<SharedMemory> memory) : memory_(std::move(memory)), sampler(*memory_) {}

    Result GetSharedMemoryHandle(Ref<SharedMemory>& memory) override {
        memory = memory_;
        return kSuccess;
    }

    input::Sampler sampler;
};

using Key = std::pair<u64, u64>;

class Resources {
public:
    explicit Resources(bool automatic) : automatic_(automatic) {}

    Result Open(Key key, std::shared_ptr<IAppletResource>& out) {
        const std::scoped_lock lock{mutex_};
        std::erase_if(resources_, [](const auto& item) { return item.second.expired(); });
        if (const auto found = resources_.find(key); found != resources_.end()) {
            out = found->second.lock();
            if (out) {
                return kSuccess;
            }
        }
        if (resources_.size() >= kMaxResources) {
            return result::hid::kAppletResourceOverflow;
        }
        auto memory = memory::CreateShared(input::Sampler::kSize, MemoryPermission::Read);
        if (!memory) {
            return result::svc::kOutOfMemory;
        }
        auto resource = std::make_shared<Resource>(std::move(memory));
        resource->sampler.Publish(latest_);
        resource->sampler.Publish(latest_);
        resources_[key] = resource;
        out = std::move(resource);
        if (automatic_ && !clock_.joinable()) {
            clock_ = std::jthread([this](std::stop_token stop) {
                while (!stop.stop_requested()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds{4});
                    Publish({});
                }
            });
        }
        return kSuccess;
    }

    Result With(Key key, auto action) {
        const std::scoped_lock lock{mutex_};
        const auto found = resources_.find(key);
        if (found != resources_.end()) {
            if (auto resource = found->second.lock()) {
                action(resource->sampler, latest_);
                return kSuccess;
            }
        }
        return result::hid::kAppletResourceNotInitialized;
    }

    void Publish(const input::Frame& frame) {
        const std::scoped_lock lock{mutex_};
        latest_ = frame;
        for (auto& [key, weak] : resources_) {
            if (auto resource = weak.lock()) {
                resource->sampler.Publish(frame);
            }
        }
    }

private:
    bool automatic_;
    std::mutex mutex_;
    std::map<Key, std::weak_ptr<Resource>> resources_;
    input::Frame latest_;
    std::jthread clock_;
};

class Server final : public IHidServer {
public:
    Server(std::shared_ptr<Resources> resources, u64 client)
        : resources_(std::move(resources)), client_(client) {}

    Result CreateAppletResource(AppletResourceUserId id,
                                std::shared_ptr<IAppletResource>& resource) override {
        return resources_->Open({client_, id.value}, resource);
    }

    Result ActivateTouchScreen(AppletResourceUserId id) override {
        return Configure(id, [](auto& sampler) { sampler.touch_active = true; });
    }

    Result SetSupportedNpadStyleSet(u32 styles, AppletResourceUserId id) override {
        return Configure(id, [styles](auto& sampler) { sampler.styles = styles & 0x1f; });
    }

    Result GetSupportedNpadStyleSet(AppletResourceUserId id, u32& styles) override {
        return resources_->With({client_, id.value},
                                [&](const auto& sampler, const auto&) { styles = sampler.styles; });
    }

    Result SetSupportedNpadIdType(AppletResourceUserId id, ipc::InBuffer<u32> ids) override {
        std::bitset<input::Sampler::kSlots> supported;
        if (ids.Bytes().size() % sizeof(u32) || !ids.Count() || ids.Count() > supported.size()) {
            return result::hid::kInvalidArraySize;
        }
        for (std::size_t i = 0; i < ids.Count(); ++i) {
            const auto slot = Slot(*ids.Read(i));
            if (!slot) {
                return result::hid::kInvalidNpadId;
            }
            supported.set(*slot);
        }
        return Configure(id, [&](auto& sampler) { sampler.ids = supported; });
    }

    Result ActivateNpad(AppletResourceUserId id) override {
        return Configure(id, [](auto& sampler) { sampler.active = true; });
    }

    Result ActivateNpadWithRevision(i32, AppletResourceUserId id) override { return ActivateNpad(id); }

    Result DeactivateNpad(AppletResourceUserId id) override {
        return Configure(id, [](auto& sampler) { sampler.active = false; });
    }

    Result AcquireNpadStyleSetUpdateEventHandle(u32 npad, AppletResourceUserId id, u64,
                                                Ref<Event>& event) override {
        const auto slot = Slot(npad);
        if (!slot) {
            return result::hid::kInvalidNpadId;
        }
        return resources_->With({client_, id.value},
                                [&](const auto& sampler, const auto&) { event = sampler.changes[*slot]; });
    }

    Result GetPlayerLedPattern(u32 id, u64& pattern) override {
        static constexpr std::array<u8, 8> kLeds{1, 3, 7, 15, 9, 5, 13, 6};
        pattern = id < kLeds.size() ? kLeds[id] : 0;
        return kSuccess;
    }

    Result SetNpadJoyHoldType(AppletResourceUserId id, i64 hold) override {
        if (hold != 0 && hold != 1) {
            return result::svc::kInvalidEnumValue;
        }
        return Configure(id, [hold](auto& sampler) { sampler.hold = static_cast<input::JoyHold>(hold); });
    }

    Result GetNpadJoyHoldType(AppletResourceUserId id, i64& hold) override {
        return resources_->With({client_, id.value}, [&](const auto& sampler, const auto&) {
            hold = std::to_underlying(sampler.hold);
        });
    }

private:
    Result Configure(AppletResourceUserId id, auto change) {
        return resources_->With({client_, id.value}, [&](auto& sampler, const auto& frame) {
            change(sampler);
            sampler.Publish(frame);
        });
    }

    std::shared_ptr<Resources> resources_;
    u64 client_;
};

void Install(ServiceRegistry& registry, const std::shared_ptr<Resources>& resources) {
    registry.Register(IHidServer::kInfo, [resources](Process& client) {
        return std::make_shared<Server>(resources, client.Info().id);
    });
}

} // namespace

void Register(ServiceRegistry& registry) {
    Install(registry, std::make_shared<Resources>(true));
}

input::Feed RegisterFeed(ServiceRegistry& registry) {
    auto resources = std::make_shared<Resources>(false);
    Install(registry, resources);
    return [resources](const input::Frame& frame) { resources->Publish(frame); };
}

} // namespace lichii::os::service::hid
