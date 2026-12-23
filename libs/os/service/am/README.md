# Application applets

`service::InstallFamilies(registry)` installs `appletOE`. Keep the registry alive until the
client has closed its handles. Each service session owns an application proxy; its controllers,
events and channels are shared by repeated opens on that proxy. A fresh session starts clean.
Use a nonzero `ProcessInfo::id`: the window controller returns it as the applet resource user ID.

## Application startup

The [Amberlith IPC start](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/hooks.c#L161-L190)
initializes sm, checks the firmware if needed and calls `appletInitialize` **before** HID,
the mode-file read, `time:u` and the regular SD mount. The application path in
[libnx](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/services/applet.c#L112-L353)
starts with apm. Then:

1. Look up `appletOE` through sm, convert to a domain and send command 0 to the returned root ID
   with the PID flag, a reserved u64 and a copy of the current-process pseudo handle.
2. Open application functions (20), creator (11), common state (0), self (1) and window (2).
   Read the resource user ID (window 1). Open audio (3), display (4) and debug (1000).
3. Obtain the suspended-tick (self 91) and message (common 0) event copies. Read focus (common 9).
   The single application starts in focus, so no wait is needed.
4. Acquire foreground rights (window 10), set focus handling (self 13, 16), notify running
   (functions 40), read handheld operation and performance modes (common 5, 6), then enable
   notifications (self 11, 12).
5. On NRO cleanup libnx resets focus handling and closes child IDs, the proxy and the root session.
   The NSO process-exit path is not implemented.

## Managed display layers

Self-controller 40 allocates a display layer ID. Command 44 allocates two distinct IDs in
display, recording order. IDs are unique across sessions in one registry, from 1 to 0xffff.
If the request cannot fit, AM returns `NotAvailable` without consuming an ID. The application
passes the ID and its resource user ID to VI `OpenLayer` (2020). VI owns the window, queue and
layer lifetime, and uses 0x10000 and above for its own manager and stray layers.

## Library applets

Without a frontend, creating a library applet returns `NotAvailable`. For tests, call
`service::am::Register(registry, frontend)` after installation and before opening sessions.
The frontend implements `os/applet/foreground.hpp`. Calls are synchronous, with no holder lock
held while the frontend runs. The fixture does not provide a real keyboard or connect devices.

The foreground [keyboard](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/applets/swkbd.c)
and [controller support](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/applets/hid_la.c)
receive three storages: common arguments, configuration and work buffer or controller arguments.
Start snapshots inputs, calls the frontend once, publishes the result storage and signals the
state event. Pop clears the output event. A frontend cancellation is encoded in the reply;
RequestExit or Terminate before completion cancels the holder without output. Transfer memory
is a checked input snapshot, not a live mapping or write-back path. Protected ranges that U3
cannot read are refused. The registry budgets 16 MiB for storage, with at most 64 KiB per
foreground input and eight user-channel entries per proxy. Inline text, text checks, custom
dictionaries, firmware updates and other applets are not supported.

## Evidence and limits

`ctest --preset linux -R libs/os/service/am` exercises host equivalents of the nine
[Amberlith am suites](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_service.c).
It registers an sm client, looks up `appletOE` and sends CMIF requests through the generated
methods and strict runtime with U3 memory, pins, domain IDs and handles. The registration itself
is a counted stub on the U1-only base. The test checks that the application startup sequence adds
no stub or missing commands. The caller, core scheduler, account UID, transfer-memory object and
frontend are synthetic. Event checks inspect kernel objects, not guest waits. No NRO runs here.

The model is handheld, focused, US English and Global. Notification settings are stored but there
is no external mode or focus source. Volume is control state, not audio mixing. Save sizes are
in-memory metadata for one synthetic account, not U6 allocation or persistence. Display and debug
are empty interfaces. No `appletAE`, system UI, GPU events, network invitations, suspend clock,
program switching or real device claims.

## libnx notice

Copyright 2017-2018 libnx Authors

Permission to use, copy, modify, and/or distribute this software for any purpose with or without
fee is hereby granted, provided that the above copyright notice and this permission notice appear
in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS
SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE
AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT,
NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
OF THIS SOFTWARE.
