#include "cpu/core/process.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <utility>
#include <vector>

#include "base/assert.hpp"
#include "cpu/aot/builder.hpp"
#include "cpu/fault/fault.hpp"
#include "cpu/images/registry.hpp"
#include "cpu/snx/bridge.h"

namespace lichii::cpu {
namespace {

constexpr u64 kPageSize = LX_SNX_PAGE_SIZE;

struct FreeCode {
    void operator()(LxSnxCode* code) const { lx_snx_code_free(code); }
};
struct FreeThread {
    void operator()(LxSnxThread* thread) const { lx_snx_thread_free(thread); }
};
struct FreePage {
    void operator()(LxSnxPage* page) const { lx_snx_page_free(page); }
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

using Pages = std::map<u64, std::unique_ptr<LxSnxPage, FreePage>>;

struct Engine {
    std::unique_ptr<LxSnxCode, FreeCode> handle;
    Pages pages;
    u64 initial_bytes;
    std::atomic<bool> full{};

    static void Retire(void* context, u64 start, u64 end) {
        auto& pages = static_cast<Engine*>(context)->pages;
        for (auto it = pages.lower_bound(start - start % kPageSize); it != pages.end() && it->first < end;
             ++it) {
            const auto& [base, page] = *it;
            lx_snx_clear(page.get(), std::max(start, base) - base, std::min(end - base, kPageSize));
        }
    }
};

struct Mapping {
    std::vector<LxSnxModule*> modules;
    Pages retired_pages;

    ~Mapping() {
        for (auto* module : modules)
            lx_snx_module_free(module);
    }

    void Invalidate(u64 address, u64 size, Engine& engine) {
        for (auto* module : modules)
            lx_snx_module_invalidate(module, address, size, Engine::Retire, &engine);
    }

    void Detach(Pages& pages, u64 start, u64 end) {
        auto page = pages.lower_bound(start);
        while (page != pages.end() && page->first < end)
            retired_pages.insert(retired_pages.end(), pages.extract(page++));
    }
};

using Pins = std::vector<std::shared_ptr<Mapping>>;

struct Image {
    u64 size;
    std::vector<u64> offsets;
    std::shared_ptr<Mapping> dynamic;
    u64 changed{};

    LxSnxImage Bridge(u64 address) const {
        return {.address = address, .size = size, .entries = offsets.data(), .entry_count = offsets.size()};
    }
};

struct Code {
    Arena arena;
    LxSnxConfig config{};
    std::string cache_path;
    std::map<u64, Image> images;
    std::vector<LxSnxImage> startup;
    std::shared_mutex mutex;
    std::atomic<u64> misses{};
    u64 generation{};
    u64 jit_budget{};
    u64 functions{};
    u64 cached{};
    Mapping initial;
    std::shared_ptr<Engine> current;

    std::expected<void, std::string> StartEngine() {
        auto engine = std::make_shared<Engine>();
        std::array<char, 256> error{};
        if (current)
            lx_snx_drain(current->handle.get());
        engine->handle.reset(lx_snx_code_new(&config, error.data(), error.size()));
        if (!engine->handle)
            return std::unexpected(error.data());
        engine->initial_bytes = lx_snx_stats(engine->handle.get()).code_bytes;
        if (current) {
            for (const auto& [base, image] : images) {
                if (image.dynamic) {
                    const auto added = image.Bridge(base);
                    if (lx_snx_map(engine->handle.get(), &added) != 0)
                        return std::unexpected("cannot restore a mapped image");
                }
            }
            const auto stats = lx_snx_stats(current->handle.get());
            functions += stats.functions;
            cached += stats.cached;
            Engine::Retire(current.get(), 0, config.address_mask + 1);
        }
        current = std::move(engine);
        return {};
    }

    std::shared_ptr<Engine> Acquire() {
        const std::shared_lock lock(mutex);
        return current;
    }

