/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Host tests and demo renderer. Build: powershell test\run.ps1 */
#define TAPE_HOST 1
#include "../tape/tape.h"
#include "../tape/tape_ui.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define B FM1_BLOCK_FRAMES
static int failures, checks;
#define CHECK(cond, ...) do { ++checks; if (!(cond)) { ++failures; printf("FAIL line %d: ", __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

static struct tape tp;
static int16_t kick[16000], hat[3000], bleep[8000];
static int16_t decay_sample[16000];
static int16_t tape_cache[TAPE_MAX_SECONDS * TAPE_RATE * 2];
static FILE *wav;
static uint32_t wav_frames;

static void make_samples(void)
{
    double ph = 0;
    for (int i = 0; i < 16000; ++i) {
        double t = i / 32000.0, f = 40 + 90 * exp(-t * 18);
        ph += 2 * M_PI * f / 32000.0;
        kick[i] = (int16_t)(26000 * exp(-t * 7) * sin(ph));
    }
    srand(1);
    for (int i = 0; i < 3000; ++i)
        hat[i] = (int16_t)((rand() % 20000 - 10000) * exp(-i / 500.0));
    for (int i = 0; i < 8000; ++i)
        bleep[i] = (int16_t)(18000 * exp(-i / 2500.0) * sin(2 * M_PI * 880 * i / 32000.0));
}
static void bind_pad(unsigned pad, int16_t *data, unsigned frames)
{
    struct tape_pad_source s = { tape_pcm_read, data, frames, 32000 };
    tape_pad_set_source(&tp, pad, &s);
}

/* Render seconds of audio; returns left-channel RMS (16-bit scale), tracks peak and speed range. */
static double peak_abs;
static int32_t speed_min, speed_max;
static double run(double seconds)
{
    int blocks = (int)(seconds * TAPE_RATE / B);
    double sum = 0;
    int32_t out[B * 2];
    speed_min = 0x7fffffff; speed_max = -0x7fffffff;
    for (int b = 0; b < blocks; ++b) {
        tape_render(&tp, out);
        for (int i = 0; i < B; ++i) {
            double l = out[2 * i] / 256.0;
            sum += l * l;
            if (fabs(l) > peak_abs) peak_abs = fabs(l);
            CHECK(out[2 * i] >= -8388608 && out[2 * i] <= 8388607, "Q23 overflow");
            if (wav) {
                int16_t s[2] = { (int16_t)(out[2 * i] >> 8), (int16_t)(out[2 * i + 1] >> 8) };
                fwrite(s, 2, 2, wav);
                ++wav_frames;
            }
        }
        if (tp.speed_q16 < speed_min) speed_min = tp.speed_q16;
        if (tp.speed_q16 > speed_max) speed_max = tp.speed_q16;
    }
    return sqrt(sum / (blocks * B));
}
static void fresh(unsigned seconds)
{
    tape_init(&tp);
    tape_cache_bind(&tp, tape_cache, TAPE_MAX_SECONDS * TAPE_RATE);
    bind_pad(0, kick, 16000); bind_pad(1, hat, 3000); bind_pad(2, bleep, 8000);
    tp.wow = tp.flutter = tp.wobble = tp.hiss = 0;
    tp.synth_reverb = tp.synth_shimmer = 0;         /* existing tests assume the dry synth */
    tape_set_seconds(&tp, seconds);
    run(0.01);
}
static double pos_seconds(void) { return tp.pos / (double)TAPE_RATE; }

/* Render until the playhead reaches `target` seconds, waiting for a wrap if it is already past. */
static double run_to(double target)
{
    uint32_t goal = (uint32_t)(target * TAPE_RATE);
    int32_t out[B * 2];
    double sum = 0;
    unsigned n = 0;
    int guard = 0;
    while (tp.pos > goal && guard++ < 100000) { tape_render(&tp, out); sum += (out[0] / 256.0) * (out[0] / 256.0); ++n; }
    while (tp.pos < goal && guard++ < 100000) {
        tape_render(&tp, out);
        for (int i = 0; i < B; ++i) { double l = out[2 * i] / 256.0; sum += l * l; }
        n += B;
    }
    return n ? sqrt(sum / n) : 0;
}

static void test_dub_and_loop(void)
{
    fresh(5);
    tp.decay = 223;
    tp.rec = 1;
    tape_set_motion(&tp, TAPE_PLAY);
    run(1.5);
    CHECK(tp.length == 5 * TAPE_RATE, "length %u", tp.length);
    double hit_at = pos_seconds();
    tape_trigger(&tp, 0, 127);
    double live = run(0.4);
    CHECK(live > 500, "live pad is audible, rms %.1f", live);
    CHECK(tp.nhits == 1, "one hit dubbed, got %u", tp.nhits);
    CHECK(fabs(tp.hit[0].pos / (double)TAPE_RATE - hit_at) < 0.05, "hit stored at playhead");
    run(0.1);
    run(1.5);                                      /* let echo and reverb die away */
    double quiet = run_to(4.8);
    CHECK(quiet < live * 0.02, "no double trigger in the first pass, rms %.1f", quiet);
    run_to(hit_at - 0.3);                          /* wrap around */
    double replay = run_to(hit_at + 0.5);
    CHECK(replay > 500, "dub replays on the next loop, rms %.1f", replay);
    CHECK(tp.nhits == 1, "still one hit");
    run_to(4.8);
    run_to(hit_at - 0.3);
    double replay_again = run_to(hit_at + 0.5);
    CHECK(fabs(replay_again - replay) < replay * 0.1,
          "dub level remains stable across loops (%.1f then %.1f)", replay, replay_again);
    CHECK(tp.cache_valid, "normal playback fills the processed tape cache");
    unsigned cache_hit = (unsigned)(tp.hit[0].pos);
    int cache_peak = 0;
    for (unsigned i = 0; i < 16000 && cache_hit + i < tp.length; ++i) {
        int sample = tape_cache[2 * (cache_hit + i)];
        if (sample < 0) sample = -sample;
        if (sample > cache_peak) cache_peak = sample;
    }
    CHECK(cache_peak > 500, "processed cache contains the dubbed hit, peak %d", cache_peak);
    CHECK(abs((int)tape_progress_permille(&tp) - (int)(1000 * (hit_at + 0.5) / 5)) < 15, "progress %u",
          tape_progress_permille(&tp));
    uint16_t pm[4]; uint8_t pd[4];
    CHECK(tape_markers(&tp, pm, pd, 4) == 1 && abs((int)pm[0] - (int)(1000 * hit_at / 5)) < 15 && pd[0] == 0,
          "marker at %u", pm[0]);
}

static void test_per_hit_decay(void)
{
    fresh(5);
    for (unsigned i = 0; i < sizeof decay_sample / sizeof decay_sample[0]; ++i)
        decay_sample[i] = 10000;
    bind_pad(0, decay_sample, sizeof decay_sample / sizeof decay_sample[0]);
    tp.pad[0].level = 255;
    tp.pad[0].reverb = tp.pad[0].delay = 0;
    tp.decay = 0;
    tape_trigger(&tp, 0, 127);

    int32_t out[B * 2];
    double early = 0, late = 0;
    for (unsigned block = 0; block < 200; ++block) {
        tape_render(&tp, out);
        double sum = 0;
        for (unsigned i = 0; i < B; ++i) {
            double sample = out[2 * i] / 256.0;
            sum += sample * sample;
        }
        double rms = sqrt(sum / B);
        if (block == 0) early = rms;
        if (!tp.voice[0].active) {
            late = rms;
            break;
        }
    }
    CHECK(early > late * 4, "E4 decays within a hit (early %.1f, late %.1f)", early, late);
}

static void test_pad_edge_fades(void)
{
    fresh(5);
    for (unsigned i = 0; i < sizeof decay_sample / sizeof decay_sample[0]; ++i)
        decay_sample[i] = 10000;
    struct tape_pad_source source = { tape_pcm_read, decay_sample, B, TAPE_RATE };
    tape_pad_set_source(&tp, 0, &source);
    tp.pad[0].level = 255;
    tp.pad[0].reverb = tp.pad[0].delay = 0;
    tape_trigger(&tp, 0, 127);

    int32_t out[B * 2];
    tape_render(&tp, out);
    CHECK(out[0] == 0, "pad edge fade starts at zero");
    CHECK(out[2 * (B / 2)] > out[2 * 20], "pad edge fade ramps smoothly into the hit");
    CHECK(abs(out[2 * (B - 1)]) < abs(out[2 * (B / 2)]),
          "pad edge fade reduces the tail smoothly");
}

