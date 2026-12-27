/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* WebAssembly wrapper: runs the real tape engine, UI and cassette in a browser. */
#include <stdint.h>
#include "tape.h"
#include "tape_ui.h"
#include "pads_b.h"

#define EXPORT(n) __attribute__((export_name(n)))
enum { PAD_MAX = 80000, AUDIO_MAX = 4096 };

static struct tape tape;
static struct tape_ui ui;
static struct tape_controls ctl;
static int16_t tape_cache[TAPE_MAX_SECONDS * TAPE_RATE * 2];
static int16_t pad_pcm[TAPE_PADS][PAD_MAX];
static uint32_t slot_io[2 + TAPE_PADS + 9 * TAPE_MAX_HITS];
static struct tape_pad_mix slot_mix[TAPE_PADS];
static struct tape_hit slot_hits[TAPE_MAX_HITS];
static uint16_t pixels[TAPE_UI_W * TAPE_UI_H];
static float audio[2 * AUDIO_MAX];
static int32_t block[FM1_BLOCK_FRAMES * 2];

/* Freestanding build: with -mbulk-memory these lower to memory.copy / memory.fill. */
void *memcpy(void *dst, const void *src, size_t n) { return __builtin_memcpy(dst, src, n); }
void *memset(void *dst, int c, size_t n) { return __builtin_memset(dst, c, n); }

void sim_pad_commit(unsigned pad, unsigned frames);
EXPORT("sim_init") void sim_init(void)
{
    tape_init(&tape);
    tape_cache_bind(&tape, tape_cache, TAPE_MAX_SECONDS * TAPE_RATE);
    tape_ui_init(&ui, &tape);
    /* Both banks are generated here; the idle delay line is the scratch memory. */
    for (unsigned v = 0; v < BANKB_VOICES; ++v) {
        unsigned fa = banka_frames(v, 32000, 0), fb = bankb_frames(v, 32000, 0);
        if (fa <= PAD_MAX && !banka_render(v, 32000, fa, pad_pcm[v], NULL, tape.delay_buf, TAPE_DELAY_FRAMES))
            sim_pad_commit(v, fa);
        if (fb <= PAD_MAX && !bankb_render(v, 32000, fb, pad_pcm[8 + v], NULL, tape.delay_buf, TAPE_DELAY_FRAMES))
            sim_pad_commit(8 + v, fb);
    }
    memset(tape.delay_buf, 0, sizeof tape.delay_buf);
}

/* JS writes pad samples here (mono int16 at 32 kHz), then calls sim_pad_commit. */
EXPORT("sim_pad_ptr") int16_t *sim_pad_ptr(unsigned pad) { return pad_pcm[pad % TAPE_PADS]; }
EXPORT("sim_pad_max") unsigned sim_pad_max(void) { return PAD_MAX; }
EXPORT("sim_pad_commit") void sim_pad_commit(unsigned pad, unsigned frames)
{
    struct tape_pad_source src = { tape_pcm_read, pad_pcm[pad], frames > PAD_MAX ? PAD_MAX : frames, 32000 };
    tape_pad_set_source(&tape, pad, &src);
}

