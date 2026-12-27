/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/*
 * Device glue for the FM1, built against the reference SDK headers
 * (sdk/include/fm1.h). Audio timing still requires validation on hardware.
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
#include "pads_b.h"
#ifndef FERRUM_DIAG
#define FERRUM_DIAG 0   /* 1: silent audio, 2: audio but no pad generation (bring-up bisect) */
#endif
#if FERRUM_DIAG == 10
#include "fm1_engine_control.h"
static volatile uint8_t test_tone_key;
#endif
#if FERRUM_DIAG == 11
static volatile uint8_t diagnostic_key;
static volatile uint32_t diagnostic_peak;
#endif
#if FERRUM_DIAG == 11 || (FERRUM_DIAG == 12 && defined(TAPE_DEVICE) && !defined(__wasm__))
static void diagnostic_digits(char *out, unsigned value, unsigned digits)
{
    while (digits) {
        out[--digits] = (char)('0' + value % 10U);
        value /= 10U;
    }
}
#endif
#if FERRUM_DIAG == 12 && defined(TAPE_DEVICE) && !defined(__wasm__)
extern volatile uint32_t ferrum_profile_synth, ferrum_profile_fx;
#endif
volatile uint32_t ferrum_rtmax, ferrum_btk;   /* render timing, written by the audio interrupt */
#ifdef TAPE_DEVICE
#include "instrument.h"
#if !defined(__wasm__)
#include "board/fm1_audio.h"
#endif
/* The firmware build requires these runtime services to stay linked. The old
   screen referenced them; this table keeps them alive. */
#ifndef TAPE_HOST
const void *const tape_keep_linked[] __attribute__((used)) = {
    (const void *)fm1_ble_set_role, (const void *)fm1_ble_scan, (const void *)fm1_ble_connect,
    (const void *)fm1_ble_disconnect, (const void *)fm1_ble_forget_bonds,
    (const void *)fm1_ble_get_status, (const void *)fm1_ble_get_device,
    (const void *)fm1_bluetooth_configure, (const void *)fm1_bluetooth_get_status,
    (const void *)groove_tuning_capture, (const void *)groove_tuning_apply,
    (const void *)groove_project_apply_edit,
};
#endif
#endif

static struct tape tape;
static struct tape_ui ui;
enum { SCREEN_BAND_ROWS = 8 };
enum { SCREEN_BANDS = FM1_SCREEN_HEIGHT / SCREEN_BAND_ROWS };
_Static_assert(FM1_SCREEN_WIDTH * SCREEN_BAND_ROWS <= FM1_SCREEN_DMA_PIXELS, "LCD band capacity");
_Static_assert(FM1_SCREEN_HEIGHT % SCREEN_BAND_ROWS == 0, "LCD height must contain whole bands");
_Static_assert(SCREEN_BANDS <= 32, "LCD dirty-band mask capacity");
static uint16_t band[FM1_SCREEN_WIDTH * SCREEN_BAND_ROWS];
struct screen_signature { uint32_t hash, rotated; };
static struct screen_signature screen_signatures[SCREEN_BANDS];
static uint32_t screen_signature_valid;
static unsigned band_y, frame_active;
static uint32_t last_frame_ms, led_cache = 0xffffffffU;
static volatile uint8_t pad_busy, ready;
#ifdef TAPE_DEVICE
static uint32_t battery_sample_at;
static uint8_t battery_sampled;
#endif

static struct screen_signature screen_band_signature(const uint16_t *pixels)
{
    struct screen_signature signature = { 2166136261U, 0x9e3779b9U };
    for (unsigned i = 0; i < FM1_SCREEN_WIDTH * SCREEN_BAND_ROWS; ++i) {
        uint32_t pixel = pixels[i];
        signature.hash = (signature.hash << 5) - signature.hash + pixel;
        signature.rotated = (signature.rotated << 7) | (signature.rotated >> 25);
        signature.rotated ^= pixel + i;
    }
    return signature;
}

