// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the Sequencer's green row (seq_editor.cpp) on LVGL: a 320 x 240
// buffer for a display, a scripted finger and a scripted encoder, over
// crosspad-core's own pattern sequencer and transport. A key that does one
// thing on a tap and another on a hold must do only the hold's on a hold:
// PLAY held stops and goes back to bar one, POS held opens the scene window.
// Built by CMakeLists.txt. Exit 0 = passed.
#include "seq_internal.h"

#include "crosspad/sequencer/MetronomeNode.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/sequencer/PatternSequencer.hpp"
#include "crosspad/transport/SequencerTransport.hpp"
#include "crosspad/transport/Transport.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr int kW = 320, kH = 240;
constexpr uint32_t kBlock = 256, kRate = 48000;
/* LVGL's default long press is 400 ms; the board's finger holds 900. */
constexpr int kTapMs = 80, kHoldMs = 900;

int failures = 0;
void check(bool ok, const std::string& what)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

crosspad::MetronomeNode g_clock;
crosspad::PatternSequencer g_engine;
crosspad::SequencerController g_ctrl;
lv_group_t* g_group = nullptr;
lv_indev_t* g_encoder = nullptr;
int g_sceneWindowOpens = 0;

uint32_t g_ms = 0;
uint32_t tick_cb() { return g_ms; }
uint16_t g_fb[kW * kH];
bool g_down = false;
lv_point_t g_at = {0, 0};
bool g_encDown = false;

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
    data->enc_diff = 0;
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

using TS = crosspad::TransportState;
const char* name(TS s)
{
    switch (s) {
        case TS::Stopped: return "Stopped";
        case TS::Playing: return "Playing";
        case TS::Recording: return "Recording";
        case TS::Overdubbing: return "Overdubbing";
        default: return "Waiting";
    }
}
void check_state(TS want, const std::string& what)
{
    const TS got = crosspad::transportState();
    check(got == want, what + ": " + name(got) + (got == want ? "" : std::string(", wanted ") + name(want)));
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
void scene_window_open() { ++g_sceneWindowOpens; }
bool scene_window_shown() { return false; }
lv_group_t* main_group() { return g_group; }
lv_indev_t* encoder() { return g_encoder; }
}  // namespace seqapp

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

    /* Two bars, so POS has a bar to step to and the loop outlasts a hold. */
    g_clock.onPrepare(kBlock, kRate);
    g_clock.setBpm(120.0f);
    g_engine.attach(&g_clock);
    g_engine.resetScenes();
    g_engine.setController(&g_ctrl);
    g_ctrl.init(g_engine);
    g_ctrl.setSceneBars(g_ctrl.getActiveScene(), 2);
    crosspad::getPlatformServices().sequencer = &g_ctrl;
    crosspad::transportClaim(crosspad::sequencerTransport());

    lv_obj_t* root = lv_screen_active();
    seqapp::editor_create(root);
    run(200);

    /* PLAY is the row's first key, found by where the board's finger lands. */
    const int px = 14, py = 16;

    check_state(TS::Stopped, "at the start");
    finger(px, py, kTapMs);
    check_state(TS::Playing, "PLAY tapped from a stop");
    run(700);
    check(g_ctrl.getProgress() > 0.05f, "the pattern moved off bar one while it played");
    finger(px, py, kTapMs);
    check_state(TS::Stopped, "PLAY tapped while playing");
    check(g_ctrl.getProgress() > 0.05f, "a tap stops in place");

    finger(px, py, kTapMs);
    run(700);
    check_state(TS::Playing, "PLAY tapped again");
    finger(px, py, kHoldMs);
    check_state(TS::Stopped, "PLAY held while playing");
    check(g_ctrl.getProgress() == 0.0f, "PLAY held while playing leaves the pattern at bar one");
    run(500);
    check_state(TS::Stopped, "and half a second later");

    finger(px, py, kTapMs);
    run(700);
    finger(px, py, kTapMs);
    check(g_ctrl.getProgress() > 0.05f, "stopped in place again");
    finger(px, py, kHoldMs);
    check_state(TS::Stopped, "PLAY held from a stop");
    check(g_ctrl.getProgress() == 0.0f, "PLAY held from a stop goes back to bar one");

    /* POS: a tap steps the bar on show, a hold opens the scene window and
     * leaves the bar alone. */
    lv_obj_t* pos = find_text(root, "POS");
    check(pos != nullptr, "the POS key is on the row");
    if (pos) {
        const lv_point_t p = key_of(pos);
        check(find_text(root, "1.1") != nullptr, "POS shows bar 1");
        finger(p.x, p.y, kTapMs);
        check(find_text(root, "2.1") != nullptr, "POS tapped steps to bar 2");
        check(g_sceneWindowOpens == 0, "a tap does not open the scene window");
        finger(p.x, p.y, kHoldMs);
        check(g_sceneWindowOpens == 1, "POS held opens the scene window once");
        check(find_text(root, "2.1") != nullptr, "POS held leaves the bar on show alone");
    }

    /* The encoder: a click on the focused key is a tap, a held click is a hold. */
    lv_point_t playAt = {px, py};
    lv_obj_t* playKey = lv_indev_search_obj(root, &playAt);
    check(playKey && lv_obj_get_group(playKey) == g_group, "PLAY is in the encoder's group");
    if (playKey && lv_obj_get_group(playKey) == g_group) {
        lv_group_set_editing(g_group, false);
        lv_group_focus_obj(playKey);
        encoder_press(kTapMs);
        check_state(TS::Playing, "encoder click on PLAY from a stop");
        run(700);
        encoder_press(kHoldMs);
        check_state(TS::Stopped, "encoder held on PLAY while playing");
        check(g_ctrl.getProgress() == 0.0f, "encoder held on PLAY leaves the pattern at bar one");
    }

    seqapp::editor_destroy();
    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
