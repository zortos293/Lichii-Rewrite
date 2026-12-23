#include "gpu/shader/snx/cache.hpp"

#include "gpu/shader/snx/revision.hpp"
#include "host/persistence/snapshot.hpp"

#include <picosha2.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <type_traits>

namespace lichii::gpu::shader {
namespace {
namespace fs = std::filesystem;
using host::persistence::Snapshot;

constexpr std::size_t kBytes = 16 * 1024 * 1024;
constexpr u32 kVariants = 2048;
constexpr u32 kConstants = 4096;
constexpr u32 kResources = 256;
constexpr u32 kCodeBytes = 1024 * 1024;
constexpr u32 kModuleWords = 1024 * 1024;
static_assert(std::endian::native == std::endian::little);

auto Digest(std::span<const u8> bytes) {
    std::array<u8, 32> digest;
    picosha2::hash256(bytes.begin(), bytes.end(), digest.begin(), digest.end());
    return digest;
}

struct InvalidRecord {};

struct Archive {
    const bool loading;
    std::span<const u8> remaining{};
    std::vector<u8> bytes{};

    void Block(void* data, std::size_t size) {
        if (!size)
            return;
        if (loading) {
            if (size > remaining.size())
                throw InvalidRecord{};
            std::memcpy(data, remaining.data(), size);
            remaining = remaining.subspan(size);
        } else {
            if (size > kBytes - bytes.size())
                throw InvalidRecord{};
            const auto* first = static_cast<const u8*>(data);
            bytes.insert(bytes.end(), first, first + size);
        }
    }

    void Field(auto& value) {
        using T = std::remove_cvref_t<decltype(value)>;
        static_assert(std::is_unsigned_v<T> || std::is_enum_v<T>);
        Block(&value, sizeof(value));
    }

    void Field(bool& value) {
        u8 bit = value;
        Field(bit);
        if (bit > 1)
            throw InvalidRecord{};
        value = bit != 0;
    }

    void operator()(auto&... fields) { (Field(fields), ...); }

    u32 Count(std::size_t size, u32 limit) {
        if (size > limit)
            throw InvalidRecord{};
        auto count = static_cast<u32>(size);
        Field(count);
        if (count > limit)
            throw InvalidRecord{};
        return count;
    }

    template <typename T>
    void Array(std::vector<T>& values, u32 limit) {
        const auto count = Count(values.size(), limit);
        if (loading)
            values.resize(count);
        Block(values.data(), values.size() * sizeof(T));
    }

    void Field(ConstantLocation& location) { (*this)(location.bank, location.byte_offset); }

    template <typename T>
    void Field(std::optional<T>& value) {
        bool present = value.has_value();
        Field(present);
        if (present) {
            if (loading)
                value.emplace();
            Field(*value);
        }
    }

    void Field(FeedbackLayout& layout) {
        Field(layout.stride);
        Array(layout.slots, 128);
    }

    void Field(UniformBuffer& b) { (*this)(b.bank, b.bytes, b.storage_descriptor); }
    void Field(StorageBuffer& b) {
        (*this)(b.address, b.read, b.written, b.indirect_byte_offset, b.table_window, b.table_in_storage);
    }
    void Field(std::monostate&) {}
    void Field(Texture& t) {
        (*this)(t.handle, t.dimension, t.bindless, t.array, t.shadow, t.multisample, t.sampler, t.count,
                t.stride);
    }
    void Field(StorageImage& i) { (*this)(i.slot, i.handle, i.dimension, i.bindless, i.format); }

    template <typename... T>
    void Field(std::variant<T...>& value) {
        auto tag = static_cast<u8>(value.index());
        Field(tag);
        if (loading) {
            if (tag >= sizeof...(T))
                throw InvalidRecord{};
            [&]<std::size_t... I>(std::index_sequence<I...>) {
                ((tag == I ? void(value.template emplace<I>()) : void()), ...);
            }(std::index_sequence_for<T...>{});
        }
        std::visit([&](auto& field) { Field(field); }, value);
    }

    void Field(Tessellation& mode) { (*this)(mode.domain, mode.spacing, mode.output); }

    void Field(PipelineFacts& f) {
        for (auto& n : f.local_size)
            Field(n);
        (*this)(f.shared_bytes, f.code_address, f.integer_attributes, f.signed_attributes, f.integer_targets,
                f.signed_targets, f.integer_textures, f.signed_textures, f.clip_mask);
        for (auto& format : f.storage_formats)
            Field(format);
        Field(f.feedback);
        for (auto& axis : f.viewport_swizzle)
            Field(axis);
        (*this)(f.tessellation, f.last_pre_raster);
    }

