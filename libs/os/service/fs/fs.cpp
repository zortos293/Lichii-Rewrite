// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Account save types and directory layout: Lichii ce9a6ca748bb, fs_save_data_types.h and fs_directory.h.
#include "os/service/fs/register.hpp"

#include <algorithm>

#include "os/service/fs/fs.results.hpp"
#include "os/service/fs/fs.swipc.hpp"
#include "os/service/time/time.swipc.hpp"

namespace lichii::os::service::fs {

RomFs::RomFs(std::shared_ptr<const std::vector<u8>> image) {
    if (image) {
        size_ = image->size();
        read_ = [image = std::move(image)](u64 offset, std::span<u8> output) {
            std::ranges::copy(std::span(*image).subspan(offset, output.size()), output.begin());
            return true;
        };
    }
}

bool RomFs::Read(u64 offset, std::span<u8> output) const {
    if (!read_ || offset > size_ || output.size() > size_ - offset) {
        return false;
    }
    if (!output.empty() && !read_(offset, output)) {
        std::ranges::fill(output, 0);
        return false;
    }
    return true;
}

namespace {

using namespace nn::fssrv::sf;
using namespace result::fs;
namespace vfs = os::fs::vfs;
using vfs::Kind;
using vfs::Volume;
using PathBuffer = ipc::InBuffer<Path>;
namespace timesrv = nn::timesrv::detail::service;

class UserClock {
public:
    UserClock(const ServiceRegistry& registry, Process& client) {
        const auto service =
            std::dynamic_pointer_cast<timesrv::IStaticService>(registry.Open("time:u", client));
        if (service && !service->GetStandardUserSystemClock(clock_).Ok()) {
            clock_.reset();
        }
    }

    vfs::FileTime Now() const {
        i64 seconds;
        if (!clock_ || !clock_->GetCurrentTime(seconds).Ok()) {
            return {};
        }
        return seconds;
    }

private:
    std::shared_ptr<timesrv::ISystemClock> clock_;
};

std::string Name(PathBuffer buffer) {
    const auto path = buffer.Read();
    if (!path) {
        return {};
    }
    const auto end = std::ranges::find(path->bytes, 0);
    if (end == path->bytes.end()) {
        return {};
    }
    return {path->bytes.begin(), end};
}

class Storage final : public IStorage {
public:
    explicit Storage(RomFs data) : data_(std::move(data)) {}

    Result Read(i64 offset, ipc::OutBuffer<u8> buffer, i64 size) override {
        if (offset < 0) {
            return kInvalidOffset;
        }
        if (size < 0 || static_cast<u64>(size) > buffer.Count()) {
            return kInvalidSize;
        }
        const auto start = static_cast<std::size_t>(offset);
        const auto length = static_cast<std::size_t>(size);
        if (start > data_.Size() || length > data_.Size() - start) {
            return kOutOfRange;
        }
        return data_.Read(start, buffer.Bytes().first(length)) ? kSuccess : kReadUnpermitted;
    }

    Result GetSize(i64& size) override {
        size = static_cast<i64>(data_.Size());
        return kSuccess;
    }
    Result Write(i64, ipc::InBuffer<u8>, i64) override { return kWriteUnpermitted; }
    Result SetSize(i64) override { return kWriteUnpermitted; }
    Result Flush() override { return kSuccess; }

private:
    RomFs data_;
};

class File final : public IFile {
public:
    File(std::unique_ptr<vfs::File> file, UserClock clock)
        : file_(std::move(file)), clock_(std::move(clock)) {}

    Result Read(u32 option, i64 offset, ipc::OutBuffer<u8> buffer, i64 size, i64& count) override {
        if (option != 0) {
            return kUnsupportedOperation;
        }
        if (size < 0 || static_cast<u64>(size) > buffer.Count()) {
            return kInvalidSize;
        }
        return file_->Read(offset, buffer.Bytes().first(static_cast<std::size_t>(size)), count, clock_.Now());
    }
    Result Write(u32 option, i64 offset, ipc::InBuffer<u8> buffer, i64 size) override {
        if (option > 1) {
            return kUnsupportedOperation;
        }
        if (size < 0 || static_cast<u64>(size) > buffer.Count()) {
            return kInvalidSize;
        }
        return file_->Write(offset, buffer.Bytes().first(static_cast<std::size_t>(size)), clock_.Now());
    }
    Result GetSize(i64& size) override {
        size = file_->Size();
        return kSuccess;
    }
    Result Flush() override { return kSuccess; }
    Result SetSize(i64 size) override { return file_->SetSize(size, clock_.Now()); }

private:
    std::unique_ptr<vfs::File> file_;
    UserClock clock_;
};

class Directory final : public IDirectory {
public:
    explicit Directory(std::vector<vfs::Entry> entries) : entries_(std::move(entries)) {}

