#include "session/core/guest.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <utility>

#include <picosha2.h>

#include "base/unimplemented.hpp"
#include "base/version.hpp"
#include "os/loader/loader.hpp"
#include "os/svc/guest.hpp"
#include "session/core/gpu/graphics.hpp"

namespace lichii::session {
namespace {

using Clock = std::chrono::steady_clock;

std::string_view LoadError(os::loader::Error error) {
    using enum os::loader::Error;
    switch (error) {
    case InvalidLayout:
        return "Invalid NRO layout";
    case Unsupported:
        return "Unsupported NRO format";
    case ProtectedOrOpaque:
        return "Expected a plain NRO";
    case TooLarge:
        return "NRO exceeds loader limits";
    case Compression:
        return "Decompression failed";
    case Integrity:
        return "Integrity check failed";
    case Patch:
        return "Patching failed";
    case AddressSpace:
        return "Cannot reserve guest address space";
    case Mapping:
        return "Cannot map guest memory";
    }
    std::unreachable();
}

std::string_view FaultName(cpu::Exception::Kind kind) {
    using enum cpu::Exception::Kind;
    switch (kind) {
    case UndefinedInstruction:
        return "Undefined instruction";
    case Breakpoint:
        return "Guest breakpoint";
    case InstructionAbort:
        return "Instruction abort";
    case DataAbort:
        return "Data abort";
    }
    std::unreachable();
}

} // namespace

struct Guest::Run {
    Run(os::loader::Loaded image, os::Ref<os::Process> process,
        std::shared_ptr<os::service::ServiceRegistry> services, LxSurface surface)
        : loaded(std::move(image)), graphics(loaded, process, *services, surface),
          guest(std::move(process), std::move(services), {.missing = os::ipc::MissingCommands::Refuse},
                graphics.Calls()) {}