static void test_transport_cache(void)
{
    fresh(5);
    for (unsigned i = 0; i < tp.length; ++i) {
        tape_cache[2 * i] = (int16_t)((int)(i % 2001U) - 1000);
        tape_cache[2 * i + 1] = (int16_t)(1000 - (int)(i % 2001U));
    }
    tp.cache_valid = 1;
    tp.pos = 1000;
    tp.speed_q16 = tp.base_speed = -65536;
    tape_key_speed(&tp, 1, -65536);
    tape_set_motion(&tp, TAPE_REW);

    int32_t out[B * 2];
    tape_render(&tp, out);
    CHECK(out[0] == (int32_t)tape_cache[2000] * 256, "reverse reads cached left channel");
    CHECK(out[1] == (int32_t)tape_cache[2001] * 256, "reverse reads cached right channel");
    CHECK(out[2] == (int32_t)tape_cache[1998] * 256, "reverse advances through cached audio");
    CHECK(tp.pos == 872, "reverse moves cache playhead, got %u", tp.pos);

    tp.pos = 0;
    tp.frac = 0;
    tape_render(&tp, out);
    CHECK(out[0] == (int32_t)tape_cache[0] * 256, "cache reads at the loop start");
    CHECK(out[2] == (int32_t)tape_cache[2 * (tp.length - 1)] * 256,
          "reverse cache read wraps across the loop boundary");

    tape_pad_set_mix(&tp, 0, 200, 40, 40);
    CHECK(!tp.cache_valid, "pad mix edits invalidate processed audio cache");
}

static void test_cache_control_invalidation(void)
{
    fresh(5);
    struct tape_ui ui;
    struct tape_controls controls = {0};
    tape_ui_init(&ui, &tp);
    ui.page = PAGE_PADFX;
    tp.cache_valid = 1;
    controls.encoders[1] = 1;
    tape_ui_update(&ui, &controls, 0);
    CHECK(!tp.cache_valid, "pad FX edits invalidate processed audio cache");

    controls.encoders[1] = 0;
    controls.encoders[3] = 1;
    ui.page = PAGE_TAPEFX;
    tp.cache_valid = 1;
    tape_ui_update(&ui, &controls, 1);
    CHECK(!tp.cache_valid, "hiss edits invalidate processed audio cache");
}

static void test_scrub(void)
{
    fresh(5);
    tp.rec = 1;
    tape_set_motion(&tp, TAPE_PLAY);
    run(1.5);
    double hit_at = pos_seconds();
    tape_trigger(&tp, 0, 127);
    run(0.1);
    tape_trigger(&tp, 1, 127);
    run(0.05);
    CHECK(tp.nhits == 2, "two hits, got %u", tp.nhits);
    tp.rec = 0;
    run_to(hit_at - 0.3);
    tape_scrub(&tp, 0);                            /* pad 0 only */
    run_to(hit_at + 0.7);
    tape_scrub(&tp, -1);
    CHECK(tp.nhits == 1 && tp.hit[0].pad == 1, "kick scrubbed, hat kept (%u hits)", tp.nhits);

    /* A tape holding only the kick goes silent once it is scrubbed. */
    fresh(5);
    tp.pad[0].reverb = tp.pad[0].delay = 0;
    tp.rec = 1;
    tape_set_motion(&tp, TAPE_PLAY);
    run(1.5);
    hit_at = pos_seconds();
    tape_trigger(&tp, 0, 127);
    run(0.2);
    tp.rec = 0;
    run_to(hit_at - 0.3);
    double replay = run_to(hit_at + 0.5);
    CHECK(replay > 500, "kick replays before scrub, rms %.1f", replay);
    run_to(hit_at - 0.3);
    tape_scrub(&tp, 0);
    run_to(hit_at + 0.3);
    tape_scrub(&tp, -1);
    CHECK(tp.nhits == 0, "scrub erased the hit");
    run(2.0);
    double g1 = run_to(hit_at - 0.3), g2 = run_to(hit_at + 1.0); double gone = g1 + g2;
    CHECK(gone < 5, "scrubbed tape is silent, rms %.1f", gone);
    tape_trigger(&tp, 0, 100);
    tape_clear(&tp);
    run(0.02);
    CHECK(tp.nhits == 0, "clear wipes the tape");
}

static void test_speed(void)
{
    fresh(20);
    tape_set_motion(&tp, TAPE_PLAY);
    run(1.5);
    CHECK(abs(tp.speed_q16 - 65536) < 700, "play speed %d", tp.speed_q16);
    tape_set_bend(&tp, 1000);
    run(1.0);
    CHECK(abs(tp.speed_q16 - 98200) < 1500, "bend up %d (want ~98200)", tp.speed_q16);
    tape_set_bend(&tp, -1000);
    run(1.0);
    CHECK(abs(tp.speed_q16 - 43690) < 1000, "bend down %d (want ~43690)", tp.speed_q16);
    tape_set_bend(&tp, 0);
    tape_set_motion(&tp, TAPE_FF);
    run(1.5);
    CHECK(tp.speed_q16 > 5 * 65536, "fast forward %d", tp.speed_q16);
    uint32_t before = tp.pos;
    run(0.5);
    CHECK(tp.pos != before, "head moves in FF");
    tape_set_motion(&tp, TAPE_REW);
    run(1.5);
    CHECK(tp.speed_q16 < -5 * 65536, "rewind %d", tp.speed_q16);
    tape_set_motion(&tp, TAPE_STOP);
    run(3.0);
    CHECK(abs(tp.speed_q16) < 64, "stops, speed %d", tp.speed_q16);
    uint32_t stopped = tp.pos;
    run(0.2);
    CHECK(tp.pos == stopped, "head holds when stopped");
    /* Rewinding past the start wraps to the end of the loop. */
    tp.pos = 100;
    tp.frac = 0;
    tape_set_motion(&tp, TAPE_REW);
    run(0.5);
    CHECK(tp.pos > tp.length / 2, "rewind wraps, pos %u", tp.pos);
}

static void test_effects(void)
{
    fresh(10);
    tape_set_motion(&tp, TAPE_PLAY);
    run(2.5);
    run(3.0);
    CHECK(speed_max - speed_min < 200, "steady with no flutter, spread %d", speed_max - speed_min);
    tp.wow = 200; tp.flutter = 200; tp.wobble = 200;
    run(3.0);
    CHECK(speed_max - speed_min > 1500 && speed_max - speed_min < 10000, "wow/flutter spread %d",
          speed_max - speed_min);
    tp.wow = tp.flutter = tp.wobble = 0;
    tp.freak = 255;
    run(8.0);
    CHECK(speed_max - speed_min > 3 * 65536, "freak out swings speed, spread %d", speed_max - speed_min);
    CHECK(speed_min < 0, "freak out reverses the tape, min %d", speed_min);
    CHECK(peak_abs < 40000, "peak %f", peak_abs);
    tp.freak = 0;
    run(3.0);
    tape_set_motion(&tp, TAPE_STOP);
    tp.freak = 255;
    run(2.0);
    CHECK(abs(tp.speed_q16) < 400, "freak does not move a stopped tape, %d", tp.speed_q16);
    tape_key_speed(&tp, 1, 3 * 65536);
    run(2.0);
    CHECK(abs(tp.speed_q16 - 3 * 65536) < 5 * 65536, "key speed engages");
    tape_key_speed(&tp, 0, 0);
    tp.freak = 0;
    run(3.0);
    CHECK(abs(tp.speed_q16) < 64, "key release stops");
    tape_set_seconds(&tp, 100);
    run(0.05);
    CHECK(tp.length == 30U * TAPE_RATE, "max 30 s, got %u", tp.length);
    tape_set_seconds(&tp, 1);
    run(0.05);
    CHECK(tp.length == 5U * TAPE_RATE && tape_seconds(&tp) == 5, "min 5 s");
}

static void test_length_change(void)
{
    fresh(30);
    tp.rec = 1;
    tape_set_motion(&tp, TAPE_PLAY);
    run(20.0);
    tape_trigger(&tp, 2, 100);
    run(0.1);
    CHECK(tp.nhits == 1, "hit at 20 s");
    tape_set_seconds(&tp, 10);
    run(0.05);
    CHECK(tp.nhits == 0 && tp.pos < tp.length, "hit past the new end is dropped");
}

static void test_saved_cassettes(void)
{
    fresh(7);
    tp.nhits = 2;
    tp.hit[0] = (struct tape_hit){ .pos = TAPE_RATE, .pad = 0, .vel = 100, .fresh = 1 };
    tp.hit[1] = (struct tape_hit){ .pos = 3 * TAPE_RATE, .pad = 2, .vel = 80 };
    CHECK(tape_slot_save(&tp, 3) == 0, "queue cassette save");
    run(0.01);
    const struct tape_slot *slot = tape_slot_get(&tp, 3);
    CHECK(slot->valid && slot->length == 7 * TAPE_RATE && slot->nhits == 2,
          "cassette stores loop length and hit count");
    CHECK(slot->hit[0].fresh == 0 && slot->hit[1].pos == 3 * TAPE_RATE,
          "cassette stores stable hit positions");
    CHECK(tp.slot_generation == 1, "saving advances cassette generation");

    tape_set_seconds(&tp, 9);
    run(0.01);
    CHECK(tape_slot_load(&tp, 3) == 0, "queue cassette load");
    run(0.01);
    CHECK(tp.length == 7 * TAPE_RATE && tp.nhits == 2 && tp.hit[1].pad == 2,
          "loading restores saved loop and hits");
    CHECK(tp.pos < B && tp.motion == TAPE_STOP && tp.rec == 0,
          "loading starts at the beginning with transport stopped");
    CHECK(tape_slot_load(&tp, 2) != 0, "empty cassette cannot be loaded");
    CHECK(tape_slot_save(&tp, TAPE_SAVE_SLOTS) != 0, "out-of-range cassette cannot be saved");

    struct tape_hit invalid = { .pos = TAPE_RATE, .pad = TAPE_PADS + 1, .vel = 100 };
    CHECK(tape_slot_import(&tp, 0, 5, &invalid, 1, NULL) != 0,
          "invalid pad index is rejected on import");
    CHECK(tape_slot_import(&tp, 9, 5, NULL, 0, NULL) == 0 && tape_slot_get(&tp, 9)->valid,
          "tenth slot accepts an empty loop");
    tape_clear(&tp);
    run(0.01);
    CHECK(slot->valid && slot->nhits == 2, "clearing the active loop preserves saved cassettes");
}

