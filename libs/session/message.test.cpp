#include "session/message.hpp"

#include <limits>
#include <set>
#include <utility>

#include <catch2/catch_test_macros.hpp>

using namespace lichii;
using namespace lichii::session;

namespace {

const UserId kUser{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

const std::vector<ToEmulator> kToEmulator{
    Boot{"/games/a game.nsp", 0x0123456789abcdef, kUser},
    Pause{},
    Resume{},
    Stop{},
    SetSetting{"audio.volume", "80"},
    SetSurface{LX_SURFACE_X11, 1920, 1080, 1.5f, 0x4400001},
    AppletAnswer{1, AppletCancelled{}},
    AppletAnswer{2, KeyboardAnswer{"\xe3\x83\xaa\xe3\x83\x81"}},
    AppletAnswer{3, ControllerAnswer{4}},
    AppletAnswer{4, UserAnswer{kUser}},
    AppletAnswer{5, ErrorAnswer{}},
    TouchInput{7, TouchPhase::Move, 0.25f, 1.0f},
    KeyInput{0x28, true},
    DebugRequest{9, R"({"method":"status"})"},
};

const std::vector<ToFrontend> kToFrontend{
    State{SessionState::Running},
    Progress{ProgressStage::Shaders, 10, 0},
    AppletRequest{1, KeyboardRequest{"Name", "sub", "guide", "Link", 1, 8, false, true}},
    AppletRequest{2, ControllerRequest{1, 4, 0x1f}},
    AppletRequest{3, UserRequest{}},
    AppletRequest{4, ErrorRequest{"2002-0001", "message", "details"}},
    FrameStats{59.9f, 120.0f, 1.0f, 16.7f, 18.0f, 9.5f, 3},
    Toast{ToastLevel::Warning, "text"},
    SessionSnapshot{
        .title_id = 1,
        .title_name = "name",
        .title_version = "1.0.1",
        .build_ids = {"aa", "bb"},
        .add_ons = {"update"},
        .lichii_version = "0.1.0",
        .os = "os",
        .cpu = "cpu",
        .memory_bytes = 1ull << 34,
        .gpu = "gpu",
        .gpu_driver = "driver",
        .played_ms = 60'000,
        .settings = {{"audio.volume", "80"}},
        .unimplemented = {{"nn::test::IService::First", 3}},
    },
    Fatal{FatalKind::DeviceLost, "message", ""},
    DebugReply{9, "{}", {0, 255, 1}},
};

std::vector<u8> MustEncode(const auto& message) {
    auto bytes = Encode(message);
    REQUIRE(bytes);
    return *std::move(bytes);
}

std::vector<u8> Raw(LxMessageType type, std::vector<u8> body) {
    std::vector<u8> bytes{
        static_cast<u8>(8 + body.size()), 0, 0, 0, LX_API_VERSION, 0, static_cast<u8>(type), 0};
    bytes.insert(bytes.end(), body.begin(), body.end());
    return bytes;
}

template <class T>
std::set<LxMessageType> Types(const std::vector<T>& messages) {
    std::set<LxMessageType> types;
    for (const auto& message : messages) {
        types.insert(message.visit([](const auto& body) { return body.kType; }));
    }
    return types;
}

} // namespace

TEST_CASE("every message survives a round trip") {
    // A new message without an example here fails.
    CHECK(Types(kToEmulator).size() == std::variant_size_v<ToEmulator>);
    CHECK(Types(kToFrontend).size() == std::variant_size_v<ToFrontend>);

    for (const auto& message : kToEmulator) {
        CHECK((DecodeToEmulator(MustEncode(message)) == message));
    }
    for (const auto& message : kToFrontend) {
        CHECK((DecodeToFrontend(MustEncode(message)) == message));
    }
}

TEST_CASE("the bytes on the wire are fixed") {
    CHECK(MustEncode(ToEmulator{Stop{}}) == std::vector<u8>{8, 0, 0, 0, 1, 0, 4, 0});
    CHECK(MustEncode(ToEmulator{SetSetting{"ab", "1"}}) ==
          std::vector<u8>{19, 0, 0, 0, 1, 0, 5, 0, 2, 0, 0, 0, 'a', 'b', 1, 0, 0, 0, '1'});
    CHECK(MustEncode(ToEmulator{AppletAnswer{258, ControllerAnswer{4}}}) ==
          std::vector<u8>{14, 0, 0, 0, 1, 0, 7, 0, 2, 1, 0, 0, 2, 4});
    CHECK(MustEncode(ToEmulator{TouchInput{1, TouchPhase::Up, 1.0f, 0.0f}}) ==
          std::vector<u8>{21, 0, 0, 0, 1, 0, 8, 0, 1, 0, 0, 0, 2, 0, 0, 0x80, 0x3f, 0, 0, 0, 0});
}

TEST_CASE("a message cut short anywhere is refused") {
    for (const auto& message : kToFrontend) {
        const auto bytes = MustEncode(message);
        for (size_t size = 0; size < bytes.size(); ++size) {
            CHECK(
                (DecodeToFrontend(std::span{bytes}.first(size)) == std::unexpected{MessageError::WrongSize}));

            // The same, with a header that admits the shorter size.
            if (size >= sizeof(LxMessageHeader)) {
                std::vector<u8> honest{bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size)};
                honest[0] = static_cast<u8>(size);
                honest[1] = static_cast<u8>(size >> 8);
                CHECK_FALSE(DecodeToFrontend(honest).has_value());
            }
        }
    }
}

