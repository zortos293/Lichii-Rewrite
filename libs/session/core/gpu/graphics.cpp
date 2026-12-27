#include "session/core/gpu/graphics.hpp"

#include <bit>
#include <format>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include "base/log.hpp"
#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/guest/guest.hpp"
#include "gpu/vk/renderer/renderer.hpp"

namespace lichii::session {
namespace {

using namespace gpu;
using os::MemoryPermission;
using os::MemoryType;
using os::memory::Arena;
using os::memory::Pins;

std::runtime_error Failure(vk::Error error) {
    return std::runtime_error{std::format("{}: Vulkan error {}", error.operation, int(error.result))};
}

struct Uploads {
    u64 active{};
    bool failed{};
};

struct Lease {
    Lease(Arena& arena, vk::VulkanRenderer& renderer, GuestRange range)
        : memory(arena), backend(renderer), storage(range), pins(std::in_place, arena) {}

    ~Lease() {
        if (mapped) {
            backend.Unmap(storage);
        }
        if (staging) {
            pins.reset();
            if (!memory.Unmap(storage.address, storage.size).Ok()) {
                staging->failed = true;
            }
            --staging->active;
        }
    }

    Arena& memory;
    vk::VulkanRenderer& backend;
    GuestRange storage;
    std::optional<Pins> pins;
    bool mapped{};
    Uploads* staging{};
};

class Owner final : public nvn::Memory::Mapping, public nvn::Mappings, public nvn::WindowSystem {
public:
    Owner(Arena& arena, unsigned bits, u64 base, std::unique_ptr<memory::Tracker> tracker,
          os::service::vi::Display& display, host::Window* window, u64& presented_frames)
        : arena_(arena), limit_(u64{1} << bits), display_(display), window_(window),
          presented_frames_(presented_frames) {
        auto device = window ? vk::Device::Open(window->Native()) : vk::Device::OpenHeadless();
        if (!device) {
            throw Failure(device.error());
        }
        auto renderer =
            vk::VulkanRenderer::Create(std::move(*device), std::move(tracker),
                                       [this](GuestRange range) { return Writable(*mapping_, range); });
        if (!renderer) {
            throw Failure(renderer.error());
        }
        renderer_ = std::move(*renderer);
        driver_.emplace(base, 8, nvn::Memory{0, {}, this}, *renderer_, *this, window ? this : nullptr);
        if (driver_->Bootstrap() != base + Graphics::Redirect().entry_offset) {
            throw std::runtime_error{"invalid NVN bootstrap"};
        }
    }

    ~Owner() override { renderer_->LandWrites({}); }

    bool PresentFramebuffer(const os::service::vi::Framebuffer& frame) {
        const auto& state = window_->State();
        renderer_->Resize({state.width, state.height});
        renderer_->PresentFramebuffer(frame.bytes, {frame.stride, frame.rows}, frame.block_height_log2,
                                      {0, 0, frame.width, frame.height});
        Check();
        return renderer_->LastPresent() == vk::Presentation::Presented;
    }