static void test_cassette_pad_settings(void)
{
    fresh(7);
    tape_pad_set_mix(&tp, 1, 90, 10, 20);
    tp.pad[1].pitch = 5;
    tape_slot_save(&tp, 0);
    run(0.01);
    tape_pad_set_mix(&tp, 1, 200, 40, 40);
    tp.pad[1].pitch = -3;
    tape_slot_save(&tp, 1);
    run(0.01);
    tape_slot_load(&tp, 0);
    run(0.01);
    CHECK(tp.pad[1].level == 90 && tp.pad[1].reverb == 10 && tp.pad[1].delay == 20 && tp.pad[1].pitch == 5,
          "loading a cassette restores its pad volume, FX and pitch");
    tape_slot_load(&tp, 1);
    run(0.01);
    CHECK(tp.pad[1].level == 200 && tp.pad[1].pitch == -3, "each cassette keeps its own pad settings");

    struct tape_pad_mix mix[TAPE_PADS] = {{0}};
    mix[2] = (struct tape_pad_mix){ 55, 5, 6, 7 };
    CHECK(tape_slot_import(&tp, 4, 6, NULL, 0, mix) == 0, "import with pad settings");
    tape_slot_load(&tp, 4);
    run(0.01);
    CHECK(tp.pad[2].level == 55 && tp.pad[2].pitch == 7, "imported pad settings load");
}

static void test_sample_page(void)
{
    fresh(8);
    static struct tape_ui ui;
    tape_ui_init(&ui, &tp);
    struct tape_controls c; memset(&c, 0, sizeof c);
    c.buttons = 1U << BTN_GLO; tape_ui_update(&ui, &c, 0);
    c.buttons = 0; c.encoders[0] = 2; tape_ui_update(&ui, &c, 10);
    c.encoders[0] = 0;
    CHECK(ui.page == PAGE_SAMPLES && ui.sel_pad == 2, "GLO opens samples, E0 selects pad");
    c.encoders[1] = -5; c.encoders[2] = 3; c.encoders[3] = 2; c.encoders[4] = 20;
    tape_ui_update(&ui, &c, 20);
    CHECK(tp.pad[2].level == 180 && tp.pad[2].reverb == 52 && tp.pad[2].delay == 48,
          "E1-E3 adjust volume, reverb, delay of the selected pad");
    CHECK(tp.pad[2].pitch == 12, "pitch clamps at +12");
    c.encoders[4] = -40; tape_ui_update(&ui, &c, 30);
    CHECK(tp.pad[2].pitch == -12 && tp.pad[0].pitch == 0, "pitch clamps at -12, other pads untouched");

    fresh(8);
    tape_set_motion(&tp, TAPE_PLAY);
    double e0 = 0, e12 = 0;
    for (int pass = 0; pass < 2; ++pass) {
        tp.pad[0].pitch = pass ? 12 : 0;
        tape_trigger(&tp, 0, 127);
        for (int b = 0; b < 700; ++b) {
            int32_t out[B * 2];
            tape_render(&tp, out);
            double l = out[0] / 256.0;
            if (b > 60 && b < 90) { if (pass) e12 += l * l; else e0 += l * l; }
        }
    }
    CHECK(e0 > 0 && e12 > 0, "pitched pad still sounds");
    CHECK(e12 < e0, "octave up decays faster (half the length), got %.0f vs %.0f", e12, e0);
}

static int cassette_bit(const struct cassette *c, unsigned x, unsigned y)
{
    return (c->fb[x + (y >> 3) * CASSETTE_W] >> (y & 7)) & 1;
}

static void test_cassette_art(void)
{
    struct cassette c = {0};
    cassette_render(&c);
    uint8_t before[CASSETTE_BYTES];
    memcpy(before, c.fb, sizeof before);
    CHECK(cassette_lcd_pixel(&c, 20 * 2 - 8, 2 * 2) == 0xbf6c, "cassette shell is lime");
    CHECK(cassette_lcd_pixel(&c, 20 * 2 - 8, 18 * 2) == 0xd1fc, "cassette label uses purple");
    for (unsigned x = 57; x < 66; ++x)
        CHECK(cassette_bit(&c, x, 22) && cassette_bit(&c, x, 34),
              "central tape has level top and bottom at x=%u", x);
    CHECK(cassette_bit(&c, 43, 19) && cassette_bit(&c, 84, 19) &&
          cassette_bit(&c, 43, 37) && cassette_bit(&c, 84, 37),
          "both reels have equal aligned outer edges");
    c.progress_permille = 1000;
    cassette_render(&c);
    CHECK(!memcmp(before, c.fb, sizeof before), "tape progress does not change reel geometry");
    c.vel_q16 = 65536;
    for (unsigned i = 0; i < 10; ++i) cassette_render(&c);
    CHECK(memcmp(before, c.fb, sizeof before), "reels animate during playback");
    for (unsigned x = 57; x < 66; ++x)
        CHECK(cassette_bit(&c, x, 22) && cassette_bit(&c, x, 34),
              "central tape edges remain level during playback");
    c.vel_q16 = 0;
    memcpy(before, c.fb, sizeof before);
    cassette_render(&c);
    CHECK(!memcmp(before, c.fb, sizeof before), "cassette animation stops with transport");
}

static void test_shuttle_and_ui(void)
{
    CHECK(tape_shuttle_speed(13) == 65536, "centre key is play");
    CHECK(tape_shuttle_speed(26) > 15 * 65536 && tape_shuttle_speed(0) < -15 * 65536, "ends are fast");
    for (unsigned k = 14; k < 27; ++k) CHECK(tape_shuttle_speed(k) > tape_shuttle_speed(k - 1), "ff monotonic");
    for (unsigned k = 0; k < 12; ++k) CHECK(tape_shuttle_speed(k) < tape_shuttle_speed(k + 1), "rew monotonic");

    fresh(8);
    static struct tape_ui ui;
    tape_ui_init(&ui, &tp);
    struct tape_controls c; memset(&c, 0, sizeof c);
    c.buttons = 1U << BTN_PLAY; tape_ui_update(&ui, &c, 0);
    c.buttons = 0; tape_ui_update(&ui, &c, 10);
    CHECK(tp.motion == TAPE_PLAY && (tape_ui_leds(&ui) & (1U << BTN_PLAY)), "PLAY starts the tape");
    c.buttons = 1U << BTN_REC; tape_ui_update(&ui, &c, 20);
    c.buttons = 0; tape_ui_update(&ui, &c, 30);
    CHECK(tp.rec == 1, "REC arms dubbing");
    run(0.6);
    c.keys = 1U << 0; tape_ui_update(&ui, &c, 40);
    c.keys = 0; tape_ui_update(&ui, &c, 50);
    run(0.1);
    CHECK(tp.nhits == 1, "pad key dubs, hits %u", tp.nhits);
    c.knob = 1023; tape_ui_update(&ui, &c, 60);
    CHECK(tp.freak == 255, "knob drives freak out");
    c.knob = 0; tape_ui_update(&ui, &c, 70);
    CHECK(tp.freak == 0, "knob back to zero");
    c.buttons = 1U << BTN_OCT_UP; tape_ui_update(&ui, &c, 80);
    CHECK(tp.motion == TAPE_FF, "OCT UP is fast forward");
    c.buttons = 1U << BTN_OCT_DOWN; tape_ui_update(&ui, &c, 90);
    CHECK(tp.motion == TAPE_REW, "OCT DOWN is rewind");
    c.buttons = 0; tape_ui_update(&ui, &c, 100);
    CHECK(tp.motion == TAPE_PLAY, "release returns to play");
    c.encoders[6] = 10; tape_ui_update(&ui, &c, 110);
    CHECK(tp.bend == 400, "encoder bends pitch, %d", tp.bend);
    c.encoders[6] = 0;
    c.buttons = 1U << BTN_SCL; c.keys = 1U << 0; tape_ui_update(&ui, &c, 120);
    CHECK(tp.scrub_pad == 1, "SCL + pad scrubs pad 1");
    c.buttons = 0; c.keys = 0; tape_ui_update(&ui, &c, 130);
    CHECK(tp.scrub_pad == 0, "scrub releases");
    c.buttons = 1U << BTN_ARP; tape_ui_update(&ui, &c, 140);
    c.buttons = 0; c.keys = 1U << 26; tape_ui_update(&ui, &c, 150);
    CHECK(ui.page == PAGE_SHUTTLE && tp.key_active && tp.key_speed_q16 > 15 * 65536, "shuttle page, key 26 is 16x FF");
    c.keys = (1U << 26) | (1U << 2); tape_ui_update(&ui, &c, 160);
    CHECK(tp.key_speed_q16 < -10 * 65536, "newest key wins (rewind)");
    c.keys = 0; tape_ui_update(&ui, &c, 170);
    CHECK(!tp.key_active, "no key, back to transport");
    c.buttons = 1U << BTN_SAVE; tape_ui_update(&ui, &c, 180);
    c.buttons = 0; tape_ui_update(&ui, &c, 190);
    CHECK(ui.page == PAGE_SAVE && !tape_slot_get(&tp, 0)->valid,
          "first SAVE press opens cassette list without overwriting a slot");
    c.encoders[0] = 2; tape_ui_update(&ui, &c, 200);
    c.encoders[0] = 0;
    CHECK(ui.slot_sel == 2, "E0 selects one of ten cassette slots");
    c.buttons = 1U << BTN_SAVE; tape_ui_update(&ui, &c, 210);
    c.buttons = 0; tape_ui_update(&ui, &c, 220);
    run(0.01);
    CHECK(tape_slot_get(&tp, 2)->valid, "short SAVE stores the selected cassette");
    c.buttons = 1U << BTN_PLAY; tape_ui_update(&ui, &c, 230);
    c.buttons = 0; tape_ui_update(&ui, &c, 240);
    run(0.01);
    CHECK(tp.nhits == 1 && tp.motion == TAPE_STOP, "PLAY loads the selected cassette");
    c.buttons = 1U << BTN_SAVE; tape_ui_update(&ui, &c, 1000);
    tape_ui_update(&ui, &c, 2300);
    run(0.02);
    CHECK(tp.nhits == 0, "long SAVE clears the tape");
}

