#pragma once

#include "cpu/cpu.hpp"
#include "os/service/family.hpp"

namespace lichii::os::svc {

class Kernel;

class Guest final {
public:
    Guest(Ref<Process> process, std::shared_ptr<service::ServiceRegistry> registry,
          ipc::ServiceOptions options = {.missing = ipc::MissingCommands::Refuse});
    ~Guest();

    Result Start(cpu::Registers initial, i32 priority = 44, i32 core = 0);
    [[nodiscard]] bool Wait(Deadline deadline = kNoDeadline);
    void Stop();
    void Join();
    std::optional<cpu::Exception> Fault() const;

private:
    std::unique_ptr<Kernel> kernel_;
};

} // namespace lichii::os::svc