    std::shared_ptr<os::svc::ThunkWait> Call(cpu::Registers& regs) {
        const bool returning = regs.pc == driver_->CallbackReturn() + sizeof(u32);
        if (returning) {
            const auto saved = callbacks_.extract(regs.tpidrro);
            if (!saved || saved.mapped().sp != regs.sp) {
                throw std::runtime_error{"invalid NVN callback return"};
            }
            regs = saved.mapped();
        }
        const auto fn = driver_->Trap(regs.pc, nvn::Guest::kSvc);
        if (!fn) {
            throw std::runtime_error{"invalid NVN thunk"};
        }
        const auto name = nvn::kNames[static_cast<u16>(*fn)];
        nvn::Frame<u64> frame{};
        for (std::size_t i = 0; i < frame.core.size(); ++i) {
            frame.core[i] = regs.x[i];
            frame.fp[i] = std::bit_cast<f32>(static_cast<u32>(regs.v[i].low));
        }
        pins_.emplace(arena_);
        if (*fn != nvn::Function::QueueFinish && *fn != nvn::Function::SyncWait) {
            Drain();
        }
        const auto start = os::Clock::now();
        const auto result = returning ? driver_->ResumeRecording(*fn, frame) : driver_->Invoke(*fn, frame);
        Check();
        if (!result) {
            throw std::runtime_error{std::format("{}: NVN error {}", name, int(result.error()))};
        }
        if (*fn == nvn::Function::QueueFenceSync) {
            Pump();
        } else {
            Drain();
        }
        pins_.reset();
        if (uploads_.failed || uploads_.active || !renderer_->WillWrite({0, limit_})) {
            throw std::runtime_error{std::format("{}: cannot return memory to CPU", name)};
        }
        next_upload_ = arena_.Regions().kernel.End();
        std::erase_if(pending_, [&](const Pending& pending) {
            const auto wake = pending.wake.lock();
            if (!wake) {
                return true;
            }
            nvn::Frame<u64> saved{{pending.x0}};
            if (!driver_->Resume(pending.wait, saved, false)) {
                return false;
            }
            wake->Complete(saved.core[0]);
            return true;
        });
        if (const auto callback = driver_->TakeCallback()) {
            if (!callbacks_.emplace(regs.tpidrro, regs).second) {
                throw std::runtime_error{"nested NVN memory callback"};
            }
            regs.x[0] = callback->buffer;
            regs.x[1] = static_cast<u64>(callback->event);
            regs.x[2] = callback->minimum;
            regs.x[3] = callback->data;
            regs.x[30] = driver_->CallbackReturn();
            regs.pc = callback->callback;
            return {};
        }
        if (*result && !driver_->Resume(**result, frame, false)) {
            const auto wait = **result;
            auto deadline = os::kNoDeadline;
            if (wait.timeout_ns && *wait.timeout_ns <= std::numeric_limits<i64>::max()) {
                const std::chrono::nanoseconds duration{*wait.timeout_ns};
                if (duration < deadline - start) {
                    deadline = start + duration;
                }
            }
            auto wake = std::make_shared<os::svc::ThunkWait>(deadline, nvn::Wait::kTimeoutExpired);
            pending_.push_back({wait, frame.core[0], wake});
            return wake;
        }
        regs.x[0] = frame.core[0];
        regs.v[0].low = (regs.v[0].low & 0xffffffff00000000ULL) | std::bit_cast<u32>(frame.fp[0]);
        return {};
    }

private:
    std::optional<i32> ResolveWindow(nvn::Memory memory, u64 native) const override {
        struct LibnxWindow {
            u32 magic, padding;
            u8 created, initialized;
            u16 reserved;
            i32 binder;
        };
        static_assert(offsetof(LibnxWindow, binder) == 12);
        const auto object = memory.Read<LibnxWindow>(native);
        if (native % 8 || !object || object->magic != 0x6e69574e || object->created != 1 ||
            object->initialized != 1 || !display_.FindWindow(object->binder)) {
            return {};
        }
        return object->binder;
    }

    bool Present(i32 binder, const PresentCall& call) override {
        if (!display_.FindWindow(binder)) {
            return false;
        }
        const auto& state = window_->State();
        renderer_->Resize({state.width, state.height});
        renderer_->Present(call);
        Check();
        if (renderer_->LastPresent() != vk::Presentation::Presented || !display_.Presented(binder)) {
            return false;
        }
        ++presented_frames_;
        return true;
    }

    void Check() {
        if (renderer_->Failure()) {
            throw Failure(*renderer_->Failure());
        }
        if (driver_->Storage().Failed()) {
            throw std::runtime_error{"NVN mapping failed"};
        }
    }

    void Pump() {
        if (!driver_->Pump()) {
            throw std::runtime_error{"NVN replay failed"};
        }
        Check();
    }

    void Drain() {
        for (;;) {
            Pump();
            auto completed = renderer_->NextCompletion();
            if (!completed) {
                throw Failure(completed.error());
            }
            if (!*completed) {
                return;
            }
            if (!driver_->Complete(**completed)) {
                throw std::runtime_error{"NVN retirement failed"};
            }
        }
    }

    static std::span<std::byte> Writable(Pins& pins, GuestRange range) {
        auto* bytes = pins.Access(range.address, range.size, MemoryPermission::ReadWrite);
        return bytes ? std::as_writable_bytes(std::span{bytes, range.size}) : std::span<std::byte>{};
    }

