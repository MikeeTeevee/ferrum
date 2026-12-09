/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#ifndef TAPE_CASSETTE_GUARD
#define TAPE_CASSETTE_GUARD
#include <stdint.h>

/* Animated cassette. Drawn into a 128x64 1-bit canvas, then scaled 2x onto the
 * 240x240 RGB565 LCD with a colour per region. */
enum { CASSETTE_W = 128, CASSETTE_H = 64, CASSETTE_BYTES = CASSETTE_W * CASSETTE_H / 8,
       CASSETTE_LCD_Y = 4, CASSETTE_LCD_H = CASSETTE_H * 2 };

struct cassette {
    int32_t vel_q16;              /* tape speed: Q16, 1.0 = play, negative = reverse */
    uint8_t freak_u8;             /* 0..255 freak out amount */
    uint16_t progress_permille;   /* 0..1000 position in the loop */
    uint16_t anim_angle_q8;
    uint8_t glitch_frames;
    uint8_t fb[CASSETTE_BYTES];
};

/* Advance the animation one frame and redraw the canvas. */
void cassette_render(struct cassette *c);
/* RGB565 for an LCD pixel inside the cassette area (lx 0..239, ly 0..CASSETTE_LCD_H-1). */
uint16_t cassette_lcd_pixel(const struct cassette *c, unsigned lx, unsigned ly);
#endif
