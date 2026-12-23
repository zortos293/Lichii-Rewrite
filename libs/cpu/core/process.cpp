#include "cpu/core/process.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include "base/assert.hpp"
#include "cpu/snx/bridge.h"

namespace lichii::cpu {
namespace {

constexpr u64 kPageSize = 0x1000;
// The dispatch table has eight bytes for each instruction between the first and the last module.
constexpr u64 kMaxModuleSpan = u64{1} << 30;

struct FreeCode {
    void operator()(LxSnxCode* code) const { lx_snx_code_free(code); }
};
struct FreeThread {
    void operator()(LxSnxThread* thread) const { lx_snx_thread_free(thread); }
};

std::expected<void, std::string> Check(const CodeImage& image, const Arena& arena) {
    const u64 limit = u64{1} << arena.address_bits;
    if (image.address % kPageSize != 0 || image.size == 0 || image.size % 4 != 0)
        return std::unexpected(
            std::format("code at {:#x} with size {:#x} is not aligned", image.address, image.size));
    if (image.address >= limit || image.size > limit - image.address)
        return std::unexpected(std::format("code at {:#x} is outside the address space", image.address));
    for (const u64 entry : image.entries)
        if (entry < image.address || entry - image.address >= image.size || entry % 4 != 0)
            return std::unexpected(
                std::format("entry {:#x} is not in the code at {:#x}", entry, image.address));
    return {};
}

std::vector<u64> Offsets(const CodeImage& image) {
    std::vector<u64> offsets(image.entries.begin(), image.entries.end());
    for (u64& offset : offsets)
        offset -= image.address;
    std::ranges::sort(offsets);
    const auto repeated = std::ranges::unique(offsets);
    offsets.erase(repeated.begin(), repeated.end());
    return offsets;
}

LxSnxImage ToBridge(const CodeImage& image, const std::vector<u64>& offsets) {
    return {.address = image.address,
            .size = image.size,
            .entries = offsets.data(),
            .entry_count = offsets.size()};
}

struct Code {
    std::string cache_path;
    std::vector<std::vector<u64>> module_offsets;
    std::map<u64, std::vector<u64>> mapped; // offsets of the images that Map added
    std::mutex mutex;                       // for mapped and lx_snx_invalidate
    std::atomic<u64> misses;
    std::unique_ptr<LxSnxCode, FreeCode> handle; // last: it uses the others until it is gone

    void Invalidate(u64 address, u64 size) {
        const std::scoped_lock lock(mutex);
        lx_snx_invalidate(handle.get(), address, size);
    }
};

thread_local bool g_in_run = false;

class RecompiledThread final : public Thread {
public:
    RecompiledThread(std::shared_ptr<Code> code, Host& host)
        : code_(std::move(code)), host_(host),
          handle_(lx_snx_thread_new(code_->handle.get(), &kCallbacks, this)) {
        LICHII_ASSERT(handle_ != nullptr);
    }

    void Run(Registers& registers) override {
        LICHII_ASSERT(!g_in_run);
        g_in_run = true;
        Store(registers);
        lx_snx_run(handle_.get());
        registers = Load();
        g_in_run = false;
    }

    void RequestPoll() noexcept override { lx_snx_request_poll(handle_.get()); }

private:
    static RecompiledThread& From(void* context) { return *static_cast<RecompiledThread*>(context); }

    static LxSnxNext ToBridge(Next next) { return next == Next::Exit ? LX_SNX_EXIT : LX_SNX_RESUME; }

    static Exception::Kind ToKind(LxSnxException kind) {
        switch (kind) {
        case LX_SNX_UNDEFINED:
            return Exception::Kind::UndefinedInstruction;
        case LX_SNX_BREAKPOINT:
            return Exception::Kind::Breakpoint;
        case LX_SNX_NO_CODE:
            break;
        }
        return Exception::Kind::InstructionAbort;
    }

    static const LxSnxCallbacks kCallbacks;

    Registers Load() const {
        Registers registers;
        std::memcpy(&registers, lx_snx_registers(handle_.get()), sizeof registers);
        return registers;
    }

    void Store(const Registers& registers) {
        std::memcpy(lx_snx_registers(handle_.get()), &registers, sizeof registers);
    }

    template <typename Callback, typename... Args>
    LxSnxNext Call(Callback callback, Args... args) {
        Registers registers = Load();
        const Next next = (host_.*callback)(registers, args...);
        Store(registers);
        return ToBridge(next);
    }

