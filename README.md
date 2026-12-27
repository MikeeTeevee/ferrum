# FM1 Tape Loop

Firmware concept for the M-VAVE FM1: a live tape loop instrument. The upstream
[fm1_open](https://github.com/m-vave/fm1_open) is cloned into `reference/` (gitignored) and used only as a reference.

**Status:** the engine, UI and cassette animation are tested on a PC. The device
build can be compiled with the JieLi toolchain; performance changes still require
validation on hardware.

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
  button to skip it; that press is not sent to the instrument. Glitch timing follows
  elapsed time rather than LCD frame count, with bursts long enough for slower displays.
- On HOME, LFO toggles the keyboard between pads and the Bias Head synth; its LED is lit for synth.
  The selected instrument stays active when changing pages; ARP selects synth and GLO selects pads.
  SEL uses the keys for shuttle transport, EDIT uses pad keys to scrub, and SAVE reserves them for cassette controls.
  REC dubs onto the loop; PLAY starts and stops the transport.
- EDIT opens the scrub screen: its upper strip shows pad hits and its lower strip shows
  synth notes. Hold a pad key to erase that pad's hits under the playhead.
- OCT- / OCT+ follow the selected instrument (LFO toggles it). With pads selected, or on the SHUTTLE
  or SCRUB page, hold them to rewind / fast-forward; both together reset pitch bend. With the
  synth selected, tap them to shift the synth keys down one octave or up two (range -1 to +2); both together
  return to the home octave. The shift applies when a key goes down and is dubbed with the note.
  It is not stored in cassettes' settings, but dubbed notes keep their pitch.
- SEL: shuttle page. Key position sets speed: middle key = 1x, higher = faster forward (to 16x), lower = faster rewind. The stepped slider shows the active key and returns to the centre when keys are released.
- The master volume knob is left to the hardware. Freak out is E6 on the home (TAPE) page.
- E6: pitch bend on every page except TAPE (where it is freak out). E0: loop length (TAPE and SHUTTLE pages).
  On TAPE, turning E0 overlays subtle grey ticks on the play bar, disappearing 300 ms after the last turn; they spread apart as the loop gets longer. Beat markers remain visible above them.
- Cassette screens show Freak only on HOME, bend on the other pages except SCRUB, and
  speed outside SCRUB when the octave buttons control transport or the shuttle keys control speed.
  The SCRUB screen hides speed and bend, but their transport and E6 controls still work.
- Beat grid (TAPE and SHUTTLE pages, magnifier off): E1 sets the BPM (40-240). On TAPE, E2 toggles the beat markers and its indicator is grey when off, green when on; on SHUTTLE, E3 toggles them. Markers are drawn on the progress bar, taller on every fourth beat. Display only; there is no click and it does not affect timing.
- SEQ toggles the micro-loop magnifier at the current playhead, without changing the cassette.
  On the TAPE or SHUTTLE page, E1 moves the active window backward or forward by 100 ms
  per step, including while stopped; E2 sets its width from 100 to 500 ms in 25 ms steps
  (default 250 ms). With the magnifier off, E3 presets its width on TAPE; on SHUTTLE, E2 presets its width. The window wraps at
  the tape ends and creeps forward by 20 ms of tape per second while the
  transport is moving. Turn E3 either way to toggle HOLD, which freezes automatic creep
  without stopping the audio or E1 positioning; turn it again to resume. Stopping the
  transport also freezes creep. HOLD remains selected when the magnifier is turned off.
  The SEQ LED and the highlighted section of the progress bar indicate the mode.
  PLAY, shuttle, rewind, fast-forward and pitch bend still control the read head inside
  the window. Turning the mode off resumes normal playback at the current position.
- FX page: E0 unused, E1 reverb send, E2 delay send, E3 delay time, E4 feedback, E5 reverb size.
  Five knobs show the settings. Turning an effect encoder
  briefly replaces the cassette with the setting name and value (delay time is in milliseconds;
  the others are raw 0–255). Sends apply to the selected pad; the other settings are shared.
- ENV opens Tape FX: E0 toggles the tape effects (grey = off, green = on; initially off).
  E1–E5 are inactive while Tape FX is off, preserving their settings for the next time it is enabled.
  When enabled, the green toggle is shown for two seconds before the settings appear.
  Five knobs show the settings beneath the cassette; turning an effect encoder briefly
  replaces the cassette graphic with its name and raw 0–255 value.
  E1 wow, E2 flutter, E3 wobble, E4 hiss, E5 per-hit decay (255 = none; lower values
  fade each hit, without reducing its level on later loops). When enabled, these effects
  run during PLAY, including REC + PLAY; decay affects replayed pads, not live pads.
  Rewind and fast-forward can still play effects already captured in the tape cache.
- GLO opens the SAMPLES page: all 16 pads in two banks of eight (A = 1-8, B = 9-16, the procedural haunting voices in `tape/pads_b.c`). Pressing GLO again flips between banks A and B. E0 selects a pad (keys 1-16 also select and audition it when pads are selected), E2 volume, E3 reverb send, E4 delay send, E5 pitch (-12 to +12 semitones; changes playback speed and length).
- ARP opens BIAS HEAD and selects the synth. The 27 keys play chromatic notes C3-D5.
  The parameter knobs remain visible in the panel's layout: E1 at bottom left and E2-E5
  in a square on the right. An edited value appears temporarily at the top right.
  E0 selects one of four banks: oscillator (E1 ratio, E2 flux, E3 detune, E4 attack,
  E5 release); magnetic core (E2 drive, E3 lag, E4 cutoff, E5 resonance); and head
  (E1 gap, E2 feedback, E3 Capstan Drag on/off, E4 reverb, E5 shimmer); motion
  (E1 flux envelope amount, E2 flux decay, E3 filter envelope amount, E4 filter decay,
  E5 core balance). The envelopes start at their signed amount and decay linearly to
  the base setting over 25–4000 ms; positive amounts give a brighter or more metallic
  attack, and negative amounts swell toward the base sound. The amount is clipped at
  the parameter limits. Core balance crossfades between cores A and B; 50% keeps the
  original equal mix. Zero envelope amounts and centred balance retain the original
  sound. Editing an envelope's amount or decay retriggers that envelope on sounding
  live notes; a zero amount produces no modulation. Turn head-bank E3 either way to toggle Capstan Drag;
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
  Repeating a pitch restarts its voice and fades the previous instance over four audio blocks
  instead of retaining its full release; if all release-tail slots are occupied, the oldest
  tail is reused first.
  To protect audio timing, live synth feedback echoes are disabled while four or more
  live notes (including release tails) overlap. On the device, the four-voice synth
  limit includes release tails and recorded notes: live keys take priority over tape
  playback, and a new key stops the oldest live voice when necessary. At the limit,
  synth feedback and live patch-edit crossfades are bypassed to reduce processing.
  Synth notes cannot be recorded while
  micro-loop mode is enabled; turn it off first. Live notes still play in that mode.
  The tape renders up to six overlapping recorded hits or notes at once, and the synth
  page shows `TAPE FULL` if its 256-event capacity prevents a note from being stored.
- SAVE opens the cassette list. E0 selects a slot (four on the device, ten in the simulator); tap SAVE again to store the current loop, and PLAY to load the selected cassette. The affected row briefly shows SAVING or LOADING. Loading an empty slot starts a blank loop with the current length and pad settings, replacing the active loop. Save first to keep it. Hold SAVE for 1.2 s to clear the active loop.
- A cassette stores its loop length, dubbed pad hits and synth notes, and each pad's volume, reverb, delay and pitch from the SAMPLES page; loading restores them. Pad samples and the tape/pad effect pages remain shared with the active instrument.

## Simulator (test without a device)

`sim/` compiles the same engine, UI and cassette code to WebAssembly and runs it in a browser page.
The LCD, audio, LEDs and all controls are live; the keyboard and mouse stand in for the panel
(the control map is on the page). The simulator arranges the LCD, encoders, buttons and
27 keys like the FM1 with a black panel; the panel scrolls horizontally on narrow screens. The pad sounds are
synthesised in the page, not the device's sample bank.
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
The delay and both reverbs sleep independently once their buffers and tails have fallen to
digital silence, and resume on new input. Very low-level fixed-point feedback and DC residues
are cleared instead of ringing indefinitely.

## Test

    powershell -ExecutionPolicy Bypass -File test\run.ps1
    powershell -ExecutionPolicy Bypass -File sim\build.ps1
    node test\sim_slots.js

Needs `pip install ziglang` and Node.js for the simulator slot-format test.
The host test writes `build\tape_demo.wav` and `build\ui_*.ppm`.

## Device integration

`device\build.ps1 -Toolchain C:\JL\pi32` forks `reference\fm1_open` into `build\device`, adds the
`tape/` sources, routes the audio block and control task to Ferrum, and runs the reference firmware
build with its SRAM/BLE/USB checks. It builds `build\device\fm1_open\build\dx7\sdk.elf` and
`build\device\fm1_open\build\dx7\generated\FM1_OFFICIAL_OPEN.fwsc` for local hardware testing.
Add `-Package -SourceUrl <https url of the source archive>` to build the distributable web workbench
(the URL must serve this exact source).

The device build uses the `TAPE_DEVICE` profile in `tape/tape.h` (4 cassette slots of 128 hits,
8192-frame delay, 12 synth wave cache entries shared across banks, 512-frame source
windows). Larger pad reads are split into windows without changing playback.
The device reads individual PCM8 samples when a high-speed block would span more
than twice its output length, avoiding copies of source samples it cannot use.
Shuttle playback still uses linear interpolation without speed-dependent
anti-alias filtering.
The device wrapper requires at least 96 KiB of runtime heap, above the SDK's 48 KiB
minimum: hardware startup has failed with roughly 90 KB free. Keep this headroom
when adding static buffers. No stereo cache is
bound, so recorded audio is always rendered live. The reference's SEA sample bank is not used; both
banks are generated at start-up from `tape/pads_b.c` as 8-bit 11 kHz audio, trimmed to 150 ms per
voice to fit RAM. Generation runs in 12-sample background chunks with its own ~3.6 KB
scratch buffer: it no longer mutes the synth throughout startup or clears the tape's
delay buffer. Pads become available individually as they finish loading; generating
all pads can still take time. LCD transfers use 8-row bands to preserve startup
heap, with a bounded nonblocking flush. Unchanged bands are skipped using compact
signatures, and the generated splash mark is stored as a `const` run table rather
than a writable RAM bitmap.
The stock device splash uses a static logo and wordmark to keep the firmware below
the FM-1 layout limit; the host and simulator retain the animated glitch splash.
Device polyphony and overload recovery are still under investigation. Repeated
audio overruns trigger an `AUDIO OVERRUN` warning and clear the output buffers, but this recovery
has not yet been verified on hardware. Cassette slots are
runtime-only on device because the reference firmware already allocates the full user-flash
partition. The device flash layout has not been changed.

On the device, a new magnetic synth waveform is prepared incrementally outside the audio interrupt,
in 256-sample chunks (32 control calls per waveform), rather than 4096-sample bursts.
The synth page displays `LOADING` while this is happening. An uncached live note sounds immediately
using a simpler temporary tone, then crossfades to the magnetic waveform once ready; recorded notes
still wait for their waveform. Older recorded synth formats still use synchronous waveform generation.
Recorded magnetic synth feedback calculates envelopes across each audio block, retaining the same
sound and reverse playback; the device performance benefit still needs hardware measurement.

The device displays a battery icon and `ADC` reading on each instrument screen, refreshed once per
second. This is the raw 0–1023 battery input, not a charge percentage or a charging indicator;
`ADC ERR` means the input is outside that range. Fully charged and low-battery readings from the
hardware are needed to calibrate a useful charge meter. The simulator does not show this diagnostic.
