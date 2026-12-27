/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Bank B percussion: eight procedural "haunting" voices rendered into PCM at start-up. */
#ifndef TAPE_PADS_B_H
#define TAPE_PADS_B_H
#include <stdint.h>

enum { BANKB_VOICES = 8 };

/* Frames for `voice` at `rate`, limited to `cap_ms` (0 = natural length). */
unsigned bankb_frames(unsigned voice, unsigned rate, unsigned cap_ms);
/* Scratch int16 words needed for `rate`. */
unsigned bankb_scratch_words(unsigned rate);
/* Renders `frames` samples (from bankb_frames) into out16 or out8 (the other is NULL).
   Returns 0, or -1 if the scratch is too small. A shortened voice fades out at its end. */
int bankb_render(unsigned voice, unsigned rate, unsigned frames,
                 int16_t *out16, int8_t *out8, int16_t *scratch, unsigned scratch_words);

/* Bank A (pads 1-8), same signatures. */
unsigned banka_frames(unsigned voice, unsigned rate, unsigned cap_ms);
int banka_render(unsigned voice, unsigned rate, unsigned frames,
                 int16_t *out16, int8_t *out8, int16_t *scratch, unsigned scratch_words);

/* Resumable rendering: voice 0-7 = bank B, 8-15 = bank A. Begin, then call run until it returns 0. */
int padgen_begin(unsigned voice, unsigned rate, unsigned frames,
                 int16_t *out16, int8_t *out8, int16_t *scratch, unsigned scratch_words);
unsigned padgen_run(unsigned max_frames);   /* frames still to render */

#endif
