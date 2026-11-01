/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include "tape_ui.h"
#include <string.h>

enum {
    BACK = 0x0000, TEXT = 0xef5d, DIM = 0x738e, TRACK = 0x2104, FILLED = 0x2965,
    ACCENT = 0x07ff, AMBER = 0xfd20, RED = 0xf800, GREEN = 0x07e0, WHITE = 0xffff
};
static const uint16_t pad_color[TAPE_PADS] = {
    0xf800, 0xfd20, 0xffe0, 0x07e0, 0x07ff, 0x041f, 0xa81f, 0xf81f
};
/* Shuttle speeds in tenths of play speed for keys away from the centre key. */
static const uint8_t ff_tenths[13] = { 12, 15, 20, 25, 30, 40, 50, 60, 70, 80, 100, 120, 160 };
static const uint8_t rew_tenths[13] = { 5, 10, 15, 20, 30, 40, 50, 60, 70, 80, 100, 120, 160 };

int32_t tape_shuttle_speed(unsigned key)
{
    if (key == TAPE_SHUTTLE_CENTER) return 65536;
    if (key > TAPE_SHUTTLE_CENTER && key < TAPE_KEYS)
        return (int32_t)ff_tenths[key - TAPE_SHUTTLE_CENTER - 1] * 6554;
    if (key < TAPE_SHUTTLE_CENTER)
        return -(int32_t)rew_tenths[TAPE_SHUTTLE_CENTER - key - 1] * 6554;
    return 65536;
}

