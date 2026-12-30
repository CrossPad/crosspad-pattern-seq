// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the power button's click in the Sequencer: the whole app
// (SequencerApp.cpp and seq_editor.cpp) started as the firmware starts it, a
// scripted finger and encoder, and crosspad-gui's own powerBack(). One click
// closes one thing, and leaves the screen and the encoder as that thing's own
// close key does; with nothing open it closes the app.
// Built by CMakeLists.txt. Exit 0 = passed.
#include "crosspad-sequencer/SequencerApp.hpp"

#include "crosspad-gui/app/App.hpp"
#include "crosspad-gui/components/nav_group.h"
#include "crosspad-gui/components/power_gesture.h"
#include "crosspad-gui/components/transport_bar.h"
#include "crosspad-gui/platform/IGuiPlatform.h"
#include "crosspad/app/AppVersions.hpp"
#include "crosspad/event/SyncEventBus.hpp"
#include "crosspad/led/ILedStrip.hpp"
#include "crosspad/midi/NullMidiOutput.hpp"
#include "crosspad/pad/PadAnimator.hpp"
#include "crosspad/pad/PadLedController.hpp"
#include "crosspad/pad/PadManager.hpp"
#include "crosspad/platform/CrosspadPlatformInit.hpp"
#include "crosspad/platform/IClock.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/sequencer/MetronomeNode.hpp"
#include "crosspad/sequencer/PatternSequencer.hpp"
#include "crosspad/song/ISongEngine.hpp"
#include "crosspad/status/CrosspadStatus.hpp"

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace {

using crosspad_gui::BackResult;

constexpr int kW = 320, kH = 240;
constexpr uint32_t kBlock = 256, kRate = 48000;
/* LVGL's default long press is 400 ms. */
constexpr int kTapMs = 80, kHoldMs = 900;

int failures = 0;
void check(bool ok, const std::string& what)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

// ── the platform ───────────────────────────────────────────────────────────

uint32_t g_ms = 0;
uint32_t tick_cb() { return g_ms; }

struct TestClock : crosspad::IClock {
    int64_t getTimeUs() override { return (int64_t)g_ms * 1000; }
};
struct NoLeds : crosspad::ILedStrip {
    void begin() override {}
    void setPixel(uint16_t, crosspad::RgbColor) override {}
    void refresh() override {}
    uint16_t getPixelCount() const override { return 16; }
};
struct TestGui : crosspad_gui::IGuiPlatform {
    crosspad_gui::HeapStats getHeapStats() override { return {}; }
    uint32_t millis() override { return g_ms; }
    const char* assetPathPrefix() override { return "A:"; }
    void delayMs(uint32_t) override {}
    void sendPowerOff() override {}
    lv_indev_t* getNavigationEncoder() override { return encoder; }
    lv_indev_t* encoder = nullptr;
};

/// A song whose bounce runs until the test ends it.
struct TestSongs : crosspad::ISongEngine {
    bool requestProjects() override { return true; }
    std::vector<std::string> projects() override { return {}; }
    bool requestOpen(const std::string&) override { return true; }
    crosspad::SongOpState openState() const override { return crosspad::SongOpState::Ready; }
    crosspad::AudioSong& song() override { return song_; }
    std::recursive_mutex& songMutex() override { return mutex_; }
    void commit() override {}
    bool requestClips() override { return true; }
    std::vector<crosspad::ClipInfo> clips() override { return {}; }
    uint32_t listGeneration() const override { return 0; }
    bool requestTempo(float bpm) override { tempoAsked = bpm; return true; }
    bool bounceScene(uint8_t, uint8_t) override
    {
        status = crosspad::BounceStatus{};
        status.state = crosspad::BounceState::Running;
        status.framesTotal = 1000;
        status.framesDone = 100;
        return true;
    }
    crosspad::BounceStatus bounceStatus() override { return status; }
    void cancelBounce() override { ++cancels; }
    bool play(uint32_t) override { return false; }
    void stop() override {}
    bool playing() const override { return false; }
    double positionBars() const override { return 0.0; }
    uint32_t underruns() const override { return 0; }
    uint32_t openFailures() const override { return 0; }

    void end(crosspad::BounceState how, const char* file, const char* error)
    {
        status.state = how;
        status.file = file;
        status.error = error;
    }

    crosspad::BounceStatus status;
    int cancels = 0;
    float tempoAsked = 0;

private:
    crosspad::AudioSong song_;
    std::recursive_mutex mutex_;
};

crosspad::MetronomeNode g_metronome;
crosspad::PatternSequencer g_engine;
crosspad::SequencerController g_seq;
TestSongs g_songs;
TestGui g_gui;

// ── a finger, the encoder and time ─────────────────────────────────────────

bool g_down = false, g_encDown = false;
int g_encTurn = 0;
lv_point_t g_at = {0, 0};

void flush_cb(lv_display_t* d, const lv_area_t*, uint8_t*) { lv_display_flush_ready(d); }
void touch_cb(lv_indev_t*, lv_indev_data_t* data)
{
    data->point = g_at;
    data->state = g_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
void encoder_cb(lv_indev_t*, lv_indev_data_t* data)
{
    data->enc_diff = (int16_t)g_encTurn;
    g_encTurn = 0;
    data->state = g_encDown ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

void run(int ms)
{
    static std::vector<float> out(kBlock * 2);
    static uint32_t owed = 0;
    for (int i = 0; i < ms; i += 5) {
        g_ms += 5;
        owed += kRate * 5 / 1000;
        while (owed >= kBlock) { g_metronome.mix(out.data(), kBlock); g_engine.poll(); owed -= kBlock; }
        lv_timer_handler();
    }
}
void press(lv_point_t at, int ms)
{
    g_at = at;
    g_down = true;
    run(ms);
    g_down = false;
    run(160);
}
void encoder_click()
{
    g_encDown = true;
    run(kTapMs);
    g_encDown = false;
    run(160);
}
void encoder_turn(int d)
{
    g_encTurn = d;
    run(160);
}

// ── what the screen shows ──────────────────────────────────────────────────

/// The topmost label with @p text: a window's before the screen's under it.
lv_obj_t* find_text(lv_obj_t* o, const char* text)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return nullptr;
    for (int32_t i = (int32_t)lv_obj_get_child_count(o) - 1; i >= 0; --i)
        if (lv_obj_t* r = find_text(lv_obj_get_child(o, i), text)) return r;
    return lv_obj_check_type(o, &lv_label_class) && !std::strcmp(lv_label_get_text(o), text) ? o : nullptr;
}
bool shows(const char* text) { return find_text(lv_screen_active(), text) != nullptr; }
void hit(const char* text, int ms)
{
    lv_obj_t* label = find_text(lv_screen_active(), text);
    check(label != nullptr, std::string("there is a key ") + text);
    if (!label) return;
    lv_area_t a;
    lv_obj_get_coords(lv_obj_get_parent(label), &a);
    press({(a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2}, ms);
}
void tap(const char* text) { hit(text, kTapMs); }

void all_texts(lv_obj_t* o, std::string& out)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    if (lv_obj_check_type(o, &lv_label_class)) out += std::string(lv_label_get_text(o)) + "|";
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); ++i) all_texts(lv_obj_get_child(o, (int32_t)i), out);
}
/// Every text on the screen, which group has the encoder and the key it is on.
std::string screen()
{
    std::string s;
    all_texts(lv_screen_active(), s);
    lv_group_t* g = crosspad_gui::nav_group();
    char buf[48];
    std::snprintf(buf, sizeof(buf), " groups=%u", (unsigned)lv_group_get_count());
    s += buf;
    if (lv_obj_t* f = lv_group_get_focused(g)) {
        s += " on=";
        all_texts(f, s);
    }
    return s;
}

