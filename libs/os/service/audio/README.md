# Guest audio

`service::InstallFamilies` registers `audout:u`, `audin:u`, `audren:u`, `hwopus` and the `aud:u`
manager factory. The generated interfaces, not SDK hooks, handle the requests. The default output
discards samples. It still clocks the streams, advances the renderer and signals kernel events.
There is no input device: listing microphones returns zero and opening one returns `NotFound`.

## Feed a host queue

After installing the families and before opening a session, bind one mixer to the registry:

```cpp
auto mixer = std::make_shared<lichii::os::audio::Mixer>(
    [&queue](std::span<const lichii::i16> samples) { queue.PushCopy(samples); });
lichii::os::service::audio::Register(registry, mixer);
```

`PushCopy` represents the session's output adapter. It must copy the samples before returning,
without blocking or calling back into the service. Each call carries 240 interleaved stereo frames
of signed 16-bit PCM at 48 kHz. The callback runs on the mixer's worker, once per 5 ms period while
any source is playing. The worker uses steady-clock deadlines and skips missed periods after a long
stall. Guest progress is independent of physical device latency. The host owns queue depth, device
conversion, underrun reporting and pause policy. No host library or device is needed by the OS.

Keep the queue alive through process handle teardown, registry destruction and release of the last
mixer reference. Clear process handles before releasing the process. The open streams keep process
memory alive. Only use `Tick()` directly with `Clock::Manual` and a single driver.

## Scope

- Output accepts stereo PCM16 at 48 kHz. Each buffer stays pinned until playback, flush, stop or
  close. Stopped streams retain appended buffers. The virtual speaker has a shared volume control.
- The renderer accepts classic REV4–REV15, 48 kHz and 240 samples per frame. Each update stages
  the sections and pins attached pools. Validation checks the mix graph, wave extents and effect
  and sink destinations before replacing the last accepted graph. Failed updates do not clear
  the frame event. The clock continues even when the guest has not submitted another update.
- Voices support PCM16, float PCM and mono DSP ADPCM. Mixing supports direct and acyclic submix
  routes, default/high windowed-sinc conversion, nearest-sample low quality, limiter, auxiliary
  send/return, mono or stereo device output and PCM16 circular sinks. Limiter modes 0 and 1 both
  use threshold divided by detector. There is no hardware baseline for mode 0.
- Work sizes describe this host implementation, not console allocation sizes. Renderer and decoder
  state use host storage. Transfer handles are checked and retained, not used as host pointers.
  Time-limit and voice-drop controls round-trip but do not simulate DSP overload or drop voices.
  Manual execution, performance history, splitters, biquads, other effects, surround device output
  and native Switch 2 renderer layouts are outside this subset.
- `hwopus` uses [Xiph Opus 1.6.1](https://github.com/xiph/opus/tree/22244de5a79bd1d6d623c32e72bf1954b56235be)
  for mono and stereo. It shares a 24-decoder limit across manager sessions. Multistream, context
  loading and extended flags are not implemented. Distribute [the Opus notice](../../audio/opus-license.txt)
  with binaries.

## Verification and sources

Run `ctest --preset linux -R libs/os/service/audio` after building. The host tests send CMIF through
`sm:` and the strict IPC runtime with synthetic TLS, a real guest arena, process handles, transfer
objects and kernel events. They are not an NRO run, hardware conformance tests or listening tests.
Only the event cadence check runs the real-time worker. The signal checks use deterministic ticks.

- [Amberlith service cases](https://github.com/scarletnx/Amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_service.c)
  and [judges](https://github.com/scarletnx/Amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/serviceref.c)
  supply the service expectations and the 20 ms stereo silence packet. The second Opus vector
  was encoded locally using libopus 1.4, audio mode at 16 kHz mono: 320 samples of
  `int(16384 * sin(pi * n / 8))`.
- [Amberlith's layout](https://github.com/scarletnx/Amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/audio.c),
  [reference](https://github.com/scarletnx/Amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/audioref.c)
  and [audio cases](https://github.com/scarletnx/Amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_audio.c)
  are the basis for the wire records, fitted resampler tables, limiter arithmetic and ring measurements.
  Six table responses are emulator-derived, not console recordings.
- [libnx service clients](https://github.com/switchbrew/libnx/tree/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/services)
  define the requests. [Lichii's renderer](https://github.com/zortos293/lichii/tree/ce9a6ca748bb841702f7b91dbaad85fc187c6cb6/src/audio_core/renderer)
  informs revision-dependent updates, decoded wave state and ADPCM arithmetic.
