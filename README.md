# FM1 Tape Loop

Firmware concept for the M-VAVE FM1: a live tape loop instrument. The upstream
[fm1_open](https://github.com/m-vave/fm1_open) is cloned into `reference/` (gitignored) and used only as a reference.

**Status:** the engine, UI and cassette animation are tested on a PC. `tape/tape_app.c` (device glue) has
**never been compiled** with the JieLi toolchain or run on hardware.

## How it works

The FM1 has no audio input, so the "tape" is a timeline of dubbed pad hits (up to 256) that is replayed
at the tape's current speed. Pitch bend, fast-forward, true reverse rewind, wow, flutter and wobble
therefore act on everything dubbed, like real tape, and a 60 s loop needs no sample RAM.
Delay and reverb are per-pad sends to shared buses and are live, not baked into the tape.
Scrubbing removes hits exactly.

| File | Purpose |
|---|---|
| `tape/tape.[ch]` | Fixed-point engine, 128-frame blocks, Q23 stereo, 5-60 s loop |
| `tape/cassette.[ch]` | Animated cassette (adapted from the 128x64 OLED code, coloured for the LCD) |
| `tape/tape_ui.[ch]` | Controls, pages, painter (any 16-row band) and LEDs |
| `tape/tape_app.c` | FM1 glue: audio render hook, control task step (untested) |
| `test/` | Host tests, demo WAV and screenshots |

## Controls

- Keys 1-8 (HOME page): pads. REC dubs onto the loop; PLAY starts and stops the transport.
- Hold SCL + a pad key: scrub that pad's hits under the playhead.
- OCT- / OCT+ (hold): rewind / fast-forward. Both together reset pitch bend.
- ARP: shuttle page. Key position sets speed: middle key = 1x, higher = faster forward (to 16x), lower = faster rewind.
- Knob: freak out (this replaces master volume).
- E6: pitch bend. E0: loop length (TAPE and SHUTTLE pages).
- FX page: E0 level, E1 reverb send, E2 delay send, E3 delay time, E4 feedback, E5 reverb size.
- EDIT page: E0 wow, E1 flutter, E2 wobble, E3 hiss, E4 decay.
- Hold SAVE for 1.2 s: clear the tape.

## Test

    powershell -ExecutionPolicy Bypass -File test\run.ps1

Needs `pip install ziglang`. Writes `build\tape_demo.wav` and `build\ui_*.ppm`.

## Device integration

See the header comment in `tape/tape_app.c`. Pad samples must be provided as PCM
(`tape_app_set_pad`). The reference's SEA-compressed bank is not adapted yet.
