/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include "pads_b.h"
#include <string.h>

/* Single-precision math without libm: the freestanding builds have none. */
static float ffloor(float x) { int n = (int)x; return (float)(n - (x < (float)n)); }
static float bits_to_float(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static uint32_t float_to_bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static float fmin_(float a, float b) { return a < b ? a : b; }
static float fclamp(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }

/* sin of `c` turns. */
static __attribute__((noinline)) float fsin_cyc(float c)
{
    c -= ffloor(c);
    if (c > 0.5f) c -= 1.0f;
    if (c > 0.25f) c = 0.5f - c;
    else if (c < -0.25f) c = -0.5f - c;
    float x = c * 6.2831853f, x2 = x * x;
    return x * (1.0f + x2 * (-1.0f / 6 + x2 * (1.0f / 120 + x2 * (-1.0f / 5040 + x2 * (1.0f / 362880)))));
}
static __attribute__((noinline)) float fexp(float x)
{
    if (x < -87.0f) return 0.0f;
    if (x > 88.0f) x = 88.0f;
    float y = x * 1.4426950f, fl = ffloor(y), f = y - fl;
    float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f + f * 0.00133336f))));
    return p * bits_to_float((uint32_t)((int)fl + 127) << 23);
}
static __attribute__((noinline)) float flog(float x)
{
    uint32_t b = float_to_bits(x);
    int e = (int)((b >> 23) & 255U) - 127;
    float m = bits_to_float((b & 0x7fffffU) | 0x3f800000U);
    if (m > 1.41421356f) { m *= 0.5f; ++e; }
    float s = (m - 1.0f) / (m + 1.0f), s2 = s * s;
    return 2.0f * s * (1.0f + s2 * (1.0f / 3 + s2 * (1.0f / 5 + s2 * (1.0f / 7)))) + (float)e * 0.69314718f;
}
static __attribute__((noinline)) float ftanh(float x)
{
    if (x > 9.0f) return 1.0f;
    if (x < -9.0f) return -1.0f;
    float e = fexp(2.0f * x);
    return (e - 1.0f) / (e + 1.0f);
}

struct svf { float low, band, f, iq; };
static void svf_init(struct svf *s, float hz, float q, float rate)
{
    s->low = s->band = 0;
    s->f = 2.0f * fsin_cyc(fmin_(hz, rate * 0.42f) / (2.0f * rate));
    s->iq = 1.0f / q;
}
/* mode: 0 low-pass, 1 high-pass, 2 band-pass */
static __attribute__((noinline)) float svf_step(struct svf *s, float in, int mode)
{
    float high = in - s->low - s->band * s->iq;
    s->band += s->f * high;
    s->low += s->f * s->band;
    return mode == 0 ? s->low : mode == 1 ? high : s->band;
}

/* Four prime-length delay lines (29, 37, 43, 53 ms), stored as int16 scaled by 8192. */
struct comb {
    int16_t *line[4];
    unsigned len[4], idx[4];
    float wet, fb;
    int on;
};
static const uint8_t comb_ms[4] = { 29, 37, 43, 53 };
static void comb_init(struct comb *c, unsigned rate, float mix, float fb, int16_t *scratch)
{
    c->on = mix > 0.001f;
    c->wet = mix / 4.0f;
    c->fb = fb;
    for (unsigned d = 0; d < 4; ++d) {
        unsigned len = rate * comb_ms[d] / 1000U;
        c->len[d] = len ? len : 1U;
        c->idx[d] = 0;
        c->line[d] = scratch;
        scratch += c->len[d];
    }
}
static __attribute__((noinline)) float comb_step(struct comb *c, float in)
{
    float wet = 0;
    if (c->on) {
        for (unsigned d = 0; d < 4; ++d) {
            float delayed = (float)c->line[d][c->idx[d]] * (1.0f / 8192.0f);
            c->line[d][c->idx[d]] = (int16_t)(fclamp(in + delayed * c->fb, -3.99f, 3.99f) * 8192.0f);
            if (++c->idx[d] >= c->len[d]) c->idx[d] = 0;
            wet += delayed * c->wet;
        }
    }
    return ftanh(in + wet);
}

