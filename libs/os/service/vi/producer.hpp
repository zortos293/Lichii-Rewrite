#pragma once

#include "os/service/nv/register.hpp"

namespace lichii::os::service::vi {

constexpr u32 kWidth = 1280;
constexpr u32 kHeight = 720;

struct GraphicBuffer {
    u32 magic, width, height, stride, format, usage, pid, refcount, fds, ints;
    u32 unknown, id, reserved, native_magic, native_pid, type, native_usage, native_format;
    u32 extended_format, native_stride, size, planes, padding;
    u32 plane_width, plane_height, color_low, color_high, layout, pitch, handle, offset;
    u32 kind, block_height_log2, scan, second_field, flags_low, flags_high, size_low, size_high;
    std::array<u32, 6> compression;
    std::array<u32, 46> unused;

    bool Valid() const;
    std::optional<u64> Address(nv::Directory& maps, Process& client) const {
        return nv::Resolve(maps, client, id, offset, size);
    }
};
static_assert(sizeof(GraphicBuffer) == 364);

class Producer {
public:
    Result Transact(Process& client, nv::Directory& maps, u32 code, std::span<const u8> input,
                    std::span<u8> output);
    bool HasBuffers() const { return !slots_.empty(); }
    Ref<Event> available = MakeRef<Event>();

private:
    struct Slot {
        GraphicBuffer buffer;
        u64 address;
        bool dequeued = false;
        bool requested = false;
    };
    bool Configure(Process& client, nv::Directory& maps, std::span<const u32> args);
    Result Dequeue(Process& client, nv::Directory& maps, std::span<const u32> args, std::span<u8> output);
    void UpdateAvailability(Process& client, nv::Directory& maps);
    std::map<u32, Slot> slots_;
    u32 api_ = 0;
};

} // namespace lichii::os::service::vi