    os::loader::Loaded loaded;
    Graphics graphics;
    os::svc::Guest guest;
    Clock::time_point started = Clock::now();
};

Guest::Guest(LxSurface surface) : surface_(surface) {}
Guest::~Guest() = default;

std::optional<Fatal> Guest::Start(const Boot& boot, std::shared_ptr<os::service::ServiceRegistry> services,
                                  GuestOptions options) try {
    if (run_) {
        return Fatal{FatalKind::EmulatorError, "Guest already running", {}};
    }
    failure_.reset();
    amberlith_ = false;
    snapshot_ = {};
    snapshot_.lichii_version = kVersion;
    if (boot.title_id != 0) {
        return Fatal{FatalKind::CannotLoad, "An NRO has no selectable title ID", {}};
    }
    const std::filesystem::path path{std::u8string{boot.path.begin(), boot.path.end()}};
    std::error_code error;
    if (boot.path.contains('\0') || !std::filesystem::is_regular_file(path, error)) {
        return Fatal{FatalKind::CannotLoad, "Expected a regular NRO file", error ? error.message() : ""};
    }
    std::ifstream file{path, std::ios::binary | std::ios::ate};
    const std::streamoff size = file.tellg();
    if (size <= 0 || size > 512 * 1024 * 1024) {
        return Fatal{FatalKind::CannotLoad, "Expected a readable NRO of at most 512 MiB", {}};
    }
    source_.resize(static_cast<size_t>(size));
    if (!file.seekg(0).read(reinterpret_cast<char*>(source_.data()), size)) {
        return Fatal{FatalKind::CannotLoad, "Cannot read NRO", {}};
    }
    amberlith_ = size == 3950232 && picosha2::hash256_hex_string(source_) ==
                                        "ffc37a1fc0d219eafcfe3fc857f356e3364307360f660b2c55ad01c314687b52";
    if (options.require_amberlith && !amberlith_) {
        return Fatal{FatalKind::CannotLoad, "Expected the pinned Amberlith NRO (21c75b5)", {}};
    }
    memory_gb_ = options.memory_gb;
    return StartImage(std::move(services));
} catch (const std::filesystem::filesystem_error& error) {
    return Fatal{FatalKind::CannotLoad, "Invalid NRO path", error.code().message()};
} catch (const std::bad_alloc&) {
    return Fatal{FatalKind::OutOfMemory, "Not enough memory to read the guest", {}};
} catch (const std::exception& error) {
    return Fatal{FatalKind::EmulatorError, "Cannot read guest", error.what()};
}

std::optional<Fatal> Guest::Restart(std::shared_ptr<os::service::ServiceRegistry> services) {
    if (!amberlith_ || run_ || !failure_ || failure_->kind != FatalKind::GuestCrash) {
        return Fatal{FatalKind::EmulatorError, "No interrupted Amberlith run", {}};
    }
    failure_.reset();
    snapshot_.build_ids.clear();
    snapshot_.unimplemented.clear();
    return StartImage(std::move(services));
}

std::optional<Fatal> Guest::StartImage(std::shared_ptr<os::service::ServiceRegistry> services) try {
    if (!services) {
        return Fatal{FatalKind::EmulatorError, "Missing guest services", {}};
    }
    auto loaded =
        os::loader::LoadNro(source_, {.memory = {.memory_gb = memory_gb_}, .redirect = Graphics::Redirect()});
    if (!loaded) {
        return Fatal{FatalKind::CannotLoad, std::string{LoadError(loaded.error())}, {}};
    }
    snapshot_.title_name = loaded->title.process.name;
    snapshot_.title_id = loaded->title.process.program_id;
    for (const auto& module : loaded->modules) {
        auto& id = snapshot_.build_ids.emplace_back();
        for (const auto byte : module.build_id) {
            id += std::format("{:02X}", byte);
        }
    }
    auto process = loaded->CreateProcess(0x51);
    if (!process) {
        return Fatal{FatalKind::EmulatorError, "Cannot create guest process", process.error()};
    }
    auto run = std::make_unique<Run>(std::move(*loaded), std::move(*process), std::move(services), surface_);
    const auto& title = run->loaded.title;
    if (auto result = run->guest.Start(run->loaded.registers, title.priority, title.core); !result.Ok()) {
        return Fatal{FatalKind::EmulatorError, "Cannot start guest thread", os::Describe(result)};
    }
    run_ = std::move(run);
    return {};
} catch (const std::bad_alloc&) {
    return Fatal{FatalKind::OutOfMemory, "Not enough memory to start the guest", {}};
} catch (const std::exception& error) {
    return Fatal{FatalKind::EmulatorError, "Cannot start guest", error.what()};
}

bool Guest::WaitUntil(Clock::time_point deadline) {
    if (!run_ || surface_.kind == LX_SURFACE_NONE) {
        return !run_ || run_->guest.Wait(deadline);
    }
    for (;;) {
        if (run_->graphics.Closed()) {
            run_->guest.Stop();
        }
        const auto check = Clock::now() + std::chrono::milliseconds{20};
        if (deadline <= check) {
            return run_->guest.Wait(deadline);
        }
        if (run_->guest.Wait(check)) {
            return true;
        }
    }
}

void Guest::Stop() {
    if (run_) {
        run_->guest.Stop();
    }
}

std::optional<Fatal> Guest::Join() {
    if (run_) {
        run_->guest.Join();
        const auto elapsed = Clock::now() - run_->started;
        snapshot_.played_ms +=
            static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
        if (auto error = run_->guest.HostError(); !error.empty()) {
            failure_ = Fatal{FatalKind::EmulatorError, "Guest host call failed", std::move(error)};
        } else if (auto fault = run_->guest.Fault()) {
            failure_ = Fatal{FatalKind::GuestCrash, std::string{FaultName(fault->kind)},
                             std::format("address={:#x}, detail={:#x}", fault->address, fault->detail)};
        }
        run_.reset();
        for (const auto& call : UnimplementedCalls()) {
            snapshot_.unimplemented.push_back({call.name, call.count});
        }
    }
    return failure_;
}

SessionSnapshot Guest::Snapshot() const {
    return snapshot_;
}

} // namespace lichii::session
