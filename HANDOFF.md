# PhysicalGuitar — Session Handoff

**Date:** 2026-12-22  
**Workspace:** `E:\Projects\Antigravity\PhysicalGuitar`  
**Branch:** `main`  
**Rule:** Keep all project records, docs, downloaded papers, prototypes, and source code inside `E:\Projects\Antigravity\PhysicalGuitar`. Follow `AGENTS.md` (no AI attribution in commits or metadata).

---

## 0. Session 2026-12-22

- **Sound:** string damping refitted to published string Qs (`guitar_types.h` `modeZeta`), body modes up to ~10.8 kHz, magnetic (core) mass for pickup level, silent fretting, soft-flesh hammer-ons, gentler pluck force curve and release, `setTouch`, `setHumanize`, tab velocities centred on relaxed playing. See §10.2 of `docs/expressive_techniques_research.md`.
- **Fretting a ringing string:** `catchString` / `carryDown` in `articulation.h` (a moving clamp target); it removed a slap on every fretted note played over a ringing one (let-ring riffs, chord changes). Test P5.
- **Pull-offs:** the lifting finger no longer pins the string sideways, the anchor finger lands silently and the uncovered frets are contact candidates from the start of the hook (`slipping`, `catchFinger`, `pullWindow` in `articulation.h`). They used to buzz on every instrument, worst on electrics. Test P6.
- **Hammer-ons:** the seating finger catches the string where it is (`landOn`) instead of snapping it to the centre line; long legato runs no longer gain energy. Test P7.
- **Output stage** (`output_stage.h`): Line Out (jack volts / 4.46 V, exactly linear), amp + cab, room, master. Used by the app, the plugin, `physguitar_tabtool` and `physguitar_render`. `lastJackVolts()` is the calibrated source; do not put gain or saturation before `di()`.
- **Plugin:** params 31–39 appended, second output port "Line Out (DI)", state v5 (older states keep their loudness: Line Out, +12 dB trim, no room).
- **App:** Guitar tab rewritten (`guitar_view.h`: one `Ctl` list drives layout, painting, mouse, presets and the audio thread), recorder (`recorder.h`), `--snapshot`. Digits are now black keys; instruments moved to Ctrl+digit.
- **Chords:** `chord_library.h` (18 types, naming, shape finder, `ChordBook` = 10 pads + 16 loop steps, key fill), `chord_player.h` (loop with pattern grids, audio thread; drives `PerformanceLayer::setChordShape` / `strumAction` / `pickChordString`, which were split out of the MIDI strum mode), editor in `guitar_view.h` (replaces the three cards), `chords` section in presets, `%APPDATA%\PhysicalGuitar\chords.json` between runs. Feature tests F6a–g. The plugin has no loop.
- **Fixes:** choke damps at a non-node position, knob zipper noise, held notes on focus loss, Space ignored alternate strumming, packed 24-bit devices, non-ASCII file paths (`file_path.h`).
- **Tests changed on purpose:** strum-onset detection in F2 (relative to the strum, since choked strings are now quieter) and the bent-note level band in the technique suite (−6 to −6.5 dB at the neck pickup; measured −6.1).
- CPU tests need an idle machine: on 2026-12-22 the previous commit measured 249–313 / 298–371 ms in the same runs where this tree measured 269–287 / 279–303 ms (limit 300).

