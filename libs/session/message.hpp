#pragma once

#include <array>
#include <expected>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "base/types.hpp"
#include "session/lichii.h"

// Each struct is one message, or a part of one. docs/session.md describes the format.
namespace lichii::session {

using UserId = std::array<u8, 16>;

// Frontend to emulator.

struct Boot {
    static constexpr LxMessageType kType = LX_MESSAGE_BOOT;
    std::string path;
    u64 title_id; // 0 starts the only title in the file
    UserId user;  // zero lets the game ask
    bool operator==(const Boot&) const = default;
};

struct Pause {
    static constexpr LxMessageType kType = LX_MESSAGE_PAUSE;
    bool operator==(const Pause&) const = default;
};

struct Resume {
    static constexpr LxMessageType kType = LX_MESSAGE_RESUME;
    bool operator==(const Resume&) const = default;
};

struct Stop {
    static constexpr LxMessageType kType = LX_MESSAGE_STOP;
    bool operator==(const Stop&) const = default;
};

struct SetSetting {
    static constexpr LxMessageType kType = LX_MESSAGE_SET_SETTING;
    std::string key;
    std::string value; // as written in settings.toml
    bool operator==(const SetSetting&) const = default;
};

struct SetSurface {
    static constexpr LxMessageType kType = LX_MESSAGE_SET_SURFACE;
    u32 kind; // LxSurfaceKind
    u32 width;
    u32 height;
    f32 scale;
    u64 handle;
    bool operator==(const SetSurface&) const = default;
    bool IsValid() const {
        return kind == LX_SURFACE_NONE || (kind <= LX_SURFACE_SHARED_IMAGES && scale > 0);
    }
};

// The answer of a frontend that cannot show the applet. Always accepted.
struct AppletCancelled {
    bool operator==(const AppletCancelled&) const = default;
};

struct KeyboardAnswer {
    std::string text;
    bool operator==(const KeyboardAnswer&) const = default;
};

struct ControllerAnswer {
    u8 player_count;
    bool operator==(const ControllerAnswer&) const = default;
};

struct UserAnswer {
    UserId user;
    bool operator==(const UserAnswer&) const = default;
};

struct ErrorAnswer {
    bool operator==(const ErrorAnswer&) const = default;
};

struct AppletAnswer {
    static constexpr LxMessageType kType = LX_MESSAGE_APPLET_ANSWER;
    u32 id; // of the AppletRequest
    std::variant<AppletCancelled, KeyboardAnswer, ControllerAnswer, UserAnswer, ErrorAnswer> answer;
    bool operator==(const AppletAnswer&) const = default;
};

enum class TouchPhase : u8 { Down, Move, Up, kLast = Up };

struct TouchInput {
    static constexpr LxMessageType kType = LX_MESSAGE_TOUCH_INPUT;
    u32 finger;
    TouchPhase phase;
    f32 x; // 0 to 1 across the surface; the frontend clamps a finger that leaves it
    f32 y;
    bool operator==(const TouchInput&) const = default;
    bool IsValid() const { return x >= 0 && x <= 1 && y >= 0 && y <= 1; }
};

struct KeyInput {
    static constexpr LxMessageType kType = LX_MESSAGE_KEY_INPUT;
    u16 usage; // USB HID usage tables 1.5, section 10, Keyboard/Keypad Page (0x07)
    bool down;
    bool operator==(const KeyInput&) const = default;
};

struct DebugRequest {
    static constexpr LxMessageType kType = LX_MESSAGE_DEBUG_REQUEST;
    u32 id;
    std::string json;
    bool operator==(const DebugRequest&) const = default;
};

// Emulator to frontend.

enum class SessionState : u8 { Idle, Loading, Running, Paused, Stopping, Ended, kLast = Ended };

struct State {
    static constexpr LxMessageType kType = LX_MESSAGE_STATE;
    SessionState state;
    bool operator==(const State&) const = default;
};

enum class ProgressStage : u8 { Loading, Code, Shaders, kLast = Shaders };

struct Progress {
    static constexpr LxMessageType kType = LX_MESSAGE_PROGRESS;
    ProgressStage stage;
    u64 done;
    u64 total; // 0 while unknown
    bool operator==(const Progress&) const = default;
};

struct KeyboardRequest {
    std::string header;
    std::string sub_text;
    std::string guide;
    std::string initial_text;
    u32 min_length; // in UTF-16 units, as the console counts
    u32 max_length;
    bool password;
    bool multiline;
    bool operator==(const KeyboardRequest&) const = default;
};

struct ControllerRequest {
    u8 min_players;
    u8 max_players;
    u32 styles; // nn::hid::NpadStyleSet bits that the game accepts
    bool operator==(const ControllerRequest&) const = default;
};

struct UserRequest {
    bool operator==(const UserRequest&) const = default;
};

struct ErrorRequest {
    std::string code; // as shown on the console, for example 2002-0001
    std::string message;
    std::string details;
    bool operator==(const ErrorRequest&) const = default;
};

struct AppletRequest {
    static constexpr LxMessageType kType = LX_MESSAGE_APPLET_REQUEST;
    u32 id;
    std::variant<KeyboardRequest, ControllerRequest, UserRequest, ErrorRequest> request;
    bool operator==(const AppletRequest&) const = default;
};

struct FrameStats {
    static constexpr LxMessageType kType = LX_MESSAGE_FRAME_STATS;
    f32 game_fps;
    f32 present_fps;
    f32 speed; // 1 is the console's speed
    f32 frame_ms;
    f32 frame_ms_p99;
    f32 gpu_ms;
    u32 pending_pipelines;
    bool operator==(const FrameStats&) const = default;
};

enum class ToastLevel : u8 { Info, Warning, Error, kLast = Error };

struct Toast {
    static constexpr LxMessageType kType = LX_MESSAGE_TOAST;
    ToastLevel level;
    std::string text;
    bool operator==(const Toast&) const = default;
};

struct NamedValue {
    std::string name;
    std::string value;
    bool operator==(const NamedValue&) const = default;
};

struct NamedCount {
    std::string name;
    u64 count;
    bool operator==(const NamedCount&) const = default;
};

// What the compatibility report and the bug bundle read. Unknown text is empty, never guessed.
struct SessionSnapshot {
    static constexpr LxMessageType kType = LX_MESSAGE_SESSION_SNAPSHOT;
    u64 title_id;
    std::string title_name;
    std::string title_version;
    std::vector<std::string> build_ids; // of the modules, main first
    std::vector<std::string> add_ons;   // updates and mods that were applied
    std::string lichii_version;
    std::string os;
    std::string cpu;
    u64 memory_bytes;
    std::string gpu;
    std::string gpu_driver;
    u64 played_ms;
    std::vector<NamedValue> settings; // only those that differ from their default
    std::vector<NamedCount> unimplemented;
    bool operator==(const SessionSnapshot&) const = default;
};

enum class FatalKind : u8 {
    CannotLoad,
    GuestCrash,
    EmulatorError,
    DeviceLost,
    OutOfMemory,
    kLast = OutOfMemory
};

// The game cannot go on. SessionSnapshot and State{Ended} still follow.
struct Fatal {
    static constexpr LxMessageType kType = LX_MESSAGE_FATAL;
    FatalKind kind;
    std::string message;
    std::string details;
    bool operator==(const Fatal&) const = default;
};

struct DebugReply {
    static constexpr LxMessageType kType = LX_MESSAGE_DEBUG_REPLY;
    u32 id; // of the DebugRequest
    std::string json;
    std::vector<u8> attachment;
    bool operator==(const DebugReply&) const = default;
};

using ToEmulator = std::variant<Boot, Pause, Resume, Stop, SetSetting, SetSurface, AppletAnswer, TouchInput,
                                KeyInput, DebugRequest>;
using ToFrontend =
    std::variant<State, Progress, AppletRequest, FrameStats, Toast, SessionSnapshot, Fatal, DebugReply>;

enum class MessageError : u8 {
    WrongVersion,
    WrongSize, // cut short, too long, or not the size that the header says
    WrongType, // unknown, or meant for the other side
    BadValue,  // an enum, a boolean, a choice or a number outside its range
};

// Fails only with WrongSize, when the message is longer than LX_MAX_MESSAGE_SIZE.
std::expected<std::vector<u8>, MessageError> Encode(const ToEmulator& message);
std::expected<std::vector<u8>, MessageError> Encode(const ToFrontend& message);

// `bytes` is exactly one message. Safe for any input.
std::expected<ToEmulator, MessageError> DecodeToEmulator(std::span<const u8> bytes);
std::expected<ToFrontend, MessageError> DecodeToFrontend(std::span<const u8> bytes);

// For a stream: how many bytes the message that starts with this header has.
std::expected<u32, MessageError> MessageSize(std::span<const u8, sizeof(LxMessageHeader)> header);

} // namespace lichii::session
