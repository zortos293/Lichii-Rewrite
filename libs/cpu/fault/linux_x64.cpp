#include "cpu/fault/decode.hpp"
#include "cpu/fault/posix.hpp"

namespace lichii::cpu::fault {

const bool kProtectionUsesBus = false;

std::optional<Access> Decode(const ucontext_t& context) noexcept {
    const auto& regs = context.uc_mcontext.gregs;
    return X64Access(static_cast<u64>(regs[REG_TRAPNO]), static_cast<u64>(regs[REG_ERR]));
}

} // namespace lichii::cpu::fault
