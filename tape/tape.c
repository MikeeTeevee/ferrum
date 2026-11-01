/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include "tape.h"
#include <string.h>

#define B FM1_BLOCK_FRAMES

/* 2^(i/32) in Q16, i = 0..32 */
static const uint32_t exp2_lut[33] = {
    65536, 66971, 68438, 69936, 71468, 73032, 74632, 76266, 77936, 79642, 81386,
    83169, 84990, 86851, 88752, 90696, 92682, 94711, 96785, 98905, 101070, 103283,
    105545, 107856, 110218, 112631, 115098, 117618, 120194, 122825, 125515, 128263, 131072
};
static const uint16_t comb_len[4] = { 1116, 1188, 1277, 1356 };
static const uint16_t allp_len[2] = { 556, 441 };

/* Parabolic sine: 16-bit phase to Q15, about 6% distortion, fine for LFOs. */
static int32_t sin_q15(uint16_t ph)
{
    int32_t h = ph & 0x7fff;
    int32_t v = (h * (32768 - h)) >> 13;
    if (v > 32767) v = 32767;
    return (ph & 0x8000) ? -v : v;
}
static int32_t rnd_s(struct tape *t)
{
    t->rng = t->rng * 1664525u + 1013904223u;
    return (int32_t)(t->rng >> 16) - 32768;
}
static int32_t exp2_q16(int32_t octaves_q16)
{
    int32_t ip = octaves_q16 >> 16;
    uint32_t fr = (uint32_t)octaves_q16 & 0xffffU;
    uint32_t i = fr >> 11, w = fr & 0x7ffU;
    uint32_t v = exp2_lut[i] + (((exp2_lut[i + 1] - exp2_lut[i]) * w) >> 11);
    if (ip >= 0) return ip > 8 ? (int32_t)(65536u << 8) : (int32_t)(v << ip);
    return ip < -16 ? 0 : (int32_t)(v >> -ip);
}
static inline int32_t sat16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
/* Cubic soft clip: +-1.5 full scale maps to +-1.0 */
static int32_t softclip(int32_t x)
{
    if (x > 49152) x = 49152;
    if (x < -49152) x = -49152;
    int32_t sq = ((x >> 2) * (x >> 2)) >> 11;
    int32_t cube = (sq * (x >> 3)) >> 12;
    return x - ((cube * 4854) >> 15);
}

int tape_pcm_read(void *ctx, uint32_t start, uint32_t count, int16_t *out)
{
    memcpy(out, (const int16_t *)ctx + start, count * sizeof(int16_t));
    return 0;
}

