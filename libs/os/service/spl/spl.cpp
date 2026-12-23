#include "os/service/spl/register.hpp"

#include <random>
#include <stdexcept>

#include "os/kernel/kernel.results.hpp"
#include "os/service/spl/spl.swipc.hpp"

namespace lichii::os::service::spl {
namespace {

class Random final : public nn::spl::detail::IRandomInterface {
public:
    Result GenerateRandomBytes(ipc::OutBuffer<u8> data) override {
        try {
            std::random_device random;
            auto bytes = data.Bytes();
            while (!bytes.empty()) {
                const auto word = random();
                const auto size = std::min(sizeof(word), bytes.size());
                std::memcpy(bytes.data(), &word, size);
                bytes = bytes.subspan(size);
            }
            return kSuccess;
        } catch (const std::runtime_error&) {
            return result::svc::kOutOfResource;
        }
    }
};

} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(Random::kInfo, [](Process&) { return std::make_shared<Random>(); });
}

} // namespace lichii::os::service::spl
