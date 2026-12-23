// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 Lichii contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "os/fs/container/container.hpp"
#include "os/fs/container/bktr.hpp"
#include "os/fs/container/nup.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#include <catch2/catch_test_macros.hpp>
#include <picosha2.h>
#include <zstd.h>

namespace lichii::os::fs::container {
namespace {

using Buffer = std::vector<u8>;

void Put(Buffer& image, std::size_t at, u64 value, std::size_t width = 4) {
    for (std::size_t i = 0; i < width; ++i) {
        image.at(at + i) = static_cast<u8>(value >> (8 * i));
    }
}

void Text(Buffer& image, std::size_t at, std::string_view value) {
    std::memcpy(&image.at(at), value.data(), value.size());
}

void Digest(Buffer& image, std::size_t at, Bytes data) {
    picosha2::hash256(data, image.data() + at, image.data() + at + 32);
}

Buffer Pack(std::string_view name, Bytes body, bool hashed = false) {
    const std::size_t pool = hashed ? 80 : 40;
    Buffer image(pool + name.size() + 1);
    Text(image, 0, hashed ? "HFS0" : "PFS0");
    Put(image, 4, 1);
    Put(image, 8, name.size() + 1);
    Put(image, 24, body.size(), 8);
    Text(image, pool, name);
    if (hashed) {
        Put(image, 36, body.size());
        Digest(image, 48, body);
    }
    image.insert(image.end(), body.begin(), body.end());
    return image;
}

Buffer MakeNca(Bytes body) {
    Buffer image(0x4000);
    Text(image, 0x200, "NCA3");
    Put(image, 0x208, image.size() + body.size(), 8);
    Put(image, 0x210, 42, 8);
    Put(image, 0x240, 32);
    Put(image, 0x244, 32 + body.size() / 512);
    Put(image, 0x400, 2, 2);
    image[0x402] = 1;
    image[0x403] = 1;
    image[0x404] = 1;
    Digest(image, 0x280, Bytes{image}.subspan(0x400, 512));
    image.insert(image.end(), body.begin(), body.end());
    return image;
}

Buffer Compress(Bytes data) {
    Buffer stored(ZSTD_compressBound(data.size()));
    const auto written = ZSTD_compress(stored.data(), stored.size(), data.data(), data.size(), 3);
    REQUIRE_FALSE(ZSTD_isError(written));
    stored.resize(written);
    return stored;
}

Buffer MakeNcz(Bytes archive, bool blocks) {
    const auto body = archive.subspan(0x4000);
    Buffer image(0x4050);
    std::ranges::copy(archive.first(0x4000), image.begin());
    Text(image, 0x4000, "NCZSECTN");
    Put(image, 0x4008, 1, 8);
    Put(image, 0x4010, 0x4000, 8);
    Put(image, 0x4018, body.size(), 8);
    Put(image, 0x4020, 1, 8);
    if (blocks) {
        image.resize(0x4070);
        Text(image, 0x4050, "NCZBLOCK");
        image[0x4058] = 2;
        image[0x4059] = 1;
        image[0x405b] = 14;
        Put(image, 0x405c, 2);
        Put(image, 0x4060, body.size(), 8);
        const auto first = Compress(body.first(0x4000));
        const auto final = body.subspan(0x4000);
        Put(image, 0x4068, first.size());
        Put(image, 0x406c, final.size());
        image.insert(image.end(), first.begin(), first.end());
        image.insert(image.end(), final.begin(), final.end());
    } else {
        const auto compressed = Compress(body);
        image.insert(image.end(), compressed.begin(), compressed.end());
    }
    return image;
}

TEST_CASE("Solid NCZ and NCZBLOCK with a short stored block reconstruct the entire plain NCA") {
    Buffer body(0x4200, 33);
    for (std::size_t i = 0x4000; i < body.size(); ++i) {
        body[i] = static_cast<u8>(i);
    }
    const auto archive = MakeNca(body);
    Buffer output(archive.size());
    for (bool blocks : {false, true}) {
        auto image = MakeNcz(archive, blocks);
        std::ranges::fill(output, 0);
        REQUIRE((NczSize(image) == archive.size()));
        auto decoded = DecodeNcz(image, output);
        REQUIRE(decoded);
        CHECK(output == archive);
        CHECK(std::ranges::equal(decoded->sections.front().data, body));
        CHECK_FALSE(DecodeNcz(image, std::span{output}.subspan(1)));
        image.push_back(0);
        CHECK_FALSE(DecodeNcz(image, output));
        image.resize(image.size() - 2);
        CHECK_FALSE(DecodeNcz(image, output));
    }
}

TEST_CASE("NCZ rejects protected records before decoding and bounds both tables") {
    const auto archive = MakeNca(Buffer(0x4200));
    Buffer output(archive.size(), 77);
    const auto plain = MakeNcz(archive, true);
    for (std::size_t at : {0x404U, 0x4020U, 0x4028U}) {
        auto image = plain;
        image[at] = 3;
        CHECK((DecodeNcz(image, output) == std::unexpected(ContainerError::ProtectedOrOpaque)));
        CHECK(std::ranges::all_of(output, [](auto byte) { return byte == 77; }));
    }
    for (std::size_t at : {0x4008U, 0x4010U, 0x4018U, 0x405bU, 0x405cU, 0x4060U, 0x4068U, 0x406cU}) {
        CAPTURE(at);
        auto image = plain;
        Put(image, at, ~u32{0});
        CHECK_FALSE(DecodeNcz(image, output));
    }
    auto image = plain;
    image[0x4070] ^= 1;
    CHECK((DecodeNcz(image, output) == std::unexpected(ContainerError::Compression)));
}

constexpr std::size_t kToc = 128;
constexpr std::size_t kPackage = kToc + 48;
constexpr std::size_t kDir = kPackage + 2 * 64;
constexpr std::size_t kFile = kDir + 3 * 24;
constexpr std::size_t kChild = kFile + 3 * 80;
constexpr std::size_t kPool = kChild + 4 * 4;
constexpr std::size_t kBlob = 672;

void Seal(Buffer& image) {
    Digest(image, 24, Bytes{image}.subspan(kToc, kBlob - kToc));
}

Buffer MakeNup(Bytes main) {
    auto stored = Compress(main);
    const Buffer raw{'a', 'b', 'c'};
    Buffer image(kBlob + 16);
    Text(image, 0, "NUP\1");
    Put(image, 4, 128, 2);
    Put(image, 6, 1, 2);
    Put(image, 8, kToc, 8);
    Put(image, 16, kBlob - kToc, 8);
    Put(image, 56, kBlob, 8);
    Put(image, 72, 2);
    Text(image, kToc, "TOC\1");
    Put(image, kToc + 4, 2);
    Put(image, kToc + 8, 3, 8);
    Put(image, kToc + 16, 3, 8);
    Put(image, kToc + 24, kPool - kToc, 8);
    Put(image, kToc + 32, 17, 8);
    Text(image, kPool, "exefsmainrawempty");
    Put(image, kPackage, 17, 8);
    Put(image, kPackage + 12, 1);
    Put(image, kPackage + 16, ~u32{0});
    Put(image, kPackage + 64, 18, 8);
    Put(image, kPackage + 72, 2);
    Put(image, kPackage + 76, ~u32{0});
    Put(image, kPackage + 80, ~u32{0});
    Put(image, kPackage + 84, 3);
    image[kPackage + 88] = 1;
    image[kPackage + 89] = 1;
    Put(image, kDir + 12, 2);
    Put(image, kDir + 28, 5);
    Put(image, kDir + 32, 2);
    Put(image, kDir + 36, 1);
    Put(image, kDir + 56, 3);
    Put(image, kDir + 60, 1);
    Put(image, kChild, 1);
    Put(image, kChild + 4, 4);
    Put(image, kChild + 8, 3);
    Put(image, kChild + 12, 5);
    Put(image, kFile, 5);
    Put(image, kFile + 4, 4);
    Put(image, kFile + 8, main.size(), 8);
    Put(image, kFile + 16, kBlob + 16, 8);
    Put(image, kFile + 24, stored.size(), 8);
    Digest(image, kFile + 32, main);
    image[kFile + 64] = 1;
    Put(image, kFile + 80, 9);
    Put(image, kFile + 84, 3);
    Put(image, kFile + 88, 3, 8);
    Put(image, kFile + 96, kBlob, 8);
    Put(image, kFile + 104, 3, 8);
    Digest(image, kFile + 112, raw);
    Put(image, kFile + 160, 12);
    Put(image, kFile + 164, 5);
    Digest(image, kFile + 192, Bytes{});
    std::ranges::copy(raw, image.data() + kBlob);
    image.insert(image.end(), stored.begin(), stored.end());
    const auto meta = image.size();
    Put(image, kPackage + 32, meta, 8);
    Put(image, kPackage + 40, 12);
    image.resize(meta + 12);
    Put(image, meta, 5, 2);
    Put(image, meta + 4, 4);
    Text(image, meta + 8, "Test");
    Put(image, 64, image.size(), 8);
    Seal(image);
    return image;
}

TEST_CASE("NUP v1 reads raw, empty and Zstandard members and preserves package TLVs") {
    Buffer main(150000);
    for (std::size_t i = 0; i < main.size(); ++i) {
        main[i] = static_cast<u8>(i);
    }
    auto image = MakeNup(main);
    const auto nup = OpenNup(image);
    REQUIRE(nup);
    REQUIRE(nup->packages.size() == 2);
    const auto& base = nup->packages.front();
    CHECK(base.title_id == 17);
    CHECK(base.kind == PackageKind::Base);
    CHECK_FALSE(base.romfs);
    REQUIRE(base.exefs == 1);
    CHECK(nup->packages.back().standalone_update);
    CHECK(nup->packages.back().version == 3);
    CHECK(nup->packages.back().kind == PackageKind::Update);
    REQUIRE(base.metadata.size() == 1);
    CHECK(base.metadata[0].tag == MetadataTag::TitleName);
    CHECK(std::ranges::equal(base.metadata[0].value, std::string_view{"Test"}));
    const auto& exefs = nup->directories.at(*base.exefs);
    CHECK(exefs.name == "exefs");
    REQUIRE(exefs.files.size() == 1);
    const auto& file = nup->files.at(exefs.files.front());
    CHECK(file.name == "main");
    CHECK(file.codec == Codec::Zstandard);
    Buffer output(main.size());
    REQUIRE(file.Extract(output));
    CHECK(output == main);
    CHECK_FALSE(file.Extract(std::span{output}.first(1)));
    const auto& raw = nup->files.at(nup->directories.at(base.root).files.at(0));
    constexpr std::array<u8, 32> kAbcDigest{0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
                                            0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
                                            0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    CHECK(std::ranges::equal(raw.digest, kAbcDigest));
    std::array<u8, 3> text{};
    REQUIRE(raw.Extract(text));
    CHECK(std::ranges::equal(text, std::string_view{"abc"}));
    REQUIRE(nup->files.at(2).Extract({}));
    image[kBlob] ^= 1;
    CHECK((raw.Extract(text) == std::unexpected(ContainerError::Integrity)));
    image[kBlob + 16] ^= 1;
    CHECK((file.Extract(output) == std::unexpected(ContainerError::Compression)));
    image[kPool] ^= 1;
    CHECK((OpenNup(image) == std::unexpected(ContainerError::Integrity)));
}

TEST_CASE("A valid TOC digest is not enough to accept invalid NUP records") {
    const auto plain = MakeNup(Buffer(128));
    for (const auto at : {kToc + 8, kToc + 24, kPackage + 8, kPackage + 12, kPackage + 32, kDir + 8, kFile,
                          kFile + 16, kFile + 24, kFile + 64, kFile + 88, kChild, plain.size() - 8}) {
        CAPTURE(at);
        auto bad = plain;
        Put(bad, at, 0xffff'fffe);
        Seal(bad);
        CHECK_FALSE(OpenNup(bad));
    }
    auto absent = plain;
    Put(absent, kPackage + 12, ~u32{0});
    Seal(absent);
    REQUIRE(OpenNup(absent));
    CHECK_FALSE(OpenNup(absent)->packages.front().exefs);
    for (u32 child : {0U, 2U, 3U, 4U}) {
        auto bad = plain;
        Put(bad, kChild, child);
        Seal(bad);
        CHECK_FALSE(OpenNup(bad));
    }
    CHECK_FALSE(OpenNup(Bytes{plain}.first(plain.size() - 1)));
}

TEST_CASE("NUP rejects ambiguous trees, overlapping records and oversized decoded lengths") {
    const auto plain = MakeNup(Buffer(128));
    auto bad = plain;
    Put(bad, kPackage + 16, 1);
    Seal(bad);
    CHECK_FALSE(OpenNup(bad));
    bad = plain;
    Put(bad, kFile + 96, kBlob + 16, 8);
    Seal(bad);
    CHECK_FALSE(OpenNup(bad));
    bad = plain;
    Put(bad, kFile + 8, ~u64{0}, 8);
    Seal(bad);
    CHECK((OpenNup(bad) == std::unexpected(ContainerError::Unsupported)));
    bad = plain;
    Text(bad, kPool, "a/b/c");
    Seal(bad);
    CHECK_FALSE(OpenNup(bad));
}

TEST_CASE("PFS0 bounds its string table, body and subreads") {
    const Buffer body{0, 7, 10, 255, 0};
    auto image = Pack("main", body);
    const auto files = OpenNsp(image);
    REQUIRE(files);
    REQUIRE(files->size() == 1);
    CHECK(files->front().name == "main");
    const auto data = files->front().data;
    CHECK(std::ranges::equal(data, body));
    CHECK(Slice(data, data.size(), 0)->empty());
    CHECK_FALSE(Slice(data, data.size(), 1));
    CHECK_FALSE(Slice(data, 1, ~u64{0}));
    CHECK_FALSE(Slice(data, ~u64{0}, 2));
    for (std::size_t n = 0; n < image.size(); ++n) {
        REQUIRE_FALSE(OpenNsp(Bytes{image}.first(n)));
    }
    CHECK_FALSE(OpenNsp(Pack("../escape", body)));
    image[44] = 'x';
    CHECK_FALSE(OpenNsp(image));
    image[44] = 0;
    Put(image, 16, ~u64{0}, 8);
    CHECK_FALSE(OpenNsp(image));
    Put(image, 4, ~u32{0});
    CHECK_FALSE(OpenNsp(image));
}

TEST_CASE("PFS0 keeps file order independent of physical order and rejects conflicting entries") {
    Buffer image(16 + 48 + 4 + 5);
    Text(image, 0, "PFS0");
    Put(image, 4, 2);
    Put(image, 8, 4);
    Put(image, 16, 3, 8);
    Put(image, 24, 2, 8);
    Put(image, 48, 3, 8);
    Put(image, 56, 2);
    Text(image, 64, "a");
    Text(image, 66, "b");
    Text(image, 68, "ABCDE");
    const auto files = OpenNsp(image);
    REQUIRE(files);
    REQUIRE(files->size() == 2);
    CHECK(std::ranges::equal(files->at(0).data, std::string_view{"DE"}));
    CHECK(std::ranges::equal(files->at(1).data, std::string_view{"ABC"}));
    Put(image, 16, 2, 8);
    CHECK_FALSE(OpenNsp(image));
    Put(image, 16, 3, 8);
    Put(image, 56, 0);
    CHECK_FALSE(OpenNsp(image));
}

TEST_CASE("An unsigned XCI exposes its HFS0 partition, archive and nested PFS0 bytes") {
    const Buffer payload{9, 0, 1};
    auto body = Pack("main", payload);
    body.resize(512);
    const auto archive = MakeNca(body);
    const auto child = Pack("a.nca", archive, true);
    const auto root = Pack("normal", child, true);
    const auto root_size = root.size() - child.size();
    Buffer image(0x1000);
    Text(image, 0x100, "HEAD");
    Put(image, 0x110, 17, 8);
    Put(image, 0x130, image.size(), 8);
    Put(image, 0x138, root_size, 8);
    Digest(image, 0x140, Bytes{root}.first(root_size));
    image.insert(image.end(), root.begin(), root.end());
    auto card = OpenXci(image);
    REQUIRE(card);
    CHECK(card->package_id == 17);
    REQUIRE(card->partitions.size() == 1);
    auto& part = card->partitions.front();
    CHECK(part.partition.name == "normal");
    CHECK(std::ranges::equal(part.partition.data, child));
    REQUIRE(part.files.size() == 1);
    CHECK(part.files.front().name == "a.nca");
    CHECK(std::ranges::equal(part.files.front().data, archive));
    auto parsed = OpenNca(part.files.front().data);
    REQUIRE(parsed);
    CHECK(parsed->program_id == 42);
    CHECK(parsed->content == Content::Program);
    REQUIRE(parsed->sections.size() == 1);
    CHECK(parsed->sections.front().type == FileSystem::PartitionFs);
    CHECK(std::ranges::equal(parsed->sections.front().data, body));
    auto files = OpenNsp(parsed->sections.front().data);
    REQUIRE(files);
    REQUIRE(files->size() == 1);
    CHECK(std::ranges::equal(files->front().data, payload));
    image.back() ^= 1;
    CHECK((OpenXci(image) == std::unexpected(ContainerError::Integrity)));
    image.pop_back();
    CHECK_FALSE(OpenXci(image));
    Put(image, 0x130, ~u64{0}, 8);
    CHECK_FALSE(OpenXci(image));
    image[0] = 1;
    CHECK((OpenXci(image) == std::unexpected(ContainerError::ProtectedOrOpaque)));
}

TEST_CASE("NCA rejects opaque, signed, protected, corrupt and overlapping layouts") {
    const auto plain = MakeNca(Buffer(512));
    for (auto pos : {0, 0x200, 0x230, 0x300, 0x404}) {
        auto image = plain;
        image.at(static_cast<std::size_t>(pos)) ^= 1;
        CHECK((OpenNca(image) == std::unexpected(ContainerError::ProtectedOrOpaque)));
    }
    auto image = plain;
    image[0x280] ^= 1;
    CHECK((OpenNca(image) == std::unexpected(ContainerError::Integrity)));
    image = plain;
    Put(image, 0x250, 32);
    Put(image, 0x254, 33);
    CHECK_FALSE(OpenNca(image));
    image = plain;
    Put(image, 0x244, ~u32{0});
    CHECK_FALSE(OpenNca(image));
    CHECK_FALSE(OpenNca(Bytes{plain}.first(0xbff)));
}

TEST_CASE("A plain NCA preserves section slots across gaps") {
    auto image = MakeNca(Buffer(1024, 1));
    Put(image, 0x244, 33);
    Put(image, 0x270, 33);
    Put(image, 0x274, 34);
    Put(image, 0xa00, 2, 2);
    image[0xa03] = image[0xa04] = 1;
    Digest(image, 0x2e0, Bytes{image}.subspan(0xa00, 512));
    image.back() = 7;
    const auto parsed = OpenNca(image);
    REQUIRE(parsed);
    REQUIRE(parsed->sections.size() == 2);
    CHECK(parsed->sections[1].slot == 3);
    CHECK(parsed->sections[1].type == FileSystem::RomFs);
    CHECK(std::ranges::equal(parsed->sections[1].data, Bytes{image}.last(512)));
    image[0xa04] = 3;
    CHECK((OpenNca(image) == std::unexpected(ContainerError::ProtectedOrOpaque)));
}

struct Tree {
    explicit Tree(u32 count) {
        Text(header, 0, "BKTR");
        Put(header, 4, 1);
        Put(header, 8, count);
        const u32 leaves = (count + 817) / 818;
        table.resize(16384 * (leaves + 1));
        Put(table, 4, leaves);
        Put(table, 8, count * 3, 8);
        for (u32 i = 0; i < count; ++i) {
            const u32 bucket = i / 818;
            const u32 leaf = 16384 * (bucket + 1);
            if (i % 818 == 0) {
                const auto entries = std::min(818U, count - i);
                Put(table, 16 + bucket * 8, i * 3, 8);
                Put(table, leaf, bucket);
                Put(table, leaf + 4, entries);
                Put(table, leaf + 8, (i + entries) * 3, 8);
            }
            const auto entry = leaf + 16 + (i % 818) * 20;
            Put(table, entry, i * 3, 8);
            Put(table, entry + 8, i % 2, 8);
            Put(table, entry + 16, i % 2);
            const auto data = i % 2 == 0 ? Bytes{base} : Bytes{patch}.subspan(1);
            expected.insert(expected.end(), data.begin(), data.end());
        }
    }

    Buffer header = Buffer(16);
    Buffer table;
    Buffer base{1, 2, 3};
    Buffer patch{0, 7, 8, 9};
    Buffer expected;
};

TEST_CASE("BKTR reads across base, patch and bucket boundaries at arbitrary offsets") {
    Tree tree(821);
    const auto view = OpenBktr(tree.header, tree.table, tree.base, tree.patch);
    REQUIRE(view);
    REQUIRE(view->Size() == tree.expected.size());
    Buffer whole(view->Size());
    REQUIRE(view->Read(0, whole));
    CHECK(whole == tree.expected);
    for (std::size_t i = 0; i <= whole.size(); ++i) {
        Buffer part(std::min<std::size_t>(17, whole.size() - i));
        REQUIRE(view->Read(i, part));
        REQUIRE(std::ranges::equal(part, Bytes{tree.expected}.subspan(i, part.size())));
    }
    Buffer canary{10, 11};
    CHECK_FALSE(view->Read(view->Size() - 1, canary));
    CHECK_FALSE(view->Read(~u64{0}, canary));
    CHECK_FALSE(view->Read(0, tree.base));
    CHECK(canary == Buffer{10, 11});
}

TEST_CASE("BKTR rejects wrong indices, non-increasing mappings and physical overruns") {
    Tree tree(821);
    for (u32 at : {4U, 8U, 16U, 24U, 16384U, 16388U, 16392U, 16400U, 16408U, 16416U, 32784U}) {
        CAPTURE(at);
        auto bad = tree.table;
        Put(bad, at, ~u32{0});
        CHECK_FALSE(OpenBktr(tree.header, bad, tree.base, tree.patch));
    }
    CHECK_FALSE(OpenBktr(tree.header, tree.table, tree.base, Bytes{tree.patch}.first(3)));
    tree.table.pop_back();
    CHECK_FALSE(OpenBktr(tree.header, tree.table, tree.base, tree.patch));
    Put(tree.header, 8, ~u32{0});
    CHECK((OpenBktr(tree.header, tree.table, tree.base, tree.patch) ==
           std::unexpected(ContainerError::Unsupported)));
}

} // namespace
} // namespace lichii::os::fs::container
