#include "os/ipc/wire.hpp"

#include <algorithm>
#include <cstring>

#include <catch2/catch_test_macros.hpp>

#include "os/kernel/kernel.results.hpp"

namespace lichii::os::ipc {
namespace {

using Words = std::array<u32, kServerMessageSize / 4>;

std::span<u8> BytesOf(Words& words) {
    return {reinterpret_cast<u8*>(words.data()), sizeof(words)};
}

TEST_CASE("HIPC checks the special header, descriptors, data words and receive list before reading them") {
    Words words{0x11110004, 0x80000C01, 3,  0, 0,  0xDEAD, 0x1234F0C3, 4,  8,  9,
                0x12000002, 10,         11, 0, 12, 13,     0,          14, 15, 0x00100001};
    const auto bytes = BytesOf(words);
    for (std::size_t n = 0; n < 80; ++n) {
        CHECK_FALSE(ReadMessage(bytes.first(n)));
    }
    const auto read = ReadMessage(bytes.first(80));
    REQUIRE(read);
    CHECK(read->has_process_id);
    REQUIRE(read->copy_handles.size() == 1);
    CHECK(read->copy_handles[0] == 0xDEAD);
    CHECK(read->pointer[0].address == 0x3F00000004);
    CHECK(read->pointer[0].size == 0x1234);
    CHECK(read->pointer[0].attribute == 3);
    CHECK(read->send[0].size == 0x200000008);
    CHECK(read->send[0].address == 0x100000009);
    CHECK(read->send[0].attribute == 2);
    CHECK(read->receive[0].address == 11);
    CHECK(read->exchange[0].address == 13);
    CHECK(read->data.front() == 14);
    CHECK(read->receive_list[0].address == 0x10000000F);
    CHECK(read->receive_list[0].size == 16);
    words[1] |= 4 << 20;
    CHECK(ReadMessage(bytes).error() == result::svc::kInvalidCombination);
    words = {4, 0x80000000, 1 << 5};
    CHECK(ReadMessage(bytes).error() == result::svc::kInvalidCombination);
    words = {4, 63 | (1 << 20)};
    CHECK(ReadMessage(bytes).error() == result::svc::kMessageTooLarge);
}

TEST_CASE("CMIF domain uses its own token and bounds object ids by the declared payload") {
    Words words{6, 14, 0, 0, 0x00140101, 7, 0, 123, 0x49434653, 1, 44, 456, 99, 8};
    const auto bytes = BytesOf(words);
    const auto domain = ReadDomain(ReadMessage(bytes).value());
    REQUIRE(domain);
    REQUIRE(domain->request);
    CHECK(domain->object_id == 7);
    CHECK(domain->request->command == 44);
    CHECK(domain->request->token == 123);
    CHECK(domain->request->raw.size() == 4);
    CHECK(domain->request->object_ids[0] == 8);
    words[1] = 13;
    CHECK(ReadDomain(ReadMessage(bytes).value())->request.error() == result::sf::kInvalidCmifHeaderSize);
    words[4] = 2;
    CHECK(ReadDomain(ReadMessage(bytes).value())->closes);
    words[1] = 7;
    CHECK(ReadCmif(ReadMessage(bytes).value()).error() == result::sf::kInvalidCmifHeaderSize);
}

TEST_CASE("reply builders count words, drop error outputs and never partly write a short buffer") {
    Words words{};
    words.fill(0xDEADBEEF);
    const auto bytes = BytesOf(words);
    const std::array<u32, 1> copy{9}, move{11}, ids{42};
    const std::array<u8, 3> data{1, 2, 3};
    Reply reply{kSuccess, data, copy, move};
    CHECK_FALSE(WriteDomainReply(bytes.first(71), 77, reply, ids));
    CHECK(std::ranges::all_of(words, [](u32 value) { return value == 0xDEADBEEF; }));
    REQUIRE(WriteDomainReply(bytes, 77, reply, ids));
    CHECK(words == Words{0, 0x8000000E, 34, 9, 11, 0, 0, 0, 1, 0, 0, 0, 0x4F434653, 0, 0, 77, 0x030201, 42});
    REQUIRE(WriteTipcReply(bytes, 19, reply));
    CHECK(words == Words{19, 0x80000002, 34, 9, 11, 0, 0x030201});
    reply.result = result::sf::kUnknownMethodId;
    REQUIRE(WriteCmifReply(bytes, 88, reply));
    CHECK(words == Words{0, 8, 0, 0, 0x4F434653, 0, reply.result.raw, 88});
}

TEST_CASE("CMIF capacity includes all declared data words, even after the payload") {
    Words words{};
    const auto bytes = BytesOf(words);
    const std::array<u8, 216> raw{};
    REQUIRE(WriteCmifReply(bytes, 0, {kSuccess, raw}));
    REQUIRE(ReadMessage(bytes));
    CHECK_FALSE(WriteCmifReply(bytes.first(255), 0, {kSuccess, raw}));

    const auto data = std::span{raw};
    REQUIRE(WriteDomainReply(bytes, 0, {kSuccess, data.first(200)}, {}));
    REQUIRE(ReadMessage(bytes));
    const auto previous = words;
    CHECK_FALSE(WriteDomainReply(bytes, 0, {kSuccess, data.first(208)}, {}));
    CHECK(words == previous);

    const std::array<u32, 1> copy{7};
    REQUIRE(WriteDomainReply(bytes, 0, {kSuccess, data.first(192), copy}, {}));
    REQUIRE(ReadMessage(bytes));
    CHECK_FALSE(WriteDomainReply(bytes, 0, {kSuccess, data.first(193), copy}, {}));
}

} // namespace
} // namespace lichii::os::ipc
