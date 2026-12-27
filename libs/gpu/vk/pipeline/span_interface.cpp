#include "gpu/vk/pipeline/spans.hpp"

#include <spirv/unified1/spirv.hpp11>

#include <cstring>
#include <map>
#include <utility>

namespace lichii::gpu::vk::pipeline {
namespace {

using Words = std::span<const u32>;
constexpr u32 kGlslFAbs = 4;
using enum spv::Op;
using spv::Decoration::ArrayStride;
using spv::Decoration::Binding;
using spv::Decoration::Block;
using spv::Decoration::BuiltIn;
using spv::Decoration::DescriptorSet;
using spv::Decoration::Flat;
using spv::Decoration::Invariant;
using spv::Decoration::Location;
using spv::Decoration::NoContraction;
using spv::Decoration::Offset;
using spv::Decoration::SpecId;

void Require(bool supported) {
    if (!supported) {
        throw Error{"unsupported conservative shader interface", VK_ERROR_FEATURE_NOT_PRESENT};
    }
}

struct Shader {
    std::map<u32, Words> definitions;
    std::map<std::pair<u32, spv::Decoration>, u32> decorations;
    std::map<u32, std::vector<Words>> incoming;
    u32 sample_block{};

    Words Get(u32 id, spv::Op op, size_t count) const {
        const auto it = definitions.find(id);
        Require(it != definitions.end() && it->second.size() == count &&
                spv::Op(it->second[0] & spv::OpCodeMask) == op);
        return it->second;
    }

    u32 Value(u32 id, spv::Decoration kind) const {
        auto it = decorations.find({id, kind});
        Require(it != decorations.end());
        return it->second;
    }

    void Vector(u32 type) const {
        auto v = Get(type, OpTypeVector, 4);
        Require(v[3] == 4 && Get(v[2], OpTypeFloat, 3)[2] == 32);
    }

    void Interface(bool vertex) const {
        u32 inputs{}, outputs{};
        bool position{};
        for (auto [id, words] : definitions) {
            if (spv::Op(words[0] & spv::OpCodeMask) != OpVariable) {
                continue;
            }
            const auto storage = spv::StorageClass(words[3]);
            if (storage == spv::StorageClass::Uniform || storage == spv::StorageClass::UniformConstant) {
                Require(Value(id, DescriptorSet) < SpanPlan::kStatusSet);
                continue;
            }
            if (storage == spv::StorageClass::Function || storage == spv::StorageClass::PushConstant) {
                continue;
            }
            const bool input = storage == spv::StorageClass::Input;
            Require(input || storage == spv::StorageClass::Output);
            auto type = Get(words[1], OpTypePointer, 4)[3];
            if (decorations.contains({type, BuiltIn})) {
                Require(vertex && !input &&
                        Value(type, BuiltIn) == std::to_underlying(spv::BuiltIn::Position));
                Vector(Get(type, OpTypeStruct, 3)[2]);
                position = true;
            } else if (decorations.contains({id, BuiltIn})) {
                const auto builtin = spv::BuiltIn(Value(id, BuiltIn));
                if (vertex && !input && builtin == spv::BuiltIn::Position) {
                    Vector(type);
                    position = true;
                } else if (vertex && !input && builtin == spv::BuiltIn::PointSize) {
                    Require(Get(type, OpTypeFloat, 3)[2] == 32);
                } else {
                    Require(!vertex && input && builtin == spv::BuiltIn::FragCoord);
                }
            } else {
                const auto slot = Value(id, Location);
                if (vertex && input) {
                    continue;
                }
                Vector(type);
                Require(slot < 2 && decorations.contains({id, Flat}) == (!vertex && input && slot == 1));
                auto& mask = input ? inputs : outputs;
                Require(!(mask & (1u << slot)));
                mask |= 1u << slot;
            }
        }
        Require(vertex ? (position && outputs == 3) : (inputs == 3 && outputs == 1));
    }

    SpanPlan Plan() const {
        if (!sample_block) {
            return {};
        }
        const auto edge = incoming.find(sample_block);
        Require(edge != incoming.end() && edge->second.size() == 1);
        const auto branch = edge->second.front();
        Require(branch.size() == 4 && branch[3] == sample_block);
        const auto condition = Get(branch[1], OpLogicalNot, 4);
        const auto equal = Get(condition[3], OpIEqual, 5);
        const auto literal = [&](u32 id) { return Get(id, OpConstant, 4)[3]; };
        Require(literal(equal[3]) == 0);
        const auto load = Get(equal[4], OpLoad, 4);
        const auto address = Get(load[3], OpAccessChain, 7);
        const auto buffer = Get(address[3], OpVariable, 4);
        Require(spv::StorageClass(buffer[3]) == spv::StorageClass::Uniform);
        const auto type = Get(buffer[1], OpTypePointer, 4)[3];
        const auto array = Get(type, OpTypeStruct, 3)[2];
        const auto vector = Get(array, OpTypeArray, 4);
        const auto element = Get(vector[2], OpTypeVector, 4);
        Require(Value(type, Offset) == 0 && Value(array, ArrayStride) == 16 && element[3] == 4 &&
                Get(element[2], OpTypeInt, 4)[2] == 32 && literal(address[4]) == 0);
        const u32 row = literal(address[5]), component = literal(address[6]);
        Require(row < literal(vector[3]) && row < 4096 && component < 4);
        return {SpanPlan::SampleGate{Value(address[3], DescriptorSet), Value(address[3], Binding),
                                     row * 16 + component * 4}};
    }