- **VST3 and LV2 (`cmake/plugins.cmake`):** `clap_plugin.cpp` is compiled once (object library) and linked into the `.clap`, the `.vst3` (clap-wrapper 0.18.0 + VST3 SDK 3.8.0) and the `.lv2` (`src/plugin/lv2_plugin.cpp`; `.ttl` written by `tools/lv2_ttl.cpp` during the build). `test_vst3_host` and `test_lv2_host` require the same samples as the CLAP; Steinberg's validator passes 47/47. Never change the CLAP plugin id (the VST3 class id is its hash) or the LV2 URI and `param_<id>` symbols.
- **Shared look (`src/ui/`):** `look.h` (palette, type, `Painter` with knob / option / select / toggle / meter; shapes by GDI+, text by GDI in `flush()`) and `fretboard.h` (the strings over the fretboard: drawing and hit test). The app's views and the plugin window are both drawn with them; amber = chosen, red = playback position, recording or a fault. A drawn picture of the whole guitar was tried and rejected by the owner: keep the plain fretboard.
- **Tooltips:** `src/ui/tooltip.h` (the box: 450 ms rest, a click puts it away) and `src/ui/tips.h` (texts shared by app and plugin). Each view returns the `Tip` of the control under the mouse from its own `tip()` (`tipNow()` in the plugin window); a new control needs a text there, or in `rowTip()` for a Guitar Setup row. Test in `test_plugin_gui`; `--snapshot ... --hover X,Y` pictures one.
- **Plugin window (`src/plugin/plugin_gui.*`):** `clap.gui`, embedded Win32 child, 1120x540 logical, fixed proportions; clap-wrapper carries it into the VST3. It talks to the plugin only through `GuiLink`; edits and plucks reach the audio thread through SPSC queues, strings and peaks come back through a triple buffer and atomics. Tests: `test_plugin_gui`, and the view check in `test_vst3_host`.
- **Guitar setup in the plugin window:** `src/ui/setup_view.h` (moved from `src/app`) is one class for both: the app paints `Page::All`, the plugin `Page::Strings` and `Page::Build` at its window scale. Finished edits go through `GuiLink::setBuild` into the plugin's build (state v4+ already carried it; no new parameters), which re-initialises the engine on the audio thread like a preset does (5–11 ms, the strings stop). Fretboard radius, bridge and fretless go to their existing parameters. The page tabs sit above the strings, so that they stay put on the pages without them. The window takes the keyboard only while a value is typed.
- **Ringing or not (display):** `VibrationMeter` in `string_vis.h` judges by kinetic energy (a fretted string at rest keeps static energy, so total energy never falls to zero), and `StringVisSnapshot::Str::muted` says that the finger has left. Tests F4e, F4f.
- **Neck mobility from measurements (Yudasaka et al. 2025):** `measured_guitar.h` (fitted bank, do not hand-edit), `NeckMobilitySpec` now holds shapes at the nut and all frets in both polarisations, `ModalSavString::setNeckMobility` couples the nut (explicit forces) and the speaking fret (2x2 clamp, `coupleThroughNeck`). The Strat's old D4 dead spot (G string, fret 7) is gone: it was hand-set; the measured ones are at ~175 Hz on frets 0-3 and ~415 Hz on frets 7-10 (e.g. B string, fret 9). Les Paul and bass necks are still hand-set, but their open strings now feel the neck at the nut. Math: `discrete_math_spec.md` 8.1; Test 20B. Energy sums over fretted strings must include `bridgePreload() * bridgeDisplacement(0)`.
- **Fix:** the plugin's `reset()` dropped Pluck Style and Pick Position back to their defaults until the control was moved; `test_clap_host` now checks every parameter across a reset.

---

## 1. Session 2026-12-18

Roadmap items 2.1a, 2.2, 2.3, 2.4 (except VST3) and 2.5 are implemented; see the Status lines in `docs/improvements_roadmap.md` and §4.1 of `docs/papers_literature_review.md`.

- **2.1a body IR:** `fft.h`, `partitioned_convolver.h` (`BodyIrSlot`), `wav_reader.h`, `ir_design.h`, `tools/ir_tool.cpp` (`physguitar_irtool`); `GuitarEngine::setBodyOutputMode` (replaces, never sums with, modal radiation).
- **2.2 strings:** `kMaxStrings = 12`, `StringLayout`/courses, Bass 4/5 (saddle setback intonation), 7/8-string, 12-string (1.2 ms course delay), fretless (`setFretless`, flesh bottleneck stop), native tab instruments, keyswitch base C-1 for low layouts. `bottleneck_` is now reset in `StringArticulation::init` (a re-init used to keep a slide/stop).
- **2.3 strum:** `chord_voicer.h`, `PlayMode::Strum`.
- **2.4 presets:** `guitar_preset.h` (JSON + `BuildOverrides`), CLAP `preset-load`, plugin state v4, standalone Ctrl+S / Ctrl+Shift+O / drop `.json`, `presets/` examples. CLAP params 26–30 appended (Fretless, Body Output, Strum Speed, Strum Alternate, Strum Trigger Key); Instrument now 0–9.
- **Parametric guitar (2026-12-22):** `guitar_build.h` holds `BuildOverrides` and `buildStringLayout()`, the single source of physical strings for engine, app and tools; default overrides leave every preset bit-identical. App tab `src/ui/setup_view.h` (edits reach the audio thread through a triple buffer + `CmdType::ApplySetup`, which re-initialises the engine), tool `physguitar_setup`, tests F7a–F7m. Axial stiffness of custom strings is capped at 1.5e5 N (`kMaxAxialStiffness`): the non-passive break-angle load blew up on rod-like steel strings above ~5e5 N. No CLAP parameters were added: the build is part of the plugin's state, edited in its window or loaded from a preset. Open point: the calibrated electric wound strings are ~21 % heavier than catalogue tensions imply (F7b checks the catalogue materials, not the presets).
- **2.5 visualizer:** `string_vis.h`, `triple_buffer.h`, `GuitarEngine::captureVis`; live strings on the fretboard, side profile (P).
- **Standalone:** engine owned by `gApp` (heap) so the UI thread can load IRs; 10 instruments; tool row under the scope.

