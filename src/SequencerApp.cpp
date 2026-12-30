/**
 * @file SequencerApp.cpp
 * @brief Sequencer -- the loop recorder, on a screen of its own (concept D).
 *
 * The screen itself -- the green transport row, the bar strip, the GRID and
 * STEP editors, the Tempo and Swing windows -- is seq_editor.cpp. This file
 * keeps the app's lifecycle and what the screen had before concept D, now in
 * one scene window opened from the bar strip (or POS held): the scenes, x2
 * and /2, held ERASE, CLEAR, SRC, SYNC, 16 LEVELS, the count-in, BOUNCE and
 * the way to Arrange and back.
 *
 * BOUNCE plays the sounding scene once, from its bar one, and writes its pads
 * to a clip in the open song project, on the track picked -- where Arrange
 * lays it out with the others.
 *
 * The pads stay the Sampler's: no pad logic here (unless SRC borrows an
 * instrument), so they play the kit and record exactly as they do from any
 * other screen. The loop keeps running when the app closes; it lives in the
 * sequencer, not in this screen.
 */

#include "crosspad-sequencer/SequencerApp.hpp"
#include "crosspad-gui/design/cp_scale.h"
#include "crosspad-gui/components/nav_group.h"
#include "seq_internal.h"

// `class App` lives in a different header per platform, but both derive from
// crosspad_gui::AppBase<App>, so the lifecycle calls used here are identical.
#if __has_include("pc_stubs/PcApp.hpp")
  #include "pc_stubs/PcApp.hpp"
#else
  #include "crosspad-gui/app/App.hpp"
#endif

#include "crosspad/app/AppRegistrar.hpp"
#include "crosspad/instrument/InstrumentPadLogic.hpp"
#include "crosspad/instrument/InstrumentPlayState.hpp"
#include "crosspad/event/EventData.hpp"
#include "crosspad/event/IEventBus.hpp"
#include "crosspad/instrument/IInstrumentHost.hpp"
#include "crosspad/music/MusicTheory.hpp"
#include "crosspad/pad/PadPerformance.hpp"
#include "crosspad/kit/IKitManager.hpp"
#include "crosspad/kit/KitInfo.hpp"
#include "crosspad/pad/IPadLogicHandler.hpp"
#include "crosspad/pad/PadManager.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/sampletools/ISampleTools.hpp"
#include "crosspad/sequencer/SequencerController.hpp"
#include "crosspad/transport/SequencerTransport.hpp"
#include "crosspad/transport/SongTransport.hpp"
#include "crosspad/transport/Transport.hpp"
#include "crosspad/song/ArrangeFocus.hpp"
#include "crosspad/song/ISongEngine.hpp"
#include "crosspad-gui/components/mode_overlay.h"
#include "crosspad-gui/components/transport_bar.h"
#include "crosspad-gui/components/ui_toast.h"
#include "crosspad-gui/platform/IGuiPlatform.h"
#include "crosspad-gui/twin/app_feed.h"
#include "crosspad-gui/widgets/gui_helpers.h"

