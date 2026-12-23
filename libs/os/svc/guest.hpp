#pragma once

#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "cpu/cpu.hpp"
#include "os/service/family.hpp"

namespace lichii::os::svc {

class Kernel;

class ThunkWait {
public:
    ThunkWait(Deadline deadline, u64 timeout_value) : deadline_(deadline), timeout_value_(timeout_value) {}
    void Complete(u64 value);
    [[nodiscard]] std::optional<u64> Await(Thread& self);

private:
    const Deadline deadline_;
    const u64 timeout_value_;
    std::mutex mutex_;
    Thread* waiting_{};
    std::optional<u64> result_;
};

struct Thunks {
    u64 address{};
    u64 size{};
    u32 number{};
    using Outcome = std::expected<std::shared_ptr<ThunkWait>, std::string>;
    std::function<Outcome(cpu::Registers&)> invoke{};

    bool Matches(u64 next_pc, u32 svc) const {
        if (!invoke || svc != number || next_pc < 4 || next_pc - 4 < address || size < 8) {
            return false;
        }
        const u64 offset = next_pc - 4 - address;
        return offset <= size - 8 && offset % 8 == 0;
    }
};

class Guest final {
public:
    Guest(Ref<Process> process, std::shared_ptr<service::ServiceRegistry> registry,
          ipc::ServiceOptions options = {.missing = ipc::MissingCommands::Refuse}, Thunks thunks = {});
    ~Guest();

    Result Start(cpu::Registers initial, i32 priority = 44, i32 core = 0);
    [[nodiscard]] bool Wait(Deadline deadline = kNoDeadline);
    void Stop();
    void Join();
    std::optional<cpu::Exception> Fault() const;
    std::string HostError() const;

private:
    std::unique_ptr<Kernel> kernel_;
};

} // namespace lichii::os::svc