// ── the app ────────────────────────────────────────────────────────────────

lv_obj_t* g_container = nullptr;
App* g_app = nullptr;
lv_group_t* g_home = nullptr;
lv_group_t* g_main = nullptr;     ///< the app's own

void start_app()
{
    if (g_app->isStarted()) return;
    g_app->start(g_container);
    run(300);
    g_main = crosspad_gui::nav_group();
}

/// One click; the app must be up after it.
void click_back(const std::string& what)
{
    const BackResult r = crosspad_gui::powerBack();
    run(200);
    check(r == BackResult::App && g_app->isStarted(), what + ": one click, and the app is still open");
    start_app();
}

/// @p open opens something that shows @p mark; the click must leave what
/// @p own, its close key, leaves.
void same_as_own_key(const std::string& what, const char* mark, const std::function<void()>& open,
                     const std::function<void()>& own)
{
    start_app();
    open();
    check(shows(mark), what + " is open");
    own();
    check(!shows(mark), what + " is closed by its own key");
    const std::string closed = screen();

    open();
    check(shows(mark), what + " is open again");
    click_back(what);
    check(!shows(mark), what + " is closed by the click");
    check(crosspad_gui::nav_group() == g_main, what + ": the encoder is the screen's again");
    const std::string now = screen();
    check(now == closed, what + ": the click leaves what its own key leaves");
    if (now != closed) std::printf("     key:   %s\n     click: %s\n", closed.c_str(), now.c_str());
}

