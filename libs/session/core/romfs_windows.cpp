#include "session/core/romfs_snapshot.hpp"

#include <atomic>
#include <format>
#include <mutex>
#include <windows.h>
#include <winternl.h>

namespace lichii::session::headless {
namespace {

struct Close {
    void operator()(HANDLE file) const { CloseHandle(file); }
};
using Handle = std::unique_ptr<void, Close>;

class Node {
public:
    static std::optional<Node> Root(const std::filesystem::path& path) {
        const auto drive = path.root_name().native();
        if (!drive.empty() && (drive.size() != 2 || drive[1] != ':' || !path.has_root_directory())) {
            return {};
        }
        const auto base = path.has_root_directory() ? path.root_path() : std::filesystem::path{L"."};
        HANDLE handle = CreateFileW(
            base.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            return {};
        }
        auto dir = Check(Handle{handle});
        for (const auto& part : path.relative_path()) {
            if (part == L"." || part.empty()) {
                continue;
            }
            if (!dir || part == L".." || part.native().contains(L':')) {
                return {};
            }
            dir = dir->OpenRelative(part.native(), OBJ_CASE_INSENSITIVE);
        }
        if (!dir || !dir->Directory()) {
            return {};
        }
        return dir;
    }

    std::optional<Node> Open(const std::string& name) const {
        return OpenRelative(std::filesystem::path{std::u8string{name.begin(), name.end()}}.native(), 0);
    }

    bool List(const auto& add) const {
        alignas(FILE_ID_BOTH_DIR_INFO) std::array<u8, 8192> buffer{};
        while (GetFileInformationByHandleEx(file_.get(), FileIdBothDirectoryInfo, buffer.data(),
                                            buffer.size())) {
            const auto* entry = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(buffer.data());
            for (;;) {
                const auto length = static_cast<int>(entry->FileNameLength / sizeof(wchar_t));
                std::array<char, 1024> utf8{};
                const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, entry->FileName, length,
                                                  utf8.data(), utf8.size(), nullptr, nullptr);
                if (n <= 0 || (entry->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                    !add(std::string(utf8.data(), static_cast<size_t>(n)))) {
                    return false;
                }
                if (!entry->NextEntryOffset) {
                    break;
                }
                entry = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(reinterpret_cast<const u8*>(entry) +
                                                                       entry->NextEntryOffset);
            }
        }
        return GetLastError() == ERROR_NO_MORE_FILES;
    }

    bool Directory() const { return info_.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY; }
    u64 Size() const { return (u64{info_.nFileSizeHigh} << 32) | info_.nFileSizeLow; }
    u64 SkipHole(u64) const { return 0; }
    bool Read(std::span<u8> bytes) const {
        DWORD count{};
        return ReadFile(file_.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) &&
               count == bytes.size();
    }
    bool Stable() const {
        BY_HANDLE_FILE_INFORMATION after{};
        return GetFileInformationByHandle(file_.get(), &after) &&
               after.dwFileAttributes == info_.dwFileAttributes &&
               after.nNumberOfLinks == info_.nNumberOfLinks && after.nFileSizeLow == info_.nFileSizeLow &&
               after.nFileSizeHigh == info_.nFileSizeHigh &&
               CompareFileTime(&after.ftLastWriteTime, &info_.ftLastWriteTime) == 0;
    }

private:
    Node(Handle file, BY_HANDLE_FILE_INFORMATION info) : file_(std::move(file)), info_(info) {}

    static std::optional<Node> Check(Handle file) {
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(), &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) ||
            (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && info.nNumberOfLinks != 1)) {
            return {};
        }
        return Node{std::move(file), info};
    }

    std::optional<Node> OpenRelative(const std::wstring& name, ULONG flags) const {
        if (name.size() > 255) {
            return {};
        }
        const auto length = static_cast<USHORT>(name.size() * sizeof(wchar_t));
        UNICODE_STRING component{length, length, const_cast<wchar_t*>(name.data())};
        OBJECT_ATTRIBUTES attributes{};
        attributes.Length = sizeof(attributes);
        attributes.RootDirectory = file_.get();
        attributes.ObjectName = &component;
        attributes.Attributes = flags;
        IO_STATUS_BLOCK status{};
        HANDLE child{};
        if (NtCreateFile(&child, GENERIC_READ | SYNCHRONIZE, &attributes, &status, nullptr, 0,
                         FILE_SHARE_READ, FILE_OPEN, FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
                         nullptr, 0) < 0) {
            return {};
        }
        return Check(Handle{child});
    }

    Handle file_;
    BY_HANDLE_FILE_INFORMATION info_;
};

class Temporary {
public:
    Temporary() {
        std::error_code error;
        const auto directory = std::filesystem::temp_directory_path(error);
        if (error) {
            return;
        }
        static std::atomic<u64> sequence{};
        const auto path =
            directory / std::format(L"lichii-romfs-{}-{}.tmp", GetCurrentProcessId(), ++sequence);
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            file_.reset(file);
        }
    }
    bool Write(std::span<const u8> bytes) {
        DWORD count{};
        return file_ &&
               WriteFile(file_.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) &&
               count == bytes.size();
    }
    bool Flush() { return FlushFileBuffers(file_.get()); }
    bool Read(u64 offset, std::span<u8> bytes) {
        std::lock_guard lock{mutex_};
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(offset);
        DWORD count{};
        return SetFilePointerEx(file_.get(), position, nullptr, FILE_BEGIN) &&
               ReadFile(file_.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) &&
               count == bytes.size();
    }

private:
    Handle file_;
    std::mutex mutex_;
};

} // namespace

Mount SnapshotDirectory(const std::filesystem::path& root, const ContinueLoad& progress) {
    return BuildSnapshot<Node, Temporary>(root, progress);
}

} // namespace lichii::session::headless
