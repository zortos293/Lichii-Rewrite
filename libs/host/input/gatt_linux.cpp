#include "host/input/gatt.hpp"

#include <chrono>
#include <string>
#include <thread>

#include <gio/gio.h>

namespace lichii::input {
namespace {
using namespace std::chrono_literals;

struct Unref {
    void operator()(void* value) const { g_object_unref(value); }
    void operator()(GVariant* value) const { g_variant_unref(value); }
};
using Proxy = std::unique_ptr<GDBusProxy, Unref>;
using Variant = std::unique_ptr<GVariant, Unref>;

Variant Property(GDBusProxy* proxy, const char* key) {
    return Variant{g_dbus_proxy_get_cached_property(proxy, key)};
}

bool Flag(GDBusProxy* proxy, const char* key) {
    auto value = Property(proxy, key);
    return value && g_variant_get_boolean(value.get());
}

bool Call(GDBusProxy* proxy, const char* method, GVariant* args = nullptr) {
    return Variant{g_dbus_proxy_call_sync(proxy, method, args, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
                                          nullptr)} != nullptr;
}

std::span<const u8> Bytes(GVariant* value) {
    gsize size{};
    const auto* data = static_cast<const u8*>(g_variant_get_fixed_array(value, &size, 1));
    return {data, size};
}

class Bluez {
public:
    Bluez() {
        g_main_context_push_thread_default(context_);
        manager_.reset(g_dbus_object_manager_client_new_for_bus_sync(
            G_BUS_TYPE_SYSTEM, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START, "org.bluez", "/",
            nullptr, nullptr, nullptr, nullptr, nullptr));
    }
    ~Bluez() {
        manager_.reset();
        g_main_context_pop_thread_default(context_);
        g_main_context_unref(context_);
    }
    void Each(const char* interface, auto visit) {
        if (!manager_) {
            return;
        }
        GList* objects = g_dbus_object_manager_get_objects(manager_.get());
        for (GList* item = objects; item; item = item->next) {
            auto* object = static_cast<GDBusObject*>(item->data);
            if (auto* iface = g_dbus_object_get_interface(object, interface)) {
                visit(Proxy{G_DBUS_PROXY(iface)});
            }
        }
        g_list_free_full(objects, g_object_unref);
    }
    void Dispatch() {
        while (g_main_context_iteration(context_, false)) {
        }
    }
    void Start() {
        g_main_context_pop_thread_default(context_);
        dispatch_ = std::jthread([context = context_](std::stop_token stop) {
            std::stop_callback wake{stop, [context] { g_main_context_wakeup(context); }};
            while (!stop.stop_requested()) {
                g_main_context_iteration(context, true);
            }
        });
    }
    void Stop() {
        if (dispatch_.joinable()) {
            dispatch_ = {};
            g_main_context_push_thread_default(context_);
        }
    }

private:
    GMainContext* context_ = g_main_context_new();
    std::unique_ptr<GDBusObjectManager, Unref> manager_;
    std::jthread dispatch_;
};

u64 Address(GDBusProxy* device) {
    auto address = Property(device, "Address");
    if (!address) {
        return 0;
    }
    u64 result{};
    for (const char c : std::string_view{g_variant_get_string(address.get(), nullptr)}) {
        if (c != ':') {
            const auto digit = g_ascii_xdigit_value(c);
            if (digit < 0) {
                return 0;
            }
            result = (result << 4) | static_cast<u64>(digit);
        }
    }
    return result;
}

void Advertise(GDBusProxy* device, const Advertisement& found) {
    auto data = Property(device, "ManufacturerData");
    if (!data || !Property(device, "RSSI") || Flag(device, "Connected") || Flag(device, "Paired")) {
        return;
    }
    GVariantIter iter;
    g_variant_iter_init(&iter, data.get());
    guint16 company{};
    GVariant* payload{};
    while (g_variant_iter_next(&iter, "{qv}", &company, &payload)) {
        Variant value{payload};
        if (company == 0x0553 && g_variant_is_of_type(payload, G_VARIANT_TYPE_BYTESTRING)) {
            if (auto address = Address(device)) {
                found(address, Bytes(payload));
            }
        }
    }
}

void OnChange(GDBusProxy*, GVariant* changes, const gchar* const*, gpointer user) {
    Variant value{g_variant_lookup_value(changes, "Value", G_VARIANT_TYPE_BYTESTRING)};
    if (value) {
        (*static_cast<Notification*>(user))(Bytes(value.get()));
    }
}

struct Subscription {
    Proxy proxy;
    Notification notify;
    gulong signal{};

