#pragma once

#include "gpu/shader/translator.hpp"

#include <map>

namespace lichii::gpu::shader {

struct Descriptor {
    u32 set{};
    u32 binding{};
    StorageFormat format{};
    bool storage_buffer{};
};

using DescriptorMap = std::map<u32, Descriptor>;

DescriptorMap Descriptors(std::span<const u32> module);
void OrderWarpAccesses(std::vector<u32>& module);
std::optional<std::string> DeclareFormats(Translated& output, const DescriptorMap& descriptors,
                                          const HostCaps& caps);

} // namespace lichii::gpu::shader