#include "lvgl.h"
/* lv_image_cache_drop(): lvgl.h stopped exporting the cache in 9.4. */
#include "src/misc/cache/instance/lv_image_cache.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace seqapp {
namespace {
/* ── set_text_fmt() is not used here, and this is why ─────────────
 *
 * It frees the label's old text and allocates the new one, but it does not
 * revert the dots of a truncated label first -- lv_label_set_text() does
 * exactly that, one line in, "in case text == label->text". So when a long
 * line is replaced by a shorter one, LVGL still holds the offset the dots were
 * written at, and on the next refresh it puts the four saved characters back at
 * that offset -- past the end of the new, shorter buffer. The heap block next
 * door loses its tail canary, and the crash lands minutes later on whatever
 * frees that block: an assert deep inside LVGL, with nothing in the backtrace
 * to say who wrote the bytes. It read as "Arrange crashes when I click a
 * block", because this screen is the one that formats a line of changing length
 * on every click.
 *
 * Formatting it ourselves and handing lv_label_set_text() a finished string is
 * both the safe way and what every other screen in this firmware does. */
static void set_text_fmt(lv_obj_t* label, const char* fmt, ...)
{
    if (!label || !fmt) return;
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    lv_label_set_text(label, buf);
}

constexpr uint32_t kTickMs = 50;

const lv_color_t kBg     = lv_color_hex(0x16181B);
const lv_color_t kPanel  = lv_color_hex(0x20242A);
const lv_color_t kText   = lv_color_hex(0xE8EAED);
const lv_color_t kDim    = lv_color_hex(0x7B828B);
const lv_color_t kInk    = lv_color_hex(0x16181B);
const lv_color_t kAccent = lv_color_hex(0xC6FF47);
const lv_color_t kRec    = lv_color_hex(0xFF5C5C);
const lv_color_t kPlay   = lv_color_hex(0x4FE0B0);
const lv_color_t kAmber  = lv_color_hex(0xFFC857);
const lv_color_t kHead   = lv_color_hex(0xFFFFFF);

lv_obj_t* s_root = nullptr;
lv_timer_t* s_timer = nullptr;
lv_group_t* s_encGroup = nullptr;         ///< the screen's
/* Subscribed on the first open and kept: the clock publishes only changes, so
 * a screen opened while the host already drives must find the flag current. */
crosspad::SubscriptionHandle s_tempoSub = nullptr;
std::atomic<bool> s_tempoFromHost{false};

/* The scene window and the keys on it that show a state. */
lv_obj_t*   s_sceneWin   = nullptr;
lv_group_t* s_sceneGroup = nullptr;
lv_obj_t*   s_sceneName  = nullptr;
lv_obj_t*   s_sceneKeys[4] = {};          ///< prev, next, ADD, DEL: not in a track
lv_obj_t*   s_syncBtn   = nullptr;
lv_obj_t*   s_levelsBtn = nullptr;
lv_obj_t*   s_clearBtn  = nullptr;
lv_obj_t*   s_preBtn    = nullptr;
lv_obj_t*   s_eraseBtn  = nullptr;
bool     s_clearArmed = false;            ///< CLEAR pressed once; the second press clears
uint32_t s_clearArmedAt = 0;
constexpr uint32_t kClearArmMs = 3000;    ///< how long the first press waits for the second

/* The bounce window: track picker, then progress, then the result. */
lv_obj_t* s_bounceBox = nullptr;
lv_obj_t* s_bounceText = nullptr;
lv_obj_t* s_bounceBar = nullptr;
lv_obj_t* s_bounceBtn = nullptr;     // Cancel while running, OK after
bool      s_bouncing = false;
lv_group_t* s_bounceGroup = nullptr;
enum BounceEnd : uint8_t { BOUNCE_DONE, BOUNCE_FAILED, BOUNCE_REFUSED };
BounceEnd   s_bounceEnd = BOUNCE_DONE;   ///< how it ended, once it has
uint8_t     s_bounceScene = 0, s_bounceTrack = 0;
std::string s_bounceFile, s_bounceError;

/* SRC: what the pads play, and the window that picks it. */
lv_obj_t* s_srcLabel = nullptr;         ///< SRC's text in the scene window: KIT, or the instrument
lv_obj_t* s_srcBox   = nullptr;         ///< the picker, over the screen
lv_obj_t* s_srcList  = nullptr;         ///< the scrolling part of it
lv_obj_t* s_srcNoteLbl = nullptr;       ///< a failure or "loading", under the list
lv_obj_t* s_srcOctLbl  = nullptr;       ///< the base note
lv_obj_t* s_srcChordLbl = nullptr;      ///< what a pad makes: one note, or a chord
lv_obj_t* s_srcClose = nullptr;         ///< below the list; the group is
                                        ///< rebuilt around it on every fill,
                                        ///< so it keeps its place in the order
std::vector<std::string> s_srcLib;      ///< instrument folder names
bool s_srcListing = false;              ///< a folder request of ours is out
lv_group_t* s_srcGroup = nullptr;

// ── what the pads play, and so what a take records ─────────────────────────

/* The Sequencer has no sound of its own: it records whatever the pads make,
 * and a bounce captures the pads bus (SongEngine::runBounce), so whichever of
 * these is playing is what lands on the track. Until now that was always the
 * kit. SRC also offers the instruments Pitch Play saves, so a melodic part can
 * be recorded and bounced here rather than played by hand into the Sampler.
 *
 * The pitched engine and the kits' streamer share one arena, so an instrument
 * is *borrowed* through IInstrumentHost: taking it stops the kits' engine,
 * giving it back reloads the kit. Hence release() on the way out -- leave it
 * borrowed and the Sampler comes back silent. The one exception is a bounce
 * still running when the screen closes: it is capturing the pads, so the
 * engine has to stay until it is done.
 *
 * The pads need a logic of their own in this mode (the Sampler's plays kit
 * pads, not notes), pushed on the way in and popped on the way out. This app
 * registers with plain REGISTER_APP and no padLogicName, so the push is ours
 * to make -- an app declaring one must not. */

constexpr uint8_t kSeqPads = 16;
constexpr int      kSeqChordMax = 6;    ///< the widest voicing MusicTheory builds
constexpr const char* kSrcPadLogic = "SeqPitch";

/* A pad plays a chord, not only its own note. The mapping is
 * crosspad::MusicTheory's -- the same one Pitch Play plays through, so a
 * triad here is the triad there -- over a chromatic scale rooted on the pad
 * range's base: the Sequencer has an octave control and no key of its own,
 * and inventing a second place to set one would be two to keep in step.
 *
 * In PSRAM: PlaySettings is ~150 bytes and this board boots with a couple of
 * hundred to spare. */
#ifdef ESP_PLATFORM
  #include "esp_attr.h"
  #define SEQ_SLOW_BSS EXT_RAM_BSS_ATTR
#else
  #define SEQ_SLOW_BSS
#endif

SEQ_SLOW_BSS crosspad::PlaySettings s_ps;

enum class Src : uint8_t { Kit, Inst };

Src         s_src = Src::Kit;
std::string s_instPath;                  ///< logical path of the chosen instrument
std::string s_instName;                  ///< what SRC and the window show
std::string s_srcNote;                   ///< a failure or a progress line, for the window
uint32_t    s_playGen = 0;               ///< InstrumentPlayState::generation last copied

/* Pitch Play's map, not one of our own.
 *
 * The instrument source *is* Pitch Play's instrument, so a pad here has to
 * make the note Pitch Play says it makes -- its key, scale, transpose and
 * chord included. This used to build a chromatic map from a base note of its
 * own with its own chord index, which meant the same pattern sounded one way
 * under the pads and another way recorded, and two places to set the same
 * thing. Both are gone: core's InstrumentPlayState carries a padMidiMap and
 * padChordNotes that MusicTheory::rebuildPadMap() has already filled, and
 * this copies them.
 *
 * Copied rather than read through: onPadPress runs on the pad task and the
 * publisher is the UI thread, so a snapshot taken here, on the app tick, is
 * what the pads read. */
void seq_rebuild_pads()
{
    s_ps = crosspad::instrumentPlayState().play;
    s_playGen = crosspad::instrumentPlayState().generation;
}

std::atomic<bool> s_instReady{false};    ///< the bank is built and the pads may play it
bool        s_padLogicPushed = false;

crosspad::IInstrumentHost*   inst_host() { return crosspad::getPlatformServices().instrumentHost; }
crosspad::ISampleTools*      tools()     { return crosspad::getPlatformServices().sampleTools; }

void note_name(int note, char* buf, size_t n)
{
    static const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (note < 0 || note > 127) { std::snprintf(buf, n, "--"); return; }
    std::snprintf(buf, n, "%s%d", kNames[note % 12], note / 12 - 1);
}

std::shared_ptr<crosspad::InstrumentPadLogic> s_srcPadLogic;   // core owns the behaviour
// ── state on the buttons ───────────────────────────────────────────────────

/* Only what changed: setting a style, even to the value it has, refreshes the
 * object and redraws it, and sync_ui() runs every tick. */
void paint(lv_obj_t* b, lv_color_t bg, bool dark)
{
    if (!b) return;
    if (!lv_color_eq(lv_obj_get_style_bg_color(b, LV_PART_MAIN), bg)) lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_t* l = lv_obj_get_child(b, 0);
    const lv_color_t ink = dark ? kInk : kText;
    if (l && !lv_color_eq(lv_obj_get_style_text_color(l, LV_PART_MAIN), ink)) lv_obj_set_style_text_color(l, ink, 0);
}

void set_text(lv_obj_t* l, const char* text)
{
    if (l && std::strcmp(lv_label_get_text(l), text) != 0) lv_label_set_text(l, text);
}

void sync_ui();
void changed();
void src_sync();
void src_cb(lv_event_t*);
void bounce_cb(lv_event_t*);
lv_obj_t* make_row(lv_obj_t* parent, int32_t h);

// ── actions ────────────────────────────────────────────────────────────────

void double_cb(lv_event_t*) { if (auto* sq = seq()) sq->doubleScene(sq->getActiveScene()); changed(); }

/// CLEAR: every note of the scene on show goes; the scene stays, with its
/// length and its feel. Asked twice, as DEL is in the pad editor -- a whole
/// pattern is too much to lose to one stray press.
void clear_cb(lv_event_t*)
{
    auto* sq = seq();
    if (!sq) return;
    if (!s_clearArmed) {
        s_clearArmed = true;
        s_clearArmedAt = lv_tick_get();
    } else {
        s_clearArmed = false;
        sq->eraseSeq((int8_t)sq->getActiveScene());
    }
    changed();
}
void halve_cb(lv_event_t*)  { if (auto* sq = seq()) sq->halveScene(sq->getActiveScene()); changed(); }

/* ── an Arrange track's seq ────────────────────────────────────────────────
 * Opened from Arrange (its SEQ card, or CLIP EDIT on a seq block), this
 * screen is one block of one track of a song: the name says which track and
 * which bar the block starts on, the first two keys are the way back to the
 * arrangement and the way into the sound it plays. The block's notes are put
 * in the track's own scene and looped there on their own; what is recorded,
 * erased, doubled or cleared goes back to the block as it changes
 * (ISongEngine::syncSeqEdit), and Arrange draws it from there. On a bar with
 * no block, the first notes made here become one. The scene is the block's,
 * so it is not stepped or added to from here.
 *
 * With nothing handed over, none of this applies and the screen is the groove
 * sequencer it has always been. */
/// The block this screen edits, into the track's scene. One too long for a
/// scene is left to Arrange, and the screen is the groove sequencer instead.
void open_track_block()
{
    if (!in_track()) return;
    auto* se = songs();
    if (!se) return;
    crosspad::ArrangeFocus& f = crosspad::arrangeFocus();
    if (se->openSeqEdit((uint8_t)f.track, f.bar, f.scene)) return;
    ui_toast_show("That block is longer than a scene holds (8 bars, 192 notes): DUB or cut it in Arrange.",
                  3500, UI_TOAST_INFO);
    f.clear();
}

/// Opened from the MODE map (or anywhere but Arrange) on a song with a seq
/// track that plays the kit: this screen is that track's block under
/// Arrange's playhead, as CLIP EDIT would have opened it -- or the block the
/// first notes make there. On its own it would record into whatever scene was
/// up, and Arrange would show the track empty and play nothing. A
/// song with no such track leaves the groove sequencer.
void adopt_song_track()
{
    if (in_track()) return;
    auto* se = songs();
    auto* sq = seq();
    if (!se || !sq) return;
    crosspad::ArrangeFocus& f = crosspad::arrangeFocus();
    bool moved = false;
    {
        std::lock_guard<std::recursive_mutex> l(se->songMutex());
        auto& song = se->song();
        /* The armed one: what REC in Arrange takes onto, of up to two kits. */
        const int track = song.armedSeqTrack();
        if (track < 0 || song.tracks[track].source != crosspad::SeqSource::Kit) return;
        auto& t = song.tracks[track];
        /* A scene the sequencer does not have: one of its own again, as
         * Arrange does before it hands a track over. */
        if (t.scene >= sq->getSceneCount()) {
            /* The one added, not the active one: while the transport runs
             * that is still another track's until the loop ends. */
            const bool added = sq->addScene();
            const int scene = song.sceneForNewSeq(sq->getSceneCount(), added);
            if (scene < 0) return;
            t.scene = (uint8_t)scene;
            moved = true;
        }
        f.clear();
        f.track  = track;
        f.seq    = true;
        f.source = t.source;
        f.scene  = t.scene;
        f.bar    = crosspad::songTransport().startBar();
    }
    if (moved) se->commit();
    sq->selectScene(f.scene);
}

/// Back to the arrangement. The track is left as it is -- its notes are in
/// the scene, which is where they live -- and nothing is handed over any
/// more; opened again, the screen finds the song's track itself
/// (adopt_song_track()).
void arr_back_cb(lv_event_t*)
{
    if (auto* se = songs()) se->closeSeqEdit();
    crosspad::arrangeFocus().clear();
    /* No Arrange in this firmware: the bar is refreshed anyway, so the keys
     * paint from a transport that nobody handed over. */
    if (!crosspad_gui::mode_overlay_open_app("Arrange")) crosspad_gui::transportbar_refresh();
}

/// EDIT: the sound this track's notes play through, in the app that makes it.
/// The focus is kept, so that screen knows it was reached from a track.
/// BOUNCE on a track: the question is asked over the arrangement it changes
/// (UX 2000 section 7, screen 6), so Arrange is opened to ask it.
void track_bounce_cb(lv_event_t*)
{
    if (!in_track()) return;
    crosspad::arrangeFocus().bounce = true;
    if (!crosspad_gui::mode_overlay_open_app("Arrange")) crosspad::arrangeFocus().clear();
}

void edit_src_cb(lv_event_t*)
{
    /* A kit track's kit is the Sampler's once the kits' engine holds it
     * (Arrange gives it the engine as CLIP EDIT opens here): before, the
     * Sampler would edit the track's neighbour's. */
    if (in_track() && crosspad::arrangeFocus().source == crosspad::SeqSource::Kit) {
        auto* se = songs();
        std::string kit;
        bool live = false;
        if (se) {
            std::lock_guard<std::recursive_mutex> l(se->songMutex());
            const auto& song = se->song();
            const int t = crosspad::arrangeFocus().track;
            live = song.liveKit == t;
            kit = song.seqRoute(t) == 0 ? song.tracks[t].kit : std::string();
        }
        crosspad::IKitManager* km = crosspad::getKitManager();
        const crosspad::KitInfo* cur = km ? km->getCurrentKit() : nullptr;
        if (!live || (!kit.empty() && (!cur || cur->path != kit))) {
            ui_toast_show("The track's kit is still loading -- EDIT again in a moment.", 3000, UI_TOAST_INFO);
            return;
        }
    }
    /* A track plays what Arrange's "plays with" card said; on its own, this
     * screen plays its own source -- the kit, or the instrument it borrowed. */
    const bool pitch = in_track() ? crosspad::arrangeFocus().source == crosspad::SeqSource::Pitch
                                  : s_src == Src::Inst;
    crosspad_gui::mode_overlay_open_app(pitch ? "PitchPlay" : "Sampler");
}

void scene_step(int d)
{
    auto* sq = seq();
    if (!sq || in_track()) return;
    const uint8_t n = sq->getSceneCount();
    if (!n) return;
    const uint8_t next = (uint8_t)((sq->getPendingScene() + n + d) % n);
    sq->selectScene(next);
    changed();
}
void scene_prev_cb(lv_event_t*) { scene_step(-1); }
void scene_next_cb(lv_event_t*) { scene_step(+1); }

/// Minus drops the scene on show, plus appends an empty one and goes to it.
/// The last scene never goes -- a kit has to have somewhere to record.
void scene_del_cb(lv_event_t*) { if (auto* sq = seq(); sq && !in_track()) sq->removeScene(sq->getActiveScene()); changed(); }
void scene_add_cb(lv_event_t*) { if (auto* sq = seq(); sq && !in_track()) sq->addScene(); changed(); }

/// Held, not toggled: hold it (the encoder's button or a finger) and hit
/// pads -- each pad hit leaves the sounding scene. Letting go ends it.
void erase_cb(lv_event_t* e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return;
    const bool on = code == LV_EVENT_PRESSED;
    if (auto* sq = seq()) sq->setErasing(on);
    paint(s_eraseBtn, on ? kRec : kPanel, on);
}

void sync_cb(lv_event_t*)
{
    auto* se = songs();
    if (!se) return;
    {
        std::lock_guard<std::recursive_mutex> l(se->songMutex());
        se->song().syncSeq = !se->song().syncSeq;
    }
    se->commit();
    sync_ui();
}

// ── bounce ─────────────────────────────────────────────────────────────────

void bounce_close()
{
    if (!s_bounceBox) return;
    crosspad_gui::nav_group_close(s_bounceGroup);
    lv_obj_delete_async(s_bounceBox);
    s_bounceBox = s_bounceText = s_bounceBar = s_bounceBtn = nullptr;
    s_bouncing = false;
}

void bounce_close_cb(lv_event_t*)
{
    if (s_bouncing) {
        if (auto* se = songs()) se->cancelBounce();   // the result closes it
        return;
    }
    bounce_close();
}

lv_obj_t* bounce_button(lv_obj_t* parent, const char* text, lv_event_cb_t cb, void* ud)
{
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, LV_PCT(100), CP_S(26));
    lv_obj_set_style_radius(b, CP_S(6), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, kPanel, 0);
    crosspad_gui::nav_focus_ring(b, kHead);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t* l = lv_label_create(b);
    lv_obj_set_style_text_color(l, kText, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    if (s_bounceGroup) lv_group_add_obj(s_bounceGroup, b);
    return b;
}

/// The window once a track is picked: what goes where, the bar, Cancel.
void bounce_show(uint8_t scene, uint8_t track)
{
    s_bounceScene = scene;
    s_bounceTrack = track;
    lv_obj_clean(s_bounceBox);
    if (s_bounceGroup) lv_group_remove_all_objs(s_bounceGroup);
    s_bounceText = lv_label_create(s_bounceBox);
    lv_obj_set_style_text_color(s_bounceText, kText, 0);
    lv_obj_set_width(s_bounceText, LV_PCT(100));
    lv_label_set_long_mode(s_bounceText, LV_LABEL_LONG_WRAP);
    set_text_fmt(s_bounceText, "Bouncing Seq %u to track %u...",
                          (unsigned)(scene + 1), (unsigned)(track + 1));
    s_bounceBar = lv_bar_create(s_bounceBox);
    lv_obj_set_size(s_bounceBar, LV_PCT(100), CP_S(10));
    lv_bar_set_range(s_bounceBar, 0, 1000);
    lv_obj_set_style_bg_color(s_bounceBar, kPanel, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bounceBar, kRec, LV_PART_INDICATOR);
    s_bounceBtn = bounce_button(s_bounceBox, "Cancel", bounce_close_cb, nullptr);
    if (s_bounceGroup) lv_group_focus_obj(s_bounceBtn);
}

/// How it ended, in place of how far it got.
void bounce_end(BounceEnd how, const std::string& file, const std::string& error)
{
    s_bouncing = false;
    s_bounceEnd = how;
    s_bounceFile = file;
    s_bounceError = error;
    if (how == BOUNCE_DONE) {
        lv_bar_set_value(s_bounceBar, 1000, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(s_bounceBar, kPlay, LV_PART_INDICATOR);
        set_text_fmt(s_bounceText, "Done: %s is on its track in Arrange.%s%s", file.c_str(),
                              error.empty() ? "" : "\nNote: ", error.c_str());
    } else if (how == BOUNCE_FAILED) {
        set_text_fmt(s_bounceText, "Bounce failed: %s", error.c_str());
    } else {
        lv_label_set_text(s_bounceText, "Could not start: a bounce or the song is already running.");
    }
    lv_label_set_text(lv_obj_get_child(s_bounceBtn, 0), "OK");
}

/// Where the take is going, then how far it got.
void bounce_track_cb(lv_event_t* e)
{
    auto* se = songs();
    auto* sq = seq();
    if (!se || !sq || !s_bounceBox) return;
    const uint8_t track = (uint8_t)(intptr_t)lv_event_get_user_data(e);
    const uint8_t scene = sq->getActiveScene();
    bounce_show(scene, track);

    /* The take needs a ring in PSRAM, and PSRAM is what the UI runs out of.
     * Decoded icons are the part of it that costs nothing to give back: they
     * are read again the next time they are drawn. */
    lv_image_cache_drop(nullptr);
    s_bouncing = se->bounceScene(scene, track);
    if (!s_bouncing) bounce_end(BOUNCE_REFUSED, "", "");
}

void bounce_progress()
{
    auto* se = songs();
    if (!se || !s_bounceText) return;
    const crosspad::BounceStatus st = se->bounceStatus();
    if (st.framesTotal) {
        lv_bar_set_value(s_bounceBar, (int32_t)((uint64_t)st.framesDone * 1000 / st.framesTotal), LV_ANIM_OFF);
    }
    if (st.state == crosspad::BounceState::Running) return;
    bounce_end(st.state == crosspad::BounceState::Done ? BOUNCE_DONE : BOUNCE_FAILED, st.file, st.error);
}

// ── 16 LEVELS: the Sampler's, from here ────────────────────────────────────

/* So a part can be recorded in it: one pad of the kit at sixteen loudnesses or
 * sixteen semitones. Off, velocity, pitch, off -- the way the Sampler's own
 * button goes round, and the same mode: the Sampler's pads are the ones this
 * screen plays. A take keeps what each hit sounded as (PadPerformance), so the
 * part plays the same once the mode is off again. Only with the kit as the
 * source -- an instrument's pads are notes already. */
crosspad::IPadPerformance* pad_performance()
{
    return crosspad::getPlatformServices().padPerformance;
}

void levels_sync()
{
    if (!s_levelsBtn) return;
    auto* perf = pad_performance();
    const bool usable = perf && s_src == Src::Kit;
    const crosspad::PadLevels lv = usable ? perf->levels() : crosspad::PadLevels::Off;
    char buf[24];
    switch (lv) {
        case crosspad::PadLevels::Velocity:
            std::snprintf(buf, sizeof(buf), "16 VEL  PAD %u", (unsigned)perf->levelsSource() + 1);
            break;
        case crosspad::PadLevels::Pitch:
            std::snprintf(buf, sizeof(buf), "16 PITCH  PAD %u", (unsigned)perf->levelsSource() + 1);
            break;
        default:
            std::snprintf(buf, sizeof(buf), "16 LEVELS");
            break;
    }
    set_text(lv_obj_get_child(s_levelsBtn, 0), buf);
    paint(s_levelsBtn, lv != crosspad::PadLevels::Off ? kAccent : kPanel, lv != crosspad::PadLevels::Off);
    lv_obj_set_style_opa(s_levelsBtn, usable ? LV_OPA_COVER : LV_OPA_40, 0);
}

void levels_cb(lv_event_t*)
{
    auto* perf = pad_performance();
    if (!perf || s_src != Src::Kit) return;
    using L = crosspad::PadLevels;
    const L now = perf->levels();
    perf->setLevels(now == L::Off ? L::Velocity : (now == L::Velocity ? L::Pitch : L::Off));
    levels_sync();
}

// ── SRC: the kit, or an instrument borrowed from Pitch Play ────────────────

void src_sync()
{
    levels_sync();             // usable only while the pads play the kit
    if (!s_srcLabel) return;
    if (s_src == Src::Kit) { set_text(s_srcLabel, "KIT"); return; }
    if (!s_instReady.load()) { set_text(s_srcLabel, "..."); return; }
    /* Eight characters of font 10 fit the 48 px button; a longer name is cut
     * with a dot, so a cut reads as one rather than as a misspelling. */
    char buf[16];
    if (s_instName.size() <= 8) std::snprintf(buf, sizeof(buf), "%s", s_instName.c_str());
    else                        std::snprintf(buf, sizeof(buf), "%.7s.", s_instName.c_str());
    set_text(s_srcLabel, buf);
}

/// The pads stop playing the kit and start playing notes. Idempotent.
void src_take_pads()
{
    if (s_padLogicPushed) return;
    auto& pm = crosspad::getPadManager();
    if (!s_srcPadLogic) {
        s_srcPadLogic = std::make_shared<crosspad::InstrumentPadLogic>();
        pm.registerPadLogic(kSrcPadLogic, s_srcPadLogic);
    }
    pm.pushPadLogic(kSrcPadLogic);
    s_padLogicPushed = true;
}

/// And back. Pop before anything unregisters the handler, or the pop lands on
/// a name that no longer resolves and leaves the pads with no logic at all.
void src_drop_pads()
{
    if (!s_padLogicPushed) return;
    crosspad::getPadManager().popPadLogic();
    s_padLogicPushed = false;
}

void src_fill();

/// Give the engine back and let the kit load again.
void src_to_kit()
{
    src_drop_pads();
    s_instReady.store(false);
    if (s_srcPadLogic) s_srcPadLogic->setReady(false);
    s_src = Src::Kit;
    s_instPath.clear();
    s_instName.clear();
    s_srcNote.clear();
    if (auto* h = inst_host()) h->release();
    src_sync();
    src_fill();
}

/// Borrow the engine for @p path. The load runs on the host's worker; the
/// pads stay quiet until src_poll() sees Ready.
void src_to_inst(const std::string& path, const std::string& name)
{
    auto* h = inst_host();
    if (!h) { s_srcNote = "No instrument engine on this build."; src_fill(); return; }
    if (!h->requestOpen(path)) { s_srcNote = "Busy -- try again."; src_fill(); return; }
    s_src = Src::Inst;
    s_instPath = path;
    s_instName = name;
    s_instReady.store(false);
    if (s_srcPadLogic) s_srcPadLogic->setReady(false);
    s_srcNote = "Loading " + name + "...";
    src_take_pads();          // before Ready: a hit now is silent, not a kit pad
    src_sync();
    src_fill();
}

/// Host and listing, from the app tick.
void src_poll()
{
    /* Pitch Play gives the engine back to the kits whenever it closes --
     * every time, whatever else was playing through it. Leaving it from this
     * screen's EDIT therefore pulled the instrument out from under a pattern
     * that was playing it, and the next bar came out of the kit's pads
     * instead. The source is this screen's, so this screen takes it back: on
     * the edge where the bank goes away, and once, so a load that cannot
     * succeed is not retried every tick. */
    if (s_src == Src::Inst && !s_instPath.empty()) {
        auto* h = inst_host();
        const bool gone = h && h->state() == crosspad::IInstrumentHost::State::Idle;
        static bool wasGone = false;
        if (gone && !wasGone) {
            s_instReady.store(false);
            if (s_srcPadLogic) s_srcPadLogic->setReady(false);
            if (h->requestOpen(s_instPath)) s_srcNote = "Taking " + s_instName + " back ...";
        }
        wasGone = gone;
    }

    /* Pitch Play may have been opened and changed while this app sat behind
     * it, so the map is re-read whenever the published generation moves --
     * not only when this window is open, because the pads play from it. */
    if (crosspad::instrumentPlayState().generation != s_playGen) {
        seq_rebuild_pads();
        if (s_srcBox) src_fill();
    }

    if (s_srcListing) {
        auto* st = tools();
        if (st) {
            const crosspad::ToolJob job = st->job();
            if (job == crosspad::ToolJob::Ready || job == crosspad::ToolJob::Failed) {
                s_srcLib.clear();
                if (job == crosspad::ToolJob::Ready) {
                    const auto f = st->folder();
                    for (size_t i = 0; i < f.folders; ++i) s_srcLib.push_back(f.name(i));
                }
                s_srcListing = false;
                src_fill();
            }
        } else {
            s_srcListing = false;
        }
    }

    if (s_src != Src::Inst) return;
    auto* h = inst_host();
    if (!h) return;
    const auto state = h->state();
    if (state == crosspad::IInstrumentHost::State::Ready) {
        if (s_srcPadLogic) s_srcPadLogic->setReady(true);
        if (!s_instReady.exchange(true)) {
            const std::string msg = h->message();
            s_srcNote = msg.empty() ? std::string() : msg;
            src_sync();
            src_fill();
        }
    } else if (state == crosspad::IInstrumentHost::State::Failed) {
        const std::string why = h->message();
        src_to_kit();
        s_srcNote = why.empty() ? std::string("Could not load that instrument.") : why;
        src_fill();
    }
}

void src_close()
{
    if (!s_srcBox) return;
    crosspad_gui::nav_group_close(s_srcGroup);
    lv_obj_delete_async(s_srcBox);
    s_srcBox = s_srcList = s_srcNoteLbl = s_srcOctLbl = s_srcChordLbl = nullptr;
    s_srcClose = nullptr;
    sync_ui();
}

void src_close_cb(lv_event_t*) { src_close(); }

void src_pick_cb(lv_event_t* e)
{
    const auto idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx == 0) { src_to_kit(); return; }
    const size_t i = idx - 1;
    if (i >= s_srcLib.size()) return;
    auto* h = inst_host();
    if (!h) return;
    const std::string name = s_srcLib[i];
    src_to_inst(h->libraryRoot() + "/" + name + "/" + crosspad::IInstrumentHost::kFileName, name);
}



lv_obj_t* src_button(lv_obj_t* parent, const char* text, lv_event_cb_t cb, void* ud, bool on)
{
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, LV_PCT(100), CP_S(24));
    lv_obj_set_style_radius(b, CP_S(6), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, on ? kAccent : kPanel, 0);
    crosspad_gui::nav_focus_ring(b, kHead);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t* l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(l, on ? kInk : kText, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    if (s_srcGroup) lv_group_add_obj(s_srcGroup, b);
    return b;
}

/// Rebuild the window's contents. Safe when it is closed -- the source can
/// change from the poll, and then there is only the SRC label to update.
void src_fill()
{
    src_sync();
    if (!s_srcList) return;
    /* Only the list is rebuilt. Deleting its buttons takes them out of the
     * group by itself, so nothing else has to be removed -- an earlier
     * lv_group_remove_all_objs() here took OCT and Close out with them and
     * the encoder could never reach them again. */
    lv_obj_clean(s_srcList);

    src_button(s_srcList, "KIT -- the loaded kit", src_pick_cb, (void*)(uintptr_t)0,
               s_src == Src::Kit);
    for (size_t i = 0; i < s_srcLib.size(); ++i) {
        char buf[40];
        std::snprintf(buf, sizeof(buf), LV_SYMBOL_KEYBOARD " %.32s", s_srcLib[i].c_str());
        src_button(s_srcList, buf, src_pick_cb, (void*)(uintptr_t)(i + 1),
                   s_src == Src::Inst && s_instName == s_srcLib[i]);
    }
    if (s_srcLib.empty() && !s_srcListing) {
        lv_obj_t* l = lv_label_create(s_srcList);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(l, kDim, 0);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_label_set_text(l, "No instruments yet -- make one in Pitch Play and SAVE it.");
    }

    if (s_srcOctLbl) {
        char n0[8], n1[8], buf[32];
        note_name(s_ps.padMidiMap[0], n0, sizeof(n0));
        note_name(s_ps.padMidiMap[kSeqPads - 1], n1, sizeof(n1));
        std::snprintf(buf, sizeof(buf), "%s - %s", n0, n1);
        set_text(s_srcOctLbl, buf);
    }
    if (s_srcChordLbl) {
        const std::string& cn = crosspad::instrumentPlayState().chordName;
        set_text(s_srcChordLbl, cn.empty() ? "--" : cn.c_str());
    }
    if (s_srcNoteLbl) set_text(s_srcNoteLbl, s_srcNote.c_str());

    /* The list's new buttons were appended to the group; move the three
     * below it back behind them so turning the encoder still walks the
     * window top to bottom. */
    if (s_srcGroup) {
        for (lv_obj_t* o : {s_srcClose}) {
            if (!o) continue;
            lv_group_remove_obj(o);
            lv_group_add_obj(s_srcGroup, o);
        }
    }
}

void src_cb(lv_event_t*)
{
    if (s_srcBox) { src_close(); return; }

    s_srcBox = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_srcBox);
    lv_obj_set_size(s_srcBox, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_srcBox, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_style_bg_color(s_srcBox, kBg, 0);
    lv_obj_set_style_bg_opa(s_srcBox, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_srcBox, CP_S(8), 0);
    lv_obj_set_style_pad_row(s_srcBox, CP_S(4), 0);
    lv_obj_set_flex_flow(s_srcBox, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(s_srcBox, LV_OBJ_FLAG_SCROLLABLE);

    s_srcGroup = crosspad_gui::nav_group_open();

    lv_obj_t* title = lv_label_create(s_srcBox);
    lv_obj_set_style_text_color(title, kText, 0);
    lv_label_set_text(title, "What the pads record");

    s_srcList = lv_obj_create(s_srcBox);
    lv_obj_remove_style_all(s_srcList);
    lv_obj_set_width(s_srcList, LV_PCT(100));
    lv_obj_set_flex_grow(s_srcList, 1);
    lv_obj_set_flex_flow(s_srcList, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_srcList, CP_S(3), 0);

    /* What Pitch Play is set to: the pads' range and what a pad makes. Read
     * only, and it used to be two rows of -/+ here. They are gone on purpose:
     * the instrument source is Pitch Play's instrument, so a second place to
     * set the key, the base note and the chord could only disagree with the
     * first -- and did, the same pattern sounding one way under the pads and
     * another recorded. Set it in Pitch Play; this says what it is. */
    lv_obj_t* info = make_row(s_srcBox, 24);
    lv_obj_t* il = lv_label_create(info);
    lv_obj_set_style_text_font(il, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(il, kDim, 0);
    lv_label_set_text(il, "Pitch Play");
    s_srcOctLbl = lv_label_create(info);
    lv_obj_set_flex_grow(s_srcOctLbl, 1);
    lv_obj_set_style_text_font(s_srcOctLbl, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_align(s_srcOctLbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_srcOctLbl, kAccent, 0);
    lv_label_set_text(s_srcOctLbl, "");
    s_srcChordLbl = lv_label_create(info);
    lv_obj_set_style_text_font(s_srcChordLbl, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_align(s_srcChordLbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(s_srcChordLbl, kAccent, 0);
    lv_label_set_text(s_srcChordLbl, "");

    s_srcNoteLbl = lv_label_create(s_srcBox);
    lv_obj_set_style_text_font(s_srcNoteLbl, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(s_srcNoteLbl, kAmber, 0);
    lv_obj_set_width(s_srcNoteLbl, LV_PCT(100));
    lv_label_set_long_mode(s_srcNoteLbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_srcNoteLbl, "");

    lv_obj_t* close = lv_button_create(s_srcBox);
    lv_obj_set_size(close, LV_PCT(100), CP_S(24));
    lv_obj_set_style_radius(close, CP_S(6), 0);
    lv_obj_set_style_shadow_width(close, 0, 0);
    lv_obj_set_style_bg_color(close, kPanel, 0);
    s_srcClose = close;
    lv_obj_add_event_cb(close, src_close_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_center(lv_label_create(close));
    lv_label_set_text(lv_obj_get_child(close, 0), "Close");
    if (s_srcGroup) { lv_group_add_obj(s_srcGroup, close); lv_group_focus_obj(close); }

    /* Ask the card what is in the library; src_poll() fills the list when the
     * answer comes. The window opens with whatever was last read. */
    if (auto* st = tools()) {
        if (auto* h = inst_host()) {
            if (st->requestFolder(st->cardRoot() + h->libraryRoot())) s_srcListing = true;
        }
    }
    src_fill();
}

void bounce_cb(lv_event_t*)
{
    auto* se = songs();
    auto* sq = seq();
    if (!se || !sq || s_bounceBox) return;

    s_bounceBox = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_bounceBox);
    lv_obj_set_size(s_bounceBox, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_bounceBox, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_style_bg_color(s_bounceBox, kBg, 0);
    lv_obj_set_style_bg_opa(s_bounceBox, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_bounceBox, CP_S(8), 0);
    lv_obj_set_style_pad_row(s_bounceBox, CP_S(5), 0);
    lv_obj_set_flex_flow(s_bounceBox, LV_FLEX_FLOW_COLUMN);
    s_bounceGroup = crosspad_gui::nav_group_open();
    s_bounceScene = sq->getActiveScene();

    std::string project;
    int offered = 0;   // the tracks in use and the next free one, never fewer than four
    {
        std::lock_guard<std::recursive_mutex> l(se->songMutex());
        project = se->song().name;
        offered = std::min(crosspad::AudioSong::kTracks,
                           std::max(se->song().usedTracks() + 1, crosspad::AudioSong::kTracksV5));
    }
    lv_obj_t* t = lv_label_create(s_bounceBox);
    lv_obj_set_style_text_color(t, kText, 0);
    lv_obj_set_width(t, LV_PCT(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    set_text_fmt(t, "Bounce Seq %u (%u bars) into \"%s\" -- on which track?",
                          (unsigned)(sq->getActiveScene() + 1),
                          (unsigned)sq->getSceneBars(sq->getActiveScene()),
                          project.empty() ? "no card" : project.c_str());
    /* Two tracks a row: one a row was four to eight rows of 26 px under a
     * two-line question, and Cancel fell off the 200 px screen. */
    lv_obj_t* grid = lv_obj_create(s_bounceBox);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(grid, CP_S(4), 0);
    lv_obj_set_style_pad_column(grid, CP_S(4), 0);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < offered; ++i) {
        char label[16];
        lv_snprintf(label, sizeof(label), "Track %d", i + 1);
        lv_obj_set_size(bounce_button(grid, label, bounce_track_cb, (void*)(intptr_t)i), LV_PCT(49), CP_S(24));
    }
    lv_obj_set_height(bounce_button(s_bounceBox, "Cancel", bounce_close_cb, nullptr), CP_S(24));
}

lv_obj_t* make_row(lv_obj_t* parent, int32_t h)
{
    lv_obj_t* r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), CP_S(h));
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, CP_S(3), 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    return r;
}

// ── the scene window ───────────────────────────────────────────────────────

/* Everything the screen had before concept D that the green row has no key
 * for: which scene, x2 and /2, held ERASE, CLEAR, what the pads play, SYNC,
 * 16 LEVELS, the count-in, BOUNCE, and the way to Arrange and back. A panel
 * over the screen, with its own encoder group; a window opened from it (SRC,
 * BOUNCE) closes it first, so there is one group to go back to. */

/// Only what changed, every tick while the window is up.
void sync_ui()
{
    if (s_clearArmed && lv_tick_elaps(s_clearArmedAt) > kClearArmMs) s_clearArmed = false;
    auto* sq = seq();
    if (!sq || !s_sceneWin) return;

    char buf[24];
    if (in_track()) {
        /* Which block of the track: the bar it starts on. */
        const auto* se = songs();
        const int32_t at = se ? se->seqEditBar() : -1;
        const uint32_t bar = at >= 0 ? (uint32_t)at : crosspad::arrangeFocus().bar;
        std::snprintf(buf, sizeof(buf), "T%u B%u", (unsigned)(crosspad::arrangeFocus().track + 1), (unsigned)(bar + 1));
    } else if (sq->getPendingScene() != sq->getActiveScene()) {
        std::snprintf(buf, sizeof(buf), "Seq %u>%u", (unsigned)(sq->getActiveScene() + 1),
                      (unsigned)(sq->getPendingScene() + 1));
    } else {
        std::snprintf(buf, sizeof(buf), "Seq %u/%u", (unsigned)(sq->getActiveScene() + 1),
                      (unsigned)sq->getSceneCount());
    }
    set_text(s_sceneName, buf);
    const lv_color_t ink = in_track() ? track_ink()
                         : (sq->getPendingScene() != sq->getActiveScene() ? kAmber : kText);
    if (s_sceneName && !lv_color_eq(lv_obj_get_style_text_color(s_sceneName, LV_PART_MAIN), ink)) {
        lv_obj_set_style_text_color(s_sceneName, ink, 0);
    }

    if (s_clearBtn) {
        paint(s_clearBtn, s_clearArmed ? kRec : kPanel, s_clearArmed);
        set_text(lv_obj_get_child(s_clearBtn, 0), s_clearArmed ? "SURE?" : "CLEAR");
    }
    if (!sq->isErasing()) paint(s_eraseBtn, kPanel, false);
    const uint8_t pre = crosspad::transportCountInBars();
    if (s_preBtn) {
        paint(s_preBtn, pre ? kAmber : kPanel, pre != 0);
        std::snprintf(buf, sizeof(buf), pre ? "PRE %u" : "PRE", (unsigned)pre);
        set_text(lv_obj_get_child(s_preBtn, 0), buf);
    }
    if (auto* se = songs()) {
        bool sync = false;
        {
            std::lock_guard<std::recursive_mutex> l(se->songMutex());
            sync = se->song().syncSeq;
        }
        paint(s_syncBtn, sync ? kAccent : kPanel, sync);
    }
    src_sync();
}

/// A change the editor shows too: the scene, its length, its notes.
void changed()
{
    sync_ui();
    editor_refresh();
}

void scene_window_close()
{
    if (!s_sceneWin) return;
    crosspad_gui::nav_group_close(s_sceneGroup);
    lv_obj_delete_async(s_sceneWin);
    s_sceneWin = s_sceneName = nullptr;
    for (auto& k : s_sceneKeys) k = nullptr;
    s_syncBtn = s_levelsBtn = s_clearBtn = s_preBtn = s_eraseBtn = s_srcLabel = nullptr;
    /* Erase never outlives the key holding it. */
    if (auto* sq = seq()) sq->setErasing(false);
}

void scene_close_cb(lv_event_t*) { scene_window_close(); }

/// PRE: no count-in, one bar, two.
void pre_cb(lv_event_t*)
{
    crosspad::transportSetCountInBars((uint8_t)((crosspad::transportCountInBars() + 1) % 3));
    sync_ui();
}

void src_open_cb(lv_event_t*)    { scene_window_close(); src_cb(nullptr); }
void bounce_open_cb(lv_event_t*) { scene_window_close(); bounce_cb(nullptr); }
void track_bounce_open_cb(lv_event_t* e) { scene_window_close(); track_bounce_cb(e); }

lv_obj_t* scene_button(lv_obj_t* parent, int32_t w, const char* text, lv_event_cb_t cb)
{
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, CP_S(w), CP_S(28));
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_style_radius(b, CP_S(6), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, kPanel, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x2C3239), LV_STATE_PRESSED);
    crosspad_gui::nav_focus_ring(b, kHead);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(l, kText, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    if (s_sceneGroup) lv_group_add_obj(s_sceneGroup, b);
    return b;
}

void scene_window_build()
{
    s_sceneWin = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_sceneWin);
    lv_obj_set_size(s_sceneWin, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_sceneWin, 0, 0);
    lv_obj_set_style_bg_color(s_sceneWin, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_sceneWin, LV_OPA_60, 0);
    lv_obj_add_flag(s_sceneWin, LV_OBJ_FLAG_CLICKABLE);   // a tap beside the panel lands nowhere
    lv_obj_remove_flag(s_sceneWin, LV_OBJ_FLAG_SCROLLABLE);

    s_sceneGroup = crosspad_gui::nav_group_open();

    lv_obj_t* p = lv_obj_create(s_sceneWin);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, CP_S(304), CP_S(196));
    lv_obj_center(p);
    lv_obj_set_style_bg_color(p, kBg, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(p, CP_S(8), 0);
    lv_obj_set_style_border_color(p, lv_color_hex(0x3A4048), 0);
    lv_obj_set_style_border_width(p, CP_S(1), 0);
    lv_obj_set_style_pad_all(p, CP_S(6), 0);
    lv_obj_set_style_pad_row(p, CP_S(4), 0);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* head = make_row(p, 20);
    lv_obj_t* title = lv_label_create(head);
    lv_obj_set_style_text_color(title, kDim, 0);
    lv_obj_set_flex_grow(title, 1);
    lv_label_set_text(title, in_track() ? "TRACK" : "SCENE");
    lv_obj_t* done = scene_button(head, 56, LV_SYMBOL_OK " Done", scene_close_cb);
    lv_obj_set_height(done, CP_S(20));
    lv_obj_set_style_bg_color(done, kAccent, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(done, 0), kInk, 0);

    /* Which scene: the one before, its name, the one after, one more, one less.
     * A track's scene is its block's, so none of it applies there. */
    lv_obj_t* r1 = make_row(p, 28);
    s_sceneKeys[0] = scene_button(r1, 32, LV_SYMBOL_LEFT, scene_prev_cb);
    s_sceneName = lv_label_create(r1);
    lv_obj_set_width(s_sceneName, CP_S(80));
    lv_obj_set_style_text_font(s_sceneName, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_align(s_sceneName, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_sceneName, "");
    s_sceneKeys[1] = scene_button(r1, 32, LV_SYMBOL_RIGHT, scene_next_cb);
    s_sceneKeys[2] = scene_button(r1, 64, LV_SYMBOL_PLUS " ADD", scene_add_cb);
    s_sceneKeys[3] = scene_button(r1, 64, LV_SYMBOL_MINUS " DEL", scene_del_cb);
    if (in_track()) {
        for (lv_obj_t* k : s_sceneKeys) {
            lv_obj_add_state(k, LV_STATE_DISABLED);
            lv_obj_set_style_opa(k, LV_OPA_40, 0);
        }
    }

    lv_obj_t* r2 = make_row(p, 28);
    scene_button(r2, 69, "x2", double_cb);
    scene_button(r2, 69, "/2", halve_cb);
    s_eraseBtn = scene_button(r2, 69, "ERASE", nullptr);
    lv_obj_add_event_cb(s_eraseBtn, erase_cb, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(s_eraseBtn, erase_cb, LV_EVENT_RELEASED, nullptr);
    lv_obj_add_event_cb(s_eraseBtn, erase_cb, LV_EVENT_PRESS_LOST, nullptr);
    s_clearBtn = scene_button(r2, 69, "CLEAR", clear_cb);

    lv_obj_t* r3 = make_row(p, 28);
    lv_obj_t* src = scene_button(r3, 84, "KIT", src_open_cb);
    s_srcLabel = lv_obj_get_child(src, 0);
    s_syncBtn = scene_button(r3, 68, "SYNC", sync_cb);
    s_levelsBtn = scene_button(r3, 128, "16 LEVELS", levels_cb);

    lv_obj_t* r4 = make_row(p, 28);
    scene_button(r4, 69, LV_SYMBOL_LEFT " ARR", arr_back_cb);
    lv_obj_t* edit = scene_button(r4, 69, "EDIT " LV_SYMBOL_RIGHT, edit_src_cb);
    /* Lime: the key that leads somewhere new -- the sound the notes play through. */
    lv_obj_set_style_bg_color(edit, kAccent, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(edit, 0), kInk, 0);
    scene_button(r4, 69, "BOUNCE", in_track() ? track_bounce_open_cb : bounce_open_cb);
    s_preBtn = scene_button(r4, 69, "PRE", pre_cb);

    lv_obj_t* hint = lv_label_create(p);
    lv_obj_set_width(hint, LV_PCT(100));
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(hint, kDim, 0);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    lv_label_set_text(hint, "Hold ERASE and hit pads to empty their lanes. CLEAR asks twice.");

    sync_ui();
    lv_group_focus_obj(in_track() ? s_eraseBtn : s_sceneKeys[1]);
}

// ── the power button's click ───────────────────────────────────────────────

/// One step back: what the topmost window's own close key does -- a running
/// bounce is cancelled and its window stays to say so -- then the editor's
/// levels. False closes the app; the pattern and a take in it run on.
bool back_handler(lv_obj_t*)
{
    if (s_bounceBox) { bounce_close_cb(nullptr); return true; }
    if (s_srcBox) { src_close(); return true; }
    if (s_sceneWin) { scene_window_close(); return true; }
    return editor_back();
}

// ── where the app is, for a computer that shows this CrossPad ──────────────

/// Arrange's block this screen is, or none. False when the song is not here yet.
bool show_track(bool held, int track, uint32_t bar, uint8_t scene, crosspad::SeqSource source)
{
    crosspad::ArrangeFocus& f = crosspad::arrangeFocus();
    if (held == in_track() &&
        (!held || (f.track == track && f.bar == bar && f.scene == scene && f.source == source))) return true;
    auto* se = songs();
    auto* sq = seq();
    if (!se || !sq) return false;
    scene_window_close();                  // its title and keys say which it is
    if (!held) {
        se->closeSeqEdit();
        f.clear();
    } else {
        f.clear();
        f.track  = track;
        f.seq    = true;
        f.source = source;
        f.scene  = scene;
        f.bar    = bar;
        if (!se->openSeqEdit((uint8_t)track, bar, scene)) { f.clear(); return false; }
        sq->selectScene(scene);
    }
    editor_refresh();
    return true;
}

void place(crosspad_gui::Place& p)
{
    enum Window { WIN_NONE, WIN_SCENE, WIN_SRC, WIN_BOUNCE };
    enum Stage { ASKING, RUNNING, ENDED };      // ENDED + BounceEnd

    const EditorPlace editor(p);

    const crosspad::ArrangeFocus& f = crosspad::arrangeFocus();
    bool held = in_track();
    int track = held ? f.track : 0, scene = held ? f.scene : 0, source = held ? (int)f.source : 0;
    uint32_t bar = held ? f.bar : 0;
    p.flag(held);
    if (held) {
        p.num(track, 0, crosspad::AudioSong::kTracks - 1);
        p.num(bar, 0, 16383);
        p.num(scene, 0, 31);
        p.num(source, 0, (int)crosspad::SeqSource::Pitch);
    }

    /* The instrument by its folder in the library; the notes the pads have, as
     * Pitch Play left them, name the lanes and the range in SRC. */
    bool inst = s_src == Src::Inst;
    std::string folder, name = s_instName;
    if (inst) {
        const size_t end = s_instPath.find_last_of('/');
        const size_t from = end == std::string::npos || !end ? std::string::npos : s_instPath.find_last_of('/', end - 1);
        if (from != std::string::npos) folder = s_instPath.substr(from + 1, end - from - 1);
    }
    int window = s_sceneWin ? WIN_SCENE : s_srcBox ? WIN_SRC : s_bounceBox ? WIN_BOUNCE : WIN_NONE;
    p.flag(inst);
    if (inst) {
        p.text(folder, 38);
        p.text(name, 22);
    }
    p.num(window, WIN_NONE, WIN_BOUNCE);
    uint8_t map[kSeqPads];
    std::memcpy(map, s_ps.padMidiMap, sizeof(map));
    if (inst || window == WIN_SRC) for (uint8_t& note : map) p.num(note, 0, 127);

    bool armed = s_clearArmed;
    auto* perf = pad_performance();
    int levels = perf ? (int)perf->levels() : 0;
    int stage = !s_bounceText ? ASKING : s_bouncing ? RUNNING : ENDED + (int)s_bounceEnd;
    int bScene = s_bounceScene, bTrack = s_bounceTrack;
    std::string file = s_bounceFile, error = s_bounceError;
    if (window == WIN_SCENE) {
        p.flag(armed);
        p.num(levels, 0, (int)crosspad::PadLevels::Pitch);
    } else if (window == WIN_BOUNCE) {
        p.num(stage, ASKING, ENDED + (int)BOUNCE_REFUSED);
        p.num(bScene, 0, 31);
        if (stage != ASKING) {
            p.num(bTrack, 0, crosspad::AudioSong::kTracks - 1);
            p.text(file, 24);
            p.text(error, 30);
        }
    }
    /* The settings the Tempo window and PRE show: in no file the view has. */
    auto* sq = seq();
    const bool settings = sq && (window == WIN_SCENE || editor.popup == POP_TEMPO_PLACE);
    int quant = 0, strength = 0, countIn = 0, sound = 0, level = 0;
    if (settings) {
        quant = (int)sq->getQuantization();
        strength = sq->getQuantizeStrength();
        countIn = crosspad::transportCountInBars();
        sound = (int)crosspad::transportClickSound();
        level = (int)std::lround(crosspad::transportClickLevel() * 100);
        p.num(quant, 0, (int)crosspad::Quantization::Off);
        p.num(strength, 0, 100);
        p.num(countIn, 0, 2);
        p.num(sound, 0, (int)crosspad::ClickSound::Count - 1);
        p.num(level, 0, 100);
    }
    if (!p.arrived()) return;

    /* What is open and should not be goes first: the encoder is its. */
    if (window != WIN_SCENE) scene_window_close();
    if (window != WIN_SRC) src_close();
    if (window != WIN_BOUNCE) bounce_close();

    if (!show_track(held, track, bar, (uint8_t)scene, (crosspad::SeqSource)source)) p.later();

    auto* host = inst_host();
    if (!inst) {
        if (s_src == Src::Inst) src_to_kit();
    } else if (host && !folder.empty() && folder != ".." && folder.find_first_of("/\\:") == std::string::npos) {
        const std::string path = host->libraryRoot() + "/" + folder + "/" + crosspad::IInstrumentHost::kFileName;
        if (s_src != Src::Inst || s_instPath != path) {
            src_to_inst(path, name);
            if (s_src != Src::Inst) p.later();
        }
    }
    if ((inst || window == WIN_SRC) && std::memcmp(map, s_ps.padMidiMap, sizeof(map)) != 0) {
        std::memcpy(s_ps.padMidiMap, map, sizeof(map));
        s_playGen = crosspad::instrumentPlayState().generation;
        src_fill();
        editor_refresh();
    }

    if (settings) {
        /* Its values are not all in a row: a known one only. */
        if (quant != (int)sq->getQuantization() &&
            (quant <= (int)crosspad::Quantization::SixteenthTriplet || quant == (int)crosspad::Quantization::Off))
            sq->setQuantization((crosspad::Quantization)quant);
        if (strength != sq->getQuantizeStrength()) sq->setQuantizeStrength((uint8_t)strength);
        /* Not transportSetCountInBars(): that saves it. */
        if (countIn != crosspad::transportCountInBars()) {
            if (countIn) sq->setCountInBars((uint8_t)countIn);
            sq->setCountIn(countIn != 0);
        }
        if (sound != (int)crosspad::transportClickSound()) sq->setClickSound((crosspad::ClickSound)sound);
        if (level != (int)std::lround(crosspad::transportClickLevel() * 100)) sq->setClickLevel(level / 100.0f);
    }

    editor.show(p);

    if (window == WIN_SCENE) {
        scene_window_open();
        if (perf && (int)perf->levels() != levels) perf->setLevels((crosspad::PadLevels)levels);
        if (armed != s_clearArmed) {
            s_clearArmed = armed;
            s_clearArmedAt = lv_tick_get();
        }
        sync_ui();
    } else if (window == WIN_SRC) {
        if (!s_srcBox) src_cb(nullptr);
    } else if (window == WIN_BOUNCE) {
        /* The window only: the take is the CrossPad's. */
        if (s_bounceBox && stage == ASKING && s_bounceText) bounce_close();
        if (!s_bounceBox) bounce_cb(nullptr);
        if (!s_bounceBox) { p.later(); return; }
        if (stage == ASKING) {
            if (bScene == s_bounceScene) return;
            bounce_close();                    // asked about another scene
            if (sq && sq->getActiveScene() == bScene) bounce_cb(nullptr);
            else p.later();                    // the scene is on its way
            return;
        }
        const bool ended = s_bounceText && !s_bouncing;
        if (!s_bounceText || bScene != s_bounceScene || bTrack != s_bounceTrack || (ended && stage == RUNNING))
            bounce_show((uint8_t)bScene, (uint8_t)bTrack);
        if (stage == RUNNING) s_bouncing = true;
        else bounce_end((BounceEnd)(stage - ENDED), file, error);
    }
}

}  // namespace

crosspad::SequencerController* seq()
{
    return crosspad::getPlatformServices().sequencer;
}

crosspad::ISongEngine* songs() { return crosspad::getPlatformServices().songEngine; }

bool running()
{
    auto* sq = seq();
    return sq && sq->getState() == crosspad::SequencerState::Running;
}

/* ── an Arrange track's seq: is this screen one, and in what colour ───────
 * Opened from Arrange, this screen is one track of a song; opened on its own
 * it is the groove sequencer it has always been. */
bool in_track()
{
    const crosspad::ArrangeFocus& f = crosspad::arrangeFocus();
    return f.held() && f.seq;
}

lv_color_t track_ink()
{
    return crosspad::arrangeFocus().source == crosspad::SeqSource::Pitch
        ? lv_color_hex(0xA77BF0)      // Pitch Play's purple
        : kAmber;                     // the Sampler's amber
}

bool tempo_from_host() { return s_tempoFromHost.load(std::memory_order_relaxed); }

bool src_is_instrument() { return s_src == Src::Inst; }

/// The kit's sample on the pad, without folder or extension, in the ASCII
/// the 8 px font draws; a note name for an instrument; else "Pad N".
void lane_name(uint8_t pad, char* buf, size_t n)
{
    if (!n) return;
    std::snprintf(buf, n, "Pad %u", (unsigned)pad + 1);
    if (pad >= kSeqPads) return;
    if (s_src == Src::Inst) {
        note_name(s_ps.padMidiMap[pad], buf, n);
        return;
    }
    crosspad::IKitManager* km = crosspad::getKitManager();
    const crosspad::KitInfo* k = km ? km->getCurrentKit() : nullptr;
    if (!k || !k->pads.allocated()) return;
    if (k->engine == crosspad::KitEngine::Pitched) {
        if (k->instrument.padNotesSet) note_name(k->instrument.padNotes[pad], buf, n);
        return;
    }
    const crosspad::Pad& p = k->pads[pad];
    if (p.samples.empty() || p.samples[0].sample.empty()) return;
    const std::string& s = p.samples[0].sample;
    size_t from = s.find_last_of("/\\");
    from = from == std::string::npos ? 0 : from + 1;
    size_t to = s.find_last_of('.');
    if (to == std::string::npos || to < from) to = s.size();
    size_t o = 0;
    for (size_t i = from; i < to && o + 1 < n; ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x80) buf[o++] = c >= 0x20 ? (char)c : '_';
        else if (c >= 0xC0) buf[o++] = '_';     // one mark per non-ASCII letter
    }
    if (!o) return;
    buf[o] = 0;
}

void scene_window_open()
{
    if (!s_root || s_sceneWin || s_srcBox || s_bounceBox || !seq()) return;
    scene_window_build();
}

bool scene_window_shown() { return s_sceneWin != nullptr; }

lv_group_t* main_group() { return s_encGroup; }


}  // namespace seqapp

using namespace seqapp;

namespace {

void tick_cb(lv_timer_t*)
{
    /* What changed in the scene goes back to the block it is. */
    if (in_track()) {
        if (auto* se = songs()) se->syncSeqEdit();
    }
    /* A view is told how the CrossPad's bounce stands (place()). */
    if (s_bouncing && !crosspad_gui::app_feed::following()) bounce_progress();
    src_poll();
    sync_ui();
    editor_tick();
}

}  // namespace

lv_obj_t* Sequencer_create(lv_obj_t* parent, App* app)
{
    /* Before anything is built: the scene tag and the window depend on it. */
    adopt_song_track();

    s_encGroup = crosspad_gui::nav_group_open();

    s_root = lv_obj_create(parent);
    lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_root, kBg, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_radius(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    if (!s_tempoSub) {
        /* Event-bus task: only remember who drives the tempo; the LVGL timer
         * shows it. */
        s_tempoSub = crosspad::getEventBus().subscribe(crosspad::EventType::TempoChanged,
            [](const void* data, crosspad::EventType, void*) {
                const auto* d = static_cast<const crosspad::TempoChangedData*>(data);
                s_tempoFromHost.store(d->source == crosspad::EventSource::MidiInput,
                                      std::memory_order_relaxed);
            }, nullptr);
    }

    /* A track that plays through Pitch Play plays its instrument, not the
     * kit. Pitch Play publishes which one (InstrumentPlayState), so there is
     * nothing to ask the player here: the track said PITCH on Arrange's
     * "plays with" card and this is what that means. With no instrument
     * chosen yet the source stays the kit and EDIT in the scene window is
     * where one is picked. */
    if (in_track() && crosspad::arrangeFocus().source == crosspad::SeqSource::Pitch &&
        s_src == Src::Kit) {
        const crosspad::InstrumentPlayState& ps = crosspad::instrumentPlayState();
        if (!ps.instrumentPath.empty()) src_to_inst(ps.instrumentPath, ps.instrumentName);
    }
    seq_rebuild_pads();

    editor_create(s_root);
    crosspad_gui::Place::set(place);

    s_timer = lv_timer_create(tick_cb, kTickMs, nullptr);

    if (app) {
        app->setOnBack(back_handler);
        app->setOnShow([](lv_obj_t*) {
            /* PLAY, REC and DUB mean this pattern while this screen is up.
             * Opened from an Arrange track it is one block of it, looped on
             * its own here; recording against the song is Arrange's REC. */
            open_track_block();
            /* CLIP EDIT on a song that plays: the song plays on, an edit
             * here heard in it, and PLAY / STOP stay the song's -- as Pitch
             * Play hands it over. Stopped, PLAY loops the block here. */
            auto* se = songs();
            if (!(in_track() && se && se->playing()))
                crosspad::transportClaim(crosspad::sequencerTransport());
            editor_refresh();
            if (s_timer) lv_timer_resume(s_timer);
        });
    }

    return s_root;
}

void Sequencer_destroy(lv_obj_t* root)
{
    crosspad_gui::Place::clear(place);
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = nullptr;
    }
    /* A screen closed with erase still held must not leave every later hit
     * erasing instead of playing. The loop itself keeps running, and so does
     * a bounce: it finishes on its own and lands in the song. Note repeat
     * goes with the screen. */
    if (auto* sq = seq()) {
        sq->setErasing(false);
        sq->setNoteRepeat(crosspad::NoteRepeat::Off);
    }
    editor_destroy();

    /* The pads go back to the kit's. The engine too -- unless a bounce is
     * still capturing them, which it does on its own after the screen is
     * gone: reloading the kit under it would record the wrong instrument.
     * It is then held until SRC is set back to KIT, or Pitch Play takes it. */
    src_drop_pads();
    if (s_src == Src::Inst && !s_bouncing) {
        if (auto* h = inst_host()) h->release();
        s_src = Src::Kit;
        s_instPath.clear();
        s_instName.clear();
    }
    s_instReady.store(false);
    if (s_srcPadLogic) s_srcPadLogic->setReady(false);
    s_srcNote.clear();
    s_srcListing = false;

    for (lv_group_t** g : {&s_srcGroup, &s_bounceGroup, &s_sceneGroup, &s_encGroup}) crosspad_gui::nav_group_close(*g);
    s_bounceBox = s_bounceText = s_bounceBar = s_bounceBtn = nullptr;
    s_bouncing = false;
    s_srcBox = s_srcList = s_srcNoteLbl = s_srcOctLbl = s_srcChordLbl = s_srcClose = s_srcLabel = nullptr;
    s_sceneWin = s_sceneName = nullptr;
    for (auto& k : s_sceneKeys) k = nullptr;
    s_syncBtn = s_levelsBtn = s_clearBtn = s_preBtn = s_eraseBtn = nullptr;
    s_clearArmed = false;
    s_root = nullptr;

    if (root) lv_obj_delete_async(root);
}

// Auto-registration: the app shows up in the launcher with no wiring anywhere
// else. No pad logic: the pads stay the Sampler's, so they play and record here
// exactly as they do everywhere else.
REGISTER_APP(Sequencer, nullptr, "sequencer.png",
             Sequencer_create, Sequencer_destroy,
             nullptr, nullptr, nullptr, 0)
