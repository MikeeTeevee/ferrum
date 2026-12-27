# M-VAVE FM-1 Firmware Context

The device application is in `tape/`; `sim/` is a host/WebAssembly harness, not
the firmware memory profile. Keep device-specific conclusions scoped to the
`TAPE_DEVICE` build and the FM1 SDK.

## Real-time and allocation constraints

- Keep audio rendering bounded and deterministic. The audio interrupt must not
  block, allocate, lock, log, access the display, or perform Flash writes.
- Use fixed-size buffers and bounded work. Do not add heap allocation to the
  device application or real-time paths.
- Keep audio DSP integer/fixed-point where practical. `pads_b.c` generates pad
  samples incrementally from the control task; do not move that work into the
  audio interrupt or replace its math without checking sound and timing.
- Keep display composition and control polling outside the audio interrupt.
  `fm1_screen_submit` is asynchronous: do not touch its pixel buffer until
  `fm1_screen_pending()` reports completion.

## Memory placement and data layout

- Mark immutable fonts, sprites, and lookup tables `const`; avoid copying
  immutable data into writable buffers.
- FM1 SDK exception: initialized data used by audio during Flash programming
  may need `FM1_AUDIO_DATA` / `.volatile_ram.fm1`, even when it is `const`.
  Preserve that safety requirement rather than forcing such data into Flash.
- Account for static buffers, `struct tape`, delay/reverb state, synth caches,
  and the 96 KiB runtime-heap minimum enforced by `device/build.ps1`. Check both
  BSS and linker reports when changing device storage.
- Avoid packed structs and field reordering as blind optimizations. Verify
  target ABI, alignment, serialized formats, and measured savings first.

## Optimization and validation

- Avoid `printf`/`sprintf`, libm calls, and unbounded or recursive work in
  firmware paths. Prefer existing integer helpers and tables over pulling in
  large library implementations.
- Use `static inline` only for small, measured hot helpers. Use `restrict` only
  when non-aliasing is guaranteed by every caller.
- Preserve the asynchronous, bounded LCD transfer path and audio behavior.
- Run `powershell -ExecutionPolicy Bypass -File test\run.ps1` for engine/device
  regression tests and `powershell -ExecutionPolicy Bypass -File sim\build.ps1`
  for the simulator build. A device firmware build also requires the JieLi
  toolchain; see `device\build.ps1`.
