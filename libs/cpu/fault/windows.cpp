#include "cpu/fault/windows.hpp"

#include <setjmp.h>

#include "cpu/fault/decode.hpp"

namespace lichii::cpu::fault {

Action DispatchException(Frame& frame, const EXCEPTION_POINTERS* pointers) noexcept {
    if (!pointers || !pointers->ExceptionRecord || !pointers->ContextRecord)
        return Action::Forward;
    const auto& record = *pointers->ExceptionRecord;
    if (record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record.ExceptionFlags != 0 ||
        record.NumberParameters != 2)
        return Action::Forward;
    return Dispatch(frame, record.ExceptionInformation[1], WindowsAccess(record.ExceptionInformation[0]));
}

namespace {

LONG CALLBACK Handle(EXCEPTION_POINTERS* pointers) noexcept {
    auto* frame = ExchangeFrame(nullptr);
    if (!frame)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto saved = GetLastError();
    const auto action = DispatchException(*frame, pointers);
    SetLastError(saved);
    if (action == Action::Exit)
        longjmp(*static_cast<jmp_buf*>(frame->jump), 1);
    ExchangeFrame(frame);
    return action == Action::Retry ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

bool Install() noexcept {
    return AddVectoredExceptionHandler(1, Handle) != nullptr;
}

std::optional<Exception> Enter(Frame& frame, Entry entry, void* context) noexcept {
    jmp_buf jump;
    frame.jump = &jump;
    if (setjmp(jump) != 0)
        return frame.exception;
    ExchangeFrame(&frame);
    entry(context);
    ExchangeFrame(nullptr);
    return {};
}

} // namespace lichii::cpu::fault
