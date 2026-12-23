#include "os/service/am/library.hpp"

#include "os/kernel/memory/memory.hpp"
#include "os/service/am/am.results.hpp"

namespace lichii::os::service::am {
namespace {

using namespace nn::am::service;
using result::am::kMemoryAllocationFailed;
using result::am::kNotAvailable;
using result::am::kOutOfBounds;

class Bytes final : public IStorageAccessor {
public:
    Bytes(Ref<ResourceLimit> budget, i64 size, std::span<const u8> initial, bool writable)
        : budget_(std::move(budget)), data_(static_cast<std::size_t>(size)), writable_(writable) {
        std::ranges::copy(initial, data_.begin());
    }
    ~Bytes() override { budget_->Release(LimitableResource::PhysicalMemory, static_cast<i64>(data_.size())); }

    Result GetSize(i64& size) override {
        size = static_cast<i64>(data_.size());
        return kSuccess;
    }
    Result Write(i64 offset, ipc::InBuffer<u8> data) override {
        if (!writable_) {
            return kNotAvailable;
        }
        if (!Fits(offset, data.Count())) {
            return kOutOfBounds;
        }
        const std::scoped_lock lock{mutex_};
        std::ranges::copy(data.Bytes(), data_.begin() + offset);
        return kSuccess;
    }
    Result Read(i64 offset, ipc::OutBuffer<u8> data) override {
        if (!Fits(offset, data.Count())) {
            return kOutOfBounds;
        }
        const std::scoped_lock lock{mutex_};
        data.WriteAll(std::span{data_}.subspan(static_cast<std::size_t>(offset), data.Count()));
        return kSuccess;
    }

private:
    bool Fits(i64 offset, std::size_t count) const {
        return count <= data_.size() && static_cast<u64>(offset) <= data_.size() - count;
    }

    std::mutex mutex_;
    const Ref<ResourceLimit> budget_;
    std::vector<u8> data_;
    const bool writable_;
};

class Storage final : public IStorage {
public:
    explicit Storage(std::shared_ptr<Bytes> bytes) : bytes_(std::move(bytes)) {}

    Result Open(std::shared_ptr<IStorageAccessor>& accessor) override {
        accessor = bytes_;
        return kSuccess;
    }

private:
    const std::shared_ptr<Bytes> bytes_;
};

Result Allocate(const Ref<ResourceLimit>& budget, i64 size, std::shared_ptr<IStorage>& out,
                std::span<const u8> initial = {}, bool writable = true) {
    if (size <= 0 || !budget->Reserve(LimitableResource::PhysicalMemory, size)) {
        return kMemoryAllocationFailed;
    }
    auto bytes = std::make_shared<Bytes>(budget, size, initial, writable);
    out = std::make_shared<Storage>(std::move(bytes));
    return kSuccess;
}

class Holder final : public ILibraryAppletAccessor {
public:
    Holder(applet::Id id, Ref<ResourceLimit> budget, std::shared_ptr<applet::Frontend> frontend)
        : id_(id), budget_(std::move(budget)), frontend_(std::move(frontend)) {}

