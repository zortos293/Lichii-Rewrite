#include "session/transport/pipe.hpp"

#include <format>
#include <windows.h>

namespace lichii::session {
namespace {

HANDLE Native(i64 handle) {
    return reinterpret_cast<HANDLE>(handle);
}

bool Connect(Pipe& input, Pipe& output, Pipe& inherited) {
    HANDLE reader;
    HANDLE writer;
    if (!CreatePipe(&reader, &writer, nullptr, 0)) {
        return false;
    }
    input = Pipe{reinterpret_cast<i64>(reader)};
    output = Pipe{reinterpret_cast<i64>(writer)};
    return SetHandleInformation(Native(inherited.Handle()), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
}

} // namespace

std::filesystem::path CurrentProgram() {
    std::wstring path(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (size == path.size()) {
        return {};
    }
    path.resize(size);
    return path;
}

Pipe::~Pipe() {
    if (handle_ != -1) {
        CloseHandle(Native(handle_));
    }
}

bool Pipe::MakePrivate() const {
    return SetHandleInformation(Native(handle_), HANDLE_FLAG_INHERIT, 0);
}

bool Pipe::Read(std::span<u8> bytes) const {
    while (!bytes.empty()) {
        DWORD count;
        if (!ReadFile(Native(handle_), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
            !count) {
            return false;
        }
        bytes = bytes.subspan(count);
    }
    return true;
}

bool Pipe::Write(std::span<const u8> bytes) const {
    while (!bytes.empty()) {
        DWORD count;
        if (!WriteFile(Native(handle_), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
            !count) {
            return false;
        }
        bytes = bytes.subspan(count);
    }
    return true;
}

std::unique_ptr<Child> Child::Spawn(const std::filesystem::path& program) {
    auto child = std::make_unique<Child>();
    Endpoint server;
    if (!Connect(server.input, child->channel.output, server.input) ||
        !Connect(child->channel.input, server.output, server.output) ||
        !Connect(child->channel.events, server.events, server.events)) {
        return {};
    }
    const auto job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        return {};
    }
    child->job = Pipe{reinterpret_cast<i64>(job)};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        return {};
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<u8> storage(size);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) {
        return {};
    }
    std::array handles{Native(server.input.Handle()), Native(server.output.Handle()),
                       Native(server.events.Handle())};
    auto args = std::format(L"\"{}\" --session {} {} {}", program.native(), server.input.Handle(),
                            server.output.Handle(), server.events.Handle());
    PROCESS_INFORMATION info{};
    const bool started =
        UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                  handles.data(), sizeof(handles), nullptr, nullptr) &&
        CreateProcessW(program.c_str(), args.data(), nullptr, nullptr, TRUE,
                       EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr,
                       &startup.StartupInfo, &info);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (!started) {
        return {};
    }
    CloseHandle(info.hThread);
    child->process = Pipe{reinterpret_cast<i64>(info.hProcess)};
    child->pid = info.dwProcessId;
    if (!AssignProcessToJobObject(job, info.hProcess)) {
        child->Kill();
        WaitForSingleObject(info.hProcess, INFINITE);
        return {};
    }
    return child;
}

std::optional<Exit> Child::Wait(std::chrono::milliseconds timeout) const {
    const auto handle = Native(process.Handle());
    if (WaitForSingleObject(handle, static_cast<DWORD>(timeout.count())) == WAIT_TIMEOUT) {
        return {};
    }
    DWORD code;
    if (!GetExitCodeProcess(handle, &code)) {
        return Exit{Reason::Exited};
    }
    return Exit{code == 0 ? Reason::Normal : Reason::Exited, static_cast<u32>(code)};
}

void Child::Kill() const {
    TerminateProcess(Native(process.Handle()), 1);
}

} // namespace lichii::session
