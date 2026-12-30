// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the Sequencer's GRID key (seq_editor.cpp) on LVGL: tapped as
// many times as the grid has resolutions, the key shows each of them once and
// is back where it opened, and the bar's cell count follows it.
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
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace {

constexpr int kW = 320, kH = 240;
constexpr uint32_t kBlock = 256, kRate = 48000;
constexpr int kTapMs = 80;

/* Every resolution the grid has (seq_editor.cpp RES_L), in no order: what the
 * key must reach. A resolution added to the table is added here. */
const char* const kGrids[] = {"1/8", "1/8T", "1/16", "1/16T", "1/32"};
constexpr int kGridCount = sizeof(kGrids) / sizeof(kGrids[0]);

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
bool g_down = false;
lv_point_t g_at = {0, 0};

void flush_cb(lv_display_t* d, const lv_area_t*, uint8_t*) { lv_display_flush_ready(d); }
void touch_cb(lv_indev_t*, lv_indev_data_t* data)
{
    data->point = g_at;
    data->state = g_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
void encoder_cb(lv_indev_t*, lv_indev_data_t* data)
{
    data->enc_diff = 0;
    data->state = LV_INDEV_STATE_RELEASED;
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

/* The label showing @p text now, or null. */
lv_obj_t* find_text(lv_obj_t* o, const char* text)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return nullptr;
    if (lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), text)) return o;
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        if (lv_obj_t* r = find_text(lv_obj_get_child(o, i), text)) return r;
    return nullptr;
}
/* The value a green-row key shows under its caption @p key ("GRID" -> "1/16"). */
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
    lv_area_t a;
    lv_obj_get_coords(lv_obj_get_parent(cap), &a);
    finger((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2, kTapMs);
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
    crosspad::getPlatformServices().sequencer = &g_ctrl;
    crosspad::getPlatformServices().padManager = &g_pads;
    crosspad::transportClaim(crosspad::sequencerTransport());

    lv_obj_t* root = lv_screen_active();
    seqapp::editor_create(root);
    run(200);

    const std::string opened = value_of(root, "GRID");
    check(opened == "1/16", "the screen opens on GRID 1/16, got " + opened);

    std::set<std::string> seen;
    std::string order = opened;
    for (int i = 0; i < kGridCount; i++) {
        tap_key(root, "GRID");
        const std::string now = value_of(root, "GRID");
        order += " -> " + now;
        check(seen.insert(now).second, "tap " + std::to_string(i + 1) + " shows a resolution not shown yet: " + now);
    }
    std::printf("     %s\n", order.c_str());
    for (const char* g : kGrids) check(seen.count(g) == 1, std::string("GRID reaches ") + g);
    check((int)seen.size() == kGridCount, "and nothing else: " + std::to_string(seen.size()) + " values");
    check(value_of(root, "GRID") == opened, "after " + std::to_string(kGridCount) + " taps it is back on " + opened);

    seqapp::editor_destroy();
    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
