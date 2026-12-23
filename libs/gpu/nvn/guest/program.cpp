// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Copyright 2026 Amberlith contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/guest/guest.hpp"

#include <algorithm>

namespace lichii::gpu::nvn {
namespace {

using Bytes = std::span<const std::byte>;

u32 Word(Bytes bytes, std::size_t offset) {
    u32 word;
    std::memcpy(&word, bytes.data() + offset, sizeof(word));
    return word;
}

std::optional<shader::Tessellation> Evaluation(Bytes control) {
    const auto domain = Word(control, 0x738);
    const auto spacing = Word(control, 0x73c);
    const auto winding = Word(control, 0x744);
    if ((domain != 4 && domain != 7) || (spacing != 0x202 && spacing != 0x8e7b && spacing != 0x8e7c) ||
        Word(control, 0x740) || (winding != 0x900 && winding != 0x901)) {
        return {};
    }
    return shader::Tessellation{domain == 4 ? shader::TessDomain::Triangles : shader::TessDomain::Quads,
                                spacing == 0x202    ? shader::TessSpacing::Equal
                                : spacing == 0x8e7b ? shader::TessSpacing::FractionalOdd
                                                    : shader::TessSpacing::FractionalEven,
                                winding == 0x900 ? shader::TessOutput::CounterClockwise
                                                 : shader::TessOutput::Clockwise};
}

std::optional<shader::FeedbackLayout> Feedback(Bytes control) {
    const auto byte = [&](u32 offset) { return std::to_integer<u32>(control[offset]); };
    const auto groups = byte(0x6e8);
    const auto stride = byte(0x6dc) | (byte(0x6dd) << 8);
    if (byte(0x6e4) || !groups || groups > 128 || !stride || stride > 512 || stride % 4) {
        return {};
    }
    for (u32 i = 1; i < 4; ++i) {
        if (byte(0x6e8 + i) || byte(0x6dc + 2 * i) || byte(0x6dd + 2 * i)) {
            return {};
        }
    }
    shader::FeedbackLayout layout{stride, {}};
    for (u32 i = 0; i < groups; ++i) {
        const auto location = byte(0xdc + i), first = byte(0x2dc + i), count = byte(0x4dc + i);
        if ((location && (location < 32 || location >= 64)) || first >= 4 || !count || count > 4 - first) {
            return {};
        }
        const auto base = location ? 32 + 4 * (location - 32) : 28;
        for (u32 j = 0; j < count; ++j) {
            layout.slots.push_back(static_cast<u8>(base + first + j));
        }
    }
    if (layout.slots.size() * 4 != stride) {
        return {};
    }
    return layout;
}

bool ValidLinkage(Bytes map, const ProgramStage& stage) {
    const auto field = [&](u32 at) { return Word(map, at); };
    const auto fits = [&](u32 offset, u64 count, u32 stride) {
        return offset >= 80 && offset % 4 == 0 && offset <= map.size() &&
               count <= (map.size() - offset) / stride;
    };
    const u32 absolute = field(28), table = field(36), labels = field(40), code = field(48);
    const u32 calls = field(56), call_offset = field(60), functions = field(64), targets = field(68);
    const u32 entries = field(76);
    const auto capacity = stage.constants.size() / sizeof(u32);
    if (field(0) != 0xfabffabc || field(20) != map.size() || absolute > 1 || !labels || !calls || !entries ||
        table > capacity || entries > capacity - table || !fits(code, labels, 4) ||
        !fits(call_offset, calls, 16)) {
        return false;
    }
    const bool sorted = field(8) > 1 || (field(8) == 1 && field(12) >= 9);
    u32 total{};
    auto remaining = map.size() / sizeof(u32);
    for (u32 i = 0; i < calls; ++i) {
        const u32 call = call_offset + 16 * i;
        const u32 n = field(call), array = field(call + 4), at = field(call + 8), uniform = field(call + 12);
        const u64 end = static_cast<u64>(at) + n;
        if (!n || n > remaining || !array || array > entries - total || uniform >= 0x80000000u ||
            array > 0x80000000u - uniform || !fits(functions, end, 4) || !fits(targets, end, 4)) {
            return false;
        }
        remaining -= n;
        total += array;
        for (u32 j = at; j < end; ++j) {
            if (sorted && j > at && field(functions + 4 * (j - 1)) > field(functions + 4 * j)) {
                return false;
            }
            const auto label = field(targets + 4 * j);
            if (label >= labels) {
                return false;
            }
            const auto offset = field(code + 4 * label);
            const auto magnitude = !absolute && (offset >> 31) ? 0u - offset : offset;
            if (offset != ~0u && ((offset & 7) || magnitude >= sizeof(stage.header) + stage.code.size())) {
                return false;
            }
        }
    }
    return total == entries;
}

} // namespace

const GuestProgram* Guest::FindProgram(u64 address) const {
    const auto it = programs_.find(address);
    if (it == programs_.end() || !Device(device_.address) ||
        memory_.Read<ProgramRecord>(address) != it->second.record) {
        return nullptr;
    }
    return &it->second;
}

std::optional<shader::TranslateRequest> ProgramStage::Request(shader::HostCaps caps,
                                                              shader::PipelineFacts facts) const& {
    if (subroutines) {
        return {};
    }
    facts.code_address = code_address;
    facts.feedback = feedback;
    facts.tessellation = tessellation;
    shader::TranslateRequest request{shader::GuestIsa::Maxwell, stage, code, header, facts, caps};
    if (!constants.empty()) {
        request.read_constant = [this](u32 bank, u32 offset) -> std::optional<u32> {
            if (bank != 1 || offset % 4 || offset >= constants.size()) {
                return {};
            }
            return Word(constants, offset);
        };
    }
    return request;
}

Result GuestProgram::SetShaders(Memory memory, MappedResources& resources, u64 address, u64 serial, i32 count,
                                u64 shaders, bool extended) {
    struct Data {
        u64 data, control;
    };
    if (count < 1 || count > 6 || !shaders) {
        return 0;
    }
    const auto stride = sizeof(Data) + (extended ? sizeof(u64) : 0);
    const auto pairs = memory.ReadBytes({shaders, stride * static_cast<u64>(count)});
    if (pairs.empty()) {
        return std::unexpected(Error::InvalidMemory);
    }
    GuestProgram pending{{.serial = serial}};
    for (std::size_t i = 0; i < pairs.size(); i += stride) {
        Data pair;
        std::memcpy(&pair, pairs.data() + i, sizeof(pair));
        if (!pair.data || !pair.control || pair.data % 256 || pair.control % 8) {
            return 0;
        }
        const auto control = memory.ReadBytes({pair.control, 0x7c1});
        if (control.empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
        const auto format = Word(control, 8);
        const auto index = Word(control, 0x714);
        if (Word(control, 0) != 0x98761234 || Word(control, 4) != 1 || format < 5 || format > 16 ||
            Word(control, 0xc) != 0x120 || Word(control, 0x10) != 0xb || index >= 6) {
            return 0;
        }
        if (!(kGraphicsStageMask & (1u << index)) ||
            (index == 0 && Word(control, 0x74c) && Word(control, 0x758))) {
            return std::unexpected(Error::Unsupported);
        }
        const auto constants = Word(control, 0x700);
        const auto size = Word(control, 0x704);
        const auto entry = Word(control, 0x708);
        constexpr u32 header_bytes = 80;
        if (pending.stages[index] || size >> 24 || size % 256 || constants % 256 || constants > size ||
            entry < 0x30 || entry % 8 || entry > constants || constants - entry < header_bytes + 16) {
            return 0;
        }
        if (constants - entry > 128 * 1024 || size - constants > 64 * 1024) {
            return std::unexpected(Error::Unsupported);
        }
        const auto pin = resources.Shader(pair.data, size);
        if (!pin) {
            return 0;
        }
        const auto& [pool, range] = pin->value;
        const auto bytes = memory.ReadBytes({pool.description.storage.address + range.offset, size});
        if (bytes.empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
        auto& stage = pending.stages[index].emplace();
        if (index == 0 && control[0x6ec] != std::byte{}) {
            stage.feedback = Feedback(control);
            if (!stage.feedback) {
                return std::unexpected(Error::Unsupported);
            }
        }
        std::memcpy(stage.header.data(), bytes.data() + entry, header_bytes);
        if ((stage.header.front() & 0x3fff) != (index == 0 ? 0x461u : index == 1 ? 0x1462u : 0xc61u)) {
            return 0;
        }
        if (index == kEvaluationStage) {
            stage.stage = shader::Stage::TessEvaluation;
            stage.tessellation = Evaluation(control);
            if (format >= 16 || !stage.tessellation || control[0x6ec] != std::byte{}) {
                return std::unexpected(Error::Unsupported);
            }
        } else {
            stage.stage = index == 0 ? shader::Stage::Vertex : shader::Stage::Fragment;
        }
        stage.source = range;
        stage.format = format;
        stage.code_address = static_cast<u32>(pair.data + entry + header_bytes);
        stage.early_tests = index == 1 && control[0x718] != std::byte{};
        stage.subroutines = format >= 7 && control[0x7c0] != std::byte{};
        stage.code.assign(bytes.begin() + entry + header_bytes, bytes.begin() + constants);
        stage.constants.assign(bytes.begin() + constants, bytes.end());
        pending.record.stages[index] = {pair.data, entry, static_cast<u16>(constants / 256),
                                        static_cast<u16>((size - constants) / 256)};
    }
    if (!memory.Write(address, pending.record)) {
        return std::unexpected(Error::InvalidMemory);
    }
    *this = std::move(pending);
    return 1;
}

bool GuestProgram::Link(Memory memory, i32 count, u64 maps) {
    const auto required =
        std::ranges::count_if(stages, [](const auto& stage) { return stage && stage->subroutines; });
    if (!maps || count <= 0 || count != required) {
        return false;
    }
    const auto pointers = memory.ReadBytes({maps, sizeof(u64) * static_cast<u64>(count)});
    if (pointers.empty()) {
        return false;
    }
    std::array<std::vector<std::byte>, kEvaluationStage + 1> pending;
    for (std::size_t i = 0; i < pointers.size(); i += sizeof(u64)) {
        u64 address;
        std::memcpy(&address, pointers.data() + i, sizeof(address));
        const auto header = memory.ReadBytes({address, 80});
        if (header.empty()) {
            return false;
        }
        const auto size = Word(header, 20);
        if (size < 80 || size > 16u << 20) {
            return false;
        }
        const auto bytes = memory.ReadBytes({address, size});
        if (bytes.empty()) {
            return false;
        }
        std::vector<std::byte> snapshot(bytes.begin(), bytes.end());
        const auto index = Word(snapshot, 4);
        if (index >= stages.size() || !stages[index] || !stages[index]->subroutines ||
            !pending[index].empty() || !ValidLinkage(snapshot, *stages[index])) {
            return false;
        }
        pending[index] = std::move(snapshot);
    }
    for (std::size_t i = 0; i < stages.size(); ++i) {
        if (stages[i]) {
            stages[i]->linkage = std::move(pending[i]);
        }
    }
    return true;
}

} // namespace lichii::gpu::nvn