EXPORT("sim_slot_count") unsigned sim_slot_count(void) { return TAPE_SAVE_SLOTS; }
EXPORT("sim_slot_io_ptr") uint32_t *sim_slot_io_ptr(void) { return slot_io; }
EXPORT("sim_slot_generation") uint32_t sim_slot_generation(void) { return tape.slot_generation; }
/* Version 5: length, count, pad mixes, then nine words per hit. */
EXPORT("sim_slot_export") uint32_t *sim_slot_export(unsigned index)
{
    memset(slot_io, 0, sizeof slot_io);
    const struct tape_slot *slot = tape_slot_get(&tape, index);
    if (slot && slot->valid) {
        unsigned count = slot->nhits;
        slot_io[0] = slot->length / TAPE_RATE;
        slot_io[1] = count;
        for (unsigned p = 0; p < TAPE_PADS; ++p)
            slot_io[2 + p] = slot->mix[p].level | ((uint32_t)slot->mix[p].reverb << 8) |
                             ((uint32_t)slot->mix[p].delay << 16) | ((uint32_t)(uint8_t)slot->mix[p].pitch << 24);
        for (unsigned i = 0; i < count; ++i) {
            unsigned base = 2 + TAPE_PADS + i * 9;
            const struct tape_hit *hit = &slot->hit[i];
            slot_io[base] = hit->pos;
            slot_io[base + 1] = hit->pad | ((uint32_t)hit->vel << 8) |
                                ((uint32_t)hit->note << 16) | ((uint32_t)hit->ratio << 24);
            slot_io[base + 2] = hit->drive | ((uint32_t)hit->tone << 8);
            slot_io[base + 3] = hit->duration;
            slot_io[base + 4] = hit->synth.version | ((uint32_t)hit->synth.flux << 8) |
                                ((uint32_t)hit->synth.detune << 16) | ((uint32_t)hit->synth.attack << 24);
            slot_io[base + 5] = hit->synth.release | ((uint32_t)hit->synth.lag << 8) |
                                ((uint32_t)hit->synth.resonance << 16) | ((uint32_t)hit->synth.gap << 24);
            slot_io[base + 6] = hit->synth.feedback;
            slot_io[base + 7] = (uint8_t)hit->synth.flux_env | ((uint32_t)hit->synth.flux_decay << 8) |
                                ((uint32_t)(uint8_t)hit->synth.filter_env << 16) |
                                ((uint32_t)hit->synth.filter_decay << 24);
            slot_io[base + 8] = hit->synth.core_balance;
        }
    }
    return slot_io;
}
EXPORT("sim_slot_import") int sim_slot_import(unsigned index, int format)
{
    unsigned seconds = slot_io[0], count = slot_io[1];
    if (index >= TAPE_SAVE_SLOTS || count > TAPE_MAX_HITS) return -1;
    if (!seconds && !count) return tape_slot_import(&tape, index, 0, NULL, 0, NULL);
    if (seconds < TAPE_MIN_SECONDS || seconds > TAPE_MAX_SECONDS) return -1;
    if (format < 0 || format > 5) return -1;
    /* Formats 1-4 predate bank B: eight pad mixes, and pad 8 meant the synth. */
    unsigned mixes = format == 5 ? TAPE_PADS : 8U;
    unsigned base = format ? 2 + mixes : 2, stride = format >= 4 ? 9 : format == 3 ? 7 : format == 2 ? 4 : 2;
    for (unsigned p = 0; p < TAPE_PADS; ++p) slot_mix[p] = (struct tape_pad_mix){ 200, 40, 40, 0 };
    for (unsigned p = 0; format && p < mixes; ++p) {
        uint32_t m = slot_io[2 + p];
        int pitch = (int8_t)(m >> 24);
        if (pitch < -12 || pitch > 12) return -1;
        slot_mix[p] = (struct tape_pad_mix){ (uint8_t)m, (uint8_t)(m >> 8), (uint8_t)(m >> 16), (int8_t)pitch };
    }
    for (unsigned i = 0; i < count; ++i) {
        uint32_t packed = slot_io[base + 1 + i * stride];
        if (format < 2 && (packed & 0xffff0000U)) return -1;
        if (format >= 2 && (slot_io[base + 2 + i * stride] & 0xffff0000U)) return -1;
        if (format >= 3 && (slot_io[base + 6 + i * stride] & 0xffffff00U)) return -1;
        if (format == 3 && (slot_io[base + 4 + i * stride] & 255U) > 1) return -1;
        if (format >= 4 && (slot_io[base + 8 + i * stride] & 0xffffff00U)) return -1;
        memset(&slot_hits[i], 0, sizeof slot_hits[i]);
        slot_hits[i].pos = slot_io[base + i * stride];
        slot_hits[i].pad = (uint8_t)packed;
        if (format < 5) {
            if (slot_hits[i].pad > 8) return -1;
            if (slot_hits[i].pad == 8) slot_hits[i].pad = TAPE_SYNTH_PAD;
        }
        slot_hits[i].vel = (uint8_t)(packed >> 8);
        if (format >= 2) {
            slot_hits[i].note = (uint8_t)(packed >> 16);
            slot_hits[i].ratio = (uint8_t)(packed >> 24);
            slot_hits[i].drive = (uint8_t)slot_io[base + 2 + i * stride];
            slot_hits[i].tone = (uint8_t)(slot_io[base + 2 + i * stride] >> 8);
            slot_hits[i].duration = slot_io[base + 3 + i * stride];
        }
        if (format >= 3) {
            uint32_t a = slot_io[base + 4 + i * stride], b = slot_io[base + 5 + i * stride];
            slot_hits[i].synth = (struct tape_synth_extra){
                .version = (uint8_t)a, .flux = (uint8_t)(a >> 8), .detune = (uint8_t)(a >> 16),
                .attack = (uint8_t)(a >> 24), .release = (uint8_t)b, .lag = (uint8_t)(b >> 8),
                .resonance = (uint8_t)(b >> 16), .gap = (uint8_t)(b >> 24),
                .feedback = (uint8_t)slot_io[base + 6 + i * stride]
            };
        }
        if (format >= 4) {
            uint32_t a = slot_io[base + 7 + i * stride];
            slot_hits[i].synth.flux_env = (int8_t)a;
            slot_hits[i].synth.flux_decay = (uint8_t)(a >> 8);
            slot_hits[i].synth.filter_env = (int8_t)(a >> 16);
            slot_hits[i].synth.filter_decay = (uint8_t)(a >> 24);
            slot_hits[i].synth.core_balance = (uint8_t)slot_io[base + 8 + i * stride];
        }
    }
    return tape_slot_import(&tape, index, seconds, slot_hits, count, format ? slot_mix : NULL);
}

EXPORT("sim_input") void sim_input(uint32_t keys, uint32_t buttons, unsigned knob)
{
    ctl.keys = keys; ctl.buttons = buttons; ctl.knob = (uint16_t)knob;
}
EXPORT("sim_skip_splash") int sim_skip_splash(void)
{
    if (!ui.splash_active) return 0;
    ui.splash_active = 0;
    return 1;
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
