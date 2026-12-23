#include "session/c11.test.h"

#include <array>
#include <span>

#include <catch2/catch_test_macros.hpp>

#include "session/message.hpp"

using namespace lichii;
using namespace lichii::session;

TEST_CASE("a message written in C decodes in C++") {
    std::array<u8, 32> buffer{};
    const size_t size = WriteKeyInputInC(buffer.data(), buffer.size(), 0x28, 1);
    CHECK((DecodeToEmulator(std::span{buffer}.first(size)) ==
           ToEmulator{KeyInput{.usage = 0x28, .down = true}}));
}

TEST_CASE("a message encoded in C++ can be read in C") {
    const auto bytes = Encode(ToFrontend{Toast{ToastLevel::Info, "hello"}});
    REQUIRE(bytes);
    CHECK(ReadTypeInC(bytes->data(), bytes->size()) == LX_MESSAGE_TOAST);
}
