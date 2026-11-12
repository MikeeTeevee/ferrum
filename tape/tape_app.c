/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/*
 * Device glue for the FM1. NOT BUILT OR TESTED: it needs the JieLi toolchain and
 * hardware. It is written against the reference SDK headers (sdk/include/fm1.h).
 *
 * Integration points in a fork of the reference app:
 *   1. app/board/audio.c, fm1_audio_irq(): replace
 *          fm1_engine_render(rendered, FM1_BLOCK_FRAMES)
 *      with
 *          tape_app_render(rendered)
 *      and keep the fm1_output_mix() call that follows (USB/Bluetooth mixing).
 *   2. The control task: call tape_app_init() once, then tape_app_step() on every
 *      control tick instead of groove_screen_control().
 */
#include <string.h>
#include "fm1.h"
#include "tape.h"
#include "tape_ui.h"

static struct tape tape;
static struct tape_ui ui;
static int16_t tape_cache[TAPE_MAX_SECONDS * TAPE_RATE * 2];
static uint16_t band[FM1_SCREEN_DMA_PIXELS];
static unsigned band_y, frame_active;
static uint32_t last_frame_ms, led_cache = 0xffffffffU;

/* Audio interrupt: renders one block of interleaved Q23 stereo. */
int tape_app_render(int32_t *out)
{
    tape_render(&tape, out);
    return 0;
}

/* Bind a pad to a PCM source. Mutes the audio IRQ while the pointer changes. */
void tape_app_set_pad(unsigned pad, const int16_t *pcm, unsigned frames, unsigned rate)
{
    struct tape_pad_source src = { tape_pcm_read, (void *)pcm, frames, rate };
    fm1_audio_suspend();
    tape_pad_set_source(&tape, pad, &src);
    fm1_audio_resume();
}

void tape_app_init(void)
{
    tape_init(&tape);
    tape_cache_bind(&tape, tape_cache, TAPE_MAX_SECONDS * TAPE_RATE);
    tape_ui_init(&ui, &tape);
    /* Pads stay silent until tape_app_set_pad() is called, e.g. from the sample bank. */
}

/* Control task, any rate. Reads panel, updates UI at ~30 fps and streams 16-row bands. */
void tape_app_step(void)
{
    struct fm1_controls c;
    uint32_t now = fm1_millis();
    fm1_controls_read(&c);
    tape_ui_update(&ui, (const struct tape_controls *)&c, now);

    if (!frame_active && now - last_frame_ms >= 33U) {
        last_frame_ms = now;
        tape_ui_frame(&ui);
        band_y = 0;
        frame_active = 1;
    }
    if (frame_active && fm1_screen_pending() == 0) {
        tape_ui_paint(&ui, band_y, 16, band);
        if (fm1_screen_submit(0, band_y, FM1_SCREEN_WIDTH, 16, band, FM1_SCREEN_DMA_PIXELS) == 0) {
            band_y += 16;
            if (band_y >= FM1_SCREEN_HEIGHT) frame_active = 0;
        }
    }

    uint32_t leds = tape_ui_leds(&ui);
    if (leds != led_cache) {
        for (unsigned k = 0; k < 14; ++k) fm1_led_set(k, (leds >> k) & 1U);
        led_cache = leds;
    }
}
