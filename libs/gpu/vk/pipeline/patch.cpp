#include "gpu/vk/pipeline/patch.hpp"

#include <spirv/unified1/spirv.hpp11>

#include <algorithm>
#include <bit>
#include <map>
#include <set>

namespace lichii::gpu::vk::pipeline {
namespace {

using enum spv::Op;
using spv::BuiltIn;
using spv::Decoration;
using spv::StorageClass;

[[noreturn]] void Unsupported() {
    throw Error{"tessellation stage interface", VK_ERROR_FEATURE_NOT_PRESENT};
}

struct Interface {
    u32 inputs{}, outputs{};
    bool position{};
};

Interface Inspect(std::span<const u32> words, shader::Stage stage) {
    const bool evaluation = stage == shader::Stage::TessEvaluation;
    Interface result;
    std::map<u32, u32> pointers, arrays, constants, locations;
    std::map<u32, BuiltIn> builtins;
    std::set<u32> patch, position_blocks;
    u32 scalar{}, vector{};
    const auto variable = [&](StorageClass storage, u32 id, u32 pointer) {
        const bool input = storage == StorageClass::Input;
        const bool output = storage == StorageClass::Output;
        if ((!input && !output) || (input && stage == shader::Stage::Vertex) ||
            (output && stage == shader::Stage::Fragment)) {
            return;
        }
        const auto builtin = builtins.find(id);
        if (builtin != builtins.end() && builtin->second != BuiltIn::Position) {
            const auto kind = builtin->second;
            if (input && evaluation && kind != BuiltIn::TessCoord && kind != BuiltIn::PatchVertices &&
                kind != BuiltIn::PrimitiveId && kind != BuiltIn::TessLevelInner &&
                kind != BuiltIn::TessLevelOuter) {
                Unsupported();
            }
            if (!input && (evaluation || kind != BuiltIn::PointSize)) {
                Unsupported();
            }
            return;
        }
        if (patch.contains(id)) {
            Unsupported();
        }
        auto type = pointers[pointer];
        if (input && evaluation) {
            type = arrays[type];
        }
        if (position_blocks.contains(type) || (builtin != builtins.end() && vector && type == vector)) {
            result.position |= !input;
            return;
        }
        const auto location = locations.find(id);
        if (!vector || type != vector || location == locations.end() || location->second >= 32) {
            Unsupported();
        }
        (input ? result.inputs : result.outputs) |= 1u << location->second;
    };
    if (words.size() < 5) {
        Unsupported();
    }
    for (words = words.subspan(5); !words.empty();) {
        const auto count = words.front() >> 16;
        if (!count || count > words.size()) {
            Unsupported();
        }
        const auto op = static_cast<spv::Op>(words.front() & 0xffff);
        if (op == OpFunction) {
            break;
        }
        if (evaluation && op == OpExecutionMode && count >= 3 &&
            static_cast<spv::ExecutionMode>(words[2]) == spv::ExecutionMode::PointMode) {
            throw Error{"tessellation point mode", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        if (op == OpDecorate && count >= 3) {
            const auto decoration = static_cast<Decoration>(words[2]);
            if (decoration == Decoration::Location && count == 4) {
                locations.emplace(words[1], words[3]);
            } else if (decoration == Decoration::BuiltIn && count == 4) {
                builtins.emplace(words[1], static_cast<BuiltIn>(words[3]));
            } else if (decoration == Decoration::Patch) {
                patch.insert(words[1]);
            } else if (decoration == Decoration::Component || decoration == Decoration::XfbBuffer) {
                Unsupported();
            }
        } else if (op == OpMemberDecorate && count == 5 && words[2] == 0 &&
                   static_cast<Decoration>(words[3]) == Decoration::BuiltIn &&
                   static_cast<BuiltIn>(words[4]) == BuiltIn::Position) {
            position_blocks.insert(words[1]);
        } else if (op == OpTypeFloat && count == 3 && words[2] == 32) {
            scalar = words[1];
        } else if (op == OpTypeVector && count == 4 && words[2] == scalar && words[3] == 4) {
            vector = words[1];
        } else if (op == OpTypeStruct && count >= 2 && position_blocks.contains(words[1]) &&
                   (count != 3 || words[2] != vector)) {
            Unsupported();
        } else if (op == OpConstant && count == 4) {
            constants.emplace(words[2], words[3]);
        } else if (op == OpTypeArray && count == 4 && constants[words[3]] == 32) {
            arrays.emplace(words[1], words[2]);
        } else if (op == OpTypePointer && count == 4) {
            pointers.emplace(words[1], words[3]);
        } else if (op == OpVariable && count >= 4) {
            variable(static_cast<StorageClass>(words[3]), words[2], words[1]);
        }
        words = words.subspan(count);
    }
    return result;
}

} // namespace

u32 PatchLocations(const VkPhysicalDeviceLimits& limits, u32 points, std::span<const u32> vertex,
                   std::span<const u32> evaluation, std::span<const u32> fragment) {
    const auto vs = Inspect(vertex, shader::Stage::Vertex);
    const auto tes = Inspect(evaluation, shader::Stage::TessEvaluation);
    const auto fs = Inspect(fragment, shader::Stage::Fragment);
    if (!vs.position || !tes.position || (tes.inputs & ~vs.outputs) || (fs.inputs & ~tes.outputs)) {
        Unsupported();
    }
    const auto components = [](u32 locations) {
        return 4u + 4u * static_cast<u32>(std::popcount(locations));
    };
    const auto forwarded = components(tes.inputs);
    const auto capacity = std::min({limits.maxTessellationControlPerVertexInputComponents,
                                    limits.maxTessellationControlPerVertexOutputComponents,
                                    limits.maxTessellationEvaluationInputComponents});
    const auto end = [](u32 locations) { return static_cast<u32>(std::bit_width(locations)) * 4; };
    if (forwarded > capacity || end(tes.inputs) > capacity ||
        limits.maxTessellationControlPerPatchOutputComponents < 6 ||
        forwarded * points + 6 > limits.maxTessellationControlTotalOutputComponents ||
        std::max(end(tes.outputs), components(tes.outputs)) >
            limits.maxTessellationEvaluationOutputComponents ||
        std::max(end(vs.outputs), components(vs.outputs)) > limits.maxVertexOutputComponents ||
        end(fs.inputs) > limits.maxFragmentInputComponents) {
        throw Error{"tessellation component limits", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    return tes.inputs;
}

} // namespace lichii::gpu::vk::pipeline
