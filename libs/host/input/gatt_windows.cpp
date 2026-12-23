// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "host/input/gatt.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>

#include <roapi.h>
#include <robuffer.h>
#include <windows.devices.bluetooth.advertisement.h>
#include <windows.devices.bluetooth.genericattributeprofile.h>
#include <windows.devices.bluetooth.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

namespace lichii::input {
namespace {

namespace Bluetooth = ABI::Windows::Devices::Bluetooth;
namespace Ads = Bluetooth::Advertisement;
namespace Profile = Bluetooth::GenericAttributeProfile;
using ABI::Windows::Foundation::IAsyncOperation;
using ABI::Windows::Foundation::IAsyncOperationCompletedHandler;
using ABI::Windows::Foundation::ITypedEventHandler;
using ABI::Windows::Foundation::Collections::IVectorView;
using ABI::Windows::Storage::Streams::IBuffer;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HStringReference;

constexpr GUID kInput{0xab7de9be, 0x89fe, 0x49ad, {0x82, 0x8f, 0x11, 0x8f, 0x09, 0xdf, 0x7f, 0xd2}};
constexpr GUID kCommand{0x649d4ac9, 0x8eb7, 0x4e6c, {0xaf, 0x44, 0x1e, 0xa5, 0x4f, 0xe5, 0xf0, 0x05}};
constexpr GUID kResponse{0xc765a961, 0xd9d8, 0x4d36, {0xa2, 0x0a, 0x53, 0x15, 0xb1, 0x11, 0x83, 0x6a}};
// ndeadly/switch2_controller_research, bluetooth_interface.md: Pro, left and right vibration.
constexpr GUID kPro{0xcc483f51, 0x9258, 0x427d, {0xa9, 0x39, 0x63, 0x0c, 0x31, 0xf7, 0x2b, 0x05}};
constexpr GUID kLeft{0x289326cb, 0xa471, 0x485d, {0xa8, 0xf4, 0x24, 0x0c, 0x14, 0xf1, 0x82, 0x41}};
constexpr GUID kRight{0xfa19b0fb, 0xcd1f, 0x46a7, {0x84, 0xa1, 0xbb, 0xb0, 0x9e, 0x00, 0xc1, 0x49}};

// Microsoft win32metadata, windows.devices.bluetooth.idl: interface prefixes missing in MinGW.
struct Device3 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE
    get_DeviceAccessInformation(ABI::Windows::Devices::Enumeration::IDeviceAccessInformation**) = 0;
    virtual HRESULT STDMETHODCALLTYPE
    RequestAccessAsync(IAsyncOperation<ABI::Windows::Devices::Enumeration::DeviceAccessStatus>**) = 0;
    virtual HRESULT STDMETHODCALLTYPE
    GetGattServicesAsync(IAsyncOperation<Profile::GattDeviceServicesResult*>**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattServicesWithCacheModeAsync(
        Bluetooth::BluetoothCacheMode, IAsyncOperation<Profile::GattDeviceServicesResult*>**) = 0;

protected:
    ~Device3() = default;
};
struct Device4 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_BluetoothDeviceId(Bluetooth::IBluetoothDeviceId**) = 0;

protected:
    ~Device4() = default;
};
constexpr GUID kDevice3{0xaee9e493, 0x44ac, 0x40dc, {0xaf, 0x33, 0xb2, 0xc1, 0x3c, 0x01, 0xca, 0x46}};
constexpr GUID kDevice4{0x2b605031, 0x2248, 0x4b2f, {0xac, 0xf0, 0x7c, 0xee, 0x36, 0xfc, 0x58, 0x70}};

struct Apartment {
    Apartment() = default;
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;

    HRESULT result = RoInitialize(RO_INIT_MULTITHREADED);
    ~Apartment() {
        if (SUCCEEDED(result)) {
            RoUninitialize();
        }
    }
};

template <class T>
ComPtr<T> Factory(const wchar_t* name) {
    ComPtr<T> factory;
    if (FAILED(RoGetActivationFactory(HStringReference{name}.Get(), __uuidof(T), &factory))) {
        return {};
    }
    return factory;
}

void Close(IInspectable* object) {
    ComPtr<ABI::Windows::Foundation::IClosable> closable;
    if (object && SUCCEEDED(object->QueryInterface(IID_PPV_ARGS(&closable)))) {
        closable->Close();
    }
}

template <class Interface, class Signature = decltype(&Interface::Invoke)>
class Delegate;

template <class Interface, class Base, class Sender, class Args>
class Delegate<Interface, HRESULT (STDMETHODCALLTYPE Base::*)(Sender, Args)> final : public Interface {
public:
    explicit Delegate(std::function<void(Args)> callback) : notify{std::move(callback)} {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) {
            return E_POINTER;
        }
        if (id != __uuidof(IUnknown) && id != __uuidof(IAgileObject) && id != __uuidof(Interface)) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        *out = static_cast<Interface*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references;
        if (count == 0) {
            delete this;
        }
        return count;
    }

