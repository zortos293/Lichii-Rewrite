#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

#include "base/types.hpp"

// Runs the code of one guest process. The kernel in libs/os implements Host and owns the memory and threads.
// Every address is a guest address, except Arena::base.
namespace lichii::cpu {

enum class Model : u8 { CortexA57, CortexA78C }; // Switch 1, Switch 2
enum class Isa : u8 { A64, A32 };

// What CNTFRQ_EL0 reads as, and the rate of Host::Ticks.
constexpr u64 TickFrequency(Model model) {
    return model == Model::CortexA78C ? 31'250'000 : 19'200'000;
}

// Stack for a host thread that calls Thread::Run: each guest call also takes a frame of it.
inline constexpr std::size_t kHostStackSize = 32 * 1024 * 1024;

// Reserve 2^address_bits bytes, plus guards for displacements from a masked address.
struct Arena {
    // Its owner also reserves this much on both sides of it, with no access.
    static constexpr std::size_t kGuard = 64 * 1024;

    std::byte* base; // the host address of guest address 0
    unsigned address_bits;

    static constexpr unsigned kMinAddressBits = 32;
    static constexpr unsigned kMaxAddressBits = 47;
};

struct Vector {
    u64 low, high;
};

// In a 32-bit thread R0 to R14 are x[0] to x[14], D0 to D31 fill v[0] to v[15], and bit 0 of pc means Thumb.
struct Registers {
    std::array<u64, 31> x{};
    u64 sp{};
    u64 pc{};
    u32 negative{}, zero{}, carry{}, overflow{}; // NZCV, each 0 or 1
    std::array<Vector, 32> v{};
    u32 fpcr{}, fpsr{};
    u64 tpidr{}, tpidrro{}; // the guest writes the first and only reads the second
};

enum class Access : u8 { Read, Write, Execute };

struct Exception {
    enum class Kind : u8 {
        UndefinedInstruction, // detail: the instruction
        Breakpoint,           // detail: the immediate of BRK
        InstructionAbort,     // address: where there is no code
        DataAbort,            // address, access. The registers are out of date, so only Exit is allowed.
    };
    Kind kind;
    Access access;
    u32 detail;
    u64 address;
};

enum class [[nodiscard]] Next : u8 {
    Resume, // go on at registers.pc
    Exit,   // Thread::Run returns
};

// The kernel's side of a guest thread. Thread::Run makes every call, on its own host thread.
// Register references last for the call. Returning from Svc, Poll or Raise clears the exclusive monitor.
class Host {
public:
    // registers.pc is already past the SVC.
    virtual Next Svc(Registers& registers, u32 number) noexcept = 0;
    // Answers Thread::RequestPoll.
    virtual Next Poll(Registers& registers) noexcept = 0;
    // registers.pc is at the instruction, so Resume runs it again unless the host moves pc.
    virtual Next Raise(Registers& registers, const Exception& exception) noexcept = 0;
    // CNTPCT_EL0 and CNTVCT_EL0.
    virtual u64 Ticks() noexcept = 0;

protected:
    ~Host() = default;
};

class Thread {
public:
    virtual ~Thread() = default;
    // Run on the owning host thread, never recursively. Returns the last state on Next::Exit.
    virtual void Run(Registers& registers) = 0;
    // From any thread, even before Run. Requests coalesce until entry, an SVC or a backward branch.
    virtual void RequestPoll() noexcept = 0;
};

// Apply patches in the arena before Create or Map: cached code is keyed on the resulting bytes.
// The bytes stay readable until Unmap or the last thread and process are gone. The entry list is copied.
struct CodeImage {
    u64 address; // aligned to a 4 KiB guest page, independent of host page size
    u64 size;
    // Function starts from .eh_frame_hdr and the symbols, as addresses. A missing one only costs a stutter.
    std::span<const u64> entries;
};

struct ProcessConfig {
    Model model;
    Isa isa;
    Arena arena;
    std::span<const CodeImage> modules; // loaded at start. Calls into them are faster than into a later Map.
    std::filesystem::path cache_directory{}; // of this title, and private to the user. Empty: keep nothing.
};

struct Stats {
    u64 misses;     // jumps to code that had to be compiled or looked up first
    u64 functions;  // compiled while running
    u64 cached;     // units loaded from cache_directory
    u64 code_bytes; // host code
};

// Any thread may call these, including from Host. Threads may outlive Process but not Host or Arena.
class Process {
public:
    static std::expected<std::unique_ptr<Process>, std::string> Create(const ProcessConfig& config);
    virtual ~Process() = default;

    virtual std::expected<void, std::string> Map(const CodeImage& image) = 0;
    // For an image that Map added. No thread may be running its code.
    virtual void Unmap(u64 address) = 0;
    // After a host edit. Guest IC IVAU needs no call. Other threads may finish the old code.
    virtual void Invalidate(u64 address, u64 size) = 0;

    virtual std::unique_ptr<Thread> NewThread(Host& host) = 0;
    virtual Stats GetStats() const = 0;
};

} // namespace lichii::cpu