static void test_micro_loop(void)
{
    fresh(30);
    struct tape_ui ui;
    struct tape_controls c = {0};
    tape_ui_init(&ui, &tp);
    c.buttons = 1U << BTN_SEQ;
    tape_ui_update(&ui, &c, 0);
    CHECK(tp.grain_enabled && (tape_ui_leds(&ui) & (1U << BTN_SEQ)), "SEQ enables magnifier and LED");
    c.buttons = 0;
    c.encoders[2] = -100;
    tape_ui_update(&ui, &c, 1);
    CHECK(tp.grain_ms == 100, "window clamps at 100 ms");
    c.encoders[2] = 100;
    tape_ui_update(&ui, &c, 2);
    CHECK(tp.grain_ms == 500, "window clamps at 500 ms");
    c.encoders[2] = -12;
    tape_ui_update(&ui, &c, 3);
    CHECK(tp.grain_ms == 200, "E2 adjusts the window in 25 ms steps");
    c.encoders[2] = 0;

    for (unsigned i = 0; i < tp.length; ++i) {
        tape_cache[2 * i] = (int16_t)(i % 20000U);
        tape_cache[2 * i + 1] = tape_cache[2 * i];
    }
    tp.cache_valid = 1;
    tp.pos = tp.length - TAPE_RATE / 10;
    tp.speed_q16 = tp.base_speed = 65536;
    tape_set_motion(&tp, TAPE_PLAY);
    int32_t out[B * 2];
    uint32_t first = tp.pos;
    int saw_wrap = 0, saw_loop = 0;
    uint32_t previous = tp.pos;
    for (unsigned block = 0; block < 700; ++block) {
        tape_render(&tp, out);
        uint32_t start = tp.grain_window_start;
        uint32_t distance = (tp.pos + tp.length - start) % tp.length;
        CHECK(distance <= 200U * TAPE_RATE / 1000U, "head stays in moving window: %u", distance);
        if (tp.pos < previous && previous - tp.pos > TAPE_RATE / 10) saw_loop = 1;
        if (tp.pos < first) saw_wrap = 1;
        previous = tp.pos;
    }
    CHECK(saw_loop && saw_wrap, "micro-loop repeats and crosses the full tape boundary");
    uint32_t creep = (tp.grain_window_start + tp.length - first) % tp.length;
    uint32_t expected = (uint32_t)((uint64_t)700 * B * 1311 / 65536);
    CHECK(abs((int)creep - (int)expected) <= 1, "window creeps 20 ms per second: %u vs %u", creep, expected);
    CHECK(tp.cache_valid, "micro-loop preserves the full-loop cache");
    tape_set_grain_ms(&tp, 500);
    tape_key_speed(&tp, 1, -TAPE_MAX_SPEED * 65536);
    tp.speed_q16 = tp.base_speed = -TAPE_MAX_SPEED * 65536;
    for (unsigned block = 0; block < 100; ++block) {
        tape_render(&tp, out);
        uint32_t distance = (tp.pos + tp.length - tp.grain_window_start) % tp.length;
        CHECK(distance <= TAPE_RATE / 2, "reverse at maximum speed stays inside 500 ms window");
    }
    tape_key_speed(&tp, 0, 0);
    uint32_t stopped_start = tp.grain_window_start;
    tape_set_motion(&tp, TAPE_STOP);
    for (unsigned block = 0; block < 10; ++block) tape_render(&tp, out);
    CHECK(tp.grain_window_start == stopped_start, "stopping freezes window creep");
    c.buttons = 1U << BTN_SEQ;
    tape_ui_update(&ui, &c, 4);
    CHECK(!tp.grain_enabled && !(tape_ui_leds(&ui) & (1U << BTN_SEQ)), "SEQ disables magnifier");
    uint32_t before = tp.pos;
    tp.speed_q16 = tp.base_speed = 65536;
    tape_set_motion(&tp, TAPE_PLAY);
    tape_render(&tp, out);
    CHECK((tp.pos + tp.length - before) % tp.length == B, "normal playback resumes from the head");

    fresh(5);
    for (unsigned i = 0; i < 16000; ++i) decay_sample[i] = 10000;
    bind_pad(0, decay_sample, 16000);
    tp.pad[0].level = 255;
    tp.pad[0].delay = tp.pad[0].reverb = 0;
    tp.hit[0] = (struct tape_hit){ .pos = TAPE_RATE, .pad = 0, .vel = 127 };
    tp.nhits = 1;
    tape_set_grain_ms(&tp, 100);
    tp.grain_enabled = tp.grain_active = 1;
    tp.grain_start_q16 = (int64_t)TAPE_RATE << 16;
    tp.grain_phase_q16 = (int64_t)(TAPE_RATE / 10 - 32) << 16;
    tp.pos = TAPE_RATE + TAPE_RATE / 10 - 32;
    tp.speed_q16 = tp.base_speed = 65536;
    tape_set_motion(&tp, TAPE_PLAY);
    tape_render(&tp, out);
    CHECK(out[20] > 1000 && out[200] > 1000, "uncached hit remains audible on both sides of window wrap");
    CHECK(!tp.cache_valid && !tp.cache_fill_active, "micro-loop does not capture an incomplete cache");

    fresh(5);
    bind_pad(0, decay_sample, 1);
    tp.hit[0] = (struct tape_hit){ .pos = TAPE_RATE + TAPE_RATE / 20, .pad = 0, .vel = 127 };
    tp.hit[1] = (struct tape_hit){ .pos = TAPE_RATE + 40, .pad = 0, .vel = 127 };
    tp.nhits = 2;
    tape_set_grain_ms(&tp, 100);
    tp.grain_enabled = tp.grain_active = 1;
    tp.grain_start_q16 = (int64_t)TAPE_RATE << 16;
    tp.grain_phase_q16 = (int64_t)(TAPE_RATE / 10 - 32) << 16;
    tp.pos = TAPE_RATE + TAPE_RATE / 10 - 32;
    tp.speed_q16 = tp.base_speed = 65536;
    tape_set_motion(&tp, TAPE_PLAY);
    tape_scrub(&tp, 0);
    tape_render(&tp, out);
    CHECK(tp.nhits == 1 && tp.hit[0].pos == TAPE_RATE + TAPE_RATE / 20,
          "scrubbing at a grain seam does not erase the skipped middle");

    fresh(5);
    bind_pad(0, decay_sample, 100);
    tp.pad[0].level = 255;
    tp.pad[0].delay = tp.pad[0].reverb = 0;
    for (unsigned i = 0; i < TAPE_MAX_ACTIVE; ++i)
        tp.hit[i] = (struct tape_hit){ .pos = TAPE_RATE + TAPE_RATE / 50 + i * 200, .pad = 0, .vel = 127 };
    tp.hit[TAPE_MAX_ACTIVE] = (struct tape_hit){ .pos = TAPE_RATE + TAPE_RATE / 10 - 32, .pad = 0, .vel = 127 };
    tp.nhits = TAPE_MAX_ACTIVE + 1;
    tape_set_grain_ms(&tp, 100);
    tp.grain_enabled = tp.grain_active = 1;
    tp.grain_start_q16 = (int64_t)TAPE_RATE << 16;
    tp.grain_phase_q16 = (int64_t)(TAPE_RATE / 10 - 32) << 16;
    tp.pos = TAPE_RATE + TAPE_RATE / 10 - 32;
    tp.speed_q16 = tp.base_speed = 65536;
    tape_set_motion(&tp, TAPE_PLAY);
    tape_render(&tp, out);
    int32_t seam_peak = 0;
    for (unsigned i = 0; i < B; ++i)
        if (out[2 * i] > seam_peak) seam_peak = out[2 * i];
    CHECK(seam_peak > 1000, "skipped hits do not steal active voices at the grain seam");

    fresh(5);
    tp.hit[0] = (struct tape_hit){ .pos = 10, .pad = 0, .vel = 127, .fresh = 1 };
    tp.nhits = 1;
    tp.grain_enabled = tp.grain_active = 1;
    tp.grain_start_q16 = (int64_t)(tp.length - 100) << 16;
    tp.grain_phase_q16 = (int64_t)200 << 16;
    tp.pos = 100;
    tp.speed_q16 = tp.base_speed = 65536;
    tape_set_motion(&tp, TAPE_PLAY);
    tape_render(&tp, out);
    CHECK(tp.hit[0].fresh, "virtual tape-boundary wrapping does not prematurely re-arm a fresh dub");
}