    std::span<std::byte> Pin(GuestRange range, bool writable) override {
        if (range.address < arena_.Regions().kernel.End() && range.address + range.size > next_upload_) {
            return {};
        }
        if (writable) {
            return renderer_->WillWrite(range) ? Writable(*pins_, range) : std::span<std::byte>{};
        }
        renderer_->WillRead(range);
        Check();
        auto* bytes = pins_->Access(range.address, range.size, MemoryPermission::Read);
        return bytes ? std::as_writable_bytes(std::span{bytes, range.size}) : std::span<std::byte>{};
    }

    void Map(PoolId id, Lease& lease) {
        mapping_ = &*lease.pins;
        renderer_->Map(id, lease.storage);
        mapping_ = nullptr;
        Check();
        lease.mapped = true;
    }

    std::optional<nvn::Pinned<u64>> MapPool(const nvn::Pool& pool) override {
        const auto range = pool.description.storage;
        const auto address = pool.GpuAddress(next_va_);
        if (!address) {
            return {};
        }
        if (pool.Virtual()) {
            next_va_ = *address + range.size;
            return nvn::Pinned<u64>{*address, {}};
        }
        const auto info = arena_.Query(range.address);
        if ((info.type != MemoryType::CodeData &&
             !(info.type == MemoryType::Normal &&
               arena_.Regions().heap.Contains({range.address, range.size}))) ||
            info.attribute || range.size > info.size - (range.address - info.address)) {
            return {};
        }
        auto lease = std::make_shared<Lease>(arena_, *renderer_, range);
        Map(pool.id, *lease);
        next_va_ = *address + range.size;
        return nvn::Pinned<u64>{*address, std::move(lease)};
    }

    std::optional<nvn::Pinned<nvn::UploadSpace>> ReserveUpload(u64 size) override {
        const auto page = arena_.HostPage();
        if (!size || size > arena_.Regions().kernel.size / 2) {
            return {};
        }
        const u64 length = (size + page - 1) & ~(page - 1);
        if (length > next_upload_ - arena_.Regions().kernel.address) {
            return {};
        }
        const GuestRange range{next_upload_ - length, length};
        auto lease = std::make_shared<Lease>(arena_, *renderer_, range);
        if (!arena_.Map(range.address, length, MemoryType::Normal, MemoryPermission::ReadWrite).Ok()) {
            return {};
        }
        lease->staging = &uploads_;
        ++uploads_.active;
        next_upload_ = range.address;
        const PoolId id{upload_id_--};
        Map(id, *lease);
        if (!renderer_->WillWrite(range)) {
            return {};
        }
        return nvn::Pinned<nvn::UploadSpace>{{id, 0, Writable(*lease->pins, {range.address, size})},
                                             std::move(lease)};
    }

    std::optional<BufferRange> Resolve(PoolId pool, u64 offset, u64 size) override {
        return renderer_->Resolve(pool, offset, size);
    }