    Result Read(ipc::OutBuffer<nn::fs::DirectoryEntry> output, i64& count) override {
        std::lock_guard lock(mutex_);
        const auto n = std::min(output.Count(), entries_.size() - position_);
        for (std::size_t i = 0; i < n; ++i) {
            const auto& entry = entries_[position_++];
            nn::fs::DirectoryEntry wire{};
            std::ranges::copy(entry.name, wire.bytes.begin());
            wire.bytes[0x304] = static_cast<u8>(entry.kind);
            std::memcpy(wire.bytes.data() + 0x308, &entry.size, sizeof(entry.size));
            output.Write(wire, i);
        }
        count = static_cast<i64>(n);
        return kSuccess;
    }
    Result GetEntryCount(i64& count) override {
        count = static_cast<i64>(entries_.size());
        return kSuccess;
    }

private:
    std::mutex mutex_;
    std::size_t position_ = 0;
    const std::vector<vfs::Entry> entries_;
};

class FileSystem final : public IFileSystem {
public:
    FileSystem(std::shared_ptr<Volume> volume, bool read_only, UserClock clock)
        : volume_(std::move(volume)), read_only_(read_only), clock_(std::move(clock)) {}

    Result CreateFile(PathBuffer path, i64 size, i32 option) override {
        if (option != 0) {
            return kUnsupportedOperation;
        }
        return read_only_ ? kWriteUnpermitted : volume_->Create(Name(path), Kind::File, size, clock_.Now());
    }
    Result DeleteFile(PathBuffer path) override {
        return read_only_ ? kWriteUnpermitted : volume_->Delete(Name(path), Kind::File);
    }
    Result CreateDirectory(PathBuffer path) override {
        return read_only_ ? kWriteUnpermitted : volume_->Create(Name(path), Kind::Directory, 0, clock_.Now());
    }
    Result DeleteDirectory(PathBuffer path) override {
        return read_only_ ? kWriteUnpermitted : volume_->Delete(Name(path), Kind::Directory);
    }
    Result DeleteDirectoryRecursively(PathBuffer path) override {
        return read_only_ ? kWriteUnpermitted : volume_->Delete(Name(path), Kind::Directory, true);
    }
    Result CleanDirectoryRecursively(PathBuffer path) override {
        return read_only_ ? kWriteUnpermitted : volume_->Delete(Name(path), Kind::Directory, true, true);
    }
    Result RenameFile(PathBuffer from, PathBuffer to) override {
        return read_only_ ? kWriteUnpermitted : volume_->Rename(Name(from), Name(to), Kind::File);
    }
    Result RenameDirectory(PathBuffer from, PathBuffer to) override {
        return read_only_ ? kWriteUnpermitted : volume_->Rename(Name(from), Name(to), Kind::Directory);
    }
    Result GetEntryType(PathBuffer path, u32& type) override { return volume_->Type(Name(path), type); }
    Result OpenFile(PathBuffer path, u32 mode, std::shared_ptr<IFile>& file) override {
        if (read_only_ && (mode & 2)) {
            return kWriteUnpermitted;
        }
        auto opened = volume_->Open(Name(path), mode);
        if (!opened) {
            return opened.error();
        }
        file = std::make_shared<File>(std::move(*opened), clock_);
        return kSuccess;
    }
    Result OpenDirectory(PathBuffer path, u32 mode, std::shared_ptr<IDirectory>& directory) override {
        auto entries = volume_->List(Name(path), mode);
        if (!entries) {
            return entries.error();
        }
        directory = std::make_shared<Directory>(std::move(*entries));
        return kSuccess;
    }
    Result Commit() override { return read_only_ ? kWriteUnpermitted : volume_->Commit(); }
    Result GetFreeSpaceSize(PathBuffer path, i64& size) override {
        u32 type = 0;
        size = volume_->FreeSpace();
        return volume_->Type(Name(path), type);
    }
    Result GetTotalSpaceSize(PathBuffer path, i64& size) override {
        u32 type = 0;
        size = Volume::kCapacity;
        return volume_->Type(Name(path), type);
    }
    Result GetFileTimeStampRaw(PathBuffer path, nn::fs::FileTimeStampRaw& timestamp) override {
        const auto times = volume_->Times(Name(path));
        if (!times) {
            return times.error();
        }
        timestamp = {};
        if (times->created && times->modified && times->accessed) {
            timestamp = {*times->created, *times->modified, *times->accessed, true, {}};
        }
        return kSuccess;
    }

private:
    std::shared_ptr<Volume> volume_;
    bool read_only_;
    UserClock clock_;
};

struct State {
    explicit State(Mounts config) : mounts(std::move(config)) {}
    const Mounts mounts;
    std::mutex mutex;
    std::map<u64, std::weak_ptr<Volume>> saves;
    std::map<u64, std::shared_ptr<Volume>> temporary;
};

class Proxy final : public IFileSystemProxy {
public:
    Proxy(const ProcessInfo& info, std::shared_ptr<State> state, UserClock clock)
        : pid_(info.id), program_(info.program_id), state_(std::move(state)), clock_(std::move(clock)) {}

