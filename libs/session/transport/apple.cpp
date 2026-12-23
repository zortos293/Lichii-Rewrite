#include <fcntl.h>
#include <filesystem>
#include <mach-o/dyld.h>
#include <sys/socket.h>
#include <unistd.h>

namespace lichii::session {

std::filesystem::path CurrentProgram() {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) {
        return {};
    }
    return path.c_str();
}

bool SocketPair(int* pair) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
        return false;
    }
    if (fcntl(pair[0], F_SETFD, FD_CLOEXEC) != 0 || fcntl(pair[1], F_SETFD, FD_CLOEXEC) != 0) {
        close(pair[0]);
        close(pair[1]);
        return false;
    }
    return true;
}

bool GuardParent(pid_t parent) {
    return getppid() == parent;
}

} // namespace lichii::session
