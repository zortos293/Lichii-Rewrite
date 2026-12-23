// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// Source and build behavior: Lichii src/core/hle/service/mii/mii_manager.cpp at
// ce9a6ca748bb841702f7b91dbaad85fc187c6cb6.
#include "os/service/mii/register.hpp"

#include <random>
#include <stdexcept>

#include "os/kernel/kernel.results.hpp"
#include "os/service/mii/mii.results.hpp"
#include "os/service/mii/mii.swipc.hpp"

namespace lichii::os::service::mii {
namespace {

using ipc::OutBuffer;
using nn::mii::CharInfo;
using nn::mii::CharInfoElement;
using nn::mii::detail::IDatabaseService;
using namespace result::mii;

constexpr u32 kDefaultSource = 1;
constexpr i32 kDefaultFlag = 1 << kDefaultSource;

constexpr CharInfo Character(std::array<u16, 11> name, u8 color, u8 gender, u8 face, u8 skin, u8 hair,
                             u8 hair_color, u8 eyes, u8 glasses) {
    CharInfo info{};
    info.name = name;
    info.favorite_color = color;
    info.gender = gender;
    info.height = 64;
    info.build = 64;
    info.face_type = face;
    info.face_color = skin;
    info.hair_type = hair;
    info.hair_color = hair_color;
    info.eye_type = eyes;
    info.eye_scale = 4;
    info.eye_aspect = 3;
    info.eye_rotate = 4;
    info.eye_x = 2;
    info.eye_y = 12;
    info.brow_type = 5;
    info.brow_color = hair_color;
    info.brow_scale = 4;
    info.brow_aspect = 3;
    info.brow_rotate = 6;
    info.brow_x = 2;
    info.brow_y = 9;
    info.nose_scale = 3;
    info.nose_y = 9;
    info.mouth_type = 2;
    info.mouth_color = 19;
    info.mouth_scale = 4;
    info.mouth_aspect = 3;
    info.mouth_y = 13;
    info.glasses_type = glasses;
    info.glasses_scale = 4;
    info.glasses_y = 10;
    return info;
}

constexpr std::array kDefaults{
    Character({'A', 's', 'h'}, 4, 0, 1, 3, 7, 1, 9, 0),
    Character({'F', 'i', 'n', 'n'}, 5, 0, 0, 6, 2, 5, 10, 2),
    Character({'K', 'a', 'i'}, 1, 0, 2, 9, 1, 0, 3, 0),
    Character({'I', 'r', 'i', 's'}, 8, 1, 0, 4, 9, 2, 1, 0),
    Character({'M', 'a', 'y'}, 2, 1, 1, 1, 6, 6, 2, 1),
    Character({'S', 'k', 'y'}, 6, 1, 3, 8, 3, 3, 6, 0),
};

constexpr u32 Count(i32 source_flag) {
    return (source_flag & kDefaultFlag) ? kDefaults.size() : 0;
}

class Database final : public IDatabaseService {
public:
    Result IsUpdated(i32, bool& updated) override {
        updated = false;
        return kSuccess;
    }
    Result IsFullDatabase(bool& full) override {
        full = false;
        return kSuccess;
    }
    Result GetCount(i32 source_flag, i32& count) override {
        count = static_cast<i32>(Count(source_flag));
        return kSuccess;
    }
    Result Get(i32 source_flag, OutBuffer<CharInfoElement> elements, i32& count) override {
        return List(source_flag, elements, count);
    }
    Result Get1(i32 source_flag, OutBuffer<CharInfo> infos, i32& count) override {
        return List(source_flag, infos, count);
    }
    Result BuildDefault(u32 index, CharInfo& info) override {
        if (index >= kDefaults.size()) {
            return kInvalid;
        }
        info = kDefaults[index];
        try {
            std::random_device random;
            std::ranges::generate(info.create_id.bytes, [&] { return static_cast<u8>(random()); });
        } catch (const std::runtime_error&) {
            return result::svc::kOutOfResource;
        }
        auto& id = info.create_id.bytes;
        id[6] = (id[6] & 0x0f) | 0x40;
        id[8] = (id[8] & 0x3f) | 0x80;
        return kSuccess;
    }

private:
    template <class T>
    Result List(i32 source_flag, OutBuffer<T> output, i32& count) {
        const auto size = Count(source_flag);
        if (output.Count() < size) {
            return kBufferTooSmall;
        }
        for (u32 i = 0; i < size; ++i) {
            CharInfo info;
            if (auto result = BuildDefault(i, info); !result.Ok()) {
                return result;
            }
            if constexpr (std::same_as<T, CharInfoElement>) {
                output.Write({info, kDefaultSource}, i);
            } else {
                output.Write(info, i);
            }
        }
        count = static_cast<i32>(size);
        return kSuccess;
    }
};

class StaticService final : public nn::mii::detail::IStaticService {
public:
    Result GetDatabaseService(i32, std::shared_ptr<IDatabaseService>& database) override {
        database = std::make_shared<Database>();
        return kSuccess;
    }
};

} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(StaticService::kInfo, [](Process&) { return std::make_shared<StaticService>(); });
}

} // namespace lichii::os::service::mii