    bool Publish(u64 expected, LxSnxModule* module) {
        if (!module)
            return false;
        u64 start, end;
        lx_snx_module_range(module, &start, &end);
        const std::scoped_lock lock(mutex);
        const auto first = images.find(start);
        if (expected > generation || first == images.end())
            return false;
        const auto& image = first->second;
        if (image.dynamic) {
            if (image.changed > expected || start + image.size != end)
                return false;
            image.dynamic->modules.push_back(module);
        } else {
            for (auto it = first; it != images.end() && it->first < end; ++it)
                if (!it->second.dynamic && it->second.changed > expected)
                    return false;
            initial.modules.push_back(module);
        }
        if (lx_snx_module_cached(module))
            ++cached;
        return true;
    }

    const Image* Find(u64 pc) const {
        const auto after = images.upper_bound(pc);
        if (after == images.begin())
            return nullptr;
        const auto& [base, image] = *std::prev(after);
        return pc - base < image.size ? &image : nullptr;
    }

    LxSnxLookup Resolve(Engine& engine, Pins& pins, LxSnxThread* thread, u64 pc) {
        if (pc % 4)
            return LX_SNX_UNMAPPED;
        const u64 base = pc - pc % kPageSize;
        for (;;) {
            std::shared_lock lock(mutex);
            if (&engine != current.get() ||
                std::ranges::any_of(pins, [](const auto& pin) { return !pin->retired_pages.empty(); }))
                return LX_SNX_RESTART;
            const auto* image = Find(pc);
            if (!image)
                return LX_SNX_UNMAPPED;
            const auto page = engine.pages.find(base);
            if (page == engine.pages.end() || engine.full.load(std::memory_order_relaxed)) {
                lock.unlock();
                const std::unique_lock writer(mutex);
                if (&engine != current.get())
                    return LX_SNX_RESTART;
                if (engine.full.exchange(false, std::memory_order_relaxed) && StartEngine())
                    return LX_SNX_RESTART;
                if (!engine.pages.contains(base)) {
                    auto& added = engine.pages[base];
                    added.reset(lx_snx_page_new());
                    LICHII_ASSERT(added != nullptr);
                }
                continue;
            }
            if (image->dynamic && !std::ranges::contains(pins, image->dynamic))
                pins.push_back(image->dynamic);
            const auto& modules = image->dynamic ? image->dynamic->modules : initial.modules;
            const auto result =
                lx_snx_resolve(thread, pc, page->second.get(), modules.data(), modules.size());
            if (result == LX_SNX_JIT) {
                misses.fetch_add(1, std::memory_order_relaxed);
                const auto bytes = lx_snx_stats(engine.handle.get()).code_bytes;
                if (bytes - engine.initial_bytes >= jit_budget)
                    engine.full.store(true, std::memory_order_relaxed);
            }
            return result;
        }
    }

    void Retire(u64 address, u64 size) {
        ++generation;
        for (auto& [base, image] : images) {
            if (base >= address + size)
                break;
            if (base + image.size <= address)
                continue;
            image.changed = generation;
            if (image.dynamic)
                image.dynamic->Invalidate(address, size, *current);
        }
        initial.Invalidate(address, size, *current);
        lx_snx_invalidate(current->handle.get(), address, size, Engine::Retire, current.get());
        Engine::Retire(current.get(), address, address + size);
    }

    void Invalidate(u64 address, u64 size) {
        if (!size || address > config.address_mask)
            return;
        const u64 aligned = address - address % 4;
        const u64 end = address + std::min(size, config.address_mask + 1 - address);
        const std::scoped_lock lock(mutex);
        Retire(aligned, end - aligned);
    }
};

thread_local bool g_in_run = false;

void Probe(void*) noexcept {}

class RecompiledThread final : public Thread {
public:
    RecompiledThread(std::shared_ptr<Code> code, Host& host)
        : code_(std::move(code)), host_(host), handle_(lx_snx_thread_new(&kCallbacks, this)) {
        LICHII_ASSERT(handle_ != nullptr);
    }

