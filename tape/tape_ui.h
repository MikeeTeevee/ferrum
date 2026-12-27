/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#ifndef TAPE_UI_GUARD
#define TAPE_UI_GUARD
#include <stdint.h>
#include "tape.h"
#include "cassette.h"

/* Same layout as struct fm1_controls, so the device passes it straight through. */
struct tape_controls {
    uint32_t keys, buttons;
    int16_t encoders[7];
    uint16_t knob;
};

/* Panel button numbers, as in the reference firmware. */
enum {
    BTN_OCT_DOWN, BTN_OCT_UP, BTN_FX, BTN_SEL, BTN_ENV, BTN_LFO, BTN_EDIT,
    BTN_GLO, BTN_HOME, BTN_SAVE, BTN_ARP, BTN_SEQ, BTN_PLAY, BTN_REC
};
enum tape_page {
    PAGE_TAPE, PAGE_PADFX, PAGE_SHUTTLE, PAGE_TAPEFX,
    PAGE_SAMPLES, PAGE_SAVE, PAGE_SYNTH, PAGE_SCRUB, PAGE_COUNT
};
enum { TAPE_MAIN_PAGES = 4 };
enum { TAPE_SHUTTLE_CENTER = 13, TAPE_KEYS = 27, TAPE_UI_W = 240, TAPE_UI_H = 240 };
enum { TAPE_SPLASH_MS = 5000 };

struct tape_ui {
    struct tape *tape;
    struct cassette cass;
    uint8_t page, sel_pad, transport, shuttle_key, save_cleared, save_entry, slot_sel;
    uint8_t synth_selected, synth_bank;
    uint8_t beat_grid;                         /* display only: beat markers on the progress bar */
    uint16_t bpm;
    int8_t scrub_key;
    uint32_t prev_keys, prev_buttons, save_down_at, now_ms, synth_value_until, tape_fx_enabled_at;
    uint32_t tape_fx_value_until, pad_fx_value_until, length_overlay_until, slot_notice_until;
    uint32_t loop_wraps_seen;
    uint32_t splash_started_at, splash_frame, splash_blocked_keys, splash_blocked_buttons;
    uint8_t splash_active, splash_clock_started, audio_overload;
#ifdef TAPE_DEVICE
    uint16_t battery_adc, battery_frame;
#endif
    char dbg[40];   /* optional device status line, drawn top-left when set */
    uint8_t synth_value_active, synth_value_bank, synth_value_index, tape_fx_notice;
    uint8_t tape_fx_value_active, tape_fx_value_index, length_overlay_active;
    uint8_t pad_fx_value_active, pad_fx_value_index, slot_notice, slot_notice_index;
    uint16_t marker_pos[TAPE_MAX_HITS];
    uint8_t marker_pad[TAPE_MAX_HITS];
    unsigned marker_count;
};

void tape_ui_init(struct tape_ui *ui, struct tape *tape);
/* Control task, every few ms. */
void tape_ui_update(struct tape_ui *ui, const struct tape_controls *c, uint32_t now_ms);
/* About 30 times a second: advance the cassette and refresh the progress markers. */
void tape_ui_frame(struct tape_ui *ui);
/* Compose `rows` full-width LCD rows starting at y0 into pixels[240 * rows]. */
void tape_ui_paint(const struct tape_ui *ui, unsigned y0, unsigned rows, uint16_t *pixels);
/* Panel button LEDs: bit n lights button n. */
uint32_t tape_ui_leds(const struct tape_ui *ui);
/* Shuttle speed for a key, Q16 tape speed (key 13 = normal play). */
int32_t tape_shuttle_speed(unsigned key);
#endif
