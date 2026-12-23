#include "session/c11.test.h"

#include <string.h>

_Static_assert(__STDC_VERSION__ == 201112L, "this file checks the header as strict C11");

_Static_assert(sizeof(LxMessageHeader) == 8, "the header is part of the format");
_Static_assert(offsetof(LxMessageHeader, size) == 0, "size comes first");
_Static_assert(offsetof(LxMessageHeader, version) == 4, "then the version");
_Static_assert(offsetof(LxMessageHeader, type) == 6, "then the type");
_Static_assert(sizeof(LxSurface) == 24, "no hidden padding");
_Static_assert(offsetof(LxSurface, handle) == 16, "no hidden padding");

_Static_assert(_Generic(&lx_api_version, uint32_t (*)(void): 1, default: 0), "lx_api_version");
_Static_assert(_Generic(&lx_session_create, LxStatus (*)(const LxHost*, LxSession**): 1, default: 0),
               "create");
_Static_assert(_Generic(&lx_session_send, LxStatus (*)(LxSession*, const uint8_t*, size_t): 1, default: 0),
               "send");
_Static_assert(_Generic(&lx_session_set_surface, LxStatus (*)(LxSession*, const LxSurface*): 1, default: 0),
               "set_surface");
_Static_assert(_Generic(&lx_session_destroy, void (*)(LxSession*): 1, default: 0), "destroy");

size_t WriteKeyInputInC(uint8_t* out, size_t capacity, uint16_t usage, uint8_t down) {
    const LxMessageHeader header = {sizeof(header) + 3, LX_API_VERSION, LX_MESSAGE_KEY_INPUT};
    if (capacity < header.size) {
        return 0;
    }
    memcpy(out, &header, sizeof(header));
    memcpy(out + sizeof(header), &usage, sizeof(usage));
    out[sizeof(header) + 2] = down;
    return header.size;
}

LxMessageType ReadTypeInC(const uint8_t* message, size_t size) {
    LxMessageHeader header;
    if (size < sizeof(header)) {
        return 0;
    }
    memcpy(&header, message, sizeof(header));
    return header.type;
}
