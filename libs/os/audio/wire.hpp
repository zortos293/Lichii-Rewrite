// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>

#include "base/types.hpp"

namespace lichii::os::audio::wire {

struct UpdateHeader {
    u32 revision;
    u32 behaviour_size;
    u32 pool_size;
    u32 voice_size;
    u32 resource_size;
    u32 effect_size;
    u32 mix_size;
    u32 sink_size;
    u32 performance_size;
    u32 splitter_size;
    u32 render_info_size;
    u32 reserved[4];
    u32 total_size;
};

struct BehaviourIn {
    u32 revision;
    u32 reserved;
    u64 flags;
};

struct ErrorOut {
    u32 code;
    u32 reserved;
    u64 address;
};

struct BehaviourOut {
    ErrorOut errors[10];
    u32 count;
    u8 reserved[12];
};

struct PoolIn {
    u64 address;
    u64 size;
    u32 state;
    u8 in_use;
    u8 reserved[11];
};

struct PoolOut {
    u32 state;
    u8 reserved[12];
};

struct ResourceIn {
    u32 id;
    f32 volumes[24];
    u8 in_use;
    u8 reserved[11];
};

struct WaveBufferIn {
    u64 address;
    u64 size;
    i32 start;
    i32 end;
    u8 loop;
    u8 ended;
    u8 sent;
    u8 reserved;
    i32 loop_count;
    u64 context;
    u64 context_size;
    u32 loop_start;
    u32 loop_end;
};

struct VoiceIn {
    u32 id;
    u32 node_id;
    u8 is_new;
    u8 in_use;
    u8 play_state;
    u8 format;
    u32 sample_rate;
    i32 priority;
    i32 sort_order;
    u32 channel_count;
    f32 pitch;
    f32 volume;
    u8 biquads[24];
    u32 wave_buffer_count;
    u16 wave_buffer_index;
    u8 reserved0[6];
    u64 data_address;
    u64 data_size;
    u32 mix_id;
    u32 splitter_id;
    WaveBufferIn wave_buffers[4];
    u32 resources[6];
    u8 clear_drop;
    u8 flush_count;
    u8 reserved1[2];
    u8 flags;
    u8 reserved2;
    u8 quality;
    u8 reserved3[0x11];
};

struct VoiceOut {
    u64 played;
    u32 consumed;
    u8 dropped;
    u8 reserved[3];
};

struct EffectIn {
    u8 type;
    u8 is_new;
    u8 enabled;
    u8 reserved0;
    u32 mix_id;
    u64 workbuffer;
    u64 workbuffer_size;
    u32 process_order;
    u32 reserved1;
    u8 specific[0xA0];
};

struct EffectOut {
    u8 state;
    u8 reserved[15];
};

struct AuxSpecific {
    i8 inputs[24];
    i8 outputs[24];
    u32 count;
    u32 sample_rate;
    u32 count_max;
    u32 count_limit;
    u64 send_info;
    u64 send;
    u64 return_info;
    u64 return_;
    u32 sample_size;
    u32 sample_count;
    u32 mix_sample_count;
};

struct LimiterSpecific {
    i8 inputs[6];
    i8 outputs[6];
    u16 channel_count_max;
    u16 channel_count;
    u32 sample_rate;
    i32 look_ahead_time_max;
    i32 attack_time;
    i32 release_time;
    i32 look_ahead_time;
    f32 attack;
    f32 release;
    f32 threshold;
    f32 input_gain;
    f32 output_gain;
    i32 look_ahead_min;
    i32 look_ahead_max;
    u8 state;
    u8 statistics;
    u8 statistics_reset;
    u8 mode;
};

struct MixIn {
    f32 volume;
    u32 sample_rate;
    u32 buffer_count;
    u8 in_use;
    u8 dirty;
    u8 reserved0[2];
    i32 mix_id;
    u32 effect_count;
    u32 node_id;
    u8 reserved1[8];
    f32 volumes[24][24];
    i32 destination;
    u32 splitter;
    u8 reserved2[4];
};

struct DeviceSpecific {
    char name[0x100];
    u32 input_count;
    i8 inputs[6];
    u8 reserved;
    u8 downmix;
    f32 downmix_coefficients[4];
};

struct CircularSpecific {
    u64 address;
    u32 size;
    u32 input_count;
    u32 sample_count;
    u32 previous;
    u8 format;
    u8 reserved0[3];
    i8 inputs[6];
    u8 reserved1[6];
};

struct SinkIn {
    u8 type;
    u8 in_use;
    u8 reserved0[2];
    u32 node_id;
    u8 reserved1[0x18];
    u8 specific[0x120];
};

struct SinkOut {
    u32 write_offset;
    u8 reserved[0x1C];
};

struct PerformanceIn {
    u32 node_id;
    u8 reserved[12];
};

struct PerformanceOut {
    u32 history_size;
    u8 reserved[12];
};
static_assert(sizeof(UpdateHeader) == 0x40 && sizeof(BehaviourIn) == 0x10 && sizeof(BehaviourOut) == 0xb0);
static_assert(sizeof(PoolIn) == 0x20 && sizeof(PoolOut) == 0x10);
static_assert(sizeof(ResourceIn) == 0x70 && sizeof(WaveBufferIn) == 0x38);
static_assert(sizeof(VoiceIn) == 0x170 && sizeof(VoiceOut) == 0x10 && offsetof(VoiceIn, quality) == 0x15e);
static_assert(sizeof(EffectIn) == 0xc0 && sizeof(EffectOut) == 0x10);
static_assert(offsetof(AuxSpecific, send_info) == 0x40 && offsetof(LimiterSpecific, mode) == 0x43);
static_assert(sizeof(MixIn) == 0x930 && offsetof(MixIn, destination) == 0x924);
static_assert(offsetof(DeviceSpecific, inputs) == 0x104 && offsetof(CircularSpecific, inputs) == 0x1c);
static_assert(sizeof(SinkIn) == 0x140 && sizeof(SinkOut) == 0x20);
static_assert(sizeof(PerformanceIn) == 0x10 && sizeof(PerformanceOut) == 0x10);

} // namespace lichii::os::audio::wire
