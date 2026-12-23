#pragma once

#include "gpu/nvn/replay/replay.hpp"

namespace lichii::gpu::nvn {

struct UploadSpace {
    PoolId pool;
    u64 offset;
    std::span<std::byte> bytes;
};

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

    explicit MappedResources(Mappings& mappings) : mappings_{mappings} {}
    [[nodiscard]] bool Open(const Pool& pool);
    void Close(PoolId id);
    [[nodiscard]] bool Empty() const { return pools_.empty(); }
    [[nodiscard]] std::optional<u64> Address(PoolId id) const;
    [[nodiscard]] std::optional<Pinned<BufferRange>> Buffer(u64 address, u64 size) override;
    [[nodiscard]] std::optional<Pinned<BufferRange>> Upload(std::span<const std::byte> bytes) override;
    [[nodiscard]] std::optional<Pinned<SampledImage>> Texture(u64) override { return {}; }
    [[nodiscard]] bool Failed() const { return failed_; }

private:
    u64 Generation(BufferRange range) override;
    void Written(BufferRange) override {}

    struct Mapping {
        PoolId id;
        u64 size;
        std::shared_ptr<const void> owner;
    };
    Mappings& mappings_;
    std::map<u64, Mapping> pools_;
    bool failed_{};
};

} // namespace lichii::gpu::nvn
