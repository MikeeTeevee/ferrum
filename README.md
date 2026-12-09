# FM1 Tape Loop

Firmware concept for the M-VAVE FM1: a live tape loop instrument. The upstream
[fm1_open](https://github.com/m-vave/fm1_open) is cloned into `reference/` (gitignored) and used only as a reference.

**Status:** the engine, UI and cassette animation are tested on a PC. `tape/tape_app.c` (device glue) has
**never been compiled** with the JieLi toolchain or run on hardware.

## How it works

The FM1 has no audio input, so the "tape" is a timeline of dubbed pad hits and synth notes (up to 256 total) that is replayed
at the tape's current speed. Pitch bend, fast-forward, true reverse rewind, wow, flutter and wobble
therefore act on everything dubbed, like real tape. A stereo PCM cache captures the processed sound
during normal playback so hiss, delay and reverb are pitch-shifted and reversed with the dubs.
Scrubbing removes hits exactly; changing pad or tape effects invalidates the cache until a normal
forward pass records the updated sound. Pad one-shots use short fades at both sample edges to
reduce clicks when triggering notes rapidly or cutting between notes.

| File | Purpose |
|---|---|
| `tape/tape.[ch]` | Fixed-point engine, 128-frame blocks, Q23 stereo, 5-30 s loop and processed-audio cache |
| `tape/cassette.[ch]` | Animated cassette (adapted from the 128x64 OLED code, coloured for the LCD) |
| `tape/tape_ui.[ch]` | Controls, pages, painter (any 16-row band) and LEDs |
| `tape/tape_app.c` | FM1 glue: audio render hook, control task step (untested) |
| `test/` | Host tests, demo WAV and screenshots |

## Controls

- On startup, the Ferrum logo animates for five seconds. Press any key or panel
  button to skip it; that press is not sent to the instrument.
- LFO toggles the keyboard between pads and the Bias Head synth; its LED is lit for synth.
  The selected instrument stays active when changing pages, including HOME. ARP still uses
  the keys for shuttle transport, and SAVE reserves them for cassette controls.
  REC dubs onto the loop; PLAY starts and stops the transport.
- Hold SCL + a pad key: scrub that pad's hits under the playhead.
- OCT- / OCT+ follow the selected instrument (LFO toggles it). With pads selected, or on the SHUTTLE
  page, or while SCL is held, hold them to rewind / fast-forward; both together reset pitch bend. With the
  synth selected, tap them to shift the synth keys down one octave or up two (range -1 to +2); both together
  return to the home octave. The shift applies when a key goes down and is dubbed with the note.
  It is not stored in cassettes' settings, but dubbed notes keep their pitch.
- ARP: shuttle page. Key position sets speed: middle key = 1x, higher = faster forward (to 16x), lower = faster rewind.
- Knob: freak out (this replaces master volume).
- E6: pitch bend. E0: loop length (TAPE and SHUTTLE pages).
- Beat grid (TAPE and SHUTTLE pages, magnifier off): E1 sets the BPM (40-240) and E3 turns beat markers on or off. Markers are drawn on the progress bar, taller on every fourth beat. Display only; there is no click and it does not affect timing.
- SEQ toggles the micro-loop magnifier at the current playhead, without changing the cassette.
  On the TAPE or SHUTTLE page, E1 moves the active window backward or forward by 100 ms
  per step, including while stopped; E2 sets its width from 100 to 500 ms in 25 ms steps
  (default 250 ms). With the magnifier off, E2 sets the width instead and E1/E3 are the beat grid (below). The window wraps at
  the tape ends and creeps forward by 20 ms of tape per second while the
  transport is moving. Turn E3 either way to toggle HOLD, which freezes automatic creep
  without stopping the audio or E1 positioning; turn it again to resume. Stopping the
  transport also freezes creep. HOLD remains selected when the magnifier is turned off.
  The SEQ LED and the highlighted section of the progress bar indicate the mode.
  PLAY, shuttle, rewind, fast-forward and pitch bend still control the read head inside
  the window. Turning the mode off resumes normal playback at the current position.
- FX page: E0 level, E1 reverb send, E2 delay send, E3 delay time, E4 feedback, E5 reverb size.
- EDIT page: E0 wow, E1 flutter, E2 wobble, E3 hiss, E4 per-hit decay (255 = none; lower values fade each hit, without reducing its level on later loops).
- GLO opens the SAMPLES page: all eight pads in a list. E0 selects a pad (keys 1-8 also select and audition it when pads are selected), E1 volume, E2 reverb send, E3 delay send, E4 pitch (-12 to +12 semitones; changes playback speed and length).
- ENV opens BIAS HEAD and selects the synth. The 27 keys play chromatic notes C3-D5.
  E5 selects one of four banks: oscillator (E0 ratio, E1 flux, E2 detune, E3 attack,
  E4 release); magnetic core (E0 drive, E1 lag, E2 cutoff, E3 resonance); and head
  (E0 gap, E1 feedback, E2 Capstan Drag on/off, E3 reverb, E4 shimmer); motion
  (E0 flux envelope amount, E1 flux decay, E2 filter envelope amount, E3 filter decay,
  E4 core balance). The envelopes start at their signed amount and decay linearly to
  the base setting over 25–4000 ms; positive amounts give a brighter or more metallic
  attack, and negative amounts swell toward the base sound. The amount is clipped at
  the parameter limits. Core balance crossfades between cores A and B; 50% keeps the
  original equal mix. Zero envelope amounts and centred balance retain the original
  sound. Editing an envelope's amount or decay retriggers that envelope on sounding
  live notes; a zero amount produces no modulation. Turn head-bank E2 either way to toggle Capstan Drag;
  it starts off. With it on, three held keys slow the live synth, each additional key
  slows it further, and eight or more bring it to a halt over about two seconds.
  At two or fewer held keys it immediately returns to normal speed. The effect applies
  only to live synth playback: recorded notes replay without it. E6 remains tape bend.
  Reverb and shimmer apply to the synth only (pads and tape effects are untouched), live
  and dubbed: reverb is a ~6 s hall with a 220 Hz low cut, 50 ms pre-delay and 9.5 kHz
  damping; shimmer is a ~6 Hz vibrato up to about 50 cents.
  Hold a key to sustain it; live notes play even with the transport stopped or REC off,
  and respond to synth setting changes while sounding. Changes are smoothed over one
  audio block to reduce clicks. Press PLAY and REC to dub notes
  to the cassette. Each note captures its duration and key-down synth settings, so live
  edits made while holding it are not recorded and later edits do not change recorded notes.
  Synth notes cannot be recorded while
  micro-loop mode is enabled; turn it off first. Live notes still play in that mode.
  The tape renders up to six overlapping recorded hits or notes at once, and the synth
  page shows `TAPE FULL` if its 256-event capacity prevents a note from being stored.
- SAVE opens the cassette list. E0 selects one of ten slots; tap SAVE again to store the current loop, and PLAY to load the selected cassette. Hold SAVE for 1.2 s to clear the active loop.
- A cassette stores its loop length, dubbed pad hits and synth notes, and each pad's volume, reverb, delay and pitch from the SAMPLES page; loading restores them. Pad samples and the tape/pad effect pages remain shared with the active instrument.

## Simulator (test without a device)

`sim/` compiles the same engine, UI and cassette code to WebAssembly and runs it in a browser page.
The LCD, audio, LEDs and all controls are live; the keyboard and mouse stand in for the panel
(the control map is on the page). The pad sounds are synthesised in the page, not the device's sample bank.
The cassette reels follow loop progress: tape gathers on the right during forward playback and unwinds during reverse shuttle.
The cassette briefly glitches when the tape wraps around in either direction; this is visual only.
Simulator cassettes persist in this browser's local storage.
Existing version 1–4 simulator cassettes remain readable; saving uses version 5.
Older synth notes retain their original sound.

The synth is a seekable polyphonic approximation of the supplied Bias Head reference:
two detuned, oppositely modulated cores, a magnetic saturation/lag approximation, resonant
filter, exponential envelope and two bounded head-delay echoes. The 3.04 ratio is approximated
as 3.0 for a periodic wavetable. Because notes must play backwards and inside micro-loops,
the shared stateful transformer, feedback, stereo spread and tape-to-bias crosstalk are not
reproduced. Head feedback is not self-oscillating, and saturation/filtering are per voice
rather than shared. Flux and filter envelopes morph between precomputed magnetic
waveforms; their simultaneous effects are combined approximately rather than dynamically
recalculating the magnetic filter. The existing tape engine and its effects replace the reference's tape
buffer and tape mix. These choices change the sound; this is not an exact DSP port.

In VS Code: **Run and Debug** > "FM1 Tape simulator (Edge)" (or Chrome). It builds `sim/tape.wasm`, starts a
server on port 8123 and opens the page. Or run the task **Serve simulator** and open
`http://127.0.0.1:8123/index.html` (Command Palette > "Simple Browser: Show"). Rebuild after editing
`tape/` by rerunning the task. Click anywhere or press a computer key to start audio.

The cache uses 16-bit stereo PCM, up to about 5.3 MB for a 30 s loop. After recording or changing
effects, play forward through one full loop to refresh it before rewinding or fast-forwarding. The
LCD shows `WAIT` while it is being refreshed and `CACH` when ready; until then, fast transport omits
hiss and delay/reverb instead of layering them over the dry transport sound.
Micro-loop playback uses a ready cache when available; otherwise it renders the hit timeline.
It does not fill the cache, so leave the mode off for a full normal forward pass to refresh it.
Recorded synth notes require more processing as they overlap. Live voices and their release
tails are bounded and expire automatically; clearing the loop removes recorded events.
The cache cannot refresh while live synth voices or synth reverb tails are sounding, so
dense recordings with reverb may remain on `WAIT`. Reducing synth reverb and releasing the
keys can help the cache refresh; allow the existing reverb tail to fade first.

## Test

    powershell -ExecutionPolicy Bypass -File test\run.ps1
    powershell -ExecutionPolicy Bypass -File sim\build.ps1
    node test\sim_slots.js

Needs `pip install ziglang` and Node.js for the simulator slot-format test.
The host test writes `build\tape_demo.wav` and `build\ui_*.ppm`.

## Device integration

See the header comment in `tape/tape_app.c`. Pad samples must be provided as PCM
(`tape_app_set_pad`). The reference's SEA-compressed bank is not adapted yet. The device build must
also accommodate the 5.3 MB stereo cache; hardware memory availability has not been verified. Cassette
slots are runtime-only on device because the reference firmware already allocates the full user-flash
partition to projects, samples, and library data; the ten event timelines use about 70 KiB of RAM.
The device flash layout has not been changed.
