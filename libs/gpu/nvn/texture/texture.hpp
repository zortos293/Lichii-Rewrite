#pragma once

#include "gpu/nvn/replay/replay.hpp"

namespace lichii::gpu::nvn {

struct TextureBuilder {
    static constexpr i32 kCompressible = 8;
    u64 device{};
    u64 pool{};
    PoolId pool_id{};
    i64 offset{}, stride{};
    u64 packaged_data{};
    u32 packaged_layout{}, gl_name{};
    i32 flags{}, target{1}, format{};
    i32 width{1}, height{1}, depth{1}, levels{1}, samples{};
    std::array<u8, 4> swizzle{2, 3, 4, 5};
    i32 depth_stencil{};

    bool operator==(const TextureBuilder&) const = default;
};
static_assert(sizeof(TextureBuilder) <= 0x68);

struct TextureStorage {
    ImageView image;
    u64 alignment;
    u32 kind;
    u64 zcull;
};

struct TextureDescriptor {
    std::array<u32, 8> words;
    std::optional<ImageView> sampled;
};

[[nodiscard]] std::expected<TextureStorage, Error> DescribeTexture(const TextureBuilder& builder);

class Textures {
public:
    Textures(Memory memory, u32 api55_minor) : memory_{memory}, api55_minor_{api55_minor} {}
    [[nodiscard]] Result Invoke(Function fn, Frame<u64>& frame, const Recorder& recorder);
    [[nodiscard]] Result Initialize(u64 address, const TextureBuilder& builder, const Pool& pool, u64 base,
                                    Resources& resources);
    [[nodiscard]] std::optional<Pinned<ImageView>> Image(u64 address) const;
    [[nodiscard]] std::expected<Pinned<ImageView>, Error> Surface(u64 address, u64 view) const;
    [[nodiscard]] std::expected<TextureDescriptor, Error> Descriptor(u64 address, u64 view, bool image,
                                                                     const Recorder& recorder) const;
    [[nodiscard]] bool Empty() const { return textures_.empty(); }

private:
    struct Texture {
        u64 serial;
        TextureBuilder builder;
        u64 gpu_address;
        Pinned<ImageView> image;
    };

    const Texture* Find(u64 address) const;
    Result NvRmSurface(const Texture& texture, const Pool& pool, u64 output) const;
    Result Texels(Function fn, const Pool& pool, u64 texture, u64 view, u64 region, u64 data, i64 row,
                  i64 slice) const;
    template <class Binding>
    Result Execute(const Binding& args, const Recorder& recorder);

    Memory memory_;
    u32 api55_minor_;
    u64 next_{1};
    std::unordered_map<u64, Texture> textures_;
};

} // namespace lichii::gpu::nvn