    Result SetCurrentProcess(ipc::ProcessId pid) override {
        return pid.value == pid_ ? kSuccess : kInvalidArgument;
    }
    Result OpenSdCardFileSystem(std::shared_ptr<IFileSystem>& out) override {
        out = std::make_shared<FileSystem>(state_->mounts.sd, false, clock_);
        return kSuccess;
    }
    Result IsSdCardAccessible(bool& accessible) override {
        accessible = static_cast<bool>(state_->mounts.sd);
        return kSuccess;
    }
    Result OpenDataStorageByCurrentProcess(std::shared_ptr<IStorage>& out) override {
        if (!state_->mounts.romfs) {
            return kTargetNotFound;
        }
        out = std::make_shared<Storage>(state_->mounts.romfs);
        return kSuccess;
    }
    Result OpenDataStorageByProgramId(u64 program, std::shared_ptr<IStorage>& out) override {
        return program == program_ ? OpenDataStorageByCurrentProcess(out) : kTargetNotFound;
    }
    Result OpenSaveDataFileSystem(u8 space, const nn::fs::SaveDataAttribute& attr,
                                  std::shared_ptr<IFileSystem>& out) override {
        return OpenSave(space, attr, false, out);
    }
    Result OpenReadOnlySaveDataFileSystem(u8 space, const nn::fs::SaveDataAttribute& attr,
                                          std::shared_ptr<IFileSystem>& out) override {
        return OpenSave(space, attr, true, out);
    }

private:
    Result OpenSave(u8 space, const nn::fs::SaveDataAttribute& attr, bool read_only,
                    std::shared_ptr<IFileSystem>& out) {
        const auto& mounts = state_->mounts;
        const bool temporary = space == 3 && attr.type == 4;
        if ((!temporary && (space != 1 || attr.type != 1)) || attr.rank || attr.index ||
            attr.system_save_data_id) {
            return kUnsupportedOperation;
        }
        const auto user = temporary ? std::array<u8, 16>{} : mounts.user;
        if ((attr.program_id && attr.program_id != program_) || attr.uid.bytes != user) {
            return kTargetNotFound;
        }
        std::lock_guard lock(state_->mutex);
        if (temporary) {
            auto& volume = state_->temporary[program_];
            if (!volume) {
                volume = Volume::Card();
            }
            out = std::make_shared<FileSystem>(volume, read_only, clock_);
            return kSuccess;
        }
        auto& mounted = state_->saves[program_];
        auto volume = mounted.lock();
        if (!volume) {
            volume = Volume::Save(mounts.save_root, program_, mounts.user);
            if (!volume) {
                return kTargetNotFound;
            }
            mounted = volume;
        }
        out = std::make_shared<FileSystem>(std::move(volume), read_only, clock_);
        return kSuccess;
    }

    u64 pid_;
    u64 program_;
    std::shared_ptr<State> state_;
    UserClock clock_;
};

} // namespace

void Register(ServiceRegistry& registry, Mounts mounts) {
    if (!mounts.sd) {
        mounts.sd = Volume::Card();
    }
    registry.Register(IFileSystemProxy::kInfo,
                      [&registry, state = std::make_shared<State>(std::move(mounts))](Process& client) {
                          return std::make_shared<Proxy>(client.Info(), state, UserClock(registry, client));
                      });
}

} // namespace lichii::os::service::fs
