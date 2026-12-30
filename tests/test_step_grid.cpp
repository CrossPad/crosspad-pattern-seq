// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the Sequencer's STEP editor (seq_editor.cpp) on LVGL, with the
// harness of test_hold.cpp. STEP's sixteen keys are sixteenths whatever GRID
// says: at each GRID value a note put on any of the sixteen
// steps is the selected one -- white frame, NUDGE and VEL show it and change
// it -- by finger and by the encoder's cursor.
// Built by CMakeLists.txt. Exit 0 = passed.
#include "crosspad-gui/twin/place.h"
#include "seq_internal.h"

#include "crosspad-gui/components/transport_bar.h"
#include "crosspad-gui/platform/IGuiPlatform.h"
#include "crosspad/sequencer/MetronomeNode.hpp"
#include "crosspad/pad/PadManager.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/sequencer/PatternSequencer.hpp"
#include "crosspad/transport/SequencerTransport.hpp"
#include "crosspad/transport/Transport.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr int kW = 320, kH = 240;
constexpr uint32_t kBlock = 256, kRate = 48000;
constexpr int kTapMs = 80;

int failures = 0;
void check(bool ok, const std::string& what)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

crosspad::MetronomeNode g_clock;
crosspad::PatternSequencer g_engine;
crosspad::SequencerController g_ctrl;
crosspad::PadManager g_pads;
lv_group_t* g_group = nullptr;
lv_indev_t* g_encoder = nullptr;

uint32_t g_ms = 0;
uint32_t tick_cb() { return g_ms; }
uint16_t g_fb[kW * kH];
bool g_down = false;
lv_point_t g_at = {0, 0};
bool g_encDown = false;
int g_encDiff = 0;

