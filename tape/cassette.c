/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include "cassette.h"
#include <string.h>

#define OLED_WIDTH CASSETTE_W
#define OLED_HEIGHT CASSETTE_H
#define OLED_BUF_SIZE CASSETTE_BYTES
#define RGB(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

/* Phase 0..255 to -127..127 */
static int fast_sin8(uint8_t phase)
{
    int h = (phase & 0x7f) * 2;
    int v = (h * (256 - h)) >> 8;
    v = v > 127 ? 127 : v;
    return (phase & 0x80) ? -v : v;
}
static int fast_cos8(uint8_t phase) { return fast_sin8((uint8_t)(phase + 64)); }

static inline void oled_px(uint8_t *fb, int x, int y)
{
    if ((unsigned)x >= OLED_WIDTH || (unsigned)y >= OLED_HEIGHT) return;
    fb[x + ((y >> 3) << 7)] |= (uint8_t)(1u << (y & 7));
}
static inline int oled_get(const uint8_t *fb, int x, int y)
{
    return (fb[x + ((y >> 3) << 7)] >> (y & 7)) & 1;
}
static void oled_line(uint8_t *fb, int x0, int y0, int x1, int y1)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        oled_px(fb, x0, y0);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}
static void oled_circle(uint8_t *fb, int cx, int cy, int r)
{
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        oled_px(fb, cx + x, cy + y); oled_px(fb, cx - x, cy + y);
        oled_px(fb, cx + x, cy - y); oled_px(fb, cx - x, cy - y);
        oled_px(fb, cx + y, cy + x); oled_px(fb, cx - y, cy + x);
        oled_px(fb, cx + y, cy - x); oled_px(fb, cx - y, cy - x);
        ++y;
        if (err < 0) err += 2 * y + 1; else { --x; err += 2 * (y - x) + 1; }
    }
}

/* Helper: Clear a pixel (0 = black) inside the 1024-byte SSD1306 buffer */
static inline void oled_clr_px(uint8_t *fb, int x, int y)
{
    if ((unsigned)x >= OLED_WIDTH || (unsigned)y >= OLED_HEIGHT) return;
    fb[x + ((y >> 3) << 7)] &= (uint8_t)~(1u << (y & 7));
}
static inline void oled_set_px(uint8_t *fb, int x, int y, uint8_t val)
{
    if (val) oled_px(fb, x, y);
    else     oled_clr_px(fb, x, y);
}
static void oled_fill_rect(uint8_t *fb, int x0, int y0, int w, int h, uint8_t val)
{
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++)
            oled_set_px(fb, x, y, val);
}
static void oled_fill_circle(uint8_t *fb, int cx, int cy, int r, uint8_t val)
{
    int r2 = r * r;
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++)
            if (x * x + y * y <= r2) oled_set_px(fb, cx + x, cy + y, val);
}
static void draw_plus_screw(uint8_t *fb, int cx, int cy)
{
    oled_px(fb, cx, cy);
    oled_px(fb, cx - 1, cy); oled_px(fb, cx + 1, cy);
    oled_px(fb, cx, cy - 1); oled_px(fb, cx, cy + 1);
}

/* Ordered 1-bit dithering to represent the 6 retro color stripes on monochrome OLED */
static inline uint8_t retro_stripe_dither(int x, int y, int band)
{
    switch (band) {
        case 0: return 1;                                         /* Solid White Header */
        case 1: return (((x + y) & 1) == 0) || ((x & 1) == 0);    /* 75% Dense Red      */
        case 2: return ((x + y) & 1) == 0;                        /* 50% Checker Orange */
        case 3: return (y & 1) == 0;                              /* Scanline Cream     */
        case 4: return ((x & 1) == 0) && ((y & 1) == 0);          /* 25% Sparse Mint    */
        default: return ((x + (y >> 1)) & 1) == 0;                /* Brick Teal         */
    }
}

/* Tape pack: the supply reel shrinks and the take-up reel grows as the loop plays. */
static void draw_retro_pixel_reel(uint8_t *fb, int cx, int cy, uint8_t phase, int pack)
{
    oled_circle(fb, cx, cy, 6);
    oled_fill_circle(fb, cx, cy, 4, 1);
    oled_fill_circle(fb, cx, cy, 2, 0);
    if (pack > 0) oled_circle(fb, cx, cy, 6 + pack);

    /* Carve 4 rotating drive teeth (spaced by 64 phase units = 90 degrees) */
    for (int i = 0; i < 4; i++) {
        uint8_t a = (uint8_t)(phase + (i << 6));
        int c = fast_cos8(a);
        int s = fast_sin8(a);

        oled_clr_px(fb, cx + ((c * 4) >> 7), cy + ((s * 4) >> 7));
        oled_clr_px(fb, cx + ((c * 6) >> 7), cy + ((s * 6) >> 7));
    }
}

static int label_band(int y)
{
    if (y < 17) return 0;
    if (y < 22) return 1;
    if (y < 27) return 2;
    if (y < 32) return 3;
    if (y < 37) return 4;
    return 5;
}

