/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include <stdio.h>
#include "tape.c"

static uint32_t random_state = 1;
static uint32_t next_random(void)
{
    random_state = random_state * 1664525U + 1013904223U;
    return random_state;
}

static int32_t reference_table(const int16_t *wave, uint32_t inc, uint64_t age)
{
    uint64_t phase = ((age * inc) >> 16) & UINT64_C(0x1ffffffff);
    unsigned index = (unsigned)(phase >> 24), frac = (unsigned)(phase >> 8) & 65535U;
    return wave[index] + (int32_t)(((int64_t)(wave[(index + 1U) % TAPE_SYNTH_WAVE_SIZE] -
                                               wave[index]) * frac) >> 16);
}

static int32_t reference_core(const struct tape_synth_wave *w,
                              const struct synth_render_params *p, uint64_t phase)
{
    int32_t a = reference_table(w->samples, p->inc, phase);
    int32_t b = reference_table(w->core_b, p->inc_b, phase);
    return p->balance == 128 ? a + b : a * (255 - p->balance) / 127 + b * p->balance / 128;
}

static int32_t reference_dry(int64_t age_q16, int64_t phase, uint32_t duration,
                             const struct synth_render_params *p)
{
    if (age_q16 < 0) return 0;
    uint64_t age = (uint64_t)age_q16 >> 16;
    if (age >= (uint64_t)duration + p->release * 5U) return 0;
    uint32_t rise = age < duration ? (uint32_t)age : duration;
    int32_t exponent = rise >= p->attack * 12U ? 16 * 65536 :
        (int32_t)synth_envelope_exponent(rise, p->attack, p->attack_inv, p->attack_q, p->attack_rem);
    int32_t env = 65536 - exp2_q16(-exponent);
    if (age >= duration) {
        exponent = (int32_t)synth_envelope_exponent((uint32_t)(age - duration), p->release,
                                                     p->release_inv, p->release_q, p->release_rem);
        env = (int32_t)((int64_t)env * exp2_q16(-exponent) / 65536);
    }
    if (!env) return 0;
    int32_t base = reference_core(p->wave, p, (uint64_t)phase), signal = base;
    uint64_t flux_age = age > p->flux_env_start ? age - p->flux_env_start : 0;
    uint64_t filter_age = age > p->filter_env_start ? age - p->filter_env_start : 0;
    if (p->flux_wave && flux_age < p->flux_decay) {
        uint32_t weight = 65536U - (uint32_t)((flux_age * p->flux_slope) >> 16);
        signal += (int32_t)((int64_t)(reference_core(p->flux_wave, p, (uint64_t)phase) - base) * weight / 65536);
    }
    if (p->filter_wave && filter_age < p->filter_decay) {
        uint32_t weight = 65536U - (uint32_t)((filter_age * p->filter_slope) >> 16);
        signal += (int32_t)((int64_t)(reference_core(p->filter_wave, p, (uint64_t)phase) - base) * weight / 65536);
    }
    return (int32_t)((int64_t)signal * env / 65536);
}

static int32_t reference_sample(const struct synth_render_params *p, int64_t age, int64_t phase, uint32_t duration)
{
    int32_t dry = reference_dry(age, phase, duration, p);
    if (p->feedback) {
        dry += reference_dry(age - p->gap, phase - p->gap, duration, p) * p->feedback / 256;
        dry += (int32_t)((int64_t)reference_dry(age - p->gap * 2, phase - p->gap * 2, duration, p) *
                         p->feedback * p->feedback / 65536);
    }
    return sat16(dry);
}

