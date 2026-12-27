/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#ifndef TAPE_H
#define TAPE_H
#include <stdint.h>
#include <stddef.h>

/* Live tape loop engine.
 *
 * The FM1 has no audio input, so the "tape" is a timeline of dubbed pad hits
 * and synth notes instead of recorded audio. Each is rendered at the playhead
 * position using its pad sample or captured synth patch, so pitch bend,
 * fast forward, rewind (true reverse playback), wow and flutter all act on it
 * exactly like a real tape. Scrubbing a pad removes its hits. A stereo cache
 * captures the processed signal during normal playback for tape-speed transport. */
#ifdef TAPE_HOST
#define FM1_AUDIO_CODE
#define FM1_SAMPLE_RATE 44100
#define FM1_BLOCK_FRAMES 128
#define FM1_BLOCK_WORDS 256
#else
#include "fm1.h"
#endif

/* TAPE_DEVICE selects the reduced-RAM profile for the stock FM-1 (about 190 KB free). */
#ifdef TAPE_DEVICE
enum { TAPE_SYNTH_PREPARE_FRAMES = 256, TAPE_DEVICE_SYNTH_VOICES = 4 };
#define TAPE_CFG_HITS 128
#define TAPE_CFG_SLOTS 4
#define TAPE_CFG_DELAY 8192
#define TAPE_CFG_WAVES 4
#define TAPE_CFG_WINDOW 512
#define TAPE_CFG_SYNTH_TAILS (TAPE_DEVICE_SYNTH_VOICES - 1)
#else
#define TAPE_CFG_HITS 256
#define TAPE_CFG_SLOTS 10
#define TAPE_CFG_DELAY 32768
#define TAPE_CFG_WAVES (TAPE_SYNTH_NOTES + TAPE_SYNTH_TAILS + TAPE_MAX_ACTIVE)
#define TAPE_CFG_WINDOW 3072
#define TAPE_CFG_SYNTH_TAILS 8
#endif

enum {
    TAPE_RATE = FM1_SAMPLE_RATE,
    TAPE_MIN_SECONDS = 5,
    TAPE_MAX_SECONDS = 30,
    TAPE_PADS = 16,               /* bank A = pads 1-8, bank B = pads 9-16 */
    TAPE_MAX_HITS = TAPE_CFG_HITS,
    TAPE_SAVE_SLOTS = TAPE_CFG_SLOTS,
    TAPE_LIVE_VOICES = 8,
    TAPE_MAX_ACTIVE = 6,          /* hit instances rendered per block */
    TAPE_WINDOW = TAPE_CFG_WINDOW, /* larger spans are mixed in smaller source windows */
    TAPE_TRIGGERS = 16,
    TAPE_DELAY_FRAMES = TAPE_CFG_DELAY,
    TAPE_PREDELAY_FRAMES = 2205,  /* 50 ms reverb pre-delay */
    TAPE_ALLPASSES = 4,
    TAPE_MAX_SPEED = 20,          /* |tape speed| limit, multiples of play speed */
    TAPE_GRAIN_MIN_MS = 100,
    TAPE_GRAIN_MAX_MS = 500,
    TAPE_SYNTH_NOTES = 27,
    TAPE_SYNTH_OCT_MIN = -1,      /* synth octave shift range set by OCT-/OCT+ */
    TAPE_SYNTH_OCT_MAX = 2,
    TAPE_SYNTH_PAD = TAPE_PADS,
    TAPE_SYNTH_TAILS = TAPE_CFG_SYNTH_TAILS, /* retriggered voices left to finish their release */
    TAPE_SYNTH_WAVES = TAPE_CFG_WAVES,
    TAPE_SYNTH_WAVE_SIZE = 512
};

enum tape_motion { TAPE_STOP, TAPE_PLAY, TAPE_FF, TAPE_REW };

/* Versions 0 and 1 retain the sounds of older cassettes. */
struct tape_synth_extra {
    uint8_t version, flux, detune, attack, release, lag, resonance, gap, feedback;
    int8_t flux_env, filter_env;
    uint8_t flux_decay, filter_decay, core_balance;
};
/* Mono PCM provider, called from the audio context: never block. Copy `count`
 * frames starting at `start` (always inside 0..frames-1) to `out`. */
