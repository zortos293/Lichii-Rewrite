#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "base/types.hpp"

namespace lichii::debug::loopback {

class Server {
public:
    using Handler = std::function<std::string(std::stop_token, std::string_view)>;

    std::optional<u16> Listen(u16 port, Handler handle);

private:
    std::jthread worker_;
};

} // namespace lichii::debug::loopback
