#pragma once

#include <array>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "os/kernel/result.hpp"

namespace lichii::host::persistence {
class Snapshot;
}

namespace lichii::os::fs::vfs {

enum class Kind : u32 { Directory, File };
struct Entry {
    std::string name;
    Kind kind;
    i64 size;
};

using FileTime = std::optional<i64>;
struct Timestamps {
    FileTime created;
    FileTime modified;
    FileTime accessed;
};

class File;

class Volume : public std::enable_shared_from_this<Volume> {
public:
    static constexpr std::size_t kCapacity = 128 * 1024 * 1024;
    static std::shared_ptr<Volume> Card();
    static std::shared_ptr<Volume> Save(const std::filesystem::path& root, u64 program,
                                        const std::array<u8, 16>& user);
    ~Volume();

    Result Create(std::string_view path, Kind kind, i64 size = 0, FileTime now = {});
    Result Delete(std::string_view path, Kind kind, bool recursive = false, bool keep = false);
    Result Rename(std::string_view from, std::string_view to, Kind kind);
    Result Type(std::string_view path, u32& type) const;
    std::expected<Timestamps, Result> Times(std::string_view path) const;
    std::expected<std::unique_ptr<File>, Result> Open(std::string_view path, u32 mode);
    std::expected<std::vector<Entry>, Result> List(std::string_view path, u32 mode) const;
    i64 FreeSpace() const;
    Result Commit(void (*checkpoint)(std::string_view) = [](std::string_view) {});

private:
    friend class File;
    struct Node {
        Kind kind;
        std::vector<u8> bytes;
        Timestamps times{};
        u32 opened = 0;
    };
    Volume();
    bool Restore(std::span<const u8> bytes);
    bool Directory(std::string_view path) const;
    Result Resize(Node& node, std::size_t size);

    mutable std::mutex mutex_;
    std::map<std::string, Node, std::less<>> nodes_;
    std::size_t used_ = 0;
    u32 writers_ = 0;
    std::unique_ptr<host::persistence::Snapshot> store_;
};

class File {
public:
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File();
    Result Read(i64 offset, std::span<u8> output, i64& count, FileTime now = {}) const;
    Result Write(i64 offset, std::span<const u8> input, FileTime now = {});
    Result SetSize(i64 size, FileTime now = {});
    i64 Size() const;

private:
    friend class Volume;
    File(std::shared_ptr<Volume> owner, Volume::Node& node, u32 mode);
    std::shared_ptr<Volume> owner_;
    Volume::Node& node_;
    u32 mode_;
};

} // namespace lichii::os::fs::vfs
