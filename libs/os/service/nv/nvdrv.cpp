// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-FileCopyrightText: 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: 2021 Skyline Team and Contributors
// SPDX-FileCopyrightText: 2022 yuzu Emulator Project
// SPDX-FileCopyrightText: 2022 Skyline Team and Contributors
// Ioctl layouts and behaviour from ScarletNX src/nx/hle/services/nvdrv* at e1ceb819bd2b48d1.
#include "os/service/nv/register.hpp"

#include <bit>
#include <limits>
#include <vector>

#include "base/unimplemented.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/nv/nvdrv.swipc.hpp"

namespace lichii::os::service::nv {
namespace {

using In = ipc::InBuffer<u8>;
using Out = ipc::OutBuffer<u8>;
using nns::nvdrv::INvDrvServices;

constexpr u32 kOk = 0;
constexpr u32 kNotImplemented = 1;
constexpr u32 kNotInitialized = 3;
constexpr u32 kBadParameter = 4;
constexpr u32 kInsufficientMemory = 6;
constexpr u32 kInvalidState = 8;
constexpr u32 kBadValue = 11;
constexpr u32 kFileOperationFailed = 0x30003;

enum class Device { Nvmap, ControlGpu, HostControl };

struct Gm20bCharacteristics {
    u32 arch = 0x120;
    u32 impl = 0xb;
    u32 revision = 0xa1;
    u32 gpc_count = 1;
    u64 l2_bytes = 0x40000;
    u64 dedicated_video_bytes = 0;
    u32 tpcs_per_gpc = 2;
    u32 bus_type = 0x20;
    u32 big_page_size = 0x20000;
    u32 compression_page_size = 0x20000;
    u32 pde_coverage_bits = 27;
    u32 available_big_page_sizes = 0;
    u32 gpc_mask = 1;
    u32 sm_version = 0x503;
    u32 spa_version = 0x503;
    u32 warp_count = 0x80;
    u32 gpu_va_bits = 40;
    u32 reserved = 0;
    u64 driver_flags = 0;
    std::array<u32, 6> engine_classes{};
    u32 max_fbps = 1;
    u32 fbp_mask = 0;
    u32 max_ltc_per_fbp = 2;
    u32 max_lts_per_ltc = 1;
    u32 max_tex_per_tpc = 0;
    u32 max_gpcs = 1;
    std::array<u32, 2> rop_l2_masks{0x21d70, 0};
    char chip_name[8] = "gm20b";
    u64 compbit_store_base = 0;
};
static_assert(sizeof(Gm20bCharacteristics) == 0xa0);

struct File {
    Device device;
    std::vector<Ref<Event>> events;
};

struct Allocation {
    u64 address;
    u32 alignment;
    u32 kind;
    bool uncached;
};

struct Driver;

struct Mapping {
    const Driver* owner;
    const Process* client;
    u32 size;
    u32 refs = 1;
    std::optional<Allocation> allocation{};
};

} // namespace

struct Directory {
    std::optional<u64> Address(Process& client, u32 id, u32 offset, u32 size) const {
        const auto it = mappings.find(id);
        if (it == mappings.end()) {
            return std::nullopt;
        }
        const auto& map = it->second;
        if (map.client != &client || !map.allocation || !size || offset > map.size ||
            size > map.size - offset) {
            return std::nullopt;
        }
        return map.allocation->address + offset;
    }

    std::mutex mutex;
    std::map<u32, Mapping> mappings;
    u32 next_handle = 1;
};

namespace {

struct Driver final : INvDrvServices {
    Driver(Process& owner, std::shared_ptr<Directory> directory)
        : client(owner), maps(std::move(directory)) {}
    ~Driver() override {
        const std::scoped_lock lock{maps->mutex};
        std::erase_if(maps->mappings, [this](const auto& entry) { return entry.second.owner == this; });
    }

    Result Initialize(u32 size, Ref<Process> process, Ref<TransferMemory> memory, u32& error) override {
        const std::scoped_lock lock{mutex};
        if (process.Get() != &client || !memory || &memory->Owner() != &client || !size ||
            size != memory->Size() || (size | memory->Address()) % 4096 != 0 ||
            !client.Memory().Access(memory->Address(), size, MemoryPermission::None)) {
            error = kBadParameter;
        } else if (transfer && transfer != memory) {
            error = kInvalidState;
        } else {
            transfer = std::move(memory);
            error = kOk;
        }
        return kSuccess;
    }