int main(void)
{
    static const unsigned shimmer_depths[] = { 0, 1, 60, 127, 255 };
    for (unsigned phase = 0; phase < 65536; phase += 997)
        for (unsigned a = 0; a < sizeof shimmer_depths / sizeof shimmer_depths[0]; ++a)
            for (unsigned b = 0; b < sizeof shimmer_depths / sizeof shimmer_depths[0]; ++b) {
                int32_t offsets[B];
                unsigned from = shimmer_depths[a], to = shimmer_depths[b];
                synth_shimmer_block(offsets, phase, from, to);
                for (unsigned j = 0; j < B; ++j) {
                    unsigned ph = phase + j * 1141U / B;
                    int64_t first = shimmer_offset(ph, from), last = shimmer_offset(ph, to);
                    int32_t expected = (int32_t)(first + (last - first) * j / (B - 1));
                    if (offsets[j] != expected) {
                        fprintf(stderr, "shimmer mismatch at phase %u depths %u/%u frame %u\n",
                                phase, from, to, j);
                        return 1;
                    }
                }
            }
    static const int32_t scale_values[] = { -400000, -65537, -65536, -65535, -1, 0,
                                             1, 65535, 65536, 65537, 400000 };
    static const uint32_t scale_factors[] = { 0, 1, 255, 256, 25600, 65535, 65536 };
    for (unsigned v = 0; v < sizeof scale_values / sizeof scale_values[0]; ++v)
        for (unsigned f = 0; f < sizeof scale_factors / sizeof scale_factors[0]; ++f) {
            int32_t expected = (int32_t)((int64_t)scale_values[v] * scale_factors[f] / 65536);
            if (synth_scale_q16(scale_values[v], scale_factors[f]) != expected) {
                fprintf(stderr, "synth scale mismatch: %u %u\n", v, f);
                return 1;
            }
        }
    static int16_t edge_wave[TAPE_SYNTH_WAVE_SIZE];
    static const int16_t edge_values[] = { -32768, -1, 0, 1, 32767 };
    static const unsigned edge_fractions[] = { 0, 1, 32767, 32768, 65534, 65535 };
    for (unsigned a = 0; a < sizeof edge_values / sizeof edge_values[0]; ++a)
        for (unsigned b = 0; b < sizeof edge_values / sizeof edge_values[0]; ++b)
            for (unsigned f = 0; f < sizeof edge_fractions / sizeof edge_fractions[0]; ++f) {
                edge_wave[TAPE_SYNTH_WAVE_SIZE - 1] = edge_values[a];
                edge_wave[0] = edge_values[b];
                uint32_t phase = ((TAPE_SYNTH_WAVE_SIZE - 1U) << 16) | edge_fractions[f];
                int32_t expected = edge_values[a] +
                    (int32_t)(((int64_t)(edge_values[b] - edge_values[a]) * edge_fractions[f]) >> 16);
                if (synth_table_sample(edge_wave, phase) != expected) {
                    fprintf(stderr, "synth interpolation edge mismatch: %u %u %u\n", a, b, f);
                    return 1;
                }
            }
    static struct tape_synth_wave waves[3];
    for (unsigned w = 0; w < 3; ++w)
        for (unsigned i = 0; i < TAPE_SYNTH_WAVE_SIZE; ++i) {
            waves[w].samples[i] = (int16_t)(next_random() >> 16);
            waves[w].core_b[i] = (int16_t)(next_random() >> 16);
        }
    for (unsigned i = 0; i < 100000; ++i) {
        struct synth_render_params p = {0};
        p.inc = next_random(); p.inc_b = next_random();
        p.attack = (5U + (i % 256U) * 395U / 255U) * TAPE_RATE / 1000U;
        p.release = (40U + ((i / 256U) % 256U) * 1460U / 255U) * TAPE_RATE / 1000U;
        p.attack_inv = (uint32_t)((UINT64_C(1) << 32) / p.attack);
        p.attack_q = 94548U / p.attack; p.attack_rem = 94548U % p.attack;
        p.release_inv = (uint32_t)((UINT64_C(1) << 32) / p.release);
        p.release_q = 94548U / p.release; p.release_rem = 94548U % p.release;
        p.gap = (int64_t)(next_random() % (TAPE_RATE / 4U)) * 65536 + (next_random() & 65535U);
        p.gap_phase = (uint64_t)p.gap * p.inc; p.gap_phase_b = (uint64_t)p.gap * p.inc_b;
        p.feedback = (int32_t)(next_random() % 161U);
        p.balance = i % 2 ? 128 : (int32_t)(next_random() % 256U);
        p.wave = &waves[0];
        p.flux_wave = i % 3 ? &waves[1] : NULL;
        p.filter_wave = i % 4 ? &waves[2] : NULL;
        p.flux_decay = 15000; p.filter_decay = 25000;
        p.flux_slope = (uint32_t)((UINT64_C(1) << 32) / p.flux_decay);
        p.filter_slope = (uint32_t)((UINT64_C(1) << 32) / p.filter_decay);
        p.flux_env_start = next_random() % 10000U; p.filter_env_start = next_random() % 10000U;
        int64_t age = (int64_t)(next_random() % 50000U) * 65536;
        int64_t phase = i % 8 ? age + (int32_t)(next_random() % 500000U) - 250000 :
                               (int64_t)(int32_t)next_random() * 65536;
        uint32_t duration = i % 2 ? UINT32_MAX - TAPE_RATE : next_random() % 40000U;
        synth_prepare_duration(&p, duration);
        int32_t expected = reference_sample(&p, age, phase, duration);
        int32_t got = synth_magnetic_sample(&p, age, phase, duration, NULL);
        if (got != expected) {
            fprintf(stderr, "synth phase mismatch at case %u: %d != %d\n", i, got, expected);
            return 1;
        }
        if (i % 16U < 2U && p.feedback) {
            int32_t env[B][3];
            synth_feedback_envelopes(env, age, duration, &p);
            for (unsigned j = 0; j < B; ++j) {
                int64_t frame_age = age + (int64_t)j * 65536;
                int64_t frame_phase = phase + (int64_t)j * 65536;
                expected = reference_sample(&p, frame_age, frame_phase, duration);
                got = synth_magnetic_sample(&p, frame_age, frame_phase, duration, env[j]);
                if (got != expected) {
                    fprintf(stderr, "feedback envelope mismatch at case %u frame %u: %d != %d\n",
                            i, j, got, expected);
                    return 1;
                }
            }
            if (!(i % 512U) && p.feedback) {
                int64_t gap_frames = (p.gap + 65535) >> 16;
                int64_t boundaries[] = { 0, gap_frames, gap_frames * 2,
                                         p.attack * 12U, duration, (int64_t)duration + p.release * 5U };
                for (unsigned b = 0; b < sizeof boundaries / sizeof boundaries[0]; ++b) {
                    int64_t start = boundaries[b] > 63 ? boundaries[b] - 63 : 0;
                    int64_t start_age = start * 65536;
                    int32_t env[B][3];
                    synth_feedback_envelopes(env, start_age, duration, &p);
                    for (unsigned j = 0; j < B; ++j) {
                        int64_t frame_age = start_age + (int64_t)j * 65536;
                        int64_t frame_phase = frame_age - 250000;
                        expected = reference_sample(&p, frame_age, frame_phase, duration);
                        got = synth_magnetic_sample(&p, frame_age, frame_phase, duration, env[j]);
                        if (got != expected) {
                            fprintf(stderr, "feedback boundary mismatch at case %u boundary %u frame %u\n", i, b, j);
                            return 1;
                        }
                    }
                }
                if (!(i % 256U) && p.feedback) {
                    int64_t boundaries[] = { 0, p.gap, p.gap * 2, (int64_t)p.attack * 12 * 65536,
                                             (int64_t)duration * 65536,
                                             ((int64_t)duration + p.release * 5U) * 65536 };
                    static const int32_t speeds[] = { -131072, -65536, -32768, 0, 32768, 65536, 131072 };
                    int32_t offsets[B], env[B][3];
                    for (unsigned b = 0; b < sizeof boundaries / sizeof boundaries[0]; ++b)
                        for (unsigned s = 0; s < sizeof speeds / sizeof speeds[0]; ++s) {
                            int64_t start = boundaries[b] - (int64_t)speeds[s] * (B / 2) + 12345;
                            for (unsigned j = 0; j < B; ++j)
                                offsets[j] = speeds[s] * (int32_t)j + (int32_t)(j * j % 37U);
                            if (s == 0) offsets[B / 2] += 5000000;
                            synth_tape_feedback_envelopes(env, start, offsets, duration, &p);
                            for (unsigned j = 0; j < B; ++j) {
                                int64_t frame_age = start + offsets[j];
                                int64_t frame_phase = frame_age - 250000 + (int32_t)j * 17;
                                int32_t expected = reference_sample(&p, frame_age, frame_phase, duration);
                                int32_t got = synth_magnetic_sample(&p, frame_age, frame_phase, duration, env[j]);
                                if (got != expected) {
                                    fprintf(stderr, "tape feedback mismatch at case %u boundary %u speed %u frame %u: %d != %d\n",
                                            i, b, s, j, got, expected);
                                    return 1;
                                }
                            }
                        }
                }
            }
        }
    }
    puts("synth phase equivalence: passed");
    return 0;
}
