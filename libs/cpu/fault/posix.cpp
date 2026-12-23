#include "cpu/fault/posix.hpp"

#include <cerrno>
#include <setjmp.h>
#include <unistd.h>

namespace lichii::cpu::fault {

Action DispatchSignal(Frame& frame, int signal, const siginfo_t* info, const ucontext_t* context) noexcept {
    if (!info || !context || info->si_signo != signal)
        return Action::Forward;
    const bool segv = signal == SIGSEGV && (info->si_code == SEGV_ACCERR || info->si_code == SEGV_MAPERR);
    // XNU bsd/dev/arm/unix_signal.c labels every SIGBUS BUS_ADRALN. ESR distinguishes page faults.
    const bool bus = kProtectionUsesBus && signal == SIGBUS && info->si_code == BUS_ADRALN;
    if (!segv && !bus)
        return Action::Forward;
    return Dispatch(frame, reinterpret_cast<std::uintptr_t>(info->si_addr), Decode(*context));
}

namespace {

struct sigaction g_segv{};
struct sigaction g_bus{};

void Forward(int signal, siginfo_t* info, void* context) noexcept {
    const auto& previous = signal == SIGBUS ? g_bus : g_segv;
    if (previous.sa_handler == SIG_IGN && info && info->si_code <= 0)
        return;
    if (previous.sa_handler == SIG_DFL || previous.sa_handler == SIG_IGN) {
        struct sigaction action{};
        action.sa_handler = SIG_DFL;
        sigemptyset(&action.sa_mask);
        if (sigaction(signal, &action, nullptr) != 0 || raise(signal) != 0)
            _exit(128 + signal);
    } else if (previous.sa_flags & SA_SIGINFO) {
        previous.sa_sigaction(signal, info, context);
    } else {
        previous.sa_handler(signal);
    }
}

void Handle(int signal, siginfo_t* info, void* context) noexcept {
    const int saved = errno;
    auto* frame = ExchangeFrame(nullptr);
    if (frame) {
        const auto action = DispatchSignal(*frame, signal, info, static_cast<ucontext_t*>(context));
        errno = saved;
        if (action == Action::Exit)
            siglongjmp(*static_cast<sigjmp_buf*>(frame->jump), 1);
        if (action == Action::Retry) {
            ExchangeFrame(frame);
            return;
        }
    }
    errno = saved;
    Forward(signal, info, context);
    ExchangeFrame(frame);
}

bool Hook(int signal, struct sigaction& previous) {
    if (sigaction(signal, nullptr, &previous) != 0 ||
        (static_cast<unsigned>(previous.sa_flags) & static_cast<unsigned>(SA_RESETHAND)) != 0)
        return false;
    struct sigaction action{};
    action.sa_sigaction = Handle;
    action.sa_mask = previous.sa_mask;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | (previous.sa_flags & SA_RESTART);
    return sigaction(signal, &action, nullptr) == 0;
}

} // namespace

bool Install() noexcept {
    if (!Hook(SIGSEGV, g_segv))
        return false;
    if (!kProtectionUsesBus || Hook(SIGBUS, g_bus))
        return true;
    sigaction(SIGSEGV, &g_segv, nullptr);
    return false;
}

std::optional<Exception> Enter(Frame& frame, Entry entry, void* context) noexcept {
    sigjmp_buf jump;
    frame.jump = &jump;
    if (sigsetjmp(jump, 1) != 0)
        return frame.exception;
    ExchangeFrame(&frame);
    entry(context);
    ExchangeFrame(nullptr);
    return {};
}

} // namespace lichii::cpu::fault