    HRESULT STDMETHODCALLTYPE Invoke(Sender, Args args) override {
        try {
            notify(args);
            return S_OK;
        } catch (...) {
            return E_FAIL;
        }
    }

private:
    std::atomic<ULONG> references{1};
    std::function<void(Args)> notify;
};

template <class Interface>
ComPtr<Interface> Handler(auto callback) {
    ComPtr<Interface> handler;
    handler.Attach(new Delegate<Interface>{std::move(callback)});
    return handler;
}

template <class T>
bool Await(std::stop_token stop, const ComPtr<IAsyncOperation<T>>& operation, auto result) {
    auto ready = std::make_shared<std::atomic_flag>();
    auto wake = [ready] {
        ready->test_and_set();
        ready->notify_one();
    };
    auto completed = Handler<IAsyncOperationCompletedHandler<T>>([wake](auto) { wake(); });
    if (FAILED(operation->put_Completed(completed.Get()))) {
        return false;
    }
    std::stop_callback cancel{stop, wake};
    ready->wait(false);
    if (stop.stop_requested()) {
        ComPtr<IAsyncInfo> info;
        if (SUCCEEDED(operation.As(&info))) {
            info->Cancel();
        }
        return false;
    }
    return SUCCEEDED(operation->GetResults(result));
}

bool WriteSucceeded(std::stop_token stop,
                    const ComPtr<IAsyncOperation<Profile::GattCommunicationStatus>>& op) {
    Profile::GattCommunicationStatus status{};
    return Await(stop, op, &status) && status == Profile::GattCommunicationStatus_Success;
}

std::span<const u8> View(const ComPtr<IBuffer>& buffer) {
    ComPtr<Windows::Storage::Streams::IBufferByteAccess> access;
    UINT32 length{};
    BYTE* bytes{};
    if (buffer == nullptr || FAILED(buffer->get_Length(&length)) || FAILED(buffer.As(&access)) ||
        FAILED(access->Buffer(&bytes))) {
        return {};
    }
    return {bytes, length};
}

bool HasAdapter(std::stop_token stop) {
    auto factory =
        Factory<Bluetooth::IBluetoothAdapterStatics>(RuntimeClass_Windows_Devices_Bluetooth_BluetoothAdapter);
    ComPtr<IAsyncOperation<Bluetooth::BluetoothAdapter*>> op;
    ComPtr<Bluetooth::IBluetoothAdapter> adapter;
    boolean le{}, central{};
    return factory != nullptr && SUCCEEDED(factory->GetDefaultAsync(&op)) && Await(stop, op, &adapter) &&
           adapter != nullptr && SUCCEEDED(adapter->get_IsLowEnergySupported(&le)) && le &&
           SUCCEEDED(adapter->get_IsCentralRoleSupported(&central)) && central;
}

void Receive(const Advertisement& found, Ads::IBluetoothLEAdvertisementReceivedEventArgs* args) {
    UINT64 address{};
    ComPtr<Ads::IBluetoothLEAdvertisement> ad;
    ComPtr<IVectorView<Ads::BluetoothLEManufacturerData*>> entries;
    UINT32 count{};
    if (FAILED(args->get_BluetoothAddress(&address)) || FAILED(args->get_Advertisement(&ad)) ||
        FAILED(ad->GetManufacturerDataByCompanyId(0x0553, &entries)) || FAILED(entries->get_Size(&count))) {
        return;
    }
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<Ads::IBluetoothLEManufacturerData> entry;
        ComPtr<IBuffer> data;
        if (SUCCEEDED(entries->GetAt(i, &entry)) && SUCCEEDED(entry->get_Data(&data))) {
            found(address, View(data));
        }
    }
}

struct Subscription {
    ComPtr<Profile::IGattCharacteristic> characteristic;
    std::optional<EventRegistrationToken> registration;

    bool Enable(std::stop_token stop, Notification notify) {
        using Changed = ITypedEventHandler<Profile::GattCharacteristic*, Profile::GattValueChangedEventArgs*>;
        auto handler =
            Handler<Changed>([notify = std::move(notify)](Profile::IGattValueChangedEventArgs* args) {
                ComPtr<IBuffer> data;
                if (SUCCEEDED(args->get_CharacteristicValue(&data))) {
                    notify(View(data));
                }
            });
        EventRegistrationToken token{};
        if (stop.stop_requested() || FAILED(characteristic->add_ValueChanged(handler.Get(), &token))) {
            return false;
        }
        registration = token;
        ComPtr<IAsyncOperation<Profile::GattCommunicationStatus>> op;
        return SUCCEEDED(characteristic->WriteClientCharacteristicConfigurationDescriptorAsync(
                   Profile::GattClientCharacteristicConfigurationDescriptorValue_Notify, &op)) &&
               WriteSucceeded(stop, op);
    }

