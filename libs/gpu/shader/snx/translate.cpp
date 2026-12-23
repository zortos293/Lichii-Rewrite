// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
#include "gpu/shader/translator.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <string_view>
#include <utility>

extern "C" {
#include <nx/gpu/shader/sm86.h>
#include <nx/gpu/shader/translator.h>
}

#include "gpu/shader/snx/module.hpp"

namespace lichii::gpu::shader {
namespace {

std::mutex g_translator;
thread_local const ConstantReader* g_reader{};

int ReadConstant(u32 bank, u32 offset, u32* out) {
    if (const auto word = (*g_reader)(bank, offset)) {
        *out = *word;
        return 1;
    }
    return 0;
}

class Settings {
    std::lock_guard<std::mutex> lock{g_translator};
    ShCaps caps = g_spirv_translate;
    int ampere = g_shader_sm86;
    decltype(g_shader_cb_read) read = g_shader_cb_read;
    decltype(g_shader_cb_fold) fold = g_shader_cb_fold;

public:
    explicit Settings(const TranslateRequest& request) {
        const auto& host = request.caps;
        g_spirv_translate = {};
        g_spirv_translate.tex_array = SNX_TEX_ARRAY;
        g_spirv_translate.uniform_cbufs = host.uniform_buffers;
        g_spirv_translate.float16 = host.float16;
        g_spirv_translate.float64 = host.float64;
        g_spirv_translate.quad = host.quad;
        g_spirv_translate.quad_compute = host.quad;
        g_spirv_translate.geometry = host.geometry;
        g_spirv_translate.tessellation = host.tessellation;
        g_spirv_translate.output_layer = host.output_layer;
        g_spirv_translate.draw_parameters = host.draw_parameters;
        g_shader_sm86 = request.isa == GuestIsa::Ampere;
        g_reader = &request.read_constant;
        g_shader_cb_read = request.read_constant ? ReadConstant : nullptr;
        g_shader_cb_fold = nullptr;
    }

