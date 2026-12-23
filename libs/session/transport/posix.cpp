#include "session/transport/pipe.hpp"

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace lichii::session {

bool SocketPair(int* pair);
bool GuardParent(pid_t parent);

Pipe::~Pipe() {
    if (handle_ >= 0) {
        close(static_cast<int>(handle_));
    }
}

bool Pipe::MakePrivate() const {
    return fcntl(static_cast<int>(handle_), F_SETFD, FD_CLOEXEC) == 0;
}

bool Pipe::Read(std::span<u8> bytes) const {
    while (!bytes.empty()) {
        const auto count = recv(static_cast<int>(handle_), bytes.data(), bytes.size(), 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        bytes = bytes.subspan(static_cast<size_t>(count));
    }
    return true;
}

bool Pipe::Write(std::span<const u8> bytes) const {
    while (!bytes.empty()) {
        const auto count = send(static_cast<int>(handle_), bytes.data(), bytes.size(), MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        bytes = bytes.subspan(static_cast<size_t>(count));
    }
    return true;
}

std::unique_ptr<Child> Child::Spawn(const std::filesystem::path& program) {
    auto child = std::make_unique<Child>();
    Endpoint server;
    auto connect = [](Pipe& a, Pipe& b) {
        int pair[2];
        if (!SocketPair(pair)) {
            return false;
        }
        a = Pipe{pair[0]};
        b = Pipe{pair[1]};
        return true;
    };
    if (!connect(child->channel.output, server.input) || !connect(child->channel.input, server.output) ||
        !connect(child->channel.events, server.events)) {
        return {};
    }
    const std::array fds{server.input.Handle(), server.output.Handle(), server.events.Handle()};
    const auto a = std::to_string(fds[0]);
    const auto b = std::to_string(fds[1]);
    const auto c = std::to_string(fds[2]);
    const auto parent = getpid();
    const auto pid = fork();
    if (pid == -1) {
        return {};
    }
    if (pid == 0) {
        if (!GuardParent(parent)) {
            _exit(127);
        }
        for (const auto fd : fds) {
            if (fcntl(static_cast<int>(fd), F_SETFD, 0) != 0) {
                _exit(127);
            }
        }
        execl(program.c_str(), program.c_str(), "--session", a.c_str(), b.c_str(), c.c_str(), nullptr);
        _exit(127);
    }
    child->pid = static_cast<u32>(pid);
    return child;
}

std::optional<Exit> Child::Wait(std::chrono::milliseconds timeout) const {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + timeout;
    for (;;) {
        int status;
        const auto result = waitpid(static_cast<pid_t>(pid), &status, WNOHANG);
        if (result > 0) {
            if (WIFSIGNALED(status)) {
                return Exit{Reason::Signal, static_cast<u32>(WTERMSIG(status))};
            }
            const auto code = static_cast<u32>(WEXITSTATUS(status));
            return Exit{code == 0 ? Reason::Normal : Reason::Exited, code};
        }
        if (result < 0 && errno != EINTR) {
            return Exit{Reason::Exited};
        }
        if (steady_clock::now() >= deadline) {
            return {};
        }
        std::this_thread::sleep_for(milliseconds{5});
    }
}

void Child::Kill() const {
    kill(static_cast<pid_t>(pid), SIGKILL);
}

} // namespace lichii::session
