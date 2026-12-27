/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include <stdio.h>
#include <string.h>
#include "tape.h"

static struct tape tape;
static struct tape reference_tape;
static int32_t output[FM1_BLOCK_WORDS];
static int32_t reference_output[FM1_BLOCK_WORDS];

static unsigned cached(void)
{
    unsigned count = 0;
    for (unsigned i = 0; i < 3U * TAPE_SYNTH_WAVES; ++i)
        count += tape.synth_wave[i].valid != 0;
    return count;
}

static int prepare(unsigned expected)
{
    for (unsigned attempt = 0; attempt < 4 && cached() < expected; ++attempt) {
        tape_render(&tape, output);
        for (unsigned step = 0; step < 32; ++step) tape_synth_prepare(&tape);
    }
    return cached() == expected;
}

static unsigned voices(void)
{
    unsigned count = 0;
    for (unsigned i = 0; i < TAPE_SYNTH_NOTES; ++i) count += tape.synth_voice[i].active != 0;
    for (unsigned i = 0; i < TAPE_SYNTH_TAILS; ++i) count += tape.synth_tail[i].active != 0;
    return count;
}

int main(void)
{
    tape_init(&tape);
    tape.hiss = tape.synth_reverb = tape.synth_shimmer = 0;
    for (unsigned i = 0; i < 8; ++i) tape_render(&tape, output);
    tape.synth_keys = 1U;
    tape_render(&tape, output);
    if (!tape_synth_preparing(&tape) || cached()) {
        fprintf(stderr, "waveform was not queued for preparation\n");
        return 1;
    }
    int immediate = 0;
    for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i) immediate |= output[i] != 0;
    if (!immediate || !tape.synth_voice[0].fallback || tape.synth_voice[0].age != FM1_BLOCK_FRAMES) {
        fprintf(stderr, "uncached key did not sound immediately\n");
        return 1;
    }
    tape_synth_prepare(&tape);
    tape.synth_keys = 0;
    tape_render(&tape, output);
    if (cached()) {
        fprintf(stderr, "incomplete waveform was published\n");
        return 1;
    }
    tape_synth_prepare(&tape);
    if (cached()) {
        fprintf(stderr, "waveform preparation was not bounded\n");
        return 1;
    }
    for (unsigned step = 2; step < 32; ++step) tape_synth_prepare(&tape);
    if (cached() != 1 || tape_synth_preparing(&tape)) {
        fprintf(stderr, "completed waveform was not published\n");
        return 1;
    }
    tape_render(&tape, output);
    if (tape.synth_voice[0].fallback) {
        fprintf(stderr, "live note did not switch to its completed waveform\n");
        return 1;
    }
    int sounded = 0;
    for (unsigned block = 0; block < 16; ++block) {
        tape_render(&tape, output);
        for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i) sounded |= output[i] != 0;
    }
    if (!sounded) {
        fprintf(stderr, "short note released during preparation did not sound\n");
        return 1;
    }
    tape_init(&tape);
    for (unsigned i = 0; i < 8; ++i) tape_render(&tape, output);
    for (unsigned key = 0; key < 6; ++key) {
        tape.synth_keys |= 1U << key;
        if (!prepare(key + 1)) {
            fprintf(stderr, "failed to prepare note %u\n", key);
            return 1;
        }
    }
    if (cached() != 6) {
        fprintf(stderr, "expected six cached notes, got %u\n", cached());
        return 1;
    }
    uint8_t next = tape.synth_wave_next[0];
    tape_render(&tape, output);
    sounded = 0;
    for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i) sounded |= output[i] != 0;
    if (!sounded) {
        fprintf(stderr, "prepared overlapping notes did not sound\n");
        return 1;
    }
    if (tape.synth_wave_next[0] != next) {
        fprintf(stderr, "cached notes were regenerated\n");
        return 1;
    }
    tape_init(&tape);
    tape.synth_flux_env = 50;
    tape.synth_filter_env = 50;
    for (unsigned i = 0; i < 8; ++i) tape_render(&tape, output);
    for (unsigned key = 0; key < 4; ++key) {
        tape.synth_keys |= 1U << key;
        if (!prepare((key + 1) * 3)) {
            fprintf(stderr, "failed to prepare modulated note %u\n", key);
            return 1;
        }
    }
    if (cached() != 12) {
        fprintf(stderr, "expected twelve cached modulation waves, got %u\n", cached());
        return 1;
    }
    next = tape.synth_wave_next[0];
    tape_render(&tape, output);
    if (tape.synth_wave_next[0] != next) {
        fprintf(stderr, "cached modulation waves were regenerated\n");
        return 1;
    }

    tape_init(&tape);
    tape.motion = TAPE_PLAY;
    tape.rec = 1;
    for (unsigned block = 0; block < 128; ++block) tape_render(&tape, output);
    static const unsigned keys[] = { 9, 1, 7, 3, 5 };
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
        tape.synth_keys |= 1U << keys[i];
        tape_render(&tape, output);
        if (voices() > TAPE_DEVICE_SYNTH_VOICES) {
            fprintf(stderr, "live voice limit exceeded\n");
            return 1;
        }
    }
    if (tape.synth_voice[9].active || !tape.synth_voice[5].active ||
        tape.nhits != 1 || tape.hit[0].note != 9 || !tape.hit[0].duration) {
        fprintf(stderr, "oldest recorded voice was not finalized and stolen\n");
        return 1;
    }
    for (unsigned i = 0; i < 1000; ++i) {
        tape.synth_keys = 1U << (i % TAPE_SYNTH_NOTES);
        tape_render(&tape, output);
        tape_synth_prepare(&tape);
        if (voices() > TAPE_DEVICE_SYNTH_VOICES) {
            fprintf(stderr, "rapid keys exceeded the voice limit at %u\n", i);
            return 1;
        }
    }

    tape_init(&tape);
    for (unsigned key = 0; key < TAPE_DEVICE_SYNTH_VOICES; ++key) {
        tape.synth_keys |= 1U << key;
        if (!prepare(key + 1)) {
            fprintf(stderr, "failed to prepare live priority test\n");
            return 1;
        }
    }
    for (unsigned block = 0; block < 64; ++block) {
        tape_render(&tape, output);
        for (unsigned step = 0; step < 32; ++step) tape_synth_prepare(&tape);
        if (!tape.synth_fade_count && !tape_synth_preparing(&tape)) break;
    }
    tape.hit[0] = (struct tape_hit){ .pad = TAPE_SYNTH_PAD, .note = 26, .vel = 100,
        .ratio = tape.synth_ratio, .drive = tape.synth_drive, .tone = tape.synth_tone,
        .duration = TAPE_RATE, .synth = tape.synth_voice[0].synth };
    tape.nhits = 1;
    tape_render(&tape, output);
    if (tape_synth_preparing(&tape)) {
        fprintf(stderr, "tape synth exceeded the live voice budget\n");
        return 1;
    }
    tape.synth_voice[0].active = 0;
    tape.synth_keys &= ~1U;
    tape_render(&tape, output);
    if (!tape_synth_preparing(&tape)) {
        fprintf(stderr, "tape synth did not use an available voice\n");
        return 1;
    }

    tape_init(&tape);
    tape.synth_keys = 1U;
    if (!prepare(1)) {
        fprintf(stderr, "failed to prepare tape feedback test\n");
        return 1;
    }
    struct tape_synth_extra recorded_patch = tape.synth_voice[0].synth;
    memset(tape.synth_voice, 0, sizeof tape.synth_voice);
    tape.synth_keys = tape.synth_prev_keys = 0;
    tape.pos = TAPE_RATE / 4;
    for (unsigned i = 0; i < TAPE_DEVICE_SYNTH_VOICES; ++i)
        tape.hit[i] = (struct tape_hit){ .pad = TAPE_SYNTH_PAD, .note = 0, .vel = 100,
            .ratio = tape.synth_ratio, .drive = tape.synth_drive, .tone = tape.synth_tone,
            .duration = TAPE_RATE, .synth = recorded_patch };
    tape.nhits = TAPE_DEVICE_SYNTH_VOICES;
    reference_tape = tape;
    for (unsigned i = 0; i < TAPE_DEVICE_SYNTH_VOICES; ++i)
        reference_tape.hit[i].synth.feedback = 0;
    tape_render(&tape, output);
    tape_render(&reference_tape, reference_output);
    if (memcmp(output, reference_output, sizeof output)) {
        fprintf(stderr, "four overlapping tape voices did not bypass feedback\n");
        return 1;
    }
    puts("device synth cache: passed");
    return 0;
}