    void Revoke() {
        if (registration) {
            characteristic->remove_ValueChanged(*registration);
            registration.reset();
        }
    }
};

class WindowsGatt final : public Gatt {
public:
    explicit WindowsGatt(std::stop_token token) : stop{token} {}

    ~WindowsGatt() override {
        input.Revoke();
        response.Revoke();
        Close(session.Get());
        Close(device.Get());
    }

    bool Open(u64 address) {
        if (FAILED(apartment.result) || stop.stop_requested()) {
            return false;
        }
        auto devices = Factory<Bluetooth::IBluetoothLEDeviceStatics>(
            RuntimeClass_Windows_Devices_Bluetooth_BluetoothLEDevice);
        ComPtr<IAsyncOperation<Bluetooth::BluetoothLEDevice*>> opening;
        if (devices == nullptr || FAILED(devices->FromBluetoothAddressAsync(address, &opening)) ||
            !Await(stop, opening, &device) || device == nullptr) {
            return false;
        }
        auto sessions = Factory<Profile::IGattSessionStatics>(
            RuntimeClass_Windows_Devices_Bluetooth_GenericAttributeProfile_GattSession);
        ComPtr<Device4> identity;
        ComPtr<Bluetooth::IBluetoothDeviceId> id;
        ComPtr<IAsyncOperation<Profile::GattSession*>> creating;
        return sessions != nullptr && SUCCEEDED(device->QueryInterface(kDevice4, &identity)) &&
               SUCCEEDED(identity->get_BluetoothDeviceId(&id)) &&
               SUCCEEDED(sessions->FromDeviceIdAsync(id.Get(), &creating)) &&
               Await(stop, creating, &session) && session != nullptr &&
               SUCCEEDED(session->put_MaintainConnection(true)) && Discover();
    }

    bool Subscribe(Notification on_response, Notification on_input) override {
        return response.Enable(stop, std::move(on_response)) && input.Enable(stop, std::move(on_input));
    }

    bool Write(Channel channel, std::span<const u8> data) override {
        const auto& target = channel == Channel::Command ? command : vibration;
        if (stop.stop_requested() || target == nullptr || data.empty() || data.size() > UINT32_MAX) {
            return false;
        }
        if (buffers == nullptr) {
            buffers = Factory<ABI::Windows::Storage::Streams::IBufferFactory>(
                RuntimeClass_Windows_Storage_Streams_Buffer);
        }
        ComPtr<IBuffer> buffer;
        ComPtr<Windows::Storage::Streams::IBufferByteAccess> access;
        BYTE* bytes{};
        const auto size = static_cast<UINT32>(data.size());
        Profile::GattCharacteristicProperties properties{};
        if (buffers == nullptr || FAILED(buffers->Create(size, &buffer)) ||
            FAILED(buffer->put_Length(size)) || FAILED(buffer.As(&access)) ||
            FAILED(access->Buffer(&bytes)) || FAILED(target->get_CharacteristicProperties(&properties))) {
            return false;
        }
        std::memcpy(bytes, data.data(), size);
        const auto mode = (properties & Profile::GattCharacteristicProperties_WriteWithoutResponse) != 0
                              ? Profile::GattWriteOption_WriteWithoutResponse
                              : Profile::GattWriteOption_WriteWithResponse;
        ComPtr<IAsyncOperation<Profile::GattCommunicationStatus>> op;
        return SUCCEEDED(target->WriteValueWithOptionAsync(buffer.Get(), mode, &op)) &&
               WriteSucceeded(stop, op);
    }

    bool Connected() const override {
        Bluetooth::BluetoothConnectionStatus status{};
        return !stop.stop_requested() && SUCCEEDED(device->get_ConnectionStatus(&status)) &&
               status == Bluetooth::BluetoothConnectionStatus_Connected;
    }

private:
    bool Discover() {
        ComPtr<Device3> discovery;
        ComPtr<IAsyncOperation<Profile::GattDeviceServicesResult*>> op;
        ComPtr<Profile::IGattDeviceServicesResult> result;
        ComPtr<IVectorView<Profile::GattDeviceService*>> services;
        Profile::GattCommunicationStatus status{};
        UINT32 count{};
        if (FAILED(device->QueryInterface(kDevice3, &discovery)) ||
            FAILED(
                discovery->GetGattServicesWithCacheModeAsync(Bluetooth::BluetoothCacheMode_Uncached, &op)) ||
            !Await(stop, op, &result) || result == nullptr || FAILED(result->get_Status(&status)) ||
            status != Profile::GattCommunicationStatus_Success || FAILED(result->get_Services(&services)) ||
            FAILED(services->get_Size(&count))) {
            return false;
        }
        for (UINT32 i = 0; i < count && !stop.stop_requested(); ++i) {
            ComPtr<Profile::IGattDeviceService> service;
            ComPtr<Profile::IGattDeviceService3> extended;
            if (SUCCEEDED(services->GetAt(i, &service)) && SUCCEEDED(service.As(&extended))) {
                ReadCharacteristics(*extended.Get());
            }
        }
        return !stop.stop_requested() && command != nullptr && response.characteristic != nullptr &&
               input.characteristic != nullptr;
    }

