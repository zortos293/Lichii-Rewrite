#include "gpu/shader/snx/module.hpp"

#include <algorithm>
#include <set>
#include <utility>

namespace lichii::gpu::shader {
namespace {

// SPIR-V 1.6, sections 3.7, 3.20, 3.31 and 3.49.
enum class Op : u16 {
    Capability = 17,
    Int = 21,
    Image = 25,
    Pointer = 32,
    Constant = 43,
    Function = 54,
    Variable = 59,
    Load = 61,
    Store = 62,
    AccessChain = 65,
    Decorate = 71,
    ImageRead = 98,
    ImageWrite = 99,
    ControlBarrier = 224,
    MemoryBarrier = 225,
    AtomicLoad = 227,
    AtomicStore = 228,
    AtomicXor = 242,
    Label = 248
};
constexpr u32 kBinding = 33;
constexpr u32 kDescriptorSet = 34;
constexpr u32 kXfbBuffer = 36;
constexpr u32 kStorageBuffer = 12;
constexpr u32 kReadWithoutFormat = 55;
constexpr u32 kWriteWithoutFormat = 56;
constexpr std::array<u32, 14> kFormats{0, 1, 2, 3, 4, 5, 21, 22, 23, 24, 30, 31, 32, 33};

struct ImageType {
    u32 image;
    u32 pointer;
};

} // namespace

void OrderWarpAccesses(std::vector<u32>& module) {
    constexpr u32 kWorkgroup = 4;
    constexpr u32 kSubgroup = 3;
    constexpr u32 kAcquireReleaseWorkgroup = 0x108;
    u32 uint_type{};
    std::size_t function{};
    std::set<u32> pointers, addresses;
    std::vector<std::size_t> barriers;
    bool has_write = false, pending = false, first_block = true;
    for (std::size_t i = 5; i < module.size(); i += module[i] >> 16) {
        const auto words = std::span(module).subspan(i);
        const auto op = static_cast<Op>(words[0]);
        if (op == Op::Int && words[2] == 32 && words[3] == 0) {
            uint_type = words[1];
        } else if (op == Op::Pointer && words[2] == kWorkgroup) {
            pointers.insert(words[1]);
        } else if (op == Op::Function && !function) {
            if (pointers.empty()) {
                return;
            }
            function = i;
        } else if (op == Op::Label) {
            pending = !first_block;
            first_block = false;
        } else if (op == Op::ControlBarrier) {
            pending = false;
        } else if (op == Op::AccessChain && pointers.contains(words[1])) {
            addresses.insert(words[2]);
        } else if ((op == Op::Store || op == Op::AtomicStore) && addresses.contains(words[1])) {
            has_write = pending = true;
        } else if ((op == Op::Load || (op >= Op::AtomicLoad && op <= Op::AtomicXor)) &&
                   addresses.contains(words[3])) {
            if (pending) {
                barriers.push_back(i);
            }
            pending = op != Op::Load && op != Op::AtomicLoad;
            has_write |= pending;
        }
    }
    if (!has_write || barriers.empty()) {
        return;
    }
    const auto scope = module[3]++;
    const auto semantics = module[3]++;
    constexpr u32 constant = (4u << 16) | std::to_underlying(Op::Constant);
    constexpr u32 barrier = (3u << 16) | std::to_underlying(Op::MemoryBarrier);
    std::vector<u32> output;
    output.reserve(module.size() + 8 + barriers.size() * 3);
    output.append_range(std::span(module).first(function));
    output.insert(output.end(), {constant, uint_type, scope, kSubgroup, constant, uint_type, semantics,
                                 kAcquireReleaseWorkgroup});
    auto start = function;
    for (const auto offset : barriers) {
        output.append_range(std::span(module).subspan(start, offset - start));
        output.insert(output.end(), {barrier, scope, semantics});
        start = offset;
    }
    output.append_range(std::span(module).subspan(start));
    module = std::move(output);
}

ModuleInterface Reflect(std::span<const u32> module) {
    ModuleInterface result;
    auto& descriptors = result.descriptors;
    for (auto words = module.subspan(5); !words.empty(); words = words.subspan(words[0] >> 16)) {
        const auto op = static_cast<Op>(words[0]);
        if (op == Op::Function) {
            break;
        }
        if (op == Op::Decorate && words[2] == kBinding) {
            descriptors[words[1]].binding = words[3];
        } else if (op == Op::Decorate && words[2] == kDescriptorSet) {
            descriptors[words[1]].set = words[3];
        } else if (op == Op::Decorate && words[2] == kXfbBuffer) {
            ++result.captured;
        } else if (op == Op::Variable && words[3] == kStorageBuffer && descriptors.contains(words[2])) {
            descriptors[words[2]].storage_buffer = true;
        }
    }
    return result;
}

std::optional<std::string> DeclareFormats(Translated& output, const DescriptorMap& descriptors,
                                          const HostCaps& caps) {
    using Shape = std::array<u32, 7>;
    std::map<u32, Shape> images;
    std::map<u32, u32> pointers, loads;
    std::map<Shape, ImageType> types;
    std::set<u32> untyped;
    bool read = false, write = false;
    auto& input = output.spirv;
    std::vector<u32> result(input.begin(), input.begin() + 5);
    result.reserve(input.size());
    for (auto words = std::span(input).subspan(5); !words.empty(); words = words.subspan(words[0] >> 16)) {
        auto instruction = words.first(words[0] >> 16);
        const auto op = static_cast<Op>(words[0]);
        if (op == Op::Capability && (words[1] == kReadWithoutFormat || words[1] == kWriteWithoutFormat)) {
            continue;
        }
        if (op == Op::Image && words[7] == 2) {
            std::copy_n(words.begin() + 2, 7, images[words[1]].begin());
            continue;
        }
        if (op == Op::Pointer && images.contains(words[3])) {
            pointers[words[1]] = words[3];
            continue;
        }
        if (op == Op::Variable && pointers.contains(words[1])) {
            auto shape = images.at(pointers.at(words[1]));
            shape.back() = kFormats.at(std::to_underlying(descriptors.at(words[2]).format));
            auto& type = types[shape];
            if (!type.image) {
                type = {result[3]++, result[3]++};
                result.insert(result.end(), {(9u << 16) | std::to_underlying(Op::Image), type.image});
                result.insert(result.end(), shape.begin(), shape.end());
                result.insert(result.end(),
                              {(4u << 16) | std::to_underlying(Op::Pointer), type.pointer, 0, type.image});
            }
            instruction[1] = type.pointer;
            loads[words[2]] = type.image;
        } else if (op == Op::Load && loads.contains(words[3])) {
            instruction[1] = loads.at(words[3]);
            if (descriptors.at(words[3]).format == StorageFormat::Unknown) {
                untyped.insert(words[2]);
            }
        } else if (op == Op::ImageRead && untyped.contains(words[3])) {
            read = true;
        } else if (op == Op::ImageWrite && untyped.contains(words[1])) {
            write = true;
        }
        result.insert(result.end(), instruction.begin(), instruction.end());
    }
    if (read && !caps.storage_read_without_format) {
        return "SULD.P requires a bound storage format for reads";
    }
    if (write && !caps.storage_write_without_format) {
        return "SUST.P requires a bound storage format for writes";
    }
    constexpr u32 header = (2u << 16) | std::to_underlying(Op::Capability);
    if (read) {
        result.insert(result.begin() + 5, {header, kReadWithoutFormat});
    }
    if (write) {
        result.insert(result.begin() + 5, {header, kWriteWithoutFormat});
    }
    input = std::move(result);
    return {};
}

} // namespace lichii::gpu::shader