    bool Enable(Notification callback) {
        notify = std::move(callback);
        signal = g_signal_connect(proxy.get(), "g-properties-changed", G_CALLBACK(OnChange), &notify);
        return Call(proxy.get(), "StartNotify");
    }
    void Disable() {
        if (signal) {
            g_signal_handler_disconnect(proxy.get(), signal);
            Call(proxy.get(), "StopNotify");
        }
    }
};

class LinuxGatt final : public Gatt {
public:
    bool Open(std::stop_token stop, u64 address) {
        bus_.Each("org.bluez.Device1", [&](Proxy device) {
            if (Address(device.get()) == address && !Flag(device.get(), "Connected") &&
                !Flag(device.get(), "Paired")) {
                device_ = std::move(device);
            }
        });
        if (!device_ || stop.stop_requested() || !Call(device_.get(), "Connect")) {
            return false;
        }
        opened_ = true;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
            bus_.Dispatch();
            if (Flag(device_.get(), "ServicesResolved")) {
                const auto prefix = std::string{g_dbus_proxy_get_object_path(device_.get())} + "/";
                bus_.Each("org.bluez.GattCharacteristic1", [&](Proxy proxy) {
                    if (!std::string_view{g_dbus_proxy_get_object_path(proxy.get())}.starts_with(prefix)) {
                        return;
                    }
                    auto uuid = Property(proxy.get(), "UUID");
                    if (!uuid) {
                        return;
                    }
                    const std::string_view id{g_variant_get_string(uuid.get(), nullptr)};
                    if (id == "ab7de9be-89fe-49ad-828f-118f09df7fd2") {
                        input_.proxy = std::move(proxy);
                    } else if (id == "c765a961-d9d8-4d36-a20a-5315b111836a") {
                        response_.proxy = std::move(proxy);
                    } else if (id == "649d4ac9-8eb7-4e6c-af44-1ea54fe5f005") {
                        command_ = std::move(proxy);
                    } else if (id == "cc483f51-9258-427d-a939-630c31f72b05" ||
                               id == "289326cb-a471-485d-a8f4-240c14f18241" ||
                               id == "fa19b0fb-cd1f-46a7-84a1-bbb09e00c149") {
                        vibration_ = std::move(proxy);
                    }
                });
                if (command_ && response_.proxy && input_.proxy) {
                    return true;
                }
            }
            std::this_thread::sleep_for(20ms);
        }
        return false;
    }

    bool Subscribe(Notification response, Notification input) override {
        if (!response_.Enable(std::move(response)) || !input_.Enable(std::move(input))) {
            return false;
        }
        bus_.Start();
        return true;
    }

    bool Write(Channel channel, std::span<const u8> data) override {
        auto* proxy = channel == Channel::Command ? command_.get() : vibration_.get();
        if (!proxy) {
            return false;
        }
        auto* value = g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, data.data(), data.size(), 1);
        GVariantBuilder options;
        g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
        auto flags = Property(proxy, "Flags");
        if (flags) {
            GVariantIter iter;
            g_variant_iter_init(&iter, flags.get());
            const char* flag{};
            while (g_variant_iter_next(&iter, "&s", &flag)) {
                if (std::string_view{flag} == "write-without-response") {
                    g_variant_builder_add(&options, "{sv}", "type", g_variant_new_string("command"));
                    break;
                }
            }
        }
        return Call(proxy, "WriteValue", g_variant_new("(@aya{sv})", value, &options));
    }

    bool Connected() const override { return Flag(device_.get(), "Connected"); }

    ~LinuxGatt() override {
        bus_.Stop();
        input_.Disable();
        response_.Disable();
        if (opened_) {
            Call(device_.get(), "Disconnect");
        }
    }

private:
    Bluez bus_;
    bool opened_{};
    Proxy device_, command_, vibration_;
    Subscription response_, input_;
};
} // namespace

void Scan(std::stop_token stop, Advertisement found) {
    Bluez bus;
    Proxy adapter;
    while (!stop.stop_requested()) {
        bus.Dispatch();
        if (adapter && !Flag(adapter.get(), "Powered")) {
            Call(adapter.get(), "StopDiscovery");
            adapter.reset();
        }
        if (!adapter) {
            bus.Each("org.bluez.Adapter1", [&](Proxy candidate) {
                if (!adapter && Flag(candidate.get(), "Powered") && Call(candidate.get(), "StartDiscovery")) {
                    adapter = std::move(candidate);
                }
            });
        }
        if (adapter) {
            bus.Each("org.bluez.Device1", [&](Proxy device) { Advertise(device.get(), found); });
        }
        for (int i = 0; i < 20 && !stop.stop_requested(); ++i) {
            std::this_thread::sleep_for(25ms);
        }
    }
    if (adapter) {
        Call(adapter.get(), "StopDiscovery");
    }
}

std::unique_ptr<Gatt> Connect(std::stop_token stop, u64 address) {
    auto gatt = std::make_unique<LinuxGatt>();
    if (!gatt->Open(stop, address)) {
        return {};
    }
    return gatt;
}

} // namespace lichii::input
