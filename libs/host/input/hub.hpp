#pragma once

#include <deque>
#include <map>
#include <mutex>
#include <vector>

#include "host/input/profile.hpp"

namespace lichii::input {

enum class Id : u64 { Desktop = 1 };

struct Device {
    Id id;
    Kind kind;
    std::string name;
    std::string guid;
};

struct Movement {
    u64 sequence;
    Time at;
    bool on_surface;
    i32 dx{}, dy{};
};

class Hub {
public:
    Hub();
    Id Attach(Kind kind, std::string name, std::string guid);
    void Detach(Id id);
    void Publish(Id id, const State& sample);
    std::vector<Device> Devices() const;
    std::optional<Id> Pair(Id left, Id right);
    bool Split(Id pair);
    bool Configure(Id physical, Profile profile);
    std::optional<State> Read(Id id, Time now = Clock::now()) const;
    std::optional<Movement> ReadMouse(Id id, size_t hand, u64 cursor, Time now = Clock::now()) const;
    bool SetOutput(Id id, const Output& output);
    std::optional<Output> Requested(Id physical) const;

    void Key(u16 usage, bool down, Time at);
    void MouseButton(u8 button, bool down, Time at);
    void Move(f32 dx, f32 dy, Time at);
    void Touch(Contact contact, bool down, Time at);
    void ReleaseDesktop(Time at);

private:
    struct Sample {
        u64 sequence;
        Time at;
        Optical value;
    };
    struct Pad {
        Device device;
        State state{};
        Profile profile{};
        std::optional<Id> pair{};
        std::deque<Sample> history{};
    };
    bool SplitLocked(Id pair);
    mutable std::mutex mutex_;
    std::map<Id, Pad> pads_;
    std::map<Id, std::array<Id, 2>> pairs_;
    DesktopState desktop_{};
    u64 next_{2};
    u64 sequence_{};
};

} // namespace lichii::input