static void test_micro_loop_position_control(void)
{
    fresh(5);
    struct tape_ui ui;
    struct tape_controls c = {0};
    int32_t out[B * 2];
    tape_ui_init(&ui, &tp);
    c.buttons = 1U << BTN_SEQ;
    c.encoders[1] = -1;
    tape_ui_update(&ui, &c, 0);
    c.buttons = 0;
    c.encoders[1] = 0;
    tape_render(&tp, out);
    CHECK(tp.grain_window_start == tp.length - TAPE_RATE / 10 && tp.pos == tp.grain_window_start,
          "E1 moves the stopped window backward across the tape start");
    CHECK(tp.grain_ms == 250, "moving the window does not change its width");

    c.encoders[1] = 1;
    tape_ui_update(&ui, &c, 1);
    tape_ui_update(&ui, &c, 2);
    c.encoders[1] = 0;
    tape_render(&tp, out);
    CHECK(tp.grain_window_start == TAPE_RATE / 10 && tp.pos == TAPE_RATE / 10,
          "queued E1 steps accumulate and wrap forward");

    tape_set_motion(&tp, TAPE_PLAY);
    ui.transport = TAPE_PLAY;
    tp.speed_q16 = tp.base_speed = 65536;
    tape_render(&tp, out);
    int64_t previous_start = tp.grain_start_q16;
    int64_t previous_phase = tp.grain_phase_q16;
    c.encoders[1] = 2;
    tape_ui_update(&ui, &c, 3);
    c.encoders[1] = 0;
    tape_render(&tp, out);
    CHECK(tp.grain_start_q16 - previous_start == (int64_t)(TAPE_RATE / 5) * 65536 + 1311 * B,
          "E1 shifts the moving window while its automatic creep continues");
    CHECK(tp.grain_phase_q16 == previous_phase + (int64_t)B * 65536,
          "moving the window preserves playback phase");

    c.encoders[3] = 1;
    tape_ui_update(&ui, &c, 4);
    c.encoders[3] = 0;
    CHECK(tp.grain_frozen, "E3 enables window hold");
    previous_start = tp.grain_start_q16;
    previous_phase = tp.grain_phase_q16;
    unsigned wraps = 0;
    for (unsigned i = 0; i < 100; ++i) {
        int64_t phase = tp.grain_phase_q16;
        tape_render(&tp, out);
        if (tp.grain_phase_q16 < phase) ++wraps;
    }
    CHECK(tp.grain_start_q16 == previous_start, "held window does not creep during playback");
    CHECK(wraps > 0 && tp.grain_phase_q16 != previous_phase,
          "playhead continues looping inside the held window");
    c.encoders[1] = -1;
    tape_ui_update(&ui, &c, 5);
    c.encoders[1] = 0;
    tape_render(&tp, out);
    CHECK(tp.grain_start_q16 == previous_start - (int64_t)(TAPE_RATE / 10) * 65536,
          "E1 moves a held window without restarting creep");
    c.buttons = 1U << BTN_ARP;
    c.encoders[3] = -1;
    tape_ui_update(&ui, &c, 6);
    c.buttons = 0;
    c.encoders[3] = 0;
    CHECK(ui.page == PAGE_SHUTTLE && !tp.grain_frozen, "E3 toggles hold off on shuttle page");
    previous_start = tp.grain_start_q16;
    tape_render(&tp, out);
    CHECK(tp.grain_start_q16 == previous_start + 1311 * B, "window creep resumes");
    c.encoders[3] = 2;
    tape_ui_update(&ui, &c, 7);
    c.encoders[3] = 0;
    CHECK(!tp.grain_frozen, "two E3 detents preserve hold state");

    c.buttons = 1U << BTN_SEQ;
    tape_ui_update(&ui, &c, 8);
    c.buttons = 0;
    c.encoders[1] = 0;
    c.encoders[2] = 1;
    c.encoders[3] = 0;
    tape_ui_update(&ui, &c, 9);
    CHECK(tp.grain_ms == 275, "E2 still changes window size while magnifier is off");
    CHECK(!tp.grain_frozen, "E3 does not change hold while magnifier is off");

    c.encoders[2] = 0; c.encoders[1] = 10;
    tape_ui_update(&ui, &c, 10);
    CHECK(ui.bpm == 130 && tp.grain_ms == 275, "E1 sets BPM while magnifier is off");
    c.encoders[1] = 500;
    tape_ui_update(&ui, &c, 11);
    CHECK(ui.bpm == 240, "BPM clamps at 240");
    c.encoders[1] = -500;
    tape_ui_update(&ui, &c, 12);
    CHECK(ui.bpm == 40, "BPM clamps at 40");
    c.encoders[1] = 0; c.encoders[3] = 1;
    tape_ui_update(&ui, &c, 13);
    CHECK(ui.beat_grid, "E3 turns the beat grid on");
    c.encoders[3] = -1;
    tape_ui_update(&ui, &c, 14);
    CHECK(!ui.beat_grid, "E3 turns the beat grid off");
}

