/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include <stdio.h>
#include "tape.h"
#define FM1_BLOCK_H
#include "../tape/tape_app.c"

static uint32_t clock_ms;
static int dma_pending;
static unsigned submissions;
static uint32_t submitted_rows;
static uint16_t battery_reading = 580;

void fm1_controls_init(void) {}
void fm1_controls_read(struct fm1_controls *state) {
    memset(state, 0, sizeof *state);
    state->battery = battery_reading;
}
void fm1_led_set(unsigned key, int on) { (void)key; (void)on; }
void fm1_screen_init(void) {}
uint32_t fm1_millis(void) { return clock_ms; }
int groove_master_update(unsigned adc) { (void)adc; return 0; }
int fm1_screen_pending(void) { return dma_pending; }
int fm1_screen_submit(unsigned x, unsigned y, unsigned w, unsigned h,
                      uint16_t *pixels, size_t count)
{
    (void)pixels;
    if (dma_pending || x || y >= 240U || y % 8U || w != 240 ||
        h != 8 || count != 240U * 8U) {
        fprintf(stderr, "invalid or overlapping LCD submission\n");
        return -1;
    }
    ++submissions;
    submitted_rows |= 1U << (y / 8U);
    dma_pending = 1;
    return 0;
}

static int finish_frame(void)
{
    for (unsigned i = 0; i < 64 && frame_active; ++i) {
        dma_pending = 0;
        tape_app_step();
    }
    return !frame_active;
}

static int test_battery_render(void)
{
    static uint16_t full[240 * 240], changed[240 * 240], band_pixels[240 * 8];
    ui.splash_active = 0;
    for (unsigned page = 0; page < PAGE_COUNT; ++page) {
        unsigned x0 = page == PAGE_SYNTH ? 6U : 166U;
        unsigned y0 = page == PAGE_SYNTH ? 70U :
                      page == PAGE_SAMPLES || page == PAGE_SAVE ? 4U : 118U;
        ui.page = (uint8_t)page;
        ui.battery_frame = 580;
        tape_ui_paint(&ui, 0, 240, full);
        if (full[(y0 + 2U) * 240U + x0 + 2U] != 0x738e ||
            full[(y0 + 3U) * 240U + x0 + 3U] != 0) {
            fprintf(stderr, "battery outline missing on page %u\n", page);
            return 1;
        }
        for (unsigned y = 0; y < 240; y += 8) {
            tape_ui_paint(&ui, y, 8, band_pixels);
            if (memcmp(band_pixels, full + y * 240, sizeof band_pixels)) {
                fprintf(stderr, "battery display differs across bands on page %u\n", page);
                return 1;
            }
        }
        ui.battery_frame = 621;
        tape_ui_paint(&ui, 0, 240, changed);
        unsigned changes = 0;
        for (unsigned y = 0; y < 240; ++y)
            for (unsigned x = 0; x < 240; ++x)
                if (full[y * 240 + x] != changed[y * 240 + x]) {
                    if (x < x0 || x >= x0 + 72U || y < y0 || y >= y0 + 14U) {
                        fprintf(stderr, "battery reading changed other content on page %u\n", page);
                        return 1;
                    }
                    ++changes;
                }
        if (!changes) {
            fprintf(stderr, "battery reading did not change on page %u\n", page);
            return 1;
        }
        ui.battery_frame = UINT16_MAX;
        tape_ui_paint(&ui, 0, 240, changed);
        if (!memcmp(full, changed, sizeof full)) {
            fprintf(stderr, "invalid battery reading was not reported on page %u\n", page);
            return 1;
        }
    }
    ui.dbg[0] = 0;
    ui.battery_frame = 580;
    ui.tape_fx_value_active = 1;
    ui.tape_fx_value_index = 2;
    ui.tape_fx_value_until = 2600;
    ui.pad_fx_value_active = 1;
    ui.pad_fx_value_index = 3;
    ui.pad_fx_value_until = 2600;
    ui.now_ms = 100;
    for (unsigned page = PAGE_PADFX; page <= PAGE_TAPEFX; page += PAGE_TAPEFX - PAGE_PADFX) {
        ui.page = (uint8_t)page;
        ui.audio_overload = 0;
        tape_ui_paint(&ui, 0, 240, full);
        ui.audio_overload = 1;
        tape_ui_paint(&ui, 0, 240, changed);
        unsigned warning_pixels = 0;
        for (unsigned y = 119; y < 126; ++y)
            for (unsigned x = 6; x < 84; ++x)
                if (changed[y * 240 + x] == 0xf800) ++warning_pixels;
        for (unsigned y = 4; y < 117; ++y)
            for (unsigned x = 0; x < 240; ++x)
                if (full[y * 240 + x] != changed[y * 240 + x]) {
                    fprintf(stderr, "audio warning overlaps FX readout on page %u\n", page);
                    return 1;
                }
        for (unsigned y = 117; y < 132; ++y)
            for (unsigned x = 96; x < 238; ++x)
                if (full[y * 240 + x] != changed[y * 240 + x]) {
                    fprintf(stderr, "audio warning overlaps pad or battery on page %u\n", page);
                    return 1;
                }
        if (!warning_pixels) {
            fprintf(stderr, "audio warning missing from FX page %u\n", page);
            return 1;
        }
    }
    return 0;
}

