#pragma once

#include <array>
#include <string_view>
#include <utility>

#include "session/message.hpp"
#include "session/transport/launcher.hpp"

namespace lichii::session {

class Pipe {
public:
    explicit Pipe(i64 handle = -1) : handle_{handle} {}
    ~Pipe();
    Pipe(Pipe&& other) noexcept : handle_{std::exchange(other.handle_, -1)} {}
    Pipe& operator=(Pipe other) noexcept {
        std::swap(handle_, other.handle_);
        return *this;
    }
    i64 Handle() const { return handle_; }
    bool MakePrivate() const;
    bool Read(std::span<u8> bytes) const;
    bool Write(std::span<const u8> bytes) const;
    bool WriteWord(u32 value) const;
    std::optional<u32> ReadWord() const;
    std::expected<std::vector<u8>, Exit> Receive() const;

private:
    i64 handle_;
};

struct Endpoint {
    Pipe input;
    Pipe output;
    Pipe events;
};

std::optional<Endpoint> Inherited(std::span<char*> arguments);

struct Child {
    Endpoint channel;
    u32 pid;
    Pipe process;
    Pipe job;

    static std::unique_ptr<Child> Spawn(const std::filesystem::path& program);
    std::optional<Exit> Wait(std::chrono::milliseconds timeout) const;
    void Kill() const;
};

} // namespace lichii::session
