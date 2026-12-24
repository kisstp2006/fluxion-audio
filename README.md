# Fluxion Audio

Clips, voices, and one mixer graph underneath, on whichever sound API the
machine has: a C core with a C3 module and a C# layer over it.

## Use

```c
fx_audio_device_desc desc;
fx_audio_device_desc_init(&desc);
desc.backend = FX_AUDIO_WASAPI;
fx_audio_device *device;
fx_audio_device_create(&desc, &device);

fx_audio_clip_desc ogg;
fx_audio_clip_desc_init(&ogg, FX_AUDIO_VORBIS);
ogg.bytes = ogg_bytes, ogg.size = ogg_size;
fx_audio_clip clip;
fx_audio_clip_load(device, &ogg, &clip);

fx_audio_play_desc play;
fx_audio_play_desc_init(&play);
play.volume = 0.8f, play.loop = true, play.start = 12.5, play.speed = 1.1f;
fx_audio_voice voice;
fx_audio_play(device, clip, &play, &voice);
fx_audio_voice_set_paused(device, voice, true);
fx_audio_voice_seek(device, voice, 0);

fx_audio_voice_status status; /* playing, position in seconds, how often it ended */
fx_audio_voice_get_status(device, voice, &status);
```

```csharp
using var device = new Device(Backend.Wasapi);
var clip = device.LoadFile(ClipFormat.Vorbis, oggBytes);
var voice = device.Play(clip, PlayDesc.Default with { Volume = 0.8f, Loop = true });
device.SetPitch(voice, 1.5f);
var seconds = device.InfoOf(clip)?.Seconds;
var status = device.Status(voice);
```

The C3 module (`import fluxion::audio;`) is the same calls as methods on
`audio::Device`, with defaults from `audio::play_desc()`, `clip_bytes(...)`
and `clip_samples(...)`, and faults for the statuses.

**The backends.** `none` opens on every machine and plays nothing, for tests
and servers. `mixer` is the real graph - a bus per voice with its own gain,
pan and pitch shift - mixing into a buffer the caller pulls with
`fx_audio_device_mix`, which is what the rest are built on. `wasapi`
(Windows), `alsa` (Linux) and `opensl` (Android) pump that same graph to the
sound card from a thread of their own, and `web` feeds a browser's Web Audio.
`fx_audio_available` lists what this build brings; `zig build example-tone`
plays a second of tone on Windows.

**ALSA is opened, not linked.** `libasound.so.2` is loaded when the first
output opens, so a Linux build needs neither its headers nor the library, and
a machine without it opens no output, the way one without a sound card does.
Its output keeps time with the device, and with the clock where the device
does not, so voices end when they should even on the null device.

**Another backend** - Core Audio, say - fills `fx_audio_opener`'s functions
and opens with `fx_audio_device_create_with`; the device reports it as
`FX_AUDIO_OTHER`, with the opener's name in `fx_audio_device_info`.
`fx_audio_opener_of` hands out a built-in one.

**In a browser** the target is `wasm32-wasi` (the decoders want a C library).
A page has one thread, so nothing mixes on a thread of its own:
`fluxion-audio.js`, which a dependant takes from the build as
`dep.namedLazyPath("fluxion-audio.js")`, keeps an AudioWorklet about 60 ms
ahead by calling the module's `fluxion_audio_pull` between the page's frames.
It is one more glue for the platform's:

```js
import { Platform } from "./fluxion-platform.js";
import { Audio } from "./fluxion-audio.js";

await new Platform({ canvas }).run("./game.wasm", { with: [new Audio()] });
```

A page may make no sound until someone presses something, so it starts
silent; until then the graph is pulled by the clock and what it gives is
thrown away, so a voice still plays out in its own time.

## Clips

A clip is bytes to decode or a waveform with nothing to decode
(`fx_audio_oscillator_load`: sine, square, sawtooth or triangle, for a length
or for ever). The bytes are:

- **WAVE**: 8, 16, 24 and 32-bit integers and 32 and 64-bit floats, read in
  whole. `fx_audio_wav_read` and `fx_audio_wav_write` do the same for a
  program's own files.
