/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include "tape_ui.h"
#include <string.h>
#include "ferrum_wordmark.h"

enum {
    BACK = 0x0000, TEXT = 0xef5d, DIM = 0x738e, TRACK = 0x2104, FILLED = 0x2965,
    INACTIVE = 0x3186, LENGTH_TICK = 0x4208, CAP_FILL = 0x18c3, LAVENDER = 0xb4d8, KNOB_LIME = 0xb78a,
    ACCENT = 0xbf6c, AMBER = 0xd1fc, RED = 0xf800, GREEN = 0xbf6c, WHITE = 0xffff
};
static const uint16_t pad_color[8] = {
    0xf800, 0xfd20, 0xffe0, 0x07e0, 0x07ff, 0x041f, 0xa81f, 0xf81f
};
/* Bank B (pads 9-16) uses darker shades of the bank A colours. */
static uint16_t pad_col(unsigned pad)
{
    uint16_t c = pad_color[pad & 7U];
    return pad >= 8U ? (uint16_t)((c >> 1) & 0x7bef) : c;
}
/* Shuttle speeds in tenths of play speed for keys away from the centre key. */
static const uint8_t ff_tenths[13] = { 12, 15, 20, 25, 30, 40, 50, 60, 70, 80, 100, 120, 160 };
static const uint8_t rew_tenths[13] = { 5, 10, 15, 20, 30, 40, 50, 60, 70, 80, 100, 120, 160 };
enum { SLOT_NOTICE_NONE, SLOT_NOTICE_SAVING, SLOT_NOTICE_LOADING,
       SLOT_NOTICE_SAVE_ERROR, SLOT_NOTICE_LOAD_ERROR };

static int slot_notice_visible(const struct tape_ui *ui)
{
    return ui->slot_notice &&
           ((int32_t)(ui->slot_notice_until - ui->now_ms) > 0 ||
            (ui->slot_notice <= SLOT_NOTICE_LOADING && ui->tape->slot_req));
}

static void set_slot_notice(struct tape_ui *ui, unsigned notice, uint32_t now)
{
    ui->slot_notice = (uint8_t)notice;
    ui->slot_notice_index = ui->slot_sel;
    ui->slot_notice_until = now + 1200U;
}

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
    ui->loop_wraps_seen = tape->loop_wraps;
    ui->scrub_key = -1;
    ui->shuttle_key = 0xff;
    ui->transport = TAPE_STOP;
    ui->bpm = 120;
    ui->splash_active = 1;
#ifdef TAPE_DEVICE
    ui->battery_adc = ui->battery_frame = UINT16_MAX;
#endif
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static void step8(volatile uint8_t *v, int detents) { *v = (uint8_t)clampi(*v + detents * 4, 0, 255); }
static void step_env(volatile int8_t *v, int detents) { *v = (int8_t)clampi(*v + detents * 4, -127, 127); }
static void step8_pad(uint8_t *v, int detents) { *v = (uint8_t)clampi(*v + detents * 4, 0, 255); }
static unsigned synth_encoder_offset(unsigned bank) { return bank == 1 ? 2U : 1U; }

static void encoders(struct tape_ui *ui, const struct tape_controls *c)
{
    struct tape *t = ui->tape;
    int invalidate_cache = 0;
    /* E6 is freak out on the home page and tape bend elsewhere; the volume knob is left to the hardware. */
    if (ui->page == PAGE_TAPE) t->freak = (uint8_t)clampi(t->freak + c->encoders[6] * 16, 0, 255);
    else t->bend = (int16_t)clampi(t->bend + c->encoders[6] * 40, -1000, 1000);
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
            if (ui->page == PAGE_TAPE) {
                if (c->encoders[2] % 2) ui->beat_grid = !ui->beat_grid;
                if (c->encoders[3]) tape_set_grain_ms(t, (unsigned)clampi((int)t->grain_ms + c->encoders[3] * 25,
                                                                          TAPE_GRAIN_MIN_MS, TAPE_GRAIN_MAX_MS));
            } else {
                if (c->encoders[2]) tape_set_grain_ms(t, (unsigned)clampi((int)t->grain_ms + c->encoders[2] * 25,
                                                                          TAPE_GRAIN_MIN_MS, TAPE_GRAIN_MAX_MS));
                if (c->encoders[3] % 2) ui->beat_grid = !ui->beat_grid;
            }
        }
        break;
    case PAGE_PADFX:
        step8_pad(&p->reverb, c->encoders[1]);
        step8_pad(&p->delay, c->encoders[2]);
        t->delay_ms = (uint16_t)clampi((int)t->delay_ms + c->encoders[3] * 10, 30, 740);
        step8(&t->delay_feedback, c->encoders[4]);
        step8(&t->reverb_size, c->encoders[5]);
        for (unsigned i = 1; i < 6; ++i)
            if (c->encoders[i]) invalidate_cache = 1;
        break;
    case PAGE_TAPEFX:
        if (c->encoders[0] % 2) {
            t->tape_fx_enabled = !t->tape_fx_enabled;
            ui->tape_fx_notice = t->tape_fx_enabled;
            ui->tape_fx_enabled_at = ui->now_ms;
            invalidate_cache = 1;
        }
        if (t->tape_fx_enabled) {
            step8(&t->wow, c->encoders[1]);
            step8(&t->flutter, c->encoders[2]);
            step8(&t->wobble, c->encoders[3]);
            step8(&t->hiss, c->encoders[4]);
            step8(&t->decay, c->encoders[5]);
            if (c->encoders[4] || c->encoders[5]) invalidate_cache = 1;
        }
        break;
    case PAGE_SAMPLES:
        ui->sel_pad = (uint8_t)clampi(ui->sel_pad + c->encoders[0], 0, TAPE_PADS - 1);
        p = &t->pad[ui->sel_pad];
        step8_pad(&p->level, c->encoders[2]);
        step8_pad(&p->reverb, c->encoders[3]);
        step8_pad(&p->delay, c->encoders[4]);
        p->pitch = (int8_t)clampi(p->pitch + c->encoders[5], -12, 12);
        for (unsigned i = 2; i < 6; ++i)
            if (c->encoders[i]) invalidate_cache = 1;
        break;
    case PAGE_SAVE:
        ui->slot_sel =  (uint8_t)clampi(ui->slot_sel + c->encoders[0], 0, TAPE_SAVE_SLOTS - 1);
        break;
    case PAGE_SCRUB:
        break;
    case PAGE_SYNTH:
        ui->synth_bank = (uint8_t)clampi((int)ui->synth_bank + c->encoders[0], 0, 3);
        if (ui->synth_bank == 0) {
            t->synth_ratio = (uint8_t)clampi((int)t->synth_ratio + c->encoders[1], 0, 4);
            step8(&t->synth_flux, c->encoders[2]);
            step8(&t->synth_detune, c->encoders[3]);
            step8(&t->synth_attack, c->encoders[4]);
            step8(&t->synth_release, c->encoders[5]);
        } else if (ui->synth_bank == 1) {
            step8(&t->synth_drive, c->encoders[2]);
            step8(&t->synth_lag, c->encoders[3]);
            step8(&t->synth_tone, c->encoders[4]);
            step8(&t->synth_resonance, c->encoders[5]);
        } else if (ui->synth_bank == 2) {
            step8(&t->synth_gap, c->encoders[1]);
            step8(&t->synth_feedback, c->encoders[2]);
            if (c->encoders[3] % 2) t->synth_capstan_drag = !t->synth_capstan_drag;
            step8(&t->synth_reverb, c->encoders[4]);
            step8(&t->synth_shimmer, c->encoders[5]);
        } else {
            step_env(&t->synth_flux_env, c->encoders[1]);
            step8(&t->synth_flux_decay, c->encoders[2]);
            step_env(&t->synth_filter_env, c->encoders[3]);
            step8(&t->synth_filter_decay, c->encoders[4]);
            step8(&t->synth_core_balance, c->encoders[5]);
        }
        break;
    }
    if (invalidate_cache) tape_cache_invalidate(t);
}

