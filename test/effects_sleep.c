/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include <stdio.h>
#include <string.h>
#include "tape.h"

static struct tape sleeping, reference;
static struct tape shuttle;
static int16_t pcm[512];
static int16_t cache[TAPE_MIN_SECONDS * TAPE_RATE * 2];
static int32_t actual[FM1_BLOCK_WORDS], expected[FM1_BLOCK_WORDS];

static int shuttle_skips_muted_tape_effects(void)
{
    tape_init(&shuttle);
    shuttle.motion = TAPE_FF;
    shuttle.base_speed = shuttle.speed_q16 = 6 * 65536;
    shuttle.delay_quiet = shuttle.reverb_quiet = 0;
    shuttle.delay_buf[0] = 1234;
    shuttle.comb[0][0] = 2345;
    shuttle.allp[0][0] = 3456;
    shuttle.hall_quiet = 0;
    shuttle.hall.pre[1000] = 4567;
    tape_render(&shuttle, actual);
    if (shuttle.delay_w || shuttle.comb_p[0] || shuttle.allp_p[0] ||
        shuttle.delay_buf[0] != 1234 || shuttle.comb[0][0] != 2345 ||
        shuttle.allp[0][0] != 3456) {
        fprintf(stderr, "muted tape effects were processed during shuttle\n");
        return 0;
    }

    shuttle.motion = TAPE_PLAY;
    shuttle.base_speed = shuttle.speed_q16 = 65536;
    tape_render(&shuttle, actual);
    if (shuttle.delay_buf[0] || shuttle.comb[0][0] || shuttle.allp[0][0] ||
        shuttle.hall.pre[1000] != 4567) {
        fprintf(stderr, "shuttle return failed to reset tape effects or preserve synth hall\n");
        return 0;
    }
    return 1;
}

static int cache_waits_for_predelay(void)
{
    tape_init(&sleeping);
    sleeping.wow = sleeping.flutter = sleeping.wobble = sleeping.hiss = 0;
    tape_set_seconds(&sleeping, TAPE_MIN_SECONDS);
    tape_set_motion(&sleeping, TAPE_PLAY);
    for (unsigned i = 0; i < 200; ++i) tape_render(&sleeping, actual);
    tape_cache_bind(&sleeping, cache, TAPE_MIN_SECONDS * TAPE_RATE);
    tape_render(&sleeping, actual);
    if (!sleeping.cache_fill_active) {
        fprintf(stderr, "cache capture did not start without a hall tail\n");
        return 0;
    }
    tape_cache_invalidate(&sleeping);
    sleeping.hall.pre[(sleeping.hall.pre_p + 2 * FM1_BLOCK_FRAMES) % TAPE_PREDELAY_FRAMES] = 10000;
    sleeping.hall_quiet = 0;
    tape_render(&sleeping, actual);
    if (sleeping.hall_active || sleeping.cache_fill_active || sleeping.cache_fill_frames) {
        fprintf(stderr, "cache capture started with a pending hall pre-delay\n");
        return 0;
    }
    return 1;
}

static int render_pair(unsigned block)
{
    reference.delay_quiet = reference.reverb_quiet = reference.hall_quiet = 0;
    tape_render(&sleeping, actual);
    tape_render(&reference, expected);
    for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i) {
        int32_t difference = actual[i] - expected[i];
        if (difference) {
            fprintf(stderr, "effects differ by %ld at block %u sample %u\n",
                    (long)(difference / 256), block, i);
            return 0;
        }
    }
    return 1;
}

int main(void)
{
    for (unsigned i = 0; i < 512; ++i)
        pcm[i] = (int16_t)((i * 997U) % 40001U - 20000);
    struct tape_pad_source source = { tape_pcm_read, pcm, 512, TAPE_RATE };
    tape_init(&sleeping);
    sleeping.wow = sleeping.flutter = sleeping.wobble = sleeping.hiss = 0;
    sleeping.delay_ms = 180;
    sleeping.delay_feedback = 235;
    sleeping.reverb_size = 255;
    sleeping.synth_reverb = sleeping.synth_prev_reverb = 0;
    sleeping.synth_shimmer = sleeping.synth_prev_shimmer = 0;
    tape_pad_set_source(&sleeping, 0, &source);
    tape_pad_set_mix(&sleeping, 0, 255, 255, 255);
    reference = sleeping;

    if (!render_pair(0) || memcmp(actual, expected, sizeof actual) ||
        sleeping.delay_w || sleeping.comb_p[0] || sleeping.hall.pre_p) {
        fprintf(stderr, "empty effects did not sleep\n");
        return 1;
    }
    tape_trigger(&sleeping, 0, 127);
    tape_trigger(&reference, 0, 127);
#ifndef TAPE_DEVICE
    sleeping.synth_reverb = reference.synth_reverb = 255;
    sleeping.synth_keys = reference.synth_keys = 1U << 5;
#endif
    int slept_after_tail = 0, woke_again = 0;
    for (unsigned block = 1; block < 22000; ++block) {
        if (block == 40) sleeping.synth_keys = reference.synth_keys = 0;
        if (block == 200) sleeping.delay_ms = reference.delay_ms = 40;
        if (block == 500) sleeping.delay_ms = reference.delay_ms = 180;
        if (!slept_after_tail && block > 40 &&
            sleeping.delay_quiet == TAPE_DELAY_FRAMES &&
            sleeping.reverb_quiet >= 1356 && sleeping.hall_quiet >= TAPE_PREDELAY_FRAMES) {
            slept_after_tail = 1;
            sleeping.delay_ms = reference.delay_ms = 20;
            tape_trigger(&sleeping, 0, 127);
            tape_trigger(&reference, 0, 127);
#ifndef TAPE_DEVICE
            sleeping.synth_keys = reference.synth_keys = 1U << 5;
#endif
        } else if (slept_after_tail && !woke_again) {
            woke_again = sleeping.delay_quiet == 0 && sleeping.reverb_quiet == 0;
#ifndef TAPE_DEVICE
            woke_again = woke_again && sleeping.hall_quiet == 0;
            sleeping.synth_keys = reference.synth_keys = 0;
#endif
        }
        if (!render_pair(block)) return 1;
        if (woke_again) break;
    }
    if (!slept_after_tail || !woke_again) {
        fprintf(stderr, "effects failed to sleep or wake: %d/%d quiet=%u/%u/%u lp=%ld\n",
                slept_after_tail, woke_again, sleeping.delay_quiet, sleeping.reverb_quiet,
                sleeping.hall_quiet, (long)sleeping.lp_dly);
        fprintf(stderr, "hall lp=%ld comb=%ld/%ld/%ld/%ld out=%ld/%ld\n",
                (long)sleeping.hall.hp_lp, (long)sleeping.hall.comb_lp[0], (long)sleeping.hall.comb_lp[1],
                (long)sleeping.hall.comb_lp[2], (long)sleeping.hall.comb_lp[3], (long)actual[0], (long)actual[1]);
        return 1;
    }
    if (!shuttle_skips_muted_tape_effects() || !cache_waits_for_predelay()) return 1;
    puts("Effects sleep and wake match continuously running networks.");
    return 0;
}