TEST_CASE("a message with extra bytes is refused") {
    auto bytes = MustEncode(ToEmulator{Pause{}});
    bytes.push_back(0);
    CHECK((DecodeToEmulator(bytes) == std::unexpected{MessageError::WrongSize}));
    CHECK((DecodeToEmulator(Raw(LX_MESSAGE_PAUSE, {0})) == std::unexpected{MessageError::WrongSize}));
}

TEST_CASE("a message of another version is refused before anything else") {
    auto bytes = MustEncode(ToEmulator{Pause{}});
    bytes[4] = LX_API_VERSION + 1;
    bytes[6] = 0xff;
    CHECK((DecodeToEmulator(bytes) == std::unexpected{MessageError::WrongVersion}));
}

TEST_CASE("a message for the other side or of an unknown type is refused") {
    CHECK((DecodeToEmulator(MustEncode(kToFrontend.front())) == std::unexpected{MessageError::WrongType}));
    CHECK((DecodeToFrontend(MustEncode(kToEmulator.front())) == std::unexpected{MessageError::WrongType}));
    CHECK((DecodeToEmulator(Raw(0, {})) == std::unexpected{MessageError::WrongType}));
}

TEST_CASE("a value outside its range is refused") {
    const auto bad = std::unexpected{MessageError::BadValue};
    CHECK((DecodeToEmulator(Raw(LX_MESSAGE_KEY_INPUT, {0x28, 0, 2})) == bad));
    CHECK((DecodeToEmulator(Raw(LX_MESSAGE_APPLET_ANSWER, {1, 0, 0, 0, 5})) == bad));
    CHECK((DecodeToFrontend(Raw(LX_MESSAGE_STATE, {6})) == bad));

    const float infinity = std::numeric_limits<float>::infinity();
    for (const float outside : {infinity, -0.5f, 1.5f}) {
        CHECK((DecodeToEmulator(MustEncode(ToEmulator{TouchInput{0, TouchPhase::Down, outside, 0}})) == bad));
        CHECK((DecodeToEmulator(MustEncode(ToEmulator{TouchInput{0, TouchPhase::Down, 0, outside}})) == bad));
    }
    CHECK((DecodeToEmulator(
               MustEncode(ToEmulator{SetSurface{LX_SURFACE_SHARED_IMAGES + 1, 1, 1, 1.0f, 0}})) == bad));
    CHECK((DecodeToEmulator(MustEncode(ToEmulator{SetSurface{LX_SURFACE_SHARED_IMAGES, 1, 1, 0.0f, 0}})) ==
           bad));
    CHECK((DecodeToEmulator(MustEncode(ToEmulator{SetSurface{}})) != bad));
}

TEST_CASE("a count larger than the message is refused without allocating for it") {
    const auto wrong_size = std::unexpected{MessageError::WrongSize};
    CHECK((DecodeToFrontend(Raw(LX_MESSAGE_TOAST, {0, 0xff, 0xff, 0xff, 0xff})) == wrong_size));
    CHECK((DecodeToFrontend(Raw(LX_MESSAGE_DEBUG_REPLY, {0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff})) ==
           wrong_size));

    std::vector<u8> snapshot(8 + 4 + 4, 0);
    snapshot.insert(snapshot.end(), {0xff, 0xff, 0xff, 0xff});
    CHECK((DecodeToFrontend(Raw(LX_MESSAGE_SESSION_SNAPSHOT, snapshot)) == wrong_size));
}

TEST_CASE("a message longer than the limit is refused on both sides") {
    const DebugReply reply{0, "", std::vector<u8>(LX_MAX_MESSAGE_SIZE)};
    CHECK((Encode(ToFrontend{reply}) == std::unexpected{MessageError::WrongSize}));
    CHECK((MessageSize(std::array<u8, 8>{1, 0, 0, 4, LX_API_VERSION, 0, 108, 0}) ==
           std::unexpected{MessageError::WrongSize}));
}

TEST_CASE("a stream reader learns the size from the header") {
    const auto bytes = MustEncode(ToEmulator{SetSetting{"ab", "1"}});
    CHECK((MessageSize(std::span{bytes}.first<sizeof(LxMessageHeader)>()) == bytes.size()));
    CHECK((MessageSize(std::array<u8, 8>{7, 0, 0, 0, LX_API_VERSION, 0, 4, 0}) ==
           std::unexpected{MessageError::WrongSize}));
}