void tape_ui_update(struct tape_ui *ui, const struct tape_controls *c, uint32_t now)
{
    struct tape *t = ui->tape;
    ui->now_ms = now;
    if (ui->splash_active) {
        if (!ui->splash_clock_started) {
            ui->splash_started_at = now;
            ui->splash_clock_started = 1;
        }
        if (c->keys || c->buttons) {
            ui->splash_active = 0;
            ui->splash_blocked_keys = c->keys;
            ui->splash_blocked_buttons = c->buttons;
            return;
        }
        if (now - ui->splash_started_at < TAPE_SPLASH_MS) return;
        ui->splash_active = 0;
    }
    struct tape_controls filtered = *c;
    ui->splash_blocked_keys &= c->keys;
    ui->splash_blocked_buttons &= c->buttons;
    filtered.keys &= ~ui->splash_blocked_keys;
    filtered.buttons &= ~ui->splash_blocked_buttons;
    c = &filtered;
    if (ui->synth_value_active && (int32_t)(now - ui->synth_value_until) >= 0)
        ui->synth_value_active = 0;
    if (ui->tape_fx_value_active && (int32_t)(now - ui->tape_fx_value_until) >= 0)
        ui->tape_fx_value_active = 0;
    if (ui->pad_fx_value_active && (int32_t)(now - ui->pad_fx_value_until) >= 0)
        ui->pad_fx_value_active = 0;
    if (ui->length_overlay_active && (int32_t)(now - ui->length_overlay_until) >= 0)
        ui->length_overlay_active = 0;
    if (ui->slot_notice && !slot_notice_visible(ui))
        ui->slot_notice = SLOT_NOTICE_NONE;
    if (ui->tape_fx_notice && now - ui->tape_fx_enabled_at >= 2000U)
        ui->tape_fx_notice = 0;
    uint32_t pressed = c->buttons & ~ui->prev_buttons;
    uint32_t released = ui->prev_buttons & ~c->buttons;
    uint32_t keys_down = c->keys & ~ui->prev_keys;
    unsigned page = ui->page;

    if (pressed & (1U << BTN_HOME)) page = PAGE_TAPE;
    if (pressed & (1U << BTN_FX)) page = PAGE_PADFX;
    if (pressed & (1U << BTN_SEL)) page = PAGE_SHUTTLE;
    if (pressed & (1U << BTN_ENV)) page = PAGE_TAPEFX;
    if (pressed & (1U << BTN_EDIT)) page = PAGE_SCRUB;
    if (pressed & (1U << BTN_GLO)) {
        if (page == PAGE_SAMPLES && ui->sel_pad < TAPE_PADS) ui->sel_pad ^= 8U;   /* GLO again flips bank A/B */
        page = PAGE_SAMPLES;
        ui->synth_selected = 0;
    }
    if (pressed & (1U << BTN_ARP)) { page = PAGE_SYNTH; ui->synth_selected = 1; }
    if ((pressed & (1U << BTN_LFO)) && page == PAGE_TAPE) ui->synth_selected = !ui->synth_selected;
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
                     page != PAGE_SCRUB;
    t->synth_keys = play_synth ? c->keys & ((1U << TAPE_SYNTH_NOTES) - 1U) : 0;

    if (pressed & (1U << BTN_PLAY)) {
        if (page == PAGE_SAVE) {
            if (tape_slot_load(t, ui->slot_sel) == 0) {
                ui->transport = TAPE_STOP;
                set_slot_notice(ui, SLOT_NOTICE_LOADING, now);
            } else set_slot_notice(ui, SLOT_NOTICE_LOAD_ERROR, now);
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
        if (!ui->save_cleared && !ui->save_entry && page == PAGE_SAVE) {
            int result = tape_slot_save(t, ui->slot_sel);
            set_slot_notice(ui, result == 0 ? SLOT_NOTICE_SAVING : SLOT_NOTICE_SAVE_ERROR, now);
        }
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
        if (page == PAGE_SCRUB) {
            int scrub_pad = -1;
            for (unsigned p = 0; p < TAPE_PADS; ++p)
                if ((c->keys >> p) & 1U) scrub_pad = (int)p;
            if (scrub_pad >= 0) ui->sel_pad = (uint8_t)scrub_pad;
            tape_scrub(t, scrub_pad);
        } else if (page == PAGE_SAVE || play_synth) {
            tape_scrub(t, -1);
        } else {
            for (unsigned p = 0; p < TAPE_PADS; ++p) {
                if (!((c->keys >> p) & 1U)) continue;
                if ((keys_down >> p) & 1U) { ui->sel_pad = (uint8_t)p; tape_trigger(t, p, 100); }
            }
            tape_scrub(t, -1);
        }
    }
    encoders(ui, c);
    if (ui->page == PAGE_TAPE && c->encoders[0]) {
        ui->length_overlay_until = now + 300U;
        ui->length_overlay_active = 1;
    } else if (ui->page != PAGE_TAPE) {
        ui->length_overlay_active = 0;
    }
    if (ui->page == PAGE_SYNTH) {
        int changed = 0;
        unsigned count = ui->synth_bank == 1 ? 4U : 5U;
        unsigned offset = synth_encoder_offset(ui->synth_bank);
        for (unsigned i = 0; i < count; ++i) {
            if (!c->encoders[i + offset]) continue;
            ui->synth_value_bank = ui->synth_bank;
            ui->synth_value_index = (uint8_t)i;
            ui->synth_value_until = now + 2500U;
            ui->synth_value_active = 1;
            changed = 1;
        }
        if (!changed && c->encoders[0]) ui->synth_value_active = 0;
    } else {
        ui->synth_value_active = 0;
    }
    if (ui->page == PAGE_TAPEFX && t->tape_fx_enabled) {
        int changed = 0;
        for (unsigned i = 0; i < 5; ++i) {
            if (!c->encoders[i + 1U]) continue;
            ui->tape_fx_value_index = (uint8_t)i;
            ui->tape_fx_value_until = now + 2500U;
            ui->tape_fx_value_active = 1;
            changed = 1;
        }
        if (!changed && c->encoders[0]) ui->tape_fx_value_active = 0;
    } else {
        ui->tape_fx_value_active = 0;
    }
    if (ui->page == PAGE_PADFX) {
        for (unsigned i = 0; i < 5; ++i) {
            if (!c->encoders[i + 1U]) continue;
            ui->pad_fx_value_index = (uint8_t)i;
            ui->pad_fx_value_until = now + 2500U;
            ui->pad_fx_value_active = 1;
        }
    } else {
        ui->pad_fx_value_active = 0;
    }
    ui->prev_keys = c->keys;
    ui->prev_buttons = c->buttons;
}

void tape_ui_frame(struct tape_ui *ui)
{
#ifdef TAPE_DEVICE
    ui->battery_frame = ui->battery_adc;
#endif
    if (ui->splash_active) {
        ui->splash_frame = (ui->now_ms - ui->splash_started_at) / 16U;
        return;
    }
    const struct tape *t = ui->tape;
    ui->cass.vel_q16 = t->speed_q16;
    ui->cass.freak_u8 = t->freak;
    ui->cass.progress_permille = (uint16_t)tape_progress_permille(t);
    uint32_t wraps = t->loop_wraps;
    if (wraps != ui->loop_wraps_seen) ui->cass.glitch_frames = 4;
    ui->loop_wraps_seen = wraps;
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
    static const uint8_t page_button[PAGE_COUNT] = {
        BTN_HOME, BTN_FX, BTN_SEL, BTN_ENV, BTN_GLO, BTN_SAVE, BTN_ARP, BTN_EDIT
    };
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

enum { SPLASH_LOGO_W = 200, SPLASH_LOGO_H = 97 };
/* Inclusive x-runs keep the generated splash mark in Flash instead of a RAM bitmap. */
struct splash_run_row { uint8_t count, x[8]; };
static const struct splash_run_row splash_logo[SPLASH_LOGO_H] = {
    { 2, { 58, 68, 131, 141, 0, 0, 0, 0 } }, { 2, { 53, 74, 125, 146, 0, 0, 0, 0 } }, { 2, { 49, 78, 122, 150, 0, 0, 0, 0 } }, { 2, { 46, 79, 119, 153, 0, 0, 0, 0 } },
    { 2, { 44, 78, 116, 155, 0, 0, 0, 0 } }, { 2, { 42, 77, 114, 157, 0, 0, 0, 0 } }, { 2, { 40, 76, 112, 159, 0, 0, 0, 0 } }, { 2, { 38, 76, 111, 161, 0, 0, 0, 0 } },
    { 2, { 37, 75, 109, 162, 0, 0, 0, 0 } }, { 2, { 35, 74, 108, 164, 0, 0, 0, 0 } }, { 2, { 34, 74, 106, 165, 0, 0, 0, 0 } }, { 2, { 33, 73, 105, 166, 0, 0, 0, 0 } },
    { 2, { 32, 72, 104, 167, 0, 0, 0, 0 } }, { 2, { 31, 72, 103, 168, 0, 0, 0, 0 } }, { 2, { 30, 71, 102, 169, 0, 0, 0, 0 } }, { 2, { 29, 71, 101, 170, 0, 0, 0, 0 } },
    { 2, { 28, 70, 100, 171, 0, 0, 0, 0 } }, { 2, { 27, 70, 99, 172, 0, 0, 0, 0 } }, { 2, { 26, 69, 98, 173, 0, 0, 0, 0 } }, { 2, { 25, 69, 98, 174, 0, 0, 0, 0 } },
    { 2, { 25, 69, 97, 175, 0, 0, 0, 0 } }, { 2, { 24, 68, 96, 175, 0, 0, 0, 0 } }, { 2, { 23, 68, 96, 176, 0, 0, 0, 0 } }, { 2, { 23, 67, 95, 176, 0, 0, 0, 0 } },
    { 2, { 22, 67, 94, 177, 0, 0, 0, 0 } }, { 3, { 21, 56, 94, 129, 143, 178, 0, 0 } }, { 3, { 21, 53, 93, 126, 146, 178, 0, 0 } }, { 3, { 20, 51, 93, 124, 148, 179, 0, 0 } },
    { 3, { 20, 50, 92, 122, 149, 179, 0, 0 } }, { 3, { 19, 48, 92, 121, 151, 180, 0, 0 } }, { 3, { 19, 47, 91, 119, 152, 180, 0, 0 } }, { 3, { 19, 46, 91, 118, 153, 180, 0, 0 } },
    { 3, { 18, 45, 91, 117, 154, 181, 0, 0 } }, { 3, { 18, 44, 90, 116, 155, 181, 0, 0 } }, { 3, { 18, 43, 90, 116, 156, 181, 0, 0 } }, { 3, { 17, 43, 90, 115, 156, 182, 0, 0 } },
    { 3, { 3, 42, 89, 114, 157, 196, 0, 0 } }, { 3, { 2, 42, 89, 114, 157, 197, 0, 0 } }, { 3, { 2, 41, 89, 113, 158, 197, 0, 0 } }, { 3, { 2, 41, 89, 113, 158, 197, 0, 0 } },
    { 3, { 2, 40, 89, 113, 159, 197, 0, 0 } }, { 3, { 2, 40, 88, 112, 159, 197, 0, 0 } }, { 3, { 2, 40, 88, 112, 159, 197, 0, 0 } }, { 3, { 2, 39, 88, 112, 160, 197, 0, 0 } },
    { 3, { 2, 39, 88, 112, 160, 197, 0, 0 } }, { 3, { 2, 39, 88, 111, 160, 198, 0, 0 } }, { 3, { 2, 39, 88, 111, 160, 198, 0, 0 } }, { 3, { 2, 39, 88, 111, 160, 198, 0, 0 } },
    { 3, { 2, 39, 88, 111, 160, 198, 0, 0 } }, { 3, { 2, 39, 88, 111, 160, 198, 0, 0 } }, { 3, { 2, 39, 88, 111, 160, 198, 0, 0 } }, { 3, { 2, 39, 88, 111, 160, 198, 0, 0 } },
    { 3, { 2, 39, 87, 111, 160, 197, 0, 0 } }, { 3, { 2, 39, 87, 111, 160, 197, 0, 0 } }, { 3, { 2, 40, 87, 111, 159, 197, 0, 0 } }, { 3, { 2, 40, 87, 111, 159, 197, 0, 0 } },
    { 3, { 2, 40, 86, 110, 159, 197, 0, 0 } }, { 3, { 2, 41, 86, 110, 158, 197, 0, 0 } }, { 3, { 2, 41, 86, 110, 158, 197, 0, 0 } }, { 3, { 2, 41, 85, 110, 158, 197, 0, 0 } },
    { 3, { 3, 42, 85, 110, 157, 196, 0, 0 } }, { 3, { 17, 43, 84, 109, 156, 182, 0, 0 } }, { 3, { 18, 43, 83, 109, 156, 181, 0, 0 } }, { 3, { 18, 44, 83, 109, 155, 181, 0, 0 } },
    { 3, { 18, 45, 82, 108, 154, 181, 0, 0 } }, { 3, { 19, 46, 81, 108, 153, 180, 0, 0 } }, { 3, { 19, 47, 80, 108, 152, 180, 0, 0 } }, { 3, { 19, 48, 79, 107, 151, 180, 0, 0 } },
    { 3, { 20, 50, 77, 107, 150, 179, 0, 0 } }, { 3, { 20, 51, 76, 106, 148, 179, 0, 0 } }, { 3, { 21, 53, 74, 106, 146, 178, 0, 0 } }, { 3, { 21, 56, 71, 105, 143, 178, 0, 0 } },
    { 4, { 22, 61, 66, 105, 132, 133, 138, 177 } }, { 2, { 22, 104, 132, 177, 0, 0, 0, 0 } }, { 2, { 23, 104, 131, 176, 0, 0, 0, 0 } }, { 2, { 24, 103, 131, 175, 0, 0, 0, 0 } },
    { 2, { 24, 102, 131, 175, 0, 0, 0, 0 } }, { 2, { 25, 101, 130, 174, 0, 0, 0, 0 } }, { 2, { 26, 101, 130, 173, 0, 0, 0, 0 } }, { 2, { 27, 100, 129, 172, 0, 0, 0, 0 } },
    { 2, { 28, 99, 129, 171, 0, 0, 0, 0 } }, { 2, { 29, 98, 128, 171, 0, 0, 0, 0 } }, { 2, { 30, 97, 128, 170, 0, 0, 0, 0 } }, { 2, { 31, 96, 127, 169, 0, 0, 0, 0 } },
    { 2, { 32, 95, 127, 167, 0, 0, 0, 0 } }, { 2, { 33, 94, 126, 166, 0, 0, 0, 0 } }, { 2, { 34, 93, 125, 165, 0, 0, 0, 0 } }, { 2, { 35, 91, 125, 164, 0, 0, 0, 0 } },
    { 2, { 37, 90, 124, 162, 0, 0, 0, 0 } }, { 2, { 38, 88, 124, 161, 0, 0, 0, 0 } }, { 2, { 40, 87, 123, 159, 0, 0, 0, 0 } }, { 2, { 42, 85, 122, 157, 0, 0, 0, 0 } },
    { 2, { 44, 83, 121, 155, 0, 0, 0, 0 } }, { 2, { 46, 81, 121, 153, 0, 0, 0, 0 } }, { 2, { 49, 78, 121, 150, 0, 0, 0, 0 } }, { 2, { 52, 74, 125, 147, 0, 0, 0, 0 } },
    { 2, { 58, 69, 130, 141, 0, 0, 0, 0 } }
};

#ifndef TAPE_DEVICE
static uint32_t splash_rand(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return *state = x;
}
#endif

static void splash_logo_pass(int ox, int oy, const int8_t *shift, uint16_t color)
{
    for (int y = 0; y < SPLASH_LOGO_H; ++y) {
        int dy = oy + y;
        if (dy < (int)band.y0 || dy >= (int)(band.y0 + band.rows)) continue;
        const struct splash_run_row *row = &splash_logo[y];
        for (unsigned run = 0; run < row->count; ++run) {
            for (int x = row->x[2U * run]; x <= row->x[2U * run + 1U]; ++x) {
                int dx = ox + x + (shift ? shift[y] : 0);
                if (dx >= 0 && dx < TAPE_UI_W)
                    band.px[(dy - (int)band.y0) * TAPE_UI_W + dx] = color;
            }
        }
    }
}

static const uint8_t ferrum_glyph_starts[] = { 0, 18, 44, 62, 79, 106, 148 };

static uint16_t splash_blend(uint16_t background, uint16_t foreground, unsigned alpha)
{
    unsigned inverse = 15U - alpha;
    unsigned r = (((foreground >> 11) & 31U) * alpha + ((background >> 11) & 31U) * inverse + 7U) / 15U;
    unsigned g = (((foreground >> 5) & 63U) * alpha + ((background >> 5) & 63U) * inverse + 7U) / 15U;
    unsigned b = ((foreground & 31U) * alpha + (background & 31U) * inverse + 7U) / 15U;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void splash_word_pass(unsigned glyph, int x, int y, uint16_t color)
{
    for (int row = 0; row < 40; ++row) {
        int dy = y + row;
        if (dy < (int)band.y0 || dy >= (int)(band.y0 + band.rows)) continue;
        for (int col = 0; col < ferrum_glyph_starts[glyph + 1] - ferrum_glyph_starts[glyph]; ++col) {
            int dx = x + col;
            if (dx < 0 || dx >= TAPE_UI_W) continue;
            unsigned index = (unsigned)row * 148U + ferrum_glyph_starts[glyph] + (unsigned)col;
            unsigned alpha = (ferrum_wordmark[index >> 1] >> (index & 1U ? 0 : 4)) & 15U;
            if (alpha) {
                uint16_t *pixel = &band.px[(dy - (int)band.y0) * TAPE_UI_W + dx];
                *pixel = alpha == 15 ? color : splash_blend(*pixel, color, alpha);
            }
        }
    }
}

static void splash_paint(const struct tape_ui *ui)
{
    enum { BG = 0x0841, LIME = 0xbfe9, PURPLE = 0xc97f, GHOST = 0x1941 };
    for (unsigned y = band.y0; y < band.y0 + band.rows; ++y)
        fill(0, y, TAPE_UI_W, 1, (y & 1U) ? BG : BACK);

#ifdef TAPE_DEVICE
    (void)ui;
    splash_logo_pass(17, 36, NULL, GHOST);
    splash_logo_pass(23, 37, NULL, PURPLE);
    splash_logo_pass(20, 36, NULL, LIME);
    for (unsigned i = 0; i < 6; ++i) {
        unsigned x = 46U + ferrum_glyph_starts[i];
        splash_word_pass(i, (int)(x + 3U), 155, PURPLE);
        splash_word_pass(i, (int)x, 154, LIME);
    }
#else
    uint32_t frame = ui->splash_frame, phase = frame % 110U;
    int glitch = (phase >= 20 && phase <= 35) || (phase >= 78 && phase <= 93);
    uint32_t rng = 0x1337beefU ^ (frame * 0x9e3779b9U);
    int8_t shift[SPLASH_LOGO_H] = {0};
    int hop_x = 0, hop_y = 0, purple_x = 3, purple_y = 1;
    if (glitch) {
        hop_x = (int)(splash_rand(&rng) % 9) - 4;
        hop_y = (int)(splash_rand(&rng) % 5) - 2;
        purple_x += (int)(splash_rand(&rng) % 9) - 3;
        purple_y += (int)(splash_rand(&rng) % 5) - 2;
        for (unsigned s = 0; s < 3; ++s) {
            unsigned start = splash_rand(&rng) % (SPLASH_LOGO_H - 12);
            unsigned end = start + 4 + splash_rand(&rng) % 10;
            int amount = (int)(splash_rand(&rng) % 21) - 10;
            for (unsigned y = start; y < end && y < SPLASH_LOGO_H; ++y) shift[y] = (int8_t)amount;
        }
    }
    splash_logo_pass(17 + hop_x, 36 + hop_y, NULL, GHOST);
    splash_logo_pass(20 + hop_x + purple_x, 36 + hop_y + purple_y, shift, PURPLE);
    splash_logo_pass(20 + hop_x, 36 + hop_y, shift, LIME);

    for (unsigned i = 0; i < 6; ++i) {
        int x = 46 + ferrum_glyph_starts[i], y = 154, px = 3, py = 1;
        if (glitch && splash_rand(&rng) % 3 == 0) {
            x += (int)(splash_rand(&rng) % 5) - 2;
            y += (int)(splash_rand(&rng) % 7) - 3;
            px += (int)(splash_rand(&rng) % 6) - 2;
            py += (int)(splash_rand(&rng) % 5) - 2;
        }
        splash_word_pass(i, x + px, y + py, PURPLE);
        splash_word_pass(i, x, y, LIME);
    }
#endif
}

static void text(unsigned x, unsigned y, const char *s, unsigned scale, uint16_t color)
{
    unsigned h = 7 * scale;
    if (y >= band.y0 + band.rows || y + h <= band.y0) return;
    for (; *s && x + 6 * scale <= TAPE_UI_W; ++s, x += 6 * scale) {
        unsigned scale_shift = scale == 2U;
        int scale_is_power_of_two = scale == 1U || scale == 2U;
        static const uint8_t blank[5] = {0};
        const uint8_t *shape = blank;
        char ch = *s >= 'a' && *s <= 'z' ? (char)(*s - 32) : *s;
        if (ch >= '0' && ch <= '9') shape = font[ch - '0'];
        else if (ch >= 'A' && ch <= 'Z') shape = font[10 + ch - 'A'];
        else for (unsigned i = 0; i < sizeof punct / sizeof punct[0]; ++i)
            if (punct[i][0] == (uint8_t)ch) { shape = punct[i] + 1; break; }
        for (unsigned row = y > band.y0 ? y : band.y0; row < y + h && row < band.y0 + band.rows; ++row) {
            unsigned row_offset = row - y;
            unsigned glyph_row = scale_is_power_of_two ? row_offset >> scale_shift : row_offset / scale;
            unsigned mask = 1U << glyph_row;
            for (unsigned col = 0; col < 5 * scale; ++col) {
                unsigned glyph_col = scale_is_power_of_two ? col >> scale_shift : col / scale;
                if (shape[glyph_col] & mask)
                    band.px[(row - band.y0) * TAPE_UI_W + x + col] = color;
            }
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
static unsigned string_length(const char *s)
{
    unsigned length = 0;
    while (s[length]) ++length;
    return length;
}
static void draw_block(unsigned gx, unsigned gy, unsigned scale, uint16_t color)
{
    fill(gx * scale, gy * scale, scale, scale, color);
}
/* Quantize clockwise angles into 32 steps for the 270-degree sweep. */
static unsigned knob_angle_step(int dx, int dy)
{
    unsigned ax = (unsigned)(dx < 0 ? -dx : dx);
    unsigned ay = (unsigned)(dy < 0 ? -dy : dy);
    unsigned major = ax > ay ? ax : ay;
    if (!major) return 0;
    unsigned minor = ax < ay ? ax : ay;
    unsigned ratio = (minor * 4U + major / 2U) / major;
    unsigned step;
    if (dx >= 0 && dy >= 0)
        step = ax >= ay ? ratio : 8U - ratio;
    else if (dx < 0 && dy >= 0)
        step = ay >= ax ? 8U + ratio : 16U - ratio;
    else if (dx < 0)
        step = ax >= ay ? 16U + ratio : 24U - ratio;
    else
        step = ay >= ax ? 24U + ratio : 32U - ratio;
    return step & 31U;
}
static void chunky_needle(unsigned cx, unsigned cy, int x1, int y1, unsigned scale)
{
    int x0 = 0, y0 = 0;
    int dx = x1 < 0 ? -x1 : x1, sx = x0 < x1 ? 1 : -1;
    int dy = -(y1 < 0 ? -y1 : y1), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if (x0 * x0 + y0 * y0 <= 4)
            draw_block((unsigned)((int)cx + x0), (unsigned)((int)cy + y0), scale, WHITE);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}
static void draw_knob(unsigned cx, unsigned cy, unsigned value, int stepped,
                      unsigned step_index, unsigned scale)
{
    unsigned radius = stepped ? 8U : 5U;
    unsigned top = cy >= radius ? (cy - radius) * scale : 0U;
    unsigned bottom = (cy + (stepped ? 7U : 6U)) * scale;
    if (top >= band.y0 + band.rows || bottom <= band.y0) return;
    static const int8_t needle[25][2] = {
        {-1, 1}, {-2, 1}, {-2, 1}, {-2, 0}, {-2, 0}, {-2, -1}, {-2, -1},
        {-1, -1}, {-1, -1}, {-1, -2}, {-1, -2}, {0, -2}, {0, -2},
        {1, -2}, {1, -2}, {1, -1}, {1, -1}, {2, -1}, {2, -1}, {2, 0},
        {2, 0}, {2, 1}, {2, 1}, {1, 1}, {1, 1}
    };
    static const int8_t detent[5][2] = {
        {-5, 5}, {-6, -3}, {0, -7}, {6, -3}, {5, 5}
    };
    unsigned active_step = value * 24U / 255U;
    for (int dy = -5; dy <= 5; ++dy)
        for (int dx = -5; dx <= 5; ++dx) {
            int distance2 = dx * dx + dy * dy;
            if (distance2 < 16 || distance2 > 25) continue;
            unsigned angle = knob_angle_step(dx, dy);
            unsigned progress = (angle + 32U - 12U) & 31U;
            if (progress <= 24U)
                draw_block((unsigned)((int)cx + dx), (unsigned)((int)cy + dy), scale,
                           !stepped && progress <= active_step ? KNOB_LIME : INACTIVE);
        }
    for (int dy = -3; dy <= 3; ++dy)
        for (int dx = -3; dx <= 3; ++dx) {
            int distance2 = dx * dx + dy * dy;
            if (distance2 <= 9)
                draw_block((unsigned)((int)cx + dx), (unsigned)((int)cy + dy), scale,
                           distance2 >= 4 ? LAVENDER : CAP_FILL);
        }
    if (stepped) {
        for (unsigned i = 0; i < 5; ++i) {
            int gx = (int)cx + detent[i][0] - 1;
            int gy = (int)cy + detent[i][1] - 1;
            uint16_t color = i == step_index ? KNOB_LIME : LAVENDER;
            for (unsigned by = 0; by < 2; ++by)
                for (unsigned bx = 0; bx < 2; ++bx)
                    draw_block((unsigned)(gx + (int)bx), (unsigned)(gy + (int)by), scale, color);
        }
    }
    chunky_needle(cx, cy, needle[active_step][0], needle[active_step][1], scale);
}
static void centered_text(unsigned left, unsigned width, unsigned y, const char *s,
                          unsigned scale, uint16_t color)
{
    unsigned text_width = string_length(s) * 6U * scale;
    text(left + (width > text_width ? (width - text_width) / 2U : 0U), y, s, scale, color);
}
static void draw_toggle(unsigned cx, unsigned cy, unsigned size, int enabled)
{
    fill(cx - size / 2U, cy - size / 2U, size, size, enabled ? KNOB_LIME : INACTIVE);
}
static const char *synth_param_name(unsigned bank, unsigned index)
{
    static const char *const names[4][5] = {
        { "RATIO", "FLUX", "DETUNE", "ATTACK", "RELEASE" },
        { "DRIVE", "LAG", "CUTOFF", "RESONANCE", "" },
        { "GAP", "FEEDBACK", "CAPSTAN DRAG", "REVERB", "SHIMMER" },
        { "FLUX ENV", "FLUX DEC", "FILTER ENV", "FILTER DEC", "CORE BAL" }
    };
    return names[bank][index];
}
static const char *synth_dial_name(unsigned bank, unsigned index)
{
    static const char *const names[4][5] = {
        { "RATIO", "FLUX", "DET", "ATK", "REL" },
        { "DRIVE", "LAG", "CUTOFF", "RESON" },
        { "GAP", "FDBK", "CAP", "RVB", "SHIM" },
        { "FENV", "FDEC", "HENV", "HDEC", "BAL" }
    };
    return names[bank][index];
}
static void synth_param_value(const struct tape *t, unsigned bank, unsigned index,
                              char value[8], const char **unit)
{
    char *d;
    *unit = "";
    if (bank == 0) {
        static const char *const ratio_name[5] = { "0.5X", "1.0X", "1.5X", "2.0X", "3.0X" };
        switch (index) {
        case 0: d = put_str(value, ratio_name[t->synth_ratio]); *d = 0; break;
        case 1: d = put_u(value, t->synth_flux * 100U / 255U, 3); *d++ = '%'; *d = 0; break;
        case 2: d = put_u(value, t->synth_detune * 25U / 255U, 2); *d = 0; *unit = "CENT"; break;
        case 3: d = put_u(value, 5U + t->synth_attack * 395U / 255U, 3); *d = 0; *unit = "MS"; break;
        default: d = put_u(value, 40U + t->synth_release * 1460U / 255U, 4); *d = 0; *unit = "MS"; break;
        }
    } else if (bank == 1) {
        switch (index) {
        case 0: d = put_u(value, t->synth_drive * 100U / 255U, 3); *d++ = '%'; *d = 0; break;
        case 1: d = put_u(value, 5U + t->synth_lag * 83U / 255U, 2); *d++ = '%'; *d = 0; break;
        case 2: d = put_u(value, 160U + t->synth_tone * 7340U / 255U, 4); *d = 0; *unit = "HZ"; break;
        default: d = put_u(value, t->synth_resonance * 100U / 255U, 3); *d++ = '%'; *d = 0; break;
        }
    } else if (bank == 2) {
        switch (index) {
        case 0: d = put_u(value, 5U + t->synth_gap * 235U / 255U, 3); *d = 0; *unit = "MS"; break;
        case 1: d = put_u(value, t->synth_feedback * 100U / 255U, 3); *d++ = '%'; *d = 0; break;
        case 2: d = put_str(value, t->synth_capstan_drag ? "ON" : "OFF"); *d = 0; break;
        case 3: d = put_u(value, t->synth_reverb * 100U / 255U, 3); *d++ = '%'; *d = 0; break;
        default: d = put_u(value, t->synth_shimmer * 100U / 255U, 3); *d++ = '%'; *d = 0; break;
        }
    } else {
        if (index == 0 || index == 2) {
            int amount = index == 0 ? t->synth_flux_env : t->synth_filter_env;
            *value = amount < 0 ? '-' : '+';
            d = put_u(value + 1, (unsigned)(amount < 0 ? -amount : amount) * 100U / 127U, 3);
            *d++ = '%'; *d = 0;
        } else if (index == 1) {
            d = put_u(value, 25U + t->synth_flux_decay * 3975U / 255U, 4); *d = 0; *unit = "MS";
        } else if (index == 3) {
            d = put_u(value, 25U + t->synth_filter_decay * 3975U / 255U, 4); *d = 0; *unit = "MS";
        } else {
            d = put_u(value, t->synth_core_balance * 100U / 255U, 3); *d++ = '%'; *d = 0;
        }
    }
}
static void draw_synth_dial(const struct tape *t, unsigned bank, unsigned index,
                            const char *label)
{
    static const uint8_t encoder_x[5] = { 8, 24, 39, 24, 39 };
    static const uint8_t encoder_y[5] = { 37, 20, 20, 37, 37 };
    unsigned encoder = index + synth_encoder_offset(bank) - 1U;
    unsigned gx = encoder_x[encoder], gy = encoder_y[encoder];
    unsigned scale = 5U;
    if (bank == 1) {
        gx = (index & 1U) ? 31U : 16U;
    } else if (index == 0) {
        gx = 14U;
        gy = 62U;
        scale = 3U;
    }
    unsigned cx = gx * scale + scale / 2U, cy = gy * scale + scale / 2U;
    unsigned value;
    if (bank == 0) {
        switch (index) {
        case 0: value = t->synth_ratio * 255U / 4U; break;
        case 1: value = t->synth_flux; break;
        case 2: value = t->synth_detune; break;
        case 3: value = t->synth_attack; break;
        default: value = t->synth_release; break;
        }
    } else if (bank == 1) {
        const uint8_t positions[4] = { t->synth_drive, t->synth_lag, t->synth_tone, t->synth_resonance };
        value = positions[index];
    } else if (bank == 2) {
        const uint8_t positions[5] = {
            t->synth_gap, t->synth_feedback, t->synth_capstan_drag ? 255 : 0,
            t->synth_reverb, t->synth_shimmer
        };
        value = positions[index];
    } else {
        const uint8_t positions[5] = {
            (uint8_t)((int)t->synth_flux_env + 127),
            t->synth_flux_decay,
            (uint8_t)((int)t->synth_filter_env + 127),
            t->synth_filter_decay,
            t->synth_core_balance
        };
        value = positions[index];
    }
    if (bank == 3 && (index == 0 || index == 2)) value = value * 255U / 254U;
    if (bank == 2 && index == 2)
        draw_toggle(cx, cy, 20, t->synth_capstan_drag);
    else
        draw_knob(gx, gy, value, bank == 0 && index == 0, t->synth_ratio, scale);
    centered_text(cx - 23U, 46U, cy + (scale == 3U ? 29U : 40U), label, 1, DIM);
}
static void right_text(unsigned y, const char *s, unsigned scale, uint16_t color)
{
    unsigned width = string_length(s) * 6U * scale;
    text(width < TAPE_UI_W - 6U ? TAPE_UI_W - 6U - width : 0U, y, s, scale, color);
}
static int synth_popup_visible(const struct tape_ui *ui)
{
    return ui->synth_value_active && ui->synth_value_bank == ui->synth_bank &&
           (int32_t)(ui->synth_value_until - ui->now_ms) > 0;
}
static void draw_synth_popup(const struct tape_ui *ui)
{
    if (!synth_popup_visible(ui)) return;
    char value[8];
    const char *unit;
    unsigned bank = ui->synth_value_bank, index = ui->synth_value_index;
    synth_param_value(ui->tape, bank, index, value, &unit);
    right_text(8, synth_param_name(bank, index), 1, DIM);
    right_text(19, value, 3, ACCENT);
    right_text(43, unit, 1, DIM);
}

static const char *const tape_fx_names[5] = { "WOW", "FLUTTER", "WOBBLE", "HISS", "DECAY" };
static const char *const pad_fx_names[5] = {
    "REVERB", "DELAY", "DELAY MS", "FEEDBACK", "REVERB SIZE"
};
static const char *const pad_fx_labels[5] = {
    "REVERB", "DELAY", "TIME", "FDBK", "SIZE"
};

static unsigned tape_fx_value(const struct tape *t, unsigned index)
{
    const uint8_t values[5] = { t->wow, t->flutter, t->wobble, t->hiss, t->decay };
    return values[index];
}

static unsigned pad_fx_value(const struct tape_ui *ui, unsigned index)
{
    const struct tape *t = ui->tape;
    const struct tape_pad *p = &t->pad[ui->sel_pad];
    const unsigned values[5] = {
        p->reverb, p->delay, t->delay_ms, t->delay_feedback, t->reverb_size
    };
    return values[index];
}

static void draw_fx_knob(unsigned index, unsigned value, const char *label)
{
    unsigned gx = 8U + index * 16U;
    draw_knob(gx, 71, value, 0, 0, 3);
    centered_text(gx * 3U - 22U, 46, 233, label, 1, DIM);
}

static void draw_pad_fx_knobs(const struct tape_ui *ui)
{
    for (unsigned i = 0; i < 5; ++i) {
        unsigned value = pad_fx_value(ui, i);
        if (i == 2) value = (unsigned)(clampi((int)value, 30, 740) - 30) * 255U / 710U;
        draw_fx_knob(i, value, pad_fx_labels[i]);
    }
}

static void draw_tape_fx_knobs(const struct tape *t)
{
    for (unsigned i = 0; i < 5; ++i)
        draw_fx_knob(i, tape_fx_value(t, i), tape_fx_names[i]);
}

static int fx_popup_visible(const struct tape_ui *ui)
{
    if (ui->dbg[0]) return 0;
    if (ui->page == PAGE_PADFX)
        return ui->pad_fx_value_active && (int32_t)(ui->pad_fx_value_until - ui->now_ms) > 0;
    return ui->page == PAGE_TAPEFX && ui->tape_fx_value_active &&
           (int32_t)(ui->tape_fx_value_until - ui->now_ms) > 0;
}

static void draw_fx_popup(const struct tape_ui *ui)
{
    if (!fx_popup_visible(ui)) return;
    int pad_fx = ui->page == PAGE_PADFX;
    unsigned index = pad_fx ? ui->pad_fx_value_index : ui->tape_fx_value_index;
    char value[4];
    *put_u(value, pad_fx ? pad_fx_value(ui, index) : tape_fx_value(ui->tape, index), 3) = 0;
    fill(0, CASSETTE_LCD_Y, TAPE_UI_W, CASSETTE_LCD_H, BACK);
    centered_text(0, TAPE_UI_W, 15, pad_fx ? pad_fx_names[index] : tape_fx_names[index], 3, DIM);
    centered_text(0, TAPE_UI_W, 48, value, 9, ACCENT);
}

static void draw_length_overlay(const struct tape_ui *ui, unsigned x, unsigned y,
                                unsigned width, unsigned height)
{
    if (ui->page != PAGE_TAPE || !ui->length_overlay_active ||
        (int32_t)(ui->length_overlay_until - ui->now_ms) <= 0) return;
    unsigned spacing = 8U + tape_seconds(ui->tape) - TAPE_MIN_SECONDS;
    unsigned center = x + width / 2U;
    fill(center, y + height - 5U, 1, 5, LENGTH_TICK);
    for (unsigned offset = spacing; offset < width / 2U; offset += spacing) {
        fill(center - offset, y + height - 5U, 1, 5, LENGTH_TICK);
        fill(center + offset, y + height - 5U, 1, 5, LENGTH_TICK);
    }
}

#ifdef TAPE_DEVICE
static void draw_battery_adc(const struct tape_ui *ui)
{
    unsigned x = ui->page == PAGE_SYNTH ? 6U : 166U;
    unsigned y = ui->page == PAGE_SYNTH ? 70U :
                 ui->page == PAGE_SAMPLES || ui->page == PAGE_SAVE ? 4U : 118U;
    char label[9], *d = put_str(label, "ADC ");
    if (ui->battery_frame <= 1023U) d = put_u(d, ui->battery_frame, 4);
    else d = put_str(d, "ERR");
    *d = 0;
    fill(x, y, 72, 14, BACK);
    fill(x + 2U, y + 2U, 14, 9, DIM);
    fill(x + 3U, y + 3U, 12, 7, BACK);
    fill(x + 6U, y + 6U, 6, 1, DIM);
    fill(x + 16U, y + 4U, 2, 5, DIM);
    text(x + 20U, y + 3U, label, 1, TEXT);
}
#endif

void tape_ui_paint(const struct tape_ui *ui, unsigned y0, unsigned rows, uint16_t *pixels)
{
    const struct tape *t = ui->tape;
    band.y0 = y0; band.rows = rows; band.px = pixels;
    if (ui->splash_active) {
        splash_paint(ui);
        return;
    }
    fill(0, y0, TAPE_UI_W, rows, BACK);

    if (ui->page == PAGE_SYNTH) {
        text(12, 8, "BIAS HEAD", 2, ACCENT);
#ifdef TAPE_DEVICE
        if (tape_synth_preparing(t)) right_text(52, "LOADING", 1, AMBER);
        if (ui->audio_overload) right_text(62, "AUDIO OVERRUN", 1, RED);
#endif
        text(12, 34, ui->synth_bank == 0 ? "1/4  OSCILLATOR" :
             ui->synth_bank == 1 ? "2/4  MAGNETIC CORE" :
             ui->synth_bank == 2 ? "3/4  HEAD FEEDBACK" : "4/4  MOTION", 1, DIM);
        unsigned count = ui->synth_bank == 1 ? 4U : 5U;
        for (unsigned i = 0; i < count; ++i)
            draw_synth_dial(t, ui->synth_bank, i,
                            synth_dial_name(ui->synth_bank, i));
        if (t->synth_record_full)
            text(12, 52, "TAPE FULL", 1, RED);
        else if (t->grain_enabled && t->rec)
            text(12, 52, "MICRO: REC BLOCKED", 1, RED);
        draw_synth_popup(ui);
#ifdef TAPE_DEVICE
        draw_battery_adc(ui);
#endif
        return;
    }

    if (ui->page == PAGE_SAMPLES) {
        unsigned bank = ui->sel_pad >> 3;
        text(12, 4, bank ? "SAMPLES B" : "SAMPLES A", 2, ACCENT);
        text(54, 26, "VOL", 1, DIM); text(102, 26, "RVB", 1, DIM);
        text(150, 26, "DLY", 1, DIM); text(198, 26, "PIT", 1, DIM);
        for (unsigned row = 0; row < 8; ++row) {
            unsigned i = bank * 8U + row;
            const struct tape_pad *p = &t->pad[i];
            unsigned y = 38 + row * 21;
            int selected = i == ui->sel_pad;
            fill(6, y - 2, 228, 19, selected ? TRACK : BACK);
            fill(8, y, 4, 15, pad_col(i));
            char line[24], *d = put_u(line, i + 1U, 2);
            *d++ = ' '; d = put_u(d, p->level, 3);
            *d++ = ' '; d = put_u(d, p->reverb, 3);
            *d++ = ' '; d = put_u(d, p->delay, 3);
            *d++ = ' ';
            d = put_fixed(d, p->pitch * 100, 2, 2);
            d -= 3;
            *d = 0;
            text(18, y, line, 2, selected ? ACCENT : p->src.frames ? TEXT : DIM);
        }
        text(6, 219, "E0 PAD E2 VOL E3 RVB E4 DLY E5 PIT", 1, DIM);
        text(6, 231, "KEYS 1-16 PLAY   GLO FLIPS A/B", 1, DIM);
#ifdef TAPE_DEVICE
        draw_battery_adc(ui);
#endif
        return;
    }

    if (ui->page == PAGE_SAVE) {
        int error = slot_notice_visible(ui) && ui->slot_notice >= SLOT_NOTICE_SAVE_ERROR;
        text(12, 4, error ? (ui->slot_notice == SLOT_NOTICE_SAVE_ERROR ? "SAVE ERROR" : "LOAD ERROR") :
             "CASSETTES", 2, error ? RED : ACCENT);
        for (unsigned i = 0; i < TAPE_SAVE_SLOTS; ++i) {
            const struct tape_slot *slot = tape_slot_get(t, i);
            unsigned y = 24 + i * 18;
            int selected = i == ui->slot_sel;
            fill(8, y - 1, 224, 16, selected ? TRACK : BACK);
            char line[24], *d = put_u(line, i + 1U, 2);
            if (!error && slot_notice_visible(ui) && i == ui->slot_notice_index) {
                *d = 0;
                text(16, y, line, 2, selected ? ACCENT : DIM);
                centered_text(8, 224, y, ui->slot_notice == SLOT_NOTICE_SAVING ? "SAVING" : "LOADING",
                              2, GREEN);
                continue;
            }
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
        text(6, 231, "EMPTY LOADS A BLANK LOOP", 1, DIM);
#ifdef TAPE_DEVICE
        draw_battery_adc(ui);
#endif
        return;
    }

    if (!fx_popup_visible(ui))
        for (unsigned row = y0; row < y0 + rows; ++row) {
            if (row < CASSETTE_LCD_Y || row >= CASSETTE_LCD_Y + CASSETTE_LCD_H) continue;
            for (unsigned x = 0; x < TAPE_UI_W; ++x)
                pixels[(row - y0) * TAPE_UI_W + x] =
                    cassette_lcd_pixel(&ui->cass, x, row - CASSETTE_LCD_Y);
        }
    char line[40], *d;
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
    for (unsigned i = 0; i < TAPE_MAIN_PAGES; ++i)
        fill(206 + i * 8, 144, 6, 6, i == ui->page ? ACCENT : TRACK);

    /* Progress bar: elapsed fill, dubbed hits, playhead. */
    const unsigned bx = 12, bw = 216, bh = 14;
    unsigned head = (unsigned)((uint64_t)tape_progress_permille(t) * (bw - 3) / 1000);
    unsigned bars = ui->page == PAGE_SCRUB ? 2U : 1U;
    for (unsigned bar = 0; bar < bars; ++bar) {
        unsigned by = 160 + bar * 24;
        fill(bx, by, bw, bh, TRACK);
        fill(bx, by, head, bh, FILLED);
        draw_length_overlay(ui, bx, by, bw, bh);
        if (ui->beat_grid && t->length) {
            uint64_t beat_frames = (uint64_t)TAPE_RATE * 60U / ui->bpm;
            for (uint64_t f = 0, n = 0; f < t->length; f += beat_frames, ++n)
                fill(bx + 1 + (unsigned)(f * (bw - 4) / t->length), by + bh - (n & 3U ? 3 : 6), 1, n & 3U ? 3 : 6, WHITE);
        }
        for (unsigned i = 0; i < ui->marker_count; ++i) {
            unsigned pad = ui->marker_pad[i];
            int synth = pad == TAPE_SYNTH_PAD;
            if (bars == 2 && synth != (int)bar) continue;
            fill(bx + 1 + (unsigned)((uint32_t)ui->marker_pos[i] * (bw - 4) / 1000), by + 1, 2, bh - 2,
                 bars == 2 && synth ? LAVENDER : pad_col(pad < TAPE_PADS ? pad : 0U));
        }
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
    }

    d = line;
    if (ui->page != PAGE_SCRUB && (!ui->synth_selected || ui->page == PAGE_SHUTTLE)) {
        d = put_str(d, "SPD ");
        d = put_fixed(d, (int)(((int64_t)t->speed_q16 * 100) / 65536), 2, 1);
        d = put_str(d, "X");
    }
    if (ui->page != PAGE_TAPE && ui->page != PAGE_SCRUB) {
        d = put_str(d, d == line ? "BND " : " BND ");
        d = put_fixed(d, t->bend * 7 / 100, 1, 1);
    }
    *d = 0;
    text(6, 182, line, 2, TEXT);

    if (ui->page == PAGE_TAPE) {
        unsigned freak_width = t->grain_enabled ? 180U : 146U;
        text(12, 202, "FREAK", 1, DIM);
        fill(48, 201, freak_width, 10, TRACK);
        fill(48, 201, (unsigned)t->freak * freak_width / 255U, 10, t->freak > 170 ? RED : AMBER);
        if (!t->grain_enabled) {
            char bpm_label[8], *b = put_str(bpm_label, "BPM ");
            *put_u(b, ui->bpm, 3) = 0;
            draw_toggle(213, 213, 20, ui->beat_grid);
            centered_text(192, 42, 231, bpm_label, 1, DIM);
        }
    } else if (ui->page == PAGE_SHUTTLE) {
        unsigned position = ui->shuttle_key < TAPE_KEYS ? ui->shuttle_key : TAPE_SHUTTLE_CENTER;
        for (unsigned i = 0; i < TAPE_KEYS; ++i)
            fill(12U + i * 8U, 204, 6, 4, TRACK);
        fill(12U + position * 8U, 201, 6, 10, ACCENT);
    }

    const char *hint = "";
    switch (ui->page) {
    case PAGE_TAPE:
        if (t->grain_enabled) {
            d = put_str(line, "MIC "); d = put_u(d, t->grain_ms, 3); d = put_str(d, "MS");
            d = put_str(d, t->grain_frozen ? " HOLD" : " CREEP");
            d = put_str(d, ui->synth_selected ? " SYN" : " PAD");
            hint = "E1 MOVE E2 SIZE E3 HOLD SEQ OFF";
        } else {
            d = put_str(line, ui->synth_selected ? "LOOP SYNTH" : "LOOP PADS");
        }
        *d = 0;
        break;
    case PAGE_SHUTTLE:
        d = put_str(line, "SHUTTLE ");
        if (ui->shuttle_key < TAPE_KEYS)
            d = put_fixed(d, (int)(((int64_t)tape_shuttle_speed(ui->shuttle_key) * 10) / 65536), 1, 2);
        if (t->grain_enabled) d = put_str(d, t->grain_frozen ? " HOLD" : " CREEP");
        *d = 0;
        break;
    case PAGE_SCRUB:
        d = put_str(line, "SCRUB");
        if (t->scrub_pad) { d = put_str(d, " PAD "); d = put_u(d, t->scrub_pad, 2); }
        *d = 0;
        hint = "HOLD PAD TO ERASE ITS HITS";
        break;
    default:
        line[0] = 0;
        hint = "";
        break;
    }
    if (ui->page == PAGE_TAPEFX && (!t->tape_fx_enabled || ui->tape_fx_notice)) {
        const char *label = "TAPE EFFECTS";
        unsigned width = string_length(label) * 12U;
        text(6, 218, label, 2, ACCENT);
        draw_toggle(6U + width + 21U, 225, 12, t->tape_fx_enabled);
    } else if (ui->page == PAGE_TAPEFX) {
        draw_tape_fx_knobs(t);
    } else if (ui->page == PAGE_PADFX) {
        draw_pad_fx_knobs(ui);
    } else {
        unsigned title_y = ui->page == PAGE_SHUTTLE ||
                           (ui->page == PAGE_TAPE && !t->grain_enabled) ? 218U : 214U;
        text(6, title_y, line, 2, ACCENT);
        text(6, 231, hint, 1, DIM);
    }
    draw_fx_popup(ui);
    if (ui->dbg[0]) text(2, 2, ui->dbg, 1, RED);
#ifdef TAPE_DEVICE
    if (ui->audio_overload) {
        if (ui->page == PAGE_TAPEFX || ui->page == PAGE_PADFX) {
            fill(2, 117, 84, 11, BACK);
            text(6, 119, "AUDIO OVERRUN", 1, RED);
        } else text(150, 14, "AUDIO OVERRUN", 1, RED);
    }
    draw_battery_adc(ui);
#endif
}
