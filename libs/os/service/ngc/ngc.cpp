// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Empty word lists: ScarletNX src/nx/hle/services/misc.c at 3e55ae453d8ce31449e508785bdd5f0dd98e35e5.
#include "os/service/ngc/register.hpp"

#include <cstring>

#include "os/service/ngc/ngc.swipc.hpp"

namespace lichii::os::service::ngc {
namespace {

using nn::ngc::detail::ProfanityFilterOption;

void CopyText(ipc::InBuffer<u8> text, ipc::OutBuffer<u8> output) {
    const auto size = std::min(text.Count(), output.Count());
    if (size != 0) {
        std::memmove(output.Bytes().data(), text.Bytes().data(), size);
    }
}

class FilterService final : public nn::ngc::detail::IService {
public:
    Result GetContentVersion(u32& version) override {
        version = 1;
        return kSuccess;
    }
    Result Check(u32, const ProfanityFilterOption&, ipc::InBuffer<u8>, u32& found) override {
        found = 0;
        return kSuccess;
    }
    Result Mask(u32, const ProfanityFilterOption&, ipc::InBuffer<u8> text, ipc::OutBuffer<u8> masked,
                u32& count) override {
        CopyText(text, masked);
        count = 0;
        return kSuccess;
    }
    Result Check2(u32 languages, const ProfanityFilterOption& option, ipc::InBuffer<u8> text,
                  u32& found) override {
        return Check(languages, option, text, found);
    }
    Result Mask2(u32 languages, const ProfanityFilterOption& option, ipc::InBuffer<u8> text,
                 ipc::OutBuffer<u8> masked, u32& count) override {
        return Mask(languages, option, text, masked, count);
    }
};

class TextService final : public nn::ngct::detail::IService {
public:
    Result Match(ipc::InBuffer<u8>, bool& matched) override {
        matched = false;
        return kSuccess;
    }
    Result Filter(ipc::InBuffer<u8> text, ipc::OutBuffer<u8> filtered) override {
        CopyText(text, filtered);
        return kSuccess;
    }
};

} // namespace

void Register(ServiceRegistry& registry) {
    registry.Register(FilterService::kInfo, [](Process&) { return std::make_shared<FilterService>(); });
    registry.Register(TextService::kInfo, [](Process&) { return std::make_shared<TextService>(); });
}

} // namespace lichii::os::service::ngc
