#pragma once

#include <atomic>
#include <cstddef>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <optional>

#include "base/types.hpp"
#include "cpu/cpu.hpp"

namespace lichii::test {

std::byte* ReserveHostMemory(std::size_t size);
void CommitHostMemory(std::byte* start, std::size_t size);
void ReleaseHostMemory(std::byte* start, std::size_t size);

// An arena with its guards, and kOutside bytes of ordinary host memory beyond each guard.
class GuestMemory {
public:
    static constexpr unsigned kAddressBits = 39;
    static constexpr u64 kSize = u64{1} << kAddressBits;
    static constexpr u64 kOutside = 16 * 1024 * 1024;

    GuestMemory() : start_(ReserveHostMemory(kReserved)) {}
    ~GuestMemory() { ReleaseHostMemory(start_, kReserved); }
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    cpu::Arena arena() const { return {.base = Host(0), .address_bits = kAddressBits}; }

    // Unlike the guest, these can also name memory outside the arena.
    std::byte* Host(i64 address) const { return start_ + static_cast<i64>(kMargin) + address; }
    void Commit(i64 address, u64 size) { CommitHostMemory(Host(address), size); }

    void Write(u64 address, std::initializer_list<u32> words) {
        std::memcpy(Host(static_cast<i64>(address)), words.begin(), words.size() * sizeof(u32));
    }
    u64 Read(u64 address) const {
        u64 value;
        std::memcpy(&value, Host(static_cast<i64>(address)), sizeof value);
        return value;
    }

private:
    static constexpr u64 kMargin = kOutside + cpu::Arena::kGuard;
    static constexpr std::size_t kReserved = kMargin + kSize + kMargin;

    std::byte* start_;
};

// Answers with the functions a test sets. Without one, SVCs and exceptions end the run.
class ScriptedHost final : public cpu::Host {
public:
    std::function<cpu::Next(cpu::Registers&, u32)> svc;
    std::function<cpu::Next(cpu::Registers&)> poll;
    std::function<cpu::Next(cpu::Registers&, const cpu::Exception&)> raise;
    std::function<u64()> ticks;
    std::optional<cpu::Exception> exception; // the last one
    std::atomic<unsigned> polls = 0;

    cpu::Next Svc(cpu::Registers& registers, u32 number) noexcept override {
        return svc ? svc(registers, number) : cpu::Next::Exit;
    }
    cpu::Next Poll(cpu::Registers& registers) noexcept override {
        ++polls;
        return poll ? poll(registers) : cpu::Next::Resume;
    }
    cpu::Next Raise(cpu::Registers& registers, const cpu::Exception& raised) noexcept override {
        exception = raised;
        return raise ? raise(registers, raised) : cpu::Next::Exit;
    }
    u64 Ticks() noexcept override { return ticks ? ticks() : 0; }
};

} // namespace lichii::test
