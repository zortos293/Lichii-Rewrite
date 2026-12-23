#include "cpu/aot/cache.hpp"

#include <algorithm>
#include <fstream>
#include <random>

#include <picosha2.h>
#include <zstd.h>

namespace lichii::cpu::aot {
namespace fs = std::filesystem;

Digest Checksum(std::span<const u8> bytes, std::span<const u8> prefix) {
    picosha2::hash256_one_by_one hash;
    if (!prefix.empty())
        hash.process(prefix.begin(), prefix.end());
    while (!bytes.empty()) {
        const auto chunk = bytes.first(std::min<std::size_t>(bytes.size(), 65536));
        hash.process(chunk.begin(), chunk.end());
        bytes = bytes.subspan(chunk.size());
    }
    hash.finish();
    Digest result;
    hash.get_hash_bytes(result.begin(), result.end());
    return result;
}

namespace {

void CleanStaging(const fs::path& directory) {
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec); !ec && it != fs::directory_iterator{}; it.increment(ec)) {
        const auto name = it->path().filename().u8string();
        if (name.starts_with(u8"aot.cache.") && name.ends_with(u8".tmp") && name.size() > 14 &&
            name.find_first_not_of(u8"0123456789", 10) == name.size() - 4 && it->is_regular_file(ec))
            fs::remove(it->path(), ec);
    }
}

} // namespace

bool Cache::Exists(const fs::path& directory) {
    std::error_code ec;
    return !directory.empty() && fs::is_regular_file(fs::symlink_status(directory / "aot.cache", ec));
}

Cache::Cache(const fs::path& directory, Digest key) : path_(directory / "aot.cache"), key_(key) {
    CleanStaging(directory);
}

Images Cache::Read(std::size_t count) const {
    std::ifstream stream(path_, std::ios::binary | std::ios::ate);
    constexpr std::streamoff header = 2 * sizeof(Digest);
    const std::streamoff length = stream.tellg();
    if (length <= header || length > static_cast<std::streamoff>(kPackedLimit))
        return {};
    stream.seekg(0);
    Digest key, checksum;
    if (!stream.read(reinterpret_cast<char*>(key.data()), key.size()) || key != key_ ||
        !stream.read(reinterpret_cast<char*>(checksum.data()), checksum.size()))
        return {};
    std::vector<u8> packed(static_cast<std::size_t>(length - header));
    if (!stream.read(reinterpret_cast<char*>(packed.data()), length - header) ||
        Checksum(packed, key) != checksum)
        return {};

    Images images;
    std::span<const u8> frames(packed);
    std::size_t remaining = kImageLimit;
    while (!frames.empty()) {
        const auto size = ZSTD_findFrameCompressedSize(frames.data(), frames.size());
        if (ZSTD_isError(size) || images.size() == count)
            return {};
        const auto bytes = ZSTD_getFrameContentSize(frames.data(), size);
        if (bytes == 0 || bytes > remaining)
            return {};
        auto& image = images.emplace_back(static_cast<std::size_t>(bytes));
        if (ZSTD_decompress(image.data(), image.size(), frames.data(), size) != bytes)
            return {};
        remaining -= image.size();
        frames = frames.subspan(size);
    }
    if (images.size() != count)
        return {};
    return images;
}

bool Cache::Append(std::span<const u8> image) {
    if (image.empty() || image.size() > kImageLimit - decoded_)
        return false;
    const auto offset = frames_.size();
    const auto room = std::min(ZSTD_compressBound(image.size()), kPackedLimit - 2 * sizeof(Digest) - offset);
    frames_.resize(offset + room);
    const auto written = ZSTD_compress(frames_.data() + offset, room, image.data(), image.size(), 3);
    if (ZSTD_isError(written)) {
        frames_.resize(offset);
        return false;
    }
    frames_.resize(offset + written);
    decoded_ += image.size();
    return true;
}

bool Cache::Commit() const {
    std::error_code ec;
    fs::create_directories(path_.parent_path(), ec);
    if (ec || frames_.empty())
        return false;
    const auto checksum = Checksum(frames_, key_);
    auto temporary = path_;
    temporary += "." + std::to_string(std::random_device{}()) + ".tmp";
    std::ofstream stream(temporary, std::ios::binary | std::ios::noreplace);
    if (!stream)
        return false;
    stream.write(reinterpret_cast<const char*>(key_.data()), sizeof(Digest));
    stream.write(reinterpret_cast<const char*>(checksum.data()), checksum.size());
    stream.write(reinterpret_cast<const char*>(frames_.data()), static_cast<std::streamsize>(frames_.size()));
    stream.close();
    if (stream) {
        fs::rename(temporary, path_, ec);
        if (!ec)
            return true;
    }
    fs::remove(temporary, ec);
    return false;
}

} // namespace lichii::cpu::aot
