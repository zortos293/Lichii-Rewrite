#include "session/core/gpu/graphics.hpp"

#include <bit>
#include <format>
#include <limits>
#include <stdexcept>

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

class Owner final : public nvn::Memory::Mapping, public nvn::Mappings {
public:
    Owner(Arena& arena, unsigned bits, u64 base, std::unique_ptr<memory::Tracker> tracker)
        : arena_(arena), limit_(u64{1} << bits) {
        auto device = vk::Device::OpenHeadless();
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
        driver_.emplace(base, 8, nvn::Memory{0, {}, this}, *renderer_, *this);
        if (driver_->Bootstrap() != base + Graphics::Redirect().entry_offset) {
            throw std::runtime_error{"invalid NVN bootstrap"};
        }
    }

    ~Owner() override { renderer_->LandWrites({}); }

    void Call(cpu::Registers& regs) {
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
        if (*fn != nvn::Function::QueueFinish && *fn != nvn::Function::SyncWait) {
            Drain();
        }
        pins_.emplace(arena_);
        const auto result = driver_->Invoke(*fn, frame);
        pins_.reset();
        Check();
        if (!result) {
            throw std::runtime_error{std::format("{}: NVN error {}", name, int(result.error()))};
        }
        if (*fn == nvn::Function::QueueFenceSync) {
            Pump();
        } else {
            Drain();
        }
        if (*result && !driver_->Resume(**result, frame, false)) {
            throw std::runtime_error{std::format("{}: unresolved submission", name)};
        }
        if (uploads_.failed || uploads_.active || !renderer_->WillWrite({0, limit_})) {
            throw std::runtime_error{std::format("{}: cannot return memory to CPU", name)};
        }
        next_upload_ = arena_.Regions().kernel.End();
        regs.x[0] = frame.core[0];
    }

private:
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
        const auto info = arena_.Query(range.address);
        if ((info.type != MemoryType::CodeData &&
             !(info.type == MemoryType::Normal &&
               arena_.Regions().heap.Contains({range.address, range.size}))) ||
            info.attribute || range.size > info.size - (range.address - info.address) ||
            range.size > std::numeric_limits<u64>::max() - next_va_) {
            return {};
        }
        auto lease = std::make_shared<Lease>(arena_, *renderer_, range);
        Map(pool.id, *lease);
        const auto address = next_va_;
        next_va_ += range.size;
        return nvn::Pinned<u64>{address, std::move(lease)};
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
    u64 next_va_{1ULL << 32};
    u64 upload_id_{std::numeric_limits<u64>::max()};
    u64 next_upload_{arena_.Regions().kernel.End()};
    Uploads uploads_;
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
                   os::service::ServiceRegistry& services)
    : base_(image.thunk_base), bits_(image.title.address_bits), process_(std::move(process)) {
    if (base_) {
        auto& arena = dynamic_cast<Arena&>(process_->Memory());
        tracker_ = memory::Tracker::Create({arena.CpuBase(), bits_}, arena.HostPage());
        if (!tracker_) {
            throw std::runtime_error{"cannot register GPU memory tracker"};
        }
        display_ = os::service::vi::Register(services);
    }
}

Graphics::~Graphics() {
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
            [this](cpu::Registers& regs) -> std::expected<void, std::string> {
                if (!owner_.joinable()) {
                    owner_ = std::thread{[this] { Serve(); }};
                }
                request_ = &regs;
                ready_.release();
                done_.acquire();
                if (!failure_.empty()) {
                    return std::unexpected(failure_);
                }
                return {};
            }};
}

void Graphics::Serve() {
    std::optional<Owner> owner;
    for (;;) {
        ready_.acquire();
        if (!request_) {
            return;
        }
        if (failure_.empty()) {
            try {
                if (!owner) {
                    owner.emplace(dynamic_cast<Arena&>(process_->Memory()), bits_, base_,
                                  std::move(tracker_));
                }
                owner->Call(*request_);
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
