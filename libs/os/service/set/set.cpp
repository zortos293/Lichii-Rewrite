// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018, 2021 yuzu Emulator Project (GPL-2.0-or-later)
// Language list and count limits: Lichii src/core/hle/service/set at
// 594633570716b0b4fe34a395952b26990382266e.
#include "os/service/set/register.hpp"

#include <atomic>
#include <cmath>
#include <format>

#include "os/kernel/kernel.results.hpp"
#include "os/service/set/set.results.hpp"
#include "os/service/set/set.swipc.hpp"

namespace lichii::os::service::set {
namespace {

using ipc::OutBuffer;
using nn::settings::LanguageCode;
using nn::settings::system::DeviceNickName;
using nn::settings::system::FirmwareVersion;

constexpr std::array kLanguages = [] {
    constexpr std::array<std::string_view, 20> tags{
        "ja", "en-US", "fr",    "de",    "it",     "es",      "zh-CN",   "ko",    "nl", "pt",
        "ru", "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR", "pl", "th"};
    std::array<LanguageCode, tags.size()> codes{};
    for (std::size_t i = 0; i < tags.size(); ++i) {
        std::ranges::copy(tags[i], codes[i].bytes.begin());
    }
    return codes;
}();
constexpr auto kLegacy = std::span{kLanguages}.first<15>();

class System final : public nn::settings::ISystemSettingsServer {
public:
    Result GetFirmwareVersion(OutBuffer<FirmwareVersion> version) override {
        return GetFirmwareVersion2(version);
    }

    Result GetFirmwareVersion2(OutBuffer<FirmwareVersion> version) override {
        constexpr auto fw = kReportedFirmware;
        FirmwareVersion value{{fw.major, fw.minor, fw.micro}};
        std::memcpy(&value.bytes[8], "NX", 2);
        const auto display = std::format("{}.{}.{}", fw.major, fw.minor, fw.micro);
        std::memcpy(&value.bytes[0x68], display.data(), display.size());
        std::memcpy(&value.bytes[0x80], "Lichii", 6);
        return version.Write(value) ? kSuccess : result::sf_hipc::kInvalidCmifRequest;
    }

    Result GetLockScreenFlag(bool& flag) override {
        flag = lock_;
        return kSuccess;
    }
    Result SetLockScreenFlag(bool flag) override {
        lock_ = flag;
        return kSuccess;
    }
    Result GetColorSetId(i32& id) override {
        id = color_;
        return kSuccess;
    }
    Result SetColorSetId(i32 id) override {
        if (id != 0 && id != 1) {
            return result::svc::kInvalidEnumValue;
        }
        color_ = id;
        return kSuccess;
    }
    Result GetVibrationMasterVolume(f32& volume) override {
        volume = volume_;
        return kSuccess;
    }
    Result SetVibrationMasterVolume(f32 volume) override {
        if (!std::isfinite(volume) || volume < 0 || volume > 1) {
            return result::sf_hipc::kInvalidCmifRequest;
        }
        volume_ = volume;
        return kSuccess;
    }
    Result GetSpeakerAutoMuteFlag(bool& flag) override {
        flag = mute_;
        return kSuccess;
    }
    Result SetSpeakerAutoMuteFlag(bool flag) override {
        mute_ = flag;
        return kSuccess;
    }
    Result GetQuestFlag(bool& flag) override {
        flag = quest_;
        return kSuccess;
    }
    Result SetQuestFlag(bool flag) override {
        quest_ = flag;
        return kSuccess;
    }
    Result GetBatteryPercentageFlag(bool& flag) override {
        flag = percentage_;
        return kSuccess;
    }
    Result SetBatteryPercentageFlag(bool flag) override {
        percentage_ = flag;
        return kSuccess;
    }
    Result GetKeyboardLayout(u32& layout) override {
        layout = layout_;
        return kSuccess;
    }
    Result SetKeyboardLayout(u32 layout) override {
        if (layout > 14) {
            return result::svc::kInvalidEnumValue;
        }
        layout_ = layout;
        return kSuccess;
    }

private:
    std::atomic<bool> lock_{true}, mute_{true}, quest_{false}, percentage_{false};
    std::atomic<i32> color_{0};
    std::atomic<f32> volume_{1};
    std::atomic<u32> layout_{1};
};

class Settings final : public nn::settings::ISettingsServer {
public:
    explicit Settings(std::shared_ptr<System> system) : system_(std::move(system)) {}

    Result GetLanguageCode(LanguageCode& code) override {
        code = kLanguages[1];
        return kSuccess;
    }
    Result MakeLanguageCode(u32 language, LanguageCode& code) override {
        if (language >= kLanguages.size()) {
            return result::settings::kLanguageOutOfRange;
        }
        code = kLanguages[language];
        return kSuccess;
    }
    Result GetAvailableLanguageCodes(OutBuffer<LanguageCode> codes, i32& count) override {
        count = static_cast<i32>(codes.WriteAll(kLegacy));
        return kSuccess;
    }
    Result GetAvailableLanguageCodeCount(i32& count) override {
        count = kLegacy.size();
        return kSuccess;
    }
    Result GetAvailableLanguageCodes2(OutBuffer<LanguageCode> codes, i32& count) override {
        count = static_cast<i32>(codes.WriteAll(kLanguages));
        return kSuccess;
    }
    Result GetAvailableLanguageCodeCount2(i32& count) override {
        count = 0x40;
        return kSuccess;
    }
    Result GetRegionCode(i32& region) override {
        region = 1;
        return kSuccess;
    }
    Result GetQuestFlag(bool& quest) override { return system_->GetQuestFlag(quest); }
    Result GetDeviceNickName(OutBuffer<DeviceNickName> name) override {
        DeviceNickName nickname{};
        std::memcpy(nickname.bytes.data(), "Lichii", 6);
        return name.Write(nickname) ? kSuccess : result::sf_hipc::kInvalidCmifRequest;
    }

private:
    std::shared_ptr<System> system_;
};

} // namespace

void Register(ServiceRegistry& registry) {
    auto system = std::make_shared<System>();
    registry.Register(System::kInfo, [system](Process&) { return system; });
    registry.Register(Settings::kInfo, [system](Process&) { return std::make_shared<Settings>(system); });
}

} // namespace lichii::os::service::set
