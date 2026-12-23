#include "os/svc/svc.hpp"

#include <format>

#include "os/svc/hos.svc.hpp"
#include "os/svc/registers.hpp"

namespace lichii::os::svc {

void AnswerNotImplemented(SvcHandlers&, Thread&, u32 number, SvcRegisters registers) {
    const auto name = number < kSvcCount ? kSvcInfo[number].name : std::string_view{};
    if (name.empty()) {
        Unimplemented(std::format("svc::[{:#x}]", number));
    } else {
        Unimplemented(name);
    }
    registers[0] = result::svc::kNotImplemented.raw;
}

void Dispatch(SvcHandlers& handlers, Thread& thread, u32 number, SvcRegisters registers) {
    const auto& table = thread.Owner().Info().is_64bit ? kTable64 : kTable32;
    const auto entry = number < kSvcCount ? table[number] : AnswerNotImplemented;
    entry(handlers, thread, number, registers);
}

} // namespace lichii::os::svc
