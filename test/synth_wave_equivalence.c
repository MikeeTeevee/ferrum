/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include <stdio.h>
#include "tape.h"

static struct tape tape;
static int32_t output[FM1_BLOCK_WORDS];

int main(void)
{
    static const struct {
        unsigned key, ratio, drive, tone, flux, lag, resonance;
    } cases[] = {
        {0, 1, 77, 41, 71, 123, 56},
        {12, 0, 0, 0, 0, 0, 0},
        {26, 4, 255, 255, 255, 255, 255},
        {5, 2, 190, 18, 220, 30, 190}
    };
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; ++c) {
        tape_init(&tape);
        tape.synth_ratio = (uint8_t)cases[c].ratio;
        tape.synth_drive = (uint8_t)cases[c].drive;
        tape.synth_tone = (uint8_t)cases[c].tone;
        tape.synth_flux = (uint8_t)cases[c].flux;
        tape.synth_lag = (uint8_t)cases[c].lag;
        tape.synth_resonance = (uint8_t)cases[c].resonance;
        for (unsigned i = 0; i < 8; ++i) tape_render(&tape, output);
        tape.synth_keys = 1U << cases[c].key;
        tape_render(&tape, output);
#ifdef TAPE_DEVICE
        for (unsigned step = 0; step < 32; ++step) tape_synth_prepare(&tape);
        const struct tape_synth_wave *wave = &tape.synth_wave[0];
#else
        const struct tape_synth_wave *wave = &tape.synth_wave[0][0];
#endif
        if (!wave->valid) {
            fprintf(stderr, "wave %u was not generated\n", c);
            return 1;
        }
        uint32_t hash = 2166136261U;
        for (unsigned i = 0; i < TAPE_SYNTH_WAVE_SIZE; ++i) {
            hash = (hash ^ (uint16_t)wave->samples[i]) * 16777619U;
            hash = (hash ^ (uint16_t)wave->core_b[i]) * 16777619U;
        }
        printf("%08lx\n", (unsigned long)hash);
    }
    return 0;
}
