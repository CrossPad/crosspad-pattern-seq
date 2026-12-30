// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file seq_editor.cpp
 * @brief The Sequencer's screen, concept D ("LVGL PROTO/crosspad-seq-lvgl").
 *
 * Under the shared transport bar, in the 320 x 200 left to the app:
 *
 *   y 0..40    the green row: the page's keys (lv buttons, rebuilt only when the
 *              page changes -- SEQ, EDIT or the REP rates). PLAY, REC, DUB and
 *              the tempo are the shared bar's, so not here.
 *   y 29..40   the bar strip, drawn: the loop's bars, the bar on show, the
 *              playhead; its two ends open the scene window
 *   y 40..56   the ruler, drawn: GRID / STEP / PAD switch, beats, the selection
 *   y 56..200  the editor, drawn: GRID (16 pads by the bar's grid), STEP
 *              (8 pads a page: mute, volume, pan, 16 steps) or PAD (one pad's
 *              steps, big, for the encoder, over the whole sequence in small)
 *
 * A pad hit selects its lane in every view and focuses its note in the bar
 * on show nearest the playhead (stopped: the cursor).
 *
 * Everything drawn is drawn into the layer from the pattern -- no object per
 * cell, which on this board is the difference between a screen and running
 * out of PSRAM. The notes are the sequencer's own (core 2.56 note editing);
 * this file keeps only a snapshot of them for drawing and hit-testing.
 *
 * Nothing is rebuilt inside the callback of a button it deletes: a click marks
 * the screen dirty and the app's timer rebuilds.
 */

#include "seq_internal.h"
#include "crosspad-gui/design/cp_scale.h"
#include "crosspad-gui/components/nav_group.h"

#include "crosspad/kit/IKitManager.hpp"
#include "crosspad/kit/KitInfo.hpp"
#include "crosspad/pad/IPadMix.hpp"
#include "crosspad/pad/PadManager.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/song/ArrangeFocus.hpp"
#include "crosspad/transport/SongTransport.hpp"
#include "crosspad/transport/Transport.hpp"
#include "crosspad-gui/components/transport_bar.h"
#include "crosspad-gui/twin/app_feed.h"
#include "crosspad-gui/design/cp_design.h"
#include "crosspad-gui/widgets/gui_helpers.h"

#include "lvgl.h"
#include "src/core/lv_obj_class_private.h"   // lv_obj_class_t fields: a class of our own

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef ESP_PLATFORM
  #include "esp_attr.h"
  #define SEQ_SLOW_BSS EXT_RAM_BSS_ATTR
#else
  #define SEQ_SLOW_BSS
#endif

namespace seqapp {
namespace {

// ── palette and type ───────────────────────────────────────────────────────

const lv_color_t C_BG    = lv_color_hex(0x16181B);
const lv_color_t C_KEY   = lv_color_hex(0x20242A);
const lv_color_t C_GRID  = lv_color_hex(0x1B1E22);
const lv_color_t C_LINE  = lv_color_hex(0x2C3138);
const lv_color_t C_CELL  = lv_color_hex(0x343A42);
const lv_color_t C_LINE2 = lv_color_hex(0x4A515A);
const lv_color_t C_LINE3 = lv_color_hex(0x5A626C);
const lv_color_t C_TEXT  = lv_color_hex(0xE8EAED);
const lv_color_t C_DIM   = lv_color_hex(0x7B828B);
const lv_color_t C_DIM2  = lv_color_hex(0x3A4048);
const lv_color_t C_LIME  = lv_color_hex(0xC6FF47);
const lv_color_t C_NOTE  = lv_color_hex(0x9CD639);
const lv_color_t C_RED   = lv_color_hex(0xFF5C5C);
const lv_color_t C_AMBER = lv_color_hex(0xFFC857);
const lv_color_t C_GREEN = lv_color_hex(0x00FF88);
const lv_color_t C_INK   = lv_color_hex(0x06120C);
const lv_color_t C_TINT  = lv_color_hex(0x3A302A);
constexpr lv_opa_t TILE_OPA = 36;                    ///< rgba(6,18,12,0.14) on the green row

/* The prototype's 8 / 10 / 12 / 14 / 18. This firmware builds no Montserrat 8
 * or 12: the 8 is crosspad-gui's body font, and a key's value is set in 14
 * when it fits its tile and in 10 when it does not. */
const lv_font_t* const F8  = &cp_font_body_8;
const lv_font_t* const F10 = &lv_font_montserrat_10;
const lv_font_t* const F14 = &lv_font_montserrat_14;
const lv_font_t* const F18 = &lv_font_montserrat_18;

// ── the model ──────────────────────────────────────────────────────────────

constexpr int     NL   = 16;
constexpr int32_t PPQ  = crosspad::SequencerLimits::PPQ;   // 96
constexpr int32_t T16  = PPQ / 4;                          // a sixteenth
constexpr int32_t TBAR = PPQ * 4;                          // a 4/4 bar
constexpr uint16_t kMaxNotes = 192;                        // PatternSequencer::kMaxEvents

/* The grid's cells a bar, triplets between their neighbours by density. */
constexpr int     kRes         = 5;
const int         RES_STEPS[kRes] = {8, 12, 16, 24, 32};
const char* const RES_L[kRes]     = {"1/8", "1/8T", "1/16", "1/16T", "1/32"};
constexpr int     kRes16          = 2;                     ///< 1/16, where the grid starts
/* Swing is on straight subdivisions only. */
const char* const SW_RES_L[3]  = {"1/8", "1/16", "1/32"};
const uint8_t     SWING_PER[3] = {2, 4, 8};                // the engine's subdivision per SW_RES_L
/* What a take snaps to: the seven the screen had before concept D. */
constexpr int     kRecQ = 7;
const char* const RECQ_L[kRecQ] = {"OFF", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"};
const crosspad::Quantization RECQ_V[kRecQ] = {
    crosspad::Quantization::Off, crosspad::Quantization::Quarter, crosspad::Quantization::Eighth,
    crosspad::Quantization::EighthTriplet, crosspad::Quantization::Sixteenth,
    crosspad::Quantization::SixteenthTriplet, crosspad::Quantization::ThirtySecond};
const char* const REP_L[8]     = {"OFF", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/32T"};
const int32_t     LENS[5]      = {12, 24, 48, 96, 192};
const char* const LEN_L[5]     = {"1/32", "1/16", "1/8", "1/4", "1/2"};
const char* const SCOPE_L[3]   = {"NOTE", "ROW", "BAR"};
/* The engine holds eight bars a scene; the prototype's 16 is not offered. */
const uint8_t     LOOPS[4]     = {1, 2, 4, 8};
/* A sampler's swing steps and the 0..100 the engine counts: (s - 50) * 4,
 * except the triplet feel, which those machines print as 66 and mean as two
 * thirds of the pair -- 67 here. */
const uint8_t     SW_SAMPLER[7] = {50, 54, 58, 62, 66, 70, 75};
const uint8_t     SW_ENGINE[7]  = {0, 16, 32, 48, 67, 80, 100};

enum { POP_NONE, POP_TEMPO, POP_SWING };
static_assert(POP_TEMPO == POP_TEMPO_PLACE, "what the place says");
enum { VIEW_GRID, VIEW_STEP, VIEW_PAD, VIEW_COUNT };

/* The app's height under the shared transport bar, and the editor's under
 * the green row and the ruler. */
constexpr int32_t SCREEN_H = 240 - TRANSPORT_BAR_HEIGHT;
constexpr int32_t ED_Y     = 56;
enum Page { PAGE_SEQ, PAGE_EDIT, PAGE_REP };

/// A note of the scene on show, as the sequencer has it.
struct Note { int32_t t; int32_t len; uint16_t idx; uint8_t pad; uint8_t vel; };
struct ClipNote { int32_t t; int32_t len; uint8_t pad; uint8_t vel; };

SEQ_SLOW_BSS Note     s_notes[kMaxNotes];
SEQ_SLOW_BSS ClipNote s_clip[kMaxNotes];

struct State {
    int      bar = 0;           ///< the bar on show
    int      lane = 0;          ///< the pad selected
    int32_t  selT = 0;          ///< the grid position selected, ticks into the scene
    bool     follow = true;     ///< the bar on show follows the playhead
    int      res = kRes16;      ///< RES_STEPS index
    bool     edit = false;      ///< MODE: SEQ or EDIT
    int      scope = 0;         ///< what EDIT's keys change: the note, the row, the bar
    int      view = VIEW_GRID;
    int      rackPage = 0;      ///< STEP: pads 1-8 or 9-16
    int      popup = POP_NONE;
    bool     repOpen = false;   ///< the REP rates are on the green row
    int      rep = 0;           ///< NoteRepeat: kept between visits
    uint32_t taps[6] = {};
    int      ntaps = 0;
    uint32_t flashUntil = 0;
    bool     dirty = true;      ///< rebuild what is built from objects
} S;

uint16_t s_noteCount = 0;
uint32_t s_noteHash = 0;
uint16_t s_clipCount = 0;
bool     s_clipValid = false;
int      s_clipBar = 0;
char     s_laneName[NL][12] = {};

lv_obj_t* s_root   = nullptr;
lv_obj_t* s_top    = nullptr;
lv_obj_t* s_posbar = nullptr;
lv_obj_t* s_header = nullptr;
lv_obj_t* s_switch = nullptr;   ///< its view keys, one step of the encoder
lv_obj_t* s_editor = nullptr;
lv_obj_t* s_pop    = nullptr;
lv_group_t* s_popGroup = nullptr;
int       s_builtPage = -1;
int       s_builtPopup = POP_NONE;
int32_t   s_headX = -1;      ///< GRID playhead as drawn, editor-local x
int       s_cur16 = -1;      ///< the sixteenth under the playhead, in the bar on show
int32_t   s_ovX = -1;        ///< PAD: the overview's playhead as drawn
bool      s_wasPlaying = false;  ///< a start (the shared bar's PLAY) brings LIVE back
int       s_pvCur = -1;      ///< PAD: the step under the playhead, as drawn
uint32_t  s_nameTick = 0;

/* The pad manager's stamp of the last hit a player made, as the tick last
 * took it up: a hit is a stamp that moved. */
uint32_t s_hitStamp = 0;

// ── ids: a key's user data is id * 100 + index ─────────────────────────────

enum {
    ID_MODE = 1, ID_TEMPO, ID_GRIDRES, ID_SWING, ID_POS, ID_REP, ID_MUTE, ID_SOLO,
    ID_SCOPE, ID_NUDGE_M, ID_NUDGE_P, ID_VEL_M, ID_VEL_P, ID_LEN, ID_QNT, ID_CLIP,
    ID_REPRATE, ID_REPCLOSE,
    ID_POP_CLOSE, ID_BPM_M, ID_BPM_P, ID_BPM_VAL, ID_TAP, ID_LOOP, ID_MET, ID_METSND, ID_METVOL,
    ID_COUNTIN, ID_RECQ, ID_QSTR,
    ID_SW_M, ID_SW_P, ID_SW_VAL, ID_SW_RESET, ID_SW_PRESET, ID_SW_RES, ID_SW_PAD
};
inline void* UD(int id, int idx) { return (void*)(intptr_t)(id * 100 + idx); }
inline int   ud_of(lv_obj_t* o) { return o ? (int)(intptr_t)lv_obj_get_user_data(o) : 0; }
/// The same key after a rebuild: LEN's index is the length it shows, not which key.
inline bool  same_key(int a, int b) { return a && a / 100 == b / 100 && (a / 100 == ID_LEN || a % 100 == b % 100); }

// ── the scene on show ──────────────────────────────────────────────────────

uint8_t scene() { auto* sq = seq(); return sq ? sq->getActiveScene() : 0; }
int loop_bars()
{
    auto* sq = seq();
    const int b = sq ? sq->getSceneBars(scene()) : 1;
    return b > 0 ? b : 1;
}
int32_t loop_ticks() { return loop_bars() * TBAR; }
bool  song_holds();
/// The playhead in the scene's ticks, -1 with nothing playing it.
float playhead();

int     u_ticks() { return TBAR / RES_STEPS[S.res]; }
int32_t snap_t(int32_t t) { const int u = u_ticks(); return (int32_t)std::lround((double)t / u) * u; }
int32_t snap16(int32_t t) { return (int32_t)std::lround((double)t / T16) * T16; }
/* What a cell of the editor on show is: GRID's value in GRID and PAD, a
 * sixteenth in STEP, whose sixteen keys are sixteenths whatever GRID says. The
 * selection, NUDGE and QNT count in it: with GRID's own value in STEP, a note
 * on step 2, 4, .. 16 at GRID 1/8 was never the selected one. */
int     cell_ticks() { return S.view == VIEW_STEP ? T16 : u_ticks(); }
int32_t snap_cell(int32_t t) { return S.view == VIEW_STEP ? snap16(t) : snap_t(t); }
bool in_bar(int32_t t, int bar)
{
    const int u = cell_ticks();
    return t >= bar * TBAR - u / 2 && t < bar * TBAR + TBAR - u / 2;
}
bool audible(int l)
{
    auto* sq = seq();
    if (!sq) return true;
    const uint8_t solo = sq->getSoloPad();
    return solo < NL ? l == solo : !sq->isPadMuted((uint8_t)l);
}

/// The scene's notes, read again; true when they differ from the last read.
bool snapshot()
{
    auto* sq = seq();
    const uint8_t sc = scene();
    uint16_t n = 0;
    uint32_t h = 2166136261u ^ sc ^ ((uint32_t)loop_bars() << 8);
    const uint16_t count = sq ? sq->getSceneEventCount(sc) : 0;
    for (uint16_t i = 0; i < count && n < kMaxNotes; ++i) {
        uint32_t ticks = 0, len = 0;
        uint8_t pad = 0, vel = 0;
        if (!sq->getSceneNote(sc, i, ticks, len, pad, vel) || pad >= NL) continue;
        s_notes[n++] = {(int32_t)ticks, (int32_t)len, i, pad, vel};
        h = (h ^ ticks) * 16777619u;
        h = (h ^ (len << 8) ^ pad ^ ((uint32_t)vel << 4)) * 16777619u;
    }
    s_noteCount = n;
    const bool changed = h != s_noteHash;
    s_noteHash = h;
    return changed;
}

int lane_find(int l, int32_t gt, bool sixteenths)
{
    for (uint16_t i = 0; i < s_noteCount; ++i) {
        const Note& n = s_notes[i];
        if (n.pad == l && (sixteenths ? snap16(n.t) : snap_t(n.t)) == gt) return i;
    }
    return -1;
}

Note* cur_note()
{
    for (uint16_t i = 0; i < s_noteCount; ++i) {
        Note& n = s_notes[i];
        if (n.pad == S.lane && in_bar(n.t, S.bar) && snap_cell(n.t) == S.selT) return &n;
    }
    return nullptr;
}

/// GRID's value or the view changes in @p change: the selection goes to a cell
/// of what is on show after it, the one of the note selected when there is one.
template <typename Fn>
void reselect(Fn change)
{
    const Note* cur = cur_note();
    const int32_t t = cur ? cur->t : S.selT;
    change();
    /* A note nudged over the bar line may be a cell of the bar beside it now. */
    const int32_t first = S.bar * TBAR;
    S.selT = std::clamp(snap_cell(t), first, first + TBAR - cell_ticks());
}

bool in_scope(const Note& n)
{
    if (S.scope == 2) return true;
    if (n.pad != S.lane) return false;
    return S.scope == 1 || snap_cell(n.t) == S.selT;
}

/// Each note EDIT's scope covers, changed by @p fn and written back.
template <typename Fn>
void each_in_scope(Fn fn)
{
    auto* sq = seq();
    if (!sq) return;
    const uint8_t sc = scene();
    const int32_t loop = loop_ticks();
    for (uint16_t i = 0; i < s_noteCount; ++i) {
        Note n = s_notes[i];
        if (!in_bar(n.t, S.bar) || !in_scope(n)) continue;
        fn(n);
        n.t = std::max<int32_t>(0, std::min<int32_t>(loop - 1, n.t));
        sq->setSceneNote(sc, n.idx, (uint32_t)n.t, n.vel, (uint32_t)n.len);
    }
    snapshot();
}

void set_bar(int b)
{
    const int32_t rel = ((S.selT % TBAR) + TBAR) % TBAR;
    S.bar = b;
    S.selT = b * TBAR + rel;
}

/// The bar on show, kept inside the scene when the scene gets shorter.
void clamp_bar()
{
    if (S.bar >= loop_bars()) set_bar(0);
}

void request_rebuild() { S.dirty = true; }

/// A pad hit: its lane selected, and the cursor on its note in the bar on
/// show nearest the playhead (the hit just recorded, in a take) or, stopped,
/// nearest the cursor. A pad with no note there keeps the cursor's column.
void focus_pad_note(int l, float ph)
{
    S.lane = l;
    if (S.view == VIEW_STEP) S.rackPage = l >= 8;
    const float at = (ph >= 0 && (int)(ph / TBAR) == S.bar) ? ph : (float)S.selT;
    int best = -1;
    float bestD = 0;
    for (uint16_t i = 0; i < s_noteCount; ++i) {
        const Note& n = s_notes[i];
        if (n.pad != l || !in_bar(n.t, S.bar)) continue;
        const float d = std::fabs((float)n.t - at);
        if (best < 0 || d < bestD) { best = i; bestD = d; }
    }
    if (best >= 0) S.selT = snap_cell(s_notes[best].t);
}

/// Tap on a cell: an empty one gets a note and is selected; the selected
/// note goes; another note is selected. STEP in SEQ mode toggles.
void tap_cell(int l, int32_t gt, bool sixteenths, bool toggle)
{
    auto* sq = seq();
    if (!sq || gt < 0 || gt >= loop_ticks()) return;
    const uint8_t sc = scene();
    const int i = lane_find(l, gt, sixteenths);
    if (toggle) {
        if (i >= 0) sq->removeSceneNote(sc, s_notes[i].idx);
        else        sq->addSceneNote(sc, (uint32_t)gt, (uint8_t)l, 100, T16);
    } else if (i >= 0 && S.lane == l && S.selT == gt) {
        sq->removeSceneNote(sc, s_notes[i].idx);
        snapshot();
        return;
    } else if (i < 0) {
        sq->addSceneNote(sc, (uint32_t)gt, (uint8_t)l, 100, T16);
    }
    S.lane = l;
    S.selT = gt;
    snapshot();
}

// ── the kit's mix, from the STEP rack ──────────────────────────────────────

crosspad::KitInfo* kit()
{
    auto* km = crosspad::getKitManager();
    return km ? km->getCurrentKit() : nullptr;
}
bool pitched(const crosspad::KitInfo* k) { return k && k->engine == crosspad::KitEngine::Pitched; }
int vol_max(const crosspad::KitInfo* k) { return pitched(k) ? 100 : 127; }
int pan_min(const crosspad::KitInfo* k) { return pitched(k) ? -100 : -64; }
int pan_max(const crosspad::KitInfo* k) { return pitched(k) ? 100 : 63; }

void apply_mix(int pad, int vol, int pan)
{
    crosspad::KitInfo* k = kit();
    if (!k || pad < 0 || pad >= NL) return;
    crosspad::Pad& p = k->pads[pad];
    p.volume = vol;
    p.pan = pan;
    p.dirtyModified = true;
    if (auto* mix = crosspad::getPlatformServices().padMix) mix->setPadMix((uint8_t)pad, vol, pan);
}

/// Volume a step round a quarter, a half, three quarters and all of it.
void cycle_vol(int pad)
{
    crosspad::KitInfo* k = kit();
    if (!k) return;
    static const float kSteps[4] = {0.25f, 0.5f, 0.78f, 1.0f};
    const int max = vol_max(k);
    const float now = (float)k->pads[pad].volume / (float)max;
    int next = 0;
    for (int i = 0; i < 4; ++i) {
        if (kSteps[i] > now + 0.02f) { next = i; break; }
    }
    apply_mix(pad, (int)std::lround(kSteps[next] * max), k->pads[pad].pan);
}

/// Pan round centre, right, left.
void cycle_pan(int pad)
{
    crosspad::KitInfo* k = kit();
    if (!k) return;
    const int pan = k->pads[pad].pan;
    const int next = pan == 0 ? pan_max(k) : (pan > 0 ? pan_min(k) : 0);
    apply_mix(pad, k->pads[pad].volume, next);
}

// ── objects ────────────────────────────────────────────────────────────────

void on_btn(lv_event_t* e);

lv_obj_t* box(lv_obj_t* parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_color_t bg, lv_opa_t opa,
              int32_t radius)
{
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, CP_S(x), CP_S(y));
    lv_obj_set_size(o, CP_S(w), CP_S(h));
    lv_obj_set_style_bg_color(o, bg, 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    lv_obj_set_style_radius(o, CP_S(radius), 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

lv_obj_t* text(lv_obj_t* parent, const char* s, const lv_font_t* f, lv_color_t c)
{
    lv_obj_t* l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    return l;
}

void set_text(lv_obj_t* l, const char* s)
{
    if (l && std::strcmp(lv_label_get_text(l), s) != 0) lv_label_set_text(l, s);
}
void set_color(lv_obj_t* l, lv_color_t c)
{
    if (l && !lv_color_eq(lv_obj_get_style_text_color(l, LV_PART_MAIN), c)) lv_obj_set_style_text_color(l, c, 0);
}
void set_bg(lv_obj_t* o, lv_color_t c, lv_opa_t opa)
{
    if (!o) return;
    if (!lv_color_eq(lv_obj_get_style_bg_color(o, LV_PART_MAIN), c)) lv_obj_set_style_bg_color(o, c, 0);
    if (lv_obj_get_style_bg_opa(o, LV_PART_MAIN) != opa) lv_obj_set_style_bg_opa(o, opa, 0);
}

/// A key: clickable, in @p group, with a white ring when the encoder is on it.
lv_obj_t* button(lv_obj_t* parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_color_t bg, lv_opa_t opa,
                 int32_t radius, void* ud, lv_group_t* group)
{
    lv_obj_t* b = box(parent, x, y, w, h, bg, opa, radius);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(b, ud);
    lv_obj_add_event_cb(b, on_btn, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(b, on_btn, LV_EVENT_SHORT_CLICKED, nullptr);
    crosspad_gui::nav_focus_ring(b, lv_color_white(), lv_color_black(), 0);   // round it: a tile's text goes to its edge
    if (group) lv_group_add_obj(group, b);
    return b;
}

/// On a key with a hold of its own (on_hold()).
constexpr lv_obj_flag_t KEY_HOLDS = LV_OBJ_FLAG_USER_1;

/// Gives key @p b a hold: @p cb at LVGL's long press, and no tap on the
/// release that ends it.
void on_hold(lv_obj_t* b, lv_event_cb_t cb)
{
    lv_obj_add_flag(b, KEY_HOLDS);
    lv_obj_add_event_cb(b, cb, LV_EVENT_LONG_PRESSED, nullptr);
}

/// The event is a key's tap. LVGL sends CLICKED on every release, the one
/// after a long press too, and SHORT_CLICKED only when the press was short:
/// a key with a hold taps on the second, every other key on the first, so a
/// slow finger still presses it.
bool is_tap(lv_event_t* e)
{
    const bool holds = lv_obj_has_flag(static_cast<lv_obj_t*>(lv_event_get_current_target(e)), KEY_HOLDS);
    return lv_event_get_code(e) == (holds ? LV_EVENT_SHORT_CLICKED : LV_EVENT_CLICKED);
}

/// The font a value is set in: 14 where it fits the tile, 10 where not.
const lv_font_t* value_font(const char* s, int32_t w)
{
    /* lv_text_get_size(), not lv_text_get_width(): the latter went private
     * in LVGL 9.4 (the PC simulator's LVGL), the former is public in both. */
    lv_point_t sz;
    lv_text_get_size(&sz, s, F14, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x <= CP_S(w - 4) ? F14 : F10;
}

// ── the green row ──────────────────────────────────────────────────────────

enum class Kind : uint8_t { Value, Icon, Letter, Split, Rate };
struct Tile {
    int       id = 0;
    Kind      kind = Kind::Value;
    int32_t   w = 0;
    lv_obj_t* btn = nullptr;
    lv_obj_t* key = nullptr;    ///< caption (Value, Split), symbol (Icon), letter (Letter)
    lv_obj_t* val = nullptr;    ///< value (Value, Split, Rate)
};
constexpr int kMaxTiles = 12;
Tile s_tiles[kMaxTiles];
int  s_tileCount = 0;

/* The screen is drawn for the board's 320 x 200. On a larger one (the PC
 * simulator's 16:9 fullscreen) the top bar's tiles, the strip, the grid and
 * the rack stretch by the width and the editor's rows by the height;
 * editor_create() sets these from the root. The design's numbers on
 * 320 x 200, under the transport bar. */
int32_t s_W = 320, s_H = SCREEN_H;
/// A design x, and a design span's width, on the screen as it is.
int32_t sx(int32_t x) { return x * s_W / 320; }
int32_t sw(int32_t x, int32_t w) { return sx(x + w) - sx(x); }
int32_t ed_h() { return s_H - ED_Y; }   ///< the editor under the green row and the ruler: 144

Tile& add_tile(int id, Kind kind, int32_t x, int32_t w, int idx = 0)
{
    /* The design's place on the 320 px bar, stretched with the screen. */
    w = sw(x, w);
    x = sx(x);
    Tile& t = s_tiles[s_tileCount++];
    t = Tile{};
    t.id = id;
    t.kind = kind;
    t.w = w;
    if (kind == Kind::Split) {
        /* Two keys in one tile: the encoder reaches each half. */
        t.btn = box(s_top, x, 2, w, 28, C_INK, TILE_OPA, 6);
        t.key = text(t.btn, "", F8, C_INK);
        lv_obj_set_style_text_opa(t.key, 205, 0);
        lv_obj_align(t.key, LV_ALIGN_TOP_MID, 0, CP_S(2));
        lv_obj_t* m = button(t.btn, 2, 13, 15, 13, C_INK, 41, 4, UD(id, 0), main_group());
        lv_obj_center(text(m, LV_SYMBOL_LEFT, F10, C_INK));
        lv_obj_t* p = button(t.btn, w - 17, 13, 15, 13, C_INK, 41, 4, UD(id + 1, 0), main_group());
        lv_obj_center(text(p, LV_SYMBOL_RIGHT, F10, C_INK));
        t.val = text(t.btn, "", F10, C_INK);
        lv_obj_align(t.val, LV_ALIGN_BOTTOM_MID, 0, CP_S(-2));
        return t;
    }
    t.btn = button(s_top, x, 2, w, 28, C_INK, TILE_OPA, 6, UD(id, idx), main_group());
    switch (kind) {
        case Kind::Value:
            t.key = text(t.btn, "", F8, C_INK);
            lv_obj_set_style_text_opa(t.key, 205, 0);
            lv_obj_align(t.key, LV_ALIGN_TOP_MID, 0, CP_S(3));
            t.val = text(t.btn, "", F14, C_INK);
            lv_obj_align(t.val, LV_ALIGN_BOTTOM_MID, 0, CP_S(-1));
            break;
        case Kind::Icon:
        case Kind::Letter:
            t.key = text(t.btn, "", F14, C_INK);
            lv_obj_center(t.key);
            break;
        case Kind::Rate: {
            const char* nm = REP_L[idx];
            const bool sub = idx == 0 || nm[std::strlen(nm) - 1] == 'T';
            t.val = text(t.btn, "", F14, C_INK);
            lv_obj_align(t.val, LV_ALIGN_TOP_MID, 0, CP_S(sub ? 2 : 7));
            t.key = text(t.btn, "", F8, C_INK);
            lv_obj_align(t.key, LV_ALIGN_BOTTOM_MID, 0, CP_S(-3));
            break;
        }
        case Kind::Split:
            break;
    }
    return t;
}

Page page() { return S.repOpen ? PAGE_REP : (S.edit ? PAGE_EDIT : PAGE_SEQ); }

void build_topbar()
{
    /* The key the encoder is on is the one it is on after the rebuild. */
    lv_group_t* g = main_group();
    const int focused = g ? ud_of(lv_group_get_focused(g)) : 0;

    lv_obj_clean(s_top);
    s_tileCount = 0;
    const Page p = page();
    if (p == PAGE_REP) {
        for (int i = 0; i < 8; ++i) add_tile(ID_REPRATE, Kind::Rate, 4 + i * 34, 32, i);
        add_tile(ID_REPCLOSE, Kind::Icon, 278, 36);
    } else if (p == PAGE_SEQ) {
        add_tile(ID_MODE, Kind::Value, 4, 38);
        /* The loop's length on the key; the window behind it has the tempo,
         * the metronome, the count-in and the record quantize. */
        add_tile(ID_TEMPO, Kind::Value, 45, 38);
        add_tile(ID_GRIDRES, Kind::Value, 86, 40);
        add_tile(ID_SWING, Kind::Value, 129, 42);
        /* Held, POS opens the scene window: the encoder's way to it,
         * the bar strip being a finger's. */
        on_hold(add_tile(ID_POS, Kind::Value, 174, 42).btn, [](lv_event_t*) { scene_window_open(); });
        add_tile(ID_REP, Kind::Value, 219, 38);
        add_tile(ID_MUTE, Kind::Letter, 260, 26);
        add_tile(ID_SOLO, Kind::Letter, 289, 26);
    } else {
        add_tile(ID_MODE, Kind::Value, 3, 34);
        add_tile(ID_SCOPE, Kind::Value, 39, 38);
        add_tile(ID_NUDGE_M, Kind::Split, 79, 60);
        add_tile(ID_VEL_M, Kind::Split, 141, 56);
        add_tile(ID_LEN, Kind::Value, 199, 40);
        add_tile(ID_QNT, Kind::Value, 241, 30);
        add_tile(ID_CLIP, Kind::Value, 273, 44);
    }
    s_builtPage = p;

    if (g) {
        /* The view switch and the editor after the keys, in the order the
         * screen reads. */
        for (lv_obj_t* o : {s_switch, s_editor}) {
            if (!o) continue;
            lv_group_remove_obj(o);
            lv_group_add_obj(g, o);
        }
        lv_obj_t* again = nullptr;
        for (int i = 0; i < s_tileCount && !again; ++i) {
            lv_obj_t* b = s_tiles[i].btn;
            if (s_tiles[i].kind == Kind::Split) {
                for (uint32_t c = 0; c < lv_obj_get_child_count(b) && !again; ++c) {
                    lv_obj_t* k = lv_obj_get_child(b, (int32_t)c);
                    if (lv_obj_has_flag(k, LV_OBJ_FLAG_CLICKABLE) && same_key(focused, ud_of(k))) again = k;
                }
            } else if (same_key(focused, ud_of(b))) {
                again = b;
            }
        }
        if (again) lv_group_focus_obj(again);
        else if (focused && s_tileCount) lv_group_focus_obj(s_tiles[0].btn);
    }
}

/// One tile's look, set only where it differs from what is drawn.
void paint_raw(Tile& t, const char* key, const char* val, lv_color_t bg, lv_opa_t opa, lv_color_t fg)
{
    set_bg(t.btn, bg, opa);
    if (t.key && key) { set_text(t.key, key); set_color(t.key, fg); }
    if (t.val && val) {
        set_text(t.val, val);
        set_color(t.val, fg);
        const lv_font_t* f = value_font(val, t.w);
        if (lv_obj_get_style_text_font(t.val, LV_PART_MAIN) != f) lv_obj_set_style_text_font(t.val, f, 0);
    }
}

/// Lit (ink, green or @p hotInk text) or not (a tint, ink text).
void paint_tile(Tile& t, const char* key, const char* val, bool hot, lv_color_t hotInk = C_GREEN)
{
    paint_raw(t, key, val, C_INK, hot ? (lv_opa_t)LV_OPA_COVER : TILE_OPA, hot ? hotInk : C_INK);
}

int swing_sampler(uint8_t intensity)
{
    for (int i = 0; i < 7; ++i) if (SW_ENGINE[i] == intensity) return SW_SAMPLER[i];
    return 50 + (intensity + 2) / 4;
}
int swing_res_index(uint8_t perBeat) { return perBeat == 8 ? 2 : (perBeat == 4 ? 1 : 0); }

void paint_topbar()
{
    auto* sq = seq();
    if (!sq) return;
    char buf[24];
    for (int i = 0; i < s_tileCount; ++i) {
        Tile& t = s_tiles[i];
        switch (t.id) {
            case ID_MODE:
                paint_tile(t, "MODE", S.edit ? "EDIT" : "SEQ", S.edit);
                break;
            case ID_TEMPO:
                std::snprintf(buf, sizeof(buf), "%db", loop_bars());
                paint_tile(t, "LOOP", buf, S.popup == POP_TEMPO);
                break;
            case ID_GRIDRES:
                paint_tile(t, "GRID", RES_L[S.res], false);
                break;
            case ID_SWING: {
                const uint8_t sw = sq->getSwing();
                std::snprintf(buf, sizeof(buf), "%d%%", swing_sampler(sw));
                paint_tile(t, "SWING", buf, S.popup == POP_SWING || sw > 0);
                break;
            }
            case ID_POS: {
                const float ph = playhead();
                const bool run = ph >= 0.0f;
                if (run) {
                    std::snprintf(buf, sizeof(buf), "%d.%d", (int)(ph / TBAR) + 1,
                                  (int)(std::fmod(ph, (float)TBAR) / PPQ) + 1);
                } else {
                    std::snprintf(buf, sizeof(buf), "%d.1", S.bar + 1);
                }
                paint_tile(t, run ? (S.follow ? "LIVE" : "FREE") : "POS", buf, run && S.follow);
                break;
            }
            case ID_REP:
                paint_tile(t, "REP", REP_L[S.rep], S.rep > 0);
                break;
            case ID_MUTE: {
                const bool m = sq->isPadMuted((uint8_t)S.lane);
                paint_raw(t, "M", nullptr, m ? C_AMBER : C_INK, m ? (lv_opa_t)LV_OPA_COVER : TILE_OPA, C_INK);
                break;
            }
            case ID_SOLO:
                paint_tile(t, "S", nullptr, sq->getSoloPad() == S.lane);
                break;
            case ID_SCOPE:
                paint_tile(t, "SCOPE", SCOPE_L[S.scope], S.scope > 0);
                break;
            case ID_NUDGE_M: {
                const Note* cur = cur_note();
                if (S.scope == 0 && cur) {
                    const int nud = cur->t - snap_cell(cur->t);
                    std::snprintf(buf, sizeof(buf), "%s%d", nud > 0 ? "+" : "", nud);
                } else {
                    std::snprintf(buf, sizeof(buf), "%s", S.scope == 0 ? "-" : "+/-");
                }
                paint_tile(t, "NUDGE", buf, false);
                break;
            }
            case ID_VEL_M: {
                const Note* cur = cur_note();
                if (S.scope == 0 && cur) std::snprintf(buf, sizeof(buf), "%u", (unsigned)cur->vel);
                else std::snprintf(buf, sizeof(buf), "%s", S.scope == 0 ? "-" : "+/-");
                paint_tile(t, "VEL", buf, false);
                break;
            }
            case ID_LEN: {
                const Note* cur = cur_note();
                int li = 1;
                if (cur) for (int k = 0; k < 5; ++k) if (LENS[k] == cur->len) li = k;
                lv_obj_set_user_data(t.btn, UD(ID_LEN, li));   // the length a click moves on from
                paint_tile(t, "LEN", LEN_L[li], false);
                break;
            }
            case ID_QNT:
                paint_tile(t, "QNT", "#", false);
                break;
            case ID_CLIP:
                paint_tile(t, "BAR", s_clipValid ? (s_clipBar == S.bar ? "COPIED" : "PASTE") : "COPY", s_clipValid);
                break;
            case ID_REPRATE: {
                const int idx = ud_of(t.btn) % 100;
                const char* nm = REP_L[idx];
                const size_t n = std::strlen(nm);
                const bool trip = nm[n - 1] == 'T';
                std::snprintf(buf, sizeof(buf), "%.*s", (int)(trip ? n - 1 : n), nm);
                paint_tile(t, idx == 0 ? "REP" : (trip ? "TRIP" : ""), buf, idx == S.rep);
                break;
            }
            case ID_REPCLOSE:
                paint_tile(t, LV_SYMBOL_OK, nullptr, true);
                break;
            default:
                break;
        }
    }
}

// ── drawing ────────────────────────────────────────────────────────────────
// The helpers take design pixels from the object's corner and draw display
// pixels (cp_scale.h): the same picture at any UI scale.

float ds(float v) { return v * cp_ui_scale(); }

/* The screen is drawn a stripe at a time and each calls the editor's whole
 * drawing: what is outside the stripe must not become a draw task. */
bool in_stripe(const lv_layer_t* layer, const lv_area_t& a)
{
    const lv_area_t& c = layer->_clip_area;
    return a.x1 <= c.x2 && a.x2 >= c.x1 && a.y1 <= c.y2 && a.y2 >= c.y1;
}

void fill(lv_layer_t* layer, const lv_area_t* o, float x, float y, float w, float h, lv_color_t c, lv_opa_t opa,
          int32_t radius)
{
    lv_area_t a = {(int32_t)(o->x1 + ds(x)), (int32_t)(o->y1 + ds(y)), (int32_t)(o->x1 + ds(x + w)) - 1,
                   (int32_t)(o->y1 + ds(y + h)) - 1};
    if (a.x2 < a.x1) a.x2 = a.x1;
    if (!in_stripe(layer, a)) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = c;
    d.bg_opa = opa;
    d.radius = cp_s(radius);
    lv_draw_rect(layer, &d, &a);
}

void frame(lv_layer_t* layer, const lv_area_t* o, float x, float y, float w, float h, lv_color_t c, int32_t bw,
           int32_t radius)
{
    lv_area_t a = {(int32_t)(o->x1 + ds(x)), (int32_t)(o->y1 + ds(y)), (int32_t)(o->x1 + ds(x + w)) - 1,
                   (int32_t)(o->y1 + ds(y + h)) - 1};
    if (!in_stripe(layer, a)) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_color = c;
    d.border_width = cp_s(bw);
    d.border_opa = LV_OPA_COVER;
    d.radius = cp_s(radius);
    lv_draw_rect(layer, &d, &a);
}

void label(lv_layer_t* layer, const lv_area_t* o, int32_t x, int32_t y, int32_t w, const char* s,
           const lv_font_t* f, lv_color_t c, lv_text_align_t align)
{
    lv_area_t a = {o->x1 + cp_s(x), o->y1 + cp_s(y), o->x1 + cp_s(x + w) - 1,
                   o->y1 + cp_s(y) + lv_font_get_line_height(f)};
    lv_area_t wrapped = a;      // a long name goes on under it
    wrapped.y2 += 2 * lv_font_get_line_height(f);
    if (!in_stripe(layer, wrapped)) return;
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = f;
    d.color = c;
    d.text = s;
    d.text_local = 1;
    d.align = align;
    lv_draw_label(layer, &d, &a);
}

void line(lv_layer_t* layer, const lv_area_t* o, float x1, float y1, float x2, float y2, lv_color_t c, int32_t w)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = c;
    d.width = cp_s(w);
    d.round_start = 1;
    d.round_end = 1;
    d.p1.x = (lv_value_precise_t)(o->x1 + ds(x1));
    d.p1.y = (lv_value_precise_t)(o->y1 + ds(y1));
    d.p2.x = (lv_value_precise_t)(o->x1 + ds(x2));
    d.p2.y = (lv_value_precise_t)(o->y1 + ds(y2));
    lv_draw_line(layer, &d);
}

bool from_encoder(lv_event_t* e)
{
    lv_indev_t* in = lv_event_get_indev(e);
    return in && lv_indev_get_type(in) == LV_INDEV_TYPE_ENCODER;
}

/// The playhead in ticks into the scene; negative while stopped.
/// The song holds the transport on this screen -- CLIP EDIT on a song that
/// plays -- so PLAY, REC and DUB here are the song's.
bool song_holds()
{
    return in_track() && songs() && crosspad::transportTarget() == &crosspad::songTransport();
}

/// Where the song is in the block on show, in the scene's ticks: the song
/// plays the block, not the scene's own clock, and a DUB lands where the
/// song is. -1 while the song plays outside the block.
float song_tick()
{
    auto* se = songs();
    const int32_t at = se->seqEditBar();
    if (at < 0) return -1.0f;
    uint32_t bars = 0;
    {
        std::lock_guard<std::recursive_mutex> l(se->songMutex());
        for (const auto& c : se->song().tracks[crosspad::arrangeFocus().track].clips)
            if ((int32_t)c.bar == at) bars = c.bars;
    }
    const double rel = se->positionBars() - at;
    if (rel < 0.0 || (bars && rel >= bars)) return -1.0f;
    return (float)(std::fmod(rel, (double)loop_bars()) * TBAR);
}

float playhead()
{
    auto* sq = seq();
    if (!sq) return -1.0f;
    if (song_holds()) return songs()->playing() ? song_tick() : -1.0f;
    return running() ? sq->getProgress() * (float)loop_ticks() : -1.0f;
}

// ── the bar strip ──────────────────────────────────────────────────────────

constexpr int32_t PB_X = 24;
int32_t PB_W = 272;                   ///< the strip: s_W - 48

/// The scene's short name for the strip's left end: S1, S1>2 or T1.
void scene_tag(char* buf, size_t n)
{
    auto* sq = seq();
    if (!sq) { std::snprintf(buf, n, "-"); return; }
    if (in_track()) { std::snprintf(buf, n, "T%u", (unsigned)(crosspad::arrangeFocus().track + 1) & 0xFFu); return; }
    const uint8_t a = sq->getActiveScene(), p = sq->getPendingScene();
    if (a != p) std::snprintf(buf, n, "S%u>%u", (unsigned)(a + 1), (unsigned)(p + 1));
    else        std::snprintf(buf, n, "S%u", (unsigned)(a + 1));
}

void posbar_draw(lv_event_t* e)
{
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t o;
    lv_obj_get_coords(static_cast<lv_obj_t*>(lv_event_get_target(e)), &o);
    char buf[12];
    const int loop = loop_bars();
    scene_tag(buf, sizeof(buf));
    auto* sq = seq();
    const bool pendingScene = sq && sq->getActiveScene() != sq->getPendingScene();
    label(layer, &o, 1, 1, 22, buf, F8, pendingScene ? C_RED : C_INK, LV_TEXT_ALIGN_LEFT);
    std::snprintf(buf, sizeof(buf), "%d.4", loop);
    label(layer, &o, s_W - 22, 1, 21, buf, F8, C_INK, LV_TEXT_ALIGN_RIGHT);
    const float sw = (float)PB_W / loop;
    const float ph = playhead();
    const int pb = ph >= 0 ? (int)(ph / TBAR) : -1;
    for (int b = 0; b < loop; ++b) {
        const bool view = b == S.bar;
        fill(layer, &o, PB_X + b * sw + 0.5f, 3, sw - 1, 6, C_INK, view ? LV_OPA_COVER : (b == pb ? 128 : 56), 2);
        if (sw >= 12) {
            for (int k = 1; k < 4; ++k) fill(layer, &o, PB_X + (b + k / 4.0f) * sw, 5, 1, 2, view ? C_GREEN : C_INK, 153, 0);
        }
    }
    if (ph >= 0) fill(layer, &o, PB_X + ph / TBAR * sw - 1, 0, 2, 11, lv_color_white(), LV_OPA_COVER, 1);
}

void posbar_click(lv_event_t* e)
{
    const lv_point_t p = cp_touch_in(s_posbar);
    /* The ends are the scene's: its name and its length open the window
     * with everything the screen had before. */
    if (p.x < PB_X || p.x >= PB_X + PB_W) { scene_window_open(); return; }
    const float sw = (float)PB_W / loop_bars();
    const int b = (int)((p.x - PB_X) / sw);
    if (b < 0 || b >= loop_bars()) return;
    set_bar(b);
    S.follow = !running();
    request_rebuild();
}

// ── the ruler ──────────────────────────────────────────────────────────────

/* STEP's sixteen cells from x 95, 12 wide, spread over what is right of the
 * lane names (222 px on the design). */
float rack_k() { return (float)(s_W - 98) / 222.0f; }
float rack_sx(int i) { return 95 + ((i / 4) * 56.5f + (i % 4) * 13.5f) * rack_k(); }
float rack_cw() { return 12.0f * rack_k(); }
constexpr int32_t X0 = 44;
int32_t GW = 274;                     ///< GRID's bar: s_W - 46

/// The sixteenth under the playhead in the bar on show, or -1.
int cur16()
{
    const float ph = playhead();
    if (ph < 0 || (int)(ph / TBAR) != S.bar) return -1;
    return (int)(std::fmod(ph, (float)TBAR) / T16);
}

/* The view switch: three keys of 14 px, GRID (piano-roll bars), STEP (four
 * keys), PAD (one row of big steps). */
constexpr int32_t VK_W = 14;
float vk_x(int v) { return 1 + v * VK_W; }

void header_draw(lv_event_t* e)
{
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t o;
    lv_obj_get_coords(static_cast<lv_obj_t*>(lv_event_get_target(e)), &o);
    char buf[40];
    const bool rack = S.view == VIEW_STEP;
    fill(layer, &o, 0, 0, 43, 16, C_GRID, LV_OPA_COVER, 0);
    for (int v = 0; v < VIEW_COUNT; ++v)
        fill(layer, &o, vk_x(v), 1, VK_W - 1, 14, S.view == v ? C_LIME : C_KEY, LV_OPA_COVER, 3);
    auto ink = [](int v) { return S.view == v ? C_BG : C_DIM; };
    const float g = vk_x(VIEW_GRID), st = vk_x(VIEW_STEP), pd = vk_x(VIEW_PAD);
    fill(layer, &o, g + 2, 4, 4, 2, ink(VIEW_GRID), LV_OPA_COVER, 0);
    fill(layer, &o, g + 5, 7, 6, 2, ink(VIEW_GRID), LV_OPA_COVER, 0);
    fill(layer, &o, g + 3, 10, 3, 2, ink(VIEW_GRID), LV_OPA_COVER, 0);
    for (int k = 0; k < 4; ++k) fill(layer, &o, st + 2 + k * 2.5f, 5, 1.5f, 6, ink(VIEW_STEP), k % 2 ? 115 : LV_OPA_COVER, 0);
    for (int k = 0; k < 2; ++k) fill(layer, &o, pd + 2 + k * 5, 4, 4, 8, ink(VIEW_PAD), k ? 115 : LV_OPA_COVER, 1);

    const int c16 = cur16();
    if (S.view == VIEW_PAD) {
        /* The pad on show, as big as the ruler takes it. */
        std::snprintf(buf, sizeof(buf), "PAD %d  %s", S.lane + 1, s_laneName[S.lane]);
        label(layer, &o, 47, 3, 200, buf, F10, audible(S.lane) ? C_TEXT : C_DIM, LV_TEXT_ALIGN_LEFT);
        const int cell = (int)((S.selT - S.bar * TBAR) / u_ticks());
        std::snprintf(buf, sizeof(buf), "%d / %d", cell + 1, RES_STEPS[S.res]);
        label(layer, &o, s_W - 58, 4, 54, buf, F8, C_DIM, LV_TEXT_ALIGN_RIGHT);
    } else if (!rack) {
        for (int b = 0; b < 4; ++b) {
            std::snprintf(buf, sizeof(buf), "%d.%d", S.bar + 1, b + 1);
            fill(layer, &o, X0 + b * GW / 4.0f, 0, 1, 16, C_LINE2, LV_OPA_COVER, 0);
            label(layer, &o, X0 + b * GW / 4 + 3, 4, 40, buf, F8, b == 0 ? C_TEXT : C_DIM, LV_TEXT_ALIGN_LEFT);
        }
        const Note* cur = cur_note();
        const int sel16 = (int)std::lround((double)(S.selT - S.bar * TBAR) / T16);
        const int nud = cur ? cur->t - S.selT : 0;
        if (nud) std::snprintf(buf, sizeof(buf), "%d.%d.%d %s%d", S.bar + 1, sel16 / 4 + 1, sel16 % 4 + 1, nud > 0 ? "+" : "", nud);
        else     std::snprintf(buf, sizeof(buf), "%d.%d.%d", S.bar + 1, sel16 / 4 + 1, sel16 % 4 + 1);
        label(layer, &o, s_W - 58, 4, 54, buf, F8, nud ? C_AMBER : C_DIM, LV_TEXT_ALIGN_RIGHT);
    } else {
        fill(layer, &o, 45, 1, 46, 14, C_KEY, LV_OPA_COVER, 3);
        /* The page as two numbers: the body font draws "PADS 1-8" wider than
         * the prototype's, and it wrapped into the ruler. */
        label(layer, &o, 45, 2, 46, S.rackPage ? "9-16" : "1-8", F10, C_TEXT, LV_TEXT_ALIGN_CENTER);
        for (int g = 0; g < 4; ++g) {
            std::snprintf(buf, sizeof(buf), "%d.%d", S.bar + 1, g + 1);
            const lv_color_t c = (c16 >= 0 && c16 / 4 == g) ? C_GREEN : (g == 0 ? C_TEXT : C_DIM);
            label(layer, &o, (int32_t)rack_sx(g * 4), 4, 40, buf, F8, c, LV_TEXT_ALIGN_LEFT);
        }
    }
}

void set_view(int v)
{
    reselect([v] { S.view = v; });
    if (v == VIEW_STEP) S.rackPage = S.lane >= 8;
    request_rebuild();
}

/// The encoder is on the switch: a click is the next view. A finger picks one.
void switch_click(lv_event_t* e)
{
    if (from_encoder(e)) set_view((S.view + 1) % VIEW_COUNT);
    else set_view(std::clamp<int>((cp_touch_in(s_header).x - 1) / VK_W, 0, VIEW_COUNT - 1));
}

void header_click(lv_event_t*)
{
    const lv_point_t p = cp_touch_in(s_header);
    if (S.view == VIEW_STEP && p.x < 92) { S.rackPage = !S.rackPage; request_rebuild(); }
}

// ── the editor ─────────────────────────────────────────────────────────────

float RH  = 9.0f;    ///< GRID: 16 rows in the editor's 144 px (ed_h())
float RH2 = 18.0f;   ///< STEP: 8 rows in it
float row_y(int l) { return (NL - 1 - l) * RH; }   // pad 1 at the bottom, as under the hand

bool editor_editing()
{
    lv_group_t* g = main_group();
    return g && s_editor && lv_group_get_focused(g) == s_editor && lv_group_get_editing(g);
}

void draw_grid(lv_layer_t* layer, const lv_area_t* o)
{
    const int spb = RES_STEPS[S.res], u = u_ticks();
    const float cw = (float)GW / spb;
    const int32_t base = S.bar * TBAR;
    const Note* cur = cur_note();

    for (int b = 0; b < 4; ++b) fill(layer, o, X0 + b * GW / 4.0f, 0, GW / 4.0f, NL * RH, b % 2 ? C_GRID : C_KEY, LV_OPA_COVER, 0);
    for (int i = 1; i < spb; ++i) fill(layer, o, X0 + i * cw - 1, 0, 1, NL * RH, C_CELL, LV_OPA_COVER, 0);
    for (int l = 0; l < NL; ++l) fill(layer, o, X0, row_y(l) + RH - 1, GW, 1, l % 4 == 0 ? C_LINE2 : C_CELL, LV_OPA_COVER, 0);
    for (int b = 0; b <= 4; ++b)
        fill(layer, o, X0 + b * GW / 4.0f - (b == 4), 0, 1, NL * RH, (b == 0 || b == 4) ? C_DIM : C_LINE3, LV_OPA_COVER, 0);

    for (int l = 0; l < NL; ++l) {
        const bool sel = l == S.lane, on = audible(l);
        const bool rowScope = S.edit && (S.scope == 2 || (S.scope == 1 && sel));
        fill(layer, o, 2, row_y(l) + 1, 40, RH - 2, sel ? C_LIME : C_KEY, on ? LV_OPA_COVER : 90, 1);
        if (rowScope && !sel) frame(layer, o, 2, row_y(l) + 1, 40, RH - 2, C_LIME, 1, 1);
        label(layer, o, 5, (int32_t)(row_y(l) + 1), 37, s_laneName[l], F8, sel ? C_BG : (on ? C_TEXT : C_DIM),
              LV_TEXT_ALIGN_LEFT);
    }

    for (uint16_t i = 0; i < s_noteCount; ++i) {
        const Note& n = s_notes[i];
        if (!in_bar(n.t, S.bar)) continue;
        const float x = X0 + (float)(n.t - base) / u * cw;
        float w = (float)n.len / u * cw;
        if (x + w > X0 + GW) w = X0 + GW - x;
        w -= 2;
        if (w < 3) w = 3;
        const bool isCur = &n == cur;
        const lv_opa_t a = (lv_opa_t)((0.3f + 0.7f * n.vel / 127.0f) * (audible(n.pad) ? 255 : 77));
        fill(layer, o, x + 0.5f, row_y(n.pad) + 1, w, RH - 2, isCur ? C_LIME : C_NOTE, isCur ? (lv_opa_t)LV_OPA_COVER : a, 1);
        if (isCur) frame(layer, o, x + 0.5f, row_y(n.pad) + 1, w, RH - 2, C_TEXT, 1, 1);
        else if (S.edit && in_scope(n)) frame(layer, o, x + 0.5f, row_y(n.pad) + 1, w, RH - 2, C_LIME, 1, 1);
    }
    /* The grid slot of a nudged selection, and the encoder's cursor. */
    if ((cur && cur->t != S.selT) || (!cur && editor_editing()))
        frame(layer, o, X0 + (float)(S.selT - base) / u * cw + 0.5f, row_y(S.lane) + 1, cw - 2, RH - 2,
              editor_editing() ? C_TEXT : C_DIM, 1, 1);
    if (s_headX >= 0) fill(layer, o, (float)s_headX, 0, 1, NL * RH, C_GREEN, LV_OPA_COVER, 0);
}

void knob(lv_layer_t* layer, const lv_area_t* o, float cx, float cy, float frac, lv_color_t needle)
{
    fill(layer, o, cx - 5.5f, cy - 5.5f, 11, 11, C_KEY, LV_OPA_COVER, LV_RADIUS_CIRCLE);
    frame(layer, o, cx - 5.5f, cy - 5.5f, 11, 11, C_LINE2, 1, LV_RADIUS_CIRCLE);
    const float a = (-135 + frac * 270) * 3.14159f / 180;
    line(layer, o, cx, cy, cx + std::sin(a) * 4.5f, cy - std::cos(a) * 4.5f, needle, 2);
}

void draw_rack(lv_layer_t* layer, const lv_area_t* o)
{
    const int32_t base = S.bar * TBAR;
    const int c16 = cur16();
    const Note* cur = cur_note();
    const crosspad::KitInfo* k = kit();
    for (int r = 0; r < 8; ++r) {
        const int l = S.rackPage * 8 + r;
        const float y = r * RH2;
        const bool sel = l == S.lane, on = audible(l);
        float vol = 1.0f, pan = 0.5f;
        if (k) {
            vol = std::min(1.0f, (float)k->pads[l].volume / (float)vol_max(k));
            const int p = k->pads[l].pan;
            pan = p < 0 ? 0.5f - 0.5f * (float)p / (float)pan_min(k) : 0.5f + 0.5f * (float)p / (float)pan_max(k);
        }
        fill(layer, o, 4, y + 7.5f, 7, 7, on ? C_GREEN : C_DIM2, LV_OPA_COVER, LV_RADIUS_CIRCLE);
        knob(layer, o, 21, y + 11, vol, C_TEXT);
        knob(layer, o, 35, y + 11, pan, C_AMBER);
        fill(layer, o, 43, y + 1, 44, RH2 - 3, sel ? C_LINE : C_KEY, LV_OPA_COVER, 3);
        if (sel) frame(layer, o, 43, y + 1, 44, RH2 - 3, C_LIME, 1, 3);
        label(layer, o, 43, (int32_t)(y + 6), 44, s_laneName[l], F8, on ? C_TEXT : C_DIM, LV_TEXT_ALIGN_CENTER);
        fill(layer, o, 89, y + 1, 3, RH2 - 3, sel ? C_LIME : C_LINE, LV_OPA_COVER, 1);
        for (int i = 0; i < 16; ++i) {
            const int32_t gt = base + i * T16;
            const int idx = lane_find(l, gt, true);
            const Note* n = idx >= 0 ? &s_notes[idx] : nullptr;
            const float x = rack_sx(i);
            const lv_color_t bg = n ? (on ? C_LIME : C_LINE3) : ((i / 4) % 2 ? C_TINT : C_LINE);
            const lv_opa_t opa = n && on ? (lv_opa_t)(115 + 140 * n->vel / 127) : (lv_opa_t)LV_OPA_COVER;
            fill(layer, o, x, y + 1, rack_cw(), RH2 - 3, bg, opa, 2);
            fill(layer, o, x, y + RH2 - 4, rack_cw(), 2, lv_color_black(), 64, 0);
            fill(layer, o, x + 3.5f, y + 4, 5, 2, n ? C_INK : lv_color_white(), n ? 115 : 26, 1);
            if (n) {
                const int nud = n->t - gt;
                if (nud) {
                    float dx = nud / 3.0f;
                    dx = std::max(-4.0f, std::min(4.0f, dx));
                    fill(layer, o, x + rack_cw() / 2 - 1.5f + dx, y + RH2 - 9, 3, 3, C_AMBER, LV_OPA_COVER, LV_RADIUS_CIRCLE);
                }
                if (n == cur) frame(layer, o, x - 1, y, rack_cw() + 2, RH2 - 1, C_TEXT, 1, 2);
                else if (S.edit && in_scope(*n)) frame(layer, o, x - 1, y, rack_cw() + 2, RH2 - 1, C_LIME, 1, 2);
            } else if (editor_editing() && l == S.lane && S.selT == gt) {
                frame(layer, o, x - 1, y, rack_cw() + 2, RH2 - 1, C_TEXT, 1, 2);
            }
            if (i == c16) frame(layer, o, x - 1, y, rack_cw() + 2, RH2 - 1, C_GREEN, 1, 2);
        }
    }
}

/* ── PAD: one pad's steps for the encoder, the whole sequence under them ──
 *
 * The bar on show at the grid's resolution, in two rows of half a bar, big
 * enough to read across the room; a turn moves the cursor a step and on into
 * the next bar, a click puts a note in or takes it out (EDIT: selects it).
 * Which pad: a pad hit, or a tap in the overview. Under it, what the note
 * under the cursor is, and every pad over the whole loop in small. */
constexpr float PV_X   = 4;
constexpr float PV_Y   = 2;
constexpr float PV_GAP = 4;
float PV_W  = 312;                                  ///< s_W - 8
float PV_RH = 34;                                   ///< a row of steps, in the editor's 144 px
float pv_info_y() { return PV_Y + 2 * PV_RH + PV_GAP + 3; }
float ov_y() { return pv_info_y() + 16; }           ///< the overview
float ov_h() { return ed_h() - ov_y() - 2; }

int   pv_cells() { return RES_STEPS[S.res]; }
int   pv_per_row() { return pv_cells() / 2; }
float pv_cw() { return PV_W / pv_per_row(); }
float pv_cell_x(int i) { return PV_X + (i % pv_per_row()) * pv_cw(); }
float pv_cell_y(int i) { return PV_Y + (i / pv_per_row()) * (PV_RH + PV_GAP); }

/// The step the playhead is in, in the bar on show, or -1.
int pv_cur()
{
    const float ph = playhead();
    if (ph < 0 || (int)(ph / TBAR) != S.bar) return -1;
    return (int)(std::fmod(ph, (float)TBAR) / u_ticks());
}

/// The overview's playhead, editor-local x; -1 when stopped.
int32_t ov_head_x()
{
    const float ph = playhead();
    if (ph < 0) return -1;
    return (int32_t)(PV_X + ph / (float)loop_ticks() * PV_W);
}

void draw_overview(lv_layer_t* layer, const lv_area_t* o)
{
    const int loop = loop_bars();
    const float bw = PV_W / loop, rh = ov_h() / NL;
    const float lt = (float)loop_ticks();
    fill(layer, o, PV_X, ov_y(), PV_W, ov_h(), C_GRID, LV_OPA_COVER, 2);
    fill(layer, o, PV_X, ov_y() + (NL - 1 - S.lane) * rh, PV_W, rh, C_LINE, LV_OPA_COVER, 0);
    for (int b = 1; b < loop; ++b) fill(layer, o, PV_X + b * bw, ov_y(), 1, ov_h(), C_LINE2, LV_OPA_COVER, 0);
    for (uint16_t i = 0; i < s_noteCount; ++i) {
        const Note& n = s_notes[i];
        const float w = std::max(2.0f, n.len / lt * PV_W);
        const bool sel = n.pad == S.lane;
        fill(layer, o, PV_X + n.t / lt * PV_W, ov_y() + (NL - 1 - n.pad) * rh, w, std::max(1.0f, rh - 1),
             sel ? C_LIME : C_NOTE, audible(n.pad) ? LV_OPA_COVER : 77, 0);
    }
    frame(layer, o, PV_X + S.bar * bw, ov_y(), bw, ov_h(), C_TEXT, 1, 2);
    const int32_t hx = ov_head_x();
    if (hx >= 0) fill(layer, o, (float)hx, ov_y(), 1, ov_h(), C_GREEN, LV_OPA_COVER, 0);
}

void draw_pad(lv_layer_t* layer, const lv_area_t* o)
{
    char buf[48];
    const int cells = pv_cells(), u = u_ticks();
    const int32_t base = S.bar * TBAR;
    const float cw = pv_cw();
    const bool on = audible(S.lane);
    const Note* cur = cur_note();
    const int pc = pv_cur();
    for (int i = 0; i < cells; ++i) {
        const int32_t gt = base + i * u;
        const float x = pv_cell_x(i), y = pv_cell_y(i);
        const int beat = (i * u) / PPQ;
        const int idx = lane_find(S.lane, gt, false);
        const Note* n = idx >= 0 ? &s_notes[idx] : nullptr;
        const lv_color_t bg = n ? (on ? C_LIME : C_LINE3) : (beat % 2 ? C_TINT : C_LINE);
        const lv_opa_t opa = n && on ? (lv_opa_t)(115 + 140 * n->vel / 127) : (lv_opa_t)LV_OPA_COVER;
        fill(layer, o, x + 1, y, cw - 3, PV_RH, bg, opa, 4);
        if (n) {
            /* The velocity as a bar along the bottom, the nudge as a dot. */
            fill(layer, o, x + 3, y + PV_RH - 5, (cw - 7) * n->vel / 127.0f, 3, C_INK, 150, 1);
            const int nud = n->t - gt;
            if (nud) {
                const float dx = std::max(-(cw / 2 - 4), std::min(cw / 2 - 4, nud / 2.0f));
                fill(layer, o, x + cw / 2 - 2 + dx, y + 4, 4, 4, C_AMBER, LV_OPA_COVER, LV_RADIUS_CIRCLE);
            }
        }
        if ((i * u) % PPQ == 0) {
            std::snprintf(buf, sizeof(buf), "%d", beat + 1);
            label(layer, o, (int32_t)x + 4, (int32_t)y + 3, 12, buf, F8, n && on ? C_INK : C_DIM, LV_TEXT_ALIGN_LEFT);
        }
        if (i == pc) frame(layer, o, x + 1, y, cw - 3, PV_RH, C_GREEN, 2, 4);
        if ((n && n == cur) || (editor_editing() && S.selT == gt))
            frame(layer, o, x, y - 1, cw - 1, PV_RH + 2, C_TEXT, 1, 4);
    }

    if (cur) {
        int li = -1;
        for (int k = 0; k < 5; ++k) if (LENS[k] == cur->len) li = k;
        char len[12];
        if (li >= 0) std::snprintf(len, sizeof(len), "%s", LEN_L[li]);
        else         std::snprintf(len, sizeof(len), "%d", (int)cur->len);
        const int nud = cur->t - snap_cell(cur->t);
        std::snprintf(buf, sizeof(buf), "VEL %u    LEN %s    NUDGE %s%d", (unsigned)cur->vel, len, nud > 0 ? "+" : "", nud);
    } else {
        std::snprintf(buf, sizeof(buf), "%s", S.edit ? "no note here" : "click: note in / out");
    }
    label(layer, o, (int32_t)PV_X + 2, (int32_t)pv_info_y(), 300, buf, F10, cur ? C_TEXT : C_DIM, LV_TEXT_ALIGN_LEFT);
    draw_overview(layer, o);
}

/// A tap in PAD: a step of the pad, or a bar and a pad in the overview.
void pad_click(lv_point_t p)
{
    if (p.y >= ov_y()) {
        const int loop = loop_bars();
        const int b = (int)((p.x - PV_X) / (PV_W / loop));
        const int l = NL - 1 - (int)((p.y - ov_y()) / (ov_h() / NL));
        if (b >= 0 && b < loop) { set_bar(b); S.follow = !running(); }
        if (l >= 0 && l < NL) S.lane = l;
        return;
    }
    for (int i = 0; i < pv_cells(); ++i) {
        const float x = pv_cell_x(i), y = pv_cell_y(i);
        if (p.x >= x && p.x < x + pv_cw() && p.y >= y && p.y < y + PV_RH) {
            tap_cell(S.lane, S.bar * TBAR + i * u_ticks(), false, !S.edit);
            return;
        }
    }
}

void editor_draw(lv_event_t* e)
{
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t o;
    lv_obj_get_coords(static_cast<lv_obj_t*>(lv_event_get_target(e)), &o);
    if (S.view == VIEW_STEP)     draw_rack(layer, &o);
    else if (S.view == VIEW_PAD) draw_pad(layer, &o);
    else                         draw_grid(layer, &o);
    if (lv_tick_get() < S.flashUntil) fill(layer, &o, X0, 0, GW, ed_h(), C_GREEN, 20, 0);
    /* The encoder is on the editor: a ring, lime while it moves the cursor. */
    if (lv_obj_has_state(s_editor, LV_STATE_FOCUS_KEY))
        frame(layer, &o, 0, 0, s_W, ed_h(), editor_editing() ? C_LIME : lv_color_white(), 2, 0);
}

/// The encoder turned on the editor: the cursor a cell on, into the next pad
/// past the bar's end.
void editor_key(lv_event_t* e)
{
    const uint32_t key = lv_event_get_key(e);
    const int d = key == LV_KEY_RIGHT || key == LV_KEY_UP ? 1 : (key == LV_KEY_LEFT || key == LV_KEY_DOWN ? -1 : 0);
    if (!d) return;
    const bool rack = S.view == VIEW_STEP;
    const int u = cell_ticks();
    const int cells = TBAR / u;
    int c = (int)((S.selT - S.bar * TBAR) / u) + d;
    if (S.view == VIEW_PAD) {
        /* One pad: past the bar's end into the next bar, round the loop. */
        int bar = S.bar;
        if (c >= cells) { c = 0; bar = (bar + 1) % loop_bars(); }
        if (c < 0)      { c = cells - 1; bar = (bar + loop_bars() - 1) % loop_bars(); }
        if (bar != S.bar) S.follow = !running();
        S.bar = bar;
        S.selT = bar * TBAR + c * u;
        request_rebuild();
        return;
    }
    int lane = S.lane;
    if (c >= cells) { c = 0; lane = (lane + 1) % NL; }
    if (c < 0)      { c = cells - 1; lane = (lane + NL - 1) % NL; }
    S.lane = lane;
    S.selT = S.bar * TBAR + c * u;
    if (rack) S.rackPage = S.lane >= 8;
    request_rebuild();
}

void editor_click(lv_event_t* e)
{
    if (from_encoder(e)) {
        /* In edit mode (LVGL put it there on the first click): the cell under
         * the cursor, as a finger would tap it. */
        if (S.view == VIEW_STEP)     tap_cell(S.lane, S.selT, true, !S.edit);
        else if (S.view == VIEW_PAD) tap_cell(S.lane, S.selT, false, !S.edit);
        else                         tap_cell(S.lane, S.selT, false, false);
        request_rebuild();
        return;
    }
    const lv_point_t p = cp_touch_in(s_editor);
    if (S.view == VIEW_PAD) {
        pad_click(p);
    } else if (S.view == VIEW_GRID) {
        const int l = NL - 1 - (int)(p.y / RH);
        if (l < 0 || l >= NL) return;
        if (p.x < 43) { S.lane = l; request_rebuild(); return; }
        const int spb = RES_STEPS[S.res];
        const int i = (int)((p.x - X0) / ((float)GW / spb));
        if (i < 0 || i >= spb) return;
        tap_cell(l, S.bar * TBAR + i * u_ticks(), false, false);
    } else {
        const int r = (int)(p.y / RH2);
        if (r < 0 || r > 7) return;
        const int l = S.rackPage * 8 + r;
        auto* sq = seq();
        if (p.x < 14) { if (sq) sq->setPadMuted((uint8_t)l, !sq->isPadMuted((uint8_t)l)); }
        else if (p.x < 28) cycle_vol(l);
        else if (p.x < 42) cycle_pan(l);
        else if (p.x < 93) S.lane = l;
        else {
            for (int i = 0; i < 16; ++i) {
                const float x = rack_sx(i);
                if (p.x >= x - 0.75f && p.x < x + rack_cw() + 0.75f) {
                    tap_cell(l, S.bar * TBAR + i * T16, true, !S.edit);
                    break;
                }
            }
        }
    }
    request_rebuild();
}

/// The editor's class: a plain object the encoder edits -- its first click
/// enters edit mode, turns move the cursor, a click places, a hold leaves.
lv_obj_t* editable_box(lv_obj_t* parent)
{
    /* A plain object the encoder edits: lv_obj's own class under it, so the
     * object is an lv_obj to LVGL's type checks (with LV_USE_ASSERT_OBJ, as
     * the PC simulator builds, a copy of lv_obj_class with no base failed
     * them on the first layout). No constructor, destructor or event handler
     * of its own: the base class's run. */
    static lv_obj_class_t cls;
    if (cls.instance_size == 0) {
        cls = lv_obj_class;
        cls.base_class = &lv_obj_class;
        cls.constructor_cb = nullptr;
        cls.destructor_cb = nullptr;
        cls.event_cb = nullptr;
        cls.editable = LV_OBJ_CLASS_EDITABLE_TRUE;
        cls.name = "seq_editor";
    }
    lv_obj_t* obj = lv_obj_class_create_obj(&cls, parent);
    lv_obj_class_init_obj(obj);
    return obj;
}

// ── the Tempo and Swing windows ────────────────────────────────────────────

lv_obj_t* pop_btn(lv_obj_t* panel, int32_t x, int32_t y, int32_t w, int32_t h, const char* s, bool sel,
                  lv_color_t selColor, bool dim, void* ud)
{
    lv_obj_t* b = button(panel, x, y, w, h, sel ? selColor : C_KEY, LV_OPA_COVER, 6, ud, s_popGroup);
    lv_obj_center(text(b, s, F10, sel ? C_BG : (dim ? C_DIM2 : C_TEXT)));
    return b;
}

void pop_row_label(lv_obj_t* panel, int32_t y, int32_t h, const char* s)
{
    lv_obj_t* t = text(panel, s, F10, C_DIM);
    lv_obj_set_pos(t, CP_S(10), CP_S(y + (h - 12) / 2));
}

/// The value the encoder turns in a window: clicked, a turn is a step.
void value_key(lv_event_t* e)
{
    const uint32_t key = lv_event_get_key(e);
    const int d = key == LV_KEY_RIGHT || key == LV_KEY_UP ? 1 : (key == LV_KEY_LEFT || key == LV_KEY_DOWN ? -1 : 0);
    if (!d) return;
    const int id = ud_of(static_cast<lv_obj_t*>(lv_event_get_current_target(e))) / 100;
    auto* sq = seq();
    if (!sq) return;
    if (id == ID_BPM_VAL) {
        if (tempo_from_host()) return;
        crosspad::transportSetTempo(std::max(crosspad::SequencerLimits::MIN_BPM,
                                    std::min(crosspad::SequencerLimits::MAX_BPM, std::round(sq->getBpm()) + d)));
    } else if (id == ID_SW_VAL) {
        const int s = std::max(50, std::min(75, swing_sampler(sq->getSwing()) + d));
        sq->setSwing((uint8_t)std::min(100, (s - 50) * 4));
    }
    request_rebuild();
}

/// Big value with - and + either side, in a white ring like the device's own
/// windows; the ring is what the encoder turns.
void pop_value_row(lv_obj_t* panel, const char* key, const char* val, int idM, int idP, int idVal)
{
    pop_row_label(panel, 36, 28, key);
    lv_obj_t* m = button(panel, 84, 36, 28, 28, C_KEY, LV_OPA_COVER, 6, UD(idM, 0), s_popGroup);
    lv_obj_center(text(m, LV_SYMBOL_MINUS, F14, C_TEXT));
    lv_obj_t* v = editable_box(panel);
    lv_obj_remove_style_all(v);
    lv_obj_set_pos(v, CP_S(114), CP_S(36));
    lv_obj_set_size(v, CP_S(66), CP_S(28));
    lv_obj_set_style_bg_color(v, C_BG, 0);
    lv_obj_set_style_bg_opa(v, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(v, CP_S(6), 0);
    lv_obj_set_style_border_color(v, crosspad_gui::kNavPicked, 0);
    lv_obj_set_style_border_width(v, CP_S(2), 0);
    crosspad_gui::nav_focus_ring(v, lv_color_white());
    lv_obj_set_style_outline_color(v, C_LIME, static_cast<uint32_t>(LV_STATE_FOCUS_KEY) | LV_STATE_EDITED);
    lv_obj_remove_flag(v, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_user_data(v, UD(idVal, 0));
    lv_obj_add_event_cb(v, value_key, LV_EVENT_KEY, nullptr);
    if (s_popGroup) lv_group_add_obj(s_popGroup, v);
    lv_obj_center(text(v, val, F18, C_TEXT));
    lv_obj_t* p = button(panel, 182, 36, 28, 28, C_KEY, LV_OPA_COVER, 6, UD(idP, 0), s_popGroup);
    lv_obj_center(text(p, LV_SYMBOL_PLUS, F14, C_TEXT));
}

lv_obj_t* pop_panel(int32_t y, int32_t h, const char* title, const char* sub)
{
    lv_obj_t* ov = button(s_pop, 0, 0, s_W, s_H, lv_color_hex(0x0A0B0D), 184, 0, UD(ID_POP_CLOSE, 0), nullptr);
    (void)ov;
    lv_obj_t* p = box(s_pop, (s_W - 304) / 2, y + (s_H - SCREEN_H) / 2, 304, h, C_GRID, LV_OPA_COVER, 8);
    lv_obj_set_style_border_color(p, C_LINE, 0);
    lv_obj_set_style_border_width(p, CP_S(1), 0);
    lv_obj_set_style_shadow_width(p, CP_S(24), 0);
    lv_obj_set_style_shadow_color(p, lv_color_black(), 0);
    lv_obj_set_style_shadow_opa(p, 128, 0);
    lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);   // a tap inside the panel does not close it
    lv_obj_t* t = text(p, title, F14, C_TEXT);
    lv_obj_set_pos(t, CP_S(10), CP_S(8));
    if (sub) {
        lv_obj_t* s = text(p, sub, F10, C_AMBER);
        lv_obj_set_pos(s, CP_S(66), CP_S(11));
    }
    lv_obj_t* done = button(p, 250, 6, 46, 22, C_LIME, LV_OPA_COVER, 6, UD(ID_POP_CLOSE, 0), s_popGroup);
    lv_obj_center(text(done, LV_SYMBOL_OK " Done", F10, C_BG));
    return p;
}

void groove_draw(lv_event_t* e)
{
    auto* sq = seq();
    if (!sq) return;
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t o;
    lv_obj_get_coords(static_cast<lv_obj_t*>(lv_event_get_target(e)), &o);
    static const int kCount[3] = {4, 8, 16};
    const int n = kCount[swing_res_index(sq->getSwingPerBeat())];
    const int sw = swing_sampler(sq->getSwing());
    const float cw = 210.0f / n;
    for (int i = 0; i < n; ++i) {
        const bool beat = i % (n / 2) == 0;
        fill(layer, &o, i * cw, beat ? 0 : 14, 1, beat ? 24 : 10, C_DIM2, LV_OPA_COVER, 0);
        const float shift = (i % 2) ? (sw - 50) / 50.0f * cw : 0;
        fill(layer, &o, i * cw + shift + cw / 2 - 3, 8, 6, 8, (i % 2 && sw > 50) ? C_AMBER : C_NOTE, LV_OPA_COVER, 1);
    }
}

/// A window has the encoder while it is open; the screen gets it back.
void pop_group_open()
{
    if (!s_popGroup) s_popGroup = crosspad_gui::nav_group_open();
}

void pop_group_close() { crosspad_gui::nav_group_close(s_popGroup); }

void build_popup()
{
    auto* sq = seq();
    /* The key the encoder is on, found again after the rebuild. */
    const int focused = s_popGroup ? ud_of(lv_group_get_focused(s_popGroup)) : 0;
    const bool editing = s_popGroup && lv_group_get_editing(s_popGroup);
    lv_obj_clean(s_pop);
    s_builtPopup = S.popup;
    if (S.popup == POP_NONE || !sq) {
        lv_obj_add_flag(s_pop, LV_OBJ_FLAG_HIDDEN);
        pop_group_close();
        return;
    }
    lv_obj_remove_flag(s_pop, LV_OBJ_FLAG_HIDDEN);
    pop_group_open();
    if (s_popGroup) lv_group_remove_all_objs(s_popGroup);
    char buf[48];

    if (S.popup == POP_TEMPO) {
        lv_obj_t* p = pop_panel(2, 196, "Tempo", tempo_from_host() ? "HOST CLOCK" : nullptr);
        std::snprintf(buf, sizeof(buf), "%.1f", (double)sq->getBpm());
        pop_value_row(p, "BPM", buf, ID_BPM_M, ID_BPM_P, ID_BPM_VAL);
        lv_obj_t* tap = pop_btn(p, 218, 36, 76, 28, "TAP", S.ntaps > 0, C_AMBER, false, UD(ID_TAP, 0));
        lv_obj_set_style_text_font(lv_obj_get_child(tap, 0), F14, 0);

        static const char* const rows[5] = {"LOOP", "METRONOME", "COUNT-IN", "REC QUANT", "STRENGTH"};
        const int32_t x = 84;
        for (int r = 0; r < 5; ++r) {
            const int32_t y = 68 + r * 25;
            pop_row_label(p, y, 22, rows[r]);
            if (r == 0) {
                const int bars = loop_bars();
                for (int i = 0; i < 4; ++i) {
                    std::snprintf(buf, sizeof(buf), "%u", (unsigned)LOOPS[i]);
                    pop_btn(p, x + i * 52, y, 49, 22, buf, LOOPS[i] == bars, C_LIME, in_track(), UD(ID_LOOP, i));
                }
            } else if (r == 1) {
                static const char* const snd[3] = {"CLICK", "WOOD", "HAT"};
                const float lvl = crosspad::transportClickLevel();
                const int vi = lvl < 0.62f ? 0 : (lvl < 0.87f ? 1 : 2);
                static const char* const vol[3] = {"VOL 50", "VOL 75", "VOL 100"};
                const bool on = crosspad::transportClick();
                pop_btn(p, x, y, 56, 22, on ? "ON" : "OFF", on, C_LIME, false, UD(ID_MET, 0));
                pop_btn(p, x + 59, y, 64, 22, snd[(int)crosspad::transportClickSound() % 3], false, C_LIME, false,
                        UD(ID_METSND, 0));
                pop_btn(p, x + 126, y, 66, 22, vol[vi], false, C_LIME, false, UD(ID_METVOL, vi));
            } else if (r == 2) {
                static const char* const ci[3] = {"OFF", "1 BAR", "2 BAR"};
                const int bars = crosspad::transportCountInBars();
                for (int i = 0; i < 3; ++i) pop_btn(p, x + i * 65, y, 62, 22, ci[i], i == bars, C_LIME, false, UD(ID_COUNTIN, i));
            } else if (r == 3) {
                for (int i = 0; i < kRecQ; ++i)
                    pop_btn(p, x + i * 30, y, 28, 22, RECQ_L[i], RECQ_V[i] == sq->getQuantization(), C_LIME, false,
                            UD(ID_RECQ, i));
            } else {
                static const char* const st[3] = {"50%", "75%", "100%"};
                static const uint8_t sv[3] = {50, 75, 100};
                const bool off = sq->getQuantization() == crosspad::Quantization::Off;
                for (int i = 0; i < 3; ++i)
                    pop_btn(p, x + i * 65, y, 62, 22, st[i], sv[i] == sq->getQuantizeStrength(), C_LIME, off, UD(ID_QSTR, i));
            }
        }
    } else {
        const int ri = swing_res_index(sq->getSwingPerBeat());
        const uint16_t pads = sq->getSwingPads();
        int onePad = -1;
        for (int i = 0; i < NL; ++i) if (pads == (1u << i)) onePad = i;
        std::snprintf(buf, sizeof(buf), "%s  -  %s", SW_RES_L[ri], onePad >= 0 ? s_laneName[onePad] : "all pads");
        lv_obj_t* p = pop_panel(4, 192, "Swing", buf);
        const int sw = swing_sampler(sq->getSwing());
        std::snprintf(buf, sizeof(buf), "%d%%", sw);
        pop_value_row(p, "AMOUNT", buf, ID_SW_M, ID_SW_P, ID_SW_VAL);
        pop_btn(p, 218, 36, 76, 28, "STRAIGHT", false, C_LIME, false, UD(ID_SW_RESET, 0));
        pop_row_label(p, 72, 24, "PRESETS");
        for (int i = 0; i < 7; ++i) {
            std::snprintf(buf, sizeof(buf), "%u", (unsigned)SW_SAMPLER[i]);
            pop_btn(p, 84 + i * 31, 72, 28, 24, buf, SW_ENGINE[i] == sq->getSwing(), C_AMBER, false, UD(ID_SW_PRESET, i));
        }
        pop_row_label(p, 101, 24, "SWING ON");
        for (int i = 0; i < 3; ++i) pop_btn(p, 84 + i * 65, 101, 62, 24, SW_RES_L[i], i == ri, C_LIME, false, UD(ID_SW_RES, i));
        pop_row_label(p, 130, 24, "APPLY TO");
        pop_btn(p, 84, 130, 94, 24, "ALL PADS", onePad < 0, C_LIME, false, UD(ID_SW_PAD, 0));
        pop_btn(p, 181, 130, 94, 24, "THIS PAD", onePad >= 0, C_LIME, false, UD(ID_SW_PAD, 1));
        pop_row_label(p, 159, 24, "GROOVE");
        lv_obj_t* g = box(p, 84, 159, 210, 24, C_BG, LV_OPA_COVER, 6);
        lv_obj_set_style_clip_corner(g, true, 0);
        lv_obj_add_event_cb(g, groove_draw, LV_EVENT_DRAW_MAIN, nullptr);
    }

    if (s_popGroup) {
        lv_obj_t* again = nullptr;
        for (uint32_t i = 0; i < lv_group_get_obj_count(s_popGroup) && !again; ++i) {
            lv_obj_t* o = lv_group_get_obj_by_index(s_popGroup, i);
            if (same_key(focused, ud_of(o))) again = o;
        }
        if (again) {
            lv_group_focus_obj(again);
            if (editing && lv_obj_is_editable(again)) lv_group_set_editing(s_popGroup, true);
        }
    }
}

// ── keys ───────────────────────────────────────────────────────────────────

void tap_tempo()
{
    const uint32_t now = lv_tick_get();
    int k = 0;
    for (int i = 0; i < S.ntaps; ++i) if (now - S.taps[i] < 2500) S.taps[k++] = S.taps[i];
    if (k == 6) { std::memmove(S.taps, S.taps + 1, 5 * sizeof(uint32_t)); k = 5; }
    S.taps[k++] = now;
    S.ntaps = k;
    if (k >= 2 && !tempo_from_host()) {
        const float avg = (float)(S.taps[k - 1] - S.taps[0]) / (float)(k - 1);
        const float bpm = std::round(600000.0f / avg) / 10.0f;
        crosspad::transportSetTempo(std::max(crosspad::SequencerLimits::MIN_BPM,
                                             std::min(crosspad::SequencerLimits::MAX_BPM, bpm)));
        crosspad::transportCommitTempo();
    }
}

void step_tempo(int d)
{
    auto* sq = seq();
    if (!sq || tempo_from_host()) return;
    crosspad::transportSetTempo(std::max(crosspad::SequencerLimits::MIN_BPM,
                                std::min(crosspad::SequencerLimits::MAX_BPM, std::round(sq->getBpm()) + d)));
    crosspad::transportCommitTempo();
}

void set_swing_sampler(int s)
{
    if (auto* sq = seq()) sq->setSwing((uint8_t)std::min(100, std::max(0, (s - 50) * 4)));
}

/// Copy the bar on show, or paste the copy over it.
void clip_bar()
{
    auto* sq = seq();
    if (!sq) return;
    if (!s_clipValid || s_clipBar == S.bar) {
        if (s_clipValid) { s_clipValid = false; return; }
        s_clipCount = 0;
        for (uint16_t i = 0; i < s_noteCount; ++i) {
            const Note& n = s_notes[i];
            if (in_bar(n.t, S.bar)) s_clip[s_clipCount++] = {n.t - S.bar * TBAR, n.len, n.pad, n.vel};
        }
        s_clipValid = true;
        s_clipBar = S.bar;
        return;
    }
    const uint8_t sc = scene();
    /* Highest index first: each removal moves the ones after it down. */
    for (int i = (int)s_noteCount - 1; i >= 0; --i) {
        if (in_bar(s_notes[i].t, S.bar)) sq->removeSceneNote(sc, s_notes[i].idx);
    }
    const int32_t loop = loop_ticks();
    for (uint16_t i = 0; i < s_clipCount; ++i) {
        const ClipNote& c = s_clip[i];
        const int32_t t = std::max<int32_t>(0, c.t + S.bar * TBAR);
        if (t < loop) sq->addSceneNote(sc, (uint32_t)t, c.pad, c.vel, (uint32_t)c.len);
    }
    snapshot();
}

/// Done in the Tempo and Swing windows; the next tick takes the window down.
void popup_close()
{
    /* A tempo turned on the encoder is the song's once let go of. */
    if (S.popup == POP_TEMPO) crosspad::transportCommitTempo();
    S.popup = POP_NONE;
    S.ntaps = 0;
}

void on_btn(lv_event_t* e)
{
    if (!is_tap(e)) return;
    auto* sq = seq();
    if (!sq) return;
    const int ud = ud_of(static_cast<lv_obj_t*>(lv_event_get_current_target(e)));
    const int id = ud / 100, idx = ud % 100;
    using Q = crosspad::Quantization;
    switch (id) {
        case ID_MODE: S.edit = !S.edit; break;
        case ID_TEMPO: S.popup = POP_TEMPO; S.repOpen = false; break;
        case ID_GRIDRES:
            reselect([] { S.res = (S.res + 1) % kRes; });
            break;
        case ID_SWING: S.popup = POP_SWING; S.repOpen = false; break;
        case ID_POS:
            if (running() && !S.follow) S.follow = true;
            else { set_bar((S.bar + 1) % loop_bars()); S.follow = !running(); }
            break;
        case ID_REP: S.repOpen = true; S.popup = POP_NONE; break;
        case ID_MUTE: sq->setPadMuted((uint8_t)S.lane, !sq->isPadMuted((uint8_t)S.lane)); break;
        case ID_SOLO:
            sq->setSoloPad(sq->getSoloPad() == S.lane ? crosspad::SequencerLimits::NO_SOLO : (uint8_t)S.lane);
            break;
        case ID_SCOPE: S.scope = (S.scope + 1) % 3; break;
        case ID_NUDGE_M:
        case ID_NUDGE_P: {
            const int d = id == ID_NUDGE_M ? -1 : 1;
            each_in_scope([d](Note& n) {
                const int lim = cell_ticks() / 2 - 1;
                const int32_t a = snap_cell(n.t);
                n.t = a + std::max(-lim, std::min(lim, (int)(n.t - a) + d));
            });
            break;
        }
        case ID_VEL_M:
        case ID_VEL_P: {
            const int d = id == ID_VEL_M ? -10 : 10;
            each_in_scope([d](Note& n) { n.vel = (uint8_t)std::max(1, std::min(127, n.vel + d)); });
            break;
        }
        case ID_LEN: {
            const int32_t len = LENS[(idx + 1) % 5];
            each_in_scope([len](Note& n) { n.len = len; });
            break;
        }
        case ID_QNT: each_in_scope([](Note& n) { n.t = snap_cell(n.t); }); break;
        case ID_CLIP: clip_bar(); break;
        case ID_REPRATE:
            S.rep = idx;
            sq->setNoteRepeat((crosspad::NoteRepeat)S.rep);
            break;
        case ID_REPCLOSE: S.repOpen = false; break;
        case ID_POP_CLOSE: popup_close(); break;
        case ID_BPM_M: step_tempo(-1); break;
        case ID_BPM_P: step_tempo(+1); break;
        case ID_TAP: tap_tempo(); break;
        case ID_LOOP:
            if (!in_track()) {
                sq->setSceneBars(scene(), LOOPS[idx]);
                clamp_bar();
            }
            break;
        case ID_MET: crosspad::transportSetClick(!crosspad::transportClick()); break;
        case ID_METSND:
            crosspad::transportSetClickSound(
                (crosspad::ClickSound)(((int)crosspad::transportClickSound() + 1) % (int)crosspad::ClickSound::Count));
            break;
        case ID_METVOL: {
            static const float kLevels[3] = {0.5f, 0.75f, 1.0f};
            crosspad::transportSetClickLevel(kLevels[(idx + 1) % 3]);
            break;
        }
        case ID_COUNTIN: crosspad::transportSetCountInBars((uint8_t)idx); break;
        case ID_RECQ: sq->setQuantization(RECQ_V[idx]); break;
        case ID_QSTR: {
            static const uint8_t sv[3] = {50, 75, 100};
            if (sq->getQuantization() != Q::Off) sq->setQuantizeStrength(sv[idx]);
            break;
        }
        case ID_SW_M: set_swing_sampler(std::max(50, swing_sampler(sq->getSwing()) - 1)); break;
        case ID_SW_P: set_swing_sampler(std::min(75, swing_sampler(sq->getSwing()) + 1)); break;
        case ID_SW_RESET: sq->setSwing(0); break;
        case ID_SW_PRESET: sq->setSwing(SW_ENGINE[idx]); break;
        case ID_SW_RES: sq->setSwingPerBeat(SWING_PER[idx]); break;
        case ID_SW_PAD: sq->setSwingPads(idx ? (uint16_t)(1u << S.lane) : 0xFFFF); break;
        default: break;
    }
    request_rebuild();
}

/* In a view the pattern's file and the CrossPad's settings can land after a
 * window was built from the old ones, and a window is built only on a key:
 * what it shows, so a change is seen. */
uint32_t s_popStamp = 0;
uint32_t popup_stamp()
{
    auto* sq = seq();
    if (!sq || S.popup == POP_NONE) return 0;
    uint32_t h = 2166136261u;
    const uint32_t shown[] = {(uint32_t)S.popup, (uint32_t)loop_bars(), (uint32_t)in_track(), (uint32_t)sq->getSwing(),
        (uint32_t)sq->getSwingPerBeat(), (uint32_t)sq->getSwingPads(), (uint32_t)sq->getQuantization(),
        (uint32_t)sq->getQuantizeStrength(), (uint32_t)crosspad::transportCountInBars(), (uint32_t)crosspad::transportClick(),
        (uint32_t)crosspad::transportClickSound(), (uint32_t)(crosspad::transportClickLevel() * 100),
        (uint32_t)(sq->getBpm() * 10), (uint32_t)tempo_from_host()};
    for (uint32_t v : shown) h = (h ^ v) * 16777619u;
    for (const char* c = s_laneName[S.lane]; *c; ++c) h = (h ^ (uint8_t)*c) * 16777619u;
    return h;
}

void refresh_names()
{
    bool changed = false;
    for (int i = 0; i < NL; ++i) {
        char buf[sizeof(s_laneName[0])];
        lane_name((uint8_t)i, buf, sizeof(buf));
        if (std::strcmp(buf, s_laneName[i]) != 0) {
            std::snprintf(s_laneName[i], sizeof(s_laneName[i]), "%s", buf);
            changed = true;
        }
    }
    if (changed && s_editor) lv_obj_invalidate(s_editor);
}

int32_t head_x()
{
    const float ph = playhead();
    if (ph < 0 || (int)(ph / TBAR) != S.bar) return -1;
    return X0 + (int32_t)((ph - S.bar * TBAR) / TBAR * GW);
}

void invalidate_head(int32_t x)
{
    if (x < 0 || !s_editor) return;
    lv_area_t a;
    lv_obj_get_coords(s_editor, &a);
    lv_area_t col = {a.x1 + cp_s(x), a.y1, a.x1 + cp_s(x + 1) + 1, a.y2};
    lv_obj_invalidate_area(s_editor, &col);
}

}  // namespace

// ── where the editor is ────────────────────────────────────────────────────

EditorPlace::EditorPlace(crosspad_gui::Place& p)
{
    /* Following the playhead, the bar on show moves by itself: not said. */
    bar = S.follow && playhead() >= 0 ? -1 : S.bar;
    lane = S.lane;
    rel = (int)(((S.selT % TBAR) + TBAR) % TBAR);
    res = S.res;
    scope = S.scope;
    view = S.view;
    popup = S.popup;
    rep = S.rep;
    follow = S.follow;
    edit = S.edit;
    rackPage = S.rackPage != 0;
    repOpen = S.repOpen;
    tapped = S.ntaps > 0;
    clip = s_clipValid;
    clipBar = s_clipValid ? s_clipBar : 0;
    p.num(bar, -1, 7);
    p.num(lane, 0, NL - 1);
    p.num(rel, 0, TBAR - 1);
    p.flag(follow);
    p.num(res, 0, kRes - 1);
    p.flag(edit);
    p.num(scope, 0, 2);
    p.num(view, 0, VIEW_COUNT - 1);
    p.flag(rackPage);
    p.num(popup, POP_NONE, POP_SWING);
    p.flag(repOpen);
    p.num(rep, 0, 7);
    p.flag(tapped);
    p.flag(clip);
    p.num(clipBar, 0, 7);
    /* Mute and solo come by no other way: not in the sequence's file. */
    muted = 0;
    solo = -1;
    if (auto* sq = seq()) {
        for (int i = 0; i < NL; ++i) if (sq->isPadMuted((uint8_t)i)) muted |= 1 << i;
        if (sq->getSoloPad() < NL) solo = sq->getSoloPad();
    }
    p.num(muted, 0, 0xFFFF);
    p.num(solo, -1, NL - 1);
}

void EditorPlace::show(crosspad_gui::Place& p) const
{
    auto* sq = seq();
    if (!s_root || !sq) return;
    snapshot();
    for (int i = 0; i < NL; ++i) {
        const bool m = (muted >> i) & 1;
        if (m != sq->isPadMuted((uint8_t)i)) { sq->setPadMuted((uint8_t)i, m); request_rebuild(); }
    }
    const uint8_t s = solo < 0 ? crosspad::SequencerLimits::NO_SOLO : (uint8_t)solo;
    if (s != sq->getSoloPad()) { sq->setSoloPad(s); request_rebuild(); }
    int b = bar >= 0 ? bar : S.bar;
    if (b >= loop_bars()) { b = S.bar < loop_bars() ? S.bar : 0; p.later(); }   // the scene is on its way
    const int32_t t = b * TBAR + rel;
    const bool moved = b != S.bar || lane != S.lane || t != S.selT || follow != S.follow || res != S.res ||
                       edit != S.edit || scope != S.scope || view != S.view || rackPage != (S.rackPage != 0) ||
                       repOpen != S.repOpen || rep != S.rep || tapped != (S.ntaps > 0) || popup != S.popup;
    S.bar = b;
    S.lane = lane;
    S.selT = t;
    S.follow = follow;
    S.res = res;
    S.edit = edit;
    S.scope = scope;
    S.view = view;
    S.rackPage = rackPage;
    S.repOpen = repOpen;
    if (rep != S.rep) {
        S.rep = rep;
        sq->setNoteRepeat((crosspad::NoteRepeat)rep);
    }
    if (!tapped) S.ntaps = 0;
    else if (!S.ntaps) { S.ntaps = 1; S.taps[0] = lv_tick_get(); }
    /* At once: a window opened after this one takes the encoder over it. */
    if (popup != S.popup) {
        S.popup = popup;
        build_popup();
    }
    /* The bar BAR holds, taken again from the notes as they are. */
    if (clip != s_clipValid || (clip && clipBar != s_clipBar)) {
        s_clipValid = clip;
        s_clipBar = clipBar;
        s_clipCount = 0;
        for (uint16_t i = 0; clip && i < s_noteCount; ++i) {
            const Note& n = s_notes[i];
            if (in_bar(n.t, clipBar)) s_clip[s_clipCount++] = {n.t - clipBar * TBAR, n.len, n.pad, n.vel};
        }
        request_rebuild();
    }
    if (moved) request_rebuild();
}

// ── the screen ─────────────────────────────────────────────────────────────

void editor_create(lv_obj_t* root)
{
    s_root = root;
    lv_obj_update_layout(root);
    s_W = LV_MAX(320, cp_unscale(lv_obj_get_width(root)));
    s_H = LV_MAX(SCREEN_H, cp_unscale(lv_obj_get_height(root)));
    GW = s_W - 46;
    PB_W = s_W - 48;
    RH = ed_h() / 16.0f;
    RH2 = ed_h() / 8.0f;
    PV_W = s_W - 8;
    PV_RH = 34.0f * ed_h() / (SCREEN_H - ED_Y);
    s_hitStamp = crosspad::getPadManager().lastPlayerPress();
    S.popup = POP_NONE;
    S.dirty = true;
    s_builtPage = -1;
    s_builtPopup = POP_NONE;
    s_headX = -1;
    s_cur16 = -1;
    s_ovX = -1;
    s_pvCur = -1;
    s_noteHash = 0;
    snapshot();
    clamp_bar();
    refresh_names();

    s_top = box(root, 0, 0, s_W, 40, C_GREEN, LV_OPA_COVER, 0);

    /* Not a child of the row: that one is cleaned on every rebuild. */
    s_posbar = box(root, 0, 29, s_W, 11, C_BG, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_posbar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_posbar, posbar_draw, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(s_posbar, posbar_click, LV_EVENT_CLICKED, nullptr);

    s_header = box(root, 0, 40, s_W, ED_Y - 40, C_BG, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_header, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_header, header_draw, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(s_header, header_click, LV_EVENT_CLICKED, nullptr);
    s_switch = box(s_header, 0, 0, 43, ED_Y - 40, C_BG, LV_OPA_TRANSP, 3);
    lv_obj_add_flag(s_switch, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_switch, switch_click, LV_EVENT_CLICKED, nullptr);
    crosspad_gui::nav_focus_ring(s_switch);
    if (lv_group_t* g = main_group()) lv_group_add_obj(g, s_switch);

    s_editor = editable_box(root);
    lv_obj_remove_style_all(s_editor);
    lv_obj_set_pos(s_editor, 0, CP_S(ED_Y));
    lv_obj_set_size(s_editor, CP_S(s_W), CP_S(ed_h()));
    lv_obj_set_style_bg_color(s_editor, C_BG, 0);
    lv_obj_set_style_bg_opa(s_editor, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_editor, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_editor, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_editor, editor_draw, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(s_editor, editor_click, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(s_editor, editor_key, LV_EVENT_KEY, nullptr);
    if (lv_group_t* g = main_group()) lv_group_add_obj(g, s_editor);

    s_pop = box(root, 0, 0, s_W, s_H, C_BG, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_pop, LV_OBJ_FLAG_HIDDEN);

    build_topbar();
    paint_topbar();
    if (auto* sq = seq()) sq->setNoteRepeat((crosspad::NoteRepeat)S.rep);
}

bool editor_back()
{
    if (S.popup != POP_NONE) popup_close();
    else if (S.repOpen) S.repOpen = false;
    else if (S.edit) S.edit = false;
    else return false;
    request_rebuild();
    return true;
}

void editor_refresh()
{
    snapshot();
    clamp_bar();
    request_rebuild();
}

void editor_tick()
{
    if (!s_root) return;
    auto* sq = seq();
    if (!sq) return;

    if (++s_nameTick >= 20) { s_nameTick = 0; refresh_names(); }

    bool full = snapshot();
    const int loop = loop_bars();
    if (S.bar >= loop) { set_bar(0); full = true; }

    /* Following: the bar on show is the one playing, with a blink at the turn.
     * Every start follows again, as a stop and a PLAY on the shared bar ask. */
    const float ph = playhead();
    if (ph >= 0 && !s_wasPlaying) S.follow = true;
    s_wasPlaying = ph >= 0;
    if (ph >= 0 && S.follow) {
        const int pb = (int)(ph / TBAR);
        if (pb != S.bar && pb < loop) {
            set_bar(pb);
            S.flashUntil = lv_tick_get() + 120;
            full = true;
        }
    }
    if (S.flashUntil && lv_tick_get() >= S.flashUntil) { S.flashUntil = 0; full = true; }

    /* A pad hit -- a hand's, not the pattern's or an app's own -- under any
     * pad logic: its lane is the one selected, and its note is focused. */
    const uint32_t stamp = crosspad::getPadManager().lastPlayerPress();
    if (stamp != s_hitStamp) {
        s_hitStamp = stamp;
        focus_pad_note((int)(stamp & 0xF), ph);
        full = true;
    }

    if (crosspad_gui::app_feed::following()) {
        const uint32_t stamp = popup_stamp();
        if (stamp != s_popStamp) { s_popStamp = stamp; S.dirty = true; }
    }

    if (S.dirty) {
        S.dirty = false;
        if (s_builtPage != page()) {
            build_topbar();
        }
        if (S.popup != POP_NONE || s_builtPopup != POP_NONE) build_popup();
        full = true;
    }
    paint_topbar();

    if (ph >= 0 || full) lv_obj_invalidate(s_posbar);
    const int c16 = cur16();
    if (full) {
        lv_obj_invalidate(s_header);
        lv_obj_invalidate(s_editor);
        s_headX = head_x();
        s_cur16 = c16;
        s_ovX = ov_head_x();
        s_pvCur = pv_cur();
        return;
    }
    if (c16 != s_cur16) {
        s_cur16 = c16;
        lv_obj_invalidate(s_header);
        if (S.view == VIEW_STEP) lv_obj_invalidate(s_editor);
    }
    if (S.view == VIEW_GRID) {
        const int32_t x = head_x();
        if (x != s_headX) {
            invalidate_head(s_headX);
            s_headX = x;
            invalidate_head(s_headX);
        }
    } else if (S.view == VIEW_PAD) {
        lv_area_t a;
        lv_obj_get_coords(s_editor, &a);
        const int pc = pv_cur();
        if (pc != s_pvCur) {
            s_pvCur = pc;
            lv_area_t steps = {a.x1, a.y1, a.x2, a.y1 + cp_s(ov_y()) - 1};
            lv_obj_invalidate_area(s_editor, &steps);
        }
        const int32_t x = ov_head_x();
        if (x != s_ovX) {
            for (int32_t hx : {s_ovX, x}) {
                if (hx < 0) continue;
                lv_area_t col = {a.x1 + cp_s(hx), a.y1 + cp_s(ov_y()), a.x1 + cp_s(hx + 1), a.y1 + cp_s(ov_y() + ov_h())};
                lv_obj_invalidate_area(s_editor, &col);
            }
            s_ovX = x;
        }
    }
}

void editor_destroy()
{
    pop_group_close();
    s_root = s_top = s_posbar = s_header = s_switch = s_editor = s_pop = nullptr;
    s_tileCount = 0;
    for (auto& t : s_tiles) t = Tile{};
    s_builtPage = -1;
    s_builtPopup = POP_NONE;
    S.popup = POP_NONE;
    S.repOpen = false;
    S.ntaps = 0;
}

}  // namespace seqapp
