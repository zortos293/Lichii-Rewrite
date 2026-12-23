#ifndef LICHII_SESSION_LICHII_H
#define LICHII_SESSION_LICHII_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The only interface between a frontend and the emulator. docs/session.md describes the messages. */

/* Both sides must have the same version. Any change to this header or to a message raises it. */
enum { LX_API_VERSION = 1 };

typedef int32_t LxStatus;
enum {
    LX_OK = 0,
    LX_BAD_VERSION = -1,
    LX_BAD_MESSAGE = -2,
    LX_REFUSED = -3 /* a valid request that the session cannot serve in its present state */
};

typedef uint32_t LxSurfaceKind;
enum {
    LX_SURFACE_NONE = 0,        /* headless, or the window went away */
    LX_SURFACE_OWN_WINDOW = 1,  /* the emulator opens its own window */
    LX_SURFACE_WIN32 = 2,       /* handle: HWND of the parent */
    LX_SURFACE_X11 = 3,         /* handle: XID of the parent */
    LX_SURFACE_ANDROID = 4,     /* handle: ANativeWindow*, in this process only */
    LX_SURFACE_METAL_LAYER = 5, /* handle: CAMetalLayer*, in this process only */
    LX_SURFACE_SHARED_IMAGES = 6
};

typedef struct LxSurface {
    LxSurfaceKind kind;
    uint32_t width; /* in pixels */
    uint32_t height;
    float scale; /* pixels per logical unit of the window system */
    uint64_t handle;
} LxSurface;

typedef uint16_t LxMessageType;
enum {
    /* frontend to emulator */
    LX_MESSAGE_BOOT = 1,
    LX_MESSAGE_PAUSE = 2,
    LX_MESSAGE_RESUME = 3,
    LX_MESSAGE_STOP = 4,
    LX_MESSAGE_SET_SETTING = 5,
    LX_MESSAGE_SET_SURFACE = 6,
    LX_MESSAGE_APPLET_ANSWER = 7,
    LX_MESSAGE_TOUCH_INPUT = 8,
    LX_MESSAGE_KEY_INPUT = 9,
    LX_MESSAGE_DEBUG_REQUEST = 10,

    /* emulator to frontend */
    LX_MESSAGE_STATE = 101,
    LX_MESSAGE_PROGRESS = 102,
    LX_MESSAGE_APPLET_REQUEST = 103,
    LX_MESSAGE_FRAME_STATS = 104,
    LX_MESSAGE_TOAST = 105,
    LX_MESSAGE_SESSION_SNAPSHOT = 106,
    LX_MESSAGE_FATAL = 107,
    LX_MESSAGE_DEBUG_REPLY = 108
};

/* Every message starts with this, little-endian. `size` counts the whole message. */
typedef struct LxMessageHeader {
    uint32_t size;
    uint16_t version; /* LX_API_VERSION */
    LxMessageType type;
} LxMessageHeader;

enum { LX_MAX_MESSAGE_SIZE = 64 * 1024 * 1024 };

/* Called on a thread of the session. The bytes are valid until it returns. */
/* It may call lx_session_send, but not lx_session_destroy. */
typedef void (*LxEventFn)(void* user, const uint8_t* message, size_t size);

typedef struct LxHost {
    uint32_t api_version; /* LX_API_VERSION */
    void* user;           /* passed to on_event */
    LxEventFn on_event;
} LxHost;

typedef struct LxSession LxSession;

uint32_t lx_api_version(void);

/* Fails with LX_BAD_VERSION if the emulator was built from another version of this header. */
LxStatus lx_session_create(const LxHost* host, LxSession** out);

/* Takes one whole message and copies it. Callable from any thread. */
LxStatus lx_session_send(LxSession* session, const uint8_t* message, size_t size);

/* The same as sending LX_MESSAGE_SET_SURFACE. When it returns, the old surface is no longer in use. */
LxStatus lx_session_set_surface(LxSession* session, const LxSurface* surface);

/* Stops a running game and frees the session. No event arrives after it returns. */
void lx_session_destroy(LxSession* session);

#ifdef __cplusplus
}
#endif

#endif
