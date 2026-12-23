// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/guest/guest.hpp"

#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/recorder/return.hpp"

namespace lichii::gpu::nvn {
namespace {

struct Address48 {
    std::array<u8, 6> bytes{};
    bool Set(u64 address) {
        if (address >> 48) {
            return false;
        }
        std::memcpy(bytes.data(), &address, bytes.size());
        return true;
    }
    u64 Get() const {
        u64 address{};
        std::memcpy(&address, bytes.data(), bytes.size());
        return address;
    }
};

struct WindowBuilder {
    Address48 device, native;
    std::array<Address48, 4> textures;
    u8 count{}, active{};
    u16 interval{1};
};
static_assert(sizeof(WindowBuilder) <= 0x2c);

bool Overlap(BufferRange a, BufferRange b) {
    return a.pool == b.pool && a.offset < b.offset + b.size && b.offset < a.offset + a.size;
}

} // namespace

bool Guest::Present() {
    auto& window = *window_;
    auto& call = *window.pending;
    try {
        call.image.storage.generation = resources_.Generation(call.image.storage);
    } catch (const MappedResources::MissingGeneration&) {
        return false;
    }
    if (!display_->Present(window.binder, call)) {
        return false;
    }
    window.pending.reset();
    window.slots[window.presenting].acquired = false;
    return true;
}

template <class Binding>
Outcome Guest::WindowCall(const Binding& args, Frame<u64>& frame) {
    using enum Function;
    constexpr auto fn = Binding::kFunction;
    const auto give = [&](u64 value) -> Outcome {
        ReturnA64<Binding>(frame.core[0], value);
        return {};
    };
    if constexpr (requires { args.b; }) {
        WindowBuilder builder{};
        if constexpr (fn != WindowBuilderSetDefaults) {
            const auto current = memory_.Read<WindowBuilder>(args.b.address);
            if (!current) {
                return std::unexpected(Error::InvalidMemory);
            }
            builder = *current;
            if (builder.count > builder.textures.size()) {
                return std::unexpected(Error::InvalidState);
            }
        }
        if constexpr (fn == WindowBuilderSetDevice) {
            if (!Device(args.d.address) || !builder.device.Set(args.d.address)) {
                return std::unexpected(Error::InvalidObject);
            }
        } else if constexpr (fn == WindowBuilderSetNativeWindow) {
            if (!builder.native.Set(args.w.address)) {
                return std::unexpected(Error::InvalidMemory);
            }
        } else if constexpr (fn == WindowBuilderSetTextures) {
            if (args.n < 1 || static_cast<u32>(args.n) > builder.textures.size()) {
                return std::unexpected(Error::LimitExceeded);
            }
            builder.count = static_cast<u8>(args.n);
            const auto bytes = memory_.ReadBytes({args.textures.address, sizeof(u64) * builder.count});
            if (bytes.empty()) {
                return std::unexpected(Error::InvalidMemory);
            }
            for (u32 i = 0; i < builder.count; ++i) {
                u64 texture{};
                std::memcpy(&texture, bytes.data() + i * sizeof(u64), sizeof(texture));
                if (!builder.textures[i].Set(texture)) {
                    return std::unexpected(Error::InvalidMemory);
                }
            }
        } else if constexpr (fn == WindowBuilderSetPresentInterval) {
            if (args.interval < 0 || args.interval > 5) {
                return std::unexpected(Error::Unsupported);
            }
            builder.interval = static_cast<u16>(args.interval);
        } else if constexpr (fn == WindowBuilderSetNumActiveTextures) {
            if (args.n < 0 || static_cast<u32>(args.n) > builder.textures.size()) {
                return std::unexpected(Error::LimitExceeded);
            }
            builder.active = static_cast<u8>(args.n);
        } else if constexpr (fn == WindowBuilderGetDevice) {
            return give(builder.device.Get());
        } else if constexpr (fn == WindowBuilderGetNativeWindow) {
            return give(builder.native.Get());
        } else if constexpr (fn == WindowBuilderGetNumTextures) {
            return give(builder.count);
        } else if constexpr (fn == WindowBuilderGetNumActiveTextures) {
            return give(builder.active);
        } else if constexpr (fn == WindowBuilderGetPresentInterval) {
            return give(builder.interval);
        } else if constexpr (fn == WindowBuilderGetTexture) {
            if (args.i < 0 || args.i >= builder.count) {
                return std::unexpected(Error::InvalidObject);
            }
            return give(builder.textures[static_cast<u32>(args.i)].Get());
        } else if constexpr (fn == WindowInitialize) {
            if (!display_ || builder.interval != 1) {
                return std::unexpected(Error::Unsupported);
            }
            if (!Device(builder.device.Get()) || !next_window_ || window_ || !builder.count ||
                builder.active > builder.count) {
                return std::unexpected(Error::InvalidState);
            }
            const auto native = builder.native.Get();
            const auto binder = display_->ResolveWindow(memory_, native);
            if (!binder || *binder <= 0) {
                return std::unexpected(Error::InvalidObject);
            }
            Window window{args.w.address, next_window_, native,
                          *binder,        {},           builder.active ? builder.active : builder.count};
            for (u32 i = 0; i < builder.count; ++i) {
                auto pin = Image(builder.textures[i].Get());
                if (!pin) {
                    return std::unexpected(Error::InvalidObject);
                }
                const auto& image = pin->value;
                if (image.format != Format::Rgba8Unorm || image.extent.depth != 1 || image.layers != 1 ||
                    image.levels != 1 || image.samples != 1 ||
                    (i && image.extent != window.slots.front().image.value.extent)) {
                    return std::unexpected(Error::Unsupported);
                }
                for (const auto& slot : window.slots) {
                    if (Overlap(slot.image.value.storage, image.storage)) {
                        return std::unexpected(Error::InvalidState);
                    }
                }
                window.slots.push_back({std::move(*pin)});
            }
            if (!memory_.Write(window.address, window.serial)) {
                return std::unexpected(Error::InvalidMemory);
            }
            window_ = std::move(window);
            ++next_window_;
            return give(1);
        } else {
            static_assert(fn == WindowBuilderSetDefaults);
        }
        if (!memory_.Write(args.b.address, builder)) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else {
        const auto address = [&] {
            if constexpr (fn == WindowSetDebugLabel) {
                return args.o.address;
            } else {
                return args.w.address;
            }
        }();
        if (!window_ || address != window_->address || memory_.Read<u64>(address) != window_->serial) {
            return std::unexpected(Error::InvalidObject);
        }
        auto& window = *window_;
        if constexpr (fn == WindowSetDebugLabel) {
            return {};
        } else if constexpr (fn == WindowFinalize) {
            if (window.pending) {
                return std::unexpected(Error::InvalidState);
            }
            if (!memory_.Write(window.address, u64{})) {
                return std::unexpected(Error::InvalidMemory);
            }
            window_.reset();
            return {};
        } else if constexpr (fn == WindowGetPresentInterval) {
            return give(window.interval);
        } else if constexpr (fn == WindowSetPresentInterval) {
            if (args.interval != 1 && args.interval != 2) {
                return std::unexpected(Error::Unsupported);
            }
            window.interval = static_cast<u32>(args.interval);
        } else if constexpr (fn == WindowSetCrop) {
            const auto extent = window.slots.front().image.value.extent;
            if (args.x < 0 || args.y < 0 || args.width <= 0 || args.height <= 0 ||
                i64{args.x} + args.width > extent.width || i64{args.y} + args.height > extent.height) {
                return std::unexpected(Error::InvalidState);
            }
            window.crop = {args.x, args.y, static_cast<u32>(args.width), static_cast<u32>(args.height)};
        } else if constexpr (fn == WindowGetCrop) {
            static_assert(sizeof(Rect) == 16);
            if (!memory_.Write(args.rect.address, window.crop)) {
                return std::unexpected(Error::InvalidMemory);
            }
        } else if constexpr (fn == WindowGetNativeWindow) {
            return give(window.native);
        } else if constexpr (fn == WindowGetNumTextures) {
            return give(window.slots.size());
        } else if constexpr (fn == WindowGetNumActiveTextures) {
            return give(window.active);
        } else if constexpr (fn == WindowSetNumActiveTextures) {
            const auto count = static_cast<u32>(window.slots.size());
            const auto active = static_cast<u32>(args.n);
            window.active = active && active < count ? active : count;
        } else {
            if (display_->ResolveWindow(memory_, window.native) != window.binder) {
                return std::unexpected(Error::InvalidObject);
            }
            if constexpr (fn == QueuePresentTexture) {
                auto* queue = FindQueue(args.q.address);
                if (!queue || args.index < 0 || static_cast<u32>(args.index) >= window.slots.size()) {
                    return std::unexpected(Error::InvalidObject);
                }
                const auto index = static_cast<u32>(args.index);
                if (window.pending || !window.slots[index].acquired) {
                    return std::unexpected(Error::InvalidState);
                }
                if (auto result = Submit(*queue, {}, {}); !result) {
                    return std::unexpected(result.error());
                }
                window.presenting = index;
                const auto& image = window.slots[index].image.value;
                const auto crop =
                    window.crop.width ? window.crop : Rect{0, 0, image.extent.width, image.extent.height};
                window.pending =
                    PresentCall{*queue->tail, DisplayId{1}, image, crop, ColorSpace::Srgb, window.interval};
                return Wait{*queue->tail, {}};
            } else {
                Sync* sync{};
                if constexpr (fn == WindowAcquireTexture) {
                    if (args.sync.address && !(sync = FindSync(args.sync.address))) {
                        return std::unexpected(Error::InvalidObject);
                    }
                } else {
                    static_assert(fn == QueueAcquireTexture);
                    if (!FindQueue(args.q.address)) {
                        return std::unexpected(Error::InvalidObject);
                    }
                }
                for (u32 i = 0; i < window.active; ++i) {
                    const auto index = (window.next + i) % window.active;
                    auto& slot = window.slots[index];
                    if (!slot.acquired) {
                        if (!memory_.Write(args.index.address, index)) {
                            return std::unexpected(Error::InvalidMemory);
                        }
                        slot.acquired = true;
                        window.next = (index + 1) % window.active;
                        if (sync) {
                            sync->fence = Sync::Available{};
                        }
                        return give(0);
                    }
                }
                return std::unexpected(Error::InvalidState);
            }
        }
    }
    return {};
}

Outcome Guest::InvokeWindow(Function fn, Frame<u64>& frame) {
    const auto route = [&]<class Binding>(Binding args) -> Outcome {
        if (!Binding::Decode(frame, args)) {
            return std::unexpected(Error::ShortStack);
        }
        return WindowCall(args, frame);
    };
    using enum Function;
    switch (fn) {
    case WindowBuilderSetDefaults:
        return route(a64::WindowBuilderSetDefaults{});
    case WindowBuilderSetDevice:
        return route(a64::WindowBuilderSetDevice{});
    case WindowBuilderSetNativeWindow:
        return route(a64::WindowBuilderSetNativeWindow{});
    case WindowBuilderSetTextures:
        return route(a64::WindowBuilderSetTextures{});
    case WindowBuilderSetNumActiveTextures:
        return route(a64::WindowBuilderSetNumActiveTextures{});
    case WindowBuilderSetPresentInterval:
        return route(a64::WindowBuilderSetPresentInterval{});
    case WindowBuilderGetDevice:
        return route(a64::WindowBuilderGetDevice{});
    case WindowBuilderGetNativeWindow:
        return route(a64::WindowBuilderGetNativeWindow{});
    case WindowBuilderGetNumTextures:
        return route(a64::WindowBuilderGetNumTextures{});
    case WindowBuilderGetNumActiveTextures:
        return route(a64::WindowBuilderGetNumActiveTextures{});
    case WindowBuilderGetPresentInterval:
        return route(a64::WindowBuilderGetPresentInterval{});
    case WindowBuilderGetTexture:
        return route(a64::WindowBuilderGetTexture{});
    case WindowInitialize:
        return route(a64::WindowInitialize{});
    case WindowFinalize:
        return route(a64::WindowFinalize{});
    case WindowSetDebugLabel:
        return route(a64::WindowSetDebugLabel{});
    case WindowGetPresentInterval:
        return route(a64::WindowGetPresentInterval{});
    case WindowSetPresentInterval:
        return route(a64::WindowSetPresentInterval{});
    case WindowSetCrop:
        return route(a64::WindowSetCrop{});
    case WindowGetCrop:
        return route(a64::WindowGetCrop{});
    case WindowGetNativeWindow:
        return route(a64::WindowGetNativeWindow{});
    case WindowGetNumTextures:
        return route(a64::WindowGetNumTextures{});
    case WindowGetNumActiveTextures:
        return route(a64::WindowGetNumActiveTextures{});
    case WindowSetNumActiveTextures:
        return route(a64::WindowSetNumActiveTextures{});
    case WindowAcquireTexture:
        return route(a64::WindowAcquireTexture{});
    case QueueAcquireTexture:
        return route(a64::QueueAcquireTexture{});
    case QueuePresentTexture:
        return route(a64::QueuePresentTexture{});
    default:
        return std::unexpected(Error::Unsupported);
    }
}

} // namespace lichii::gpu::nvn
