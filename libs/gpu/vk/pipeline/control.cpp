// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
#include "gpu/vk/pipeline/patch.hpp"

#include <spirv/unified1/spirv.hpp11>

#include <array>
#include <bit>
#include <utility>
#include <vector>

namespace lichii::gpu::vk::pipeline {
namespace {
using enum spv::Op;
using spv::BuiltIn;
using spv::Decoration;
using spv::StorageClass;

struct Module {
    std::vector<u32> words{spv::MagicNumber, 0x00010500, 0, 1, 0};

    u32 Id() { return words[3]++; }

    void Emit(spv::Op op, auto... args) {
        words.push_back(static_cast<u32>(op) | (sizeof...(args) + 1) << 16);
        words.insert(words.end(), {static_cast<u32>(args)...});
    }

    u32 Type(spv::Op op, auto... args) {
        const auto id = Id();
        Emit(op, id, args...);
        return id;
    }

    u32 Value(spv::Op op, u32 type, auto... args) {
        const auto id = Id();
        Emit(op, type, id, args...);
        return id;
    }
};
} // namespace

std::vector<u32> ControlShader(u32 points, u32 locations) {
    Module m;
    const auto main = m.Id(), invocation = m.Id(), levels = m.Id(), inner = m.Id(), outer = m.Id();
    struct Pair {
        u32 input, output;
    };
    const Pair position{m.Id(), m.Id()};
    std::vector<Pair> attributes;
    m.Emit(OpCapability, spv::Capability::Tessellation);
    m.Emit(OpMemoryModel, spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    const auto entry = m.words.size();
    m.Emit(OpEntryPoint, spv::ExecutionModel::TessellationControl, main, 0x6e69616d, 0, invocation, levels,
           inner, outer, position.input, position.output);
    for (u32 mask = locations; mask; mask &= mask - 1) {
        const Pair pair{m.Id(), m.Id()};
        attributes.push_back(pair);
        m.words.insert(m.words.end(), {pair.input, pair.output});
        m.words[entry] += 2u << 16;
    }
    m.Emit(OpExecutionMode, main, spv::ExecutionMode::OutputVertices, points);
    const auto block = m.Id(), push = m.Id();
    m.Emit(OpDecorate, block, Decoration::Block);
    m.Emit(OpMemberDecorate, block, 0, Decoration::BuiltIn, BuiltIn::Position);
    m.Emit(OpDecorate, push, Decoration::Block);
    m.Emit(OpMemberDecorate, push, 0, Decoration::Offset, 56);
    m.Emit(OpMemberDecorate, push, 1, Decoration::Offset, 64);
    m.Emit(OpDecorate, invocation, Decoration::BuiltIn, BuiltIn::InvocationId);
    m.Emit(OpDecorate, inner, Decoration::BuiltIn, BuiltIn::TessLevelInner);
    m.Emit(OpDecorate, outer, Decoration::BuiltIn, BuiltIn::TessLevelOuter);
    m.Emit(OpDecorate, inner, Decoration::Patch);
    m.Emit(OpDecorate, outer, Decoration::Patch);
    for (const auto pair : attributes) {
        const auto location = std::countr_zero(locations);
        m.Emit(OpDecorate, pair.input, Decoration::Location, location);
        m.Emit(OpDecorate, pair.output, Decoration::Location, location);
        locations &= locations - 1;
    }
    const auto nothing = m.Type(OpTypeVoid), function = m.Type(OpTypeFunction, nothing);
    const auto boolean = m.Type(OpTypeBool), integer = m.Type(OpTypeInt, 32, 0),
               scalar = m.Type(OpTypeFloat, 32);
    const auto vec2 = m.Type(OpTypeVector, scalar, 2), vec4 = m.Type(OpTypeVector, scalar, 4);
    m.Emit(OpTypeStruct, block, vec4);
    m.Emit(OpTypeStruct, push, vec2, vec4);
    std::array<u32, 5> indices;
    for (u32 i = 0; i < indices.size(); ++i)
        indices[i] = m.Value(OpConstant, integer, i);
    const auto inputs = m.Value(OpConstant, integer, 32), outputs = m.Value(OpConstant, integer, points);
    const auto input = [&](u32 type) { return m.Type(OpTypePointer, StorageClass::Input, type); };
    const auto output = [&](u32 type) { return m.Type(OpTypePointer, StorageClass::Output, type); };
    const auto input_vector = input(vec4), output_vector = output(vec4), output_float = output(scalar);
    const auto push_float = m.Type(OpTypePointer, StorageClass::PushConstant, scalar);
    m.Emit(OpVariable, m.Type(OpTypePointer, StorageClass::PushConstant, push), levels,
           StorageClass::PushConstant);
    m.Emit(OpVariable, input(integer), invocation, StorageClass::Input);
    m.Emit(OpVariable, output(m.Type(OpTypeArray, scalar, indices[2])), inner, StorageClass::Output);
    m.Emit(OpVariable, output(m.Type(OpTypeArray, scalar, indices[4])), outer, StorageClass::Output);
    m.Emit(OpVariable, input(m.Type(OpTypeArray, block, inputs)), position.input, StorageClass::Input);
    m.Emit(OpVariable, output(m.Type(OpTypeArray, block, outputs)), position.output, StorageClass::Output);
    const auto in_array = input(m.Type(OpTypeArray, vec4, inputs));
    const auto out_array = output(m.Type(OpTypeArray, vec4, outputs));
    for (const auto pair : attributes) {
        m.Emit(OpVariable, in_array, pair.input, StorageClass::Input);
        m.Emit(OpVariable, out_array, pair.output, StorageClass::Output);
    }
    m.Emit(OpFunction, nothing, main, 0, function);
    m.Emit(OpLabel, m.Id());
    const auto id = m.Value(OpLoad, integer, invocation);
    const auto forward = [&](Pair pair, auto... member) {
        const auto source = m.Value(OpAccessChain, input_vector, pair.input, id, member...);
        const auto target = m.Value(OpAccessChain, output_vector, pair.output, id, member...);
        m.Emit(OpStore, target, m.Value(OpLoad, vec4, source));
    };
    forward(position, indices[0]);
    for (const auto pair : attributes)
        forward(pair);
    const auto first = m.Value(OpIEqual, boolean, id, indices[0]), write = m.Id(), done = m.Id();
    m.Emit(OpSelectionMerge, done, 0);
    m.Emit(OpBranchConditional, first, write, done);
    m.Emit(OpLabel, write);
    for (u32 i = 0; i < 6; ++i) {
        const auto component = indices[i < 2 ? i : i - 2];
        const auto source = m.Value(OpAccessChain, push_float, levels, indices[i >= 2], component);
        const auto target = m.Value(OpAccessChain, output_float, i < 2 ? inner : outer, component);
        m.Emit(OpStore, target, m.Value(OpLoad, scalar, source));
    }
    m.Emit(OpBranch, done);
    m.Emit(OpLabel, done);
    m.Emit(OpReturn);
    m.Emit(OpFunctionEnd);
    return std::move(m.words);
}
} // namespace lichii::gpu::vk::pipeline