    void Read(Words code, bool vertex) {
        Require(code.size() >= 5);
        u32 block{}, entry{}, glsl{};
        for (auto rest = code.subspan(5); !rest.empty();) {
            const auto size = rest.front() >> spv::WordCountShift;
            Require(size && size <= rest.size());
            const auto w = rest.first(size);
            rest = rest.subspan(size);
            const auto op = spv::Op(w[0] & spv::OpCodeMask);
            switch (op) {
            case OpCapability:
                Require(size == 2 && (spv::Capability(w[1]) == spv::Capability::Shader ||
                                      spv::Capability(w[1]) == spv::Capability::SignedZeroInfNanPreserve ||
                                      spv::Capability(w[1]) == spv::Capability::DenormFlushToZero));
                break;
            case OpMemoryModel:
                Require(size == 3 && spv::AddressingModel(w[1]) == spv::AddressingModel::Logical);
                break;
            case OpEntryPoint:
                Require(size >= 5 && !entry);
                entry = w[2];
                break;
            case OpExecutionMode:
                Require(size >= 3 && w[1] == entry &&
                        (spv::ExecutionMode(w[2]) == spv::ExecutionMode::OriginUpperLeft ||
                         spv::ExecutionMode(w[2]) == spv::ExecutionMode::SignedZeroInfNanPreserve ||
                         (spv::ExecutionMode(w[2]) == spv::ExecutionMode::DenormFlushToZero && size == 4 &&
                          w[3] == 32)));
                break;
            case OpExtInstImport:
                Require(size == 6 && std::memcmp(w.data() + 2, "GLSL.std.450", 13) == 0);
                glsl = w[1];
                break;
            case OpExtInst:
                Require(size == 6 && glsl && w[3] == glsl && w[4] == kGlslFAbs);
                break;
            case OpDecorate: {
                Require(size >= 3);
                const auto kind = spv::Decoration(w[2]);
                if (kind == Block || kind == Invariant || kind == NoContraction || kind == SpecId) {
                    break;
                }
                Require((size == 3 && kind == Flat) ||
                        (size == 4 && (kind == Location || kind == Binding || kind == DescriptorSet ||
                                       kind == ArrayStride || kind == BuiltIn)));
                decorations[{w[1], kind}] = size == 4 ? w[3] : 0;
                break;
            }
            case OpMemberDecorate: {
                Require(size == 5);
                const auto kind = spv::Decoration(w[3]);
                Require(kind == Offset || (kind == BuiltIn && !w[2]));
                if (!w[2]) {
                    decorations[{w[1], kind}] = w[4];
                }
                break;
            }
            case OpVariable:
            case OpLoad:
            case OpLogicalNot:
            case OpIEqual:
            case OpAccessChain:
            case OpConstant:
                Require(size >= 4);
                definitions[w[2]] = w;
                break;
            case OpTypePointer:
            case OpTypeVector:
            case OpTypeFloat:
            case OpTypeInt:
            case OpTypeStruct:
            case OpTypeArray:
                Require(size >= 2);
                definitions[w[1]] = w;
                break;
            case OpLabel:
                Require(size == 2);
                block = w[1];
                break;
            case OpBranch:
                Require(size == 2);
                incoming[w[1]].push_back(w);
                break;
            case OpBranchConditional:
                Require(size == 4);
                incoming[w[2]].push_back(w);
                incoming[w[3]].push_back(w);
                break;
            case OpImageSampleImplicitLod:
                Require(!vertex && block && !sample_block);
                sample_block = block;
                break;
            case OpStore: {
                Require(size == 3);
                auto it = definitions.find(w[1]);
                Require(it != definitions.end());
                auto target = it->second;
                if (spv::Op(target[0] & spv::OpCodeMask) == OpAccessChain) {
                    target = Get(target[3], OpVariable, 4);
                }
                Require(spv::Op(target[0] & spv::OpCodeMask) == OpVariable &&
                        (spv::StorageClass(target[3]) == spv::StorageClass::Output ||
                         spv::StorageClass(target[3]) == spv::StorageClass::Function));
                break;
            }
            case OpSource:
            case OpName:
            case OpMemberName:
            case OpExtension:
            case OpTypeVoid:
            case OpTypeBool:
            case OpTypeFunction:
            case OpTypeImage:
            case OpTypeSampledImage:
            case OpConstantComposite:
            case OpConstantTrue:
            case OpConstantFalse:
            case OpSpecConstant:
            case OpFunction:
            case OpFunctionEnd:
            case OpReturn:
            case OpUnreachable:
            case OpKill:
            case OpSelectionMerge:
            case OpLoopMerge:
            case OpCompositeConstruct:
            case OpCompositeExtract:
            case OpCompositeInsert:
            case OpBitcast:
            case OpFAdd:
            case OpFMul:
            case OpFDiv:
            case OpSelect:
            case OpLogicalAnd:
            case OpLogicalOr:
            case OpFOrdEqual:
            case OpFOrdNotEqual:
            case OpFOrdLessThan:
            case OpFOrdGreaterThan:
            case OpFOrdGreaterThanEqual:
            case OpFOrdLessThanEqual:
                break;
            default:
                Require(false);
            }
        }
        Require(entry != 0);
        Interface(vertex);
    }
};

} // namespace

SpanPlan InspectSpans(std::span<const u32> vertex, std::span<const u32> fragment) {
    Shader{}.Read(vertex, true);
    Shader fs;
    fs.Read(fragment, false);
    return fs.Plan();
}

} // namespace lichii::gpu::vk::pipeline
