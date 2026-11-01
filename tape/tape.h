/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#ifndef TAPE_H
#define TAPE_H
#include <stdint.h>
#include <stddef.h>

/* Live tape loop engine.
 *
 * The FM1 has no audio input, so the "tape" is a timeline of dubbed pad hits
 * (pad, tape position, level) instead of recorded audio. Every block, each hit
 * is rendered from the pad's sample at the playhead position, so pitch bend,
 * fast forward, rewind (true reverse playback), wow and flutter all act on it
 * exactly like a real tape. Scrubbing a pad removes its hits. A 60 s loop
 * costs no sample RAM. */
#ifdef TAPE_HOST
#define FM1_AUDIO_CODE
#define FM1_SAMPLE_RATE 44100
#define FM1_BLOCK_FRAMES 128
#define FM1_BLOCK_WORDS 256
#else
#include "fm1.h"
#endif

enum {
    TAPE_RATE = FM1_SAMPLE_RATE,
    TAPE_MIN_SECONDS = 5,
    TAPE_MAX_SECONDS = 60,
    TAPE_PADS = 8,
    TAPE_MAX_HITS = 256,
    TAPE_LIVE_VOICES = 8,
    TAPE_MAX_ACTIVE = 6,          /* hit instances rendered per block */
    TAPE_WINDOW = 3072,           /* source frames fetched per instance per block */
    TAPE_TRIGGERS = 16,
    TAPE_DELAY_FRAMES = 32768,
    TAPE_MAX_SPEED = 20           /* |tape speed| limit, multiples of play speed */
};

enum tape_motion { TAPE_STOP, TAPE_PLAY, TAPE_FF, TAPE_REW };

/* Mono PCM provider, called from the audio context: never block. Copy `count`
 * frames starting at `start` (always inside 0..frames-1) to `out`. */
struct tape_pad_source {
    int (*read)(void *ctx, uint32_t start, uint32_t count, int16_t *out);
    void *ctx;
    uint32_t frames, rate;
};
/* Provider for a plain int16 array: ctx is the array. */
int tape_pcm_read(void *ctx, uint32_t start, uint32_t count, int16_t *out);

struct tape_hit { uint32_t pos; uint8_t pad, vel, gain, fresh; };
struct tape_pad { struct tape_pad_source src; uint8_t level, reverb, delay; };
struct tape_voice { int64_t pos_q16; uint8_t pad, vel, active; };

struct tape {
    /* Control task writes these, the audio block reads them. */
    volatile uint8_t motion, rec, scrub_pad;   /* scrub_pad: 0 = off, else pad+1 */
    volatile uint8_t key_active;
    volatile int32_t key_speed_q16;            /* tape speed while key_active */
    volatile int16_t bend;                     /* -1000..1000 permille of the bend range */
    volatile uint8_t wow, flutter, wobble, hiss, decay, freak;
    volatile uint8_t delay_feedback, reverb_size;
    volatile uint16_t delay_ms;
    volatile uint8_t seconds_req, clear_req;
    volatile uint8_t trig_pad[TAPE_TRIGGERS], trig_vel[TAPE_TRIGGERS];
    volatile uint8_t trig_head, trig_tail;
    /* Audio block writes these, the control task reads them. */
    volatile uint32_t pos, length;             /* frames */
    volatile int32_t speed_q16;
    volatile uint16_t nhits;
    volatile uint32_t blocks;

    struct tape_pad pad[TAPE_PADS];
    struct tape_hit hit[TAPE_MAX_HITS];
    struct tape_voice voice[TAPE_LIVE_VOICES];
    uint16_t frac;
    int32_t lfo_wow, lfo_flut, lfo_flut2, wobble_v, wobble_t, chaos_v, chaos_t;
    int32_t base_speed, lp_tape, lp_wind, lp_dly, wind_rng_lp;
    uint32_t rng;
    uint16_t delay_w;
    int32_t delay_tap_q8;
    int16_t delay_buf[TAPE_DELAY_FRAMES];
    int16_t comb[4][1360], allp[2][560];
    uint16_t comb_p[4], allp_p[2];
    int32_t comb_lp[4];
    int16_t window[TAPE_WINDOW];
};

void tape_init(struct tape *t);
void tape_set_seconds(struct tape *t, unsigned seconds);
unsigned tape_seconds(const struct tape *t);
void tape_set_motion(struct tape *t, enum tape_motion motion);
/* Key-position transport: speed in tape speeds (Q16, negative = reverse). */
void tape_key_speed(struct tape *t, int active, int32_t speed_q16);
void tape_set_bend(struct tape *t, int permille);
void tape_pad_set_source(struct tape *t, unsigned pad, const struct tape_pad_source *src);
void tape_pad_set_mix(struct tape *t, unsigned pad, unsigned level, unsigned reverb, unsigned delay);
/* Play a pad now. While rec is on and the tape is playing it is also dubbed. */
void tape_trigger(struct tape *t, unsigned pad, unsigned velocity);
/* Hold: the pad's hits are erased as the playhead passes them. 0 = release. */
void tape_scrub(struct tape *t, int pad);
void tape_clear(struct tape *t);
unsigned tape_progress_permille(const struct tape *t);
/* Hit positions as permille of the loop, for the progress bar. Returns count. */
unsigned tape_markers(const struct tape *t, uint16_t *permille, uint8_t *pad, unsigned max);
/* Replaces output with FM1_BLOCK_FRAMES stereo frames of signed Q23. */
FM1_AUDIO_CODE void tape_render(struct tape *t, int32_t *output);
#endif
