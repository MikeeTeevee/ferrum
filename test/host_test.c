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
    bind_pad(0, kick, 16000); bind_pad(1, hat, 3000); bind_pad(2, bleep, 8000);
    tp.wow = tp.flutter = tp.wobble = tp.hiss = 0;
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
    CHECK(abs((int)tape_progress_permille(&tp) - (int)(1000 * (hit_at + 0.5) / 5)) < 15, "progress %u",
          tape_progress_permille(&tp));
    uint16_t pm[4]; uint8_t pd[4];
    CHECK(tape_markers(&tp, pm, pd, 4) == 1 && abs((int)pm[0] - (int)(1000 * hit_at / 5)) < 15 && pd[0] == 0,
          "marker at %u", pm[0]);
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
    CHECK(tp.length == 60U * TAPE_RATE, "max 60 s, got %u", tp.length);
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
    c.buttons = 1U << BTN_SAVE; tape_ui_update(&ui, &c, 1000);
    tape_ui_update(&ui, &c, 2300);
    run(0.02);
    CHECK(tp.nhits == 0, "long SAVE clears the tape");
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
    test_scrub();
    test_speed();
    test_effects();
    test_length_change();
    test_shuttle_and_ui();
    printf("%d checks, %d failures\n", checks, failures);
    if (argc > 2) demo(argv[1], argv[2]);
    return failures ? 1 : 0;
}
