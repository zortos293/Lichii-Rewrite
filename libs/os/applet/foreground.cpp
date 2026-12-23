#include "os/applet/foreground.hpp"

#include <cstring>
#include <span>

namespace lichii::os::applet {
namespace {

u32 Word(std::span<const u8> bytes, std::size_t offset) {
    u32 word;
    std::memcpy(&word, bytes.data() + offset, sizeof(word));
    return word;
}

std::u16string Text(std::span<const u8> bytes) {
    std::u16string text(bytes.size() / 2, u'\0');
    if (!text.empty()) {
        std::memcpy(text.data(), bytes.data(), bytes.size());
        if (const auto end = text.find(u'\0'); end != text.npos) {
            text.resize(end);
        }
    }
    return text;
}

// libnx SwkbdArgCommon and swkbdShow: u32 close result followed by a 0x7d4-byte UTF-16 buffer.
std::optional<std::vector<u8>> ShowKeyboard(Frontend& frontend, std::span<const u8> config,
                                            std::span<const u8> work) {
    if (config.size() < 0x3d1 || config[0x3d0] != 0) {
        return {};
    }
    const u32 offset = Word(config, 0x3c0);
    const u32 length = Word(config, 0x3c4);
    const u32 min = Word(config, 0x3b0);
    const u32 limit = Word(config, 0x3ac);
    const u32 max = limit == 0 ? 500 : limit;
    if (max > 500 || min > max || length > 500 || offset > work.size() || length * 2 > work.size() - offset) {
        return {};
    }
    const Keyboard request{Text(config.subspan(0x24, 130)), Text(work.subspan(offset, length * 2)), min, max};
    const auto text = frontend.EnterText(request);
    std::vector<u8> reply(4 + 0x7d4);
    if (!text) {
        reply[0] = 1;
    } else if (text->size() < min || text->size() > max || text->contains(u'\0')) {
        return {};
    } else {
        std::memcpy(reply.data() + 4, text->data(), text->size() * 2);
    }
    return reply;
}

// libnx HidLaControllerSupportArgPrivate, HidLaControllerSupportArg and result info.
std::optional<std::vector<u8>> ShowControllers(Frontend& frontend, std::span<const u8> options,
                                               std::span<const u8> args) {
    if (options.size() != 20 || Word(options, 0) != options.size() || Word(options, 4) != args.size() ||
        options[10] != 0 || args.size() < 7) {
        return {};
    }
    Controllers request{args[0], args[1], args[5] != 0, Word(options, 12)};
    if (request.single) {
        request.minimum = request.maximum = 1;
    } else if (request.minimum > request.maximum || request.maximum == 0 || request.maximum > 8) {
        return {};
    }
    const auto selection = frontend.SelectControllers(request);
    std::vector<u8> reply(12);
    if (!selection) {
        reply[8] = 2;
    } else if (selection->players < request.minimum || selection->players > request.maximum) {
        return {};
    } else {
        reply[0] = selection->players;
        std::memcpy(reply.data() + 4, &selection->selected_id, sizeof(u32));
    }
    return reply;
}

} // namespace

std::optional<std::vector<u8>> Run(Frontend& frontend, Id id, const Inputs& inputs) {
    const auto& [common, config, data] = inputs;
    if (common.size() != 32 || Word(common, 0) != 1 || Word(common, 4) != common.size()) {
        return {};
    }
    switch (id) {
    case Id::Keyboard:
        return ShowKeyboard(frontend, config, data);
    case Id::Controller:
        return ShowControllers(frontend, config, data);
    }
    return {};
}

} // namespace lichii::os::applet