struct voice {
    uint32_t rng;
    struct svf a, b;
    float p1, p2, held;
    unsigned rate, swell;
    float inv;
    unsigned total;
};
static float noise(struct voice *v)
{
    uint32_t x = v->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    v->rng = x;
    return (float)(int32_t)x / 2147483648.0f;
}
static float tail(float *ph) { float p = *ph; p -= ffloor(p); *ph = p; return p; }

/* Per-voice sample generators; `i` is the sample index and `t` seconds. */
static float gen_sub_abyss(struct voice *v, unsigned i, float t)
{
    (void)i;
    float atk = fmin_(1.0f, t / 0.003f), env = fexp(-t * 2.9f) * atk;
    float thump = fsin_cyc(26.0f * t - (59.0f / 25.0f) * fexp(-t * 25.0f));
    float click = noise(v) * fexp(-t * 220.0f) * 0.25f;
    return ftanh((thump + click) * env * 2.3f);
}
static float gen_anvil_toll(struct voice *v, unsigned i, float t)
{
    (void)v; (void)i;
    float atk = fmin_(1.0f, t / 0.004f);
    float mod = fsin_cyc(310.0f * 3.14159265f * t) * 10.0f * fexp(-t * 14.0f);
    float bell = fsin_cyc(310.0f * t + mod * (1.0f / 6.2831853f)) * fexp(-t * 1.65f);
    float swell = (1.0f - fexp(-t * 8.5f)) * fexp(-t * 1.15f);
    float under = fsin_cyc(155.0f * t) * swell * 0.48f;
    return ftanh((bell * 0.85f + under) * atk * 1.35f);
}
static float gen_chain_drag(struct voice *v, unsigned i, float t)
{
    static const float off[4] = { 0.0f, 0.018f, 0.034f, 0.055f };
    static const float freq[4] = { 460.0f, 585.0f, 710.0f, 840.0f };
    (void)i;
    float fm = 0, n = 0;
    for (unsigned k = 0; k < 4; ++k) {
        float dt = t - off[k];
        if (dt < 0.0f) continue;
        float env = fexp(-dt * 24.0f);
        float mod = fsin_cyc(freq[k] * 2.37f * dt) * 7.5f * fexp(-dt * 42.0f);
        fm += fsin_cyc(freq[k] * dt + mod * (1.0f / 6.2831853f)) * env * (1.0f - (float)k * 0.14f);
        n += noise(v) * fexp(-dt * 28.0f) * (0.9f - (float)k * 0.12f);
    }
    float hp = svf_step(&v->a, fm * 0.45f, 1), bp = svf_step(&v->b, n * 0.55f, 2);
    return ftanh((hp * 1.1f + bp * 1.25f) * 1.4f);
}
static float gen_bone_click(struct voice *v, unsigned i, float t)
{
    (void)i;
    float imp = t < 0.035f ? noise(v) * fexp(-t * 95.0f) : 0.0f;
    float bp = svf_step(&v->a, imp, 2);
    float env = fexp(-t * 62.0f), snap = 340.0f * fexp(-t * 140.0f);
    float s1 = fsin_cyc((1120.0f + snap) * t);
    float s2 = fsin_cyc((1685.0f + snap * 1.25f) * t) * 0.75f;
    float mixed = fclamp((s1 + s2) * 0.42f * env + bp * 1.35f, -1.0f, 1.0f);
    return ffloor(mixed * 16.0f + 0.5f) / 16.0f * 0.95f;
}
static float gen_static_moth(struct voice *v, unsigned i, float t)
{
    float bp = svf_step(&v->a, noise(v), 2);
    if (i % 5U == 0U)
        v->held = bp * (0.55f + 0.45f * fsin_cyc(38.0f * t)) * fexp(-t * 10.5f) * 1.75f;
    return v->held;
}
static float gen_boiler_drone(struct voice *v, unsigned i, float t)
{
    (void)i;
    float f1 = 62.0f + 48.0f * fexp(-t * 8.0f), f2 = f1 + 3.2f;
    v->p1 += f1 * v->inv; v->p2 += f2 * v->inv;
    float sig = ((2.0f * tail(&v->p1) - 1.0f) + (2.0f * tail(&v->p2) - 1.0f)) * 0.5f;
    float cutoff = 95.0f + 505.0f * fexp(-t * 5.2f);
    v->a.f = 2.0f * fsin_cyc(fmin_(cutoff, (float)v->rate * 0.4f) / (2.0f * (float)v->rate));
    float high = sig - v->a.low - v->a.band / 3.2f;
    v->a.band += v->a.f * high;
    v->a.low += v->a.f * v->a.band;
    float env = fmin_(1.0f, t / 0.005f) * fexp(-t * 3.6f);
    return ftanh(v->a.low * env * 1.85f);
}
static float gen_wire_snap(struct voice *v, unsigned i, float t)
{
    (void)i;
    float freq = 220.0f + 40.0f * fexp(-t * 22.0f);
    v->p1 += freq * v->inv; v->p2 += freq * 2.41f * v->inv;
    float mod = fsin_cyc(tail(&v->p2)) * 6.8f * fexp(-t * 17.0f);
    float twang = fsin_cyc(tail(&v->p1) + mod * (1.0f / 6.2831853f)) * fexp(-t * 7.2f);
    float ping = fsin_cyc(3450.0f * t) * fexp(-t * 115.0f) * 0.45f;
    return ftanh((twang * 0.85f + ping) * 1.4f);
}
static float gen_void_gate(struct voice *v, unsigned i, float t)
{
    if (i >= v->swell) return 0.0f;
    float p = (float)i / (float)v->swell;
    float env = p < 0.992f ? (p > 0.0f ? fexp(2.7f * flog(p)) : 0.0f) : (1.0f - p) / 0.008f;
    float cutoff = 160.0f + 820.0f * p;
    float f = 2.0f * fsin_cyc(cutoff / (2.0f * (float)v->rate));
    float high = noise(v) - v->a.low - v->a.band / 1.8f;
    v->a.band += f * high;
    v->a.low += f * v->a.band;
    float combined = (v->a.low * 0.9f + fsin_cyc(55.0f * t) * 0.85f) * env * 2.4f;
    return fclamp(combined, -0.92f, 0.92f);
}