void cassette_render(struct cassette *eng)
{
    uint8_t *oled_fb = eng->fb;
    memset(oled_fb, 0, OLED_BUF_SIZE);

    int32_t vel   = eng->vel_q16;
    uint8_t freak = eng->freak_u8;

    /* 1.0x tape speed turns the reels two phase units per frame. */
    int32_t turn = vel >> 7;
    turn = turn > 5120 ? 5120 : turn < -5120 ? -5120 : turn;
    eng->anim_angle_q8  = (uint16_t)(eng->anim_angle_q8 + turn);
    eng->anim_spool_q16 = (uint16_t)(eng->anim_spool_q16 + (int16_t)(vel >> 9));
    uint8_t phase = (uint8_t)(eng->anim_angle_q8 >> 8);

    /* 1. Chunky Outer Cassette Shell (x: 12..115, y: 2..61) with Stepped Corners */
    for (int y = 2; y <= 61; y++) {
        for (int x = 12; x <= 115; x++) {
            int dx = (x - 12 < 115 - x) ? (x - 12) : (115 - x);
            int dy = (y - 2  < 61 - y)  ? (y - 2)  : (61 - y);
            if (dx + dy < 3) continue;
            if (x <= 13 || x >= 114 || y <= 3 || y >= 60 || (dx + dy == 3)) {
                oled_px(oled_fb, x, y);
            }
        }
    }

    /* 2. Four '+' Corner Screws */
    draw_plus_screw(oled_fb, 18, 8);
    draw_plus_screw(oled_fb, 109, 8);
    draw_plus_screw(oled_fb, 18, 54);
    draw_plus_screw(oled_fb, 109, 54);

    /* 3. Multi-Band Dithered Retro Label (x: 20..107, y: 9..44) */
    for (int y = 9; y <= 44; y++) {
        int band = label_band(y);

        /* Horizontal scanline tear offset during Freak Out */
        int tear_x = 0;
        if (freak > 40 && (((y + (phase >> 2)) & 0x07) == 0)) {
            tear_x = (fast_sin8((uint8_t)(y * 19 + phase * 5)) * (freak >> 4)) >> 7;
        }

        for (int x = 20; x <= 107; x++) {
            int dx = (x - 20 < 107 - x) ? (x - 20) : (107 - x);
            int dy = (y - 9  < 44 - y)  ? (y - 9)  : (44 - y);
            if (dx + dy < 2) continue;

            if (retro_stripe_dither(x, y, band)) {
                oled_px(oled_fb, x + tear_x, y);
            }
        }
    }

    /* Black horizontal line inside top white label header */
    oled_fill_rect(oled_fb, 36, 13, 56, 2, 0);

    /* 4. Center Stadium Pill Window (x: 32..95, y: 19..37) */
    oled_fill_rect(oled_fb, 41, 19, 46, 19, 0);
    oled_fill_circle(oled_fb, 41, 28, 9, 0);
    oled_fill_circle(oled_fb, 86, 28, 9, 0);
    oled_line(oled_fb, 41, 19, 86, 19);
    oled_line(oled_fb, 41, 37, 86, 37);

    /* 5. Center Tape Window Block with Shifting Spool Edge */
    oled_fill_rect(oled_fb, 57, 22, 13, 13, 1);
    int split_x = 57 + ((eng->anim_spool_q16 * 10) >> 16);
    for (int y = 22; y < 35; y++) {
        int slant = (y - 22) >> 2;
        oled_clr_px(oled_fb, split_x + slant, y);
        oled_clr_px(oled_fb, split_x + slant + 1, y);
    }

    /* 6. Left & Right Toothed Pixel Reels */
    int p = eng->progress_permille > 1000 ? 1000 : eng->progress_permille;
    draw_retro_pixel_reel(oled_fb, 43, 28, phase, (3 * (1000 - p) + 500) / 1000);
    uint8_t right_phase = (freak > 90) ? (uint8_t)(-phase) : phase;
    draw_retro_pixel_reel(oled_fb, 84, 28, right_phase, (3 * p + 500) / 1000);

    /* 7. Bottom Trapezoid Shield with 4 Capstan/Guide Pin Holes */
    for (int y = 47; y <= 60; y++) {
        int spread = (y - 47) >> 1;
        int xL = 33 - spread;
        int xR = 94 + spread;
        for (int x = xL + 2; x < xR - 1; x++) oled_clr_px(oled_fb, x, y);
        oled_px(oled_fb, xL, y); oled_px(oled_fb, xL + 1, y);
        oled_px(oled_fb, xR, y); oled_px(oled_fb, xR - 1, y);
    }
    oled_fill_rect(oled_fb, 33, 47, 62, 2, 1);
    oled_fill_rect(oled_fb, 27, 59, 74, 2, 1);

    /* Four bottom holes matching the pixel art reference */
    oled_fill_circle(oled_fb, 36, 55, 1, 1);
    oled_fill_circle(oled_fb, 91, 55, 1, 1);
    oled_fill_circle(oled_fb, 44, 54, 2, 1);
    oled_fill_circle(oled_fb, 83, 54, 2, 1);

    /* Marching magnetic tape dots between the inner capstans */
    uint8_t dash = (phase >> 2) & 0x03;
    for (int x = 49; x <= 78; x++) {
        if (((x - dash) & 0x03) != 0) oled_px(oled_fb, x, 55);
    }
}

uint16_t cassette_lcd_pixel(const struct cassette *c, unsigned lx, unsigned ly)
{
    static const uint16_t band_color[6] = {
        RGB(255, 255, 255), RGB(216, 64, 44), RGB(240, 138, 36),
        RGB(240, 230, 200), RGB(124, 216, 176), RGB(31, 138, 138)
    };
    int x = (int)((lx + 8) >> 1), y = (int)(ly >> 1);
    if (x >= CASSETTE_W || y >= CASSETTE_H || !oled_get(c->fb, x, y)) return 0x0000;
    if (y >= 47) return RGB(170, 170, 176);
    if (x >= 32 && x <= 95 && y >= 19 && y <= 37) return RGB(214, 224, 236);
    if (x >= 20 && x <= 107 && y >= 9 && y <= 44) return band_color[label_band(y)];
    return RGB(240, 230, 200);
}
