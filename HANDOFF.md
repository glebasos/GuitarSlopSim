# PhysicalGuitar — Session Handoff

**Date:** 2026-12-18  
**Workspace:** `E:\Projects\Antigravity\PhysicalGuitar`  
**Branch:** `main`  
**Rule:** Keep all project records, docs, downloaded papers, prototypes, and source code inside `E:\Projects\Antigravity\PhysicalGuitar`. Follow `AGENTS.md` (no AI attribution in commits or metadata).

---

## 1. Completed in This Session (2026-12-18, uncommitted on `main`)

Roadmap items 2.1a, 2.2, 2.3, 2.4 (except VST3) and 2.5 are implemented; see the Status lines in `docs/improvements_roadmap.md` and §4.1 of `docs/papers_literature_review.md`.

- **2.1a body IR:** `fft.h`, `partitioned_convolver.h` (`BodyIrSlot`), `wav_reader.h`, `ir_design.h`, `tools/ir_tool.cpp` (`physguitar_irtool`); `GuitarEngine::setBodyOutputMode` (replaces, never sums with, modal radiation).
- **2.2 strings:** `kMaxStrings = 12`, `StringLayout`/courses, Bass 4/5 (saddle setback intonation), 7/8-string, 12-string (1.2 ms course delay), fretless (`setFretless`, flesh bottleneck stop), native tab instruments, keyswitch base C-1 for low layouts. `bottleneck_` is now reset in `StringArticulation::init` (a re-init used to keep a slide/stop).
- **2.3 strum:** `chord_voicer.h`, `PlayMode::Strum`.
- **2.4 presets:** `guitar_preset.h` (JSON + `BuildOverrides`), CLAP `preset-load`, plugin state v4, standalone Ctrl+S / Ctrl+Shift+O / drop `.json`, `presets/` examples. CLAP params 26–30 appended (Fretless, Body Output, Strum Speed, Strum Alternate, Strum Trigger Key); Instrument now 0–9.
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

1. Run the full test pass listed above (golden harness, `physguitar_tests` Test 10, feature F5, `test_clap_host`), then try the standalone by hand: bass tab, 12-string strum, fretless glide, side profile, preset save/load, body IR load.
2. **§2.4 VST3:** add `clap-wrapper` + VST3 SDK (needs the owner's OK to download; check licences into `.licenses/`).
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
.\build\test_audio_output.exe
```
