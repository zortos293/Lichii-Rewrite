#include "os/fs/vfs/volume.hpp"

#include <algorithm>
#include <cstring>
#include <format>

#include "host/persistence/snapshot.hpp"
#include "os/service/fs/fs.results.hpp"

namespace lichii::os::fs::vfs {
namespace {

using namespace result::fs;
constexpr std::size_t kMaxPath = 0x300;
constexpr std::size_t kMaxEntries = 4096;
constexpr u32 kDirectory = ~u32{0};
constexpr std::array<u8, 4> kMagic{'L', 'S', 'V', 1};
constexpr u32 kRead = 1;
constexpr u32 kWrite = 2;
constexpr u32 kAppend = 4;

bool Valid(std::string_view path) {
    if (path.size() > kMaxPath || !path.starts_with('/') || path.contains('\\') || path.contains(':') ||
        path.contains('\0')) {
        return false;
    }
    for (std::size_t start = 1; start < path.size();) {
        const auto end = path.find('/', start);
        const auto name = path.substr(start, end - start);
        if (name.empty() || name == "." || name == ".." || name.size() > 255) {
            return false;
        }
        if (end == path.npos) {
            return true;
        }
        start = end + 1;
    }
    return path == "/";
}

std::string_view Parent(std::string_view path) {
    return path.substr(0, std::max<std::size_t>(path.rfind('/'), 1));
}

bool Below(std::string_view child, std::string_view path) {
    return child.size() > path.size() && child.starts_with(path) &&
           (path == "/" || child[path.size()] == '/');
}

void Append(std::vector<u8>& bytes, u32 value) {
    const auto at = bytes.size();
    bytes.resize(at + 4);
    std::memcpy(bytes.data() + at, &value, 4);
}

u32 Take(std::span<const u8>& bytes) {
    u32 value;
    std::memcpy(&value, bytes.data(), 4);
    bytes = bytes.subspan(4);
    return value;
}

} // namespace

Volume::Volume() : nodes_{{"/", {Kind::Directory, {}}}} {}
Volume::~Volume() = default;

std::shared_ptr<Volume> Volume::Card() {
    return std::shared_ptr<Volume>(new Volume);
}

std::shared_ptr<Volume> Volume::Save(const std::filesystem::path& root, u64 program,
                                     const std::array<u8, 16>& user) {
    if (root.empty() || !program || user == std::array<u8, 16>{}) {
        return {};
    }
    auto name = std::format("{:016x}-", program);
    for (const u8 byte : user) {
        name += std::format("{:02x}", byte);
    }
    auto volume = Card();
    volume->store_ = host::persistence::Snapshot::Open(root / (name + ".save"));
    if (!volume->store_) {
        return {};
    }
    auto bytes = volume->store_->Read(kCapacity + 8 + kMaxEntries * (8 + kMaxPath));
    if (!bytes || (!bytes->empty() && !volume->Restore(*bytes))) {
        return {};
    }
    return volume;
}

bool Volume::Restore(std::span<const u8> bytes) {
    if (bytes.size() < 8 || !std::ranges::equal(bytes.first(4), kMagic)) {
        return false;
    }
    bytes = bytes.subspan(4);
    const u32 count = Take(bytes);
    if (count > kMaxEntries) {
        return false;
    }
    for (u32 i = 0; i < count; ++i) {
        if (bytes.size() < 8) {
            return false;
        }
        const u32 length = Take(bytes);
        const u32 size = Take(bytes);
        if (length > kMaxPath || length > bytes.size()) {
            return false;
        }
        const std::string_view path(reinterpret_cast<const char*>(bytes.data()), length);
        bytes = bytes.subspan(length);
        if (size == kDirectory) {
            if (!Create(path, Kind::Directory).Ok()) {
                return false;
            }
        } else {
            if (size > bytes.size() || !Create(path, Kind::File, size).Ok()) {
                return false;
            }
            std::ranges::copy(bytes.first(size), nodes_.find(path)->second.bytes.begin());
            bytes = bytes.subspan(size);
        }
    }
    return bytes.empty();
}

Result Volume::Commit(void (*checkpoint)(std::string_view)) {
    std::lock_guard lock(mutex_);
    if (!store_) {
        return kSuccess;
    }
    if (writers_) {
        return kWriteModeFileNotClosed;
    }
    std::vector<u8> image(kMagic.begin(), kMagic.end());
    image.reserve(used_ + 8 + nodes_.size() * (8 + kMaxPath));
    Append(image, static_cast<u32>(nodes_.size() - 1));
    for (const auto& [path, node] : nodes_) {
        if (path == "/") {
            continue;
        }
        Append(image, static_cast<u32>(path.size()));
        Append(image, node.kind == Kind::Directory ? kDirectory : static_cast<u32>(node.bytes.size()));
        image.insert(image.end(), path.begin(), path.end());
        image.append_range(node.bytes);
    }
    checkpoint("prepared");
    return store_->Publish(image, checkpoint) ? kSuccess : kUsableSpaceNotEnough;
}

bool Volume::Directory(std::string_view path) const {
    const auto it = nodes_.find(path);
    return it != nodes_.end() && it->second.kind == Kind::Directory;
}

Result Volume::Create(std::string_view path, Kind kind, i64 size, FileTime now) {
    std::lock_guard lock(mutex_);
    if (!Valid(path)) {
        return kInvalidArgument;
    }
    if (size < 0 || (kind == Kind::Directory && size)) {
        return kInvalidSize;
    }
    if (nodes_.contains(path)) {
        return kPathAlreadyExists;
    }
    if (!Directory(Parent(path))) {
        return kPathNotFound;
    }
    if (nodes_.size() > kMaxEntries || static_cast<u64>(size) > kCapacity - used_) {
        return kUsableSpaceNotEnough;
    }
    const auto length = static_cast<std::size_t>(size);
    nodes_.emplace(path, Node{kind, std::vector<u8>(length), {now, now, now}});
    used_ += length;
    return kSuccess;
}

Result Volume::Delete(std::string_view path, Kind kind, bool recursive, bool keep) {
    std::lock_guard lock(mutex_);
    auto found = nodes_.find(path);
    if (found == nodes_.end() || found->second.kind != kind) {
        return kPathNotFound;
    }
    if (!keep && path == "/") {
        return kDirectoryUndeletable;
    }
    for (const auto& [key, node] : nodes_) {
        if (!recursive && Below(key, path)) {
            return kDirectoryNotEmpty;
        }
        if ((key == path || Below(key, path)) && node.opened) {
            return kUnsupportedOperation;
        }
    }
    std::erase_if(nodes_, [&](const auto& pair) {
        if ((!keep && pair.first == path) || Below(pair.first, path)) {
            used_ -= pair.second.bytes.size();
            return true;
        }
        return false;
    });
    return kSuccess;
}

Result Volume::Rename(std::string_view from, std::string_view to, Kind kind) {
    std::lock_guard lock(mutex_);
    const auto found = nodes_.find(from);
    if (found == nodes_.end() || found->second.kind != kind) {
        return kPathNotFound;
    }
    if (from == "/" || Below(to, from)) {
        return kDirectoryUnrenamable;
    }
    if (!Valid(to)) {
        return kInvalidArgument;
    }
    if (nodes_.contains(to)) {
        return kPathAlreadyExists;
    }
    if (!Directory(Parent(to))) {
        return kPathNotFound;
    }
    std::vector<decltype(nodes_)::iterator> moved;
    for (auto it = nodes_.begin(); it != nodes_.end(); ++it) {
        if (it == found || Below(it->first, from)) {
            if (to.size() + it->first.size() - from.size() > kMaxPath) {
                return kTooLongPath;
            }
            moved.push_back(it);
        }
    }
    for (auto it : moved) {
        auto node = nodes_.extract(it);
        node.key().replace(0, from.size(), to);
        nodes_.insert(std::move(node));
    }
    return kSuccess;
}

Result Volume::Type(std::string_view path, u32& type) const {
    std::lock_guard lock(mutex_);
    const auto it = nodes_.find(path);
    if (it == nodes_.end()) {
        return kPathNotFound;
    }
    type = static_cast<u32>(it->second.kind);
    return kSuccess;
}

std::expected<Timestamps, Result> Volume::Times(std::string_view path) const {
    std::lock_guard lock(mutex_);
    const auto it = nodes_.find(path);
    if (it == nodes_.end()) {
        return std::unexpected(kPathNotFound);
    }
    return it->second.times;
}

std::expected<std::unique_ptr<File>, Result> Volume::Open(std::string_view path, u32 mode) {
    std::lock_guard lock(mutex_);
    if (!(mode & (kRead | kWrite)) || (mode & ~7u) || ((mode & kAppend) && !(mode & kWrite))) {
        return std::unexpected(kInvalidModeForFileOpen);
    }
    auto found = nodes_.find(path);
    if (found == nodes_.end() || found->second.kind != Kind::File) {
        return std::unexpected(kPathNotFound);
    }
    return std::unique_ptr<File>(new File(shared_from_this(), found->second, mode));
}

std::expected<std::vector<Entry>, Result> Volume::List(std::string_view path, u32 mode) const {
    std::lock_guard lock(mutex_);
    if (!Directory(path)) {
        return std::unexpected(kPathNotFound);
    }
    if (!(mode & 3) || (mode & ~0x80000003u)) {
        return std::unexpected(kInvalidArgument);
    }
    std::vector<Entry> entries;
    for (const auto& [key, node] : nodes_) {
        if (key != "/" && Parent(key) == path && (mode & (1u << static_cast<u32>(node.kind)))) {
            const auto size = mode & 0x80000000u ? 0 : static_cast<i64>(node.bytes.size());
            entries.push_back({key.substr(key.rfind('/') + 1), node.kind, size});
        }
    }
    return entries;
}

i64 Volume::FreeSpace() const {
    std::lock_guard lock(mutex_);
    return static_cast<i64>(kCapacity - used_);
}

Result Volume::Resize(Node& node, std::size_t size) {
    if (size > kCapacity - used_ + node.bytes.size()) {
        return kUsableSpaceNotEnough;
    }
    used_ = used_ - node.bytes.size() + size;
    node.bytes.resize(size);
    if (node.bytes.capacity() > 2 * size) {
        node.bytes.shrink_to_fit();
    }
    return kSuccess;
}

File::File(std::shared_ptr<Volume> owner, Volume::Node& node, u32 mode)
    : owner_(std::move(owner)), node_(node), mode_(mode) {
    ++node_.opened;
    if (mode & kWrite) {
        ++owner_->writers_;
    }
}

File::~File() {
    std::lock_guard lock(owner_->mutex_);
    --node_.opened;
    if (mode_ & kWrite) {
        --owner_->writers_;
    }
}

Result File::Read(i64 offset, std::span<u8> output, i64& count, FileTime now) const {
    std::lock_guard lock(owner_->mutex_);
    if (!(mode_ & kRead)) {
        return kReadUnpermitted;
    }
    if (offset < 0 || static_cast<u64>(offset) > node_.bytes.size()) {
        return kInvalidOffset;
    }
    const auto data = std::span(node_.bytes).subspan(static_cast<std::size_t>(offset));
    const auto n = std::min(output.size(), data.size());
    std::ranges::copy(data.first(n), output.begin());
    count = static_cast<i64>(n);
    if (n && now) {
        node_.times.accessed = now;
    }
    return kSuccess;
}

Result File::Write(i64 offset, std::span<const u8> input, FileTime now) {
    std::lock_guard lock(owner_->mutex_);
    if (!(mode_ & kWrite)) {
        return kWriteUnpermitted;
    }
    if (offset < 0 || static_cast<u64>(offset) > Volume::kCapacity) {
        return kInvalidOffset;
    }
    if (input.empty()) {
        return kSuccess;
    }
    const auto start = static_cast<std::size_t>(offset);
    if (input.size() > Volume::kCapacity - start) {
        return kUsableSpaceNotEnough;
    }
    const auto end = start + input.size();
    if (end > node_.bytes.size()) {
        if (!(mode_ & kAppend)) {
            return kFileExtensionWithoutOpenModeAllowAppend;
        }
        if (const auto result = owner_->Resize(node_, end); !result.Ok()) {
            return result;
        }
    }
    std::ranges::copy(input, std::span(node_.bytes).subspan(start).begin());
    node_.times.modified = now;
    return kSuccess;
}

Result File::SetSize(i64 size, FileTime now) {
    std::lock_guard lock(owner_->mutex_);
    if (!(mode_ & kWrite)) {
        return kWriteUnpermitted;
    }
    if (size < 0) {
        return kInvalidSize;
    }
    const auto length = static_cast<std::size_t>(size);
    if (length == node_.bytes.size()) {
        return kSuccess;
    }
    const auto result = owner_->Resize(node_, length);
    if (result.Ok()) {
        node_.times.modified = now;
    }
    return result;
}

i64 File::Size() const {
    std::lock_guard lock(owner_->mutex_);
    return static_cast<i64>(node_.bytes.size());
}

} // namespace lichii::os::fs::vfs
