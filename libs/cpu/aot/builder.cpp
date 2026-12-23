#include "cpu/aot/builder.hpp"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <picosha2.h>

#include "base/log.hpp"
#include "cpu/aot/cache.hpp"

namespace lichii::cpu::aot {
namespace {

using Module = std::unique_ptr<LxSnxModule, decltype(&lx_snx_module_free)>;
using Bytes = std::unique_ptr<u8, decltype(&std::free)>;

struct Group {
    std::vector<std::vector<u8>> storage;
    std::vector<LxSnxRange> ranges;
    std::vector<u64> entries;
};

std::vector<Group> Snapshot(const ProcessConfig& config) {
    // ScarletNX library.c: a linked module spans at most 1 GiB of guest addresses.
    constexpr u64 kSpan = 1ull << 30;
    std::vector<CodeImage> images(config.modules.begin(), config.modules.end());
    std::ranges::sort(images, {}, &CodeImage::address);
    std::vector<Group> groups;
    for (const auto& image : images) {
        if (image.size > kSpan)
            continue;
        if (groups.empty() || image.address + image.size - groups.back().ranges.front().address > kSpan)
            groups.emplace_back();
        auto& group = groups.back();
        const auto* start = reinterpret_cast<const u8*>(config.arena.base + image.address);
        auto& copy = group.storage.emplace_back(start, start + image.size);
        group.ranges.push_back({image.address, copy.data(), copy.size()});
        group.entries.insert(group.entries.end(), image.entries.begin(), image.entries.end());
    }
    std::erase_if(groups, [](const Group& group) { return group.entries.empty(); });
    for (auto& group : groups) {
        std::ranges::sort(group.entries);
        group.entries.erase(std::ranges::unique(group.entries).begin(), group.entries.end());
    }
    return groups;
}

std::optional<Cache> OpenCache(const std::filesystem::path& directory, bool ounce, unsigned address_bits,
                               const std::vector<Group>& groups) {
    if (directory.empty())
        return {};
    std::unique_ptr<char, decltype(&std::free)> key(lx_snx_aot_key(ounce), &std::free);
    if (!key)
        return {};
    picosha2::hash256_one_by_one hash;
    const std::string_view native(key.get());
    hash.process(native.begin(), native.end());
    const auto number = [&](u64 word) {
        const auto* bytes = reinterpret_cast<const u8*>(&word);
        hash.process(bytes, bytes + sizeof(word));
    };
    constexpr u64 kCacheVersion = 1;
    number(kCacheVersion);
    number(address_bits);
    number(groups.size());
    for (const auto& group : groups) {
        number(group.ranges.size());
        for (const auto& range : group.ranges) {
            number(range.address);
            number(range.size);
            const Digest text = Checksum({range.bytes, range.size});
            hash.process(text.begin(), text.end());
        }
        number(group.entries.size());
        for (const auto entry : group.entries)
            number(entry);
    }
    hash.finish();
    Digest digest;
    hash.get_hash_bytes(digest.begin(), digest.end());
    return Cache(directory, digest);
}

Module Translate(bool ounce, const Group& group, LxSnxBinary& binary) {
    std::array<char, 256> error{};
    Module module(lx_snx_aot(ounce, group.ranges.data(), group.ranges.size(), group.entries.data(),
                             group.entries.size(), &binary, error.data(), error.size()),
                  &lx_snx_module_free);
    if (!module)
        Log(LogLevel::Warning, "cpu/aot", "{}", error.data());
    return module;
}

struct Build {
    bool ounce;
    unsigned address_bits;
    std::filesystem::path directory;
    u64 generation;
    Publish publish;
    std::vector<Group> groups;
    std::optional<Cache> cache;

    bool Offer(Module& module) const {
        if (!publish(generation, module.get()))
            return false;
        module.release();
        return true;
    }

    bool Load() const {
        if (!cache)
            return false;
        auto images = cache->Read(groups.size());
        if (images.empty())
            return false;
        std::vector<Module> loaded;
        for (std::size_t i = 0; i < groups.size(); ++i) {
            LxSnxBinary binary{images[i].data(), images[i].size()};
            loaded.push_back(Translate(ounce, groups[i], binary));
            if (!loaded.back())
                return false;
        }
        for (auto& module : loaded)
            if (!Offer(module))
                break;
        return true;
    }

    void operator()(std::stop_token stop) try {
        if (!cache && !stop.stop_requested())
            cache = OpenCache(directory, ounce, address_bits, groups);
        for (const auto& group : groups) {
            if (stop.stop_requested())
                return;
            LxSnxBinary binary{};
            auto module = Translate(ounce, group, binary);
            const Bytes bytes(binary.data, &std::free);
            if (stop.stop_requested())
                return;
            if (!module) {
                cache.reset();
                continue;
            }
            if (!Offer(module))
                return;
            if (cache && !cache->Append({bytes.get(), binary.size}))
                cache.reset();
        }
        if (cache && !stop.stop_requested() && !cache->Commit())
            Log(LogLevel::Warning, "cpu/aot", "Could not save the compiled modules");
    } catch (const std::exception& error) {
        Log(LogLevel::Warning, "cpu/aot", "Background build stopped: {}", error.what());
    }
};

} // namespace

std::jthread Start(const ProcessConfig& config, u64 generation, Publish publish) try {
    if (config.isa != Isa::A64 ||
        std::ranges::none_of(config.modules, [](const CodeImage& image) { return !image.entries.empty(); }))
        return {};
    Build build{config.model == Model::CortexA78C,
                config.arena.address_bits,
                config.cache_directory,
                generation,
                std::move(publish),
                Snapshot(config),
                {}};
    if (build.groups.empty())
        return {};
    if (Cache::Exists(build.directory)) {
        build.cache = OpenCache(build.directory, build.ounce, build.address_bits, build.groups);
        if (build.Load())
            return {};
    }
    return std::jthread(std::move(build));
} catch (const std::exception& error) {
    Log(LogLevel::Warning, "cpu/aot", "Running JIT only: {}", error.what());
    return {};
}

} // namespace lichii::cpu::aot
