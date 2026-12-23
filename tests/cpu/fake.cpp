#include "cpu/testing/fake.hpp"

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

#include "base/assert.hpp"
#include "base/types.hpp"

namespace lichii::test {
namespace {

using cpu::Exception;
using cpu::Next;
using cpu::Registers;

struct Space {
    cpu::Model model;
    cpu::Arena arena;
    std::mutex mutex;
    std::map<u64, u64> images; // address to size

    template <typename T>
    std::atomic_ref<T> At(u64 address) const {
        const u64 mask = (u64{1} << arena.address_bits) - 1;
        return std::atomic_ref<T>(*reinterpret_cast<T*>(arena.base + (address & mask)));
    }

    std::optional<u32> Fetch(u64 pc) {
        const std::scoped_lock lock(mutex);
        const auto next = images.upper_bound(pc);
        if (next == images.begin() || pc % 4 != 0)
            return std::nullopt;
        const auto& [address, size] = *std::prev(next);
        if (pc - address >= size)
            return std::nullopt;
        return At<u32>(pc).load();
    }
};

constexpr i64 SignExtend(u32 value, unsigned bits) {
    return static_cast<i64>(static_cast<u64>(value) << (64 - bits)) >> (64 - bits);
}

class FakeThread final : public cpu::Thread {
public:
    FakeThread(std::shared_ptr<Space> space, cpu::Host& host) : space_(std::move(space)), host_(host) {}

    void Run(Registers& registers) override {
        while (Step(registers) == Next::Resume) {
        }
    }
    void RequestPoll() noexcept override { poll_ = true; }

private:
    u64 Get(const Registers& r, unsigned index) const { return index == 31 ? 0 : r.x[index]; }
    void Set(Registers& r, unsigned index, u64 value) const {
        if (index != 31)
            r.x[index] = value;
    }
    static u64& WithSp(Registers& r, unsigned index) { return index == 31 ? r.sp : r.x[index]; }

    Next Poll(Registers& r) {
        if (!poll_.exchange(false))
            return Next::Resume;
        monitor_.reset();
        return host_.Poll(r);
    }

    Next Raise(Registers& r, Exception::Kind kind, u32 detail) {
        monitor_.reset();
        return host_.Raise(r,
                           {.kind = kind, .access = cpu::Access::Execute, .detail = detail, .address = r.pc});
    }

    Next Step(Registers& r) {
        const std::optional<u32> fetched = space_->Fetch(r.pc);
        if (!fetched)
            return Raise(r, Exception::Kind::InstructionAbort, 0);
        const u32 word = *fetched;
        const unsigned d = word & 31, n = word >> 5 & 31;
        const u64 immediate = word >> 10 & 0xFFF;
        const u64 pc = r.pc;
        r.pc += 4;

        if (word >> 23 == 0xD2800000 >> 23) {
            Set(r, d, word >> 5 & 0xFFFF);
        } else if (word >> 22 == 0x91000000 >> 22) {
            WithSp(r, d) = WithSp(r, n) + immediate;
        } else if (word >> 22 == 0xD1000000 >> 22) {
            WithSp(r, d) = WithSp(r, n) - immediate;
        } else if (word >> 22 == 0xF9400000 >> 22) {
            Set(r, d, space_->At<u64>(WithSp(r, n) + immediate * 8).load());
        } else if (word >> 22 == 0xF9000000 >> 22) {
            space_->At<u64>(WithSp(r, n) + immediate * 8).store(Get(r, d));
        } else if (word >> 10 == 0xC85F7C00 >> 10) {
            monitor_ = {WithSp(r, n), space_->At<u64>(WithSp(r, n)).load()};
            Set(r, d, monitor_->second);
        } else if ((word & 0xFFE0FC00) == 0xC8007C00) {
            auto armed = std::exchange(monitor_, std::nullopt);
            const bool stored =
                armed && armed->first == WithSp(r, n) &&
                space_->At<u64>(armed->first).compare_exchange_strong(armed->second, Get(r, d));
            Set(r, word >> 16 & 31, stored ? 0 : 1);
        } else if (word >> 26 == 0x14000000 >> 26 || word >> 26 == 0x94000000 >> 26) {
            if (word >> 31 != 0)
                r.x[30] = r.pc;
            return Jump(r, pc, pc + static_cast<u64>(SignExtend(word & 0x3FFFFFF, 26) * 4));
        } else if ((word & 0xFF00001F) == 0x54000000) {
            if (r.zero != 0)
                return Jump(r, pc, pc + static_cast<u64>(SignExtend(word >> 5 & 0x7FFFF, 19) * 4));
        } else if (word >> 24 == 0xB5) {
            if (Get(r, d) != 0)
                return Jump(r, pc, pc + static_cast<u64>(SignExtend(word >> 5 & 0x7FFFF, 19) * 4));
        } else if ((word & 0xFFFFFC1F) == 0xD61F0000 || (word & 0xFFFFFC1F) == 0xD65F0000) {
            return Jump(r, pc, Get(r, n));
        } else if ((word & 0xFFE0001F) == 0xD4000001) {
            monitor_.reset();
            const Next next = host_.Svc(r, word >> 5 & 0xFFFF);
            return next == Next::Resume ? Poll(r) : next;
        } else if ((word & 0xFFFFFFE0) == 0xD53BE040) {
            Set(r, d, host_.Ticks());
        } else if ((word & 0xFFFFFFE0) == 0xD53BE000) {
            Set(r, d, cpu::TickFrequency(space_->model));
        } else if ((word & 0xFFFFFFE0) == 0xD53BD060) {
            Set(r, d, r.tpidrro);
        } else if ((word & 0xFFFFFFE0) != 0xD50B7520) {
            r.pc = pc;
            if ((word & 0xFFE0001F) == 0xD4200000)
                return Raise(r, Exception::Kind::Breakpoint, word >> 5 & 0xFFFF);
            return Raise(r, Exception::Kind::UndefinedInstruction, word);
        }
        return Next::Resume;
    }

    Next Jump(Registers& r, u64 from, u64 to) {
        r.pc = to;
        return to <= from ? Poll(r) : Next::Resume;
    }

    std::shared_ptr<Space> space_;
    cpu::Host& host_;
    std::atomic<bool> poll_ = false;
    std::optional<std::pair<u64, u64>> monitor_; // address and value
};

class FakeProcess final : public cpu::Process {
public:
    explicit FakeProcess(const cpu::ProcessConfig& config) : space_(std::make_shared<Space>()) {
        space_->model = config.model;
        space_->arena = config.arena;
        for (const cpu::CodeImage& image : config.modules)
            space_->images.emplace(image.address, image.size);
    }

    std::expected<void, std::string> Map(const cpu::CodeImage& image) override {
        const std::scoped_lock lock(space_->mutex);
        for (const auto& [address, size] : space_->images)
            if (image.address < address + size && address < image.address + image.size)
                return std::unexpected("overlap");
        space_->images.emplace(image.address, image.size);
        return {};
    }
    void Unmap(u64 address) override {
        const std::scoped_lock lock(space_->mutex);
        LICHII_ASSERT(space_->images.erase(address) == 1);
    }
    void Invalidate(u64, u64) override {}
    std::unique_ptr<cpu::Thread> NewThread(cpu::Host& host) override {
        return std::make_unique<FakeThread>(space_, host);
    }
    cpu::Stats GetStats() const override { return {}; }

private:
    std::shared_ptr<Space> space_;
};

} // namespace

std::unique_ptr<cpu::Process> CreateFakeProcess(const cpu::ProcessConfig& config) {
    return std::make_unique<FakeProcess>(config);
}

} // namespace lichii::test
