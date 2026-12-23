#include <windows.h>

#include "base/types.hpp"

namespace lichii {

bool Kill(u32 pid) {
    const auto process = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!process) {
        return false;
    }
    const bool killed = TerminateProcess(process, 95);
    CloseHandle(process);
    return killed;
}

bool WatchChildren() {
    return true;
}

bool Reaped(u32 pid) {
    const auto process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) {
        return GetLastError() == ERROR_INVALID_PARAMETER;
    }
    const auto result = WaitForSingleObject(process, 2000);
    CloseHandle(process);
    return result == WAIT_OBJECT_0;
}

} // namespace lichii
