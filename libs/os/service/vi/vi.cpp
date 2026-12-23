// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 yuzu Emulator Project (GPL-2.0-or-later)
// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2010 The Android Open Source Project
// Display and parcel behaviour from ScarletNX src/nx/hle/services/vi.c at e1ceb819bd2b48d1.
#include "os/service/vi/register.hpp"

#include <limits>

#include "base/unimplemented.hpp"
#include "os/service/vi/vi.results.hpp"
#include "os/service/vi/vi.swipc.hpp"

namespace lichii::os::service::vi {
namespace {

namespace sf = nn::visrv::sf;
using nns::hosbinder::IHOSBinderDriver;
using result::vi::kNotFound;
using result::vi::kOperationFailed;
using Output = ipc::OutBuffer<u8>;

constexpr u64 kFirstViLayer = 0x10000;
constexpr u32 kWidth = 1280;
constexpr u32 kHeight = 720;
constexpr std::array<u64, 5> kScalingModes{3, 0, 1, 2, 4};

bool Default(const nn::vi::DisplayName& name) {
    return std::memcmp(name.bytes.data(), "Default", 8) == 0;
}

struct Connection;
enum class Source { Applet, Manager, Stray };

struct Layer {
    const Connection* owner;
    Source source;
    u64 aruid;
    i32 binder = 0;
    u32 scaling = 0;
    std::array<i32, 2> refs{};
    u32 api = 0;
    Ref<Event> available = MakeRef<Event>();
    Ref<Event> presenting = MakeRef<Event>();
};

struct Screen final : Display {
    std::optional<Window> FindWindow(i32 binder) const override {
        const std::scoped_lock lock{mutex};
        for (const auto& [id, layer] : layers) {
            if (binder > 0 && layer.binder == binder) {
                return Window{id, binder, layer.scaling};
            }
        }
        return std::nullopt;
    }

    bool Presented(i32 binder) override {
        const std::scoped_lock lock{mutex};
        for (auto& [id, layer] : layers) {
            if (binder > 0 && layer.binder == binder) {
                layer.presenting->Signal();
                layer.available->Signal();
                return true;
            }
        }
        return false;
    }

    void Vsync() override { vsync->Signal(); }

    mutable std::mutex mutex;
    std::map<u64, Layer> layers;
    u64 next_id = kFirstViLayer;
    i32 next_binder = 1;
    Ref<Event> vsync = MakeRef<Event>();
    Ref<Event> hotplug = MakeRef<Event>();
    Ref<Event> mode_changed = MakeRef<Event>();
};

struct Connection {
    explicit Connection(std::shared_ptr<Screen> display) : screen(std::move(display)) {}
    ~Connection() {
        const std::scoped_lock lock{screen->mutex};
        Release();
    }

    void Release() {
        std::erase_if(screen->layers, [this](const auto& entry) {
            if (entry.second.owner != this) {
                return false;
            }
            entry.second.available->Signal();
            return true;
        });
    }

    Layer* Find(u64 id) {
        const auto it = screen->layers.find(id);
        return it != screen->layers.end() && it->second.owner == this ? &it->second : nullptr;
    }

    Layer* Binder(i32 binder) {
        for (auto& [id, layer] : screen->layers) {
            if (binder > 0 && layer.owner == this && layer.binder == binder) {
                return &layer;
            }
        }
        return nullptr;
    }

    Result Open(u64& id, u64 aruid, Output output, i64& size, bool stray) {
        const std::scoped_lock lock{screen->mutex};
        constexpr std::size_t kParcelSize = 0x3c;
        if (!opens || output.Count() < kParcelSize ||
            screen->next_binder == std::numeric_limits<i32>::max()) {
            return kOperationFailed;
        }
        if (stray) {
            id = screen->next_id++;
        }
        auto* layer = Find(id);
        if (!layer) {
            if (!id || (!stray && id >= kFirstViLayer) || screen->layers.contains(id) ||
                screen->layers.size() >= 8) {
                return kOperationFailed;
            }
            layer = &screen->layers.emplace(id, Layer{this, stray ? Source::Stray : Source::Applet, aruid})
                         .first->second;
        } else if (layer->source == Source::Stray || layer->aruid != aruid) {
            return kOperationFailed;
        }
        if (!layer->binder) {
            layer->binder = screen->next_binder++;
            layer->available->Signal();
        }
        std::array<u32, kParcelSize / 4> parcel{0x28, 0x10, 4, 0x38, 2, 1, static_cast<u32>(layer->binder)};
        std::memcpy(&parcel[10], "dispdrv", 8);
        std::memcpy(output.Bytes().data(), parcel.data(), kParcelSize);
        size = kParcelSize;
        return kSuccess;
    }

