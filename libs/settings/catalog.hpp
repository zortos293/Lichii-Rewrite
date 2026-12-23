// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 Torzu Emulator Project
// SPDX-FileCopyrightText: 2016 Citra Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <limits>

#include "settings/setting.hpp"

namespace lichii::settings {

inline constexpr auto kMinTime = std::numeric_limits<i64>::min();
inline constexpr auto kMaxTime = std::numeric_limits<i64>::max();

enum class AppletMode : u8 { Hle, Lle, Disabled };
inline constexpr std::array<std::string_view, 3> kAppletModeNames{"hle", "lle", "disabled"};

enum class AudioEngine : u8 { Auto, Cubeb, Sdl3, Null };
inline constexpr std::array<std::string_view, 4> kAudioEngineNames{"auto", "cubeb", "sdl3", "null"};

enum class Sound : u8 { Mono, Stereo, Surround };
inline constexpr std::array<std::string_view, 3> kSoundNames{"mono", "stereo", "surround"};

enum class Memory : u8 { Auto, Gib4, Gib6, Gib8, Gib10, Gib12 };
inline constexpr std::array<std::string_view, 6> kMemoryNames{"auto", "gib4",  "gib6",
                                                              "gib8", "gib10", "gib12"};

enum class Speed : u8 { Standard, Turbo, Slow };
inline constexpr std::array<std::string_view, 3> kSpeedNames{"standard", "turbo", "slow"};

enum class Clock : u8 { Normal, Boost, Overclock };
inline constexpr std::array<std::string_view, 3> kClockNames{"normal", "boost", "overclock"};

enum class Language : u8 {
    Japanese,
    EnglishAmerican,
    French,
    German,
    Italian,
    Spanish,
    Chinese,
    Korean,
    Dutch,
    Portuguese,
    Russian,
    Taiwanese,
    EnglishBritish,
    FrenchCanadian,
    SpanishLatin,
    ChineseSimplified,
    ChineseTraditional,
    PortugueseBrazilian,
    Polish,
    Thai
};
inline constexpr std::array<std::string_view, 20> kLanguageNames{"japanese",
                                                                 "english_american",
                                                                 "french",
                                                                 "german",
                                                                 "italian",
                                                                 "spanish",
                                                                 "chinese",
                                                                 "korean",
                                                                 "dutch",
                                                                 "portuguese",
                                                                 "russian",
                                                                 "taiwanese",
                                                                 "english_british",
                                                                 "french_canadian",
                                                                 "spanish_latin",
                                                                 "chinese_simplified",
                                                                 "chinese_traditional",
                                                                 "portuguese_brazilian",
                                                                 "polish",
                                                                 "thai"};

enum class Region : u8 { Japan, Usa, Europe, Australia, China, Korea, Taiwan };
inline constexpr std::array<std::string_view, 7> kRegionNames{"japan", "usa",   "europe", "australia",
                                                              "china", "korea", "taiwan"};

enum class Console : u8 { Handheld, Docked };
inline constexpr std::array<std::string_view, 2> kConsoleNames{"handheld", "docked"};

enum class HdrMode : u8 { Off, On, Auto };
inline constexpr std::array<std::string_view, 3> kHdrModeNames{"off", "on", "auto"};

enum class HdrFormat : u8 { Hdr10, Scrgb };
inline constexpr std::array<std::string_view, 2> kHdrFormatNames{"hdr10", "scrgb"};

enum class Vsync : u8 { Immediate, Mailbox, Fifo, FifoRelaxed };
inline constexpr std::array<std::string_view, 4> kVsyncNames{"immediate", "mailbox", "fifo", "fifo_relaxed"};

enum class Aspect : u8 { Ratio16x9, Ratio4x3, Ratio21x9, Ratio16x10, Stretch, Ratio32x9 };
inline constexpr std::array<std::string_view, 6> kAspectNames{"ratio16x9",  "ratio4x3", "ratio21x9",
                                                              "ratio16x10", "stretch",  "ratio32x9"};

enum class Fullscreen : u8 { Borderless, Exclusive };
inline constexpr std::array<std::string_view, 2> kFullscreenNames{"borderless", "exclusive"};

enum class Pacing : u8 { Auto, Fps30, Fps60, Fps90, Fps120 };
inline constexpr std::array<std::string_view, 5> kPacingNames{"auto", "fps30", "fps60", "fps90", "fps120"};

enum class Vram : u8 { Conservative, Aggressive };
inline constexpr std::array<std::string_view, 2> kVramNames{"conservative", "aggressive"};

enum class Decoder : u8 { Off, Cpu, Gpu };
inline constexpr std::array<std::string_view, 3> kDecoderNames{"off", "cpu", "gpu"};

enum class Anisotropy : u8 { Automatic, Default, X2, X4, X8, X16 };
inline constexpr std::array<std::string_view, 6> kAnisotropyNames{"automatic", "default", "x2",
                                                                  "x4",        "x8",      "x16"};

enum class AstcDecode : u8 { Cpu, Gpu, CpuAsynchronous };
inline constexpr std::array<std::string_view, 3> kAstcDecodeNames{"cpu", "gpu", "cpu_asynchronous"};

enum class AstcStorage : u8 { Uncompressed, Bc1, Bc3 };
inline constexpr std::array<std::string_view, 3> kAstcStorageNames{"uncompressed", "bc1", "bc3"};

enum class Filter : u8 {
    Nearest,
    Bilinear,
    Bicubic,
    Gaussian,
    Lanczos,
    ScaleForce,
    Fsr,
    Area,
    ZeroTangent,
    BSpline,
    Mitchell,
    Spline1,
    Mmpx,
    Sgsr,
    SgsrEdge,
    Fsr3
};
inline constexpr std::array<std::string_view, 16> kFilterNames{
    "nearest",      "bilinear", "bicubic",  "gaussian", "lanczos", "scale_force", "fsr",       "area",
    "zero_tangent", "bspline",  "mitchell", "spline1",  "mmpx",    "sgsr",        "sgsr_edge", "fsr3"};

enum class AntiAliasing : u8 { None, Fxaa, Smaa };
inline constexpr std::array<std::string_view, 3> kAntiAliasingNames{"none", "fxaa", "smaa"};

enum class DlssQuality : u8 { Automatic, Native, Quality, Balanced, Performance, UltraPerformance };
inline constexpr std::array<std::string_view, 6> kDlssQualityNames{
    "automatic", "native", "quality", "balanced", "performance", "ultra_performance"};

enum class DlssPreset : u8 { M, NvidiaDefault, E, F, J, K, L };
inline constexpr std::array<std::string_view, 7> kDlssPresetNames{"m", "nvidia_default", "e", "f", "j", "k",
                                                                  "l"};

enum class Generator : u8 { Lsfg, OpticalFlow, NvidiaDlssG, FlyHigh };
inline constexpr std::array<std::string_view, 4> kGeneratorNames{"lsfg", "optical_flow", "nvidia_dlss_g",
                                                                 "fly_high"};

enum class MouseButton : u8 { Back, Forward, Right };
inline constexpr std::array<std::string_view, 3> kMouseButtonNames{"back", "forward", "right"};

enum class StopPrompt : u8 { Always, Game, Never };
inline constexpr std::array<std::string_view, 3> kStopPromptNames{"always", "game", "never"};

enum class Channel : u8 { Unset, Stable, Nightly };
inline constexpr std::array<std::string_view, 3> kChannelNames{"unset", "stable", "nightly"};

enum class Visibility : u8 { Public, Unlisted };
inline constexpr std::array<std::string_view, 2> kVisibilityNames{"public", "unlisted"};

enum class View : u8 { Tree, Grid, Carousel };
inline constexpr std::array<std::string_view, 3> kViewNames{"tree", "grid", "carousel"};

struct Applets {
    AppletMode cabinet;
    AppletMode controller;
    AppletMode data_erase;
    AppletMode error;
    AppletMode net_connect;
    AppletMode player_select;
    AppletMode swkbd;
    AppletMode mii_edit;
    AppletMode web;
    AppletMode shop;
    AppletMode photo_viewer;
    AppletMode offline_web;
    AppletMode login_share;
    AppletMode wifi_web_auth;
    AppletMode my_page;
    bool overlay;