void flush_cb(lv_display_t* d, const lv_area_t* a, uint8_t* px)
{
    const uint16_t* s = (const uint16_t*)px;
    for (int y = a->y1; y <= a->y2; y++)
        for (int x = a->x1; x <= a->x2; x++) g_fb[y * kW + x] = *s++;
    lv_display_flush_ready(d);
}
void touch_cb(lv_indev_t*, lv_indev_data_t* data)
{
    data->point = g_at;
    data->state = g_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
void encoder_cb(lv_indev_t*, lv_indev_data_t* data)
{
    data->enc_diff = (int16_t)g_encDiff;
    g_encDiff = 0;
    data->state = g_encDown ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

/* The board for @p ms: LVGL, the app's 40 ms timer, and the audio clock. */
void run(int ms)
{
    static std::vector<float> out(kBlock * 2);
    static uint32_t owed = 0;
    for (int i = 0; i < ms; i += 5) {
        g_ms += 5;
        owed += kRate * 5 / 1000;
        while (owed >= kBlock) { g_clock.mix(out.data(), kBlock); g_engine.poll(); owed -= kBlock; }
        if (g_ms % 40 == 0) seqapp::editor_tick();
        lv_timer_handler();
    }
}
void finger(int x, int y, int ms)
{
    g_at = {(int32_t)x, (int32_t)y};
    g_down = true;
    run(ms);
    g_down = false;
    run(120);
}
void encoder_press(int ms)
{
    g_encDown = true;
    run(ms);
    g_encDown = false;
    run(120);
}

/* The label showing @p text now, or null. */
lv_obj_t* find_text(lv_obj_t* o, const char* text)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return nullptr;
    if (lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), text)) return o;
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        if (lv_obj_t* r = find_text(lv_obj_get_child(o, i), text)) return r;
    return nullptr;
}
/* The middle of the key a label sits on. */
lv_point_t key_of(lv_obj_t* label)
{
    lv_area_t a;
    lv_obj_get_coords(lv_obj_get_parent(label), &a);
    return {(a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2};
}

/* The value a green-row key shows under its caption @p key ("VEL" -> "100"). */
std::string value_of(lv_obj_t* root, const char* key)
{
    lv_obj_t* cap = find_text(root, key);
    if (!cap) return "(no key)";
    lv_obj_t* tile = lv_obj_get_parent(cap);
    for (uint32_t i = 0; i < lv_obj_get_child_count(tile); i++) {
        lv_obj_t* c = lv_obj_get_child(tile, i);
        if (c != cap && lv_obj_check_type(c, &lv_label_class)) return lv_label_get_text(c);
    }
    return "(no value)";
}
/* Tap the middle of the key captioned @p key. */
void tap_key(lv_obj_t* root, const char* key)
{
    lv_obj_t* cap = find_text(root, key);
    check(cap != nullptr, std::string("the ") + key + " key is on the row");
    if (!cap) return;
    const lv_point_t p = key_of(cap);
    finger(p.x, p.y, kTapMs);
}
/* One half of a split key: NUDGE and VEL have a - and a + under the caption. */
void tap_half(lv_obj_t* root, const char* key, bool plus)
{
    lv_obj_t* cap = find_text(root, key);
    if (!cap) { check(false, std::string("the ") + key + " key is on the row"); return; }
    lv_area_t a;
    lv_obj_get_coords(lv_obj_get_parent(cap), &a);
    finger(plus ? a.x2 - 9 : a.x1 + 9, a.y1 + 19, kTapMs);
}

/* STEP's geometry (seq_editor.cpp) on this 320 x 240: the editor starts at
 * y 56, 8 rows of 23 px, pad 1 on the first; step i's key is 12 px wide from
 * step_x(i). The ruler above it has the view's three keys, 14 px each. */
constexpr int kEditorY = 56, kRowH = 23;
int step_x(int i) { return (int)(95 + (i / 4) * 56.5f + (i % 4) * 13.5f); }
enum { GRID, STEP, PAD };
void tap_view(int v) { finger(1 + v * 14 + 6, 48, kTapMs); }
void tap_step(int row, int i) { finger(step_x(i) + 6, kEditorY + row * kRowH + 11, kTapMs); }
/* The white frame of the selection, read on its left edge. */
bool framed(int row, int i)
{
    const uint16_t px = g_fb[(kEditorY + row * kRowH + 11) * kW + step_x(i) - 1];
    return px == lv_color_to_u16(lv_color_hex(0xE8EAED));
}

/* The screen as a PPM, when SEQ_SHOT names a file: for a look at what the test saw. */
void shot()
{
    const char* path = std::getenv("SEQ_SHOT");
    FILE* f = path ? std::fopen(path, "wb") : nullptr;
    if (!f) return;
    std::fprintf(f, "P6\n%d %d\n255\n", kW, kH);
    for (int i = 0; i < kW * kH; i++) {
        const uint16_t c = g_fb[i];
        const uint8_t rgb[3] = {(uint8_t)((c >> 11) * 255 / 31), (uint8_t)(((c >> 5) & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31)};
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

struct Got { int count = 0; uint32_t t = 0; uint8_t vel = 0; };
/* Pad @p pad's notes in the scene: how many, and the last one. */
Got notes_of(uint8_t pad)
{
    Got g;
    const uint8_t sc = g_ctrl.getActiveScene();
    for (uint16_t i = 0; i < g_ctrl.getSceneEventCount(sc); i++) {
        uint32_t t = 0, len = 0;
        uint8_t p = 0, v = 0;
        if (g_ctrl.getSceneNote(sc, i, t, len, p, v) && p == pad) { g.count++; g.t = t; g.vel = v; }
    }
    return g;
}

}  // namespace

/* ── the app's half (SequencerApp.cpp), as little of it as the screen asks ── */
namespace seqapp {
crosspad::SequencerController* seq() { return crosspad::getPlatformServices().sequencer; }
crosspad::ISongEngine* songs() { return nullptr; }
bool running() { return g_ctrl.getState() == crosspad::SequencerState::Running; }
bool in_track() { return false; }
lv_color_t track_ink() { return lv_color_hex(0xFFB000); }
bool tempo_from_host() { return false; }
bool src_is_instrument() { return false; }
void lane_name(uint8_t pad, char* buf, size_t n) { std::snprintf(buf, n, "PAD %u", (unsigned)pad + 1); }
void scene_window_open() {}
bool scene_window_shown() { return false; }
lv_group_t* main_group() { return g_group; }
lv_indev_t* encoder() { return g_encoder; }
}  // namespace seqapp

/* ── crosspad-gui's nav_group asks these two; no shared bar and no platform here ── */
namespace crosspad_gui {
bool transportbar_owns(const lv_obj_t*) { return false; }
namespace app_feed { bool following() { return false; } }
int32_t Place::number(int32_t v, int32_t, int32_t) { return v; }
IGuiPlatform* guiPlatformOrNull() { return nullptr; }
}  // namespace crosspad_gui

int main()
{
    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t* disp = lv_display_create(kW, kH);
    static uint8_t buf[kW * 40 * 2];
    lv_display_set_buffers(disp, buf, nullptr, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_indev_t* touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, touch_cb);
    g_group = lv_group_create();
    g_encoder = lv_indev_create();
    lv_indev_set_type(g_encoder, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_read_cb(g_encoder, encoder_cb);
    lv_indev_set_group(g_encoder, g_group);

    g_clock.onPrepare(kBlock, kRate);
    g_clock.setBpm(120.0f);
    g_engine.attach(&g_clock);
    g_engine.resetScenes();
    g_engine.setController(&g_ctrl);
    g_ctrl.init(g_engine);
    g_ctrl.setSceneBars(g_ctrl.getActiveScene(), 2);
    crosspad::getPlatformServices().sequencer = &g_ctrl;
    crosspad::getPlatformServices().padManager = &g_pads;
    crosspad::transportClaim(crosspad::sequencerTransport());

    lv_obj_t* root = lv_screen_active();
    seqapp::editor_create(root);
    run(200);

    const int T16 = crosspad::SequencerLimits::PPQ / 4;
    tap_view(STEP);
    check(find_text(root, "MODE") != nullptr && value_of(root, "GRID") == "1/16", "the screen opens on GRID 1/16");

    /* GRID's five values from 1/16 round to it, all sixteen steps at each. */
    const char* const grids[] = {"1/16T", "1/32", "1/8", "1/8T", "1/16"};
    for (const char* grid : grids) {
        tap_key(root, "GRID");
        check(value_of(root, "GRID") == grid, std::string("GRID is ") + grid);
        tap_key(root, "MODE");
        check(value_of(root, "MODE") == "EDIT", "MODE is EDIT");
        const std::string at = std::string("GRID ") + grid + ", step ";
        for (int i = 0; i < 16; i++) {
            const std::string s = at + std::to_string(i + 1) + ": ";
            const uint32_t t0 = (uint32_t)(i * T16);
            tap_step(0, i);
            Got g = notes_of(0);
            check(g.count == 1 && g.t == t0 && g.vel == 100, s + "a tap puts a note on it");
            check(framed(0, i), s + "the note has the selection's frame");
            check(value_of(root, "NUDGE") == "0", s + "NUDGE shows 0, got " + value_of(root, "NUDGE"));
            check(value_of(root, "VEL") == "100", s + "VEL shows 100, got " + value_of(root, "VEL"));
            tap_half(root, "VEL", false);
            g = notes_of(0);
            check(g.vel == 90 && value_of(root, "VEL") == "90", s + "VEL - takes 10 off, note at " + std::to_string(g.vel));
            tap_half(root, "NUDGE", true);
            g = notes_of(0);
            check(g.t == t0 + 1 && value_of(root, "NUDGE") == "+1",
                  s + "NUDGE + moves it a tick, note at " + std::to_string(g.t) + ", key " + value_of(root, "NUDGE"));
            /* Past where GRID 1/32 would round it to the next line: still this step's. */
            for (int k = 0; k < 7; k++) tap_half(root, "NUDGE", true);
            g = notes_of(0);
            check(g.t == t0 + 8 && value_of(root, "NUDGE") == "+8" && framed(0, i),
                  s + "eight ticks on it is still selected, note at " + std::to_string(g.t) + ", key " + value_of(root, "NUDGE"));
            tap_key(root, "QNT");
            g = notes_of(0);
            check(g.t == t0 && value_of(root, "NUDGE") == "0", s + "QNT puts it back on the step, note at " + std::to_string(g.t));
            tap_step(0, i);
            check(notes_of(0).count == 0, s + "a tap on the selected note takes it away");
        }

        /* The encoder's cursor, step 1 to step 2 of pad 2, and a click there. */
        tap_step(1, 0);
        tap_step(1, 0);
        check(notes_of(1).count == 0, at + "1 of pad 2 is the cursor, empty");
        lv_point_t mid = {200, kEditorY + 100};
        lv_obj_t* editor = lv_indev_search_obj(root, &mid);
        check(editor && lv_obj_get_group(editor) == g_group, "the editor is in the encoder's group");
        if (editor && lv_obj_get_group(editor) == g_group) {
            lv_group_focus_obj(editor);
            lv_group_set_editing(g_group, true);
            g_encDiff = 1;
            run(120);
            encoder_press(kTapMs);
            const Got g = notes_of(1);
            check(g.count == 1 && g.t == (uint32_t)T16, at + "2 by the encoder: a click puts a note on it");
            check(value_of(root, "VEL") == "100", at + "2 by the encoder: VEL shows 100, got " + value_of(root, "VEL"));
            encoder_press(kTapMs);
            check(notes_of(1).count == 0, at + "2 by the encoder: a second click takes it away");
            lv_group_set_editing(g_group, false);
        }
        tap_key(root, "MODE");
        check(value_of(root, "MODE") == "SEQ", "MODE is SEQ");
    }

    /* GRID changed, and the view, with a note of step 2 selected: it stays the
     * selected one. */
    tap_key(root, "MODE");
    tap_step(0, 1);
    check(value_of(root, "VEL") == "100", "step 2 selected at GRID 1/16");
    tap_key(root, "MODE");
    for (int i = 0; i < 3; i++) tap_key(root, "GRID");
    check(value_of(root, "GRID") == "1/8", "GRID to 1/8 in STEP");
    tap_key(root, "MODE");
    check(value_of(root, "VEL") == "100" && framed(0, 1), "step 2 is still selected at GRID 1/8");
    shot();
    tap_view(GRID);
    check(value_of(root, "VEL") == "100", "and in GRID view, VEL " + value_of(root, "VEL"));
    tap_view(PAD);
    check(value_of(root, "VEL") == "100", "and in PAD view, VEL " + value_of(root, "VEL"));
    tap_view(STEP);
    check(value_of(root, "VEL") == "100" && framed(0, 1), "and back in STEP");

    /* Bar 2's first step nudged ten ticks before the bar line: at GRID 1/32
     * that is a cell of bar 1. The cursor stays in the bar on show, so what the
     * encoder puts in goes there. */
    tap_key(root, "MODE");
    tap_key(root, "POS");
    for (int i = 0; i < 4; i++) tap_key(root, "GRID");
    check(value_of(root, "GRID") == "1/32", "GRID to 1/32, bar 2 on show");
    tap_key(root, "MODE");
    tap_step(2, 0);
    for (int k = 0; k < 10; k++) tap_half(root, "NUDGE", false);
    const uint32_t bar2 = (uint32_t)(16 * T16);
    check(notes_of(2).t == bar2 - 10, "the note is ten ticks before bar 2");
    tap_view(GRID);
    lv_point_t mid = {200, kEditorY + 100};
    lv_group_focus_obj(lv_indev_search_obj(root, &mid));
    lv_group_set_editing(g_group, true);
    encoder_press(kTapMs);
    const Got g = notes_of(2);
    check(g.count == 2 && g.t == bar2, "a click in GRID puts a note on bar 2's first cell, note at " + std::to_string(g.t));

    seqapp::editor_destroy();
    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