/* Bank A: the eight stock Ferrum pads (kick, gong, clang, knock, shimmer, tom, chime, breath). */
static float gen_thud(struct voice *v, unsigned i, float t)
{
    (void)i;
    float ph = 38.0f * t - (112.0f / 45.0f) * fexp(-t * 45.0f);
    float n = noise(v) * fexp(-t * 180.0f) * 0.45f;
    return ftanh((fsin_cyc(ph) + n) * fexp(-t * 5.2f) * 2.2f);
}
static float gen_gong(struct voice *v, unsigned i, float t)
{
    static const float ratio[6] = { 1.0f, 1.414f, 1.732f, 2.236f, 2.81f, 3.47f };
    (void)v; (void)i;
    float shimmer = 0.8f + 0.2f * fsin_cyc(3.5f * t), sum = 0;
    for (unsigned r = 0; r < 6; ++r) sum += fsin_cyc(110.0f * ratio[r] * t) * fexp(-t * (1.0f + (float)r * 0.65f));
    return sum / 6.0f * fmin_(1.0f, t / 0.015f) * shimmer * 1.4f;
}
static float gen_clang(struct voice *v, unsigned i, float t)
{
    (void)i;
    float burst = svf_step(&v->a, noise(v) * fexp(-t * 18.0f), 2);
    float mod = fsin_cyc(607.0f * t) * 8.0f * fexp(-t * 28.0f);
    float carrier = fsin_cyc(220.0f * t + mod * (1.0f / 6.2831853f));
    return ftanh((carrier * 0.65f + burst * 0.8f) * fexp(-t * 9.5f) * 1.6f);
}
static float knock_raw(float t)
{
    if (t < 0.0f) return 0.0f;
    float bend = fexp(-t * 20.0f) * 30.0f;
    float a = fsin_cyc((380.0f + bend) * t), b = fsin_cyc((590.0f + bend * 1.3f) * t) * 0.7f;
    return (a + b) * 0.5f * fexp(-t * 32.0f);
}
static float gen_knock(struct voice *v, unsigned i, float t)
{
    (void)v; (void)i;
    return knock_raw(t) + knock_raw(t - 0.015f) * 0.45f;
}
static float gen_shimmer(struct voice *v, unsigned i, float t)
{
    static const float freq[6] = { 410.0f, 608.0f, 738.0f, 1044.0f, 1080.0f, 1600.0f };
    if (i % 4U == 0U) {
        float sum = 0;
        for (unsigned k = 0; k < 6; ++k) sum += fsin_cyc(freq[k] * t) >= 0.0f ? 1.0f : -1.0f;
        v->held = sum / 6.0f * fexp(-t * 16.0f);
    }
    return svf_step(&v->a, v->held, 1);
}
static float gen_tom(struct voice *v, unsigned i, float t)
{
    (void)v; (void)i;
    float ph = 85.0f * t - (115.0f / 18.0f) * fexp(-t * 18.0f);
    float tri = 2.0f * (ph - ffloor(ph + 0.5f));
    if (tri < 0.0f) tri = -tri;
    tri = 2.0f * tri - 1.0f;
    return ftanh(tri * (0.75f + 0.25f * fsin_cyc(28.0f * t)) * fexp(-t * 6.5f) * 1.5f);
}
static float gen_chime(struct voice *v, unsigned i, float t)
{
    (void)v; (void)i;
    float drift = -10.0f * t;
    float mod = fsin_cyc((3864.0f + drift * 2.76f) * t) * 3.5f * fexp(-t * 7.0f);
    return fsin_cyc((1400.0f + drift) * t + mod * (1.0f / 6.2831853f)) * fexp(-t * 4.5f) * 0.85f;
}
static float gen_breath(struct voice *v, unsigned i, float t)
{
    (void)t;
    float p = (float)i / (float)v->total;
    float env = p < 0.98f ? (p > 0.0f ? fexp(2.5f * flog(p)) : 0.0f) : (1.0f - p) / 0.02f;
    v->a.f = 2.0f * fsin_cyc((250.0f + 1550.0f * p) / (2.0f * (float)v->rate));
    float high = noise(v) - v->a.low - v->a.band * v->a.iq;
    v->a.band += v->a.f * high;
    v->a.low += v->a.f * v->a.band;
    return ftanh(v->a.band * env * 1.4f);
}

