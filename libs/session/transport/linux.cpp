#include <csignal>
#include <filesystem>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace lichii::session {

std::filesystem::path CurrentProgram() {
    std::error_code error;
    return std::filesystem::read_symlink("/proc/self/exe", error);
}

bool SocketPair(int* pair) {
    return socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0;
}

bool GuardParent(pid_t parent) {
    return prctl(PR_SET_PDEATHSIG, SIGKILL) == 0 && getppid() == parent;
}

} // namespace lichii::session