int main(void)
{
    static int32_t output[FM1_BLOCK_WORDS];
    static uint16_t screen[240 * 240];
    static uint16_t splash_band[240 * 8];
    tape_app_init();
    tape_ui_paint(&ui, 0, 240, screen);
    if (screen[36 * 240 + 78] != 0xbfe9 ||
        screen[36 * 240 + 20] == 0xbfe9) {
        fprintf(stderr, "device startup logo is missing or malformed\n");
        return 1;
    }
    for (unsigned y = 0; y < 240; y += 8) {
        tape_ui_paint(&ui, y, 8, splash_band);
        if (memcmp(splash_band, screen + y * 240, sizeof splash_band)) {
            fprintf(stderr, "device startup splash differs across display bands\n");
            return 1;
        }
    }
    for (unsigned i = 0; i < TAPE_DELAY_FRAMES; ++i) tape.delay_buf[i] = 777;
    pads_step();
    pads_step();
    for (unsigned i = 0; i < TAPE_DELAY_FRAMES; ++i) {
        if (tape.delay_buf[i] != 777) {
            fprintf(stderr, "startup pad generation changed the audio delay buffer\n");
            return 1;
        }
    }
    tape.synth_keys = 1;
    tape_app_render(output);
    for (unsigned step = 0; step < 32; ++step) tape_synth_prepare(&tape);
    int audible = 0;
    for (unsigned block = 0; block < 8; ++block) {
        tape_app_render(output);
        for (unsigned i = 0; i < FM1_BLOCK_WORDS; ++i) audible |= output[i] != 0;
    }
    if (!pad_generating || !audible) {
        fprintf(stderr, "live synth was muted while startup pads were loading\n");
        return 1;
    }
    for (unsigned step = 0; step < 3000 && pad_next < 16; ++step) pads_step();
    for (unsigned pad = 0; pad < 16; ++pad) {
        if (!tape.pad[pad].src.frames) {
            fprintf(stderr, "background generation did not publish pad %u\n", pad);
            return 1;
        }
    }
    clock_ms = 33;
    tape_app_step();
    tape_app_step();
    if (ui.battery_adc != 580 || ui.battery_frame != 580) {
        fprintf(stderr, "initial battery reading was not displayed\n");
        return 1;
    }
    if (submissions != 1) {
        fprintf(stderr, "LCD buffer was reused while DMA owned it\n");
        return 1;
    }
    for (unsigned band = 1; band < 30; ++band) {
        dma_pending = 0;
        tape_app_step();
    }
    if (submissions != 30 || frame_active) {
        fprintf(stderr, "LCD frame did not complete in 30 bands\n");
        return 1;
    }
    clock_ms = 66;
    dma_pending = -1;
    tape_app_step();
    if (strcmp(ui.dbg, "LCD ERROR") || frame_active) {
        fprintf(stderr, "LCD transport failure was not reported\n");
        return 1;
    }
    frame_active = 1;
    dma_pending = 1;
    battery_reading = 621;
    clock_ms = 533;
    tape_app_step();
    if (ui.battery_adc != 580) {
        fprintf(stderr, "battery diagnostic updated before its sampling interval\n");
        return 1;
    }
    clock_ms = 1033;
    tape_app_step();
    if (ui.battery_adc != 621 || ui.battery_frame != 580) {
        fprintf(stderr, "battery reading or frame snapshot is incorrect\n");
        return 1;
    }
    tape_ui_frame(&ui);
    if (ui.battery_frame != 621) {
        fprintf(stderr, "battery reading was not latched for the next frame\n");
        return 1;
    }
    battery_reading = UINT16_MAX;
    clock_ms = 2033;
    tape_app_step();
    tape_ui_frame(&ui);
    if (ui.battery_frame != UINT16_MAX || test_battery_render()) return 1;

    ui.splash_active = 0;
    ui.dbg[0] = 0;
    frame_active = 0;
    screen_signature_valid = 0;
    dma_pending = 0;
    submissions = 0;
    submitted_rows = 0;
    clock_ms += 33;
    tape_app_step();
    if (!finish_frame() || submissions != 30 || submitted_rows != 0x3fffffffU) {
        fprintf(stderr, "initial dirty-band frame was incomplete\n");
        return 1;
    }
    submissions = 0;
    submitted_rows = 0;
    clock_ms += 33;
    tape_app_step();
    if (!finish_frame() || submissions) {
        fprintf(stderr, "unchanged LCD frame was transmitted\n");
        return 1;
    }
    memcpy(ui.dbg, "LCD DIFF", sizeof "LCD DIFF");
    submissions = 0;
    submitted_rows = 0;
    clock_ms += 33;
    tape_app_step();
    if (!finish_frame() || !submissions || submissions >= 30) {
        fprintf(stderr, "changed LCD content did not submit only dirty bands\n");
        return 1;
    }

    tape_init(&tape);
    tape_ui_init(&ui, &tape);
    ui.splash_active = 0;
    struct tape_controls controls = {0};
    tape.nhits = 1;
    tape.hit[0] = (struct tape_hit){ .pos = TAPE_RATE, .pad = 0, .vel = 100 };
    controls.buttons = 1U << BTN_SAVE; tape_ui_update(&ui, &controls, 100);
    controls.buttons = 0; tape_ui_update(&ui, &controls, 101);
    controls.buttons = 1U << BTN_SAVE; tape_ui_update(&ui, &controls, 102);
    controls.buttons = 0; tape_ui_update(&ui, &controls, 103);
    tape_ui_paint(&ui, 0, 240, screen);
    if (ui.slot_notice_index != 0 || screen[24 * 240 + 86] != 0xbf6c) {
        fprintf(stderr, "device saving notice missing from cassette 1\n");
        return 1;
    }
    tape_app_render(output);
    if (TAPE_SAVE_SLOTS != 4 || !tape.slot[0].valid || tape.slot[0].nhits != 1) {
        fprintf(stderr, "device cassette save failed\n");
        return 1;
    }
    controls.encoders[0] = 3; tape_ui_update(&ui, &controls, 104);
    controls.encoders[0] = 0;
    controls.buttons = 1U << BTN_PLAY; tape_ui_update(&ui, &controls, 105);
    controls.buttons = 0; tape_ui_update(&ui, &controls, 106);
    tape_ui_paint(&ui, 0, 240, screen);
    if (ui.slot_notice_index != 3 || screen[78 * 240 + 78] != 0xbf6c) {
        fprintf(stderr, "device loading notice missing from cassette 4\n");
        return 1;
    }
    tape_app_render(output);
    if (ui.slot_sel != 3 || tape.nhits != 0 || tape.motion != TAPE_STOP || tape.slot[3].valid) {
        fprintf(stderr, "device blank cassette load failed\n");
        return 1;
    }
    controls.encoders[0] = -3; tape_ui_update(&ui, &controls, 107);
    controls.encoders[0] = 0;
    controls.buttons = 1U << BTN_PLAY; tape_ui_update(&ui, &controls, 108);
    controls.buttons = 0; tape_ui_update(&ui, &controls, 109);
    tape_app_render(output);
    if (tape.nhits != 1 || tape.hit[0].pos != TAPE_RATE) {
        fprintf(stderr, "device saved cassette load failed\n");
        return 1;
    }
    puts("device startup audio and LCD pacing: passed");
    return 0;
}
