#pragma once

#include <thread>

#include "host/input/gatt.hpp"
#include "host/input/hub.hpp"

namespace lichii::input {

[[nodiscard]] std::jthread StartBluetooth(Hub& hub);
void RunController(Hub& hub, Kind kind, u64 address, Gatt& gatt, std::stop_token stop);

} // namespace lichii::input