    Result SetAruid(ipc::AppletResourceUserId id, u32& error) override {
        const std::scoped_lock lock{mutex};
        if (!transfer) {
            error = kNotInitialized;
        } else if (aruid && *aruid != id) {
            error = kInvalidState;
        } else {
            aruid = id;
            error = kOk;
        }
        return kSuccess;
    }

    Result SetGraphicsFirmwareMemoryMarginEnabled(u64 enabled) override {
        const std::scoped_lock lock{mutex};
        if (!transfer || enabled > 1) {
            return result::svc::kInvalidState;
        }
        firmware_margin = enabled != 0;
        return kSuccess;
    }

    Result Open(In path, u32& fd, u32& error) override {
        const std::scoped_lock lock{mutex};
        fd = std::numeric_limits<u32>::max();
        if (!transfer) {
            error = kNotInitialized;
            return kSuccess;
        }
        std::array<char, 64> bytes{};
        if (!path.Count() || path.Count() > bytes.size()) {
            error = kBadParameter;
            return kSuccess;
        }
        std::memcpy(bytes.data(), path.Bytes().data(), path.Count());
        std::string_view name{bytes.data(), path.Count()};
        if (name.back() == '\0') {
            name.remove_suffix(1);
        }
        Device device;
        u32 event_count = 0;
        if (name == "/dev/nvmap") {
            device = Device::Nvmap;
        } else if (name == "/dev/nvhost-ctrl-gpu" && client.Info().platform == Platform::Switch) {
            device = Device::ControlGpu;
            event_count = 3;
        } else if (name == "/dev/nvhost-ctrl" && client.Info().platform == Platform::Switch) {
            device = Device::HostControl;
            event_count = 64;
        } else {
            Unimplemented("nns::nvdrv::INvDrvServices::Open");
            error = kFileOperationFailed;
            return kSuccess;
        }
        for (u32 slot = 1; slot < files.size(); ++slot) {
            if (!files[slot]) {
                files[slot] = File{device, std::vector<Ref<Event>>(event_count)};
                fd = slot;
                error = kOk;
                return kSuccess;
            }
        }
        error = kFileOperationFailed;
        return kSuccess;
    }

    Result Close(u32 fd, u32& error) override {
        const std::scoped_lock lock{mutex};
        error = Check(fd);
        if (!error) {
            files[fd].reset();
        }
        return kSuccess;
    }

    Result QueryEvent(u32 fd, u32 id, u32& error, Ref<Event>& event) override {
        const std::scoped_lock lock{mutex};
        error = Check(fd);
        if (error) {
            return kSuccess;
        }
        auto& file = *files[fd];
        if (file.device == Device::HostControl) {
            constexpr u32 kAllocated = 0x10000000;
            const u32 slot = id & ~kAllocated;
            if (slot >= file.events.size() || !file.events[slot]) {
                error = kBadParameter;
            } else {
                event = file.events[slot];
            }
            return kSuccess;
        }
        if (file.device != Device::ControlGpu || !id || id > file.events.size()) {
            error = kBadParameter;
            return kSuccess;
        }
        auto& slot = file.events[id - 1];
        if (!slot) {
            slot = MakeRef<Event>();
        }
        event = slot;
        return kSuccess;
    }

    Result Ioctl(u32 fd, u32 request, In input, Out output, u32& error) override {
        const std::scoped_lock lock{mutex};
        error = Check(fd);
        if (!error) {
            auto& file = *files[fd];
            switch (file.device) {
            case Device::Nvmap:
                error = Nvmap(request, input, output);
                break;
            case Device::ControlGpu:
                error = ControlGpu(request, input, output);
                break;
            case Device::HostControl:
                error = HostControl(file, request, input, output);
                break;
            }
        }
        return kSuccess;
    }

    Result Ioctl2(u32 fd, u32, In, In, Out, u32& error) override {
        const std::scoped_lock lock{mutex};
        error = Check(fd);
        if (!error) {
            Unimplemented("nns::nvdrv::INvDrvServices::Ioctl2");
            error = kNotImplemented;
        }
        return kSuccess;
    }

