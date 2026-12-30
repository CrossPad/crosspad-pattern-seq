// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
/**
 * @file seq_internal.h
 * @brief What the Sequencer's two halves share.
 *
 * SequencerApp.cpp keeps the lifecycle and everything the screen had before
 * concept D -- scenes, SRC, BOUNCE, 16 LEVELS, SYNC, ERASE, CLEAR, the way to
 * Arrange -- now in the scene window. seq_editor.cpp is the screen itself:
 * the green transport row, the bar strip, the ruler, the GRID and STEP
 * editors and the Tempo and Swing windows.
 */

#include "crosspad-gui/twin/place.h"
#include "crosspad/sequencer/SequencerController.hpp"
#include "crosspad/song/ISongEngine.hpp"

#include "lvgl.h"

#include <cstddef>
#include <cstdint>

namespace seqapp {

crosspad::SequencerController* seq();
crosspad::ISongEngine* songs();
/// The pattern is running (not stopped, not counting in).
bool running();
/// This screen is one block of an Arrange track.
bool in_track();
/// The track's colour: the Sampler's amber, or Pitch Play's purple.
lv_color_t track_ink();
/// A host's MIDI clock drives the tempo, so it is not ours to set.
bool tempo_from_host();
/// The pads play an instrument borrowed from Pitch Play, not the kit.
bool src_is_instrument();
/// What pad @p pad is called on screen: the kit's sample, or the note the
/// instrument plays on it.
void lane_name(uint8_t pad, char* buf, size_t n);

/// The scene window: everything the screen had before concept D.
void scene_window_open();
bool scene_window_shown();

/// The screen's own encoder group.
lv_group_t* main_group();

/// Concept D, built into @p root (320 x 200, under the shared transport bar).
void editor_create(lv_obj_t* root);
/// From the app's timer: transport, playhead, deferred rebuilds.
void editor_tick();
/// The app is going: drop every pointer into the tree and close the windows.
void editor_destroy();
/// Something the editor shows changed outside it (a scene step, a kit).
void editor_refresh();
/// One step back in the editor, as the key that closes it: the Tempo or Swing
/// window, REP's rates, then EDIT to SEQ. False with none of them open.
bool editor_back();

/// EditorPlace::popup with the Tempo window open.
constexpr int POP_TEMPO_PLACE = 1;

/// The editor's part of where the app is (twin/place.h): read and written when
/// made, gone to by show() once all of the place is read.
struct EditorPlace {
    int  bar, lane, rel, res, scope, view, popup, rep, clipBar;
    int  muted, solo;
    bool follow, edit, rackPage, repOpen, tapped, clip;
    explicit EditorPlace(crosspad_gui::Place& p);
    void show(crosspad_gui::Place& p) const;
};

}  // namespace seqapp
