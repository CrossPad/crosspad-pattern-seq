# Sequencer

Record, loop and erase scenes on the pads

Generated from the [CrossPad app template](https://github.com/CrossPad/crosspad-apps).

## What is in here

| Path | Purpose |
|------|---------|
| `src/SequencerApp.cpp` | The loop recorder: tempo (blue and locked while a host's MIDI clock drives it), bars, grid, the soft keys shared with an Arrange track (ARR, EDIT into the Sampler or Pitch Play, x2, /2, BOUNCE, held ERASE, CLEAR twice), REP (note repeat: a pad held plays again at the rate picked in the panel REP opens; the encoder turns it), scenes with the count-in in their window, transport, and BOUNCE to the song; `REGISTER_APP` (no pad logic — the pads stay the Sampler's) |
| `CMakeLists.txt` | ESP-IDF component; the PC simulator globs `src/` itself |
| `crosspad-app.json` | Registry metadata (name, id, platforms, requirements) |

## Install into a project

```bash
# ESP-IDF
idf.py app-install --app sequencer --origin <this repo URL>
idf.py fullclean && idf.py build

# PC simulator
python3 scripts/app_manager.py install sequencer --origin <this repo URL>
```

New app directories are only discovered at configure time, so the clean build
is required once after installing.

## Making it yours

1. Rewrite `Sequencer_create()` — it is a plain LVGL widget tree.
2. Rewrite `SequencerPadLogic` — `onPadPress` is the pad callback.
3. Keep the split: pad callbacks run on the pad thread and must not touch LVGL.
   Record what happened, let the LVGL timer draw it.

## Publishing

To list it in the public registry, add the repo to `external-apps.json` in
[CrossPad/crosspad-apps](https://github.com/CrossPad/crosspad-apps) and give the
repo the `crosspad-app` topic. A private repo works fine without that — it just
stays yours.

## License

GPL-3.0-or-later — see [LICENSE](LICENSE).

## Changelog

- **0.15.2**: fix: STEP at GRID 1/8, notes on even steps can be edited
- **0.15.1**: fix: PLAY held stops at bar one instead of starting again
- **0.15.0**: new Sequencer screen with its own transport row
- **0.14.0**: note repeat panel
- **0.13.1**: fix: top row fits under the transport bar
- **0.13.0**: swing set per scene or track
- **0.12.0**: EDIT on a kit track opens the Sampler on its kit
- **0.11.0**: BOUNCE offers every track in use
- **0.10.1**: fix: a new track gets the scene just added
- **0.10.0**: opens on the song's armed kit track
- **0.9.1**: maintenance
- **0.9.0**: edit one Arrange block in the Sequencer
- **0.8.1**: opens on the song's seq track from MODE
- **0.8.0**: one screen from MODE or Arrange with the same soft keys
- **0.7.0**: 16 LEVELS in the scene window
- **0.6.0**: instrument source plays what Pitch Play is set to
- **0.5.0**: chord row in SRC
- **0.4.0**: SRC picks the kit or a Pitch Play instrument
- **0.3.2**: fix: BPM value readable while turned
- **0.3.1**: maintenance
- **0.3.0**: SYNC starts the arrangement with the sequencer
- **0.2.1**: fix: builds on the PC simulator
- **0.2.0**: tempo follows a host's MIDI clock
- **0.1.0**: first version