    ~Settings() {
        g_spirv_translate = caps;
        g_shader_sm86 = ampere;
        g_shader_cb_read = read;
        g_shader_cb_fold = fold;
        g_reader = nullptr;
    }
};

constexpr std::array kStages{ST_VS, ST_TCS, ST_TES, ST_GS, ST_FS, ST_CS, ST_TS, ST_MS};
constexpr u32 kMaxwellHeader = 80;

std::optional<Refusal> Validate(const TranslateRequest& request) {
    const auto& facts = request.facts;
    const bool evaluation = request.stage == Stage::TessEvaluation;
    if (facts.tessellation.has_value() != evaluation ||
        ((evaluation || !facts.last_pre_raster) &&
         (request.isa != GuestIsa::Maxwell || !request.caps.tessellation)) ||
        (!facts.last_pre_raster && (request.stage != Stage::Vertex || facts.feedback || facts.clip_mask))) {
        return Refusal{"tessellation", 0, "requires a Maxwell patch vertex or evaluation stage"};
    }
    if (const auto& mode = facts.tessellation) {
        if ((mode->domain != TessDomain::Triangles && mode->domain != TessDomain::Quads) ||
            mode->spacing > TessSpacing::FractionalEven ||
            (mode->output != TessOutput::Clockwise && mode->output != TessOutput::CounterClockwise) ||
            facts.integer_targets || facts.signed_targets) {
            return Refusal{"tessellation", 0, "unsupported evaluation mode"};
        }
    }
    if (facts.clip_mask > 0xff) {
        return Refusal{"clip distances", 0, "invalid clip mask"};
    }
    if (const auto& axes = request.facts.viewport_swizzle; axes != kIdentitySwizzle) {
        if ((request.stage != Stage::Vertex && !evaluation) || request.isa != GuestIsa::Maxwell ||
            !facts.last_pre_raster) {
            return Refusal{"viewport swizzle", 0, "requires the final Maxwell pre-raster stage"};
        }
        if (std::ranges::any_of(axes, [](ViewportAxis axis) { return axis > ViewportAxis::NegativeW; })) {
            return Refusal{"viewport swizzle", 0, "invalid position selector"};
        }
    }
    if (const auto& layout = request.facts.feedback) {
        if (request.stage != Stage::Vertex || request.isa != GuestIsa::Maxwell ||
            !request.caps.max_feedback_stride) {
            return Refusal{"transform feedback", 0, "vertex output capture unavailable"};
        }
        if (layout->slots.empty() || layout->slots.size() > 128 ||
            layout->stride < layout->slots.size() * sizeof(u32) || layout->stride % sizeof(u32) ||
            layout->stride > request.caps.max_feedback_stride ||
            layout->stride > std::numeric_limits<u16>::max()) {
            return Refusal{"transform feedback", 0, "invalid vertex output layout or stride"};
        }
        std::array<bool, 160> used{};
        for (auto slot : layout->slots) {
            if (slot < 28 || slot >= used.size() || std::exchange(used[slot], true)) {
                return Refusal{"transform feedback", 0, "unsupported or repeated output word"};
            }
        }
    }
    const bool ampere = request.isa == GuestIsa::Ampere;
    const auto bytes = request.code.size();
    const auto header = request.stage == Stage::Compute ? 0u : ampere ? 32u : 20u;
    if (request.header.size() != header) {
        return Refusal{"SPH", 0, std::format("expected {} header words", header)};
    }
    if (bytes < 16 || bytes % (ampere ? 16 : 8) != 0 ||
        bytes > (ampere ? std::numeric_limits<u32>::max() : 16384 * 8 - kMaxwellHeader)) {
        return Refusal{"program", 0, "empty, truncated or oversized instruction stream"};
    }
    if (std::ranges::contains(request.facts.local_size, 0u) ||
        request.facts.shared_bytes > std::numeric_limits<int>::max()) {
        return Refusal{"workgroup", 0, "invalid workgroup or shared memory size"};
    }
    if (std::to_underlying(request.stage) >= kStages.size() || request.stage == Stage::Task ||
        request.stage == Stage::Mesh) {
        return Refusal{"stage", 0, "unsupported stage or missing mesh control data"};
    }
    return {};
}

constexpr std::string_view kMemoryHandle = "texture handle requires a memory evaluator";

bool Matches(std::string_view reason, std::string_view name, u64 word, bool ampere) {
    if (reason == kMemoryHandle) {
        return name.starts_with("TEX") || name.starts_with("TLD") || name.starts_with("TX") ||
               name.starts_with("TMML");
    }
    if (!ampere && name == "AST" && reason.starts_with("AST addr ")) {
        return reason == std::format("AST addr {} count {} idxreg {} reg {}", (word >> 20) & 1023,
                                     ((word >> 47) & 3) + 1, (word >> 8) & 255, word & 255);
    }
    if (ampere && reason.starts_with(name) && reason.substr(name.size()).starts_with(" dimension ")) {
        return reason == std::format("{} dimension {}", name, word >> 61);
    }
    const auto pos = reason.find(name);
    return pos != reason.npos && (pos == 0 || reason[pos - 1] == ' ') &&
           (pos + name.size() == reason.size() || reason[pos + name.size()] == ' ');
}

Refusal Diagnose(const TranslateRequest& request, std::string reason) {
    const bool ampere = request.isa == GuestIsa::Ampere;
    std::optional<Refusal> match;
    for (u32 offset = 0; offset < request.code.size(); offset += ampere ? 16 : 8) {
        if (!ampere && offset % 32 == 0) {
            continue;
        }
        u64 words[2]{};
        std::memcpy(words, request.code.data() + offset, ampere ? 16 : 8);
        std::string_view name;
        if (ampere) {
            Sm86Insn instruction{};
            if (sm86_decode(words[0], words[1], &instruction)) {
                name = sm86_ops[instruction.op].name;
            }
        } else if (const auto* op = decode(words[0])) {
            name = op->name;
        }
        std::string opcode;
        if (name.empty()) {
            if (!reason.starts_with("unknown opcode")) {
                continue;
            }
            opcode = std::format("opcode {:#x}", ampere ? words[0] & 0xfff : words[0] >> 48);
            name = opcode;
        } else if (!Matches(reason, name, words[0], ampere)) {
            continue;
        }
        if (match) {
            return {match->instruction, 0, reason + " (ambiguous instruction offset)"};
        }
        match = Refusal{std::string(name), offset, reason};
    }
    if (match) {
        return *match;
    }
    return {"program", 0, reason.empty() ? "translation failed" : reason};
}

using Module = std::unique_ptr<u32, decltype(&std::free)>;

Module Emit(const TranslateRequest& request, ShaderInfo& info, std::size_t& size) {
    const auto stage = kStages[std::to_underlying(request.stage)];
    const auto& caps = request.caps;
    const auto& facts = request.facts;
    std::ranges::copy(facts.local_size, info.cs_local);
    info.shared_size = static_cast<int>(facts.shared_bytes);
    info.flow_base = facts.code_address - kMaxwellHeader;
    info.attr_int_mask = facts.integer_attributes;
    info.attr_sint_mask = facts.signed_attributes;
    info.rt_int_mask = facts.integer_targets;
    if (const auto& mode = facts.tessellation) {
        info.rt_int_mask = u32{std::to_underlying(mode->domain)} |
                           u32{std::to_underlying(mode->spacing)} << 4 |
                           u32{std::to_underlying(mode->output)} << 8;
    }
    info.rt_sint_mask = facts.signed_targets;
    info.tex_int_mask = facts.integer_textures;
    info.tex_sint_mask = facts.signed_textures;
    info.clip_enable = facts.clip_mask;
    if (!facts.last_pre_raster) {
        info.clip_enable |= SNX_SH_NOT_LAST;
    }
    if (facts.viewport_swizzle != kIdentitySwizzle) {
        info.clip_enable |= SNX_SH_SWIZZLE;
        for (u32 i = 0; i < facts.viewport_swizzle.size(); ++i) {
            const u32 code = std::to_underlying(facts.viewport_swizzle[i]);
            info.clip_enable |= code << (SNX_SH_SWIZZLE_SHIFT + 4 * i);
        }
    }
    if (const auto& layout = facts.feedback) {
        info.xfb.stride[0] = static_cast<u16>(layout->stride);
        info.xfb.count[0] = static_cast<u8>(layout->slots.size());
        std::ranges::copy(layout->slots, info.xfb.layout[0]);
    }
    const auto flush = std::to_underlying(caps.flush);
    const bool warp = caps.lanes == Lanes::Warp32;
    if (request.isa == GuestIsa::Ampere) {
        const int lanes = warp ? SM86_LANES_WARP : caps.lanes == Lanes::Quad ? SM86_LANES_QUAD : 0;
        const auto* code = reinterpret_cast<const u8*>(request.code.data());
        const auto* header = request.header.empty() ? nullptr : request.header.data();
        return {sm86_to_spirv_ftz(code, static_cast<u32>(request.code.size()), stage, header, &info, &size,
                                  flush, lanes),
                std::free};
    }
    std::vector<u64> program((kMaxwellHeader + request.code.size()) / sizeof(u64));
    if (!request.header.empty()) {
        std::memcpy(program.data(), request.header.data(), kMaxwellHeader);
    }
    std::memcpy(program.data() + kMaxwellHeader / sizeof(u64), request.code.data(), request.code.size());
    return {shader_to_spirv(reinterpret_cast<const u8*>(program.data()),
                            static_cast<u32>(program.size() * sizeof(u64)), stage, &info, &size, flush,
                            caps.preserve_float32, caps.preserve_float64, warp),
            std::free};
}

bool SetImageTypes(ShaderInfo& next, const ShaderInfo& info, const PipelineFacts& facts) {
    for (u32 i = 0; i < static_cast<u32>(info.nimg); ++i) {
        const auto format = facts.storage_formats[i];
        const auto& image = info.img[i];
        if (format == StorageFormat::Unknown || image.kind == 1) {
            continue;
        }
        if (format >= StorageFormat::Rgba32Sint && format <= StorageFormat::R32Sint) {
            next.img_sint_mask |= 1u << i;
        } else if ((format >= StorageFormat::Rgba32Uint) != (image.bindless != 0)) {
            next.img_int_mask |= 1u << i;
        }
    }
    return next.img_int_mask != 0 || next.img_sint_mask != 0;
}

std::expected<Resource, Refusal> Describe(const Descriptor& descriptor, const ShaderInfo& info,
                                          const TranslateRequest& request) {
    const auto binding = descriptor.binding;
    auto resource = [&](auto source) { return Resource{descriptor.set, binding, source}; };
    if (binding < SNX_VKB_SSBO) {
        if (binding >= request.caps.uniform_buffers && !descriptor.storage_buffer) {
            return std::unexpected(Refusal{"descriptor", 0, "uniform bank needs a storage descriptor"});
        }
        return resource(UniformBuffer{binding, info.cbuf_max[binding], descriptor.storage_buffer});
    }
    if (binding < SNX_VKB_TEX) {
        const auto i = binding - SNX_VKB_SSBO;
        const auto key = info.gbuf_cbuf_off[i];
        StorageBuffer buffer{{SH_GBUF_BANK(key), SH_GBUF_OFFSET(key)},
                             bool(info.gbuf_rmask & (1u << i)),
                             bool(info.gbuf_wmask & (1u << i)),
                             {},
                             {},
                             bool(SH_GBUF_TABLE_SSBO(key))};
        if (SH_GBUF_INDIRECT(key)) {
            buffer.indirect_byte_offset = SH_GBUF_CELL(key);
        } else if (SH_GBUF_TABLE(key)) {
            buffer.table_window = SH_GBUF_TABLE_WINDOW(key);
        }
        return resource(buffer);
    }
    if (binding < SNX_VKB_IMG) {
        const auto& t = info.tex[binding - SNX_VKB_TEX];
        if (t.flags & SNX_TEX_MEMORY) {
            return std::unexpected(Diagnose(request, std::string(kMemoryHandle)));
        }
        Texture texture{{t.bl_cbuf, t.cbuf_off * 4},
                        t.type,
                        bool(t.bindless),
                        bool(t.array),
                        bool(t.shadow),
                        bool(t.flags & 2),
                        {},
                        1,
                        0};
        if (t.bl2) {
            if (t.bl2_cbuf == SH_HANDLE_IMM) {
                texture.sampler = t.bl2_off;
            } else {
                texture.sampler = ConstantLocation{t.bl2_cbuf, t.bl2_off * 4};
            }
        }
        if (t.flags & SNX_TEX_INDEXED) {
            texture.count = t.count ? t.count : SNX_TEX_ARRAY;
            texture.stride = t.stride ? t.stride : 1u << (t.flags >> 4);
        }
        return resource(texture);
    }
    if (binding < SNX_VKB_RS || (binding >= SNX_VKB_IMGBUF && binding < SNX_VKB_CAPTURE)) {
        const auto slot = binding - (binding < SNX_VKB_RS ? SNX_VKB_IMG : SNX_VKB_IMGBUF);
        const auto& image = info.img[slot];
        const auto format = image.kind == 1 ? StorageFormat::R32Uint : request.facts.storage_formats[slot];
        return resource(StorageImage{
            slot, {image.bl_cbuf, image.cbuf_off * 4}, image.type, bool(image.bindless), format});
    }
    const bool compute = request.stage == Stage::Compute;
    switch (binding) {
    case SNX_VKB_ROOT:
        return resource(Auxiliary::RootTable);
    case SNX_VKB_RS:
        return resource(request.stage == Stage::Fragment ? Auxiliary::ResolutionScale
                                                         : Auxiliary::BufferBases);
    case SNX_VKB_SMAP:
        return resource(compute ? Auxiliary::WriteLog : Auxiliary::PageMap);
    case SNX_VKB_FMT:
        return resource(Auxiliary::ImageFormats);
    case SNX_VKB_DRAW:
        return resource(Auxiliary::DrawParameters);
    case SNX_VKB_MESHBUF:
        return resource(Auxiliary::TaskPayload);
    default:
        return std::unexpected(Refusal{"descriptor", 0, std::format("unsupported binding {}", binding)});
    }
}

} // namespace

std::expected<Translated, Refusal> Translate(const TranslateRequest& request) {
    if (auto failure = Validate(request)) {
        return std::unexpected(*failure);
    }
    if (g_reader) {
        return std::unexpected(Refusal{"constant", 0, "recursive translation from a constant reader"});
    }
    auto info = std::make_unique<ShaderInfo>();
    Module module{nullptr, std::free};
    std::size_t size{};
    {
        Settings settings(request);
        module = Emit(request, *info, size);
        if (module && info->nimg) {
            auto next = std::make_unique<ShaderInfo>();
            if (SetImageTypes(*next, *info, request.facts)) {
                info = std::move(next);
                module = Emit(request, *info, size);
            }
        }
    }
    if (!module || info->unsupported) {
        return std::unexpected(Diagnose(request, info->first_unsupported));
    }
    Translated output{{module.get(), module.get() + size}, {}};
    if (request.stage == Stage::Compute && request.caps.lanes == Lanes::Warp32) {
        OrderWarpAccesses(output.spirv);
    }
    auto [descriptors, captured] = Reflect(output.spirv);
    if (request.facts.feedback && captured != request.facts.feedback->slots.size()) {
        return std::unexpected(Refusal{"transform feedback", 0, "missing captured vertex outputs"});
    }
    for (auto& [variable, descriptor] : descriptors) {
        auto resource = Describe(descriptor, *info, request);
        if (!resource) {
            return std::unexpected(resource.error());
        }
        if (const auto* image = std::get_if<StorageImage>(&resource->source)) {
            descriptor.format = image->format;
        }
        output.resources.push_back(*resource);
    }
    if (info->nimg) {
        if (auto error = DeclareFormats(output, descriptors, request.caps)) {
            return std::unexpected(Diagnose(request, *error));
        }
    }
    return output;
}

} // namespace lichii::gpu::shader