    Result Close(u64 id, Source source) {
        const std::scoped_lock lock{screen->mutex};
        auto* layer = Find(id);
        if (!layer) {
            return kNotFound;
        }
        if (source == Source::Applet && layer->source == Source::Manager && layer->binder) {
            layer->available->Signal();
            layer->binder = 0;
            layer->refs = {};
            layer->api = 0;
            layer->available = MakeRef<Event>();
            return kSuccess;
        }
        if (layer->source != source) {
            return kNotFound;
        }
        layer->available->Signal();
        screen->layers.erase(id);
        return kSuccess;
    }

    std::shared_ptr<Screen> screen;
    u32 opens = 0;
};

class Relay final : public IHOSBinderDriver {
public:
    explicit Relay(std::shared_ptr<Connection> session) : session_(std::move(session)) {}

    Result AdjustRefcount(i32 binder, i32 change, i32 type) override {
        const std::scoped_lock lock{session_->screen->mutex};
        auto* layer = session_->Binder(binder);
        if (!layer || (type != 0 && type != 1)) {
            return kNotFound;
        }
        auto& refs = layer->refs[static_cast<u32>(type)];
        const i64 next = static_cast<i64>(refs) + change;
        if (next < 0 || next > std::numeric_limits<i32>::max()) {
            return kOperationFailed;
        }
        refs = static_cast<i32>(next);
        return kSuccess;
    }

    Result GetNativeHandle(i32 binder, u32 type, Ref<Event>& event) override {
        const std::scoped_lock lock{session_->screen->mutex};
        auto* layer = session_->Binder(binder);
        if (!layer || type != 0xf) {
            return kNotFound;
        }
        event = layer->available;
        return kSuccess;
    }

    Result TransactParcel(i32 binder, u32 code, ipc::InBuffer<u8> input, Output output, u32) override {
        constexpr char16_t kToken[] = u"android.gui.IGraphicBufferProducer";
        constexpr u32 kTokenBytes = (sizeof(kToken) + 3) & ~3u;
        constexpr u32 kArgs = 8 + kTokenBytes;
        constexpr u32 kConnect = 10;
        constexpr u32 kDisconnect = 11;
        if (code != kConnect && code != kDisconnect) {
            Unimplemented("nns::hosbinder::IHOSBinderDriver::TransactParcel");
            return kOperationFailed;
        }
        const bool connect = code == kConnect;
        const u32 payload = kArgs + (connect ? 12 : 4);
        const u32 reply = connect ? 20 : 4;
        if (input.Count() < 16 + payload || output.Count() < 16 + reply) {
            return kOperationFailed;
        }
        std::array<u32, (16 + kArgs + 12) / 4> request{};
        std::memcpy(request.data(), input.Bytes().data(), 16 + payload);
        if (request[0] != payload || request[1] != 16 || request[2] || request[5] != std::size(kToken) - 1 ||
            std::memcmp(&request[6], kToken, sizeof(kToken)) != 0) {
            return kOperationFailed;
        }
        const auto* args = &request[4 + kArgs / 4];
        const std::scoped_lock lock{session_->screen->mutex};
        auto* layer = session_->Binder(binder);
        if (!layer) {
            return kNotFound;
        }
        constexpr u32 kBadValue = static_cast<u32>(-22);
        std::array<u32, 9> response{reply, 16, 0, 16 + reply};
        if (connect) {
            response[4] = kWidth;
            response[5] = kHeight;
            if (args[0] || !args[1] || args[1] > 4 || layer->api) {
                response[8] = kBadValue;
            } else {
                layer->api = args[1];
            }
        } else if (!layer->api || layer->api != args[0]) {
            response[4] = kBadValue;
        } else {
            layer->api = 0;
        }
        std::memcpy(output.Bytes().data(), response.data(), 16 + reply);
        return kSuccess;
    }