/* Audio interrupt: renders one block of interleaved Q23 stereo. */
FM1_AUDIO_CODE int tape_app_render(int32_t *out)
{
    /* The audio interrupt can fire before init finishes; the zeroed engine state would divide by zero. */
    if (!ready || pad_busy || FERRUM_DIAG == 1) {
        memset(out, 0, FM1_BLOCK_WORDS * sizeof(int32_t));
        return 0;
    }
#if FERRUM_DIAG == 10
    static unsigned phase;
    for (unsigned i = 0; i < FM1_BLOCK_FRAMES; ++i) {
        int32_t sample = test_tone_key ? (phase < 100U ? 262144 : -262144) : 0;
        out[2U * i] = out[2U * i + 1U] = sample;
        if (++phase == 200U) phase = 0;
    }
#else
    tape_render(&tape, out);
#if FERRUM_DIAG == 11
    if (diagnostic_key) {
        uint32_t peak = diagnostic_peak;
        for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i) {
            int32_t sample = out[i];
            uint32_t magnitude = (uint32_t)(sample < 0 ? -sample : sample) >> 8;
            if (magnitude > peak) peak = magnitude;
        }
        diagnostic_peak = peak;
    }
#endif
#endif
    return 0;
}

/* Bind a pad to a PCM source. The audio block outputs silence while the source changes. */
void tape_app_set_pad(unsigned pad, const int16_t *pcm, unsigned frames, unsigned rate)
{
    struct tape_pad_source src = { tape_pcm_read, (void *)pcm, frames, rate };
    pad_busy = 1;
    tape_pad_set_source(&tape, pad, &src);
    pad_busy = 0;
}

#ifdef TAPE_DEVICE
#define PAD_RATE_DEV 11025U
#define BANK_A_CAP_MS 150U
#define BANK_B_CAP_MS 150U
#ifndef PAD_DEV_BYTES
#define PAD_DEV_BYTES (16U * (PAD_RATE_DEV * BANK_A_CAP_MS / 1000U))
#endif
__attribute__((unused)) static int8_t pad_pcm_dev[PAD_DEV_BYTES];

/* Keep startup generation independent of the audio delay line and live synth. */
enum { PADS_CHUNK = 12, PAD_SCRATCH_WORDS = PAD_RATE_DEV * 162U / 1000U + 8U };
static int16_t pad_scratch[PAD_SCRATCH_WORDS];
static uint8_t pad_generating;
#if FERRUM_DIAG >= 3 && FERRUM_DIAG != 9 && FERRUM_DIAG != 11 && FERRUM_DIAG != 12 /* bisect: same flow, no float code */
static int8_t* d3; static unsigned d3n;
static int stub_begin(unsigned v, unsigned r, unsigned n, int16_t *a, int8_t *o, int16_t *s, unsigned w) { (void)v; (void)r; (void)a; (void)s; (void)w; d3 = o; d3n = n; return 0; }
static unsigned stub_run(unsigned m) { (void)m; for (unsigned i = 0; i < d3n; ++i) d3[i] = (i & 32) ? 40 : -40; d3n = 0; return 0; }
#define padgen_begin stub_begin
#define padgen_run stub_run
#endif
static unsigned pad_next, pad_used, pad_n;
static int8_t *pad_dst;
__attribute__((unused)) static void pads_step(void)
{
    if (!pad_generating) {
        if (pad_next >= 16) return;
        unsigned pad = pad_next, v = pad & 7U, bank_b = pad >> 3;
        pad_n = bank_b ? bankb_frames(v, PAD_RATE_DEV, BANK_B_CAP_MS) : banka_frames(v, PAD_RATE_DEV, BANK_A_CAP_MS);
        pad_dst = pad_pcm_dev + pad_used;
        if (pad_used + pad_n > sizeof pad_pcm_dev) {
            memcpy(ui.dbg, "PAD MEMORY FULL", sizeof "PAD MEMORY FULL");
            ++pad_next;
            return;
        }
        pad_generating = 1;
        if (padgen_begin(v + (bank_b ? 0 : 8), PAD_RATE_DEV, pad_n, NULL, pad_dst, pad_scratch, PAD_SCRATCH_WORDS)) {
            memcpy(ui.dbg, "PAD INIT ERROR", sizeof "PAD INIT ERROR");
            pad_generating = 0;
            ++pad_next;
        }
        return;
    }
    if (padgen_run(PADS_CHUNK)) return;
#if FERRUM_DIAG != 6
    struct tape_pad_source src = { tape_pcm8_read, pad_dst, pad_n, PAD_RATE_DEV };
    pad_busy = 1;
    __asm__ volatile("" ::: "memory");
    tape_pad_set_source(&tape, pad_next, &src);
    __asm__ volatile("" ::: "memory");
    pad_busy = 0;
#endif
    pad_used += pad_n;
    ++pad_next;
    pad_generating = 0;
}
#endif
void tape_app_init(void)
{
    fm1_controls_init();
    for (unsigned key = 0; key < 41; ++key) fm1_led_set(key, 0);
    fm1_screen_init();
    screen_signature_valid = 0;
    tape_init(&tape);
    /* No cache is bound: the stock FM-1 has no RAM for it, so processed
       reverse/FF/delay playback renders live from the hit timeline instead. */
    tape_ui_init(&ui, &tape);
#ifdef TAPE_DEVICE
    battery_sampled = 0;
#endif
    ready = 1;
}

