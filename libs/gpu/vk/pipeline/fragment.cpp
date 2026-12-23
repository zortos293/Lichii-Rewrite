// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
#include "gpu/vk/pipeline/state.hpp"

#include <algorithm>
#include <bitset>
#include <set>
#include <utility>

namespace lichii::gpu::vk::pipeline {

void CheckAlphaTest(std::span<const u32> words, u32 push_bytes) {
    enum : u32 {
        TypeInt = 21,
        TypeFloat = 22,
        TypeVector = 23,
        TypeStruct = 30,
        TypePointer = 32,
        Constant = 43,
        SpecConstant = 50,
        Variable = 59,
        Load = 61,
        AccessChain = 65,
        Decorate = 71,
        MemberDecorate = 72,
        IEqual = 170,
        FOrdEqual = 180,
        FOrdNotEqual = 182,
        FOrdLessThan = 184,
        FOrdGreaterThan = 186,
        FOrdLessThanEqual = 188,
        FOrdGreaterThanEqual = 190,
        Kill = 252
    };
    constexpr u32 kSpecId = 1, kOffset = 35, kPushConstant = 9;
    constexpr std::array kComparisons{FOrdLessThan,    FOrdEqual,    FOrdLessThanEqual,
                                      FOrdGreaterThan, FOrdNotEqual, FOrdGreaterThanEqual};
    std::set<u32> blocks;
    u32 spec{}, uint_type{}, float_type{}, vec4{}, block{}, pointer{}, push{}, zero{}, two{};
    u32 address{}, reference{};
    bool function{}, selected{}, discard{};
    std::bitset<kComparisons.size()> comparisons;
    words = words.subspan(5);
    while (!words.empty()) {
        const auto count = words[0] >> 16;
        const auto op = words[0] & 0xffff;
        if (!count || count > words.size()) {
            throw Error{"fragment shader instruction", VK_ERROR_INITIALIZATION_FAILED};
        }
        if (op == Decorate && count == 4 && words[2] == kSpecId && words[3] == kAlphaSpecId) {
            if (spec) {
                throw Error{"ambiguous alpha specialization", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            spec = words[1];
        } else if (op == MemberDecorate && count == 5 && words[2] == 0 && words[3] == kOffset &&
                   words[4] == kAlphaReferenceOffset - 2 * sizeof(f32)) {
            blocks.insert(words[1]);
        } else if (op == TypeInt && count == 4 && words[2] == 32 && !words[3]) {
            uint_type = words[1];
        } else if (op == TypeFloat && count == 3 && words[2] == 32) {
            float_type = words[1];
        } else if (op == TypeVector && count == 4 && words[2] == float_type && words[3] == 4) {
            vec4 = words[1];
        } else if (op == TypeStruct && count >= 3 && blocks.contains(words[1]) && words[2] == vec4) {
            block = words[1];
        } else if (op == TypePointer && count == 4 && words[2] == kPushConstant && words[3] == block) {
            pointer = words[1];
        } else if (op == Variable && count == 4 && words[1] == pointer && words[3] == kPushConstant) {
            push = words[2];
        } else if (op == SpecConstant && count == 4 && words[1] == uint_type && words[2] == spec) {
            function = words[3] == std::to_underlying(Compare::Always);
        } else if (op == Constant && count == 4 && words[1] == uint_type) {
            if (words[3] == 0) {
                zero = words[2];
            } else if (words[3] == 2) {
                two = words[2];
            }
        } else if (op == AccessChain && count == 6 && words[3] == push && words[4] == zero &&
                   words[5] == two) {
            address = words[2];
        } else if (op == Load && count == 4 && words[1] == float_type && words[3] == address) {
            reference = words[2];
        } else if (op == IEqual && count == 5 && words[3] == spec) {
            selected = true;
        } else if (reference && count == 5 && words[4] == reference) {
            const auto comparison = std::ranges::find(kComparisons, op);
            if (comparison != kComparisons.end()) {
                comparisons.set(static_cast<std::size_t>(comparison - kComparisons.begin()));
            }
        } else if (op == Kill) {
            discard = true;
        }
        words = words.subspan(count);
    }
    if (push_bytes < kAlphaReferenceOffset + sizeof(f32) || !function || !selected || !comparisons.all() ||
        !discard) {
        throw Error{"fragment alpha test", VK_ERROR_FEATURE_NOT_PRESENT};
    }
}

} // namespace lichii::gpu::vk::pipeline