    static constexpr std::tuple kSettings{
        Bind(&Applets::cabinet,
             {"applets.cabinet", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::controller,
             {"applets.controller", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::data_erase,
             {"applets.data_erase", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::error,
             {"applets.error", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::net_connect,
             {"applets.net_connect", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::player_select,
             {"applets.player_select", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::swkbd,
             {"applets.swkbd", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::mii_edit,
             {"applets.mii_edit", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::web,
             {"applets.web", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::shop,
             {"applets.shop", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::photo_viewer,
             {"applets.photo_viewer", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::offline_web,
             {"applets.offline_web", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::login_share,
             {"applets.login_share", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::wifi_web_auth,
             {"applets.wifi_web_auth", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::my_page,
             {"applets.my_page", AppletMode::Hle, kAppletModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Applets::overlay, {"applets.overlay", false, Scope::PerGame, Apply::NextGame}),
    };
};

struct Audio {
    AudioEngine engine;
    std::string output_device;
    std::string input_device;
    Sound sound;
    i32 volume;
    bool muted;
    i32 microphone_volume;
    bool dump_audio_commands;

    static constexpr std::tuple kSettings{
        Bind(&Audio::engine,
             {"audio.engine", AudioEngine::Auto, kAudioEngineNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Audio::output_device, {"audio.output_device", "auto", Scope::PerGame, Apply::NextGame}),
        Bind(&Audio::input_device, {"audio.input_device", "auto", Scope::PerGame, Apply::NextGame}),
        Bind(&Audio::sound, {"audio.sound", Sound::Stereo, kSoundNames, Scope::PerGame, Apply::Now}),
        Bind(&Audio::volume, {"audio.volume", 100, 0, 200, Scope::PerGame, Apply::Now}),
        Bind(&Audio::muted, {"audio.muted", false, Scope::Global, Apply::Now}),
        Bind(&Audio::microphone_volume, {"audio.microphone_volume", 100, 0, 200, Scope::Global, Apply::Now}),
        Bind(&Audio::dump_audio_commands,
             {"audio.dump_audio_commands", false, Scope::Global, Apply::NextGame}),
    };
};

struct Core {
    Memory memory;
    bool limit_speed;
    i32 speed_limit;
    i32 slow_limit;
    i32 turbo_limit;
    Speed speed;
    Clock cpu_clock;
    Clock gpu_clock;

    static constexpr std::tuple kSettings{
        Bind(&Core::memory, {"core.memory", Memory::Auto, kMemoryNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Core::limit_speed, {"core.limit_speed", true, Scope::PerGame, Apply::Now}),
        Bind(&Core::speed_limit, {"core.speed_limit", 100, 0, 9999, Scope::PerGame, Apply::Now}),
        Bind(&Core::slow_limit, {"core.slow_limit", 50, 0, 9999, Scope::PerGame, Apply::Now}),
        Bind(&Core::turbo_limit, {"core.turbo_limit", 200, 0, 9999, Scope::PerGame, Apply::Now}),
        Bind(&Core::speed, {"core.speed", Speed::Standard, kSpeedNames, Scope::Global, Apply::Now}),
        Bind(&Core::cpu_clock,
             {"core.cpu_clock", Clock::Normal, kClockNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Core::gpu_clock,
             {"core.gpu_clock", Clock::Normal, kClockNames, Scope::PerGame, Apply::NextGame}),
    };
};

struct System {
    Language language;
    Region region;
    std::string time_zone;
    bool override_clock;
    i64 epoch_seconds;
    i64 clock_offset_seconds;
    bool override_seed;
    i64 seed;
    std::string device_name;
    i32 user;
    Console console;

    static constexpr std::tuple kSettings{
        Bind(&System::language,
             {"system.language", Language::EnglishAmerican, kLanguageNames, Scope::PerGame, Apply::NextGame}),
        Bind(&System::region, {"system.region", Region::Usa, kRegionNames, Scope::PerGame, Apply::NextGame}),
        Bind(&System::time_zone, {"system.time_zone", "auto", Scope::PerGame, Apply::NextGame}),
        Bind(&System::override_clock, {"system.override_clock", false, Scope::PerGame, Apply::Now}),
        Bind(&System::epoch_seconds,
             {"system.epoch_seconds", 0, kMinTime, kMaxTime, Scope::PerGame, Apply::Now}),
        Bind(&System::clock_offset_seconds,
             {"system.clock_offset_seconds", 0, kMinTime, kMaxTime, Scope::PerGame, Apply::Now}),
        Bind(&System::override_seed, {"system.override_seed", false, Scope::PerGame, Apply::NextGame}),
        Bind(&System::seed, {"system.seed", 0, 0, 4294967295, Scope::PerGame, Apply::NextGame}),
        Bind(&System::device_name, {"system.device_name", "Lichii", Scope::Global, Apply::Now}),
        Bind(&System::user, {"system.user", 0, 0, 7, Scope::Global, Apply::NextGame}),
        Bind(&System::console,
             {"system.console", Console::Handheld, kConsoleNames, Scope::PerGame, Apply::Now}),
    };
};

struct Display {
    HdrMode hdr;
    HdrFormat hdr_format;
    i32 white_nits;
    i32 peak_nits;
    Vsync vsync;
    i32 fps_limit;
    i32 nx2_refresh_hz;
    Pacing pacing;
    bool video_rate;
    Aspect aspect;
    Fullscreen fullscreen;
    i32 background_red;
    i32 background_green;
    i32 background_blue;

    static constexpr std::tuple kSettings{
        Bind(&Display::hdr, {"display.hdr", HdrMode::Off, kHdrModeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Display::hdr_format,
             {"display.hdr_format", HdrFormat::Hdr10, kHdrFormatNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Display::white_nits, {"display.white_nits", 0, 0, 1000, Scope::PerGame, Apply::Now}),
        Bind(&Display::peak_nits, {"display.peak_nits", 0, 0, 10000, Scope::PerGame, Apply::Now}),
        Bind(&Display::vsync, {"display.vsync", Vsync::Fifo, kVsyncNames, Scope::PerGame, Apply::Now}),
        Bind(&Display::fps_limit, {"display.fps_limit", 0, 0, 480, Scope::PerGame, Apply::Now}),
        Bind(&Display::nx2_refresh_hz,
             {"display.nx2_refresh_hz", 60, 30, 240, Scope::PerGame, Apply::NextGame}),
        Bind(&Display::pacing, {"display.pacing", Pacing::Auto, kPacingNames, Scope::PerGame, Apply::Now}),
        Bind(&Display::video_rate, {"display.video_rate", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Display::aspect,
             {"display.aspect", Aspect::Ratio16x9, kAspectNames, Scope::PerGame, Apply::Now}),
        Bind(&Display::fullscreen,
             {"display.fullscreen", Fullscreen::Borderless, kFullscreenNames, Scope::PerGame, Apply::Now}),
        Bind(&Display::background_red, {"display.background_red", 0, 0, 255, Scope::PerGame, Apply::Now}),
        Bind(&Display::background_green, {"display.background_green", 0, 0, 255, Scope::PerGame, Apply::Now}),
        Bind(&Display::background_blue, {"display.background_blue", 0, 0, 255, Scope::PerGame, Apply::Now}),
    };
};

struct Graphics {
    std::string device;
    i32 scale_percent;
    Vram vram;
    Decoder video_decoder;
    Anisotropy anisotropy;
    AstcDecode astc_decode;
    AstcStorage astc_storage;
    bool force_max_clock;
    bool disk_shader_cache;

    static constexpr std::tuple kSettings{
        Bind(&Graphics::device, {"graphics.device", "auto", Scope::PerGame, Apply::NextGame}),
        Bind(&Graphics::scale_percent,
             {"graphics.scale_percent", 100, 25, 800, Scope::PerGame, Apply::NextGame}),
        Bind(&Graphics::vram,
             {"graphics.vram", Vram::Conservative, kVramNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Graphics::video_decoder,
             {"graphics.video_decoder", Decoder::Cpu, kDecoderNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Graphics::anisotropy, {"graphics.anisotropy", Anisotropy::Automatic, kAnisotropyNames,
                                     Scope::PerGame, Apply::NextGame}),
        Bind(&Graphics::astc_decode,
             {"graphics.astc_decode", AstcDecode::Gpu, kAstcDecodeNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Graphics::astc_storage,
             {"graphics.astc_storage", AstcStorage::Bc3, kAstcStorageNames, Scope::PerGame, Apply::NextGame}),
        Bind(&Graphics::force_max_clock,
             {"graphics.force_max_clock", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Graphics::disk_shader_cache,
             {"graphics.disk_shader_cache", true, Scope::PerGame, Apply::NextGame}),
    };
};

struct Post {
    Filter filter;
    AntiAliasing anti_aliasing;
    bool game_dlss;
    i32 fsr_sharpening;
    bool dlss;
    DlssQuality dlss_quality;
    DlssPreset dlss_preset;
    bool fsr4;
    std::string chain;
    std::string preset;
    bool enabled;

    static constexpr std::tuple kSettings{
        Bind(&Post::filter, {"post.filter", Filter::ScaleForce, kFilterNames, Scope::PerGame, Apply::Now}),
        Bind(&Post::anti_aliasing,
             {"post.anti_aliasing", AntiAliasing::Fxaa, kAntiAliasingNames, Scope::PerGame, Apply::Now}),
        Bind(&Post::game_dlss, {"post.game_dlss", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Post::fsr_sharpening, {"post.fsr_sharpening", 25, 0, 200, Scope::PerGame, Apply::Now}),
        Bind(&Post::dlss, {"post.dlss", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Post::dlss_quality,
             {"post.dlss_quality", DlssQuality::Automatic, kDlssQualityNames, Scope::PerGame, Apply::Now}),
        Bind(&Post::dlss_preset,
             {"post.dlss_preset", DlssPreset::M, kDlssPresetNames, Scope::PerGame, Apply::Now}),
        Bind(&Post::fsr4, {"post.fsr4", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Post::chain, {"post.chain", "", Scope::PerGame, Apply::Now}),
        Bind(&Post::preset, {"post.preset", "", Scope::PerGame, Apply::Now}),
        Bind(&Post::enabled, {"post.enabled", true, Scope::PerGame, Apply::Now}),
    };
};

struct FrameGeneration {
    bool enabled;
    Generator method;
    i32 multiplier;
    i32 target_fps;
    bool auto_flow_scale;
    i32 flow_scale_percent;
    i32 queue_target;
    bool protect_hud;
    bool precise_motion;
    bool gpu_priority;

    static constexpr std::tuple kSettings{
        Bind(&FrameGeneration::enabled, {"frame_generation.enabled", false, Scope::PerGame, Apply::NextGame}),
        Bind(&FrameGeneration::method, {"frame_generation.method", Generator::OpticalFlow, kGeneratorNames,
                                        Scope::PerGame, Apply::NextGame}),
        Bind(&FrameGeneration::multiplier,
             {"frame_generation.multiplier", 2, 2, 4, Scope::PerGame, Apply::NextGame}),
        Bind(&FrameGeneration::target_fps,
             {"frame_generation.target_fps", 0, 0, 240, Scope::PerGame, Apply::Now}),
        Bind(&FrameGeneration::auto_flow_scale,
             {"frame_generation.auto_flow_scale", true, Scope::PerGame, Apply::NextGame}),
        Bind(&FrameGeneration::flow_scale_percent,
             {"frame_generation.flow_scale_percent", 75, 25, 100, Scope::PerGame, Apply::Now}),
        Bind(&FrameGeneration::queue_target,
             {"frame_generation.queue_target", 0, 0, 2, Scope::PerGame, Apply::NextGame}),
        Bind(&FrameGeneration::protect_hud,
             {"frame_generation.protect_hud", true, Scope::PerGame, Apply::NextGame}),
        Bind(&FrameGeneration::precise_motion,
             {"frame_generation.precise_motion", false, Scope::PerGame, Apply::NextGame}),
        Bind(&FrameGeneration::gpu_priority,
             {"frame_generation.gpu_priority", false, Scope::PerGame, Apply::NextGame}),
    };
};

struct Controllers {
    bool navigation;
    bool joycon;
    bool joycon2_direct;
    bool pro_controller;
    bool vibration;
    bool accurate_vibration;
    bool renhdrum;
    bool dualsense_haptics;
    bool rumble_frequency_mapping;
    i32 trigger_rumble_strength;
    bool motion;
    std::string udp_servers;
    bool udp;
    bool debug_pad;

    static constexpr std::tuple kSettings{
        Bind(&Controllers::navigation, {"controllers.navigation", true, Scope::Global, Apply::Now}),
        Bind(&Controllers::joycon, {"controllers.joycon", true, Scope::Global, Apply::NextGame}),
        Bind(&Controllers::joycon2_direct,
             {"controllers.joycon2_direct", false, Scope::Global, Apply::NextGame}),
        Bind(&Controllers::pro_controller,
             {"controllers.pro_controller", false, Scope::Global, Apply::NextGame}),
        Bind(&Controllers::vibration, {"controllers.vibration", true, Scope::PerGame, Apply::Now}),
        Bind(&Controllers::accurate_vibration,
             {"controllers.accurate_vibration", false, Scope::PerGame, Apply::Now}),
        Bind(&Controllers::renhdrum, {"controllers.renhdrum", false, Scope::Global, Apply::Now}),
        Bind(&Controllers::dualsense_haptics,
             {"controllers.dualsense_haptics", false, Scope::Global, Apply::Now}),
        Bind(&Controllers::rumble_frequency_mapping,
             {"controllers.rumble_frequency_mapping", false, Scope::Global, Apply::Now}),
        Bind(&Controllers::trigger_rumble_strength,
             {"controllers.trigger_rumble_strength", 0, 0, 100, Scope::Global, Apply::Now}),
        Bind(&Controllers::motion, {"controllers.motion", true, Scope::PerGame, Apply::Now}),
        Bind(&Controllers::udp_servers,
             {"controllers.udp_servers", "127.0.0.1:26760", Scope::Global, Apply::NextGame}),
        Bind(&Controllers::udp, {"controllers.udp", false, Scope::Global, Apply::NextGame}),
        Bind(&Controllers::debug_pad, {"controllers.debug_pad", false, Scope::Global, Apply::NextGame}),
    };
};

struct Mouse {
    bool enabled;
    bool panning;
    i32 sensitivity;
    bool joycon2_left;
    MouseButton both_hands_button;
    i32 sensitivity_x;
    i32 sensitivity_y;
    i32 deadzone_counterweight;
    i32 decay_strength;
    i32 min_decay;

    static constexpr std::tuple kSettings{
        Bind(&Mouse::enabled, {"mouse.enabled", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Mouse::panning, {"mouse.panning", false, Scope::PerGame, Apply::Now}),
        Bind(&Mouse::sensitivity, {"mouse.sensitivity", 50, 1, 100, Scope::PerGame, Apply::Now}),
        Bind(&Mouse::joycon2_left, {"mouse.joycon2_left", false, Scope::PerGame, Apply::Now}),
        Bind(&Mouse::both_hands_button,
             {"mouse.both_hands_button", MouseButton::Back, kMouseButtonNames, Scope::PerGame, Apply::Now}),
        Bind(&Mouse::sensitivity_x, {"mouse.sensitivity_x", 50, 1, 100, Scope::PerGame, Apply::Now}),
        Bind(&Mouse::sensitivity_y, {"mouse.sensitivity_y", 50, 1, 100, Scope::PerGame, Apply::Now}),
        Bind(&Mouse::deadzone_counterweight,
             {"mouse.deadzone_counterweight", 20, 0, 100, Scope::PerGame, Apply::Now}),
        Bind(&Mouse::decay_strength, {"mouse.decay_strength", 18, 0, 100, Scope::PerGame, Apply::Now}),
        Bind(&Mouse::min_decay, {"mouse.min_decay", 6, 0, 100, Scope::PerGame, Apply::Now}),
    };
};

struct Input {
    bool analog_keyboard;
    bool keyboard;
    std::string touch_device;
    i32 touch_map;
    bool ring;
    bool ir;
    std::string ir_device;
    bool random_amiibo_id;

    static constexpr std::tuple kSettings{
        Bind(&Input::analog_keyboard, {"input.analog_keyboard", false, Scope::Global, Apply::Now}),
        Bind(&Input::keyboard, {"input.keyboard", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Input::touch_device, {"input.touch_device", "auto", Scope::Global, Apply::NextGame}),
        Bind(&Input::touch_map, {"input.touch_map", 0, 0, 65535, Scope::Global, Apply::Now}),
        Bind(&Input::ring, {"input.ring", true, Scope::Global, Apply::NextGame}),
        Bind(&Input::ir, {"input.ir", false, Scope::Global, Apply::NextGame}),
        Bind(&Input::ir_device, {"input.ir_device", "auto", Scope::Global, Apply::NextGame}),
        Bind(&Input::random_amiibo_id, {"input.random_amiibo_id", false, Scope::PerGame, Apply::Now}),
    };
};

struct Tas {
    bool pause_on_load;
    bool enabled;
    bool loop;
    bool recording_dialog;

    static constexpr std::tuple kSettings{
        Bind(&Tas::pause_on_load, {"tas.pause_on_load", true, Scope::PerGame, Apply::NextGame}),
        Bind(&Tas::enabled, {"tas.enabled", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Tas::loop, {"tas.loop", false, Scope::PerGame, Apply::Now}),
        Bind(&Tas::recording_dialog, {"tas.recording_dialog", true, Scope::Global, Apply::Now}),
    };
};

struct Storage {
    bool virtual_sd;
    bool gamecard_inserted;
    bool current_game_as_card;
    std::string gamecard_path;
    bool scan_game_folders;

    static constexpr std::tuple kSettings{
        Bind(&Storage::virtual_sd, {"storage.virtual_sd", true, Scope::Global, Apply::NextGame}),
        Bind(&Storage::gamecard_inserted,
             {"storage.gamecard_inserted", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Storage::current_game_as_card,
             {"storage.current_game_as_card", false, Scope::PerGame, Apply::NextGame}),
        Bind(&Storage::gamecard_path, {"storage.gamecard_path", "", Scope::PerGame, Apply::NextGame}),
        Bind(&Storage::scan_game_folders,
             {"storage.scan_game_folders", true, Scope::Global, Apply::NextGame}),
    };
};

struct Debug {
    bool vulkan;
    bool nsight_aftermath;
    bool renderdoc_hotkey;
    bool gdb;
    i32 gdb_port;
    std::string arguments;
    bool dump_exefs;
    bool dump_nso;
    bool dump_shaders;
    bool quest;
    bool development_keys;
    bool assertions;
    bool all_controllers;
    i64 serial_battery;
    i64 serial_unit;

    static constexpr std::tuple kSettings{
        Bind(&Debug::vulkan, {"debug.vulkan", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::nsight_aftermath, {"debug.nsight_aftermath", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::renderdoc_hotkey, {"debug.renderdoc_hotkey", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::gdb, {"debug.gdb", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::gdb_port, {"debug.gdb_port", 6543, 1, 65535, Scope::Global, Apply::NextGame}),
        Bind(&Debug::arguments, {"debug.arguments", "", Scope::PerGame, Apply::NextGame}),
        Bind(&Debug::dump_exefs, {"debug.dump_exefs", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::dump_nso, {"debug.dump_nso", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::dump_shaders, {"debug.dump_shaders", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::quest, {"debug.quest", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::development_keys, {"debug.development_keys", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::assertions, {"debug.assertions", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::all_controllers, {"debug.all_controllers", false, Scope::Global, Apply::NextGame}),
        Bind(&Debug::serial_battery,
             {"debug.serial_battery", 0, 0, 4294967295, Scope::Global, Apply::NextGame}),
        Bind(&Debug::serial_unit, {"debug.serial_unit", 0, 0, 4294967295, Scope::Global, Apply::NextGame}),
    };
};

struct Logging {
    std::string filter;
    bool flush;
    bool censor_username;
    bool file_access;
    bool services;
    bool extended;

    static constexpr std::tuple kSettings{
        Bind(&Logging::filter, {"logging.filter", "*:Info", Scope::Global, Apply::Now}),
        Bind(&Logging::flush, {"logging.flush", false, Scope::Global, Apply::Now}),
        Bind(&Logging::censor_username, {"logging.censor_username", true, Scope::Global, Apply::Now}),
        Bind(&Logging::file_access, {"logging.file_access", false, Scope::Global, Apply::Now}),
        Bind(&Logging::services, {"logging.services", false, Scope::Global, Apply::Now}),
        Bind(&Logging::extended, {"logging.extended", false, Scope::Global, Apply::Now}),
    };
};

struct Network {
    std::string interface_name;
    bool airplane_mode;
    bool lan_play;
    bool redirect;
    std::string hosts;
    std::string server;
    std::string certificate_authority;
    bool loopback_only;

    static constexpr std::tuple kSettings{
        Bind(&Network::interface_name, {"network.interface_name", "", Scope::Global, Apply::NextGame}),
        Bind(&Network::airplane_mode, {"network.airplane_mode", true, Scope::PerGame, Apply::Now}),
        Bind(&Network::lan_play, {"network.lan_play", false, Scope::Global, Apply::NextGame}),
        Bind(&Network::redirect, {"network.redirect", false, Scope::Global, Apply::NextGame}),
        Bind(&Network::hosts, {"network.hosts", "", Scope::Global, Apply::NextGame}),
        Bind(&Network::server, {"network.server", "", Scope::Global, Apply::NextGame}),
        Bind(&Network::certificate_authority,
             {"network.certificate_authority", "", Scope::Global, Apply::NextGame}),
        Bind(&Network::loopback_only, {"network.loopback_only", true, Scope::Global, Apply::NextGame}),
    };
};

struct Nextendo {
    bool enabled;
    bool sync_profile;
    std::string server_ip;
    std::string nat_ip;
    std::string client_id;
    std::string kept_accounts;

    static constexpr std::tuple kSettings{
        Bind(&Nextendo::enabled, {"nextendo.enabled", false, Scope::Global, Apply::NextGame}),
        Bind(&Nextendo::sync_profile, {"nextendo.sync_profile", false, Scope::Global, Apply::NextGame}),
        Bind(&Nextendo::server_ip, {"nextendo.server_ip", "", Scope::Global, Apply::NextGame}),
        Bind(&Nextendo::nat_ip, {"nextendo.nat_ip", "", Scope::Global, Apply::NextGame}),
        Bind(&Nextendo::client_id, {"nextendo.client_id", "", Scope::Global, Apply::NextGame}),
        Bind(&Nextendo::kept_accounts, {"nextendo.kept_accounts", "", Scope::Global, Apply::NextGame}),
    };
};

struct Services {
    std::string api_url;
    std::string username;
    bool discord_presence;
    std::string mod_store_url;
    bool automatic_artwork;

    static constexpr std::tuple kSettings{
        Bind(&Services::api_url, {"services.api_url", "", Scope::Global, Apply::Now}),
        Bind(&Services::username, {"services.username", "", Scope::Global, Apply::Now}),
        Bind(&Services::discord_presence, {"services.discord_presence", false, Scope::Global, Apply::Now}),
        Bind(&Services::mod_store_url, {"services.mod_store_url", "", Scope::Global, Apply::Now}),
        Bind(&Services::automatic_artwork, {"services.automatic_artwork", false, Scope::Global, Apply::Now}),
    };
};

struct Window {
    bool single;
    bool fullscreen;
    bool preserve_window_size;
    bool show_filter_bar;
    bool show_status_bar;
    bool show_menu_bar;
    bool system_title_bar;
    i32 background_tone;
    bool big_picture;
    bool boot_animation;
    StopPrompt confirm_stop;
    bool pause_in_background;
    bool mute_in_background;
    bool hide_inactive_mouse;
    bool show_console;

    static constexpr std::tuple kSettings{
        Bind(&Window::single, {"window.single", true, Scope::Global, Apply::Restart}),
        Bind(&Window::fullscreen, {"window.fullscreen", false, Scope::Global, Apply::Now}),
        Bind(&Window::preserve_window_size, {"window.preserve_window_size", true, Scope::Global, Apply::Now}),
        Bind(&Window::show_filter_bar, {"window.show_filter_bar", true, Scope::Global, Apply::Now}),
        Bind(&Window::show_status_bar, {"window.show_status_bar", true, Scope::Global, Apply::Now}),
        Bind(&Window::show_menu_bar, {"window.show_menu_bar", false, Scope::Global, Apply::Now}),
        Bind(&Window::system_title_bar, {"window.system_title_bar", false, Scope::Global, Apply::Restart}),
        Bind(&Window::background_tone, {"window.background_tone", 0, -25, 100, Scope::Global, Apply::Now}),
        Bind(&Window::big_picture, {"window.big_picture", false, Scope::Global, Apply::Now}),
        Bind(&Window::boot_animation, {"window.boot_animation", true, Scope::Global, Apply::Now}),
        Bind(&Window::confirm_stop,
             {"window.confirm_stop", StopPrompt::Always, kStopPromptNames, Scope::PerGame, Apply::Now}),
        Bind(&Window::pause_in_background, {"window.pause_in_background", false, Scope::Global, Apply::Now}),
        Bind(&Window::mute_in_background, {"window.mute_in_background", false, Scope::Global, Apply::Now}),
        Bind(&Window::hide_inactive_mouse, {"window.hide_inactive_mouse", true, Scope::Global, Apply::Now}),
        Bind(&Window::show_console, {"window.show_console", false, Scope::Global, Apply::Restart}),
    };
};

struct Desktop {
    std::string language;
    bool show_low_ram_warning;
    bool show_shader_toast;
    bool select_user_on_boot;
    bool show_fullscreen_hint;
    bool game_mode;
    bool screenshot_save_as;
    i32 screenshot_height;
    bool firmware_warning;
    bool performance_overlay;

    static constexpr std::tuple kSettings{
        Bind(&Desktop::language, {"desktop.language", "auto", Scope::Global, Apply::Restart}),
        Bind(&Desktop::show_low_ram_warning,
             {"desktop.show_low_ram_warning", true, Scope::Global, Apply::Now}),
        Bind(&Desktop::show_shader_toast, {"desktop.show_shader_toast", true, Scope::Global, Apply::Now}),
        Bind(&Desktop::select_user_on_boot,
             {"desktop.select_user_on_boot", false, Scope::Global, Apply::NextGame}),
        Bind(&Desktop::show_fullscreen_hint,
             {"desktop.show_fullscreen_hint", true, Scope::Global, Apply::Now}),
        Bind(&Desktop::game_mode, {"desktop.game_mode", true, Scope::PerGame, Apply::NextGame}),
        Bind(&Desktop::screenshot_save_as, {"desktop.screenshot_save_as", false, Scope::Global, Apply::Now}),
        Bind(&Desktop::screenshot_height,
             {"desktop.screenshot_height", 0, 0, 16384, Scope::Global, Apply::Now}),
        Bind(&Desktop::firmware_warning, {"desktop.firmware_warning", true, Scope::Global, Apply::Now}),
        Bind(&Desktop::performance_overlay,
             {"desktop.performance_overlay", false, Scope::PerGame, Apply::Now}),
    };
};

struct Updates {
    bool automatic;
    Channel channel;
    std::string skipped_tag;
    i64 remind_at;

    static constexpr std::tuple kSettings{
        Bind(&Updates::automatic, {"updates.automatic", true, Scope::Global, Apply::Now}),
        Bind(&Updates::channel,
             {"updates.channel", Channel::Unset, kChannelNames, Scope::Global, Apply::Now}),
        Bind(&Updates::skipped_tag, {"updates.skipped_tag", "", Scope::Global, Apply::Now}),
        Bind(&Updates::remind_at, {"updates.remind_at", 0, 0, kMaxTime, Scope::Global, Apply::Now}),
    };
};

struct History {
    bool first_launch;
    bool first_start;
    i64 last_seen_release;
    i64 callout_flags;
    std::string recommendation_backup;

    static constexpr std::tuple kSettings{
        Bind(&History::first_launch, {"history.first_launch", true, Scope::Global, Apply::Now}),
        Bind(&History::first_start, {"history.first_start", true, Scope::Global, Apply::Now}),
        Bind(&History::last_seen_release,
             {"history.last_seen_release", 0, 0, 4294967295, Scope::Global, Apply::Now}),
        Bind(&History::callout_flags, {"history.callout_flags", 0, 0, 4294967295, Scope::Global, Apply::Now}),
        Bind(&History::recommendation_backup,
             {"history.recommendation_backup", "", Scope::Global, Apply::Now}),
    };
};

struct Multiplayer {
    std::string nickname;
    std::string filter;
    bool owned_only;
    bool hide_empty;
    bool hide_full;
    std::string address;
    i32 port;
    std::string room_nickname;
    std::string room_name;
    i32 max_players;
    i32 room_port;
    Visibility visibility;
    std::string game_id;
    std::string room_description;

    static constexpr std::tuple kSettings{
        Bind(&Multiplayer::nickname, {"multiplayer.nickname", "", Scope::Global, Apply::Now}),
        Bind(&Multiplayer::filter, {"multiplayer.filter", "", Scope::Global, Apply::Now}),
        Bind(&Multiplayer::owned_only, {"multiplayer.owned_only", false, Scope::Global, Apply::Now}),
        Bind(&Multiplayer::hide_empty, {"multiplayer.hide_empty", false, Scope::Global, Apply::Now}),
        Bind(&Multiplayer::hide_full, {"multiplayer.hide_full", false, Scope::Global, Apply::Now}),
        Bind(&Multiplayer::address, {"multiplayer.address", "", Scope::Global, Apply::Now}),
        Bind(&Multiplayer::port, {"multiplayer.port", 24872, 1, 65535, Scope::Global, Apply::Now}),
        Bind(&Multiplayer::room_nickname, {"multiplayer.room_nickname", "", Scope::Global, Apply::Now}),
        Bind(&Multiplayer::room_name, {"multiplayer.room_name", "", Scope::Global, Apply::Now}),
        Bind(&Multiplayer::max_players, {"multiplayer.max_players", 8, 1, 8, Scope::Global, Apply::Now}),
        Bind(&Multiplayer::room_port, {"multiplayer.room_port", 24872, 1, 65535, Scope::Global, Apply::Now}),
        Bind(&Multiplayer::visibility,
             {"multiplayer.visibility", Visibility::Public, kVisibilityNames, Scope::Global, Apply::Now}),
        Bind(&Multiplayer::game_id, {"multiplayer.game_id", "", Scope::Global, Apply::Now}),
        Bind(&Multiplayer::room_description, {"multiplayer.room_description", "", Scope::Global, Apply::Now}),
    };
};

struct Library {
    bool show_add_ons;
    i32 icon_size;
    i32 cover_size;
    i32 folder_icon_size;
    i32 first_row;
    i32 second_row;
    View view;
    bool show_name;
    i32 banner_height;
    bool show_banner;
    bool show_console_badges;
    bool cache;
    bool favorites_expanded;
    bool show_size;
    bool show_types;
    bool show_play_time;

    static constexpr std::tuple kSettings{
        Bind(&Library::show_add_ons, {"library.show_add_ons", true, Scope::Global, Apply::Now}),
        Bind(&Library::icon_size, {"library.icon_size", 513, 0, 513, Scope::Global, Apply::Now}),
        Bind(&Library::cover_size, {"library.cover_size", 513, 0, 513, Scope::Global, Apply::Now}),
        Bind(&Library::folder_icon_size, {"library.folder_icon_size", 48, 8, 512, Scope::Global, Apply::Now}),
        Bind(&Library::first_row, {"library.first_row", 3, 0, 3, Scope::Global, Apply::Now}),
        Bind(&Library::second_row, {"library.second_row", 2, 0, 4, Scope::Global, Apply::Now}),
        Bind(&Library::view, {"library.view", View::Grid, kViewNames, Scope::Global, Apply::Now}),
        Bind(&Library::show_name, {"library.show_name", false, Scope::Global, Apply::Now}),
        Bind(&Library::banner_height, {"library.banner_height", 0, 0, 1024, Scope::Global, Apply::Now}),
        Bind(&Library::show_banner, {"library.show_banner", true, Scope::Global, Apply::Now}),
        Bind(&Library::show_console_badges, {"library.show_console_badges", true, Scope::Global, Apply::Now}),
        Bind(&Library::cache, {"library.cache", true, Scope::Global, Apply::Now}),
        Bind(&Library::favorites_expanded, {"library.favorites_expanded", true, Scope::Global, Apply::Now}),
        Bind(&Library::show_size, {"library.show_size", true, Scope::Global, Apply::Now}),
        Bind(&Library::show_types, {"library.show_types", true, Scope::Global, Apply::Now}),
        Bind(&Library::show_play_time, {"library.show_play_time", true, Scope::Global, Apply::Now}),
    };
};

using AllSettings = SettingValues<Applets, Audio, Core, System, Display, Graphics, Post, FrameGeneration,
                                  Controllers, Mouse, Input, Tas, Storage, Debug, Logging, Network, Nextendo,
                                  Services, Window, Desktop, Updates, History, Multiplayer, Library>;

} // namespace lichii::settings