    Result TransactParcelAuto(i32 binder, u32 code, ipc::InBuffer<u8> input, Output output,
                              u32 flags) override {
        return TransactParcel(binder, code, input, output, flags);
    }

private:
    std::shared_ptr<Connection> session_;
};

class System final : public sf::ISystemDisplayService {
public:
    Result GetZOrderCountMin(u64 display, i64& count) override {
        count = 1;
        return display ? kNotFound : kSuccess;
    }
    Result GetZOrderCountMax(u64 display, i64& count) override {
        count = 255;
        return display ? kNotFound : kSuccess;
    }
    Result GetDisplayLogicalResolution(u64 display, i32& width, i32& height) override {
        width = 1920;
        height = 1080;
        return display ? kNotFound : kSuccess;
    }
    Result GetDisplayMode(u64 display, nn::vi::DisplayModeInfo& mode) override {
        mode = {kWidth, kHeight, 60.0f, 0};
        return display ? kNotFound : kSuccess;
    }
};

class Manager final : public sf::IManagerDisplayService {
public:
    explicit Manager(std::shared_ptr<Connection> session) : session_(std::move(session)) {}

    Result CreateManagedLayer(u32, u64 display, u64 aruid, u64& id) override {
        auto& screen = *session_->screen;
        const std::scoped_lock lock{screen.mutex};
        if (display || !session_->opens || screen.layers.size() >= 8) {
            return kOperationFailed;
        }
        id = screen.next_id++;
        screen.layers.emplace(id, Layer{session_.get(), Source::Manager, aruid});
        return kSuccess;
    }
    Result DestroyManagedLayer(u64 id) override { return session_->Close(id, Source::Manager); }
    Result CreateStrayLayer(u32, u64 display, Output out, u64& id, i64& size) override {
        return display ? kNotFound : session_->Open(id, 0, out, size, true);
    }
    Result AcquireLayerTexturePresentingEvent(u64 id, Ref<Event>& event) override {
        const std::scoped_lock lock{session_->screen->mutex};
        auto* layer = session_->Find(id);
        if (!layer) {
            return kNotFound;
        }
        event = layer->presenting;
        return kSuccess;
    }
    Result GetDisplayHotplugEvent(u64 display, Ref<Event>& event) override {
        event = session_->screen->hotplug;
        return display ? kNotFound : kSuccess;
    }
    Result GetDisplayModeChangedEvent(u64 display, Ref<Event>& event) override {
        event = session_->screen->mode_changed;
        return display ? kNotFound : kSuccess;
    }

private:
    std::shared_ptr<Connection> session_;
};

class Application final : public sf::IApplicationDisplayService {
public:
    explicit Application(std::shared_ptr<Screen> screen)
        : session_(std::make_shared<Connection>(std::move(screen))) {}