- **Ogg Vorbis** and **MP3**: kept as the file's bytes and decoded as they
  play, so a long piece of music is never all samples at once. A Vorbis
  clip's setup is read once and shared by its voices. An MP3's frames are
  indexed when it is loaded, so seeking is quick, and the silence its encoder
  put round the music - when its LAME tag says how much - is left out, so one
  that loops goes round without a gap.
- **Raw samples**: 16-bit interleaved (`FX_AUDIO_PCM_S16`) or planar floats
  (`FX_AUDIO_PCM_F32`).

## Voices and submixes

A voice is paused and resumed, moved, looped or not, and turned up and down,
panned and pitched. `speed` resamples the clip - twice as fast is an octave
up - which costs next to nothing; `pitch` keeps the clip's time through a
phase vocoder, one per channel, which is not cheap, and at 1 skips the FFT
round trip entirely. `fx_audio_voice_get_status` says whether it plays, where
it is, and how many times it came to its end: the mixing thread writes it and
any thread reads it without waiting on the mix.

A voice can feed a submix instead of the master - `fx_audio_submix_create`
for a "music" or an "sfx" bus with its own volume - and submixes feed each
other before one reaches the master. Clips, voices and submixes are eight-byte
[Fluxion Id](https://github.com/kisstp2006/fluxion-id) handles: one to
something gone answers nothing for ever. One queue of changes is the only
seam between the thread that calls the device and the one that mixes.

**Bit for bit the Zig library's.** The mix, the vocoder, the oscillators, the
decoders and the WAVE files come out as the Zig library this replaced made
them: the tests replay its trace of 403 690 words, scene by scene. The sine,
cosine and arc tangent are musl's, carried with the library, so the numbers do
not depend on a platform's maths library.

## Speed

Against the Zig library this replaced, on Windows on an 8-thread laptop: each
case run in turn with the Zig one, at high priority, pinned to one core, five
to seven times on each of two to five occasions (`zig build bench`, the same
cases from the same seed). A mix is 1024 frames of stereo at 48 kHz. The
times are the medians of the last occasion; the ratio is Zig's median over
C's, lowest and highest occasion.

| Case | Zig | C | Zig / C |
| --- | --- | --- | --- |
| A mix of 1 PCM voice | 1.5 탎 | 1.0 탎 | 1.44-1.55 |
| A mix of 8 PCM voices | 3.8 탎 | 3.0 탎 | 1.14-1.25 |
| A mix of 32 PCM voices | 14.1 탎 | 12.1 탎 | 1.15-1.16 |
| A mix of 128 PCM voices | 60.7 탎 | 49.1 탎 | 1.06-1.24 |
| A mix of 32 voices at varied speeds | 130 탎 | 124 탎 | 0.90-1.05 |
| A mix of 8 voices pitch-shifted | 1.30 ms | 1.17 ms | 1.04-1.24 |
| A mix of 8 Vorbis voices | 103 탎 | 92 탎 | 0.95-1.16 |
| A mix of 32 Vorbis voices | 465 탎 | 423 탎 | 1.02-1.10 |
| A mix of 8 MP3 voices | 85 탎 | 78 탎 | 1.06-1.28 |
| A mix of 32 MP3 voices | 308 탎 | 312 탎 | 0.97-1.07 |
| Play and stop a PCM voice | 1.1 탎 | 1.1 탎 | 0.77-1.04 |
| Play and stop a Vorbis voice | 7.2 탎 | 6.3 탎 | 0.97-1.14 |
| Play and stop an MP3 voice | 14.0 탎 | 9.6 탎 | 1.22-1.46 |
| 10 s of 16-bit WAVE read | 2.67 ms | 1.85 ms | 1.35-1.44 |
| 10 s of float WAVE read | 1.99 ms | 1.87 ms | 0.96-1.07 |
| The Vorbis tone decoded | 482 탎 | 474 탎 | 0.99-1.09 |
| The MP3 tone decoded | 78 탎 | 77 탎 | 1.01-1.17 |
| The MP3 tone loaded | 1.9 탎 | 1.9 탎 | 0.78-1.02 |
| The Vorbis tone loaded | 474 탎 | 509 탎 | 0.93-1.01 |

**Not faster everywhere.** The PCM mixes, the pitch shift, playing an MP3 and
reading 16-bit WAVE are faster on every occasion. The rest came out on both
sides of 1: they are the two decoders, the same C as the Zig library's,
compiled by the same LLVM (here at `-O3`), or a microsecond of allocations
where the spread between occasions, on a laptop doing other work, is as wide
as the difference. Loading a Vorbis clip is stb_vorbis reading its setup, and
is slower on two occasions of three by a few per cent.

What made those faster: the core is one unit compiled at `-O3`, its functions
internal to it. The vocoder's FFT does two radix-2 stages a pass in 4- and
8-wide vectors, the first two fused into one radix-4 pass, and the inverse
works out only the real half it is read for. A Vorbis voice is one
allocation, not three a channel, and an MP3 clip keeps a decoder at its
start, so a voice or a loop begins with a copy instead of decoding the frames
before it.

## Layout

| Folder | What is in it |
| --- | --- |
| `Code/EnginePlugins/Audio/` | The C header (`fluxion_audio.h`), the C3 module (`C3/`) and the C# layer (`Managed/Fluxion.Audio/`). |
| `Code/EnginePlugins/Audio/Implementation/` | The core by topic - clips, stream, vocoder, effects, bus, graph, mixer, device, wav, trig - compiled as one unit (`fluxion_audio_unit.c`) with the platform's output from `Win/`, `Linux/`, `Android/` or `Web/`; the two decoders on their own. |
| `Code/ThirdParty/` | stb_vorbis and minimp3, unmodified. |
| `UnitTests/EnginePluginsTest/Audio/` | The C tests and the Zig trace replayed, the C3 and the C# tests. |
| `Data/UnitTests/Audio/` | The test sounds and the Zig library's trace. |
| `Tools/Bench/`, `Tools/Examples/` | The benchmark, and a tone through WASAPI. |

## Build

```bash
zig build test                    # the C API, the Zig trace to the bit, a wasm32-wasi build
zig build native                  # fluxion_audio (shared) and fluxion_audio_static
zig build native -Dtarget=wasm32-wasi
zig build test-c3 -Dc3c=<c3c>     # the C3 module
zig build test-managed            # the C# layer (.NET 10)
zig build bench [-- --out audio.json]
```

On an x86-64 computer it is built for processors with AVX2 and FMA (x86-64-v3),
whichever computer that is. `-Dcpu=` names another, `-Dcpu=native` its own; with
`-Dtarget=` alone it is the plainest of that kind.

[Fluxion Id](https://github.com/kisstp2006/fluxion-id) is compiled into the
library: one library to link.

The Zig API (`src/`) was replaced by this C core on 2026-12-07; a Zig program
uses the C header (`@cImport` or `addTranslateC`). Versions up to 0.2 are the
Zig library.

## License

This package is MIT OR Apache-2.0, at your option (see `LICENSE-MIT` and
`LICENSE-APACHE`). Four pieces are someone else's work and keep their own
licence:

| File | What it is | License |
| --- | --- | --- |
| `Code/ThirdParty/stb_vorbis/stb_vorbis.c` | The Ogg Vorbis decoder, unmodified. | The Unlicense (public domain) - one of the two licences it ships under. Its text is in `UNLICENSE.txt` beside it, which the build hands on as `stb_vorbis.txt` for a program's notices. |
| `Code/ThirdParty/minimp3/minimp3.h` | The MP3 decoder, unmodified ([lieff/minimp3](https://github.com/lieff/minimp3)). | CC0-1.0 |
| `Implementation/fluxion_audio_vocoder.c` | `smbPitchShift` 1.2 carried over to C, the pitch-shift processor. Its notice is kept in it. | The Wide Open License (Copyright 1999-2015 Stephan M. Bernsee) |
| `Implementation/fluxion_audio_trig.c` | musl's sine, cosine and arc tangent. Its notice is kept in it. | MIT (Copyright 2005-2020 Rich Felker, et al.) |