    Result GetLibraryAppletInfo(LibraryAppletInfo& info) override {
        info = {static_cast<u32>(id_), 0};
        return kSuccess;
    }
    Result GetAppletStateChangedEvent(Ref<Event>& event) override {
        event = changed_;
        return kSuccess;
    }
    Result GetPopOutDataEvent(Ref<Event>& event) override {
        event = ready_;
        return kSuccess;
    }
    Result GetPopInteractiveOutDataEvent(Ref<Event>& event) override {
        event = interactive_;
        return kSuccess;
    }
    Result PushInData(std::shared_ptr<IStorage> storage) override {
        const std::scoped_lock lock{mutex_};
        if (phase_ != Phase::Collecting || count_ == inputs_.size()) {
            return kNotAvailable;
        }
        inputs_[count_++] = std::move(storage);
        return kSuccess;
    }
    Result Start() override {
        applet::Inputs inputs;
        {
            const std::scoped_lock lock{mutex_};
            if (phase_ != Phase::Collecting || count_ != inputs_.size()) {
                return kNotAvailable;
            }
            for (std::size_t i = 0; i < count_; ++i) {
                std::shared_ptr<IStorageAccessor> bytes;
                i64 size = 0;
                if (!inputs_[i]->Open(bytes).Ok() || !bytes->GetSize(size).Ok() || size <= 0 ||
                    size > 64 * 1024) {
                    return kOutOfBounds;
                }
                inputs[i].resize(static_cast<std::size_t>(size));
                if (auto rc = bytes->Read(0, ipc::OutBuffer<u8>{{0, inputs[i]}}); !rc.Ok()) {
                    return rc;
                }
            }
            phase_ = Phase::Running;
            inputs_ = {};
        }
        const auto reply = applet::Run(*frontend_, id_, inputs);
        const std::scoped_lock lock{mutex_};
        if (phase_ == Phase::Canceled) {
            return kSuccess;
        }
        result_ = reply ? Allocate(budget_, static_cast<i64>(reply->size()), output_, *reply) : kNotAvailable;
        phase_ = Phase::Finished;
        if (output_) {
            ready_->Signal();
        }
        changed_->Signal();
        return result_;
    }
    Result RequestExit() override {
        const std::scoped_lock lock{mutex_};
        if (!Completed()) {
            phase_ = Phase::Canceled;
            inputs_ = {};
            result_ = result::am::kCanceled;
            changed_->Signal();
        }
        return kSuccess;
    }
    Result Terminate() override { return RequestExit(); }
    Result IsCompleted(bool& completed) override {
        const std::scoped_lock lock{mutex_};
        completed = Completed();
        return kSuccess;
    }
    Result GetResult() override {
        const std::scoped_lock lock{mutex_};
        return result_;
    }
    Result PopOutData(std::shared_ptr<IStorage>& storage) override {
        const std::scoped_lock lock{mutex_};
        if (!output_) {
            return kNotAvailable;
        }
        storage = std::move(output_);
        ready_->Clear();
        return kSuccess;
    }

private:
    enum class Phase { Collecting, Running, Finished, Canceled };
    bool Completed() const { return phase_ == Phase::Finished || phase_ == Phase::Canceled; }

    const applet::Id id_;
    const Ref<ResourceLimit> budget_;
    const std::shared_ptr<applet::Frontend> frontend_;
    const Ref<Event> changed_ = MakeRef<Event>();
    const Ref<Event> ready_ = MakeRef<Event>();
    const Ref<Event> interactive_ = MakeRef<Event>();
    std::mutex mutex_;
    Phase phase_ = Phase::Collecting;
    std::array<std::shared_ptr<IStorage>, 3> inputs_;
    std::size_t count_ = 0;
    std::shared_ptr<IStorage> output_;
    Result result_ = kNotAvailable;
};

class Creator final : public ILibraryAppletCreator {
public:
    Creator(Process& client, Ref<ResourceLimit> budget, std::shared_ptr<applet::Frontend> frontend)
        : client_(client), budget_(std::move(budget)), frontend_(std::move(frontend)) {}

    Result CreateStorage(i64 size, std::shared_ptr<IStorage>& storage) override {
        return Allocate(budget_, size, storage);
    }
    Result CreateTransferMemoryStorage(bool writable, i64 size, Ref<TransferMemory> memory,
                                       std::shared_ptr<IStorage>& storage) override {
        if (!memory || &memory->Owner() != &client_ || size <= 0 || static_cast<u64>(size) > memory->Size()) {
            return kOutOfBounds;
        }
        memory::Pins pins{client_.Memory()};
        const auto* data = pins.Access(memory->Address(), static_cast<u64>(size), MemoryPermission::Read);
        if (!data) {
            return kOutOfBounds;
        }
        return Allocate(budget_, size, storage, {data, static_cast<std::size_t>(size)}, writable);
    }
    Result CreateLibraryApplet(u32 applet_id, u32 mode,
                               std::shared_ptr<ILibraryAppletAccessor>& out) override {
        const auto id = static_cast<applet::Id>(applet_id);
        if (!frontend_ || mode != 0 || (id != applet::Id::Keyboard && id != applet::Id::Controller)) {
            return kNotAvailable;
        }
        out = std::make_shared<Holder>(id, budget_, frontend_);
        return kSuccess;
    }
    Result CreateLibraryAppletEx(u32 id, u32 mode, u64,
                                 std::shared_ptr<ILibraryAppletAccessor>& out) override {
        return CreateLibraryApplet(id, mode, out);
    }

private:
    Process& client_;
    const Ref<ResourceLimit> budget_;
    const std::shared_ptr<applet::Frontend> frontend_;
};

} // namespace

std::shared_ptr<nn::am::service::ILibraryAppletCreator>
MakeCreator(Process& client, Ref<ResourceLimit> budget, std::shared_ptr<applet::Frontend> frontend) {
    return std::make_shared<Creator>(client, std::move(budget), std::move(frontend));
}

} // namespace lichii::os::service::am