    void ReadCharacteristics(Profile::IGattDeviceService3& service) {
        ComPtr<IAsyncOperation<Profile::GattCharacteristicsResult*>> op;
        ComPtr<Profile::IGattCharacteristicsResult> result;
        ComPtr<IVectorView<Profile::GattCharacteristic*>> characteristics;
        Profile::GattCommunicationStatus status{};
        UINT32 count{};
        if (FAILED(
                service.GetCharacteristicsWithCacheModeAsync(Bluetooth::BluetoothCacheMode_Uncached, &op)) ||
            !Await(stop, op, &result) || result == nullptr || FAILED(result->get_Status(&status)) ||
            status != Profile::GattCommunicationStatus_Success ||
            FAILED(result->get_Characteristics(&characteristics)) ||
            FAILED(characteristics->get_Size(&count))) {
            return;
        }
        for (UINT32 i = 0; i < count; ++i) {
            ComPtr<Profile::IGattCharacteristic> item;
            GUID id{};
            if (FAILED(characteristics->GetAt(i, &item)) || FAILED(item->get_Uuid(&id))) {
                continue;
            }
            if (id == kInput) {
                input.characteristic = item;
            } else if (id == kResponse) {
                response.characteristic = item;
            } else if (id == kCommand) {
                command = item;
            } else if (id == kPro || id == kLeft || id == kRight) {
                vibration = item;
            }
        }
    }

    Apartment apartment;
    std::stop_token stop;
    ComPtr<ABI::Windows::Storage::Streams::IBufferFactory> buffers;
    ComPtr<Bluetooth::IBluetoothLEDevice> device;
    ComPtr<Profile::IGattSession> session;
    ComPtr<Profile::IGattCharacteristic> command;
    ComPtr<Profile::IGattCharacteristic> vibration;
    Subscription response;
    Subscription input;
};

} // namespace

void Scan(std::stop_token stop, Advertisement found) {
    Apartment apartment;
    if (FAILED(apartment.result)) {
        return;
    }
    using Received = ITypedEventHandler<Ads::BluetoothLEAdvertisementWatcher*,
                                        Ads::BluetoothLEAdvertisementReceivedEventArgs*>;
    auto handler = Handler<Received>([found = std::move(found)](auto args) { Receive(found, args); });
    std::mutex mutex;
    std::condition_variable_any retry;
    std::unique_lock lock{mutex};
    auto pause = [&] { retry.wait_for(lock, stop, std::chrono::seconds{1}, [] { return false; }); };
    while (!stop.stop_requested()) {
        ComPtr<IInspectable> instance;
        ComPtr<Ads::IBluetoothLEAdvertisementWatcher> watcher;
        EventRegistrationToken token{};
        const HStringReference name{
            RuntimeClass_Windows_Devices_Bluetooth_Advertisement_BluetoothLEAdvertisementWatcher};
        if (!HasAdapter(stop) || FAILED(RoActivateInstance(name.Get(), &instance)) ||
            FAILED(instance.As(&watcher)) ||
            FAILED(watcher->put_ScanningMode(Ads::BluetoothLEScanningMode_Active)) ||
            FAILED(watcher->add_Received(handler.Get(), &token))) {
            pause();
            continue;
        }
        if (SUCCEEDED(watcher->Start())) {
            Ads::BluetoothLEAdvertisementWatcherStatus status{};
            while (!stop.stop_requested() && SUCCEEDED(watcher->get_Status(&status)) &&
                   status == Ads::BluetoothLEAdvertisementWatcherStatus_Started) {
                pause();
            }
            watcher->Stop();
        }
        watcher->remove_Received(token);
        pause();
    }
}

std::unique_ptr<Gatt> Connect(std::stop_token stop, u64 address) {
    auto connection = std::make_unique<WindowsGatt>(stop);
    if (!connection->Open(address)) {
        return {};
    }
    return connection;
}

} // namespace lichii::input