    void Run(Registers& registers) override {
        LICHII_ASSERT(!g_in_run);
        g_in_run = true;
        Store(registers);
        for (;;) {
            const auto result = fault::Run(code_->arena, Execute, this);
            LICHII_ASSERT(result);
            if (!*result)
                break;
            lx_snx_finish(handle_.get());
            const auto& exception = **result;
            Registers state = Load();
            if (exception.kind == Exception::Kind::InstructionAbort)
                state.pc = exception.address;
            const Next next = host_.Raise(state, exception);
            Store(state);
            if (exception.kind == Exception::Kind::DataAbort || next == Next::Exit)
                break;
        }
        pins_.clear();
        engine_.reset();
        registers = Load();
        g_in_run = false;
    }

    void RequestPoll() noexcept override { lx_snx_request_poll(handle_.get()); }

private:
    static RecompiledThread& From(void* context) { return *static_cast<RecompiledThread*>(context); }

    static void Execute(void* context) noexcept {
        auto& thread = From(context);
        do {
            const fault::HostScope host;
            thread.pins_.clear();
            thread.engine_ = thread.code_->Acquire();
        } while (!lx_snx_run(thread.handle_.get(), thread.engine_->handle.get()));
    }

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
        const fault::HostScope host;
        Registers registers = Load();
        const Next next = (host_.*callback)(registers, args...);
        Store(registers);
        return ToBridge(next);
    }

    std::shared_ptr<Code> code_;
    std::shared_ptr<Engine> engine_;
    Pins pins_;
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
    .ticks =
        [](void* context) {
            const fault::HostScope host;
            return From(context).host_.Ticks();
        },
    .resolve =
        [](void* context, u64 pc) {
            const fault::HostScope host;
            auto& thread = From(context);
            return thread.code_->Resolve(*thread.engine_, thread.pins_, thread.handle_.get(), pc);
        },
    .code_changed =
        [](void* context, u64 address, u64 size) {
            const fault::HostScope host;
            From(context).code_->Invalidate(address, size);
        },
};

class ProcessImpl final : public RecompiledProcess {
public:
    explicit ProcessImpl(std::shared_ptr<Code> code) : code_(std::move(code)) {}

    std::expected<void, std::string> Map(const CodeImage& image) override {
        if (auto valid = Check(image, code_->arena); !valid)
            return valid;
        const std::scoped_lock lock(code_->mutex);
        const auto next = code_->images.lower_bound(image.address);
        if (code_->Find(image.address) ||
            (next != code_->images.end() && next->first < image.address + image.size))
            return std::unexpected(std::format("code at {:#x} overlaps other code", image.address));
        const auto entry = code_->images.emplace_hint(
            next, image.address, Image{image.size, Offsets(image), std::make_shared<Mapping>()});
        const auto bridged = entry->second.Bridge(image.address);
        if (lx_snx_map(code_->current->handle.get(), &bridged) != 0) {
            code_->images.erase(entry);
            return std::unexpected(std::format("cannot add code at {:#x}", image.address));
        }
        entry->second.changed = ++code_->generation;
        return {};
    }

    void Unmap(u64 address) override {
        std::shared_ptr<Mapping> removed;
        const std::scoped_lock lock(code_->mutex);
        const auto entry = code_->images.find(address);
        LICHII_ASSERT(entry != code_->images.end() && entry->second.dynamic);
        code_->Retire(address, entry->second.size);
        lx_snx_unmap(code_->current->handle.get(), address);
        removed = std::move(entry->second.dynamic);
        removed->Detach(code_->current->pages, address, address + entry->second.size);
        code_->images.erase(entry);
    }

    void Invalidate(u64 address, u64 size) override { code_->Invalidate(address, size); }

    std::unique_ptr<Thread> NewThread(Host& host) override {
        return std::make_unique<RecompiledThread>(code_, host);
    }

