#pragma once

#include <array>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "cpu/cpu.hpp"
#include "os/fs/container/nup.hpp"
#include "os/kernel/memory/memory.hpp"

namespace lichii::os::loader {

using Bytes = std::span<const u8>;
using BuildId = std::array<u8, 32>;

enum class Error {
    InvalidLayout,
    Unsupported,
    ProtectedOrOpaque,
    TooLarge,
    Compression,
    Integrity,
    Patch,
    AddressSpace,
    Mapping,
};

template <class T>
using Result = std::expected<T, Error>;

struct Title {
    ProcessInfo process{};
    BuildId main_build_id{};
    unsigned address_bits = 39;
    u32 stack_size = 1 << 20;
    u32 system_resource = 0;
    u8 priority = 44;
    u8 core = 0;
};

struct Homebrew {
    Title title;
    Bytes icon, nacp, romfs;
};

struct Module {
    std::string name;
    BuildId build_id;
    Bytes executable;
    std::vector<u64> entries;
};

struct Loaded {
    Title title;
    std::unique_ptr<memory::Arena> arena;
    std::vector<Module> modules;
    std::vector<cpu::CodeImage> images;
    cpu::Registers registers{};
    u64 thunk_base{};

    cpu::ProcessConfig Config() const;
    std::expected<Ref<Process>, std::string> CreateProcess(u64 process_id,
                                                           const std::filesystem::path& cache_directory = {});
};

struct NroRedirect {
    std::string_view symbol;
    std::span<const u32> code;
    u64 entry_offset;
};

struct Options {
    memory::Options memory{};
    std::function<bool(const Title&, std::string_view, const BuildId&, std::span<u8>)> patch{};
    std::optional<NroRedirect> redirect{};
};

Result<Homebrew> InspectNro(Bytes nro);
Result<Title> InspectNso(Bytes nso, Bytes npdm);
Result<Loaded> LoadNro(Bytes nro, const Options& options = {});
Result<Loaded> LoadNso(Bytes nso, Bytes npdm, const Options& options = {});
Result<Loaded> LoadExeFs(std::span<const fs::container::File> files, const Options& options = {});
Result<Loaded> LoadNup(const fs::container::Nup& nup, std::size_t package, const Options& options = {});

} // namespace lichii::os::loader