    Arena& arena_;
    const u64 limit_;
    os::service::vi::Display& display_;
    host::Window* window_;
    u64& presented_frames_;
    u64 next_va_{1ULL << 32};
    u64 upload_id_{std::numeric_limits<u64>::max()};
    u64 next_upload_{arena_.Regions().kernel.End()};
    Uploads uploads_;
    struct Pending {
        nvn::Wait wait;
        u64 x0;
        std::weak_ptr<os::svc::ThunkWait> wake;
    };
    std::vector<Pending> pending_;
    std::unordered_map<u64, cpu::Registers> callbacks_;
    std::optional<Pins> pins_;
    Pins* mapping_{};
    std::unique_ptr<vk::VulkanRenderer> renderer_;
    std::optional<nvn::Guest> driver_;
};

} // namespace

os::loader::NroRedirect Graphics::Redirect() {
    constexpr auto index = static_cast<u16>(nvn::Function::BootstrapLoader);
    return {nvn::kNames[index], nvn::Guest::Code(), index * 2 * sizeof(u32)};
}

Graphics::Graphics(const os::loader::Loaded& image, os::Ref<os::Process> process,
                   os::service::ServiceRegistry& services, LxSurface surface)
    : base_(image.thunk_base), bits_(image.title.address_bits), process_(std::move(process)),
      surface_(surface) {
    if (base_) {
        auto& arena = dynamic_cast<Arena&>(process_->Memory());
        tracker_ = memory::Tracker::Create({arena.CpuBase(), bits_}, arena.HostPage());
        if (!tracker_) {
            throw std::runtime_error{"cannot register GPU memory tracker"};
        }
        display_ = os::service::vi::Register(services, surface_.kind != LX_SURFACE_NONE);
        if (surface_.kind != LX_SURFACE_NONE) {
            refresh_ = std::jthread{[this](std::stop_token stop) {
                using Clock = std::chrono::steady_clock;
                constexpr auto period = std::chrono::nanoseconds{1'000'000'000 / 60};
                auto next = Clock::now();
                while (!stop.stop_requested()) {
                    next += period;
                    std::this_thread::sleep_until(next);
                    display_->Vsync();
                    if (next + period < Clock::now()) {
                        next = Clock::now();
                    }
                }
            }};
            owner_ = std::thread{[this] { Serve(); }};
            done_.acquire();
            if (!failure_.empty()) {
                owner_.join();
                throw std::runtime_error{failure_};
            }
        }
    }
}

Graphics::~Graphics() {
    Join();
}

void Graphics::Join() {
    if (owner_.joinable()) {
        request_ = nullptr;
        ready_.release();
        owner_.join();
    }
}

os::svc::Thunks Graphics::Calls() {
    if (!base_) {
        return {};
    }
    return {base_, nvn::Guest::Code().size_bytes(), nvn::Guest::kSvc,
            [this](cpu::Registers& regs) -> os::svc::Thunks::Outcome {
                if (!owner_.joinable()) {
                    owner_ = std::thread{[this] { Serve(); }};
                }
                request_ = &regs;
                ready_.release();
                done_.acquire();
                request_ = nullptr;
                if (!failure_.empty()) {
                    return std::unexpected(failure_);
                }
                return std::exchange(deferred_, {});
            }};
}

void Graphics::Serve() {
    std::optional<Owner> owner;
    host::Window window{[&](host::WindowEvent event) {
        if (event == host::WindowEvent::SurfaceLost || event == host::WindowEvent::CloseRequested) {
            owner.reset();
            closed_ = true;
        }
    }};
    const bool windowed = surface_.kind != LX_SURFACE_NONE;
    if (windowed) {
        try {
            if (!window.SetSurface(surface_)) {
                failure_ = "NVN window unavailable";
            }
        } catch (const std::exception& error) {
            failure_ = error.what();
        }
        done_.release();
        if (!failure_.empty()) {
            return;
        }
    }
    const auto open = [&]() -> Owner& {
        if (!owner) {
            if (closed_) {
                throw std::runtime_error{"NVN window unavailable"};
            }
            owner.emplace(dynamic_cast<Arena&>(process_->Memory()), bits_, base_, std::move(tracker_),
                          *display_, windowed ? &window : nullptr, presented_frames_);
        }
        return *owner;
    };
    auto poll = std::chrono::steady_clock::now();
    for (;;) {
        if (windowed && !closed_) {
            if (std::chrono::steady_clock::now() >= poll) {
                window.Poll();
                poll = std::chrono::steady_clock::now() + std::chrono::milliseconds{8};
                if (!closed_ && failure_.empty()) {
                    if (auto frame = display_->Acquire()) {
                        bool presented = false;
                        try {
                            presented = open().PresentFramebuffer(*frame);
                        } catch (const std::exception& error) {
                            frame_error_ = error.what();
                            Log(LogLevel::Error, "VI", "{}", frame_error_);
                            owner.reset();
                            closed_ = true;
                        }
                        if (display_->Complete(*frame, presented)) {
                            ++presented_frames_;
                        }
                    }
                }
            }
            if (!ready_.try_acquire_until(poll)) {
                continue;
            }
        } else {
            ready_.acquire();
        }
        if (!request_) {
            owner.reset();
            return;
        }
        if (failure_.empty()) {
            try {
                deferred_ = open().Call(*request_);
            } catch (const std::exception& error) {
                failure_ = error.what();
                Log(LogLevel::Error, "NVN", "{}", failure_);
                owner.reset();
            }
        }
        done_.release();
    }
}

} // namespace lichii::session
