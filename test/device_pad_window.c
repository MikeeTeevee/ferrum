/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include <stdio.h>
#include <string.h>
#include "tape.h"

static struct tape tape;
static struct tape reference;
static int16_t pcm[16384];
static int8_t pcm8[16384];
static int32_t output[FM1_BLOCK_WORDS];
static int32_t expected[FM1_BLOCK_WORDS];

static int read_pcm8_window(void *ctx, uint32_t start, uint32_t count, int16_t *out)
{
    return tape_pcm8_read(ctx, start, count, out);
}

static int compare_pcm8(unsigned rate, int pitch, int speed)
{
    tape_init(&tape);
    tape.wow = tape.flutter = tape.wobble = tape.hiss = 0;
    tape.synth_reverb = tape.synth_shimmer = 0;
    struct tape_pad_source source = { tape_pcm8_read, pcm8, sizeof pcm8, rate };
    tape_pad_set_source(&tape, 0, &source);
    tape_pad_set_mix(&tape, 0, 200, 80, 60);
    tape.pad[0].pitch = (int8_t)pitch;
    tape.hit[0] = (struct tape_hit){ .pos = 10000, .pad = 0, .vel = 100 };
    tape.nhits = 1;
    tape.pos = 10000 + (speed < 0 ? 8000 : 0);
    tape_set_motion(&tape, TAPE_PLAY);
    tape_key_speed(&tape, 1, speed * 65536);
    tape_trigger(&tape, 0, 100);
    reference = tape;
    reference.pad[0].src.read = read_pcm8_window;
    for (unsigned block = 0; block < 48; ++block) {
        tape_render(&tape, output);
        tape_render(&reference, expected);
        if (memcmp(output, expected, sizeof output)) {
            fprintf(stderr, "PCM8 direct/window mismatch: rate %u pitch %d speed %d block %u\n",
                    rate, pitch, speed, block);
            return 0;
        }
    }
    return 1;
}

int main(void)
{
    static const unsigned rates[] = { 11025, 44100, 96000 };
    static const int pitches[] = { -12, 0, 12 };
    static const int speeds[] = { -20, -1, 1, 20 };
    for (unsigned i = 0; i < sizeof pcm / sizeof pcm[0]; ++i) {
        pcm[i] = (int16_t)((i * 997U) % 60001U - 30000);
        pcm8[i] = (int8_t)((i * 17U) % 255U - 127);
    }
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned p = 0; p < 3; ++p)
            for (unsigned s = 0; s < 4; ++s) {
                if (!compare_pcm8(rates[r], pitches[p], speeds[s])) return 1;
                tape_init(&tape);
                tape.wow = tape.flutter = tape.wobble = tape.hiss = 0;
                tape.synth_reverb = tape.synth_shimmer = 0;
                struct tape_pad_source source = {
                    tape_pcm_read, pcm, sizeof pcm / sizeof pcm[0], rates[r]
                };
                tape_pad_set_source(&tape, 0, &source);
                tape_pad_set_mix(&tape, 0, 200, 0, 0);
                tape.pad[0].pitch = (int8_t)pitches[p];
                tape.hit[0] = (struct tape_hit){ .pos = 10000, .pad = 0, .vel = 100 };
                tape.nhits = 1;
                tape.pos = 10000 + (speeds[s] < 0 ? 8000 : 0);
                tape_set_motion(&tape, TAPE_PLAY);
                tape_key_speed(&tape, 1, speeds[s] * 65536);
                tape_trigger(&tape, 0, 100);
                uint32_t hash = 2166136261U;
                int audible = 0;
                for (unsigned block = 0; block < 48; ++block) {
                    tape_render(&tape, output);
                    for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i) {
                        audible |= output[i] != 0;
                        hash = (hash ^ (uint32_t)output[i]) * 16777619U;
                    }
                }
                if (!audible) {
                    fprintf(stderr, "pad window case %u/%u/%u was silent\n", r, p, s);
                    return 1;
                }
                printf("%08lx\n", (unsigned long)hash);
            }
    return 0;
}