/* Voices 0-7 are bank B, 8-15 bank A. */
enum { NV = 16 };
static const uint16_t natural_ms[NV] = { 1200, 2100, 620, 220, 420, 850, 600, 560,
                                         750, 2400, 450, 250, 350, 550, 900, 450 };
static const uint32_t seeds[NV] = {
    1001, 2002, 3003, 4004, 5005, 6006, 7007, 8008,
    0x12345678U, 0x12345678U + 7919U, 0x12345678U + 2U * 7919U, 0x12345678U + 3U * 7919U,
    0x12345678U + 4U * 7919U, 0x12345678U + 5U * 7919U, 0x12345678U + 6U * 7919U, 0x12345678U + 7U * 7919U
};
/* Reverb-like comb send and feedback per voice. */
static const struct { float mix, fb; } comb_cfg[NV] = {
    { 0.28f * 0.65f, 0.52f * 0.85f }, { 0.28f * 1.15f, 0.52f }, { 0.28f, 0.52f },
    { 0.28f * 0.75f, 0.52f * 0.8f },  { 0.28f * 0.85f, 0.52f * 0.9f }, { 0.28f * 0.9f, 0.52f * 0.9f },
    { 0.28f, 0.52f },                 { 0.28f * 0.8f, 0.52f * 0.85f },
    { 0.18f, 0.45f }, { 0.35f, 0.60f }, { 0.28f, 0.50f }, { 0.20f, 0.40f },
    { 0.20f, 0.45f }, { 0.25f, 0.50f }, { 0.32f, 0.58f }, { 0.22f, 0.45f }
};

static unsigned frames_for(unsigned voice, unsigned rate, unsigned cap_ms)
{
    if (voice >= NV) return 0;
    unsigned ms = natural_ms[voice];
    if (cap_ms && cap_ms < ms) ms = cap_ms;
    return rate * ms / 1000U;
}
unsigned bankb_frames(unsigned voice, unsigned rate, unsigned cap_ms) { return voice < BANKB_VOICES ? frames_for(voice, rate, cap_ms) : 0; }
unsigned banka_frames(unsigned voice, unsigned rate, unsigned cap_ms) { return voice < BANKB_VOICES ? frames_for(voice + 8, rate, cap_ms) : 0; }
unsigned bankb_scratch_words(unsigned rate) { return rate * 162U / 1000U + 8U; }

