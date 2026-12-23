#pragma once

#include <functional>
#include <memory>
#include <span>
#include <stop_token>

#include "base/types.hpp"

namespace lichii::input {

enum class Channel { Command, Vibration };
using Advertisement = std::function<void(u64 address, std::span<const u8> manufacturer)>;
using Notification = std::function<void(std::span<const u8>)>;

class Gatt {
public:
    virtual ~Gatt() = default;
    virtual bool Subscribe(Notification response, Notification input) = 0;
    virtual bool Write(Channel channel, std::span<const u8> data) = 0;
    virtual bool Connected() const = 0;
};

void Scan(std::stop_token stop, Advertisement found);
std::unique_ptr<Gatt> Connect(std::stop_token stop, u64 address);

} // namespace lichii::input
