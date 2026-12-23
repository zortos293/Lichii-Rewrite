#include "os/service/err/register.hpp"

#include "os/service/err/err.swipc.hpp"

namespace lichii::os::service::err {
namespace {

class Writer final : public nn::err::context::IWriterForApplication {
public:
    Result CreateContextRegistrar(std::shared_ptr<nn::err::context::IContextRegistrar>& registrar) override {
        registrar = std::make_shared<nn::err::context::IContextRegistrar>();
        return kSuccess;
    }
};

} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(Writer::kInfo, [](Process&) { return std::make_shared<Writer>(); });
}

} // namespace lichii::os::service::err