    Stats GetStats() const override {
        const std::shared_lock lock(code_->mutex);
        const auto stats = lx_snx_stats(code_->current->handle.get());
        return {.misses = code_->misses.load(std::memory_order_relaxed),
                .functions = code_->functions + stats.functions,
                .cached = code_->cached + stats.cached,
                .code_bytes = stats.code_bytes};
    }

    u64 Generation() const override {
        const std::shared_lock lock(code_->mutex);
        return code_->generation;
    }

    bool Publish(u64 generation, LxSnxModule* module) override { return code_->Publish(generation, module); }

    void StartBuilder(const ProcessConfig& config) {
        builder_ = aot::Start(config, Generation(), [code = code_](u64 generation, LxSnxModule* module) {
            return code->Publish(generation, module);
        });
    }

    std::expected<void, std::string> CompileAhead() override {
        std::array<char, 256> error{};
        const std::scoped_lock lock(code_->mutex);
        if (!code_->initial.modules.empty())
            return std::unexpected("already compiled");
        std::vector<LxSnxModule*> modules;
        for (std::size_t i = 0; i < code_->startup.size(); ++i) {
            if (code_->startup[i].entry_count == 0)
                continue;
            auto* module = lx_snx_compile_ahead(code_->current->handle.get(), i, error.data(), error.size());
            if (!module) {
                for (auto* compiled : modules)
                    lx_snx_module_free(compiled);
                return std::unexpected(error.data());
            }
            modules.push_back(module);
        }
        if (modules.empty())
            return std::unexpected("no function entries");
        code_->initial.modules = std::move(modules);
        return {};
    }

private:
    std::shared_ptr<Code> code_;
    std::jthread builder_;
};

std::expected<std::unique_ptr<ProcessImpl>, std::string> CreateProcess(const ProcessConfig& config,
                                                                       u64 jit_budget) {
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
    }

    if (!fault::Run(arena, Probe, nullptr))
        return std::unexpected("cannot establish a guest fault boundary for the CPU arena");
    auto code = std::make_shared<Code>();
    code->arena = arena;
    if (!config.cache_directory.empty()) {
        const std::u8string path = (config.cache_directory / "jit.cache").u8string();
        code->cache_path.assign(path.begin(), path.end());
    }
    code->jit_budget = jit_budget;
    for (const CodeImage& module : modules) {
        const auto entry = code->images.emplace_hint(code->images.end(), module.address,
                                                     Image{module.size, Offsets(module), {}});
        code->startup.push_back(entry->second.Bridge(module.address));
    }
    code->config = {
        .abi = LX_SNX_ABI,
        .memory = reinterpret_cast<std::uint8_t*>(arena.base),
        .address_mask = (u64{1} << arena.address_bits) - 1,
        .ounce = config.model == Model::CortexA78C,
        .images = code->startup.data(),
        .image_count = code->startup.size(),
        .cache_path = code->cache_path.empty() ? nullptr : code->cache_path.c_str(),
    };
    if (auto started = code->StartEngine(); !started)
        return std::unexpected(started.error());
    return std::make_unique<ProcessImpl>(std::move(code));
}

} // namespace

std::expected<std::unique_ptr<RecompiledProcess>, std::string>
RecompiledProcess::Create(const ProcessConfig& config, u64 jit_budget) {
    return CreateProcess(config, jit_budget);
}

std::expected<std::unique_ptr<Process>, std::string> Process::Create(const ProcessConfig& config) {
    auto process = CreateProcess(config, RecompiledProcess::kJitBudget);
    if (!process)
        return std::unexpected(process.error());
    auto* core = process->get();
    core->StartBuilder(config);
    return images::Attach(
        std::move(*process), config, [core] { return core->Generation(); },
        [core](u64 generation, LxSnxModule* module) { return core->Publish(generation, module); });
}

} // namespace lichii::cpu
