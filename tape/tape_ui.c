/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include "tape_ui.h"
#include <string.h>

enum {
    BACK = 0x0000, TEXT = 0xef5d, DIM = 0x738e, TRACK = 0x2104, FILLED = 0x2965,
    ACCENT = 0xbf6c, AMBER = 0xd1fc, RED = 0xf800, GREEN = 0xbf6c, WHITE = 0xffff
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
    ui->bpm = 120;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static void step8(volatile uint8_t *v, int detents) { *v = (uint8_t)clampi(*v + detents * 4, 0, 255); }
static void step8_pad(uint8_t *v, int detents) { *v = (uint8_t)clampi(*v + detents * 4, 0, 255); }

static void encoders(struct tape_ui *ui, const struct tape_controls *c)
{
    struct tape *t = ui->tape;
    int invalidate_cache = 0;
    t->bend = (int16_t)clampi(t->bend + c->encoders[6] * 40, -1000, 1000);
    struct tape_pad *p = &t->pad[ui->sel_pad];
    switch (ui->page) {
    case PAGE_TAPE:
    case PAGE_SHUTTLE:
        if (c->encoders[0]) tape_set_seconds(t, (unsigned)clampi((int)tape_seconds(t) + c->encoders[0],
                                                              TAPE_MIN_SECONDS, TAPE_MAX_SECONDS));
        if (t->grain_enabled) {
            t->grain_seek_ticks += (uint32_t)c->encoders[1];
            if (c->encoders[2]) tape_set_grain_ms(t, (unsigned)clampi((int)t->grain_ms + c->encoders[2] * 25,
                                                                      TAPE_GRAIN_MIN_MS, TAPE_GRAIN_MAX_MS));
            if (c->encoders[3] % 2) t->grain_frozen = !t->grain_frozen;
        } else {
            if (c->encoders[1]) ui->bpm = (uint16_t)clampi((int)ui->bpm + c->encoders[1], 40, 240);
            if (c->encoders[2]) tape_set_grain_ms(t, (unsigned)clampi((int)t->grain_ms + c->encoders[2] * 25,
                                                                      TAPE_GRAIN_MIN_MS, TAPE_GRAIN_MAX_MS));
            if (c->encoders[3] % 2) ui->beat_grid = !ui->beat_grid;
        }
        break;
    case PAGE_PADFX:
        step8_pad(&p->level, c->encoders[0]);
        step8_pad(&p->reverb, c->encoders[1]);
        step8_pad(&p->delay, c->encoders[2]);
        t->delay_ms = (uint16_t)clampi((int)t->delay_ms + c->encoders[3] * 10, 30, 740);
        step8(&t->delay_feedback, c->encoders[4]);
        step8(&t->reverb_size, c->encoders[5]);
        for (unsigned i = 0; i < 6; ++i)
            if (c->encoders[i]) invalidate_cache = 1;
        break;
    case PAGE_TAPEFX:
        step8(&t->wow, c->encoders[0]);
        step8(&t->flutter, c->encoders[1]);
        step8(&t->wobble, c->encoders[2]);
        step8(&t->hiss, c->encoders[3]);
        step8(&t->decay, c->encoders[4]);
        if (c->encoders[3] || c->encoders[4]) invalidate_cache = 1;
        break;
    case PAGE_SAMPLES:
        ui->sel_pad = (uint8_t)clampi(ui->sel_pad + c->encoders[0], 0, TAPE_PADS - 1);
        p = &t->pad[ui->sel_pad];
        step8_pad(&p->level, c->encoders[1]);
        step8_pad(&p->reverb, c->encoders[2]);
        step8_pad(&p->delay, c->encoders[3]);
        p->pitch = (int8_t)clampi(p->pitch + c->encoders[4], -12, 12);
        for (unsigned i = 1; i < 5; ++i)
            if (c->encoders[i]) invalidate_cache = 1;
        break;
    case PAGE_SAVE:
        ui->slot_sel =  (uint8_t)clampi(ui->slot_sel + c->encoders[0], 0, TAPE_SAVE_SLOTS - 1);
        break;
    case PAGE_SYNTH:
        ui->synth_bank = (uint8_t)clampi((int)ui->synth_bank + c->encoders[5], 0, 2);
        if (ui->synth_bank == 0) {
            t->synth_ratio = (uint8_t)clampi((int)t->synth_ratio + c->encoders[0], 0, 4);
            step8(&t->synth_flux, c->encoders[1]);
            step8(&t->synth_detune, c->encoders[2]);
            step8(&t->synth_attack, c->encoders[3]);
            step8(&t->synth_release, c->encoders[4]);
        } else if (ui->synth_bank == 1) {
            step8(&t->synth_drive, c->encoders[0]);
            step8(&t->synth_lag, c->encoders[1]);
            step8(&t->synth_tone, c->encoders[2]);
            step8(&t->synth_resonance, c->encoders[3]);
        } else {
            step8(&t->synth_gap, c->encoders[0]);
            step8(&t->synth_feedback, c->encoders[1]);
            if (c->encoders[2] % 2) t->synth_capstan_drag = !t->synth_capstan_drag;
            step8(&t->synth_reverb, c->encoders[3]);
            step8(&t->synth_shimmer, c->encoders[4]);
        }
        break;
    }
    if (invalidate_cache) tape_cache_invalidate(t);
}

void tape_ui_update(struct tape_ui *ui, const struct tape_controls *c, uint32_t now)
{
    struct tape *t = ui->tape;
    uint32_t pressed = c->buttons & ~ui->prev_buttons;
    uint32_t released = ui->prev_buttons & ~c->buttons;
    uint32_t keys_down = c->keys & ~ui->prev_keys;
    unsigned page = ui->page;

    if (pressed & (1U << BTN_HOME)) page = PAGE_TAPE;
    if (pressed & (1U << BTN_ARP)) page = PAGE_SHUTTLE;
    if (pressed & (1U << BTN_FX)) page = PAGE_PADFX;
    if (pressed & (1U << BTN_EDIT)) page = PAGE_TAPEFX;
    if (pressed & (1U << BTN_GLO)) page = PAGE_SAMPLES;
    if (pressed & (1U << BTN_ENV)) { page = PAGE_SYNTH; ui->synth_selected = 1; }
    if (pressed & (1U << BTN_LFO)) ui->synth_selected = !ui->synth_selected;
    if (pressed & (1U << BTN_SEQ)) t->grain_enabled = !t->grain_enabled;
    if (pressed & (1U << BTN_SAVE)) {
        if (page != PAGE_SAVE) {
            page = PAGE_SAVE;
            ui->save_entry = 1;
        } else {
            ui->save_entry = 0;
        }
        ui->save_down_at = now;
        ui->save_cleared = 0;
    }
    ui->page = (uint8_t)page;
    int play_synth = ui->synth_selected && page != PAGE_SHUTTLE && page != PAGE_SAVE &&
                     !((c->buttons >> BTN_SCL) & 1U);
    t->synth_keys = play_synth ? c->keys & ((1U << TAPE_SYNTH_NOTES) - 1U) : 0;

    if (pressed & (1U << BTN_PLAY)) {
        if (page == PAGE_SAVE) {
            if (tape_slot_load(t, ui->slot_sel) == 0) ui->transport = TAPE_STOP;
        } else {
            ui->transport = ui->transport == TAPE_PLAY ? TAPE_STOP : TAPE_PLAY;
        }
    }
    if ((pressed & (1U << BTN_REC)) && page != PAGE_SAVE) t->rec = !t->rec;
    int rew = (c->buttons >> BTN_OCT_DOWN) & 1U, ff = (c->buttons >> BTN_OCT_UP) & 1U;
    if (play_synth) {
        /* Synth mode: OCT-/OCT+ shift the keys; both together return to the home octave. */
        unsigned octs = pressed & ((1U << BTN_OCT_DOWN) | (1U << BTN_OCT_UP));
        if (octs && rew && ff) t->synth_octave = 0;
        else if (pressed & (1U << BTN_OCT_DOWN))
            t->synth_octave = (int8_t)clampi(t->synth_octave - 1, TAPE_SYNTH_OCT_MIN, TAPE_SYNTH_OCT_MAX);
        else if (pressed & (1U << BTN_OCT_UP))
            t->synth_octave = (int8_t)clampi(t->synth_octave + 1, TAPE_SYNTH_OCT_MIN, TAPE_SYNTH_OCT_MAX);
        rew = ff = 0;
    }
    if (rew && ff) t->bend = 0;
    tape_set_motion(t, rew && !ff ? TAPE_REW : ff && !rew ? TAPE_FF : (enum tape_motion)ui->transport);

    if ((c->buttons >> BTN_SAVE) & 1U) {
        if (!ui->save_cleared && now - ui->save_down_at >= 1200U) { tape_clear(t); ui->save_cleared = 1; }
    }
    if (released & (1U << BTN_SAVE)) {
        if (!ui->save_cleared && !ui->save_entry && page == PAGE_SAVE)
            (void)tape_slot_save(t, ui->slot_sel);
        ui->save_entry = 0;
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
        if (page == PAGE_SAVE || (play_synth && !((c->buttons >> BTN_SCL) & 1U))) {
            tape_scrub(t, -1);
        } else {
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
    if (ui->tape->grain_enabled) leds |= 1U << BTN_SEQ;
    if (ui->synth_selected) leds |= 1U << BTN_LFO;
    static const uint8_t page_button[PAGE_COUNT] = { BTN_HOME, BTN_ARP, BTN_FX, BTN_EDIT, BTN_GLO, BTN_SAVE, BTN_ENV };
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
    {'.', 0, 0x60, 0x60, 0, 0}, {':', 0, 0x36, 0x36, 0, 0}, {'=', 0x14, 0x14, 0x14, 0x14, 0x14},
    {'%', 0x63, 0x13, 0x08, 0x64, 0x63}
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

    if (ui->page == PAGE_SYNTH) {
        static const char *ratio_name[5] = { "0.5X", "1.0X", "1.5X", "2.0X", "3.0X" };
        char line[32], *d;
        text(12, 8, "BIAS HEAD", 2, ACCENT);
        text(12, 34, ui->synth_bank == 0 ? "1/3  OSCILLATOR" :
             ui->synth_bank == 1 ? "2/3  MAGNETIC CORE" : "3/3  HEAD FEEDBACK", 1, DIM);
        if (ui->synth_bank == 0) {
            d = put_str(line, "E0 RATIO "); d = put_str(d, ratio_name[t->synth_ratio]); *d = 0;
            text(12, 54, line, 1, TEXT);
            d = put_str(line, "E1 FLUX "); d = put_u(d, t->synth_flux * 100U / 255U, 3); *d++ = '%'; *d = 0;
            text(12, 72, line, 1, TEXT);
            d = put_str(line, "E2 DETUNE "); d = put_u(d, t->synth_detune * 25U / 255U, 2); d = put_str(d, " CENT"); *d = 0;
            text(12, 90, line, 1, TEXT);
            d = put_str(line, "E3 ATTACK "); d = put_u(d, 5U + t->synth_attack * 395U / 255U, 3); d = put_str(d, " MS"); *d = 0;
            text(12, 108, line, 1, TEXT);
            d = put_str(line, "E4 RELEASE "); d = put_u(d, 40U + t->synth_release * 1460U / 255U, 4); d = put_str(d, " MS"); *d = 0;
            text(12, 126, line, 1, TEXT);
        } else if (ui->synth_bank == 1) {
            d = put_str(line, "E0 DRIVE "); d = put_u(d, t->synth_drive * 100U / 255U, 3); *d++ = '%'; *d = 0;
            text(12, 54, line, 1, TEXT);
            d = put_str(line, "E1 LAG "); d = put_u(d, 5U + t->synth_lag * 83U / 255U, 2); d = put_str(d, "%"); *d = 0;
            text(12, 72, line, 1, TEXT);
            d = put_str(line, "E2 CUTOFF "); d = put_u(d, 160U + t->synth_tone * 7340U / 255U, 4); d = put_str(d, " HZ"); *d = 0;
            text(12, 90, line, 1, TEXT);
            d = put_str(line, "E3 RESONANCE "); d = put_u(d, t->synth_resonance * 100U / 255U, 3); *d++ = '%'; *d = 0;
            text(12, 108, line, 1, TEXT);
        } else {
            d = put_str(line, "E0 GAP "); d = put_u(d, 5U + t->synth_gap * 235U / 255U, 3); d = put_str(d, " MS"); *d = 0;
            text(12, 54, line, 1, TEXT);
            d = put_str(line, "E1 FEEDBACK "); d = put_u(d, t->synth_feedback * 100U / 255U, 3); *d++ = '%'; *d = 0;
            text(12, 72, line, 1, TEXT);
            text(12, 90, t->synth_capstan_drag ? "E2 CAPSTAN DRAG ON" : "E2 CAPSTAN DRAG OFF", 1, TEXT);
            d = put_str(line, "E3 REVERB "); d = put_u(d, t->synth_reverb * 100U / 255U, 3); *d++ = '%'; *d = 0;
            text(12, 108, line, 1, TEXT);
            d = put_str(line, "E4 SHIMMER "); d = put_u(d, t->synth_shimmer * 100U / 255U, 3); *d++ = '%'; *d = 0;
            text(12, 126, line, 1, TEXT);
        }
        text(12, 158, t->synth_record_full ? "TAPE FULL" :
             t->grain_enabled && t->rec ? "MICRO: REC BLOCKED" :
             t->rec ? "REC ARMED" : "REC OFF", 1, t->rec ? RED : DIM);
        text(12, 180, ui->synth_selected ? "KEYS: SYNTH C3 TO D5" : "KEYS: SAMPLES", 1, ACCENT);
        if (ui->synth_selected) {
            d = put_str(line, "OCTAVE ");
            *d++ = t->synth_octave < 0 ? '-' : '+';
            d = put_u(d, (unsigned)(t->synth_octave < 0 ? -t->synth_octave : t->synth_octave), 1);
            d = put_str(d, "  OCT-/OCT+"); *d = 0;
            text(12, 194, line, 1, ACCENT);
        }
        text(6, 219, "E5 BANK   E6 TAPE BEND", 1, DIM);
        text(6, 231, "LFO: OCT KEYS OR REW/FF", 1, DIM);
        return;
    }

    if (ui->page == PAGE_SAMPLES) {
        text(12, 4, "SAMPLES", 2, ACCENT);
        text(42, 26, "VOL", 1, DIM); text(90, 26, "RVB", 1, DIM);
        text(138, 26, "DLY", 1, DIM); text(186, 26, "PIT", 1, DIM);
        for (unsigned i = 0; i < TAPE_PADS; ++i) {
            const struct tape_pad *p = &t->pad[i];
            unsigned y = 38 + i * 21;
            int selected = i == ui->sel_pad;
            fill(6, y - 2, 228, 19, selected ? TRACK : BACK);
            fill(8, y, 4, 15, pad_color[i]);
            char line[24], *d = put_u(line, i + 1U, 1);
            *d++ = ' '; d = put_u(d, p->level, 3);
            *d++ = ' '; d = put_u(d, p->reverb, 3);
            *d++ = ' '; d = put_u(d, p->delay, 3);
            *d++ = ' ';
            d = put_fixed(d, p->pitch * 100, 2, 2);
            d -= 3;
            *d = 0;
            text(18, y, line, 2, selected ? ACCENT : p->src.frames ? TEXT : DIM);
        }
        text(6, 219, "E0 PAD E1 VOL E2 RVB E3 DLY E4 PITCH", 1, DIM);
        text(6, 231, ui->synth_selected ? "LFO SELECTS PADS OR SYNTH" : "KEYS 1-8 SELECT AND PLAY", 1, DIM);
        return;
    }

    if (ui->page == PAGE_SAVE) {
        text(12, 4, "CASSETTES", 2, ACCENT);
        for (unsigned i = 0; i < TAPE_SAVE_SLOTS; ++i) {
            const struct tape_slot *slot = tape_slot_get(t, i);
            unsigned y = 24 + i * 18;
            int selected = i == ui->slot_sel;
            fill(8, y - 1, 224, 16, selected ? TRACK : BACK);
            char line[24], *d = put_u(line, i + 1U, 2);
            d = put_str(d, " CASSETTE ");
            if (slot->valid) {
                unsigned tenths = (unsigned)((uint64_t)slot->length * 10U / TAPE_RATE);
                d = put_u(d, tenths / 10U, 2); *d++ = '.';
                d = put_u(d, tenths % 10U, 1); *d++ = 'S';
            } else {
                d = put_str(d, "EMPTY");
            }
            *d = 0;
            text(16, y, line, 2, selected ? ACCENT : DIM);
        }
        text(6, 219, "E0 SELECT SAVE STORE PLAY LOAD", 1, DIM);
        return;
    }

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
    else text(174, 140, t->cache_valid ? "CACH" : "WAIT", 1, t->cache_valid ? GREEN : AMBER);
    for (unsigned i = 0; i < PAGE_COUNT; ++i) fill(210 + i * 8, 144, 6, 6, i == ui->page ? ACCENT : TRACK);

    /* Progress bar: elapsed fill, dubbed hits, playhead. */
    const unsigned bx = 12, bw = 216, by = 160, bh = 14;
    unsigned head = (unsigned)((uint64_t)tape_progress_permille(t) * (bw - 3) / 1000);
    fill(bx, by, bw, bh, TRACK);
    fill(bx, by, head, bh, FILLED);
    if (ui->beat_grid && t->length) {
        uint64_t beat_frames = (uint64_t)TAPE_RATE * 60U / ui->bpm;
        for (uint64_t f = 0, n = 0; f < t->length; f += beat_frames, ++n)
            fill(bx + 1 + (unsigned)(f * (bw - 4) / t->length), by + bh - (n % 4 ? 3 : 6), 1, n % 4 ? 3 : 6, WHITE);
    }
    for (unsigned i = 0; i < ui->marker_count; ++i)
        fill(bx + 1 + (unsigned)((uint32_t)ui->marker_pos[i] * (bw - 4) / 1000), by + 1, 2, bh - 2,
             pad_color[ui->marker_pad[i] & 7U]);
    if (t->grain_enabled && t->length) {
        unsigned start = (unsigned)((uint64_t)t->grain_window_start * bw / t->length);
        unsigned width = (unsigned)(((uint64_t)t->grain_ms * TAPE_RATE * bw / 1000U + t->length - 1U) / t->length);
        if (start >= bw) start = bw - 1;
        if (width > bw - start) {
            fill(bx + start, by + bh - 2, bw - start, 2, ACCENT);
            fill(bx, by + bh - 2, width - (bw - start), 2, ACCENT);
        } else fill(bx + start, by + bh - 2, width, 2, ACCENT);
    }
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
        if (t->grain_enabled) {
            d = put_str(line, "MIC "); d = put_u(d, t->grain_ms, 3); d = put_str(d, "MS");
            d = put_str(d, t->grain_frozen ? " HOLD" : " CREEP");
            d = put_str(d, ui->synth_selected ? " SYN" : " PAD");
            hint = "E1 MOVE E2 SIZE E3 HOLD SEQ OFF";
        } else {
            d = put_str(line, "LOOP "); d = put_u(d, seconds, 2);
            d = put_str(d, ui->synth_selected ? "S SYNTH" : "S PADS");
            if (ui->beat_grid) {
                char bpm_line[32], *b = put_str(bpm_line, "BPM "); b = put_u(b, ui->bpm, 3);
                b = put_str(b, " BEATS ON  E1 BPM E3 OFF"); *b = 0;
                hint = bpm_line;
                text(6, 231, hint, 1, DIM);
                hint = "";
            } else hint = "E0 LEN E1 BPM E2 SIZE E3 BEATS";
        }
        *d = 0;
        break;
    case PAGE_SHUTTLE:
        d = put_str(line, "SHUTTLE ");
        if (ui->shuttle_key < TAPE_KEYS)
            d = put_fixed(d, (int)(((int64_t)tape_shuttle_speed(ui->shuttle_key) * 10) / 65536), 1, 2);
        if (t->grain_enabled) d = put_str(d, t->grain_frozen ? " HOLD" : " CREEP");
        *d = 0;
        hint = t->grain_enabled ? "E1 MOVE E2 SIZE E3 HOLD KEYS SHUTTLE" : "LOW=REW MID=PLAY HIGH=FF  E6 BEND";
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
