# Desktop playback

`session::Audio` connects [guest audio](../../os/service/audio/README.md) to the pinned
[SDL3 audio stream](https://wiki.libsdl.org/SDL3/SDL_OpenAudioDeviceStream). The guest clock never
waits for SDL. Each mixer tick copies one 240-frame block of interleaved stereo S16 at 48 kHz.
One producer and one consumer share eight slots (40 ms, 7,680 bytes). A full queue drops the new
block. SDL pulls whole blocks as needed, converts them to the device format and fills short reads
with silence. SDL and the device can buffer additional audio; 40 ms is not a latency measurement.

## Desktop worker contract

1. Own one `session::Audio` in the child process. Pass the resolved `settings::Audio` to `Set`.
   Call `Initialize()` on the child **main thread** before the worker opens any device. The
   `Audio` object owns the SDL audio subsystem reference and must die on that thread after worker
   join. Serialize these calls with other SDL subsystem initialization and teardown.
2. On the worker, call `Start(registry)` after `os::service::InstallFamilies(registry)` and before
   opening guest sessions. `Initialize` and `Start` return `false` if output is disabled or
   unavailable. Continue boot with the default silent mixer: buffer releases and guest events
   still advance. Headless callers should skip `Audio` entirely.
3. Serialize `Set`, `Start`, `Statistics` and `Stop`. Live gain (0–200%), mute and mono apply when
   SDL consumes a block. Stereo is also the fallback for surround. Engine and device changes
   apply at the next launch. `auto` and `sdl3` select SDL. `null` and unsupported `cubeb` are
   silent. Device `auto` follows the system default; other names must match an SDL playback device.
4. Call `Stop()` on failed guest startup, normal exit and shutdown. It closes the stream without
   draining it. Clear process handles and release the registry as usual. A surviving mixer holds
   only its old queue, never the SDL stream. Relaunch with a fresh registry and `Start`; nothing
   from the previous queue plays on the new device.

`Statistics()` counts submitted blocks, dropped blocks, short pulls after the first submission
and SDL write errors for the current stream. Short pulls include intentional gaps between
guest streams. These are not hardware underrun counts.

## Check without a device

On Ubuntu, `tools/setup.sh linux` installs `libpulse-dev` for SDL's dynamically loaded PulseAudio
backend. Check for `pulseaudio(dynamic)` in the configure output. A running server is not needed
for the tests. Windows uses SDL's WASAPI or DirectSound backend.

```sh
cmake --preset linux
cmake --build --preset linux --target test-libs-host-audio-queue test-tests-audio-playback
ctest --preset linux -R 'libs/host/audio/|tests/audio/'
```

The integration test sends synthetic `audout:u` requests through `sm:` and strict IPC. It checks
the guest's release event, tag and played frame count, then compares the non-silent stereo frames
in SDL's temporary raw output with the original samples. It uses neither a real game nor speakers.