### Verification state
- Run after the core string-count refactor and the bass/bottleneck fixes: golden hashes of the 6-string path identical to the baseline (11/11, same runtime), `physguitar_tests`, `physguitar_technique_tests` (41 PASS, 483 s), dsp, feature (F1–F3), tab, CLAP host and audio-output suites all passed.
- After that, F4 (visualizer) passed and `test_clap_host` passed with the new parameters and state v3.
- 2026-12-18 full pass after the preset / build-override changes: golden hashes identical to the baseline; `physguitar_tests` all pass (Test 10 `maxRelInc = 0`; 6-string engines 243 ms acoustic / 279 ms electric per second of audio, limit 300 ms, so run timing checks on an idle machine); feature F1–F5, dsp, tab, CLAP host (preset-load, state v4), audio-output and technique (40/40) suites pass. By hand in the app: 12-string strum, side profile, fretless bass stop and glide 5 -> 7, preset save (Ctrl+S) and load (Ctrl+Shift+O, `presets/baritone_strat.json`), body IR load and Modal / Piezo + IR switching. Not tried by hand: a bass Guitar Pro tab (no .gp files on this machine; covered by feature test F3h).
- Real-time cost (modal, % of one core at 48 kHz): classical 20, dread + H 25, Strat 24, bass 4 28, 7-string 30, 8-string 33, 12-string 46, 12-string + H 64. FDTD: 10–20× slower than real time.

---

## 2. Hard Invariants (Do Not Regress)

1. **Christensen–Vistisen SPD Sign Convention:** `+S_p * Delta_p` on RHS (`K_LF` strictly SPD; Test 4 driving-point mobility within 1.5 Hz and 10% of D&A Table I modes 1, 2, 4).
2. **Zero-Lag Joint Bridge Coupling:** Always solve string–body constraint jointly at step $n$ (never add a 1-sample lag or replace coupled bridge with open-loop IR convolution).
3. **Exact Passivity with Break-Angle Forcing Off:** Both `fBreak` and `fRockTotal` must stay gated by `enableBreakAngle_` (`Test 10: maxRelInc < 1e-12`).
4. **Allocation-Free Audio Thread:** All per-sample updates and mic/circuit updates must remain allocation-free on the audio thread.
5. **Windows Stack Budget in Tests:** Keep `GuitarEngine` / `AcousticBody` instances in helper functions or `std::unique_ptr` in `tests/test_physics.cpp` to stay safely below Windows' default 1 MB stack limit.

---

## 3. Working-Tree Note (Pre-Existing Uncommitted WIP Left Untouched)

The `setActionScale` feature (roadmap §2.6: action ×0.5–×2.0 with a smooth glide, multi-fret slap/pop contact, tests T7b/T12) was finished on `roadmap/action-slap` and merged into `main`. Its CLAP parameter `Action` is id 25 (`kNumParams = 26`), after the physics/circuit parameters 18–24.

---

## 4. Prioritized Next-Session Improvements

1. Listen: Line Out into a real amp sim, the plugin in a real DAW (only the test host has loaded it), hammer-ons and picking touch by ear.
2. **§2.4 presets in the host:** setup files open from the plugin window (CLAP, VST3), but the LV2 has no window and no host sees a program list. `clap.preset-discovery` would give the VST3 a program list through clap-wrapper.
3. **§2.7 FDTD performance:** profile first (FDTD is 10–20× slower than real time), then AVX2 lane-packing; gates: Test 10 passivity, golden hashes.
4. Lit-review leftovers: Foster $R\|L$ eddy ladder (currently one parallel R), body-knock test.
5. **§2.1b:** blocked on a measured mic response of a modelled instrument.

---

## 5. Build & Test Commands (Windows / MSVC)

```powershell
# Full build (load MSVC environment first)
cmd /c "call E:\Soft\VS26\VC\Auxiliary\Build\vcvars64.bat >nul && cmake --build build"

# Verification suites
.\build\physguitar_tests.exe
.\build\physguitar_dsp_tests.exe
.\build\physguitar_feature_tests.exe
.\build\physguitar_tab_tests.exe
.\build\physguitar_technique_tests.exe
.\build\test_clap_host.exe
.\build\test_plugin_gui.exe
.\build\test_vst3_host.exe
.\build\test_lv2_host.exe
.\build\test_audio_output.exe
```