void tape_init(struct tape *t)
{
    memset(t, 0, sizeof *t);
    t->rng = 0x1234567U;
    t->length = 20U * TAPE_RATE;
    for (unsigned i = 0; i < TAPE_PADS; ++i) {
        t->pad[i].level = 200;
        t->pad[i].reverb = 40;
        t->pad[i].delay = 40;
    }
    t->wow = 40; t->flutter = 40; t->wobble = 20; t->hiss = 20; t->decay = 255;
    t->delay_ms = 300; t->delay_feedback = 100; t->reverb_size = 150;
    t->delay_tap_q8 = (int32_t)t->delay_ms * 11290;
}
void tape_set_seconds(struct tape *t, unsigned seconds)
{
    if (seconds < TAPE_MIN_SECONDS) seconds = TAPE_MIN_SECONDS;
    if (seconds > TAPE_MAX_SECONDS) seconds = TAPE_MAX_SECONDS;
    t->seconds_req = (uint8_t)seconds;
}
unsigned tape_seconds(const struct tape *t)
{
    return t->seconds_req ? t->seconds_req : t->length / TAPE_RATE;
}
void tape_set_motion(struct tape *t, enum tape_motion m) { t->motion = (uint8_t)m; }
void tape_key_speed(struct tape *t, int active, int32_t speed_q16)
{
    t->key_speed_q16 = speed_q16;
    t->key_active = active ? 1 : 0;
}
void tape_set_bend(struct tape *t, int permille)
{
    t->bend = (int16_t)(permille > 1000 ? 1000 : permille < -1000 ? -1000 : permille);
}
void tape_pad_set_source(struct tape *t, unsigned pad, const struct tape_pad_source *src)
{
    if (pad < TAPE_PADS) t->pad[pad].src = *src;
}
void tape_pad_set_mix(struct tape *t, unsigned pad, unsigned level, unsigned reverb, unsigned delay)
{
    if (pad >= TAPE_PADS) return;
    t->pad[pad].level = (uint8_t)level;
    t->pad[pad].reverb = (uint8_t)reverb;
    t->pad[pad].delay = (uint8_t)delay;
}
void tape_trigger(struct tape *t, unsigned pad, unsigned velocity)
{
    uint8_t head = t->trig_head, next = (uint8_t)((head + 1U) % TAPE_TRIGGERS);
    if (pad >= TAPE_PADS || next == t->trig_tail) return;
    t->trig_pad[head] = (uint8_t)pad;
    t->trig_vel[head] = (uint8_t)(velocity > 127 ? 127 : velocity ? velocity : 1);
    t->trig_head = next;
}
void tape_scrub(struct tape *t, int pad) { t->scrub_pad = (uint8_t)(pad < 0 ? 0 : pad + 1); }
void tape_clear(struct tape *t) { t->clear_req = 1; }
unsigned tape_progress_permille(const struct tape *t)
{
    uint32_t len = t->length;
    return len ? (unsigned)((uint64_t)t->pos * 1000U / len) : 0;
}
unsigned tape_markers(const struct tape *t, uint16_t *permille, uint8_t *pad, unsigned max)
{
    unsigned n = t->nhits, len = t->length;
    if (n > max) n = max;
    for (unsigned i = 0; i < n; ++i) {
        permille[i] = (uint16_t)((uint64_t)t->hit[i].pos * 1000U / len);
        pad[i] = t->hit[i].pad;
    }
    return n;
}

/* Accumulate one pad source into the block. tp != NULL: tape playback, position
 * follows the tape delta tp[] (may run backwards); tp == NULL: live voice. */
static FM1_AUDIO_CODE void mix_source(struct tape *t, const struct tape_pad *p, int64_t idx0,
                                      const int32_t *tp, int gain, int32_t *dry, int32_t *rs,
                                      int32_t *ds)
{
    int64_t ix[B], lo_v, hi_v;
    uint32_t frames = p->src.frames;
    int64_t ratio = (int64_t)(((uint64_t)p->src.rate << 16) / TAPE_RATE);
    for (unsigned i = 0; i < B; ++i)
        ix[i] = tp ? idx0 + (((int64_t)tp[i] * ratio) >> 16) : idx0 + (int64_t)i * ratio;
    lo_v = hi_v = ix[0];
    for (unsigned i = 1; i < B; ++i) {
        if (ix[i] < lo_v) lo_v = ix[i];
        if (ix[i] > hi_v) hi_v = ix[i];
    }
    int64_t lo = lo_v >> 16, hi = (hi_v >> 16) + 1;
    if (hi < 0 || lo >= (int64_t)frames) return;
    if (lo < 0) lo = 0;
    if (hi >= (int64_t)frames) hi = frames - 1;
    if (hi - lo + 1 > TAPE_WINDOW) return;
    if (p->src.read(p->src.ctx, (uint32_t)lo, (uint32_t)(hi - lo + 1), t->window) != 0) return;
    int64_t end = (int64_t)frames << 16;
    for (unsigned i = 0; i < B; ++i) {
        int64_t v = ix[i];
        if (v < 0 || v >= end) continue;
        int64_t i0 = v >> 16;
        int32_t a = t->window[i0 - lo];
        int32_t b = i0 + 1 <= hi ? t->window[i0 + 1 - lo] : a;
        int32_t s = a + (((b - a) * (int32_t)((v & 0xffff) >> 1)) >> 15);
        s = (s * gain) >> 8;
        dry[i] += s;
        rs[i] += (s * p->reverb) >> 8;
        ds[i] += (s * p->delay) >> 8;
    }
}

