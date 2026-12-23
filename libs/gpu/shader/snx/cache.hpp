#pragma once

#include "gpu/shader/translator.hpp"

#include <compare>
#include <deque>
#include <map>
#include <unordered_map>

namespace lichii::gpu::shader {

enum class ShaderKey : u64 {};

struct SamplerKey {
    u32 set;
    u32 binding;
    auto operator<=>(const SamplerKey&) const = default;
};

class CachedShader {
public:
    explicit CachedShader(Translated translated);
    [[nodiscard]] const Translated& Module() const { return module; }
    [[nodiscard]] std::optional<u32> ReadHandle(SamplerKey key, u32 element, u32 texture_bank,
                                                const ConstantReader& read) const;

private:
    Translated module;
    std::map<SamplerKey, std::size_t> samplers;
};

class ShaderCache {
public:
    using Result = std::expected<const CachedShader*, Refusal>;

    [[nodiscard]] ShaderKey Intern(GuestIsa isa, Stage stage, std::span<const std::byte> code,
                                   std::span<const u32> header = {});
    [[nodiscard]] Result Discover(ShaderKey key, PipelineFacts facts, HostCaps caps,
                                  const ConstantReader& read = {});
    [[nodiscard]] Result Specialize(ShaderKey key, const PipelineFacts& facts, const HostCaps& caps,
                                    const ConstantReader& read = {});

private:
    using Constants = std::map<std::pair<u32, u32>, std::optional<u32>>;
    struct Variant {
        PipelineFacts facts;
        HostCaps caps;
        bool has_reader;
        Constants constants;
        CachedShader shader;
    };
    struct Source {
        GuestIsa isa;
        Stage stage;
        std::vector<std::byte> code;
        std::vector<u32> header;
        std::deque<Variant> variants;
    };
    std::unordered_map<ShaderKey, Source> sources;
};

} // namespace lichii::gpu::shader