void tape_ui_init(struct tape_ui *ui, struct tape *tape)
{
    memset(ui, 0, sizeof *ui);
    ui->tape = tape;
    ui->scrub_key = -1;
    ui->shuttle_key = 0xff;
    ui->transport = TAPE_STOP;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static void step8(volatile uint8_t *v, int detents) { *v = (uint8_t)clampi(*v + detents * 4, 0, 255); }
static void step8_pad(uint8_t *v, int detents) { *v = (uint8_t)clampi(*v + detents * 4, 0, 255); }

static void encoders(struct tape_ui *ui, const struct tape_controls *c)
{
    struct tape *t = ui->tape;
    t->bend = (int16_t)clampi(t->bend + c->encoders[6] * 40, -1000, 1000);
    struct tape_pad *p = &t->pad[ui->sel_pad];
    switch (ui->page) {
    case PAGE_TAPE:
    case PAGE_SHUTTLE:
        if (c->encoders[0]) tape_set_seconds(t, (unsigned)clampi((int)tape_seconds(t) + c->encoders[0],
                                                              TAPE_MIN_SECONDS, TAPE_MAX_SECONDS));
        break;
    case PAGE_PADFX:
        step8_pad(&p->level, c->encoders[0]);
        step8_pad(&p->reverb, c->encoders[1]);
        step8_pad(&p->delay, c->encoders[2]);
        t->delay_ms = (uint16_t)clampi((int)t->delay_ms + c->encoders[3] * 10, 30, 740);
        step8(&t->delay_feedback, c->encoders[4]);
        step8(&t->reverb_size, c->encoders[5]);
        break;
    case PAGE_TAPEFX:
        step8(&t->wow, c->encoders[0]);
        step8(&t->flutter, c->encoders[1]);
        step8(&t->wobble, c->encoders[2]);
        step8(&t->hiss, c->encoders[3]);
        step8(&t->decay, c->encoders[4]);
        break;
    }
}

void tape_ui_update(struct tape_ui *ui, const struct tape_controls *c, uint32_t now)
{
    struct tape *t = ui->tape;
    uint32_t pressed = c->buttons & ~ui->prev_buttons;
    uint32_t keys_down = c->keys & ~ui->prev_keys;
    unsigned page = ui->page;

    if (pressed & (1U << BTN_HOME)) page = PAGE_TAPE;
    if (pressed & (1U << BTN_ARP)) page = PAGE_SHUTTLE;
    if (pressed & (1U << BTN_FX)) page = PAGE_PADFX;
    if (pressed & (1U << BTN_EDIT)) page = PAGE_TAPEFX;
    ui->page = (uint8_t)page;

    if (pressed & (1U << BTN_PLAY)) ui->transport = ui->transport == TAPE_PLAY ? TAPE_STOP : TAPE_PLAY;
    if (pressed & (1U << BTN_REC)) t->rec = !t->rec;
    int rew = (c->buttons >> BTN_OCT_DOWN) & 1U, ff = (c->buttons >> BTN_OCT_UP) & 1U;
    if (rew && ff) t->bend = 0;
    tape_set_motion(t, rew && !ff ? TAPE_REW : ff && !rew ? TAPE_FF : (enum tape_motion)ui->transport);

    /* Hold SAVE to wipe the tape. */
    if (pressed & (1U << BTN_SAVE)) { ui->save_down_at = now; ui->save_cleared = 0; }
    if ((c->buttons >> BTN_SAVE) & 1U) {
        if (!ui->save_cleared && now - ui->save_down_at >= 1200U) { tape_clear(t); ui->save_cleared = 1; }
    }

    if (page == PAGE_SHUTTLE) {
        if (keys_down) {
            unsigned k = 31U - (unsigned)__builtin_clz(keys_down);
            ui->shuttle_key = (uint8_t)k;
        }
        if (ui->shuttle_key >= TAPE_KEYS || !((c->keys >> ui->shuttle_key) & 1U))
            ui->shuttle_key = c->keys ? (uint8_t)(31U - (unsigned)__builtin_clz(c->keys)) : 0xff;
        if (ui->shuttle_key < TAPE_KEYS) tape_key_speed(t, 1, tape_shuttle_speed(ui->shuttle_key));
        else tape_key_speed(t, 0, 0);
        tape_scrub(t, -1);
    } else {
        tape_key_speed(t, 0, 0);
        int scrub_held = (c->buttons >> BTN_SCL) & 1U;
        int scrub_pad = -1;
        for (unsigned p = 0; p < TAPE_PADS; ++p) {
            if (!((c->keys >> p) & 1U)) continue;
            if (scrub_held) scrub_pad = (int)p;
            else if ((keys_down >> p) & 1U) { ui->sel_pad = (uint8_t)p; tape_trigger(t, p, 100); }
        }
        if (scrub_pad >= 0) ui->sel_pad = (uint8_t)scrub_pad;
        tape_scrub(t, scrub_pad);
    }
    encoders(ui, c);
    t->freak = (uint8_t)(c->knob > 1023 ? 255 : c->knob >> 2);
    ui->prev_keys = c->keys;
    ui->prev_buttons = c->buttons;
}

void tape_ui_frame(struct tape_ui *ui)
{
    const struct tape *t = ui->tape;
    ui->cass.vel_q16 = t->speed_q16;
    ui->cass.freak_u8 = t->freak;
    ui->cass.progress_permille = (uint16_t)tape_progress_permille(t);
    cassette_render(&ui->cass);
    ui->marker_count = tape_markers(t, ui->marker_pos, ui->marker_pad, TAPE_MAX_HITS);
}

uint32_t tape_ui_leds(const struct tape_ui *ui)
{
    uint32_t leds = 0;
    if (ui->transport == TAPE_PLAY) leds |= 1U << BTN_PLAY;
    if (ui->tape->rec) leds |= 1U << BTN_REC;
    static const uint8_t page_button[PAGE_COUNT] = { BTN_HOME, BTN_ARP, BTN_FX, BTN_EDIT };
    leds |= 1U << page_button[ui->page];
    return leds;
}

/* ---- painting: every call composes only the rows of the current band ---- */
/* 5x7 glyphs, bit 0 at the top: digits, then A-Z. Same set as the reference. */
static const uint8_t font[36][5] = {
    {0x3e, 0x51, 0x49, 0x45, 0x3e}, {0, 0x42, 0x7f, 0x40, 0},       {0x42, 0x61, 0x51, 0x49, 0x46},
    {0x21, 0x41, 0x45, 0x4b, 0x31}, {0x18, 0x14, 0x12, 0x7f, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
    {0x3c, 0x4a, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03}, {0x36, 0x49, 0x49, 0x49, 0x36},
    {0x06, 0x49, 0x49, 0x29, 0x1e}, {0x7e, 0x11, 0x11, 0x11, 0x7e}, {0x7f, 0x49, 0x49, 0x49, 0x36},
    {0x3e, 0x41, 0x41, 0x41, 0x22}, {0x7f, 0x41, 0x41, 0x22, 0x1c}, {0x7f, 0x49, 0x49, 0x49, 0x41},
    {0x7f, 0x09, 0x09, 0x09, 0x01}, {0x3e, 0x41, 0x49, 0x49, 0x7a}, {0x7f, 0x08, 0x08, 0x08, 0x7f},
    {0, 0x41, 0x7f, 0x41, 0},       {0x20, 0x40, 0x41, 0x3f, 0x01}, {0x7f, 0x08, 0x14, 0x22, 0x41},
    {0x7f, 0x40, 0x40, 0x40, 0x40}, {0x7f, 0x02, 0x0c, 0x02, 0x7f}, {0x7f, 0x04, 0x08, 0x10, 0x7f},
    {0x3e, 0x41, 0x41, 0x41, 0x3e}, {0x7f, 0x09, 0x09, 0x09, 0x06}, {0x3e, 0x41, 0x51, 0x21, 0x5e},
    {0x7f, 0x09, 0x19, 0x29, 0x46}, {0x46, 0x49, 0x49, 0x49, 0x31}, {0x01, 0x01, 0x7f, 0x01, 0x01},
    {0x3f, 0x40, 0x40, 0x40, 0x3f}, {0x1f, 0x20, 0x40, 0x20, 0x1f}, {0x3f, 0x40, 0x38, 0x40, 0x3f},
    {0x63, 0x14, 0x08, 0x14, 0x63}, {0x07, 0x08, 0x70, 0x08, 0x07}, {0x61, 0x51, 0x49, 0x45, 0x43}};
static const uint8_t punct[][6] = {
    {'-', 8, 8, 8, 8, 8}, {'/', 0x60, 0x18, 6, 1, 0}, {'+', 8, 8, 0x3e, 8, 8},
    {'.', 0, 0x60, 0x60, 0, 0}, {':', 0, 0x36, 0x36, 0, 0}, {'=', 0x14, 0x14, 0x14, 0x14, 0x14}
};
static struct { unsigned y0, rows; uint16_t *px; } band;

static void fill(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t color)
{
    unsigned y1 = y + h < band.y0 + band.rows ? y + h : band.y0 + band.rows;
    unsigned x1 = x + w < TAPE_UI_W ? x + w : TAPE_UI_W;
    for (unsigned row = y > band.y0 ? y : band.y0; row < y1; ++row)
        for (unsigned col = x; col < x1; ++col)
            band.px[(row - band.y0) * TAPE_UI_W + col] = color;
}
static void text(unsigned x, unsigned y, const char *s, unsigned scale, uint16_t color)
{
    unsigned h = 7 * scale;
    if (y >= band.y0 + band.rows || y + h <= band.y0) return;
    for (; *s && x + 6 * scale <= TAPE_UI_W; ++s, x += 6 * scale) {
        static const uint8_t blank[5] = {0};
        const uint8_t *shape = blank;
        char ch = *s >= 'a' && *s <= 'z' ? (char)(*s - 32) : *s;
        if (ch >= '0' && ch <= '9') shape = font[ch - '0'];
        else if (ch >= 'A' && ch <= 'Z') shape = font[10 + ch - 'A'];
        else for (unsigned i = 0; i < sizeof punct / sizeof punct[0]; ++i)
            if (punct[i][0] == (uint8_t)ch) { shape = punct[i] + 1; break; }
        for (unsigned row = y > band.y0 ? y : band.y0; row < y + h && row < band.y0 + band.rows; ++row) {
            unsigned mask = 1U << ((row - y) / scale);
            for (unsigned col = 0; col < 5 * scale; ++col)
                if (shape[col / scale] & mask) band.px[(row - band.y0) * TAPE_UI_W + x + col] = color;
        }
    }
}
static char *put_str(char *d, const char *s) { while (*s) *d++ = *s++; return d; }
static char *put_u(char *d, unsigned v, unsigned digits)
{
    for (unsigned i = digits; i--;) { d[i] = (char)('0' + v % 10); v /= 10; }
    return d + digits;
}
static char *put_fixed(char *d, int value, unsigned scale_digits, unsigned int_digits)
{
    unsigned div = scale_digits == 2 ? 100 : 10, mag = (unsigned)(value < 0 ? -value : value);
    *d++ = value < 0 ? '-' : '+';
    d = put_u(d, mag / div, int_digits);
    *d++ = '.';
    return put_u(d, mag % div, scale_digits);
}

void tape_ui_paint(const struct tape_ui *ui, unsigned y0, unsigned rows, uint16_t *pixels)
{
    const struct tape *t = ui->tape;
    band.y0 = y0; band.rows = rows; band.px = pixels;
    fill(0, y0, TAPE_UI_W, rows, BACK);

    for (unsigned row = y0; row < y0 + rows; ++row) {
        if (row < CASSETTE_LCD_Y || row >= CASSETTE_LCD_Y + CASSETTE_LCD_H) continue;
        for (unsigned x = 0; x < TAPE_UI_W; ++x)
            pixels[(row - y0) * TAPE_UI_W + x] =
                cassette_lcd_pixel(&ui->cass, x, row - CASSETTE_LCD_Y);
    }

    char line[32], *d;
    unsigned seconds = tape_seconds(t);
    unsigned tenths = (unsigned)((uint64_t)t->pos * 10U / TAPE_RATE);
    d = put_u(line, tenths / 10, 2); *d++ = '.'; d = put_u(d, tenths % 10, 1);
    d = put_str(d, "/"); d = put_u(d, seconds, 2); d = put_str(d, "S"); *d = 0;
    text(6, 140, line, 2, TEXT);
    const char *state = t->motion == TAPE_PLAY ? "PLAY" : t->motion == TAPE_FF ? "FF" :
                        t->motion == TAPE_REW ? "REW" : "STOP";
    if (t->key_active) state = t->key_speed_q16 < 0 ? "REW" : t->key_speed_q16 > 65536 ? "FF" : "PLAY";
    text(114, 140, state, 2, t->speed_q16 ? GREEN : DIM);
    if (t->rec) text(170, 140, "REC", 2, RED);
    for (unsigned i = 0; i < PAGE_COUNT; ++i) fill(210 + i * 8, 144, 6, 6, i == ui->page ? ACCENT : TRACK);

    /* Progress bar: elapsed fill, dubbed hits, playhead. */
    const unsigned bx = 12, bw = 216, by = 160, bh = 14;
    unsigned head = (unsigned)((uint64_t)tape_progress_permille(t) * (bw - 3) / 1000);
    fill(bx, by, bw, bh, TRACK);
    fill(bx, by, head, bh, FILLED);
    for (unsigned i = 0; i < ui->marker_count; ++i)
        fill(bx + 1 + (unsigned)((uint32_t)ui->marker_pos[i] * (bw - 4) / 1000), by + 1, 2, bh - 2,
             pad_color[ui->marker_pad[i] & 7U]);
    fill(bx + head, by - 3, 3, bh + 6, WHITE);

    d = put_str(line, "SPD ");
    d = put_fixed(d, (int)(((int64_t)t->speed_q16 * 100) / 65536), 2, 1);
    d = put_str(d, "X BND ");
    d = put_fixed(d, t->bend * 7 / 100, 1, 1); *d = 0;
    text(6, 182, line, 2, TEXT);

    text(12, 203, "FREAK", 1, DIM);
    fill(48, 201, 180, 10, TRACK);
    fill(48, 201, (unsigned)t->freak * 180U / 255U, 10, t->freak > 170 ? RED : AMBER);

    const char *hint = "";
    const struct tape_pad *p = &t->pad[ui->sel_pad];
    switch (ui->page) {
    case PAGE_TAPE:
        d = put_str(line, "LOOP "); d = put_u(d, seconds, 2); d = put_str(d, "S PAD ");
        d = put_u(d, ui->sel_pad + 1U, 1); *d = 0;
        hint = "K1-8 PADS SCL+PAD SCRUB E0 LEN E6 BEND";
        break;
    case PAGE_SHUTTLE:
        d = put_str(line, "SHUTTLE ");
        if (ui->shuttle_key < TAPE_KEYS)
            d = put_fixed(d, (int)(((int64_t)tape_shuttle_speed(ui->shuttle_key) * 10) / 65536), 1, 2);
        *d = 0;
        hint = "LOW=REW MID=PLAY HIGH=FF  E6 BEND";
        break;
    case PAGE_PADFX:
        d = put_str(line, "P"); d = put_u(d, ui->sel_pad + 1U, 1);
        d = put_str(d, " L"); d = put_u(d, p->level, 3);
        d = put_str(d, " R"); d = put_u(d, p->reverb, 3);
        d = put_str(d, " D"); d = put_u(d, p->delay, 3); *d = 0;
        hint = "E0 LVL E1 RVB E2 DLY E3 TIME E4 FB E5 SZ";
        break;
    default:
        d = put_str(line, "WOW "); d = put_u(d, t->wow, 3);
        d = put_str(d, " FLUT "); d = put_u(d, t->flutter, 3); *d = 0;
        hint = "";
        break;
    }
    text(6, 214, line, 2, ACCENT);
    if (ui->page == PAGE_TAPEFX) {
        d = put_str(line, "WOB "); d = put_u(d, t->wobble, 3);
        d = put_str(d, " HISS "); d = put_u(d, t->hiss, 3);
        d = put_str(d, " DECAY "); d = put_u(d, t->decay, 3); *d = 0;
        text(6, 231, line, 1, DIM);
    } else {
        text(6, 231, hint, 1, DIM);
    }
}
