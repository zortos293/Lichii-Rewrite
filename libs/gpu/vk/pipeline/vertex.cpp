#include "gpu/vk/pipeline/state.hpp"

#include <algorithm>
#include <map>

namespace lichii::gpu::vk::pipeline {
namespace {

enum class Number { Float, Signed, Unsigned };

Number InputNumber(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32G32B32A32_UINT:
        return Number::Unsigned;
    case VK_FORMAT_R32_SINT:
    case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32G32B32A32_SINT:
        return Number::Signed;
    default:
        return Number::Float;
    }
}

} // namespace

void CheckVertexInputs(std::span<const u32> words, std::span<const Input> inputs) {
    enum : u32 {
        TypeInt = 21,
        TypeFloat = 22,
        TypeVector = 23,
        TypePointer = 32,
        Variable = 59,
        Decorate = 71
    };
    constexpr u32 kInput = 1, kLocation = 30;
    std::map<u32, u32> locations;
    std::map<u32, Number> types;
    words = words.subspan(5);
    while (!words.empty()) {
        const auto count = words[0] >> 16;
        const auto op = words[0] & 0xffff;
        if (!count || count > words.size()) {
            throw Error{"vertex shader instruction", VK_ERROR_INITIALIZATION_FAILED};
        }
        if (op == Decorate && count == 4 && words[2] == kLocation) {
            locations.emplace(words[1], words[3]);
        } else if (op == TypeFloat && count == 3 && words[2] == 32) {
            types.emplace(words[1], Number::Float);
        } else if (op == TypeInt && count == 4 && words[2] == 32) {
            types.emplace(words[1], words[3] ? Number::Signed : Number::Unsigned);
        } else if (count == 4 && (op == TypeVector || (op == TypePointer && words[2] == kInput))) {
            const auto component = types.find(op == TypeVector ? words[2] : words[3]);
            if (component != types.end()) {
                types.emplace(words[1], component->second);
            }
        } else if (op == Variable && count >= 4 && words[3] == kInput && locations.contains(words[2])) {
            const auto attr = std::ranges::find(inputs, locations.at(words[2]), &Input::location);
            const auto type = types.find(words[1]);
            if (attr == inputs.end() || type == types.end() || InputNumber(attr->format) != type->second) {
                throw Error{"vertex shader input", VK_ERROR_FEATURE_NOT_PRESENT};
            }
        }
        words = words.subspan(count);
    }
}

} // namespace lichii::gpu::vk::pipeline