/* Control task, any rate. Reads panel, updates UI at ~30 fps and streams screen bands. */
void tape_app_step(void)
{
    struct fm1_controls c;
    uint32_t now = fm1_millis();
    fm1_controls_read(&c);
    groove_master_update(c.knob);   /* the output stage scales by this; it starts at 0 (muted) */
#ifdef TAPE_DEVICE
    if (!battery_sampled || now - battery_sample_at >= 1000U) {
        ui.battery_adc = c.battery;
        battery_sample_at = now;
        battery_sampled = 1;
    }
#endif
#if defined(TAPE_DEVICE) && !defined(__wasm__)
    {
        static uint32_t previous_overruns, warning_until;
        static unsigned overrun_ticks;
        struct fm1_audio_stats stats;
        fm1_audio_stats_read(&stats);
        uint32_t overruns = stats.overruns - previous_overruns;
        overrun_ticks = overruns ? overrun_ticks + 1U : 0U;
        if (overruns >= 4U || overrun_ticks >= 3U) {
            fm1_audio_suspend();
            fm1_audio_resume();
            warning_until = now + 1000U;
            overrun_ticks = 0;
        }
        previous_overruns = stats.overruns;
        ui.audio_overload = warning_until && (int32_t)(now - warning_until) < 0;
    }
#endif
#if FERRUM_DIAG == 10
    {
        unsigned level = fm1_engine_output_level();
        test_tone_key = c.keys != 0;
        memcpy(ui.dbg, "KEY 0 VOL 000", sizeof "KEY 0 VOL 000");
        ui.dbg[4] = test_tone_key ? '1' : '0';
        ui.dbg[10] = (char)('0' + level / 100U % 10U);
        ui.dbg[11] = (char)('0' + level / 10U % 10U);
        ui.dbg[12] = (char)('0' + level % 10U);
    }
#endif
#if FERRUM_DIAG == 11
    {
        static uint8_t previous_key;
        static uint32_t initial_overruns;
        struct fm1_audio_stats stats;
        unsigned sources = 0;
        uint8_t key = c.keys != 0;
        fm1_audio_stats_read(&stats);
        if (key && !previous_key) {
            diagnostic_peak = 0;
            ferrum_rtmax = 0;
            initial_overruns = stats.overruns;
        }
        diagnostic_key = key;
        previous_key = key;
        for (unsigned i = 0; i < TAPE_PADS; ++i)
            if (tape.pad[i].src.frames) ++sources;
        memcpy(ui.dbg, "P00 S00000 R00000 O00000", sizeof "P00 S00000 R00000 O00000");
        diagnostic_digits(ui.dbg + 1, sources, 2);
        diagnostic_digits(ui.dbg + 5, diagnostic_peak, 5);
        diagnostic_digits(ui.dbg + 12, ferrum_rtmax / 1000U, 5);
        diagnostic_digits(ui.dbg + 19, stats.overruns - initial_overruns, 5);
    }
#endif
#if FERRUM_DIAG == 12 && defined(TAPE_DEVICE) && !defined(__wasm__)
    {
        static uint8_t previous_key;
        static uint32_t initial_overruns;
        struct fm1_audio_stats stats;
        uint8_t key = c.keys != 0;
        fm1_audio_stats_read(&stats);
        if (key && !previous_key) {
            ferrum_profile_synth = ferrum_profile_fx = ferrum_rtmax = 0;
            initial_overruns = stats.overruns;
        }
        previous_key = key;
        memcpy(ui.dbg, "Y00000 F00000 R00000 O00000", sizeof "Y00000 F00000 R00000 O00000");
        diagnostic_digits(ui.dbg + 1, ferrum_profile_synth / 1000U, 5);
        diagnostic_digits(ui.dbg + 8, ferrum_profile_fx / 1000U, 5);
        diagnostic_digits(ui.dbg + 15, ferrum_rtmax / 1000U, 5);
        diagnostic_digits(ui.dbg + 22, stats.overruns - initial_overruns, 5);
    }
#endif
#if defined(TAPE_DEVICE) && (FERRUM_DIAG == 0 || (FERRUM_DIAG >= 3 && FERRUM_DIAG != 7 && FERRUM_DIAG != 10))
    if (FERRUM_DIAG != 4 || now == 0xfffffff0U) pads_step(); /* diag 4: linked, never run */
#endif
#ifdef TAPE_DEVICE
    tape_synth_prepare(&tape);
#endif
#if FERRUM_DIAG == 7 /* bisect: only extra bss, no pad code */
    { static uint8_t dummy[8000]; dummy[now & 7U]++; }
#endif
#if FERRUM_DIAG == 9
    {
        static uint32_t last_dbg;
        if (now - last_dbg >= 500U) {
            struct fm1_audio_stats st;
            last_dbg = now;
            fm1_audio_stats_read(&st);
            char *d = ui.dbg;
            uint32_t v[4] = { st.blocks, st.overruns, ferrum_rtmax / 1000U, ferrum_btk / 1000U };
            ferrum_rtmax = 0;
            static const char tag[4] = { 'B', 'O', 'R', 'K' };
            for (unsigned k = 0; k < 4; ++k) {
                char tmp[10]; unsigned n = 0; uint32_t x = v[k];
                *d++ = tag[k];
                do { tmp[n++] = (char)('0' + x % 10U); x /= 10U; } while (x && n < 9);
                while (n) *d++ = tmp[--n];
                *d++ = ' ';
            }
            *d = 0;
        }
    }
#endif
    tape_ui_update(&ui, (const struct tape_controls *)&c, now);

    if (!frame_active && now - last_frame_ms >= 33U) {
        last_frame_ms = now;
        tape_ui_frame(&ui);
        band_y = 0;
        frame_active = 1;
    }
    uint32_t paint_started = fm1_millis();
    while (frame_active) {
        int pending = fm1_screen_pending();
        if (pending) {
            if (pending < 0) {
                memcpy(ui.dbg, "LCD ERROR", sizeof "LCD ERROR");
                screen_signature_valid = 0;
                frame_active = 0;
            }
            break;
        }
        tape_ui_paint(&ui, band_y, SCREEN_BAND_ROWS, band);
        unsigned index = band_y >> 3;
        struct screen_signature signature = screen_band_signature(band);
        uint32_t bit = 1U << index;
        if ((screen_signature_valid & bit) &&
            screen_signatures[index].hash == signature.hash &&
            screen_signatures[index].rotated == signature.rotated) {
            band_y += SCREEN_BAND_ROWS;
            if (band_y >= FM1_SCREEN_HEIGHT) frame_active = 0;
            if (fm1_millis() - paint_started >= 4U) break;
            continue;
        }
        int result = fm1_screen_submit(0, band_y, FM1_SCREEN_WIDTH, SCREEN_BAND_ROWS, band,
                                       FM1_SCREEN_WIDTH * SCREEN_BAND_ROWS);
        if (result) {
            if (result < 0) {
                memcpy(ui.dbg, "LCD ERROR", sizeof "LCD ERROR");
                screen_signature_valid = 0;
                frame_active = 0;
            }
            break;
        }
        screen_signatures[index] = signature;
        screen_signature_valid |= bit;
        band_y += SCREEN_BAND_ROWS;
        if (band_y >= FM1_SCREEN_HEIGHT) frame_active = 0;
        if (fm1_millis() - paint_started >= 4U) break;
    }

    uint32_t leds = tape_ui_leds(&ui);
    if (leds != led_cache) {
        for (unsigned k = 0; k < 14; ++k) fm1_led_set(k, (leds >> k) & 1U);
        led_cache = leds;
    }
}