typedef float (*gen_fn)(struct voice *, unsigned, float);
static const gen_fn gens[NV] = {
    gen_sub_abyss, gen_anvil_toll, gen_chain_drag, gen_bone_click,
    gen_static_moth, gen_boiler_drone, gen_wire_snap, gen_void_gate,
    gen_thud, gen_gong, gen_clang, gen_knock, gen_shimmer, gen_tom, gen_chime, gen_breath
};

/* One resumable generator; only one render is in flight at a time. */
static struct {
    struct voice v;
    struct comb c;
    gen_fn fn;
    int16_t *out16;
    int8_t *out8;
    unsigned i, frames, fade;
    float gain;
} g;

int padgen_begin(unsigned voice, unsigned rate, unsigned frames,
                 int16_t *out16, int8_t *out8, int16_t *scratch, unsigned scratch_words)
{
    if (voice >= NV || scratch_words < bankb_scratch_words(rate) || (!out16 && !out8)) return -1;
    struct voice *v = &g.v;
    memset(v, 0, sizeof *v);
    v->rng = seeds[voice];
    v->rate = rate;
    v->inv = 1.0f / (float)rate;
    v->swell = rate * 500U / 1000U;
    v->total = rate * natural_ms[voice] / 1000U;
    if (voice == 2) { svf_init(&v->a, 1650.0f, 1.4f, (float)rate); svf_init(&v->b, 2300.0f, 2.2f, (float)rate); }
    else if (voice == 3) svf_init(&v->a, 2100.0f, 2.8f, (float)rate);
    else if (voice == 4) svf_init(&v->a, 5500.0f, 2.2f, (float)rate);
    else if (voice == 10) svf_init(&v->a, 1200.0f, 2.2f, (float)rate);
    else if (voice == 12) svf_init(&v->a, 4200.0f, 1.4f, (float)rate);
    else if (voice == 15) svf_init(&v->a, 250.0f, 4.5f, (float)rate);
    memset(scratch, 0, bankb_scratch_words(rate) * sizeof *scratch);
    comb_init(&g.c, rate, comb_cfg[voice].mix, comb_cfg[voice].fb, scratch);
    g.fn = gens[voice];
    g.out16 = out16; g.out8 = out8;
    g.i = 0; g.frames = frames;
    g.gain = voice < BANKB_VOICES ? 30000.0f : 26200.0f;
    g.fade = frames < v->total ? frames / 8U + 1U : 0U;
    return 0;
}

unsigned padgen_run(unsigned max_frames)
{
    unsigned end = g.frames - g.i > max_frames ? g.i + max_frames : g.frames;
    for (; g.i < end; ++g.i) {
        unsigned i = g.i;
        float s = comb_step(&g.c, g.fn(&g.v, i, (float)i * g.v.inv));
        if (g.fade && i + g.fade >= g.frames) s *= (float)(g.frames - i) / (float)g.fade;
        int q = (int)(s * g.gain);
        if (g.out16) g.out16[i] = (int16_t)q;
        else g.out8[i] = (int8_t)(q >> 8);
    }
    return g.frames - g.i;
}

static int render(unsigned voice, unsigned rate, unsigned frames,
                  int16_t *out16, int8_t *out8, int16_t *scratch, unsigned scratch_words)
{
    if (padgen_begin(voice, rate, frames, out16, out8, scratch, scratch_words)) return -1;
    padgen_run(frames);
    return 0;
}
int bankb_render(unsigned voice, unsigned rate, unsigned frames,
                 int16_t *out16, int8_t *out8, int16_t *scratch, unsigned scratch_words)
{
    return voice < BANKB_VOICES ? render(voice, rate, frames, out16, out8, scratch, scratch_words) : -1;
}
int banka_render(unsigned voice, unsigned rate, unsigned frames,
                 int16_t *out16, int8_t *out8, int16_t *scratch, unsigned scratch_words)
{
    return voice < BANKB_VOICES ? render(voice + 8, rate, frames, out16, out8, scratch, scratch_words) : -1;
}