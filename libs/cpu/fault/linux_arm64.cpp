#include "cpu/fault/decode.hpp"
#include "cpu/fault/posix.hpp"

namespace lichii::cpu::fault {

const bool kProtectionUsesBus = false;

std::optional<Access> Decode(const ucontext_t& context) noexcept {
    return ArmSignalAccess(std::as_bytes(std::span{context.uc_mcontext.__reserved}));
}

} // namespace lichii::cpu::fault