static unsigned hit_span(const struct tape_pad *p)
{
    if (!p->src.rate) return 0;
    return (unsigned)(((uint64_t)p->src.frames * TAPE_RATE) / p->src.rate) + 1U;
}

FM1_AUDIO_CODE void tape_render(struct tape *t, int32_t *out)
{
    int32_t tp[B + 1], tdry[B], ldry[B], rs[B], ds[B];
    memset(tdry, 0, sizeof tdry); memset(ldry, 0, sizeof ldry);
    memset(rs, 0, sizeof rs); memset(ds, 0, sizeof ds);

    if (t->clear_req) {
        t->nhits = 0;
        memset(t->voice, 0, sizeof t->voice);
        t->clear_req = 0;
    }
    int32_t len = (int32_t)t->length;
    unsigned n = t->nhits;
    if (t->seconds_req) {
        int32_t nl = (int32_t)t->seconds_req * TAPE_RATE;
        t->seconds_req = 0;
        if (nl != len) {
            len = nl;
            t->length = (uint32_t)nl;
            if ((int32_t)t->pos >= len) t->pos %= (uint32_t)len;
            for (unsigned i = 0; i < n;)
                if ((int32_t)t->hit[i].pos >= len) t->hit[i] = t->hit[--n]; else ++i;
        }
    }

    /* Triggers: always sound live; dub when recording at forward tape speed. */
    while (t->trig_tail != t->trig_head) {
        unsigned pad = t->trig_pad[t->trig_tail], vel = t->trig_vel[t->trig_tail];
        t->trig_tail = (uint8_t)((t->trig_tail + 1U) % TAPE_TRIGGERS);
        if (!t->pad[pad].src.frames) continue;
        unsigned slot = t->blocks % TAPE_LIVE_VOICES;
        for (unsigned v = 0; v < TAPE_LIVE_VOICES; ++v)
            if (!t->voice[v].active) { slot = v; break; }
        t->voice[slot].pos_q16 = 0;
        t->voice[slot].pad = (uint8_t)pad;
        t->voice[slot].vel = (uint8_t)vel;
        t->voice[slot].active = 1;
        if (t->rec && t->speed_q16 > 16384 && n < TAPE_MAX_HITS) {
            struct tape_hit *h = &t->hit[n++];
            h->pos = t->pos; h->pad = (uint8_t)pad; h->vel = (uint8_t)vel;
            h->gain = 255; h->fresh = 1;
        }
    }

    /* Target speed: transport, key page, freak chaos, bend, then tape flutter. */
    int32_t base;
    if (t->key_active) base = t->key_speed_q16;
    else base = t->motion == TAPE_PLAY ? 65536 : t->motion == TAPE_FF ? 6 * 65536 :
                t->motion == TAPE_REW ? -6 * 65536 : 0;
    int moving = base != 0;
    int32_t freak = t->freak;
    if ((t->blocks % 24U) == 0) t->chaos_t = rnd_s(t);
    t->chaos_v += (t->chaos_t - t->chaos_v) >> 4;
    if (moving && freak) base += (t->chaos_v * freak * 10) >> 8;
    int32_t d = base - t->base_speed;
    if (d > -64 && d < 64) t->base_speed = base; else t->base_speed += d >> 6;

    t->lfo_wow = (uint16_t)(t->lfo_wow + 209);
    t->lfo_flut = (uint16_t)(t->lfo_flut + 1712);
    t->lfo_flut2 = (uint16_t)(t->lfo_flut2 + 2473);
    if ((t->blocks & 63U) == 0) t->wobble_t = rnd_s(t);
    t->wobble_v += (t->wobble_t - t->wobble_v) >> 6;
    int32_t flutter_depth = t->flutter + (freak >> 2);
    if (flutter_depth > 255) flutter_depth = 255;
    int32_t wow = (((sin_q15((uint16_t)t->lfo_wow) * (int32_t)t->wow) >> 8) * 786) >> 15;
    int32_t flut = (sin_q15((uint16_t)t->lfo_flut) * 2 + sin_q15((uint16_t)t->lfo_flut2)) / 3;
    flut = (((flut * flutter_depth) >> 8) * 300) >> 15;
    int32_t wob = (((t->wobble_v * (int32_t)t->wobble) >> 8) * 3500) >> 15;
    int32_t bendf = exp2_q16((t->bend * 7 * 65536) / 12000);
    int64_t target = ((int64_t)t->base_speed * (65536 + wow + flut + wob) >> 16) * bendf >> 16;
    int32_t limit = TAPE_MAX_SPEED * 65536;
    if (target > limit) target = limit;
    if (target < -limit) target = -limit;

    int32_t prev = t->speed_q16, cur = (int32_t)target;
    tp[0] = t->frac;
    int32_t tpmin = tp[0], tpmax = tp[0];
    for (unsigned i = 0; i < B; ++i) {
        tp[i + 1] = tp[i] + prev + (int32_t)(((int64_t)(cur - prev) * (int32_t)(i + 1)) / B);
        if (tp[i + 1] < tpmin) tpmin = tp[i + 1];
        if (tp[i + 1] > tpmax) tpmax = tp[i + 1];
    }
    int32_t pos0 = (int32_t)t->pos;
    int32_t head_lo = pos0 + (tpmin >> 16) - 1, head_hi = pos0 + (tpmax >> 16) + 1;

    /* Scrub: erase this pad's hits at the head, and any sounding under it. */
    if (t->scrub_pad) {
        unsigned pad = t->scrub_pad - 1U;
        for (unsigned i = 0; i < n;) {
            int hit_erased = 0;
            if (t->hit[i].pad == pad) {
                int32_t span = (int32_t)hit_span(&t->pad[pad]);
                for (int k = -1; k <= 1; ++k) {
                    int32_t hp = (int32_t)t->hit[i].pos + k * len;
                    if (hp <= head_hi && hp + span >= head_lo) { hit_erased = 1; break; }
                }
            }
            if (hit_erased) t->hit[i] = t->hit[--n]; else ++i;
        }
    }

    /* Dubbed hits at the playhead. */
    unsigned active = 0;
    for (unsigned i = 0; i < n && active < TAPE_MAX_ACTIVE; ++i) {
        const struct tape_hit *h = &t->hit[i];
        const struct tape_pad *p = &t->pad[h->pad];
        if (h->fresh || !p->src.frames) continue;
        int32_t span = (int32_t)hit_span(p);
        int gain = (((int)p->level * (h->vel * 2)) >> 8) * h->gain >> 8;
        for (int k = -1; k <= 1 && active < TAPE_MAX_ACTIVE; ++k) {
            int32_t hp = (int32_t)h->pos + k * len;
            if (hp > head_hi || hp + span < head_lo) continue;
            int64_t ratio = (int64_t)(((uint64_t)p->src.rate << 16) / TAPE_RATE);
            mix_source(t, p, (int64_t)(pos0 - hp) * ratio, tp, gain, tdry, rs, ds);
            ++active;
        }
    }

    /* Live voices play at real time, outside tape speed and tape effects. */
    for (unsigned v = 0; v < TAPE_LIVE_VOICES; ++v) {
        struct tape_voice *voice = &t->voice[v];
        if (!voice->active) continue;
        const struct tape_pad *p = &t->pad[voice->pad];
        int gain = ((int)p->level * (voice->vel * 2)) >> 8;
        mix_source(t, p, voice->pos_q16, NULL, gain, ldry, rs, ds);
        int64_t ratio = (int64_t)(((uint64_t)p->src.rate << 16) / TAPE_RATE);
        voice->pos_q16 += ratio * B;
        if (voice->pos_q16 >= ((int64_t)p->src.frames << 16)) voice->active = 0;
    }

    /* Tape chain, delay, reverb, soft clip. */
    int32_t spd = cur < 0 ? -cur : cur, unit = spd > 65536 ? 65536 : spd;
    int32_t head_a = (18800 * (unit >> 4)) >> 12;
    if (head_a < 1500) head_a = 1500;
    int32_t hiss = ((int32_t)t->hiss * unit) >> 16;
    int32_t wind = spd > 85000 ? ((spd - 65536) > 4 * 65536 ? 4 * 65536 : (spd - 65536)) : 0;
    if (spd > 65536) head_a = head_a * 2 / 3;
    int32_t fb = t->delay_feedback + (freak >> 1);
    if (fb > 235) fb = 235;
    int32_t tap_target = (int32_t)t->delay_ms * 11290;
    if (tap_target > (TAPE_DELAY_FRAMES - 4) * 256) tap_target = (TAPE_DELAY_FRAMES - 4) * 256;
    int32_t comb_fb = 22938 + (int32_t)t->reverb_size * 36;
    for (unsigned i = 0; i < B; ++i) {
        int32_t x = tdry[i] + ((rnd_s(t) >> 6) * hiss >> 8);
        if (wind) {
            t->lp_wind += (((rnd_s(t) >> 3) * (wind >> 8) >> 11) - t->lp_wind) / 16;
            x += t->lp_wind;
        }
        t->lp_tape += ((x - t->lp_tape) * head_a) / 32768;
        int32_t dryv = t->lp_tape + ldry[i];

        int32_t step = tap_target - t->delay_tap_q8;
        step = step > 64 ? 64 : step < -64 ? -64 : step;
        t->delay_tap_q8 += step;
        int32_t rp = ((int32_t)t->delay_w << 8) - t->delay_tap_q8;
        if (rp < 0) rp += TAPE_DELAY_FRAMES << 8;
        unsigned r0 = (unsigned)(rp >> 8) % TAPE_DELAY_FRAMES, r1 = (r0 + 1) % TAPE_DELAY_FRAMES;
        int32_t da = t->delay_buf[r0], db = t->delay_buf[r1];
        int32_t dly = da + (((db - da) * (rp & 255)) >> 8);
        t->lp_dly += ((dly - t->lp_dly) * 13000) / 32768;
        t->delay_buf[t->delay_w] = (int16_t)sat16(ds[i] + ((t->lp_dly * fb) / 256));
        t->delay_w = (uint16_t)((t->delay_w + 1U) % TAPE_DELAY_FRAMES);

        int32_t rin = rs[i] >> 2, csum[4], mono = 0;
        for (unsigned c = 0; c < 4; ++c) {
            int32_t o = t->comb[c][t->comb_p[c]];
            t->comb_lp[c] += ((o - t->comb_lp[c]) * 13000) / 32768;
            t->comb[c][t->comb_p[c]] = (int16_t)sat16(rin + ((t->comb_lp[c] * comb_fb) / 32768));
            t->comb_p[c] = (uint16_t)((t->comb_p[c] + 1U) % comb_len[c]);
            csum[c] = o;
            mono += o;
        }
        for (unsigned a = 0; a < 2; ++a) {
            int32_t o = t->allp[a][t->allp_p[a]];
            t->allp[a][t->allp_p[a]] = (int16_t)sat16(mono + (o / 2));
            mono = o - mono;
            t->allp_p[a] = (uint16_t)((t->allp_p[a] + 1U) % allp_len[a]);
        }
        int32_t wide = (csum[0] - csum[1] + csum[2] - csum[3]) >> 2;
        int32_t base_mix = dryv + dly;
        out[2 * i] = softclip(base_mix + mono + wide) * 256;
        out[2 * i + 1] = softclip(base_mix + mono - wide) * 256;
    }

    /* Advance the head; a loop wrap re-arms fresh hits and decays the tape. */
    int32_t total = tp[B];
    int32_t np = pos0 + (total >> 16);
    int wrapped = 0;
    while (np >= len) { np -= len; wrapped = 1; }
    while (np < 0) { np += len; wrapped = 1; }
    if (wrapped) {
        for (unsigned i = 0; i < n;) {
            t->hit[i].fresh = 0;
            t->hit[i].gain = (uint8_t)(((unsigned)t->hit[i].gain * t->decay) / 255U);
            if (t->hit[i].gain < 8) t->hit[i] = t->hit[--n]; else ++i;
        }
    }
    t->nhits = (uint16_t)n;
    t->pos = (uint32_t)np;
    t->frac = (uint16_t)(total & 0xffff);
    t->speed_q16 = cur;
    ++t->blocks;
}