struct tape_pad_source {
    int (*read)(void *ctx, uint32_t start, uint32_t count, int16_t *out);
    void *ctx;
    uint32_t frames, rate;
};
/* Provider for a plain int16 array: ctx is the array. */
int tape_pcm_read(void *ctx, uint32_t start, uint32_t count, int16_t *out);
/* Same for an int8 array (each sample is widened by 8 bits): half the RAM. */
int tape_pcm8_read(void *ctx, uint32_t start, uint32_t count, int16_t *out);

struct tape_hit {
    uint32_t pos;
    uint8_t pad, vel, fresh;
    uint8_t note, ratio, drive, tone;
    uint32_t duration;
    struct tape_synth_extra synth;
};
struct tape_synth_fade {
    struct tape_synth_extra patch;
    uint8_t ratio, drive, tone;
    uint8_t left;   /* blocks left while this patch fades in */
};
struct tape_synth_voice {
    uint32_t age;
    uint32_t flux_env_start, filter_env_start;
    uint32_t prev_flux_env_start[2], prev_filter_env_start[2];
    uint32_t retrigger_fade_start;
    uint64_t phase_age_q16;
    uint8_t active, releasing, note, ratio, drive, tone;
    uint8_t recording;
    uint16_t retrigger_fade_frames;
    uint32_t release_age, record_pos, record_duration;
    struct tape_synth_extra synth;
#ifdef TAPE_DEVICE
    uint32_t start_order;
    uint8_t fallback;
#endif
};
struct tape_synth_wave {
    uint32_t increment;
    volatile uint8_t valid;
    uint8_t ratio, drive, tone;
    uint8_t flux, lag, resonance, version;
    int16_t samples[TAPE_SYNTH_WAVE_SIZE];
    int16_t core_b[TAPE_SYNTH_WAVE_SIZE];
};
/* Long hall reverb for the synth: low cut, pre-delay, damped combs, four allpasses. */
struct tape_hall {
    int16_t pre[TAPE_PREDELAY_FRAMES];
    int16_t comb[4][1360], allp[TAPE_ALLPASSES][560];
    uint16_t pre_p, comb_p[4], allp_p[TAPE_ALLPASSES], input_quiet;
    int32_t comb_lp[4], hp_lp;
};
struct tape_pad_mix { uint8_t level, reverb, delay; int8_t pitch; /* semitones */ };
struct tape_slot {
    volatile uint8_t valid;
    uint8_t reserved;
    volatile uint16_t nhits;
    volatile uint32_t length;
    struct tape_pad_mix mix[TAPE_PADS];
    struct tape_hit hit[TAPE_MAX_HITS];
};
struct tape_pad { struct tape_pad_source src; uint8_t level, reverb, delay; int8_t pitch; };
struct tape_voice { int64_t pos_q16; uint8_t pad, vel, active; };

struct tape {
    /* Control task writes these, the audio block reads them. */
    volatile uint8_t motion, rec, scrub_pad;   /* scrub_pad: 0 = off, else pad+1 */
    volatile uint8_t key_active;
    volatile int32_t key_speed_q16;            /* tape speed while key_active */
    volatile int16_t bend;                     /* -1000..1000 permille of the bend range */
    volatile uint8_t wow, flutter, wobble, hiss, decay, freak, tape_fx_enabled;
    volatile uint8_t delay_feedback, reverb_size;
    volatile uint16_t delay_ms;
    volatile uint8_t seconds_req, clear_req;
    volatile uint8_t slot_req, slot_req_index;
    volatile uint8_t grain_enabled, grain_frozen;
    volatile uint16_t grain_ms;
    volatile uint32_t grain_seek_ticks;
    volatile uint32_t synth_keys;
    volatile int8_t synth_octave;              /* applied to notes when a key goes down */
    volatile uint8_t synth_ratio, synth_drive, synth_tone;
    volatile uint8_t synth_flux, synth_detune, synth_attack, synth_release;
    volatile uint8_t synth_lag, synth_resonance, synth_gap, synth_feedback;
    volatile int8_t synth_flux_env, synth_filter_env;
    volatile uint8_t synth_flux_decay, synth_filter_decay, synth_core_balance;
    volatile uint8_t synth_capstan_drag;
    volatile uint8_t synth_reverb, synth_shimmer;   /* send level, ~6 Hz vibrato depth */
    volatile uint32_t slot_generation;
    volatile uint8_t trig_pad[TAPE_TRIGGERS], trig_vel[TAPE_TRIGGERS];
    volatile uint8_t trig_head, trig_tail;
    /* Audio block writes these, the control task reads them. */
    volatile uint32_t pos, length;             /* frames */
    volatile uint32_t grain_window_start;      /* frames */
    volatile uint8_t synth_record_full;
    volatile int32_t speed_q16;
    volatile uint16_t nhits;
    volatile uint32_t blocks;
    volatile uint32_t loop_wraps;