    Result Ioctl3(u32 fd, u32 request, In input, Out output, Out extra, u32& error) override {
        const std::scoped_lock lock{mutex};
        error = Check(fd);
        if (!error) {
            if (files[fd]->device != Device::ControlGpu || request != kTpcMasks) {
                Unimplemented("nns::nvdrv::INvDrvServices::Ioctl3");
                error = kNotImplemented;
            } else if (extra.Count() < sizeof(u32)) {
                error = kBadParameter;
            } else {
                error = ControlGpu(request, input, output);
                if (!error) {
                    std::memcpy(extra.Bytes().data(), &kTpcMask, sizeof(kTpcMask));
                }
            }
        }
        return kSuccess;
    }

private:
    static constexpr u32 kTpcMasks = 0xc0184706;
    static constexpr u32 kTpcMask = 3;

    u32 Check(u32 fd) const {
        if (!transfer) {
            return kNotInitialized;
        }
        return fd < files.size() && files[fd] ? kOk : kInvalidState;
    }

    static u32 HostControl(File& file, u32 request, In input, Out output) {
        constexpr u32 kRegister = 0xc004001f;
        constexpr u32 kUnregister = 0xc0040020;
        if (request != kRegister && request != kUnregister) {
            Unimplemented("nns::nvdrv::INvDrvServices::Ioctl::HostControl");
            return kNotImplemented;
        }
        u32 slot;
        if (input.Count() < sizeof(slot) || output.Count() < sizeof(slot)) {
            return kBadParameter;
        }
        std::memcpy(&slot, input.Bytes().data(), sizeof(slot));
        if (slot >= file.events.size()) {
            return kBadParameter;
        }
        file.events[slot] = request == kRegister ? MakeRef<Event>() : Ref<Event>{};
        std::memcpy(output.Bytes().data(), &slot, sizeof(slot));
        return kOk;
    }

    static u32 ControlGpu(u32 request, In input, Out output) {
        if (request == 0xc0b04705) {
            constexpr Gm20bCharacteristics kCharacteristics{};
            std::array<u64, 2> header;
            constexpr auto kSize = sizeof(header) + sizeof(kCharacteristics);
            if (input.Count() < kSize || output.Count() < kSize) {
                return kBadParameter;
            }
            std::memcpy(header.data(), input.Bytes().data(), sizeof(header));
            if (header[0] < sizeof(kCharacteristics) || !header[1]) {
                return kBadParameter;
            }
            header[0] = sizeof(kCharacteristics);
            std::memcpy(output.Bytes().data(), header.data(), sizeof(header));
            std::memcpy(output.Bytes().data() + sizeof(header), &kCharacteristics, sizeof(kCharacteristics));
            return kOk;
        }
        auto write = [output](const auto& value) {
            if (output.Count() < sizeof(value)) {
                return kBadParameter;
            }
            std::memcpy(output.Bytes().data(), &value, sizeof(value));
            return kOk;
        };
        if (request == 0x80044701) {
            constexpr u32 kZcullContextSize = 1;
            return write(kZcullContextSize);
        }
        if (request == 0x80284702) {
            constexpr std::array<u32, 10> kZcullInfo{32, 32, 1024, 2048, 32, 32, 192, 32, 64, 16};
            return write(kZcullInfo);
        }
        if (request != kTpcMasks) {
            Unimplemented("nns::nvdrv::INvDrvServices::Ioctl::ControlGpu");
            return kNotImplemented;
        }
        std::array<u32, 6> args{};
        if (input.Count() < sizeof(args) || output.Count() < sizeof(args)) {
            return kBadParameter;
        }
        std::memcpy(args.data(), input.Bytes().data(), sizeof(args));
        args[4] = kTpcMask;
        std::memcpy(output.Bytes().data(), args.data(), sizeof(args));
        return kOk;
    }

    u32 Nvmap(u32 request, In input, Out output) {
        const u32 size = (request >> 16) & 0x3fff;
        std::array<u32, 8> args{};
        if (size > sizeof(args) || input.Count() < size || output.Count() < size || !size) {
            return kBadParameter;
        }
        std::memcpy(args.data(), input.Bytes().data(), size);
        const u32 error = MapCommand(request, args);
        if (!error) {
            std::memcpy(output.Bytes().data(), args.data(), size);
        }
        return error;
    }

