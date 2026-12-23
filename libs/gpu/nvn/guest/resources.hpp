#pragma once

#include "gpu/nvn/replay/replay.hpp"

namespace lichii::gpu::nvn {

struct UploadSpace {
    PoolId pool;
    u64 offset;
    std::span<std::byte> bytes;
};

struct ShaderRange {
    Pool pool;
    BufferRange range;
};

using DescriptorWords = std::array<u32, 8>;
using DescriptorValue = std::variant<std::monostate, ImageView, SamplerDescription>;

class Mappings {
public:
    virtual ~Mappings() = default;
    virtual std::optional<Pinned<u64>> MapPool(const Pool& pool) = 0;
    virtual std::optional<Pinned<UploadSpace>> ReserveUpload(u64 size) = 0;
    virtual std::optional<BufferRange> Resolve(PoolId pool, u64 offset, u64 size) = 0;
};

class MappedResources final : public Resources {
public:
    struct MissingGeneration {};

    MappedResources(Mappings& mappings, Memory memory) : mappings_{mappings}, memory_{memory} {}
    [[nodiscard]] bool Open(const Pool& pool);
    void Close(PoolId id);
    [[nodiscard]] bool Empty() const { return pools_.empty(); }
    [[nodiscard]] std::optional<u64> Address(PoolId id) const override;
    [[nodiscard]] bool MapVirtual(PoolId id, u64 offset, u64 size, const Pool* physical, u64 source);
    [[nodiscard]] std::optional<Pinned<ShaderRange>> Shader(u64 address, u64 size);
    [[nodiscard]] std::optional<Pinned<BufferRange>> Buffer(u64 address, u64 size) override;
    [[nodiscard]] std::optional<Pinned<BufferRange>> IndexRange(u64 address) override;
    [[nodiscard]] std::optional<ReportTarget> ReportAddress(BufferRange range) const override;
    [[nodiscard]] bool IsVirtual(u64 address, u64 size) const override;
    [[nodiscard]] std::optional<Pinned<BufferRange>> Upload(std::span<const std::byte> bytes) override;
    [[nodiscard]] bool Register(PoolId pool, u64 offset, DescriptorWords words, DescriptorValue value,
                                u64 reserved_for = 0);
    [[nodiscard]] std::optional<Pinned<SampledImage>> Texture(u64 handle,
                                                              const DescriptorPools& pools) override;
    [[nodiscard]] std::optional<NullSampledImage> UnboundTexture(const DescriptorPools& pools) override;
    [[nodiscard]] bool Failed() const { return failed_; }
    u64 Generation(BufferRange range) override;

private:
    void Written(BufferRange) override {}

    struct Alias {
        u64 end;
        u64 source;
        PoolId physical;
    };
    struct Registration {
        DescriptorWords words;
        DescriptorValue resource;
        SamplerId sampler;
        u64 reserved_for;
    };
    struct Mapping {
        Pool pool;
        std::shared_ptr<const void> owner;
        std::map<u64, Alias> aliases;
        std::unordered_map<u64, Registration> descriptors{};
    };
    using Table = std::map<u64, Mapping>;
    [[nodiscard]] Table::const_iterator Find(u64 address, u64 size) const;
    [[nodiscard]] std::optional<Pinned<BufferRange>> Resident(u64 address, std::optional<u64> size);
    [[nodiscard]] std::optional<Pinned<BufferRange>> Pin(const Mapping& mapping, u64 offset, u64 size);
    [[nodiscard]] std::optional<Pinned<const Registration*>> Slot(const DescriptorRange& range, u32 id);
    Mappings& mappings_;
    Memory memory_;
    u64 next_sampler_{1};
    Table pools_;
    bool failed_{};
};

} // namespace lichii::gpu::nvn