static void test_bias_synth(void)
{
    fresh(5);
    struct tape_ui ui;
    struct tape_controls c = {0};
    int32_t out[B * 2];
    tape_ui_init(&ui, &tp);
    c.buttons = 1U << BTN_ENV;
    tape_ui_update(&ui, &c, 0);
    CHECK(ui.page == PAGE_SYNTH && (tape_ui_leds(&ui) & (1U << BTN_ENV)),
          "ENV opens bias synth");
    c.buttons = 0;
    c.encoders[0] = 2; c.encoders[1] = 3; c.encoders[2] = 4;
    tape_ui_update(&ui, &c, 1);
    c.encoders[0] = c.encoders[1] = c.encoders[2] = 0;
    CHECK(tp.synth_ratio == 3 && tp.synth_flux == 83 && tp.synth_detune == 67,
          "synth oscillator bank adjusts ratio, flux and detune");
    c.encoders[5] = 1; c.encoders[0] = 2; c.encoders[1] = 3; c.encoders[2] = 4;
    tape_ui_update(&ui, &c, 1);
    CHECK(ui.synth_bank == 1 && tp.synth_drive == 85 && tp.synth_lag == 135 && tp.synth_tone == 57,
          "synth magnetic bank adjusts drive, lag and cutoff");
    c.encoders[5] = 1; c.encoders[0] = 2; c.encoders[1] = 3; c.encoders[2] = 0;
    tape_ui_update(&ui, &c, 1);
    CHECK(ui.synth_bank == 2 && tp.synth_gap == 66 && tp.synth_feedback == 101,
          "synth feedback bank adjusts gap and feedback");
    memset(c.encoders, 0, sizeof c.encoders);
    c.buttons = 1U << BTN_PLAY;
    tape_ui_update(&ui, &c, 2);
    CHECK(tp.motion == TAPE_PLAY, "PLAY operates transport on synth page");
    c.buttons = 0; tape_ui_update(&ui, &c, 3);
    c.buttons = 1U << BTN_REC; tape_ui_update(&ui, &c, 4);
    c.buttons = 0; tape_ui_update(&ui, &c, 5);
    run(0.5);
    c.keys = (1U << 0) | (1U << 26);
    tape_ui_update(&ui, &c, 6);
    double live = run(0.2);
    CHECK(live > 100 && tp.nhits == 0, "polyphonic gated synth plays live without pad hits");
    CHECK(!tp.cache_valid && !tp.cache_fill_active, "live synth does not contaminate the tape cache");
    tp.synth_flux = tp.synth_detune = tp.synth_attack = tp.synth_release = 255;
    tp.synth_lag = tp.synth_resonance = tp.synth_gap = tp.synth_feedback = 255;
    c.keys = 0; tape_ui_update(&ui, &c, 7);
    tape_render(&tp, out);
    CHECK(tp.nhits == 2 && tp.hit[0].pad == TAPE_SYNTH_PAD && tp.hit[1].note == 26,
          "released synth notes are recorded separately");
    CHECK(tp.hit[0].duration > TAPE_RATE / 6 && tp.hit[0].ratio == 3 &&
          tp.hit[0].drive == 85 && tp.hit[0].tone == 57 &&
          tp.hit[0].synth.flux == 83 && tp.hit[0].synth.detune == 67 &&
          tp.hit[0].synth.attack == 26 && tp.hit[0].synth.release == 52 &&
          tp.hit[0].synth.lag == 135 && tp.hit[0].synth.resonance == 56 &&
          tp.hit[0].synth.gap == 66 && tp.hit[0].synth.feedback == 101,
          "note captures duration and synth settings");
    struct tape_hit recorded = tp.hit[0];
    tape_slot_save(&tp, 0); tape_render(&tp, out);
    tape_clear(&tp); tape_render(&tp, out);
    tape_slot_load(&tp, 0); tape_render(&tp, out);
    CHECK(tp.nhits == 2 && tp.hit[0].duration == recorded.duration &&
          tp.hit[0].ratio == recorded.ratio && tp.hit[0].drive == recorded.drive &&
          tp.hit[0].tone == recorded.tone &&
          !memcmp(&tp.hit[0].synth, &recorded.synth, sizeof recorded.synth),
          "cassette restores recorded synth settings");

    tp.cache_valid = 0;
    tp.synth_ratio = 0; tp.synth_drive = 0; tp.synth_tone = 0;
    tp.pos = recorded.pos + TAPE_RATE / 20;
    tp.frac = 0; tp.speed_q16 = tp.base_speed = 65536;
    tp.lp_tape = 0;
    tape_set_motion(&tp, TAPE_PLAY);
    tape_render(&tp, out);
    int32_t forward[B * 2]; memcpy(forward, out, sizeof forward);
    int audible = 0;
    for (unsigned i = 0; i < B; ++i) if (out[i * 2] > 10000 || out[i * 2] < -10000) ++audible;
    CHECK(audible > B / 2, "recorded synth renders from its saved patch");
    tp.synth_ratio = 4; tp.synth_drive = 255; tp.synth_tone = 255;
    tp.pos = recorded.pos + TAPE_RATE / 20; tp.frac = 0;
    tp.lp_tape = 0;
    tape_render(&tp, out);
    CHECK(!memcmp(forward, out, sizeof forward), "current synth settings do not alter recorded sound");

    tp.pos = recorded.pos + TAPE_RATE / 10;
    tp.frac = 0; tp.speed_q16 = tp.base_speed = -65536;
    tape_key_speed(&tp, 1, -65536);
    tape_render(&tp, out);
    audible = 0;
    for (unsigned i = 0; i < B; ++i) if (out[i * 2] > 10000 || out[i * 2] < -10000) ++audible;
    CHECK(audible > B / 2 && tp.pos < recorded.pos + TAPE_RATE / 10,
          "recorded synth plays in reverse");
    tape_key_speed(&tp, 0, 0);

    tp.grain_enabled = 1; tp.grain_active = 0;
    tp.pos = recorded.pos + TAPE_RATE / 20;
    tp.frac = 0; tp.speed_q16 = tp.base_speed = 65536;
    tape_set_motion(&tp, TAPE_PLAY);
    tape_render(&tp, out);
    audible = 0;
    for (unsigned i = 0; i < B; ++i) if (out[i * 2] > 10000 || out[i * 2] < -10000) ++audible;
    CHECK(audible > B / 2, "recorded synth plays inside a micro-loop");
    tp.rec = 1; tp.speed_q16 = 65536;
    c.keys = 1U << 3; tape_ui_update(&ui, &c, 8);
    tape_render(&tp, out);
    c.keys = 0; tape_ui_update(&ui, &c, 9);
    tape_render(&tp, out);
    CHECK(tp.nhits == 2, "synth recording is blocked in micro-loop mode");

    struct tape_hit invalid = recorded;
    invalid.ratio = 5;
    CHECK(tape_slot_import(&tp, 1, 5, &invalid, 1, NULL) != 0,
          "cassette import rejects invalid synth ratio");
    invalid = recorded; invalid.note = (uint8_t)(TAPE_SYNTH_NOTES + 12 * TAPE_SYNTH_OCT_MAX);
    CHECK(tape_slot_import(&tp, 1, 5, &invalid, 1, NULL) != 0,
          "cassette import rejects invalid synth note");

    fresh(5);
    tape_ui_init(&ui, &tp);
    memset(&c, 0, sizeof c);
    c.buttons = 1U << BTN_ENV; tape_ui_update(&ui, &c, 10);
    c.buttons = 0; tape_ui_update(&ui, &c, 11);
    ui.transport = TAPE_PLAY; tp.rec = 1;
    tp.speed_q16 = tp.base_speed = 65536;
    c.keys = 1; tape_ui_update(&ui, &c, 12); tape_render(&tp, out);
    tp.nhits = TAPE_MAX_HITS;
    c.keys = 0; tape_ui_update(&ui, &c, 13); tape_render(&tp, out);
    CHECK(tp.synth_record_full && tp.nhits == TAPE_MAX_HITS, "full tape reports a rejected synth note");
    tape_clear(&tp); tape_render(&tp, out);
    CHECK(!tp.synth_record_full, "clearing tape clears the full warning");

    fresh(10);
    tp.hit[0] = (struct tape_hit){ .pos = 100, .pad = TAPE_SYNTH_PAD, .vel = 100,
                                  .note = 0, .ratio = 1, .duration = 9 * TAPE_RATE };
    tp.nhits = 1;
    tape_set_seconds(&tp, 5); tape_render(&tp, out);
    CHECK(tp.nhits == 1 && tp.hit[0].duration == 5 * TAPE_RATE,
          "shortening tape clamps a long synth note");
    CHECK(tape_slot_import(&tp, 1, 5, tp.hit, 1, NULL) == 0,
          "shortened synth note remains valid for cassette import");
}

/* Retriggering a sounding key must not cut it off: output stays continuous. */
static void test_synth_retrigger_smooth(void)
{
    int32_t out[B * 2], prev = 0, worst = 0, worst_plain = 0;
    for (unsigned mode = 0; mode < 2; ++mode) {
        fresh(5);
        prev = 0; worst = 0;
        for (unsigned hit = 0; hit < 12; ++hit) {
            unsigned key = mode ? 5 + (hit & 1U) : 5;
            tp.synth_keys = 1U << key;
            for (unsigned b = 0; b < 8; ++b) {
                tape_render(&tp, out);
                for (unsigned i = 0; i < B; ++i) {
                    int32_t d = out[2 * i] - prev;
                    if (hit > 1 && (d < 0 ? -d : d) > worst) worst = d < 0 ? -d : d;
                    prev = out[2 * i];
                }
            }
            tp.synth_keys = 0;
            tape_render(&tp, out);
            for (unsigned i = 0; i < B; ++i) prev = out[2 * i];
        }
        if (!mode) worst_plain = worst;
    }
    /* Steady synth output at this pitch moves far less than a full-scale step per sample. */
    CHECK(worst_plain < (1 << 21), "hammered key has no hard cut, step %d", worst_plain);
    CHECK(worst < (1 << 21), "alternating adjacent keys have no hard cut, step %d", worst);
}