    std::shared_ptr<Code> code_;
    Host& host_;
    std::unique_ptr<LxSnxThread, FreeThread> handle_;
};

constexpr LxSnxCallbacks RecompiledThread::kCallbacks{
    .svc = [](void* context, u32 number) { return From(context).Call(&Host::Svc, number); },
    .poll = [](void* context) { return From(context).Call(&Host::Poll); },
    .raise =
        [](void* context, LxSnxException kind, u64 address, u32 detail) {
            const Exception exception{
                .kind = ToKind(kind), .access = Access::Execute, .detail = detail, .address = address};
            return From(context).Call(&Host::Raise, exception);
        },
    .ticks = [](void* context) { return From(context).host_.Ticks(); },
    .miss = [](void* context) { From(context).code_->misses.fetch_add(1, std::memory_order_relaxed); },
    .code_changed = [](void* context, u64 address,
                       u64 size) { From(context).code_->Invalidate(address, size); },
};

class ProcessImpl final : public RecompiledProcess {
public:
    ProcessImpl(std::shared_ptr<Code> code, const Arena& arena) : code_(std::move(code)), arena_(arena) {}

    std::expected<void, std::string> Map(const CodeImage& image) override {
        if (auto valid = Check(image, arena_); !valid)
            return valid;
        const std::scoped_lock lock(code_->mutex);
        const auto [entry, added] = code_->mapped.try_emplace(image.address, Offsets(image));
        const LxSnxImage bridged = ToBridge(image, entry->second);
        if (added && lx_snx_map(code_->handle.get(), &bridged) == 0)
            return {};
        if (added)
            code_->mapped.erase(entry);
        return std::unexpected(
            std::format("code at {:#x} overlaps other code, or is one image too many", image.address));
    }

    void Unmap(u64 address) override {
        const std::scoped_lock lock(code_->mutex);
        const auto entry = code_->mapped.find(address);
        LICHII_ASSERT(entry != code_->mapped.end());
        lx_snx_unmap(code_->handle.get(), address);
        code_->mapped.erase(entry);
    }

    void Invalidate(u64 address, u64 size) override { code_->Invalidate(address, size); }

    std::unique_ptr<Thread> NewThread(Host& host) override {
        return std::make_unique<RecompiledThread>(code_, host);
    }

    Stats GetStats() const override {
        const LxSnxStats stats = lx_snx_stats(code_->handle.get());
        return {.misses = code_->misses.load(std::memory_order_relaxed),
                .functions = stats.functions,
                .cached = stats.cached,
                .code_bytes = stats.code_bytes};
    }

    std::expected<void, std::string> CompileAhead() override {
        std::string error(256, '\0');
        const std::scoped_lock lock(code_->mutex);
        if (lx_snx_compile_ahead(code_->handle.get(), error.data(), error.size()) == 0)
            return {};
        return std::unexpected(std::string(error.c_str()));
    }

private:
    std::shared_ptr<Code> code_;
    Arena arena_;
};

} // namespace

std::expected<std::unique_ptr<RecompiledProcess>, std::string>
RecompiledProcess::Create(const ProcessConfig& config) {
    const Arena& arena = config.arena;
    if (config.isa != Isa::A64)
        return std::unexpected("32-bit processes are not supported");
    if (arena.base == nullptr || arena.address_bits < Arena::kMinAddressBits ||
        arena.address_bits > Arena::kMaxAddressBits)
        return std::unexpected(
            std::format("an address space of {} bits is not supported", arena.address_bits));

    std::vector<CodeImage> modules(config.modules.begin(), config.modules.end());
    std::ranges::sort(modules, {}, &CodeImage::address);
    for (std::size_t i = 0; i < modules.size(); ++i) {
        if (auto valid = Check(modules[i], arena); !valid)
            return std::unexpected(valid.error());
        if (i != 0 && modules[i].address - modules[i - 1].address < modules[i - 1].size)
            return std::unexpected(std::format("modules overlap at {:#x}", modules[i].address));
        if (modules[i].address + modules[i].size - modules[0].address > kMaxModuleSpan)
            return std::unexpected(
                std::format("the module at {:#x} is too far from the first", modules[i].address));
    }

    auto code = std::make_shared<Code>();
    if (!config.cache_directory.empty()) {
        const std::u8string path = (config.cache_directory / "jit.cache").u8string();
        code->cache_path.assign(path.begin(), path.end());
    }
    std::vector<LxSnxImage> images;
    code->module_offsets.reserve(modules.size());
    for (const CodeImage& module : modules)
        images.push_back(ToBridge(module, code->module_offsets.emplace_back(Offsets(module))));

    const LxSnxConfig bridged{
        .abi = LX_SNX_ABI,
        .memory = reinterpret_cast<std::uint8_t*>(arena.base),
        .address_mask = (u64{1} << arena.address_bits) - 1,
        .ounce = config.model == Model::CortexA78C,
        .images = images.data(),
        .image_count = images.size(),
        .cache_path = code->cache_path.empty() ? nullptr : code->cache_path.c_str(),
    };
    std::string error(256, '\0');
    code->handle.reset(lx_snx_code_new(&bridged, error.data(), error.size()));
    if (code->handle == nullptr)
        return std::unexpected(std::string(error.c_str()));
    return std::make_unique<ProcessImpl>(std::move(code), arena);
}

std::expected<std::unique_ptr<Process>, std::string> Process::Create(const ProcessConfig& config) {
    return RecompiledProcess::Create(config);
}

} // namespace lichii::cpu