void open_scene() { hit("POS", kHoldMs); }
void open_source() { open_scene(); tap("KIT"); }
void open_bounce() { open_scene(); tap("BOUNCE"); }
constexpr const char* kDone = LV_SYMBOL_OK " Done";

}  // namespace

/* The build's list of apps, which a platform generates: none here. */
namespace crosspad {
std::size_t appVersionCount() { return 0; }
const AppVersion* appVersionGet(std::size_t) { return nullptr; }
}  // namespace crosspad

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
    g_gui.encoder = lv_indev_create();
    lv_indev_set_type(g_gui.encoder, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_read_cb(g_gui.encoder, encoder_cb);
    crosspad_gui::setGuiPlatform(&g_gui);

    static TestClock clock;
    static NoLeds leds;
    static crosspad::SyncEventBus bus;
    static crosspad::NullMidiOutput midi;
    static crosspad::PadManager pads;
    static crosspad::PadLedController padLeds;
    static crosspad::PadAnimator animator;
    static crosspad::CrosspadStatus status;
    crosspad::CrosspadPlatformConfig config;
    config.eventBus = &bus;
    config.clock = &clock;
    config.ledStrip = &leds;
    config.midiOutput = &midi;
    config.padManager = &pads;
    config.padLedController = &padLeds;
    config.padAnimator = &animator;
    config.status = &status;
    crosspad::crosspad_platform_init(config);

    g_metronome.onPrepare(kBlock, kRate);
    g_metronome.setBpm(120.0f);
    g_engine.attach(&g_metronome);
    g_engine.resetScenes();
    g_engine.setController(&g_seq);
    g_seq.init(g_engine);
    crosspad::getPlatformServices().sequencer = &g_seq;
    crosspad::getPlatformServices().songEngine = &g_songs;
    g_songs.song().bpm = 120.0f;

    /* The app's area, under the shared transport bar. */
    g_container = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(g_container);
    lv_obj_set_pos(g_container, 0, TRANSPORT_BAR_HEIGHT);
    lv_obj_set_size(g_container, kW, kH - TRANSPORT_BAR_HEIGHT);
    g_home = lv_group_create();
    lv_indev_set_group(g_gui.encoder, g_home);

    App app(g_container, "Sequencer", "", Sequencer_create, Sequencer_destroy);
    g_app = &app;
    start_app();
    check(app.isStarted() && shows("POS"), "the app is open");

    // ── each thing that opens, against its own key ─────────────────────────
    same_as_own_key("SCENE", "SCENE", open_scene, [] { tap(kDone); });
    same_as_own_key("SRC", "What the pads record", open_source, [] { tap("Close"); });
    same_as_own_key("BOUNCE's question", "Track 2", open_bounce, [] { tap("Cancel"); });
    same_as_own_key("Tempo", "Tempo", [] { tap("LOOP"); }, [] { tap(kDone); });
    same_as_own_key("Swing", "Swing", [] { tap("SWING"); }, [] { tap(kDone); });
    same_as_own_key("REP's rates", "TRIP", [] { tap("REP"); }, [] { tap(LV_SYMBOL_OK); });
    same_as_own_key("EDIT", "SCOPE", [] { tap("MODE"); }, [] { tap("MODE"); });

    // ── a bounce: cancelled as Cancel does, then its result closed ─────────
    open_bounce();
    tap("Track 2");
    check(shows("Bouncing Seq 1 to track 2..."), "a bounce runs");
    click_back("a running bounce");
    check(g_songs.cancels == 1, "the click asks the bounce to stop, once");
    check(shows("Bouncing Seq 1 to track 2..."), "its window waits for the result");
    g_songs.end(crosspad::BounceState::Failed, "", "cancelled");
    run(200);
    check(shows("Bounce failed: cancelled"), "and says how it ended");
    click_back("a cancelled bounce");
    check(!shows("Bounce failed: cancelled"), "the next click closes it");
    check(crosspad_gui::nav_group() == g_main, "a cancelled bounce: the encoder is the screen's again");

    open_bounce();
    tap("Track 2");
    g_songs.end(crosspad::BounceState::Done, "seq1.wav", "");
    run(200);
    check(shows("Done: seq1.wav is on its track in Arrange."), "a bounce ends well");
    click_back("a finished bounce");
    check(!shows("Done: seq1.wav is on its track in Arrange.") && g_songs.cancels == 1,
          "the click closes it and cancels nothing");

    // ── ERASE does not outlive its window ──────────────────────────────────
    open_scene();
    g_seq.setErasing(true);
    click_back("SCENE with ERASE held");
    check(!g_seq.isErasing(), "ERASE is off with its window");

    // ── a value being turned is let go of first, and the tempo kept ────────
    tap("LOOP");
    lv_obj_t* bpm = find_text(lv_screen_active(), "120.0");
    check(bpm != nullptr, "the Tempo window shows 120.0");
    if (bpm) {
        lv_group_focus_obj(lv_obj_get_parent(bpm));
        encoder_click();
        encoder_turn(3);
        g_songs.tempoAsked = 0;
        check(crosspad_gui::powerBack() == BackResult::Editing, "a click lets go of the BPM being turned");
        run(200);
        check(shows("Tempo"), "and the Tempo window stays");
        click_back("Tempo after a turn");
        check(!shows("Tempo"), "the next click closes it");
        check(g_seq.getBpm() == 123.0f, "the tempo turned is kept: " + std::to_string(g_seq.getBpm()));
        check(g_songs.tempoAsked == 123.0f, "and is the song's too");
    }

    // ── one thing a click, topmost first; a take runs on ───────────────────
    start_app();
    tap("MODE");
    check(shows("SCOPE"), "EDIT is on");
    lv_obj_t* const root = app.getAppContainer();
    lv_area_t area;
    lv_obj_get_coords(root, &area);
    const lv_point_t sceneTag = {area.x1 + 10, area.y1 + 34};   // the bar strip's left end
    press(sceneTag, kTapMs);
    check(shows("SCENE") && shows("SCOPE"), "the scene window is over EDIT");
    g_seq.setCountIn(false);
    g_seq.record();
    run(200);
    const auto state = g_seq.getState();
    check(state != crosspad::SequencerState::Idle, "a take is on");
    click_back("SCENE over EDIT");
    check(!shows("SCENE") && shows("SCOPE"), "the first click closes the window only");
    click_back("EDIT under it");
    check(!shows("SCOPE") && shows("SWING"), "the second goes back to SEQ");
    check(g_seq.getState() == state, "the take goes on");
    check(crosspad_gui::powerBack() == BackResult::App, "the third click");
    run(200);
    check(!app.isStarted() && !shows("POS"), "closes the app: nothing is open");
    check(crosspad_gui::nav_group() == g_home, "the encoder is home's again");
    check(g_seq.getState() == state, "and the take still goes on");

    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
