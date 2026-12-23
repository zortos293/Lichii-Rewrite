#pragma once

#include "cpu/cpu.hpp"

namespace lichii::cpu::fault {

constexpr std::size_t kReservation = (u64{1} << 32) + 2 * Arena::kGuard;

struct Release {
    void operator()(std::byte* base) const;
};

using Page = std::unique_ptr<std::byte, Release>;
Page ReservePage();
bool AllowReads(std::byte* page);
bool AllowWrites(std::byte* page);

} // namespace lichii::cpu::fault
