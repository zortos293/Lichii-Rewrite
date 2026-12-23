// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project (GPL-2.0-or-later)
// Font placement: ScarletNX src/nx/nn/pl.c at e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/service/pl/register.hpp"

#include <bit>

#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/pl/pl.swipc.hpp"

namespace lichii::os::service::pl {
namespace {

using ipc::OutBuffer;
using nn::settings::LanguageCode;

// Abel by Matthew Desmond, SIL Open Font License 1.1 (OFL.txt). One Latin fallback for all six slots.
constexpr u8 kFont[] = {
#embed "Abel-Regular.ttf"
};
constexpr u32 kSlots = 6;
constexpr u32 kSize = sizeof(kFont);
constexpr u32 kMemorySize = 0x1100000;
constexpr u32 kPadded = (kSize + 3) & ~3u;
constexpr u32 kStride = kPadded + 8;
static_assert(kStride * kSlots <= kMemorySize);

Ref<SharedMemory> Load() {
    auto memory = memory::CreateShared(kMemorySize, MemoryPermission::Read);
    if (memory) {
        constexpr std::array<u32, 2> header{0x18029a7f, std::byteswap(kPadded ^ 0x49621806u)};
        for (u32 type = 0; type < kSlots; ++type) {
            auto* slot = memory->Bytes().data() + type * kStride;
            std::memcpy(slot, header.data(), sizeof(header));
            std::memcpy(slot + sizeof(header), kFont, kSize);
        }
    }
    return memory;
}

class Fonts final : public nn::pl::detail::IPlatformServiceManager {
public:
    Result RequestLoad(u32 type) override {
        if (type >= kSlots) {
            return result::svc::kInvalidEnumValue;
        }
        std::scoped_lock lock{mutex_};
        if (!memory_) {
            memory_ = Load();
        }
        return memory_ ? kSuccess : result::svc::kOutOfMemory;
    }
    Result GetLoadState(u32 type, u32& state) override {
        const auto result = RequestLoad(type);
        state = result.Ok() ? 1 : 0;
        return result;
    }
    Result GetSize(u32 type, u32& size) override {
        size = kSize;
        return RequestLoad(type);
    }
    Result GetSharedMemoryAddressOffset(u32 type, u32& offset) override {
        offset = type * kStride + 8;
        return RequestLoad(type);
    }
    Result GetSharedMemoryNativeHandle(Ref<SharedMemory>& memory) override {
        const auto result = RequestLoad(0);
        if (result.Ok()) {
            memory = memory_;
        }
        return result;
    }
    Result GetSharedFontInOrderOfPriority(const LanguageCode& language, OutBuffer<u32> codes,
                                          OutBuffer<u32> offsets, OutBuffer<u32> sizes, bool& loaded,
                                          u32& count) override {
        if (const auto result = RequestLoad(0); !result.Ok()) {
            return result;
        }
        std::array<u32, kSlots> order{0, 1, 2, 3, 4, 5};
        const std::string_view tag{reinterpret_cast<const char*>(language.bytes.data()),
                                   language.bytes.size()};
        if (tag.starts_with("ko")) {
            std::rotate(order.begin(), order.begin() + 4, order.begin() + 5);
        } else if (tag.starts_with("zh-Hant") || tag.starts_with("zh-TW")) {
            std::rotate(order.begin(), order.begin() + 3, order.begin() + 4);
        } else if (tag.starts_with("zh")) {
            std::rotate(order.begin(), order.begin() + 1, order.begin() + 3);
        }
        loaded = true;
        count = static_cast<u32>(std::min({codes.Count(), offsets.Count(), sizes.Count(), order.size()}));
        for (u32 i = 0; i < count; ++i) {
            codes.Write(order[i], i);
            offsets.Write(order[i] * kStride + 8, i);
            sizes.Write(kSize, i);
        }
        return kSuccess;
    }
    Result GetSharedFontInOrderOfPriorityForSystem(const LanguageCode& language, OutBuffer<u32> codes,
                                                   OutBuffer<u32> offsets, OutBuffer<u32> sizes, bool& loaded,
                                                   u32& count) override {
        return GetSharedFontInOrderOfPriority(language, codes, offsets, sizes, loaded, count);
    }

private:
    std::mutex mutex_;
    Ref<SharedMemory> memory_;
};

} // namespace

void Register(ServiceRegistry& registry) {
    auto info = Fonts::kInfo;
    constexpr std::array<std::string_view, 1> names{"pl:u"};
    info.services = names;
    registry.Register(info, [fonts = std::make_shared<Fonts>()](Process&) { return fonts; });
}

} // namespace lichii::os::service::pl