    struct tape_pad pad[TAPE_PADS];
    struct tape_hit hit[TAPE_MAX_HITS];
    struct tape_slot slot[TAPE_SAVE_SLOTS];
    struct tape_voice voice[TAPE_LIVE_VOICES];
    struct tape_synth_voice synth_voice[TAPE_SYNTH_NOTES];
    struct tape_synth_voice synth_tail[TAPE_SYNTH_TAILS];
#ifdef TAPE_DEVICE
    uint32_t synth_order;
#endif
    struct tape_synth_extra synth_live_patch;
    uint8_t synth_live_ratio, synth_live_drive, synth_live_tone;
    struct tape_synth_fade synth_fade[2];      /* earlier patches still fading out after edits */
    uint8_t synth_fade_count, synth_live_left;
    uint8_t synth_prev_reverb, synth_prev_shimmer;
    uint8_t synth_tail_next;
#ifdef TAPE_DEVICE
    struct tape_synth_wave synth_wave[3 * TAPE_SYNTH_WAVES];
#else
    struct tape_synth_wave synth_wave[3][TAPE_SYNTH_WAVES];
#endif
    uint8_t synth_wave_next[3];
    uint32_t synth_prev_keys;
    uint64_t synth_capstan_speed_q32;
    uint16_t frac;
    uint8_t grain_active;
    uint32_t grain_seek_seen;
    int64_t grain_start_q16, grain_phase_q16;
    int32_t lfo_shimmer;
    int32_t lfo_wow, lfo_flut, lfo_flut2, wobble_v, wobble_t, chaos_v, chaos_t;
    int32_t base_speed, lp_tape, lp_wind, lp_dly, wind_rng_lp;
    uint32_t rng;
    uint16_t delay_w;
    int32_t delay_tap_q8;
    int16_t delay_buf[TAPE_DELAY_FRAMES];
    int16_t comb[4][1360], allp[2][560];
    uint16_t comb_p[4], allp_p[2];
    struct tape_hall hall;                     /* synth-only reverb */
    int32_t comb_lp[4];
    uint32_t delay_quiet, reverb_quiet, hall_quiet;
    int16_t window[TAPE_WINDOW];
    int16_t *cache;
    uint32_t cache_frames, cache_prev_pos;
    volatile uint32_t cache_fill_frames;
    int16_t cache_prev_l, cache_prev_r;
    volatile uint8_t cache_valid;
    volatile uint8_t cache_fill_active;
    uint8_t cache_muted, hall_active;
};

void tape_init(struct tape *t);
#ifdef TAPE_DEVICE
/* Prepare at most TAPE_SYNTH_PREPARE_FRAMES generator samples per control call. */
void tape_synth_prepare(struct tape *t);
int tape_synth_preparing(const struct tape *t);
#endif
void tape_cache_bind(struct tape *t, int16_t *stereo, unsigned frames);
void tape_cache_invalidate(struct tape *t);
void tape_set_seconds(struct tape *t, unsigned seconds);
unsigned tape_seconds(const struct tape *t);
void tape_set_motion(struct tape *t, enum tape_motion motion);
void tape_set_grain_ms(struct tape *t, unsigned milliseconds);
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
int tape_slot_save(struct tape *t, unsigned slot);
int tape_slot_load(struct tape *t, unsigned slot);
/* mix: TAPE_PADS per-pad settings stored with the tape; NULL keeps the current pad settings. */
int tape_slot_import(struct tape *t, unsigned slot, unsigned seconds,
                     const struct tape_hit *hits, unsigned count,
                     const struct tape_pad_mix *mix);
const struct tape_slot *tape_slot_get(const struct tape *t, unsigned slot);
unsigned tape_progress_permille(const struct tape *t);
/* Hit positions as permille of the loop, for the progress bar. Returns count. */
unsigned tape_markers(const struct tape *t, uint16_t *permille, uint8_t *pad, unsigned max);
/* Replaces output with FM1_BLOCK_FRAMES stereo frames of signed Q23. */
FM1_AUDIO_CODE void tape_render(struct tape *t, int32_t *output);
#endif
