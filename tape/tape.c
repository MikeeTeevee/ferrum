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
static const uint16_t hall_allp_len[TAPE_ALLPASSES] = { 556, 441, 341, 225 };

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
    t->grain_ms = 250;
    t->synth_ratio = 1; t->synth_drive = 77; t->synth_tone = 41;
    t->synth_flux = 71; t->synth_detune = 51; t->synth_attack = 26;
    t->synth_release = 52; t->synth_lag = 123; t->synth_resonance = 56;
    t->synth_gap = 58; t->synth_feedback = 89;
    t->synth_flux_decay = t->synth_filter_decay = 63;
    t->synth_core_balance = 128;
    t->synth_capstan_speed_q32 = UINT64_C(1) << 32;
    for (unsigned i = 0; i < TAPE_PADS; ++i) {
        t->pad[i].level = 200;
        t->pad[i].reverb = 40;
        t->pad[i].delay = 40;
    }
    t->wow = 40; t->flutter = 40; t->wobble = 20; t->hiss = 20; t->decay = 255;
    t->synth_reverb = 90; t->synth_shimmer = 60;
    t->synth_prev_reverb = t->synth_reverb; t->synth_prev_shimmer = t->synth_shimmer;
    t->delay_ms = 300; t->delay_feedback = 100; t->reverb_size = 150;
    t->delay_tap_q8 = (int32_t)t->delay_ms * 11290;
}
void tape_cache_bind(struct tape *t, int16_t *stereo, unsigned frames)
{
    t->cache = stereo;
    t->cache_frames = frames;
    tape_cache_invalidate(t);
}
void tape_cache_invalidate(struct tape *t)
{
    t->cache_valid = 0;
    t->cache_fill_frames = 0;
    t->cache_fill_active = 0;
}
void tape_set_seconds(struct tape *t, unsigned seconds)
{
    if (seconds < TAPE_MIN_SECONDS) seconds = TAPE_MIN_SECONDS;
    if (seconds > TAPE_MAX_SECONDS) seconds = TAPE_MAX_SECONDS;
    t->seconds_req = (uint8_t)seconds;
    tape_cache_invalidate(t);
}
unsigned tape_seconds(const struct tape *t)
{
    return t->seconds_req ? t->seconds_req : t->length / TAPE_RATE;
}
void tape_set_motion(struct tape *t, enum tape_motion m) { t->motion = (uint8_t)m; }
void tape_set_grain_ms(struct tape *t, unsigned milliseconds)
{
    if (milliseconds < TAPE_GRAIN_MIN_MS) milliseconds = TAPE_GRAIN_MIN_MS;
    if (milliseconds > TAPE_GRAIN_MAX_MS) milliseconds = TAPE_GRAIN_MAX_MS;
    t->grain_ms = (uint16_t)milliseconds;
}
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
    if (pad < TAPE_PADS) {
        t->pad[pad].src = *src;
        tape_cache_invalidate(t);
    }
}
void tape_pad_set_mix(struct tape *t, unsigned pad, unsigned level, unsigned reverb, unsigned delay)
{
    if (pad >= TAPE_PADS) return;
    t->pad[pad].level = (uint8_t)level;
    t->pad[pad].reverb = (uint8_t)reverb;
    t->pad[pad].delay = (uint8_t)delay;
    tape_cache_invalidate(t);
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
void tape_clear(struct tape *t) { t->clear_req = 1; tape_cache_invalidate(t); }
enum { SLOT_REQ_NONE, SLOT_REQ_SAVE, SLOT_REQ_LOAD };
int tape_slot_save(struct tape *t, unsigned slot)
{
    if (slot >= TAPE_SAVE_SLOTS) return -1;
    t->slot_req_index = (uint8_t)slot;
    t->slot_req = SLOT_REQ_SAVE;
    return 0;
}
int tape_slot_load(struct tape *t, unsigned slot)
{
    if (slot >= TAPE_SAVE_SLOTS || !t->slot[slot].valid) return -1;
    t->slot_req_index = (uint8_t)slot;
    t->slot_req = SLOT_REQ_LOAD;
    return 0;
}
int tape_slot_import(struct tape *t, unsigned slot, unsigned seconds,
                     const struct tape_hit *hits, unsigned count,
                     const struct tape_pad_mix *mix)
{
    if (slot >= TAPE_SAVE_SLOTS || count > TAPE_MAX_HITS || (count && !hits)) return -1;
    struct tape_slot *saved = &t->slot[slot];
    if (!seconds && !count) {
        saved->valid = 0;
        saved->nhits = 0;
        saved->length = 0;
        return 0;
    }
    if (seconds < TAPE_MIN_SECONDS || seconds > TAPE_MAX_SECONDS) return -1;
    uint32_t length = seconds * TAPE_RATE;
    for (unsigned i = 0; i < count; ++i)
        if (hits[i].pos >= length || hits[i].pad > TAPE_SYNTH_PAD ||
            !hits[i].vel || hits[i].vel > 127 ||
            (hits[i].pad == TAPE_SYNTH_PAD &&
             ((int8_t)hits[i].note < 12 * TAPE_SYNTH_OCT_MIN ||
              (int8_t)hits[i].note > TAPE_SYNTH_NOTES - 1 + 12 * TAPE_SYNTH_OCT_MAX ||
              hits[i].ratio > 4 ||
              hits[i].synth.version > 2 ||
              (hits[i].synth.version == 2 &&
               (hits[i].synth.flux_env == -128 || hits[i].synth.filter_env == -128)) ||
              !hits[i].duration || hits[i].duration > length))) return -1;
    saved->valid = 0;
    for (unsigned i = 0; i < count; ++i) {
        saved->hit[i] = hits[i];
        saved->hit[i].fresh = 0;
    }
    for (unsigned i = 0; i < TAPE_PADS; ++i) {
        if (mix) saved->mix[i] = mix[i];
        else saved->mix[i] = (struct tape_pad_mix){ t->pad[i].level, t->pad[i].reverb, t->pad[i].delay, t->pad[i].pitch };
    }
    saved->length = length;
    saved->nhits = (uint16_t)count;
    saved->valid = 1;
    return 0;
}
const struct tape_slot *tape_slot_get(const struct tape *t, unsigned slot)
{
    return slot < TAPE_SAVE_SLOTS ? &t->slot[slot] : NULL;
}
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

/* Source frames per output frame, Q16, including the pad's semitone pitch. */
static int64_t pad_ratio(const struct tape_pad *p)
{
    int64_t base = (int64_t)(((uint64_t)p->src.rate << 16) / TAPE_RATE);
    return (base * exp2_q16(p->pitch * 65536 / 12)) >> 16;
}

/* Accumulate one pad source into the block. tp != NULL: tape playback, position
 * follows the tape delta tp[] (may run backwards); tp == NULL: live voice. */
static FM1_AUDIO_CODE void mix_source(struct tape *t, const struct tape_pad *p, int64_t idx0,
                                      const int32_t *tp, int gain, int32_t *dry, int32_t *rs,
                                      int32_t *ds)
{
    enum { EDGE_FADE_FRAMES = 160 };
    int64_t ix[B];
    uint32_t frames = p->src.frames;
    int64_t ratio = pad_ratio(p);
    for (unsigned i = 0; i < B; ++i)
        ix[i] = tp ? idx0 + (((int64_t)tp[i] * ratio) >> 16) : idx0 + (int64_t)i * ratio;
    int64_t end = (int64_t)frames << 16;
    unsigned decay = t->decay;
    int reverse = tp && (t->grain_active ? t->speed_q16 < 0 : tp[B] < 0);
    for (unsigned first = 0; first < B;) {
        unsigned last = first + 1;
        int64_t lo_v = ix[first], hi_v = ix[first];
        while (last < B) {
            int64_t lo_next = ix[last] < lo_v ? ix[last] : lo_v;
            int64_t hi_next = ix[last] > hi_v ? ix[last] : hi_v;
            if ((hi_next >> 16) - (lo_next >> 16) + 2 > TAPE_WINDOW) break;
            lo_v = lo_next; hi_v = hi_next; ++last;
        }
        int64_t lo = lo_v >> 16, hi = (hi_v >> 16) + 1;
        if (hi < 0 || lo >= (int64_t)frames) { first = last; continue; }
        if (lo < 0) lo = 0;
        if (hi >= (int64_t)frames) hi = frames - 1;
        if (p->src.read(p->src.ctx, (uint32_t)lo, (uint32_t)(hi - lo + 1), t->window) != 0) {
            first = last;
            continue;
        }
        for (unsigned i = first; i < last; ++i) {
        int64_t v = ix[i];
        if (v < 0 || v >= end) continue;
        int64_t i0 = v >> 16;
        int32_t a = t->window[i0 - lo];
        int32_t b = i0 + 1 <= hi ? t->window[i0 + 1 - lo] : a;
        int32_t s = a + (((b - a) * (int32_t)((v & 0xffff) >> 1)) >> 15);
        s = (s * gain) >> 8;
        uint32_t age = reverse ? frames - 1U - (uint32_t)i0 : (uint32_t)i0;
        uint32_t edge = age >= EDGE_FADE_FRAMES ? 255U : age * 255U / EDGE_FADE_FRAMES;
        uint32_t remaining = frames - 1U - age;
        uint32_t fade_out = remaining >= EDGE_FADE_FRAMES ? 255U :
                            remaining * 255U / EDGE_FADE_FRAMES;
        if (fade_out < edge) edge = fade_out;
        s = (s * (int32_t)edge) / 255;
        if (decay < 255 && frames > 1) {
            unsigned envelope = 255U - ((255U - decay) * age) / (frames - 1U);
            s = (s * (int32_t)envelope) / 255;
        }
        dry[i] += s;
        rs[i] += (s * p->reverb) >> 8;
        ds[i] += (s * p->delay) >> 8;
        }
        first = last;
    }
}

static unsigned hit_span(const struct tape_pad *p)
{
    int64_t ratio = p->src.rate ? pad_ratio(p) : 0;
    if (ratio <= 0) return 0;
    return (unsigned)(((uint64_t)p->src.frames << 16) / (uint64_t)ratio) + 1U;
}

/* Stateless FM voice permits exact tape-position reads, including reverse and grains. */
static uint32_t synth_increment(uint8_t note)
{
    /* Notes are signed semitones from C3 so the octave shift can go below it. */
    return (uint32_t)(((uint64_t)12739519U * exp2_q16((int32_t)(int8_t)note * 65536 / 12)) >> 16);
}
static int32_t synth_sine(uint16_t phase)
{
    static const int16_t quarter[65] = {
        0,804,1608,2410,3212,4011,4808,5602,6393,7179,7962,8739,9512,10278,11039,11793,
        12539,13279,14010,14732,15446,16151,16846,17530,18204,18868,19519,20159,20787,
        21403,22005,22594,23170,23731,24279,24811,25329,25832,26319,26790,27245,27683,
        28105,28510,28898,29268,29621,29956,30273,30571,30852,31113,31356,31580,31785,
        31971,32137,32285,32412,32521,32609,32678,32728,32757,32767
    };
    unsigned p = phase & 0x7fffU;
    if (p > 16384U) p = 32768U - p;
    unsigned index = p >> 8, frac = p & 255U;
    int32_t value = quarter[index];
    if (index < 64) value += (quarter[index + 1] - value) * (int32_t)frac / 256;
    return phase & 0x8000U ? -value : value;
}

/* Two cycles make all five ratios periodic; filter the table at its own sample rate. */
static const int16_t *synth_wave(struct tape *t, uint32_t inc, unsigned ratio, unsigned drive, unsigned tone)
{
    static const uint8_t ratios[5] = { 1, 2, 3, 4, 6 };
    for (unsigned i = 0; i < TAPE_SYNTH_WAVES; ++i) {
        const struct tape_synth_wave *w = &t->synth_wave[0][i];
        if (w->valid && !w->version && w->increment == inc && w->ratio == ratio && w->drive == drive && w->tone == tone)
            return w->samples;
    }
    struct tape_synth_wave *w = &t->synth_wave[0][t->synth_wave_next[0]];
    t->synth_wave_next[0] = (uint8_t)((t->synth_wave_next[0] + 1U) % TAPE_SYNTH_WAVES);
    w->version = 0; w->increment = inc; w->ratio = (uint8_t)ratio; w->drive = (uint8_t)drive; w->tone = (uint8_t)tone;
    uint32_t cutoff = 200U + tone * 9800U / 255U;
    uint64_t phase64 = ((uint64_t)cutoff << 48) / ((uint64_t)inc * TAPE_RATE * 256U);
    uint16_t omega = (uint16_t)(phase64 > 32767U ? 32767U : phase64);
    int32_t cosw = synth_sine((uint16_t)(omega + 16384U));
    int32_t alpha = synth_sine(omega) / 2; /* Web Audio's default low-pass Q is 1. */
    int32_t a0 = 32768 + alpha;
    int32_t b0 = (32768 - cosw) / 2, b1 = 32768 - cosw;
    int32_t a1 = -2 * cosw, a2 = 32768 - alpha;
    int32_t x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    int32_t k = 26 + (int32_t)drive * 2534 / 255;
    for (unsigned i = 0; i < TAPE_SYNTH_WAVE_SIZE * 8U; ++i) {
        unsigned index = i % TAPE_SYNTH_WAVE_SIZE;
        uint16_t carrier = (uint16_t)(index * 256U);
        uint16_t modphase = (uint16_t)(index * 128U * ratios[ratio]);
        int32_t modulation = synth_sine(modphase) * 15646 / 32768;
        int32_t x = synth_sine((uint16_t)(carrier + modulation)) * 35 / 100;
        int32_t mag = x < 0 ? -x : x;
        int32_t biased = x + (int32_t)((int64_t)x * mag * 8 / (100 * 32768));
        int32_t ab = biased < 0 ? -biased : biased;
        int32_t denom = 102944 + k * ab / 256;
        int32_t shaped = (int32_t)((int64_t)(768 + k) * biased * 11438 / (256 * denom));
        int32_t y = (int32_t)(((int64_t)b0 * shaped + (int64_t)b1 * x1 + (int64_t)b0 * x2 -
                               (int64_t)a1 * y1 - (int64_t)a2 * y2) / a0);
        x2 = x1; x1 = shaped; y2 = y1; y1 = y;
        if (i >= TAPE_SYNTH_WAVE_SIZE * 7U) w->samples[index] = (int16_t)sat16(y);
    }
    w->valid = 1;
    return w->samples;
}
static int32_t synth_sample(const int16_t *wave, uint32_t inc,
                            int64_t age_q16, uint32_t duration)
{
    if (age_q16 < 0) return 0;
    uint64_t age = (uint64_t)age_q16 >> 16;
    const uint32_t attack = TAPE_RATE * 40U / 1000U, release = TAPE_RATE * 120U / 1000U;
    if (age >= (uint64_t)duration + release) return 0;
    uint32_t env = age < attack ? (uint32_t)(age * 32767U / attack) : 32767U;
    if (age >= duration) {
        uint32_t release_start = duration < attack ? duration * 32767U / attack : 32767U;
        env = release_start * (uint32_t)(duration + release - age) / release;
    }
    uint64_t phase = (((uint64_t)age_q16 * inc) >> 16) & 0x1ffffffffULL;
    unsigned index = (unsigned)(phase >> 24), frac = (unsigned)(phase >> 8) & 65535U;
    int32_t signal = wave[index] + (int32_t)(((int64_t)(wave[(index + 1U) % TAPE_SYNTH_WAVE_SIZE] -
                                                               wave[index]) * frac) >> 16);
    return signal * (int32_t)env / 32768;
}

static unsigned synth_attack_ms(const struct tape_synth_extra *p) { return 5U + p->attack * 395U / 255U; }
static unsigned synth_release_ms(const struct tape_synth_extra *p) { return 40U + p->release * 1460U / 255U; }
static uint32_t synth_release_frames(const struct tape_synth_extra *p)
{
    return p->version ? synth_release_ms(p) * TAPE_RATE / 1000U * 5U : TAPE_RATE * 120U / 1000U;
}

static struct tape_synth_extra synth_current_patch(const struct tape *t)
{
    return (struct tape_synth_extra){
        .version = 2, .flux = t->synth_flux, .detune = t->synth_detune,
        .attack = t->synth_attack, .release = t->synth_release, .lag = t->synth_lag,
        .resonance = t->synth_resonance, .gap = t->synth_gap, .feedback = t->synth_feedback,
        .flux_env = t->synth_flux_env, .filter_env = t->synth_filter_env,
        .flux_decay = t->synth_flux_decay, .filter_decay = t->synth_filter_decay,
        .core_balance = t->synth_core_balance
    };
}

static int synth_patch_changed(const struct tape_synth_extra *a, const struct tape_synth_extra *b)
{
    return a->flux != b->flux || a->detune != b->detune ||
           a->attack != b->attack || a->release != b->release ||
           a->lag != b->lag || a->resonance != b->resonance ||
           a->gap != b->gap || a->feedback != b->feedback ||
           a->flux_env != b->flux_env || a->filter_env != b->filter_env ||
           a->flux_decay != b->flux_decay || a->filter_decay != b->filter_decay ||
           a->core_balance != b->core_balance;
}

/* A periodic, per-core approximation: stored notes remain random-accessible. */
static const struct tape_synth_wave *synth_magnetic_wave(struct tape *t, uint32_t inc,
        unsigned ratio, unsigned drive, unsigned tone, const struct tape_synth_extra *p,
        unsigned bank, unsigned flux, const struct tape_synth_wave *avoid)
{
    static const uint8_t ratios[5] = { 1, 2, 3, 4, 6 };
    for (unsigned i = 0; i < TAPE_SYNTH_WAVES; ++i) {
        const struct tape_synth_wave *w = &t->synth_wave[bank][i];
        if (w->valid && w->version == 1 && w->increment == inc && w->ratio == ratio &&
            w->drive == drive && w->tone == tone && w->flux == flux &&
            w->lag == p->lag && w->resonance == p->resonance) return w;
    }
    if (&t->synth_wave[bank][t->synth_wave_next[bank]] == avoid)
        t->synth_wave_next[bank] = (uint8_t)((t->synth_wave_next[bank] + 1U) % TAPE_SYNTH_WAVES);
    struct tape_synth_wave *w = &t->synth_wave[bank][t->synth_wave_next[bank]];
    t->synth_wave_next[bank] = (uint8_t)((t->synth_wave_next[bank] + 1U) % TAPE_SYNTH_WAVES);
    w->valid = 0; w->version = 1; w->increment = inc; w->ratio = (uint8_t)ratio;
    w->drive = (uint8_t)drive; w->tone = (uint8_t)tone;
    w->flux = (uint8_t)flux; w->lag = p->lag; w->resonance = p->resonance;
    uint32_t cutoff = 160U + tone * 7340U / 255U;
    uint64_t phase64 = ((uint64_t)cutoff << 48) / ((uint64_t)inc * TAPE_RATE * 256U);
    uint16_t omega = (uint16_t)(phase64 > 32767U ? 32767U : phase64);
    int32_t cosw = synth_sine((uint16_t)(omega + 16384U));
    int32_t alpha = synth_sine(omega) * (320 - (int32_t)p->resonance * 115 / 100) / 640;
    int32_t a0 = 32768 + alpha, b0 = (32768 - cosw) / 2, b1 = 32768 - cosw;
    int32_t a1 = -2 * cosw, a2 = 32768 - alpha;
    /* Approximate the reference's flux^2.5 curve in fixed point. */
    unsigned root = 0;
    while ((root + 1U) * (root + 1U) <= flux * 255U) ++root;
    int32_t depth = (int32_t)((uint64_t)flux * flux * root * 54233U / (255U * 255U * 255U));
    int32_t keyscale = exp2_q16(-(int32_t)((int64_t)(inc > 12739519U ? inc - 12739519U : 0) * 10000 / inc));
    depth = (int32_t)((int64_t)depth * keyscale / 65536);
    for (unsigned core = 0; core < 2; ++core) {
        int32_t x1 = 0, x2 = 0, y1 = 0, y2 = 0, memory = 0;
        for (unsigned i = 0; i < TAPE_SYNTH_WAVE_SIZE * 8U; ++i) {
            unsigned index = i % TAPE_SYNTH_WAVE_SIZE;
            uint16_t carrier = (uint16_t)(index * 256U);
            uint16_t modphase = (uint16_t)(index * 128U * ratios[ratio]);
            int32_t modulation = (int32_t)((int64_t)synth_sine(modphase) * depth / 32768);
            int32_t x = synth_sine((uint16_t)(carrier + (core ? -modulation * 65 / 100 : modulation))) * 36 / 100;
            if (!core) x += synth_sine((uint16_t)(carrier / 2U)) * 144 / 1000 - 3000;
            memory += (x - memory) * (int32_t)(255U - p->lag * 3U / 4U) / 256;
            x += (memory - x) * (int32_t)p->lag / 512;
            x = softclip(x * (256 + (int32_t)drive * 2) / 256);
            int32_t y = (int32_t)(((int64_t)b0 * x + (int64_t)b1 * x1 + (int64_t)b0 * x2 -
                                    (int64_t)a1 * y1 - (int64_t)a2 * y2) / a0);
            y = y > 65535 ? 65535 : y < -65535 ? -65535 : y;
            x2 = x1; x1 = x; y2 = y1; y1 = y;
            if (i >= TAPE_SYNTH_WAVE_SIZE * 7U)
                (core ? w->core_b : w->samples)[index] = (int16_t)sat16(y);
        }
    }
    w->valid = 1;
    return w;
}

static int32_t synth_table_sample(const int16_t *wave, uint32_t inc, uint64_t age_q16)
{
    uint64_t phase = ((age_q16 * inc) >> 16) & 0x1ffffffffULL;
    unsigned index = (unsigned)(phase >> 24), frac = (unsigned)(phase >> 8) & 65535U;
    return wave[index] + (int32_t)(((int64_t)(wave[(index + 1U) % TAPE_SYNTH_WAVE_SIZE] -
                                               wave[index]) * frac) >> 16);
}
struct synth_render_params {
    uint32_t inc, inc_b, attack, release;
    uint32_t flux_decay, filter_decay;
    uint32_t flux_slope, filter_slope;
    uint32_t flux_env_start, filter_env_start;
    int64_t gap;
    int32_t feedback, balance;
    const struct tape_synth_wave *wave, *flux_wave, *filter_wave;
};
static unsigned synth_env_target(unsigned base, int amount)
{
    int value = (int)base + amount * 255 / 127;
    return (unsigned)(value < 0 ? 0 : value > 255 ? 255 : value);
}
static uint32_t synth_decay_frames(uint8_t decay)
{
    return (25U + decay * 3975U / 255U) * TAPE_RATE / 1000U;
}
static struct synth_render_params synth_render_params(struct tape *t, uint32_t inc,
        unsigned ratio, unsigned drive, unsigned tone, const struct tape_synth_extra *p,
        const struct synth_render_params *protect)
{
    int32_t detune = exp2_q16((int32_t)p->detune * 25 * 65536 / (255 * 1200));
    struct synth_render_params r = {
        .inc = inc, .inc_b = (uint32_t)((uint64_t)inc * detune / 65536),
        .attack = synth_attack_ms(p) * TAPE_RATE / 1000U,
        .release = synth_release_ms(p) * TAPE_RATE / 1000U,
        .gap = (int64_t)(5U + p->gap * 235U / 255U) * TAPE_RATE * 65536 / 1000,
        .feedback = p->feedback * 160 / 255,
        .balance = p->version >= 2 ? p->core_balance : 128,
        .wave = synth_magnetic_wave(t, inc, ratio, drive, tone, p, 0, p->flux,
                                    protect ? protect->wave : NULL)
    };
    if (p->version >= 2 && p->flux_env) {
        unsigned target = synth_env_target(p->flux, p->flux_env);
        if (target != p->flux) {
            r.flux_decay = synth_decay_frames(p->flux_decay);
            r.flux_slope = (uint32_t)((UINT64_C(1) << 32) / r.flux_decay);
            r.flux_wave = synth_magnetic_wave(t, inc, ratio, drive, tone, p, 1, target,
                                              protect ? protect->flux_wave : NULL);
        }
    }
    if (p->version >= 2 && p->filter_env) {
        unsigned target = synth_env_target(tone, p->filter_env);
        if (target != tone) {
            r.filter_decay = synth_decay_frames(p->filter_decay);
            r.filter_slope = (uint32_t)((UINT64_C(1) << 32) / r.filter_decay);
            r.filter_wave = synth_magnetic_wave(t, inc, ratio, drive, target, p, 2, p->flux,
                                                protect ? protect->filter_wave : NULL);
        }
    }
    return r;
}
static int32_t synth_core_sample(const struct tape_synth_wave *w,
                                 const struct synth_render_params *p, uint64_t phase)
{
    int32_t a = synth_table_sample(w->samples, p->inc, phase);
    int32_t b = synth_table_sample(w->core_b, p->inc_b, phase);
    if (p->balance == 128) return a + b;
    return a * (255 - p->balance) / 127 + b * p->balance / 128;
}
static int32_t synth_magnetic_dry(int64_t age_q16, int64_t phase_age_q16,
                                  uint32_t duration, const struct synth_render_params *p)
{
    if (age_q16 < 0) return 0;
    uint64_t age = (uint64_t)age_q16 >> 16;
    uint32_t attack = p->attack, release = p->release;
    if (age >= (uint64_t)duration + release * 5U) return 0;
    uint32_t rise_age = age < duration ? (uint32_t)age : duration;
    int32_t exponent = rise_age >= attack * 12U ? 16 * 65536 :
        (int32_t)((uint64_t)rise_age * 94548U / attack);
    int32_t env = 65536 - exp2_q16(-exponent);
    if (age >= duration) {
        exponent = (int32_t)((age - duration) * 94548U / release);
        env = (int32_t)((int64_t)env * exp2_q16(-exponent) / 65536);
    }
    uint64_t phase = (uint64_t)phase_age_q16;
    int32_t base = synth_core_sample(p->wave, p, phase), signal = base;
    uint64_t flux_age = age > p->flux_env_start ? age - p->flux_env_start : 0;
    uint64_t filter_age = age > p->filter_env_start ? age - p->filter_env_start : 0;
    if (p->flux_wave && flux_age < p->flux_decay) {
        uint32_t weight = 65536U - (uint32_t)((flux_age * p->flux_slope) >> 16);
        signal += (int32_t)((int64_t)(synth_core_sample(p->flux_wave, p, phase) - base) * weight / 65536);
    }
    if (p->filter_wave && filter_age < p->filter_decay) {
        uint32_t weight = 65536U - (uint32_t)((filter_age * p->filter_slope) >> 16);
        signal += (int32_t)((int64_t)(synth_core_sample(p->filter_wave, p, phase) - base) * weight / 65536);
    }
    return (int32_t)((int64_t)signal * env / 65536);
}
static int32_t synth_magnetic_sample(const struct synth_render_params *p,
                                     int64_t age_q16, int64_t phase_age_q16,
                                     uint32_t duration)
{
    int64_t gap = p->gap;
    int32_t fb = p->feedback;
    int32_t dry = synth_magnetic_dry(age_q16, phase_age_q16, duration, p);
    if (fb) {
        dry += synth_magnetic_dry(age_q16 - gap, phase_age_q16 - gap, duration, p) * fb / 256;
        dry += (int32_t)((int64_t)synth_magnetic_dry(age_q16 - gap * 2, phase_age_q16 - gap * 2,
                                                     duration, p) * fb * fb / 65536);
    }
    return sat16(dry);
}

/* Synth vibrato at about 6 Hz as a phase offset: peak ±34 frames at depth 255 is about ±50 cents. */
static int64_t shimmer_offset(unsigned lfo_phase, unsigned depth)
{
    int32_t c = sin_q15((uint16_t)(lfo_phase + 16384U));
    return -((int64_t)c * (int64_t)depth * 34 * 65536) / (255 * 32768);
}
static void synth_shimmer_block(int32_t *offset, unsigned phase, unsigned from, unsigned to)
{
    for (unsigned j = 0; j < B; ++j) {
        unsigned ph = phase + j * 1141U / B;
        int64_t a = shimmer_offset(ph, from), b = shimmer_offset(ph, to);
        offset[j] = (int32_t)(a + (b - a) * j / (B - 1));
    }
}

/* One frame of the synth hall: 220 Hz low cut, 50 ms pre-delay, comb damping near 9.5 kHz,
 * feedback tuned for a tail of about 6 s. Returns the centre signal and writes the side signal. */
static int32_t hall_run(struct tape_hall *h, int32_t in, int32_t *wide)
{
    static const int32_t feedback = 31785;
    h->hp_lp += ((in - h->hp_lp) * 1009) / 32768;
    int32_t rin = h->pre[h->pre_p];
    h->pre[h->pre_p] = (int16_t)sat16(in - h->hp_lp);
    h->pre_p = (uint16_t)((h->pre_p + 1U) % TAPE_PREDELAY_FRAMES);
    int32_t csum[4], mono = 0;
    for (unsigned c = 0; c < 4; ++c) {
        int32_t o = h->comb[c][h->comb_p[c]];
        h->comb_lp[c] += ((o - h->comb_lp[c]) * 24300) / 32768;
        h->comb[c][h->comb_p[c]] = (int16_t)sat16(rin + ((h->comb_lp[c] * feedback) / 32768));
        h->comb_p[c] = (uint16_t)((h->comb_p[c] + 1U) % comb_len[c]);
        csum[c] = o;
        mono += o;
    }
    for (unsigned a = 0; a < TAPE_ALLPASSES; ++a) {
        int32_t o = h->allp[a][h->allp_p[a]];
        h->allp[a][h->allp_p[a]] = (int16_t)sat16(mono + (o / 2));
        mono = o - mono;
        h->allp_p[a] = (uint16_t)((h->allp_p[a] + 1U) % hall_allp_len[a]);
    }
    *wide = (csum[0] - csum[1] + csum[2] - csum[3]) >> 2;
    return mono;
}

static unsigned cache_position(int64_t position_q16, uint32_t length)
{
    /* A block's maximum head travel is shorter than the minimum loop. */
    int64_t loop_q16 = (int64_t)length << 16;
    if (position_q16 < 0) position_q16 += loop_q16;
    else if (position_q16 >= loop_q16) position_q16 -= loop_q16;
    return (unsigned)(position_q16 >> 16);
}

static void cache_record_block(struct tape *t, int32_t len, int32_t pos0,
                               const int32_t *tp, const int32_t *out)
{
    for (unsigned i = 0; i < B; ++i) {
        unsigned pos = cache_position(((int64_t)pos0 << 16) + tp[i], (uint32_t)len);
        int16_t left = (int16_t)(out[2 * i] >> 8);
        int16_t right = (int16_t)(out[2 * i + 1] >> 8);
        if (!t->cache_fill_active) {
            t->cache[2 * pos] = left;
            t->cache[2 * pos + 1] = right;
            t->cache_prev_pos = pos;
            t->cache_prev_l = left;
            t->cache_prev_r = right;
            t->cache_fill_active = 1;
            continue;
        }

        unsigned distance = pos >= t->cache_prev_pos
            ? pos - t->cache_prev_pos
            : pos + (unsigned)len - t->cache_prev_pos;
        if (distance > 3U) {
            t->cache_fill_frames = 0;
        } else if (distance) {
            for (unsigned step = 1; step <= distance; ++step) {
                unsigned index = t->cache_prev_pos + step;
                if (index >= (unsigned)len) index -= (unsigned)len;
                t->cache[index * 2] = (int16_t)(t->cache_prev_l +
                    ((int32_t)(left - t->cache_prev_l) * (int32_t)step) / (int32_t)distance);
                t->cache[index * 2 + 1] = (int16_t)(t->cache_prev_r +
                    ((int32_t)(right - t->cache_prev_r) * (int32_t)step) / (int32_t)distance);
            }
        } else {
            t->cache[pos * 2] = left;
            t->cache[pos * 2 + 1] = right;
        }
        t->cache_prev_pos = pos;
        t->cache_prev_l = left;
        t->cache_prev_r = right;
    }

    if (tp[B] > 0) {
        uint32_t advanced = (uint32_t)(tp[B] >> 16);
        t->cache_fill_frames = advanced > (uint32_t)len - t->cache_fill_frames
            ? (uint32_t)len : t->cache_fill_frames + advanced;
        if (t->cache_fill_frames >= (uint32_t)len) {
            t->cache_valid = 1;
            memset(t->delay_buf, 0, sizeof t->delay_buf);
            memset(t->comb, 0, sizeof t->comb);
            memset(t->allp, 0, sizeof t->allp);
            memset(t->comb_lp, 0, sizeof t->comb_lp);
            memset(t->allp_p, 0, sizeof t->allp_p);
            memset(t->comb_p, 0, sizeof t->comb_p);
            memset(&t->hall, 0, sizeof t->hall);
            t->delay_w = 0;
            t->lp_dly = 0;
        }
    }
}

FM1_AUDIO_CODE void tape_render(struct tape *t, int32_t *out)
{
    int32_t tp[B + 1], tdry[B], ldry[B], rs[B], ds[B], sbus[B];
    memset(tdry, 0, sizeof tdry); memset(ldry, 0, sizeof ldry); memset(sbus, 0, sizeof sbus);
    memset(rs, 0, sizeof rs); memset(ds, 0, sizeof ds);

    if (t->clear_req) {
        t->nhits = 0;
        t->synth_record_full = 0;
        memset(t->voice, 0, sizeof t->voice);
        memset(t->synth_voice, 0, sizeof t->synth_voice);
        memset(t->synth_tail, 0, sizeof t->synth_tail);
        t->synth_prev_keys = t->synth_keys;
        t->clear_req = 0;
        tape_cache_invalidate(t);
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
            for (unsigned i = 0; i < n;) {
                if ((int32_t)t->hit[i].pos >= len) t->hit[i] = t->hit[--n];
                else {
                    if (t->hit[i].pad == TAPE_SYNTH_PAD && t->hit[i].duration > (uint32_t)len)
                        t->hit[i].duration = (uint32_t)len;
                    ++i;
                }
            }
            for (unsigned i = 0; i < TAPE_SYNTH_NOTES; ++i) {
                struct tape_synth_voice *v = &t->synth_voice[i];
                if (v->record_pos >= (uint32_t)len) v->recording = 0;
                if (v->record_duration > (uint32_t)len) v->record_duration = (uint32_t)len;
            }
            tape_cache_invalidate(t);
        }
    }
    if (t->slot_req == SLOT_REQ_LOAD) {
        unsigned slot = t->slot_req_index;
        if (slot < TAPE_SAVE_SLOTS && t->slot[slot].valid) {
            const struct tape_slot *saved = &t->slot[slot];
            len = (int32_t)saved->length;
            n = saved->nhits;
            memcpy(t->hit, saved->hit, n * sizeof t->hit[0]);
            for (unsigned i = 0; i < TAPE_PADS; ++i) {
                t->pad[i].level = saved->mix[i].level;
                t->pad[i].reverb = saved->mix[i].reverb;
                t->pad[i].delay = saved->mix[i].delay;
                t->pad[i].pitch = saved->mix[i].pitch;
            }
            t->length = saved->length;
            t->seconds_req = 0;
            t->nhits = (uint16_t)n;
            t->synth_record_full = 0;
            t->pos = 0;
            t->frac = 0;
            t->grain_active = 0;
            t->speed_q16 = 0;
            t->base_speed = 0;
            t->motion = TAPE_STOP;
            t->rec = 0;
            t->trig_head = t->trig_tail = 0;
            memset(t->voice, 0, sizeof t->voice);
            memset(t->synth_voice, 0, sizeof t->synth_voice);
            memset(t->synth_tail, 0, sizeof t->synth_tail);
            t->synth_prev_keys = t->synth_keys;
            tape_cache_invalidate(t);
        }
        t->slot_req = SLOT_REQ_NONE;
    }

    uint32_t synth_keys = t->synth_keys & ((1U << TAPE_SYNTH_NOTES) - 1U);
    for (unsigned key = 0; key < TAPE_SYNTH_NOTES; ++key) {
        uint32_t bit = 1U << key;
        struct tape_synth_voice *v = &t->synth_voice[key];
        if ((synth_keys & bit) && !(t->synth_prev_keys & bit)) {
            if (v->active) {
                /* Let the old note finish releasing instead of cutting it off. */
                struct tape_synth_voice *tail = NULL;
                for (unsigned i = 0; i < TAPE_SYNTH_TAILS && !tail; ++i)
                    if (!t->synth_tail[i].active) tail = &t->synth_tail[i];
                if (!tail) {
                    tail = &t->synth_tail[t->synth_tail_next];
                    t->synth_tail_next = (uint8_t)((t->synth_tail_next + 1U) % TAPE_SYNTH_TAILS);
                }
                *tail = *v;
                tail->recording = 0;
                if (!tail->releasing) { tail->releasing = 1; tail->release_age = tail->age; }
            }
            memset(v, 0, sizeof *v);
            int oct = t->synth_octave;
            if (oct < TAPE_SYNTH_OCT_MIN) oct = TAPE_SYNTH_OCT_MIN;
            if (oct > TAPE_SYNTH_OCT_MAX) oct = TAPE_SYNTH_OCT_MAX;
            v->active = 1; v->note = (uint8_t)(int8_t)((int)key + 12 * oct);
            v->ratio = t->synth_ratio; v->drive = t->synth_drive; v->tone = t->synth_tone;
            v->synth = synth_current_patch(t);
            v->recording = t->rec && !t->grain_enabled && t->speed_q16 > 16384;
            v->record_pos = t->pos;
            if (v->recording) tape_cache_invalidate(t);
        }
        if (v->active && !v->releasing &&
            (!(synth_keys & bit) || (v->recording && (!t->rec || t->grain_enabled || t->speed_q16 <= 16384)))) {
            if (!(synth_keys & bit)) { v->releasing = 1; v->release_age = v->age; }
            if (v->recording) {
                if (n < TAPE_MAX_HITS && v->record_duration) {
                    struct tape_hit *h = &t->hit[n++];
                    *h = (struct tape_hit){ .pos = v->record_pos, .pad = TAPE_SYNTH_PAD, .vel = 100,
                        .fresh = 1, .note = v->note, .ratio = v->ratio, .drive = v->drive,
                        .tone = v->tone, .duration = v->record_duration, .synth = v->synth };
                } else if (n >= TAPE_MAX_HITS) t->synth_record_full = 1;
                v->recording = 0;
                tape_cache_invalidate(t);
            }
        }
    }
    t->synth_prev_keys = synth_keys;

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
            *h = (struct tape_hit){ .pos = t->pos, .pad = (uint8_t)pad, .vel = (uint8_t)vel, .fresh = 1 };
            tape_cache_invalidate(t);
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
    t->lfo_shimmer = (uint16_t)(t->lfo_shimmer + 1141);       /* about 6 Hz */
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
    int grain = t->grain_enabled != 0;
    int grain_frozen = t->grain_frozen != 0;
    int32_t pos0 = (int32_t)t->pos;
    int grain_wrapped = 0;
    if (grain && !t->grain_active) {
        t->grain_start_q16 = (int64_t)t->pos << 16;
        t->grain_phase_q16 = t->frac;
    }
    t->grain_active = (uint8_t)grain;
    int64_t grain_start = t->grain_start_q16;
    int64_t grain_width = (int64_t)t->grain_ms * TAPE_RATE * 65536 / 1000;
    int64_t loop_q16 = (int64_t)len << 16;
    uint32_t seek_ticks = t->grain_seek_ticks;
    uint32_t seek_delta = seek_ticks - t->grain_seek_seen;
    t->grain_seek_seen = seek_ticks;
    if (grain) {
        int64_t detents = seek_delta <= 0x7fffffffU ? (int64_t)seek_delta : (int64_t)seek_delta - 4294967296LL;
        grain_start += detents * (TAPE_RATE / 10) * 65536;
        grain_start %= loop_q16;
        if (grain_start < 0) grain_start += loop_q16;
        t->grain_phase_q16 %= grain_width;
        pos0 = (int32_t)(grain_start >> 16);
        tp[0] = (int32_t)((grain_start & 0xffff) + t->grain_phase_q16);
    } else tp[0] = t->frac;
    int32_t tpmin = tp[0], tpmax = tp[0];
    for (unsigned i = 0; i < B; ++i) {
        int32_t step = prev + (int32_t)(((int64_t)(cur - prev) * (int32_t)(i + 1)) / B);
        if (grain) {
            t->grain_phase_q16 += step;
            while (t->grain_phase_q16 >= grain_width) { t->grain_phase_q16 -= grain_width; grain_wrapped = 1; }
            while (t->grain_phase_q16 < 0) { t->grain_phase_q16 += grain_width; grain_wrapped = 1; }
            if (moving && !grain_frozen) grain_start += 1311; /* 20 ms of tape per second. */
            tp[i + 1] = (int32_t)(grain_start - ((int64_t)pos0 << 16) + t->grain_phase_q16);
        } else tp[i + 1] = tp[i] + step;
        if (tp[i + 1] < tpmin) tpmin = tp[i + 1];
        if (tp[i + 1] > tpmax) tpmax = tp[i + 1];
    }
    if (grain) {
        t->grain_start_q16 = grain_start % loop_q16;
        t->grain_window_start = (uint32_t)(t->grain_start_q16 >> 16);
    }
    int32_t head_lo = pos0 + (tpmin >> 16) - 1, head_hi = pos0 + (tpmax >> 16) + 1;
    /* Speed can reverse once within a block, crossing the grain seam twice. */
    int32_t segment_lo[3] = { tp[0], 0, 0 }, segment_hi[3] = { tp[0], 0, 0 };
    unsigned segments = 1;
    if (grain_wrapped) {
        for (unsigned j = 1; j <= B; ++j) {
            int64_t jump = (int64_t)tp[j] - tp[j - 1];
            if (jump > (TAPE_MAX_SPEED + 1) * 65536 ||
                jump < -(TAPE_MAX_SPEED + 1) * 65536) {
                ++segments;
                segment_lo[segments - 1] = segment_hi[segments - 1] = tp[j];
            } else {
                if (tp[j] < segment_lo[segments - 1]) segment_lo[segments - 1] = tp[j];
                if (tp[j] > segment_hi[segments - 1]) segment_hi[segments - 1] = tp[j];
            }
        }
    } else {
        segment_lo[0] = tpmin;
        segment_hi[0] = tpmax;
    }

    /* Scrub: erase this pad's hits at the head, and any sounding under it. */
    if (t->scrub_pad) {
        unsigned pad = t->scrub_pad - 1U;
        for (unsigned i = 0; i < n;) {
            int hit_erased = 0;
            if (t->hit[i].pad == pad) {
                int32_t span = (int32_t)hit_span(&t->pad[pad]);
                for (unsigned j = 0; j < segments && !hit_erased; ++j)
                    for (int k = -1; k <= 1; ++k) {
                        int32_t hp = (int32_t)t->hit[i].pos + k * len;
                        if (hp <= pos0 + (segment_hi[j] >> 16) + 1 &&
                            hp + span >= pos0 + (segment_lo[j] >> 16) - 1) {
                            hit_erased = 1;
                            break;
                        }
                    }
            }
            if (hit_erased) {
                t->hit[i] = t->hit[--n];
                tape_cache_invalidate(t);
            } else ++i;
        }
    }

    /* Dubbed hits at the playhead. */
    unsigned active = 0;
    unsigned shim_depth = t->synth_shimmer;
    int32_t shimmer[B];
    int shimmer_ready = 0;
    int use_cache = t->cache && t->cache_valid && t->cache_frames >= (uint32_t)len;
    for (unsigned i = 0; !use_cache && i < n && active < TAPE_MAX_ACTIVE; ++i) {
        const struct tape_hit *h = &t->hit[i];
        if (h->pad == TAPE_SYNTH_PAD) {
            if (h->fresh) continue;
            uint32_t tail = synth_release_frames(&h->synth);
            if (h->synth.version) tail += (5U + h->synth.gap * 235U / 255U) * TAPE_RATE / 500U;
            int32_t span = (int32_t)(h->duration + tail);
            for (int k = -3; k <= 1 && active < TAPE_MAX_ACTIVE; ++k) {
                int32_t hp = (int32_t)h->pos + k * len;
                int intersects = 0;
                for (unsigned j = 0; j < segments; ++j)
                    if (hp <= pos0 + (segment_hi[j] >> 16) + 1 &&
                        hp + span >= pos0 + (segment_lo[j] >> 16) - 1) intersects = 1;
                if (!intersects) continue;
                uint32_t inc = synth_increment(h->note);
                if (h->synth.version) {
                    struct synth_render_params params = synth_render_params(t, inc, h->ratio, h->drive, h->tone, &h->synth, NULL);
                    if (!shimmer_ready) {
                        synth_shimmer_block(shimmer, (unsigned)t->lfo_shimmer, t->synth_prev_shimmer, shim_depth);
                        shimmer_ready = 1;
                    }
                    for (unsigned j = 0; j < B; ++j) {
                        int64_t age = ((int64_t)pos0 - hp) * 65536 + tp[j];
                        int32_t s = synth_magnetic_sample(&params, age, age + shimmer[j], h->duration);
                        tdry[j] += s;
                        sbus[j] += s;
                    }
                } else {
                    const int16_t *wave = synth_wave(t, inc, h->ratio, h->drive, h->tone);
                    for (unsigned j = 0; j < B; ++j)
                        tdry[j] += synth_sample(wave, inc,
                            ((int64_t)pos0 - hp) * 65536 + tp[j], h->duration);
                }
                ++active;
            }
            continue;
        }
        const struct tape_pad *p = &t->pad[h->pad];
        if (h->fresh || !p->src.frames) continue;
        int32_t span = (int32_t)hit_span(p);
        int gain = ((int)p->level * (h->vel * 2)) >> 8;
        for (int k = -1; k <= 1 && active < TAPE_MAX_ACTIVE; ++k) {
            int32_t hp = (int32_t)h->pos + k * len;
            if (hp > head_hi || hp + span < head_lo) continue;
            int intersects = 0;
            for (unsigned j = 0; j < segments; ++j)
                if (hp <= pos0 + (segment_hi[j] >> 16) + 1 &&
                    hp + span >= pos0 + (segment_lo[j] >> 16) - 1) intersects = 1;
            if (!intersects) continue;
            int64_t ratio = pad_ratio(p);
            mix_source(t, p, (int64_t)(pos0 - hp) * ratio, tp, gain, tdry, rs, ds);
            ++active;
        }
    }

    uint32_t capstan_speed[B];
    unsigned held = 0;
    for (uint32_t keys = synth_keys; keys; keys &= keys - 1U) ++held;
    const uint64_t unity = UINT64_C(1) << 32;
    int capstan_enabled = t->synth_capstan_drag;
    uint64_t capstan_target = !capstan_enabled || held < 3 ? unity :
                              held >= 8 ? 0 : unity * (8U - held) / 6U;
    uint64_t speed = t->synth_capstan_speed_q32;
    /* A full-speed change takes two seconds, independent of the audio block size. */
    const uint64_t step = unity / (2U * TAPE_RATE);
    if (!capstan_enabled || held < 3) speed = unity;
    for (unsigned j = 0; j < B; ++j) {
        if (speed < capstan_target)
            speed += capstan_target - speed < step ? capstan_target - speed : step;
        else if (speed > capstan_target)
            speed -= speed - capstan_target < step ? speed - capstan_target : step;
        capstan_speed[j] = (uint32_t)(speed >> 16);
    }
    t->synth_capstan_speed_q32 = speed;

    int synth_sounding = 0;
    struct tape_synth_extra live_patch = synth_current_patch(t);
    int flux_edited = live_patch.flux_env != t->synth_live_patch.flux_env ||
                      live_patch.flux_decay != t->synth_live_patch.flux_decay;
    int filter_edited = live_patch.filter_env != t->synth_live_patch.filter_env ||
                        live_patch.filter_decay != t->synth_live_patch.filter_decay;
    unsigned live_ratio = t->synth_ratio, live_drive = t->synth_drive, live_tone = t->synth_tone;
    int patch_changed = synth_patch_changed(&live_patch, &t->synth_live_patch) ||
                        live_ratio != t->synth_live_ratio || live_drive != t->synth_live_drive ||
                        live_tone != t->synth_live_tone;
    /* An edit crossfades from the previous patch over several blocks to avoid clicks. */
    const unsigned fade_blocks = 8;
    int drop_oldest = 0;
    if (patch_changed) {
        /* Edits during a fade stack: up to two earlier patches stay in the mix. */
        if (t->synth_fade_count == 2) {
            t->synth_fade[0] = t->synth_fade[1];
            t->synth_fade_count = 1;
            drop_oldest = 1;
        }
        struct tape_synth_fade *f = &t->synth_fade[t->synth_fade_count++];
        f->patch = t->synth_live_patch;
        f->ratio = t->synth_live_ratio; f->drive = t->synth_live_drive; f->tone = t->synth_live_tone;
        f->left = t->synth_live_left;
        t->synth_live_left = (uint8_t)fade_blocks;
    }
    unsigned fade_count = t->synth_fade_count;
    for (unsigned key = 0; key < TAPE_SYNTH_NOTES + TAPE_SYNTH_TAILS; ++key) {
        struct tape_synth_voice *v = key < TAPE_SYNTH_NOTES ? &t->synth_voice[key] :
                                     &t->synth_tail[key - TAPE_SYNTH_NOTES];
        if (!v->active) continue;
        synth_sounding = 1;
        if (drop_oldest) {
            v->prev_flux_env_start[0] = v->prev_flux_env_start[1];
            v->prev_filter_env_start[0] = v->prev_filter_env_start[1];
        }
        if (patch_changed) {
            v->prev_flux_env_start[fade_count - 1] = v->flux_env_start;
            v->prev_filter_env_start[fade_count - 1] = v->filter_env_start;
        }
        if (flux_edited) v->flux_env_start = v->age;
        if (filter_edited) v->filter_env_start = v->age;
        if (!v->age) {
            for (unsigned k = 0; k < 2; ++k) {
                v->prev_flux_env_start[k] = v->flux_env_start;
                v->prev_filter_env_start[k] = v->filter_env_start;
            }
        }
        uint32_t inc = synth_increment(v->note);
        struct synth_render_params params = synth_render_params(t, inc, live_ratio, live_drive, live_tone, &live_patch, NULL);
        params.flux_env_start = v->flux_env_start;
        params.filter_env_start = v->filter_env_start;
        struct synth_render_params old_params[2];
        unsigned crossfade = v->age ? fade_count : 0;
        for (unsigned k = 0; k < crossfade; ++k) {
            const struct tape_synth_fade *f = &t->synth_fade[k];
            old_params[k] = synth_render_params(t, inc, f->ratio, f->drive, f->tone, &f->patch,
                                                k ? &old_params[k - 1] : &params);
            old_params[k].flux_env_start = v->prev_flux_env_start[k];
            old_params[k].filter_env_start = v->prev_filter_env_start[k];
        }
        if (!shimmer_ready) {
            synth_shimmer_block(shimmer, (unsigned)t->lfo_shimmer, t->synth_prev_shimmer, shim_depth);
            shimmer_ready = 1;
        }
        for (unsigned j = 0; j < B; ++j) {
            int64_t age = ((int64_t)v->age + j) << 16;
            int64_t phase = (int64_t)v->phase_age_q16 + shimmer[j];
            uint32_t duration = v->releasing ? v->release_age : UINT32_MAX - TAPE_RATE;
            int32_t sample = synth_magnetic_sample(&params, age, phase, duration);
            if (crossfade) {
                /* Fold oldest to newest; each source fades in over fade_blocks. */
                int32_t mixed = synth_magnetic_sample(&old_params[0], age, phase, duration);
                for (unsigned k = 1; k <= crossfade; ++k) {
                    int32_t next = k == crossfade ? sample :
                        synth_magnetic_sample(&old_params[k], age, phase, duration);
                    unsigned left = k == crossfade ? t->synth_live_left : t->synth_fade[k].left;
                    int32_t weight = (int32_t)(((fade_blocks - left) * B + j) * 65536U / (fade_blocks * B));
                    mixed += (int32_t)((int64_t)(next - mixed) * weight / 65536);
                }
                sample = mixed;
            }
            ldry[j] += sample;
            v->phase_age_q16 += capstan_speed[j];
        }
        v->age += B;
        if (v->recording) {
            uint32_t advance = tp[B] > tp[0] ? (uint32_t)((tp[B] - tp[0]) >> 16) : 0;
            v->record_duration = advance > (uint32_t)len - v->record_duration ?
                                 (uint32_t)len : v->record_duration + advance;
        }
        for (unsigned j = 0; j < B; ++j)
            ldry[j] = (int32_t)((int64_t)ldry[j] * capstan_speed[j] / 65536);
        if (v->releasing && v->age >= v->release_age + synth_release_frames(&live_patch) +
            (5U + live_patch.gap * 235U / 255U) * TAPE_RATE / 500U) v->active = 0;
    }
    for (unsigned k = 1; k < fade_count; ++k)
        if (t->synth_fade[k].left) --t->synth_fade[k].left;
    if (t->synth_live_left) --t->synth_live_left;
    /* Retire the oldest patch once its successor has fully faded in. */
    while (fade_count && (fade_count > 1 ? t->synth_fade[1].left : t->synth_live_left) == 0) {
        t->synth_fade[0] = t->synth_fade[1];
        t->synth_fade_count = (uint8_t)--fade_count;
        for (unsigned key = 0; key < TAPE_SYNTH_NOTES + TAPE_SYNTH_TAILS; ++key) {
            struct tape_synth_voice *v = key < TAPE_SYNTH_NOTES ? &t->synth_voice[key] :
                                         &t->synth_tail[key - TAPE_SYNTH_NOTES];
            v->prev_flux_env_start[0] = v->prev_flux_env_start[1];
            v->prev_filter_env_start[0] = v->prev_filter_env_start[1];
        }
    }
    t->synth_live_patch = live_patch;
    t->synth_live_ratio = (uint8_t)live_ratio;
    t->synth_live_drive = (uint8_t)live_drive;
    t->synth_live_tone = (uint8_t)live_tone;
    t->synth_prev_shimmer = (uint8_t)shim_depth;

    /* ldry holds only live synth voices here; they feed the synth reverb. */
    for (unsigned j = 0; j < B; ++j) sbus[j] += ldry[j];

    /* Live voices play at real time, outside tape speed and tape effects. */
    for (unsigned v = 0; v < TAPE_LIVE_VOICES; ++v) {
        struct tape_voice *voice = &t->voice[v];
        if (!voice->active) continue;
        const struct tape_pad *p = &t->pad[voice->pad];
        int gain = ((int)p->level * (voice->vel * 2)) >> 8;
        mix_source(t, p, voice->pos_q16, NULL, gain, ldry, rs, ds);
        int64_t ratio = pad_ratio(p);
        voice->pos_q16 += ratio * B;
        if (voice->pos_q16 >= ((int64_t)p->src.frames << 16)) voice->active = 0;
    }

    /* Tape chain, delay, reverb, soft clip. */
    int32_t spd = cur < 0 ? -cur : cur, unit = spd > 65536 ? 65536 : spd;
    int32_t head_a = (18800 * (unit >> 4)) >> 12;
    if (head_a < 1500) head_a = 1500;
    int transport_fx_muted = cur != 0 && (cur < 58982 || cur > 72090);
    int32_t hiss = transport_fx_muted || use_cache ? 0 : ((int32_t)t->hiss * unit) >> 16;
    int32_t wind = spd > 85000 ? ((spd - 65536) > 4 * 65536 ? 4 * 65536 : (spd - 65536)) : 0;
    if (spd > 65536) head_a = head_a * 2 / 3;
    int32_t fb = t->delay_feedback + (freak >> 1);
    if (fb > 235) fb = 235;
    int32_t tap_target = (int32_t)t->delay_ms * 11290;
    if (tap_target > (TAPE_DELAY_FRAMES - 4) * 256) tap_target = (TAPE_DELAY_FRAMES - 4) * 256;
    int32_t comb_fb = 22938 + (int32_t)t->reverb_size * 36;
    if (!use_cache && t->cache_muted && !transport_fx_muted) {
        memset(t->delay_buf, 0, sizeof t->delay_buf);
        memset(t->comb, 0, sizeof t->comb);
        memset(t->allp, 0, sizeof t->allp);
        memset(t->comb_lp, 0, sizeof t->comb_lp);
        memset(t->allp_p, 0, sizeof t->allp_p);
        memset(t->comb_p, 0, sizeof t->comb_p);
        memset(&t->hall, 0, sizeof t->hall);
        t->delay_w = 0;
        t->lp_dly = 0;
    }
    t->cache_muted = (uint8_t)transport_fx_muted;
    int normal_transport = (t->motion == TAPE_PLAY && !t->key_active) ||
                           (t->key_active && t->key_speed_q16 == 65536);
    int capture_cache = !use_cache && t->cache && t->cache_frames >= (uint32_t)len &&
                        normal_transport && !grain && !synth_sounding && !t->hall_active && !t->bend && !t->freak &&
                        cur > 58982 && cur < 72090 && prev > 58982 && prev < 72090;
    if (!use_cache && !capture_cache) {
        t->cache_fill_frames = 0;
        t->cache_fill_active = 0;
    }
    int hall_peak = 0;
    int32_t reverb_from = t->synth_prev_reverb, reverb_to = t->synth_reverb;
    for (unsigned i = 0; i < B; ++i) {
        int32_t cached_left = 0, cached_right = 0;
        int32_t dry_left, dry_right;
        if (use_cache) {
            int64_t position = ((int64_t)pos0 << 16) + tp[i];
            unsigned index = cache_position(position, (uint32_t)len);
            unsigned next = index + 1U == (unsigned)len ? 0 : index + 1U;
            unsigned fraction = (unsigned)position & 0xffffU;
            cached_left = t->cache[index * 2] +
                (int32_t)(((int64_t)(t->cache[next * 2] - t->cache[index * 2]) * fraction) >> 16);
            cached_right = t->cache[index * 2 + 1] +
                (int32_t)(((int64_t)(t->cache[next * 2 + 1] - t->cache[index * 2 + 1]) * fraction) >> 16);
            if (wind) {
                t->lp_wind += (((rnd_s(t) >> 3) * (wind >> 8) >> 11) - t->lp_wind) / 16;
                cached_left += t->lp_wind;
                cached_right += t->lp_wind;
            }
            dry_left = cached_left + ldry[i];
            dry_right = cached_right + ldry[i];
        } else {
            int32_t x = tdry[i] + ((rnd_s(t) >> 6) * hiss >> 8);
            if (wind) {
                t->lp_wind += (((rnd_s(t) >> 3) * (wind >> 8) >> 11) - t->lp_wind) / 16;
                x += t->lp_wind;
            }
            t->lp_tape += ((x - t->lp_tape) * head_a) / 32768;
            dry_left = dry_right = t->lp_tape + ldry[i];
        }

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
        int32_t hall_wide;
        int32_t reverb = reverb_from * (B - 1 - (int32_t)i) + reverb_to * (int32_t)i;
        int32_t hall_input = (int32_t)((((int64_t)sbus[i] * reverb) / (B - 1)) >> 14);
        int32_t hall_mid = hall_run(&t->hall, hall_input, &hall_wide);
        hall_peak |= hall_mid | hall_wide;
        int32_t mix_left = dry_left + hall_mid + hall_wide + (transport_fx_muted ? 0 : dly + mono + wide);
        int32_t mix_right = dry_right + hall_mid - hall_wide + (transport_fx_muted ? 0 : dly + mono - wide);
        if (use_cache && !ldry[i] && !wind && !hall_mid && !hall_wide &&
            (transport_fx_muted || (!dly && !mono && !wide))) {
            out[2 * i] = cached_left * 256;
            out[2 * i + 1] = cached_right * 256;
        } else {
            out[2 * i] = sat16(softclip(mix_left)) * 256;
            out[2 * i + 1] = sat16(softclip(mix_right)) * 256;
        }
    }
    t->hall_active = hall_peak != 0;
    t->synth_prev_reverb = (uint8_t)reverb_to;
    if (capture_cache) cache_record_block(t, len, pos0, tp, out);

    /* Advance the head; a loop wrap re-arms freshly dubbed hits. */
    int32_t total = tp[B];
    int32_t np = pos0 + (total >> 16);
    int wrapped = 0;
    while (np >= len) { np -= len; wrapped = 1; }
    while (np < 0) { np += len; wrapped = 1; }
    if (!grain && wrapped) ++t->loop_wraps;
    if ((!grain && wrapped) || grain_wrapped)
        for (unsigned i = 0; i < n; ++i)
            t->hit[i].fresh = 0;
    t->nhits = (uint16_t)n;
    t->pos = (uint32_t)np;
    t->frac = (uint16_t)(total & 0xffff);
    t->speed_q16 = cur;
    if (t->slot_req == SLOT_REQ_SAVE) {
        unsigned slot = t->slot_req_index;
        if (slot < TAPE_SAVE_SLOTS) {
            struct tape_slot *saved = &t->slot[slot];
            saved->valid = 0;
            for (unsigned i = 0; i < n; ++i) {
                saved->hit[i] = t->hit[i];
                saved->hit[i].fresh = 0;
            }
            for (unsigned i = 0; i < TAPE_PADS; ++i)
                saved->mix[i] = (struct tape_pad_mix){ t->pad[i].level, t->pad[i].reverb, t->pad[i].delay, t->pad[i].pitch };
            saved->length = t->length;
            saved->nhits = (uint16_t)n;
            saved->valid = 1;
            ++t->slot_generation;
        }
        t->slot_req = SLOT_REQ_NONE;
    }
    ++t->blocks;
}