static void test_instrument_selection(void)
{
    fresh(5);
    struct tape_ui ui;
    struct tape_controls c = {0};
    int32_t out[B * 2];
    tape_ui_init(&ui, &tp);
    c.buttons = 1U << BTN_ENV; tape_ui_update(&ui, &c, 1);
    CHECK(ui.synth_selected && (tape_ui_leds(&ui) & (1U << BTN_LFO)), "ENV selects synth");
    c.buttons = 0; tape_ui_update(&ui, &c, 2);
    c.buttons = 1U << BTN_HOME; tape_ui_update(&ui, &c, 3);
    c.buttons = 0; c.keys = 1U << 10; tape_ui_update(&ui, &c, 4);
    tape_render(&tp, out);
    CHECK(ui.synth_selected && tp.synth_voice[10].active && !tp.voice[0].active,
          "HOME preserves synth selection and plays synth notes");
    c.keys = 0; tape_ui_update(&ui, &c, 5); tape_render(&tp, out);
    c.buttons = 1U << BTN_LFO; tape_ui_update(&ui, &c, 6);
    c.buttons = 0; c.keys = 1U; tape_ui_update(&ui, &c, 7);
    tape_render(&tp, out);
    CHECK(!ui.synth_selected && !(tape_ui_leds(&ui) & (1U << BTN_LFO)) &&
          tp.voice[0].active && !tp.synth_keys, "LFO selects pads on HOME");
    c.keys = 0; tape_ui_update(&ui, &c, 8);
    c.buttons = 1U << BTN_LFO; tape_ui_update(&ui, &c, 9);
    c.buttons = 0; tape_ui_update(&ui, &c, 10);
    c.buttons = 1U << BTN_ARP; c.keys = 1U << 26; tape_ui_update(&ui, &c, 11);
    CHECK(ui.synth_selected && !tp.synth_keys && tp.key_active,
          "shuttle keys override but do not change selected instrument");
    c.buttons = 1U << BTN_HOME; c.keys = 0; tape_ui_update(&ui, &c, 12);
    c.buttons = 1U << BTN_SCL; c.keys = 1U; tape_ui_update(&ui, &c, 13);
    CHECK(!tp.synth_keys && tp.scrub_pad == 1, "SCL retains pad scrubbing while synth is selected");

    c.buttons = 0; c.keys = 0; tape_ui_update(&ui, &c, 14);
    c.buttons = 1U << BTN_OCT_UP; tape_ui_update(&ui, &c, 15);
    CHECK(ui.synth_selected && tp.synth_octave == 1 && tp.motion != TAPE_FF,
          "OCT UP shifts the synth up while synth is selected");
    c.buttons = 0; tape_ui_update(&ui, &c, 16);
    c.buttons = 1U << BTN_OCT_DOWN; tape_ui_update(&ui, &c, 17);
    c.buttons = 0; tape_ui_update(&ui, &c, 18);
    c.buttons = 1U << BTN_OCT_DOWN; tape_ui_update(&ui, &c, 19);
    c.buttons = 0; tape_ui_update(&ui, &c, 20);
    c.buttons = 1U << BTN_OCT_DOWN; tape_ui_update(&ui, &c, 21);
    CHECK(tp.synth_octave == TAPE_SYNTH_OCT_MIN, "synth octave is clamped, %d", tp.synth_octave);
    c.buttons = (1U << BTN_OCT_DOWN) | (1U << BTN_OCT_UP); tape_ui_update(&ui, &c, 22);
    CHECK(tp.synth_octave == 0, "both OCT buttons reset the synth octave");
    c.buttons = 0; tape_ui_update(&ui, &c, 23);
    c.buttons = 1U << BTN_OCT_UP; tape_ui_update(&ui, &c, 24);
    c.buttons = 0; c.keys = 1U << 3; tape_ui_update(&ui, &c, 25);
    tape_render(&tp, out);
    CHECK(tp.synth_voice[3].active && tp.synth_voice[3].note == 15, "synth key sounds an octave higher");
    c.keys = 0; tape_ui_update(&ui, &c, 26); tape_render(&tp, out);
    c.buttons = 1U << BTN_ARP; tape_ui_update(&ui, &c, 27);
    CHECK(tp.motion != TAPE_FF && tp.synth_octave == 1, "shuttle page leaves OCT for transport");
    c.buttons = (1U << BTN_ARP) | (1U << BTN_OCT_UP); tape_ui_update(&ui, &c, 28);
    CHECK(tp.motion == TAPE_FF && tp.synth_octave == 1, "OCT UP is fast forward on the shuttle page");
}

static void test_bias_reference_sound(void)
{
    int32_t baseline[B * 2], out[B * 2];
    for (unsigned c = 0; c <= 11; ++c) {
        fresh(5);
        switch (c) {
        case 1: tp.synth_ratio = 4; break;
        case 2: tp.synth_flux = 255; break;
        case 3: tp.synth_detune = 255; break;
        case 4: tp.synth_attack = 255; break;
        case 5: tp.synth_release = 255; break;
        case 6: tp.synth_drive = 255; break;
        case 7: tp.synth_lag = 255; break;
        case 8: tp.synth_tone = 255; break;
        case 9: tp.synth_resonance = 255; break;
        case 10: tp.synth_gap = 255; break;
        case 11: tp.synth_feedback = 255; break;
        }
        tp.synth_keys = 1;
        for (unsigned block = 0; block < 80; ++block) tape_render(&tp, out);
        tp.synth_keys = 0;
        for (unsigned block = 0; block < 20; ++block) tape_render(&tp, out);
        if (!c) memcpy(baseline, out, sizeof baseline);
        else {
            int64_t difference = 0;
            for (unsigned i = 0; i < B * 2; ++i) {
                int64_t d = (int64_t)out[i] - baseline[i];
                difference += d < 0 ? -d : d;
            }
            CHECK(difference > 10000, "synth parameter %u changes audio: %lld", c, (long long)difference);
        }
    }
}

static void test_synth_hall_and_shimmer(void)
{
    int32_t out[B * 2];
    int clipped[2] = {0, 0};
    double held_peak[2] = {0, 0}, tail_peak[2] = {0, 0};
    for (int wet = 0; wet < 2; ++wet) {
        fresh(5);
        tape_set_motion(&tp, TAPE_PLAY);
        tp.synth_reverb = wet ? 255 : 0;
        tp.synth_shimmer = wet ? 255 : 0;
        tp.synth_keys = 1U << 12;
        for (unsigned block = 0; block < 200; ++block) {
            tape_render(&tp, out);
            for (unsigned i = 0; i < B * 2; ++i) {
                double v = fabs(out[i] / 256.0);
                if (v > held_peak[wet]) held_peak[wet] = v;
                if (v >= 32767) ++clipped[wet];
            }
        }
        tp.synth_keys = 0;
        run(0.5);
        for (unsigned block = 0; block < 345 * 3; ++block) {          /* 0.5 s to 3.5 s after release */
            tape_render(&tp, out);
            if (block >= 345 * 3 - 4)
                for (unsigned i = 0; i < B * 2; ++i)
                    if (fabs(out[i] / 256.0) > tail_peak[wet]) tail_peak[wet] = fabs(out[i] / 256.0);
        }
    }
    CHECK(clipped[1] <= clipped[0] + 50, "hall and shimmer add no clipping: %d vs %d dry, peaks %.0f vs %.0f",
          clipped[1], clipped[0], held_peak[1], held_peak[0]);
    CHECK(tail_peak[0] < 1 && tail_peak[1] > 20 && tail_peak[1] < 4000,
          "hall tail is audible but moderate 3.5 s after release: dry %.0f wet %.0f", tail_peak[0], tail_peak[1]);
    /* Pads must not feed the synth reverb or shimmer. */
    static int32_t pad_dry[B * 2 * 100], pad_wet[B * 2 * 100];
    for (int wet = 0; wet < 2; ++wet) {
        fresh(5);
        tp.synth_reverb = tp.synth_shimmer = wet ? 255 : 0;
        tape_trigger(&tp, 0, 127);
        for (unsigned block = 0; block < 100; ++block) tape_render(&tp, (wet ? pad_wet : pad_dry) + block * B * 2);
    }
    CHECK(memcmp(pad_dry, pad_wet, sizeof pad_dry) == 0, "synth reverb and shimmer leave pads untouched");
}

