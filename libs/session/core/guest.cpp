#include "session/core/guest.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <utility>

#include <picosha2.h>

#include "base/unimplemented.hpp"
#include "base/version.hpp"
#include "os/loader/loader.hpp"
#include "os/svc/guest.hpp"
#include "session/core/gpu/graphics.hpp"
#include "session/core/romfs.hpp"

namespace lichii::session {
namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

std::string LoadError(os::loader::Error error, std::string_view format) {
    using enum os::loader::Error;
    switch (error) {
    case InvalidLayout:
        return std::format("Invalid {} layout", format);
    case Unsupported:
        return std::format("Unsupported {} format", format);
    case ProtectedOrOpaque:
        if (format == "ExeFS") {
            return "ExeFS requires unsigned main.npdm metadata";
        }
        return std::format("Expected a plain {}", format);
    case TooLarge:
        return std::format("{} exceeds loader limits", format);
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

os::loader::Result<os::loader::Loaded> LoadDirectory(fs::path root, u32 memory_gb) {
    using enum os::loader::Error;
    while (root.has_relative_path() && root.has_parent_path() &&
           (root.filename().empty() || root.filename() == ".")) {
        root = root.parent_path();
    }
    if (!fs::is_directory(fs::symlink_status(root))) {
        return std::unexpected(InvalidLayout);
    }
    std::map<std::string, std::vector<u8>> members;
    size_t remaining = 512u << 20;
    for (const auto& entry : fs::directory_iterator{root}) {
        const auto name = entry.path().filename().string();
        const bool sub =
            name.size() == 7 && name.starts_with("subsdk") && name.back() >= '0' && name.back() <= '9';
        if ((!sub && name != "main" && name != "main.npdm" && name != "rtld" && name != "sdk") ||
            !fs::is_regular_file(entry.symlink_status()) || entry.hard_link_count() != 1 ||
            members.contains(name)) {
            return std::unexpected(InvalidLayout);
        }
        const auto size = entry.file_size();
        if (size > remaining || size > (name == "main.npdm" ? 32u << 10 : 256u << 20)) {
            return std::unexpected(TooLarge);
        }
        auto& bytes = members[name];
        bytes.resize(size);
        std::ifstream file{entry.path(), std::ios::binary};
        if (!size || !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)) ||
            file.peek() != std::char_traits<char>::eof() || file.bad()) {
            return std::unexpected(InvalidLayout);
        }
        remaining -= size;
    }
    std::vector<os::fs::container::File> files;
    for (const auto& [name, data] : members) {
        files.push_back({name, data});
    }
    return os::loader::LoadExeFs(files,
                                 {.memory = {.memory_gb = memory_gb}, .redirect = Graphics::Redirect()});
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

Guest::Guest(LxSurface surface, WindowPolicy policy)
    : surface_(surface),
      require_window_(surface.kind != LX_SURFACE_NONE && policy == WindowPolicy::RequireIfRequested) {}
Guest::~Guest() = default;

std::optional<Fatal> Guest::Start(const Boot& boot, std::shared_ptr<os::service::ServiceRegistry> services,
                                  GuestOptions options) try {
    if (run_) {
        return Fatal{FatalKind::EmulatorError, "Guest already running", {}};
    }
    failure_.reset();
    source_.reset();
    sd_.reset();
    amberlith_ = false;
    snapshot_ = {};
    presented_frames_ = 0;
    snapshot_.lichii_version = kVersion;
    if (boot.path.empty() || boot.path.contains('\0')) {
        return Fatal{FatalKind::CannotLoad, "Invalid guest path", {}};
    }
    const fs::path path{std::u8string{boot.path.begin(), boot.path.end()}};
    if (options.input == GuestInput::ExeFs) {
        auto image = LoadDirectory(path, options.memory_gb);
        if (!image) {
            return Fatal{FatalKind::CannotLoad, LoadError(image.error(), "ExeFS"), {}};
        }
        if (boot.title_id && boot.title_id != image->title.process.program_id) {
            return Fatal{FatalKind::CannotLoad, "ExeFS program ID does not match the selected title", {}};
        }
        if (options.mount_romfs) {
            if (auto error = options.mount_romfs()) {
                return error;
            }
        }
        return StartImage(std::move(*image), std::move(services));
    }
    if (boot.title_id != 0) {
        return Fatal{FatalKind::CannotLoad, "An NRO has no selectable title ID", {}};
    }
    std::error_code error;
    if (!fs::is_regular_file(path, error)) {
        return Fatal{FatalKind::CannotLoad, "Expected a regular NRO file", error ? error.message() : ""};
    }
    std::ifstream file{path, std::ios::binary | std::ios::ate};
    const std::streamoff size = file.tellg();
    if (size <= 0 || size > 512 * 1024 * 1024) {
        return Fatal{FatalKind::CannotLoad, "Expected a readable NRO of at most 512 MiB", {}};
    }
    std::vector<u8> source(static_cast<size_t>(size));
    if (!file.seekg(0).read(reinterpret_cast<char*>(source.data()), size)) {
        return Fatal{FatalKind::CannotLoad, "Cannot read NRO", {}};
    }
    amberlith_ = size == 3950232 && picosha2::hash256_hex_string(source) ==
                                        "ffc37a1fc0d219eafcfe3fc857f356e3364307360f660b2c55ad01c314687b52";
    if (options.input == GuestInput::Amberlith && !amberlith_) {
        return Fatal{FatalKind::CannotLoad, "Expected the pinned Amberlith NRO (21c75b5)", {}};
    }
    memory_gb_ = options.memory_gb;
    source_ = std::make_shared<const std::vector<u8>>(std::move(source));
    sd_ = std::move(options.sd);
    return StartNro(std::move(services));
} catch (const std::filesystem::filesystem_error& error) {
    return Fatal{FatalKind::CannotLoad, "Cannot read guest path", error.code().message()};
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
    return StartNro(std::move(services));
}

std::optional<Fatal> Guest::StartNro(std::shared_ptr<os::service::ServiceRegistry> services) try {
    auto source = amberlith_ ? source_ : std::move(source_);
    auto loaded =
        os::loader::LoadNro(*source, {.memory = {.memory_gb = memory_gb_}, .redirect = Graphics::Redirect()});
    if (!loaded) {
        return Fatal{FatalKind::CannotLoad, LoadError(loaded.error(), "NRO"), {}};
    }
    auto romfs = headless::MountNroRomFs(std::move(source));
    if (!romfs) {
        return romfs.error();
    }
    if (services) {
        os::service::fs::Register(*services, {.sd = sd_, .romfs = std::move(*romfs)});
    }
    return StartImage(std::move(*loaded), std::move(services));
} catch (const std::bad_alloc&) {
    return Fatal{FatalKind::OutOfMemory, "Not enough memory to load the NRO", {}};
} catch (const std::exception& error) {
    return Fatal{FatalKind::EmulatorError, "Cannot load NRO", error.what()};
}

std::optional<Fatal> Guest::StartImage(os::loader::Loaded image,
                                       std::shared_ptr<os::service::ServiceRegistry> services) try {
    if (!services) {
        return Fatal{FatalKind::EmulatorError, "Missing guest services", {}};
    }
    if (require_window_ && !image.thunk_base) {
        return Fatal{FatalKind::CannotLoad, "Windowed execution requires an NVN bootstrap export", {}};
    }
    snapshot_.title_name = image.title.process.name;
    snapshot_.title_id = image.title.process.program_id;
    for (const auto& module : image.modules) {
        std::string id;
        for (const auto byte : module.build_id) {
            id += std::format("{:02X}", byte);
        }
        if (module.name == "main") {
            snapshot_.build_ids.insert(snapshot_.build_ids.begin(), std::move(id));
        } else {
            snapshot_.build_ids.push_back(std::move(id));
        }
    }
    auto process = image.CreateProcess(0x51);
    if (!process) {
        return Fatal{FatalKind::EmulatorError, "Cannot create guest process", process.error()};
    }
    auto run = std::make_unique<Run>(std::move(image), std::move(*process), std::move(services), surface_);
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
        run_->graphics.Join();
        presented_frames_ += run_->graphics.PresentedFrames();
        const auto elapsed = Clock::now() - run_->started;
        snapshot_.played_ms +=
            static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
        if (!run_->graphics.FrameError().empty()) {
            failure_ = Fatal{FatalKind::EmulatorError, "Framebuffer presentation failed",
                             run_->graphics.FrameError()};
        } else if (require_window_ && run_->graphics.Closed()) {
            failure_ = Fatal{FatalKind::EmulatorError, "Presentation window closed before guest exit", {}};
        } else if (auto error = run_->guest.HostError(); !error.empty()) {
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
