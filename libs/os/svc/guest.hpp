#pragma once

#include <expected>
#include <functional>
#include <string>

#include "cpu/cpu.hpp"
#include "os/service/family.hpp"

namespace lichii::os::svc {

class Kernel;

struct Thunks {
    u64 address{};
    u64 size{};
    u32 number{};
    std::function<std::expected<void, std::string>(cpu::Registers&)> invoke{};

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