    Result GetRelayService(std::shared_ptr<IHOSBinderDriver>& service) override {
        service = std::make_shared<Relay>(session_);
        return kSuccess;
    }
    Result GetIndirectDisplayTransactionService(std::shared_ptr<IHOSBinderDriver>& service) override {
        return GetRelayService(service);
    }
    Result GetManagerDisplayService(std::shared_ptr<sf::IManagerDisplayService>& service) override {
        service = std::make_shared<Manager>(session_);
        return kSuccess;
    }
    Result GetSystemDisplayService(std::shared_ptr<sf::ISystemDisplayService>& service) override {
        service = std::make_shared<System>();
        return kSuccess;
    }
    Result ListDisplays(ipc::OutBuffer<nn::vi::DisplayInfo> out, i64& count) override {
        nn::vi::DisplayInfo info{};
        std::memcpy(info.bytes.data(), "Default", 8);
        info.bytes[0x40] = 1;
        constexpr std::array<u64, 3> kProperties{1, 1920, 1080};
        std::memcpy(info.bytes.data() + 0x48, kProperties.data(), sizeof(kProperties));
        count = out.Write(info) ? 1 : 0;
        return kSuccess;
    }
    Result OpenDisplay(const nn::vi::DisplayName& name, u64& display) override {
        return Default(name) ? OpenDefaultDisplay(display) : kOperationFailed;
    }
    Result OpenDefaultDisplay(u64& display) override {
        const std::scoped_lock lock{session_->screen->mutex};
        if (session_->opens == std::numeric_limits<u32>::max()) {
            return kOperationFailed;
        }
        ++session_->opens;
        display = 0;
        return kSuccess;
    }
    Result CloseDisplay(u64 display) override {
        const std::scoped_lock lock{session_->screen->mutex};
        if (display || !session_->opens) {
            return kNotFound;
        }
        if (!--session_->opens) {
            session_->Release();
        }
        return kSuccess;
    }
    Result GetDisplayResolution(u64 display, i64& width, i64& height) override {
        width = kWidth;
        height = kHeight;
        return display ? kNotFound : kSuccess;
    }
    Result OpenLayer(const nn::vi::DisplayName& name, u64 id, ipc::AppletResourceUserId aruid, Output out,
                     i64& size) override {
        return Default(name) ? session_->Open(id, aruid.value, out, size, false) : kOperationFailed;
    }
    Result CloseLayer(u64 id) override { return session_->Close(id, Source::Applet); }
    Result CreateStrayLayer(u32, u64 display, Output out, u64& id, i64& size) override {
        return display ? kNotFound : session_->Open(id, 0, out, size, true);
    }
    Result DestroyStrayLayer(u64 id) override { return session_->Close(id, Source::Stray); }
    Result SetLayerScalingMode(u32 mode, u64 id) override {
        const std::scoped_lock lock{session_->screen->mutex};
        auto* layer = session_->Find(id);
        if (!layer || mode >= kScalingModes.size()) {
            return kOperationFailed;
        }
        layer->scaling = mode;
        return kSuccess;
    }
    Result ConvertScalingMode(u32 mode, u64& converted) override {
        if (mode >= kScalingModes.size()) {
            return kOperationFailed;
        }
        converted = kScalingModes[mode];
        return kSuccess;
    }
    Result GetIndirectLayerImageRequiredMemoryInfo(i64 width, i64 height, i64& size,
                                                   i64& alignment) override {
        constexpr i64 kBlock = 0x20000;
        if (width <= 0 || height <= 0 ||
            width > (std::numeric_limits<i64>::max() - kBlock + 1) / 4 / height) {
            return kOperationFailed;
        }
        size = (width * height * 4 + kBlock - 1) / kBlock * kBlock;
        alignment = 0x1000;
        return kSuccess;
    }
    Result GetDisplayVsyncEvent(u64 display, Ref<Event>& event) override {
        event = session_->screen->vsync;
        return display ? kNotFound : kSuccess;
    }
    Result GetDisplayVsyncEventForDebug(u64 display, Ref<Event>& event) override {
        return GetDisplayVsyncEvent(display, event);
    }

private:
    std::shared_ptr<Connection> session_;
};

using App = std::shared_ptr<sf::IApplicationDisplayService>;

template <typename Interface>
class Root : public Interface {
public:
    explicit Root(std::shared_ptr<Screen> screen) : screen_(std::move(screen)) {}
    Result GetDisplayService(u32, App& service) override {
        service = std::make_shared<Application>(screen_);
        return kSuccess;
    }

private:
    std::shared_ptr<Screen> screen_;
};

class UserRoot final : public Root<sf::IApplicationRootService> {
public:
    using Root::Root;
    Result GetDisplayServiceWithWorkaround(u32 policy, App& service) override {
        return GetDisplayService(policy, service);
    }
};

template <typename Interface>
class ProxyRoot final : public Root<Interface> {
public:
    using Root<Interface>::Root;
    Result GetDisplayServiceWithProxyNameExchange(const nn::vi::ProxyName&, u32 policy,
                                                  App& service) override {
        return this->GetDisplayService(policy, service);
    }
};

} // namespace

std::shared_ptr<Display> Register(ServiceRegistry& registry) {
    auto screen = std::make_shared<Screen>();
    using SystemRoot = ProxyRoot<sf::ISystemRootService>;
    using ManagerRoot = ProxyRoot<sf::IManagerRootService>;
    registry.Register(UserRoot::kInfo, [screen](Process&) { return std::make_shared<UserRoot>(screen); });
    registry.Register(SystemRoot::kInfo, [screen](Process&) { return std::make_shared<SystemRoot>(screen); });
    registry.Register(ManagerRoot::kInfo,
                      [screen](Process&) { return std::make_shared<ManagerRoot>(screen); });
    return screen;
}

} // namespace lichii::os::service::vi