static void test_capstan_drag(void)
{
    int32_t out[B * 2], reference[B * 2];
    static struct tape other;
    const uint64_t unity = UINT64_C(1) << 32;

    fresh(5);
    struct tape_ui ui;
    struct tape_controls c = {0};
    tape_ui_init(&ui, &tp);
    c.buttons = 1U << BTN_ENV;
    c.encoders[5] = 2;
    tape_ui_update(&ui, &c, 1);
    CHECK(!tp.synth_capstan_drag && ui.synth_bank == 2, "capstan starts off on head bank");
    c.buttons = 0; c.encoders[5] = 0; c.encoders[2] = 1;
    tape_ui_update(&ui, &c, 2);
    CHECK(tp.synth_capstan_drag, "head E2 enables capstan");
    c.encoders[2] = -1;
    tape_ui_update(&ui, &c, 3);
    CHECK(!tp.synth_capstan_drag, "head E2 disables capstan in either direction");

    for (unsigned held = 3; held <= 9; ++held) {
        fresh(5);
        tp.synth_capstan_drag = 1;
        tp.synth_keys = (1U << held) - 1U;
        tape_render(&tp, out);
        CHECK(tp.synth_capstan_speed_q32 < unity && tp.synth_capstan_speed_q32 > 0,
              "%u keys start gradual drag", held);
        for (unsigned block = 0; block < 2U * TAPE_RATE / B + 3; ++block)
            tape_render(&tp, out);
        uint64_t expected = held >= 8 ? 0 : unity * (8U - held) / 6U;
        CHECK(tp.synth_capstan_speed_q32 == expected, "%u keys settle at expected speed", held);
        CHECK(tp.synth_voice[0].phase_age_q16 < (uint64_t)tp.synth_voice[0].age * 65536,
              "%u keys slow oscillator phase", held);
        if (held >= 8) {
            uint64_t phase = tp.synth_voice[0].phase_age_q16;
            tape_render(&tp, out);
            int silent = 1;
            for (unsigned i = 0; i < B * 2; ++i) if (out[i]) silent = 0;
            CHECK(tp.synth_voice[0].phase_age_q16 == phase && silent,
                  "%u keys stop live phase and audio", held);
            tp.synth_keys = 7;
            tape_render(&tp, out);
            CHECK(tp.synth_capstan_speed_q32 > 0 && tp.synth_capstan_speed_q32 < unity / 10,
                  "releasing to three keys recovers gradually");
            phase = tp.synth_voice[0].phase_age_q16;
            tp.synth_keys = 3;
            tape_render(&tp, out);
            CHECK(tp.synth_capstan_speed_q32 == unity &&
                  tp.synth_voice[0].phase_age_q16 == phase + (uint64_t)B * 65536,
                  "two keys immediately restore normal speed without phase reset");
        }
    }

    fresh(5);
    tp.synth_keys = 127;
    for (unsigned block = 0; block < TAPE_RATE / B; ++block) tape_render(&tp, out);
    CHECK(tp.synth_capstan_speed_q32 == unity &&
          tp.synth_voice[0].phase_age_q16 == (uint64_t)tp.synth_voice[0].age * 65536,
          "disabled capstan preserves speed with seven notes");
    tp.synth_capstan_drag = 1;
    for (unsigned block = 0; block < TAPE_RATE / B; ++block) tape_render(&tp, out);
    CHECK(tp.synth_capstan_speed_q32 < unity, "enabling while held starts drag");
    tp.synth_capstan_drag = 0;
    tape_render(&tp, out);
    CHECK(tp.synth_capstan_speed_q32 == unity, "disabling while held resets speed");

    for (unsigned held = 0; held <= 2; ++held) {
        fresh(5);
        tp.synth_keys = (1U << held) - 1U;
        other = tp;
        tp.synth_capstan_drag = 1;
        for (unsigned block = 0; block < 100; ++block) {
            tape_render(&tp, out);
            tape_render(&other, reference);
            CHECK(memcmp(out, reference, sizeof out) == 0,
                  "%u-note bypass preserves live audio", held);
        }
    }

    fresh(5);
    tp.synth_keys = 7;
    other = tp;
    tp.synth_capstan_drag = 1;
    int changed = 0;
    for (unsigned block = 0; block < TAPE_RATE / B; ++block) {
        tape_render(&tp, out);
        tape_render(&other, reference);
        if (memcmp(out, reference, sizeof out)) changed = 1;
    }
    CHECK(changed, "three-note drag changes live audio");

    fresh(5);
    tp.synth_keys = (1U << TAPE_SYNTH_NOTES) - 1U;
    tp.synth_capstan_drag = 1;
    tape_render(&tp, out);
    CHECK(tp.synth_capstan_speed_q32 < unity && tp.synth_capstan_speed_q32 > 0,
          "all 27 keys use a bounded capstan target");

    fresh(5);
    tp.cache = NULL;
    tp.hit[0] = (struct tape_hit){ .pos = 100, .pad = TAPE_SYNTH_PAD, .vel = 100,
        .note = 0, .ratio = 1, .drive = 77, .tone = 41, .duration = TAPE_RATE,
        .synth = { 1, 71, 51, 26, 52, 123, 56, 58, 89 } };
    tp.nhits = 1;
    tape_set_motion(&tp, TAPE_PLAY);
    other = tp;
    tp.synth_capstan_drag = 1;
    int audible = 0;
    for (unsigned block = 0; block < 300; ++block) {
        tape_render(&tp, out);
        tape_render(&other, reference);
        CHECK(memcmp(out, reference, sizeof out) == 0, "capstan does not affect recorded notes");
        for (unsigned i = 0; i < B * 2; ++i) if (out[i]) audible = 1;
    }
    CHECK(audible, "recorded synth comparison produced audio");
}

static void write_ppm(const char *name, const struct tape_ui *ui)
{
    static uint16_t px[240 * 240];
    tape_ui_paint(ui, 0, 240, px);
    FILE *f = fopen(name, "wb");
    fprintf(f, "P6\n240 240\n255\n");
    for (int i = 0; i < 240 * 240; ++i) {
        uint16_t v = px[i];
        unsigned char rgb[3] = { (unsigned char)(((v >> 11) & 31) * 255 / 31),
                                 (unsigned char)(((v >> 5) & 63) * 255 / 63),
                                 (unsigned char)((v & 31) * 255 / 31) };
        fwrite(rgb, 3, 1, f);
    }
    fclose(f);
}

static void banded_paint_matches(const struct tape_ui *ui)
{
    static uint16_t full[240 * 240], part[240 * 16];
    tape_ui_paint(ui, 0, 240, full);
    int same = 1;
    for (unsigned y0 = 0; y0 < 240; y0 += 16) {
        tape_ui_paint(ui, y0, 16, part);
        if (memcmp(part, full + y0 * 240, sizeof part)) same = 0;
    }
    CHECK(same, "16-row bands match a full-frame paint");
}

static void demo(const char *wav_path, const char *shot_dir)
{
    fresh(6);
    tp.wow = 60; tp.flutter = 50; tp.wobble = 40; tp.hiss = 15;
    tp.delay_ms = 375; tp.delay_feedback = 110;
    tape_pad_set_mix(&tp, 0, 220, 30, 10);
    tape_pad_set_mix(&tp, 1, 140, 80, 120);
    tape_pad_set_mix(&tp, 2, 160, 120, 140);
    static struct tape_ui ui;
    tape_ui_init(&ui, &tp);
    wav = fopen(wav_path, "wb");
    char header[44] = {0};
    fwrite(header, 1, 44, wav);
    tape_set_motion(&tp, TAPE_PLAY); ui.transport = TAPE_PLAY;
    tp.rec = 1;
    char name[256];
    /* Pass 1: dub a pattern. */
    for (int beat = 0; beat < 12; ++beat) {
        if (beat % 3 == 0) tape_trigger(&tp, 0, 127);
        if (beat % 2 == 1) tape_trigger(&tp, 1, 90);
        if (beat == 5 || beat == 10) tape_trigger(&tp, 2, 110);
        for (int f = 0; f < 3; ++f) { run(0.5 / 3); tape_ui_frame(&ui); }
        if (beat == 7) { snprintf(name, sizeof name, "%s/ui_play.ppm", shot_dir); write_ppm(name, &ui); banded_paint_matches(&ui); }
    }
    tp.rec = 0;
    run(2.0);
    /* Pitch bend sweep. */
    for (int i = 0; i <= 40; ++i) { tape_set_bend(&tp, (int)(1000 * sin(i * 0.157))); run(0.1); tape_ui_frame(&ui); }
    tape_set_bend(&tp, 0);
    run(1.0);
    /* Rewind then fast forward. */
    tape_set_motion(&tp, TAPE_REW);
    for (int f = 0; f < 18; ++f) { run(0.05); tape_ui_frame(&ui); }
    snprintf(name, sizeof name, "%s/ui_rew.ppm", shot_dir); write_ppm(name, &ui);
    tape_set_motion(&tp, TAPE_FF);
    for (int f = 0; f < 18; ++f) { run(0.05); tape_ui_frame(&ui); }
    tape_set_motion(&tp, TAPE_PLAY);
    run(2.0);
    /* Freak out. */
    for (int i = 0; i < 60; ++i) { tp.freak = (uint8_t)(i * 4 > 255 ? 255 : i * 4); run(0.1); tape_ui_frame(&ui); }
    snprintf(name, sizeof name, "%s/ui_freak.ppm", shot_dir); write_ppm(name, &ui);
    tp.freak = 0;
    run(2.0);
    /* Scrub the bleeps out. */
    tape_scrub(&tp, 2);
    run(6.0);
    tape_scrub(&tp, -1);
    run(3.0);
    tape_set_motion(&tp, TAPE_STOP);
    run(1.5);
    tape_ui_frame(&ui);
    snprintf(name, sizeof name, "%s/ui_stop.ppm", shot_dir); write_ppm(name, &ui);
    ui.page = PAGE_PADFX; tape_ui_frame(&ui);
    snprintf(name, sizeof name, "%s/ui_padfx.ppm", shot_dir); write_ppm(name, &ui);
    ui.page = PAGE_SAMPLES; tape_ui_frame(&ui);
    snprintf(name, sizeof name, "%s/ui_samples.ppm", shot_dir); write_ppm(name, &ui);
    banded_paint_matches(&ui);
    ui.page = PAGE_SYNTH; tape_ui_frame(&ui);
    banded_paint_matches(&ui);

    uint32_t bytes = wav_frames * 4;
    unsigned char h[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 2,0,
                            0x44,0xAC,0,0, 0x10,0xB1,2,0, 4,0, 16,0, 'd','a','t','a', 0,0,0,0 };
    uint32_t riff = bytes + 36;
    memcpy(h + 4, &riff, 4); memcpy(h + 40, &bytes, 4);
    fseek(wav, 0, SEEK_SET); fwrite(h, 1, 44, wav); fclose(wav); wav = NULL;
    printf("demo: %.1f s written, peak %.0f/32768\n", wav_frames / 44100.0, peak_abs);
}

int main(int argc, char **argv)
{
    make_samples();
    test_dub_and_loop();
    test_per_hit_decay();
    test_pad_edge_fades();
    test_transport_cache();
    test_cache_control_invalidation();
    test_scrub();
    test_speed();
    test_effects();
    test_length_change();
    test_saved_cassettes();
    test_cassette_pad_settings();
    test_sample_page();
    test_cassette_art();
    test_shuttle_and_ui();
    test_micro_loop();
    test_micro_loop_position_control();
    test_bias_synth();
    test_synth_retrigger_smooth();
    test_instrument_selection();
    test_bias_reference_sound();
    test_synth_hall_and_shimmer();
    test_capstan_drag();
    printf("%d checks, %d failures\n", checks, failures);
    if (argc > 2) demo(argv[1], argv[2]);
    return failures ? 1 : 0;
}
