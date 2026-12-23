# The session API

A frontend talks to the emulator through `libs/session/lichii.h`, a C11 header, and through messages. The
same bytes go through a function call when the emulator runs in-process and through a socket when it does
not. No C++, Qt, Vulkan or SDL type crosses.

`libs/session/message.hpp` has one C++ struct per message, with `Encode` and a decoder for each side.

## Format

All numbers are little-endian. Every message starts with `LxMessageHeader`:

| Bytes | Field | Meaning |
|---|---|---|
| 0 to 3 | size | the whole message, at least 8 and at most 64 MiB |
| 4 to 5 | version | `LX_API_VERSION` |
| 6 to 7 | type | `LX_MESSAGE_...` |

The fields of the struct follow in order, without padding:

| Type | Bytes |
|---|---|
| integer | its own size |
| `f32` | 4, and it must be finite |
| `bool` | 1, either 0 or 1 |
| enum | the size of its underlying type, and it must be a known value |
| string | a `u32` count of bytes, then UTF-8 without a terminator |
| vector | a `u32` count of elements, then the elements |
| variant | a `u8` index, then the chosen struct |
| `UserId` | 16 |

A string that comes from a game may hold broken UTF-8. The frontend replaces what it cannot decode.

## Versions

The frontend and the emulator ship together, so their versions must be equal. Any change to the header or
to a message raises `LX_API_VERSION`, and a message with another version is refused before its body is read.

## Rules

- A decoder accepts exactly one encoding of each message. It refuses a message that is cut short, has bytes
  left over, or holds a value outside its range.
- `AppletRequest` carries an id, and the frontend answers with the same id. A frontend that cannot show the
  applet answers `AppletCancelled`, so a headless run never waits for a person.
- A session ends with `SessionSnapshot`, then `State{Ended}`. The compatibility report and the bug bundle
  read the snapshot.
- `lx_session_set_surface` waits until the old surface is out of use. Over a socket it travels as
  `SetSurface`.