    u32 MapCommand(u32 request, std::array<u32, 8>& args) {
        constexpr u32 kPageSize = 4096;
        constexpr u32 kCreate = 0xc0080101;
        constexpr u32 kFromId = 0xc0080103;
        constexpr u32 kAlloc = 0xc0200104;
        constexpr u32 kFree = 0xc0180105;
        constexpr u32 kParam = 0xc00c0109;
        constexpr u32 kGetId = 0xc008010e;
        const std::scoped_lock lock{maps->mutex};
        auto& mappings = maps->mappings;
        if (request == kCreate) {
            if (!args[0]) {
                return kBadParameter;
            }
            if (mapping_count >= 8191 || !maps->next_handle) {
                return kInsufficientMemory;
            }
            args[1] = maps->next_handle++;
            mappings.emplace(args[1], Mapping{this, &client, args[0]});
            ++mapping_count;
            return kOk;
        }
        if (request != kFromId && request != kAlloc && request != kFree && request != kParam &&
            request != kGetId) {
            Unimplemented("nns::nvdrv::INvDrvServices::Ioctl::Nvmap");
            return kNotImplemented;
        }
        const auto it = mappings.find(request == kGetId ? args[1] : args[0]);
        if (it == mappings.end() || it->second.owner != this) {
            return kBadValue;
        }
        auto& map = it->second;
        switch (request) {
        case kFromId:
            if (map.refs == std::numeric_limits<u32>::max()) {
                return kInsufficientMemory;
            }
            ++map.refs;
            args[1] = it->first;
            break;
        case kGetId:
            args[0] = it->first;
            break;
        case kAlloc: {
            const u64 address = args[6] | (static_cast<u64>(args[7]) << 32);
            const u32 align = std::max(args[3], kPageSize);
            if (map.allocation || !std::has_single_bit(align) || !address || address % kPageSize ||
                !client.Memory().Access(address, map.size, MemoryPermission::ReadWrite)) {
                return kBadParameter;
            }
            map.allocation = Allocation{address, align, args[4] & 0xff, (args[2] & 2) != 0};
            break;
        }
        case kParam: {
            const auto& a = map.allocation;
            const std::array<u32, 6> values{map.size,
                                            a ? a->alignment : kPageSize,
                                            a ? static_cast<u32>(a->address) : 0,
                                            a ? 0x40000000u : 0,
                                            a ? a->kind : 0,
                                            0};
            if (!args[1] || args[1] > values.size()) {
                return kBadParameter;
            }
            args[2] = values[args[1] - 1];
            break;
        }
        case kFree:
            std::fill_n(args.begin() + 2, 4, 0u);
            if (!--map.refs) {
                if (map.allocation) {
                    const auto& allocation = *map.allocation;
                    std::memcpy(&args[2], &allocation.address, sizeof(u64));
                    args[4] = map.size;
                    args[5] = allocation.uncached;
                }
                mappings.erase(it);
                --mapping_count;
            }
            break;
        }
        return kOk;
    }

    Process& client;
    std::mutex mutex;
    Ref<TransferMemory> transfer;
    std::optional<ipc::AppletResourceUserId> aruid;
    bool firmware_margin = false;
    std::array<std::optional<File>, 256> files;
    std::shared_ptr<Directory> maps;
    u32 mapping_count = 0;
};

} // namespace

std::shared_ptr<Directory> Maps(ServiceRegistry& registry) {
    if (!registry.nvmap) {
        registry.nvmap = std::make_shared<Directory>();
    }
    return registry.nvmap;
}

std::optional<u64> Resolve(Directory& maps, Process& client, u32 id, u32 offset, u32 size) {
    const std::scoped_lock lock{maps.mutex};
    const auto address = maps.Address(client, id, offset, size);
    if (!address || !client.Memory().Access(*address, size, MemoryPermission::ReadWrite)) {
        return std::nullopt;
    }
    return address;
}

std::vector<std::byte> Snapshot(Directory& maps, Process& client, u32 id, u32 offset, u32 size) {
    const std::scoped_lock lock{maps.mutex};
    const auto address = maps.Address(client, id, offset, size);
    memory::Pins pins{client.Memory()};
    const auto* data = address ? pins.Access(*address, size, MemoryPermission::ReadWrite) : nullptr;
    if (!data) {
        return {};
    }
    const auto bytes = std::as_bytes(std::span{data, size});
    return {bytes.begin(), bytes.end()};
}

void Register(ServiceRegistry& registry) {
    registry.Register(INvDrvServices::kInfo, [maps = Maps(registry)](Process& client) {
        return std::make_shared<Driver>(client, maps);
    });
}

} // namespace lichii::os::service::nv
