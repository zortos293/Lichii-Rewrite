#include "os/service/aoc/register.hpp"

#include "os/kernel/kernel.results.hpp"
#include "os/service/aoc/aoc.swipc.hpp"

namespace lichii::os::service::aoc {
namespace {

class Content final : public nn::aocsrv::detail::IAddOnContentManager {
public:
    Content(u64 pid, std::shared_ptr<const std::vector<i32>> mounted)
        : pid_(pid), mounted_(std::move(mounted)) {}

    Result CountAddOnContent(ipc::ProcessId pid, i32& count) override {
        if (const auto status = CheckAddOnContentMountStatus(pid); !status.Ok()) {
            return status;
        }
        count = static_cast<i32>(mounted_->size());
        return kSuccess;
    }
    Result ListAddOnContent(i32 offset, i32 count, ipc::ProcessId pid, ipc::OutBuffer<i32> indices,
                            i32& written) override {
        if (const auto status = CheckAddOnContentMountStatus(pid); !status.Ok()) {
            return status;
        }
        if (offset < 0 || count < 0 || static_cast<u32>(offset) > mounted_->size()) {
            return result::svc::kOutOfRange;
        }
        auto available = std::span{*mounted_}.subspan(static_cast<u32>(offset));
        written = static_cast<i32>(indices.WriteAll(
            available.first(std::min<std::size_t>(static_cast<u32>(count), available.size()))));
        return kSuccess;
    }
    Result CheckAddOnContentMountStatus(ipc::ProcessId pid) override {
        return pid.value == pid_ && std::ranges::all_of(*mounted_, [](i32 index) { return index >= 0; })
                   ? kSuccess
                   : result::svc::kInvalidState;
    }

private:
    u64 pid_;
    std::shared_ptr<const std::vector<i32>> mounted_;
};

} // namespace

void Register(ServiceRegistry& registry, std::vector<i32> mounted) {
    std::ranges::sort(mounted);
    mounted.erase(std::unique(mounted.begin(), mounted.end()), mounted.end());
    auto list = std::make_shared<const std::vector<i32>>(std::move(mounted));
    registry.Register(Content::kInfo,
                      [list](Process& client) { return std::make_shared<Content>(client.Info().id, list); });
}

} // namespace lichii::os::service::aoc
