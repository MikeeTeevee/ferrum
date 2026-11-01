/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* WebAssembly wrapper: runs the real tape engine, UI and cassette in a browser. */
#include <stdint.h>
#include "tape.h"
#include "tape_ui.h"

#define EXPORT(n) __attribute__((export_name(n)))
enum { PAD_MAX = 64000, AUDIO_MAX = 4096 };

static struct tape tape;
static struct tape_ui ui;
static struct tape_controls ctl;
static int16_t pad_pcm[TAPE_PADS][PAD_MAX];
static uint16_t pixels[TAPE_UI_W * TAPE_UI_H];
static float audio[2 * AUDIO_MAX];
static int32_t block[FM1_BLOCK_FRAMES * 2];

/* Freestanding build: with -mbulk-memory these lower to memory.copy / memory.fill. */
void *memcpy(void *dst, const void *src, size_t n) { return __builtin_memcpy(dst, src, n); }
void *memset(void *dst, int c, size_t n) { return __builtin_memset(dst, c, n); }

EXPORT("sim_init") void sim_init(void)
{
    tape_init(&tape);
    tape_ui_init(&ui, &tape);
}

/* JS writes pad samples here (mono int16 at 32 kHz), then calls sim_pad_commit. */
EXPORT("sim_pad_ptr") int16_t *sim_pad_ptr(unsigned pad) { return pad_pcm[pad % TAPE_PADS]; }
EXPORT("sim_pad_max") unsigned sim_pad_max(void) { return PAD_MAX; }
EXPORT("sim_pad_commit") void sim_pad_commit(unsigned pad, unsigned frames)
{
    struct tape_pad_source src = { tape_pcm_read, pad_pcm[pad], frames > PAD_MAX ? PAD_MAX : frames, 32000 };
    tape_pad_set_source(&tape, pad, &src);
}

EXPORT("sim_input") void sim_input(uint32_t keys, uint32_t buttons, unsigned knob)
{
    ctl.keys = keys; ctl.buttons = buttons; ctl.knob = (uint16_t)knob;
}
EXPORT("sim_encoder") void sim_encoder(unsigned i, int delta)
{
    if (i < 7) ctl.encoders[i] = (int16_t)(ctl.encoders[i] + delta);
}
EXPORT("sim_update") void sim_update(uint32_t now_ms)
{
    tape_ui_update(&ui, &ctl, now_ms);
    for (unsigned i = 0; i < 7; ++i) ctl.encoders[i] = 0;
}
EXPORT("sim_leds") uint32_t sim_leds(void) { return tape_ui_leds(&ui); }

/* Paints the whole 240x240 RGB565 frame, one 16-row band at a time like the device. */
EXPORT("sim_frame") uint16_t *sim_frame(void)
{
    tape_ui_frame(&ui);
    for (unsigned y = 0; y < TAPE_UI_H; y += 16) tape_ui_paint(&ui, y, 16, pixels + y * TAPE_UI_W);
    return pixels;
}

/* Renders n frames (multiple of 128) as float: left in [0,n), right in [n,2n). */
EXPORT("sim_audio_ptr") float *sim_audio_ptr(void) { return audio; }
EXPORT("sim_render") void sim_render(unsigned n)
{
    if (n > AUDIO_MAX) n = AUDIO_MAX;
    for (unsigned base = 0; base + FM1_BLOCK_FRAMES <= n; base += FM1_BLOCK_FRAMES) {
        tape_render(&tape, block);
        for (unsigned i = 0; i < FM1_BLOCK_FRAMES; ++i) {
            audio[base + i] = (float)block[2 * i] * (1.0f / 8388608.0f);
            audio[n + base + i] = (float)block[2 * i + 1] * (1.0f / 8388608.0f);
        }
    }
}
