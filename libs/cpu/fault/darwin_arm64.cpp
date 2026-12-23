#include "cpu/fault/decode.hpp"
#include "cpu/fault/posix.hpp"

namespace lichii::cpu::fault {

const bool kProtectionUsesBus = true;

std::optional<Access> Decode(const ucontext_t& context) noexcept {
    if (!context.uc_mcontext)
        return {};
    return ArmAccess(context.uc_mcontext->__es.__esr);
}

} // namespace lichii::cpu::fault