    void Field(HostCaps& c) {
        (*this)(c.lanes, c.flush, c.preserve_float32, c.preserve_float64, c.float16, c.float64, c.quad,
                c.draw_parameters, c.output_layer, c.geometry, c.tessellation, c.storage_read_without_format,
                c.storage_write_without_format, c.uniform_buffers, c.max_feedback_stride);
    }

    void Field(Translated& module) {
        Array(module.spirv, kModuleWords);
        if (module.spirv.size() < 5 || module.spirv.front() != 0x07230203)
            throw InvalidRecord{};
        const auto count = Count(module.resources.size(), kResources);
        if (loading)
            module.resources.resize(count);
        for (auto& r : module.resources)
            (*this)(r.set, r.binding, r.source);
    }
};

fs::path Directory(const fs::path& path) {
    std::error_code ec;
    if (path.empty() || !fs::is_directory(fs::symlink_status(path, ec)))
        return {};
    return fs::canonical(path, ec);
}

} // namespace

struct ShaderCache::Storage {
    std::unique_ptr<Snapshot> data;
    std::unique_ptr<Snapshot> receipt;

    void Load(ShaderCache& cache) const {
        const auto expected = receipt->Read(32);
        if (!expected || expected->size() != 32)
            return;
        const auto bytes = data->Read(kBytes);
        if (!bytes || !std::ranges::equal(*expected, Digest(*bytes)) ||
            !std::ranges::starts_with(*bytes, kCacheRevision))
            return;
        Archive in{true, std::span(*bytes).subspan(kCacheRevision.size())};
        u32 count{};
        while (!in.remaining.empty()) {
            if (++count > kVariants)
                throw InvalidRecord{};
            Source source{};
            in(source.isa, source.stage);
            in.Array(source.code, kCodeBytes);
            in.Array(source.header, 32);
            const auto key = cache.Intern(source.isa, source.stage, source.code, source.header);
            auto& saved = cache.sources.at(key);
            saved.installed = false;

            PipelineFacts facts;
            HostCaps caps;
            bool reader{};
            in(facts, caps, reader);
            Constants constants;
            const auto words = in.Count(0, reader ? kConstants : 0);
            for (u32 i = 0; i < words; ++i) {
                u32 bank{}, offset{};
                std::optional<u32> value;
                in(bank, offset, value);
                if (!constants.emplace(std::pair{bank, offset}, value).second)
                    throw InvalidRecord{};
            }
            Translated module;
            in(module);
            saved.variants.emplace_back(facts, caps, reader, std::move(constants),
                                        CachedShader(std::move(module)), false);
        }
    }

    void Save(ShaderCache& cache) const {
        Archive out{false};
        out.bytes.assign(kCacheRevision.begin(), kCacheRevision.end());
        u32 count{};
        for (auto& [key, source] : cache.sources) {
            for (auto& v : source.variants) {
                if (!v.used || count == kVariants)
                    continue;
                const auto start = out.bytes.size();
                try {
                    out(source.isa, source.stage);
                    out.Array(source.code, kCodeBytes);
                    out.Array(source.header, 32);
                    out(v.facts, v.caps, v.has_reader);
                    out.Count(v.constants.size(), kConstants);
                    for (auto& [address, value] : v.constants) {
                        auto [bank, offset] = address;
                        out(bank, offset, value);
                    }
                    out(v.shader.module);
                    ++count;
                } catch (const InvalidRecord&) {
                    out.bytes.resize(start);
                }
            }
        }
        const auto checkpoint = [](std::string_view) {};
        if (count && data->Publish(out.bytes, checkpoint))
            (void)receipt->Publish(Digest(out.bytes), checkpoint);
    }
};

ShaderCache::ShaderCache() = default;

ShaderCache::ShaderCache(const fs::path& cache_directory, const fs::path& trusted_state) {
    const auto cache = Directory(cache_directory);
    const auto state = Directory(trusted_state);
    const auto [a, b] = std::ranges::mismatch(cache, state);
    std::error_code ec;
    if (a == cache.end() || b == state.end() || fs::equivalent(cache, state, ec) || ec)
        return;
    auto data = Snapshot::Open(cache / "shaders.cache");
    auto receipt = Snapshot::Open(state / "shaders.sha256");
    if (!data || !receipt)
        return;
    storage = std::make_unique<Storage>(std::move(data), std::move(receipt));
    try {
        storage->Load(*this);
    } catch (const InvalidRecord&) {
        sources.clear();
    }
}

ShaderCache::~ShaderCache() {
    if (storage && dirty) {
        try {
            storage->Save(*this);
        } catch (const std::exception&) {
        }
    }
}

} // namespace lichii::gpu::shader
