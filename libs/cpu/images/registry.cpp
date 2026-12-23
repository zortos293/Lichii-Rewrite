#include "cpu/images/registry.hpp"

#include <exception>
#include <format>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#include "base/log.hpp"
#include "cpu/aot/cache.hpp"

namespace lichii::cpu::images {
namespace {

// ScarletNX library.c limits one linked module to a 1 GiB span.
constexpr u64 kLargestModule = 1ull << 30;

std::filesystem::path Directory(const ProcessConfig& config, const CodeImage& image) {
    if (config.cache_directory.empty())
        return {};
    const auto* bytes = reinterpret_cast<const u8*>(config.arena.base + image.address);
    std::string name;
    for (const auto byte : aot::Checksum({bytes, image.size}))
        std::format_to(std::back_inserter(name), "{:02x}", byte);
    return config.cache_directory / "nro" / name;
}

class Registry final : public Process {
public:
    Registry(std::unique_ptr<Process> process, const ProcessConfig& config, std::function<u64()> generation,
             aot::Publish publish)
        : process_(std::move(process)),
          config_{config.model, config.isa, config.arena, {}, config.cache_directory},
          generation_(std::move(generation)), publish_(std::move(publish)) {}

    std::expected<void, std::string> Map(const CodeImage& image) override {
        const std::scoped_lock lock(mutex_);
        auto result = process_->Map(image);
        if (!result || image.entries.empty() || config_.isa != Isa::A64 || image.size > kLargestModule)
            return result;
        try {
            const u64 generation = generation_();
            const ProcessConfig config{
                config_.model, config_.isa, config_.arena, {&image, 1}, Directory(config_, image)};
            auto worker = aot::Start(config, generation, publish_);
            if (worker.joinable())
                workers_.emplace(image.address, std::move(worker));
        } catch (const std::exception& error) {
            Log(LogLevel::Warning, "cpu/images", "Running JIT only: {}", error.what());
        }
        return {};
    }

    void Unmap(u64 address) override {
        std::jthread worker;
        {
            const std::scoped_lock lock(mutex_);
            process_->Unmap(address);
            if (auto node = workers_.extract(address))
                worker = std::move(node.mapped());
        }
        if (worker.joinable())
            worker.join();
    }

    void Invalidate(u64 address, u64 size) override { process_->Invalidate(address, size); }

    std::unique_ptr<Thread> NewThread(Host& host) override { return process_->NewThread(host); }

    Stats GetStats() const override { return process_->GetStats(); }

private:
    std::unique_ptr<Process> process_;
    ProcessConfig config_;
    std::function<u64()> generation_;
    aot::Publish publish_;
    std::mutex mutex_;
    std::map<u64, std::jthread> workers_;
};

} // namespace

std::unique_ptr<Process> Attach(std::unique_ptr<Process> process, const ProcessConfig& config,
                                std::function<u64()> generation, aot::Publish publish) {
    return std::make_unique<Registry>(std::move(process), config, std::move(generation), std::move(publish));
}

} // namespace lichii::cpu::images
