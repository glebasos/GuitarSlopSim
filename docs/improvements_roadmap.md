# PhysicalGuitar — High-Value Improvements Roadmap

**Date:** 2026-12-17  
**Reference Sources Reviewed:**
- Ho Ka Wing, Ling Yiu & Chau Chuk Jee (CUHK, ICMC 2020), *Guitar Virtual Instrument using Physical Modelling Synthesis with Collision Simulation* — [Project & Demo Page](https://weonix.github.io/Physical-Guitar-ICMC-Demo/) / [GitHub repo (demo site & assets only — no source code, no paper)](https://github.com/weonix/Physical-Guitar-ICMC-Demo)
  - What the pages actually state: finite-difference string segments "with collision, damping, stiffness and variable tension"; body = IR convolution with Harriman's `piezo.wav` by default; "SIMD and multi-threading" (no details); up to 12 strings and multiple "listeners"; acoustic/electric, fretted/fretless; 240+ parameters; strumming & MIDI key-mapping; Standalone (Windows) + VST3. **No equations, solver details, sample rate, or performance numbers are published on the pages.**
- Jiffer Harriman (Stanford CCRMA; course/year not stated on the page — "420" inferred from the URL), *Filtering Techniques for Piezoelectric Transducers (or How To Make Your Guitar Sound Like A Banjo)* — [Project Page](https://ccrma.stanford.edu/~jiffer8/420/project.html)
  - What the page actually states: pluck-excited (thick pick, damped strings) simultaneous piezo + mic IRs of a Gibson J-45, Dobro and banjo; three filters (mic IR as FIR on piezo → "dark and muddy" because the piezo output already contains body response; plain complex mic/piezo spectral division, **no regularization** → better but "a little too boomy"; `invfreqz` reduced-order fit). Dobro/banjo results "mixed", with slapback from an untreated small room. No license is stated for the audio/IRs.

---

## 1. Baseline & Architectural Invariants (Do Not Regress)

Before adopting ideas from these references, preserve the first-principles advantages `PhysicalGuitar` already has over both:

1. **Bidirectional Zero-Lag Joint Bridge Coupling:** `GuitarEngine::stepPhysicsTick` (`src/core/guitar_engine.h`) and `AcousticBody` (`src/core/acoustic_body.h`) solve the string–body kinematic constraint jointly at every physics step (2× host rate, i.e. 88.2/96 kHz) via exact $6\times 6$ / $12\times 12$ Cholesky factorization. Harriman observes in his conclusions that an output-side body filter "is not actually impacting the reflection of energy back into the string" and ties sustain/ADSR to that reflection; by extension (our inference, not his) it also cannot produce wolf notes or body-mediated sympathetic ringing. **Never replace the coupled bridge model with open-loop IR convolution** (and never convolve raw bridge output with a piezo impulse like `piezo.wav`).
2. **Energy-Conserving Dual-Polarization String Solvers:** Split-Potential SAV (`ModalSavString` / `FdtdSavString`), 3-parameter Woodhouse/Valette loss, static-corrected fretting, Horton–Moore/Paiva nonlinear magnetic pickups, and the $4\times 4$ ZDF passive RLC circuit (`src/core/electric_path.h`).
3. **Allocation-Free Audio Thread:** All new features must use fixed-size preallocated buffers on the audio thread.

---

## 2. High-Value Improvements

### 2.1 Hybrid Acoustic Body: Deconvolved HF Radiation IR & Optional User IR Slot
- **Priority:** High (highest acoustic timbre impact)
- **Current Gap:**
  - In `src/core/acoustic_body.h`, the Sitka dreadnought body (`AcousticDreadnought`) is hand-set rather than calibrated to measurements, and all acoustic/classical presets synthesize radiation above ~900 Hz using 47 synthetic random-polynomial modes plus heuristic radiation weights.
  - Both `guitar_physics_research.md` (§3) and `HANDOFF.md` (§3) anticipated an optional partitioned convolution tail, which is not yet implemented.
- **Improvement:**
  - Keep the bidirectional coupled modal bridge (Christensen–Vistisen LF triplet + measured Debut & Antunes low/mid modes below ~900 Hz) for accurate string–body energy transfer and sympathetic resonance.
  - Add an optional **zero-latency partitioned FFT convolution** stage at host sample rate (44.1/48 kHz) supporting two modes:
    1. **(2.1a) Bridge-Force ("Piezo") → mic/piezo Transfer Filter (primary mode):** The physical bridge constraint force (`lastBridgeForce_` in `GuitarEngine`) is the model's analogue of an under-saddle piezo signal, so a user-loaded **mic/piezo transfer filter** ($H(f) = H_{\text{mic}}(f) / H_{\text{piezo}}(f)$, Harriman's method) maps it to a radiated sound while bidirectional string coupling is retained.
       - **Hard rule:** this output must **replace** the modal bank's radiated output, never be summed with it, and the filter must be a mic/piezo *transfer* filter, not a raw mic/body IR. The bridge force already carries the body's reaction (as Harriman's piezo signal did), so a raw body IR — or adding it on top of modal radiation — double-counts the body response, which is exactly the cause of his "dark and muddy" result.
       - Add **regularization** (e.g. Tikhonov/Wiener term $H = H_{\text{mic}} H_{\text{piezo}}^* / (|H_{\text{piezo}}|^2 + \epsilon)$) — Harriman used plain division, which is unstable at piezo spectral nulls and with pluck-excited IRs.
    2. **(2.1b) Deconvolved HF Radiation Residual (only once measured data exists):** $H_{\text{res}}(f) = H_{\text{mic}}(f) / H_{\text{modal}}(f)$ (regularized, applied only above ~900 Hz) adds diffuse wood/mic character without duplicating the modeled LF modes. This requires a **measured mic response of the same instrument the modal model describes**; the dreadnought body is hand-set, so this mode needs a measurement step first (or is dropped).
  - **Expectation setting:** Harriman's own mic/piezo result was still "a little too boomy" and his Dobro/banjo results were "mixed". Do not promise "calibrated" Dobro/banjo characters from his data.
  - **Licensing:** Harriman's page states no license for its recordings (Weonix ships his `piezo.wav` as its default IR). Keep the IR slot **user-supplied only**; do not bundle third-party IRs.
  - **Guardrail:** Document / provide high-pass & windowing trim on loaded IRs so untreated small-room slapback echo (a known artifact Harriman flagged on his Dobro/banjo IRs) does not muddy dry synthesis.
  - **Optional small extra (Weonix "listeners"):** expose the existing stereo virtual-mic radiation weights as user-placed listener/mic positions.
- **Primary Files:** `src/core/acoustic_body.h`, `src/core/guitar_engine.h`, new `src/core/partitioned_convolver.h`, `src/plugin/clap_plugin.cpp`, `src/app/standalone_main.cpp`.
- **Status (2026-12-18): 2.1a implemented; 2.1b blocked (needs a measured mic response of a modelled instrument).** `src/core/partitioned_convolver.h`: zero-latency uniform-partitioned FFT convolver (direct-form head + FFT tail, `fft.h`), `BodyIrSlot` (main-thread load/condition/publish, lock-free hazard-pointer handoff, 20 ms crossfade on swap, re-prepare on rate change). `ir_design.h` + `physguitar_irtool`: regularized (Tikhonov) mic/piezo transfer-filter design, high-pass, slapback-trim window, normalization. `GuitarEngine::setBodyOutputMode(Modal | PiezoIr)` **replaces** modal radiation with the bridge-force "piezo" through the user IR (30 ms crossfade; never summed); electric instruments ignore it. Exposed as CLAP param `Body Output` (IR path kept in plugin state v3+, IR itself user-supplied, nothing bundled) and in the standalone tool row (Body toggle + "Load Body IR..."). Tests: `physguitar_dsp_tests` D1–D6, `test_clap_host` (IR state + Piezo+IR processing).

---

### 2.2 Variable String Count (4–12 Strings), Native Electric Bass, & True Fretless Mode
- **Priority:** High (highest musical & tab-playback range impact)
- **Current Gap:**
  - `constexpr int kNumStrings = 6;` is hardcoded in `src/core/guitar_types.h` and assumed across `GuitarEngine`, `AcousticBody`, `ElectricPath`, `PerformanceLayer`, and `TabCompiler`.
  - As documented in `README.md`, Guitar Pro bass, 7-string, and other non-6-string tracks are remapped by pitch onto 6 strings (with bass tracks shifted up an octave).
- **Improvement:**
  - Generalize `kNumStrings` to `constexpr int kMaxStrings = 12;` with an active `numStrings_` count (4–12) using fixed-capacity arrays (no audio-thread heap allocations).
  - **Electric Bass Presets (4- and 5-string):** Calibrated long-scale ($L = 0.8636\,\text{m}$ / 34") bass string sets (`.045–.105` / `.130`), higher action, and Precision/Jazz magnetic pickup geometries and RLC specs.
  - **Extended-Range & 12-String Guitars:** Native 7/8-string electric guitars and 12-string acoustic guitars (paired unison/octave courses sharing the coupled bridge so sympathetic chorus happens physically).
  - **Native Tab Playback:** Update `src/tab/tab_compiler.h` to play 4-, 5-, 7-, and 8-string Guitar Pro tracks on native string layouts without pitch remapping.
  - **Cost note:** the joint bridge solve is refactored every physics step; 12 strings grow it from $12\times 12$ to $24\times 24$ (~8× the Cholesky work at 88.2/96 kHz). Budget this together with §2.7 (e.g. exploit block structure / keep in-plane channels decoupled where the 6×6 reduction applies).
  - **Precedent:** the Weonix ICMC demo already offers up to 12 strings, fretted or fretless.
  - **True Fretless Mode:** Add a fretless instrument option that disables raised fret-crown bumps in `StringParams::barrierHeight()` (`src/core/guitar_types.h`) and stops strings continuously at arbitrary fractional fret positions by reusing the dual-anchor stopping machinery already built for `Bottleneck` in `src/core/articulation.h`, parameterized with soft flesh-pad stiffness/damping instead of glass/brass.
- **Primary Files:** `src/core/guitar_types.h`, `src/core/guitar_engine.h`, `src/core/acoustic_body.h`, `src/core/electric_path.h`, `src/core/articulation.h`, `src/core/performance_layer.h`, `src/tab/tab_compiler.h`.
- **Status (2026-12-18): implemented.** `kMaxStrings = 12` with a `StringLayout` (physical strings, courses of 1–2 strings, saddle positions); fixed-capacity arrays throughout, no audio-thread allocation. New instruments: Electric Bass 4/5 (34" scale, 0.045–0.105/0.130 set, Jazz pickups and circuit, lower/heavier structural bank, bass neck dead spots, per-string saddle setback for intonation: frets 3–17 within ~10 cents), 7/8-string electric (LP/PAF electronics), 12-string acoustic (octave/unison courses on the coupled bridge; the second string of a course is plucked 1.2 ms later, octave string first on downstrokes). The joint bridge solve is n×n (Schur, rigid in-plane bridge) or 2n×2n (H-bridge); Test 10 passivity holds for all layouts (`physguitar_feature_tests` F3b). Fretless: `setFretless()` removes crowns and stops with the bottleneck dual-anchor in `SlideMaterial::Flesh`. Native tab playback for 4/5/7/8-string tracks (`CompiledTab::nativeInstrument`). Keyswitches move to C-1 when the lowest string is below C2. Exposed in CLAP (Instrument 0–9, `Fretless`) and the standalone (10 instrument buttons, keys 1–9/0, N-row fretboard, F = fretless, tab-driven instrument switch). Measured cost on this machine (single core, % of real time at 48 kHz host): classical 20%, dreadnought + H-bridge 25%, Strat 24%, bass 4 28%, 7-string 30%, 8-string 33%, 12-string 46%, 12-string + H-bridge 64% (modal); FDTD is 10–20× slower than real time for every layout (see 2.7).

---

### 2.3 MIDI Strumming Engine & Chord Key-Mapping
- **Priority:** High (major DAW & keyboard playability improvement)
- **Current Gap:**
  - `PerformanceLayer::strumChord()` exists in `src/core/performance_layer.h`, and the standalone UI has 8 hardcoded chord pads (`kChords[8]` in `src/app/standalone_main.cpp`), but there is no MIDI strumming mode in `PerformanceLayer` or `src/plugin/clap_plugin.cpp`.
- **Improvement:**
  - Add a `PlayMode::Strum` mode in `PerformanceLayer` with a configurable keyboard split:
    - **Chord Detection / Voicing Zone:** Left-hand held MIDI notes are recognized and auto-voiced onto realistic playable guitar fingerings on the active strings (respecting hand position, inversions, and muted strings).
    - **Strum / Pick Trigger Zone:** Dedicated trigger keys perform downstroke strum, upstroke strum, palm-muted chuck, slow arpeggio, half-strum (bass or treble strings), and individual string picks, with note velocity modulating strum speed and pick accent.
    - **DAW Automation:** Expose strum speed (ms) and auto-alternation controls alongside existing play modes.
  - **Precedent:** the Weonix demo lists strumming and MIDI key-mapping among its features.
- **Primary Files:** `src/core/performance_layer.h`, `src/plugin/clap_plugin.cpp`, `src/app/standalone_main.cpp`.
- **Status (2026-12-18): implemented.** `PlayMode::Strum` (13th mode, keyswitch C1 / C0 on extended layouts): held notes outside the trigger octave are voiced by `chord_voicer.h` (playable fingerings over the active courses, inversions, muted strings); trigger keys from `Strum Trigger Key` (default C6) give down/up strum, chuck, arpeggio, bass/treble half-strums, and the octave above picks single strings; velocity sets strum speed and accent. CLAP params `Strum Speed (ms)`, `Strum Alternate`, `Strum Trigger Key`; standalone tool-row speed/alternate buttons, and the chord pads re-voice for non-6-course instruments. Tests: `physguitar_feature_tests` F1–F2, `test_clap_host`.

---

### 2.4 VST3 Plugin Build, Deep Customization Presets ("Guitar Builder"), & Standalone Parity
- **Priority:** Medium–High (distribution & usability)
- **Current Gap:**
  - `CMakeLists.txt` builds only headless **CLAP 1.2.2** (`PhysicalGuitar.clap`); many DAWs require **VST3** (and expect a visual UI).
  - Customization is limited to 18 fixed CLAP parameters (`src/plugin/clap_plugin.cpp`), and the standalone app omits several parameters already supported by the plugin (Whammy/MPE pitch-wheel mode, Vibrato Rate, Tremolo type, Slide Time, Finger Squeak, Fretboard Radius).
  - *Precedent:* the Weonix demo ships Standalone (Windows) + VST3 and exposes 240+ parameters.
  - *Doc discrepancy to fix:* `README.md` lists `Solver` among CLAP plugin parameters, but `kParamDefs` in `src/plugin/clap_plugin.cpp` does not currently expose it (the plugin always runs `ModalSav`).
- **Improvement:**
  - Add a **VST3 target** via `clap-wrapper` so `src/plugin/clap_plugin.cpp` remains the single plugin implementation while building both `.clap` and `.vst3`.
  - Introduce a **JSON Guitar Preset / Builder** configuration layer exposing deep physical parameters without bloating DAW automation lanes: per-string gauges/tunings, scale length, action & relief, pickup count/positions/aperture/angle/wiring, passive circuit component values ($L_p, R_p, C_p, C_{\text{cab}}$, pot tapers), body mode scaling / IR slot, fretless toggle, and solver choice (`ModalSav` vs. `FdtdSav`).
  - Bring the standalone app UI to full parameter parity with the CLAP plugin and resolve the `Solver` parameter / README mismatch.
- **Primary Files:** `CMakeLists.txt`, `src/plugin/clap_plugin.cpp`, `src/app/standalone_main.cpp`, `README.md`, new `src/core/guitar_preset.h`.
- **Status (2026-12-18): JSON Guitar Builder and parity implemented; VST3 not started.** `src/core/guitar_preset.h`: one JSON format (tolerant parser, unknown keys ignored, values clamped) for the instrument, per-course tuning, fretless, body output + IR path, electronics, technique settings and `BuildOverrides` (scale length, per-course gauge with tension recalibrated, action, nut, crown height, pickup positions/heights, coil L/R/C, pots, tone cap). The plugin loads presets through `clap.preset-load` (file locations; parameters set, build + tuning handed to the audio thread through a triple buffer) and stores the build in state v4 (v2/v3/legacy states still load). The standalone saves with Ctrl+S and loads with Ctrl+Shift+O or by dropping a `.json`. Examples in `presets/`. The plugin always runs the modal solver (FDTD is an offline reference, see 2.7); the README's `Solver` entry was corrected. **VST3:** needs `clap-wrapper` and the VST3 SDK, which have not been downloaded (needs the owner's go-ahead and a licence check); nothing else blocks it. Remaining parity gaps: tremolo, radius, slide time, squeak and wheel mode have no standalone control (presets carry them).
- **Status update (2026-12-22):** the standalone app now has every parameter the plugin has except the preset-only ones (palm distance, harmonic number / offset, fretboard radius, strum trigger key), and both have the new output stage (Line Out / amp / room). VST3 and LV2 are built from the same plugin code (`cmake/plugins.cmake`, checked sample by sample against the CLAP); still open: a plugin window and preset files in the VST3 / LV2.
- **Status update (2026-12-22, plugin window): implemented for CLAP and VST3** (`src/plugin/plugin_gui.cpp`, drawn with the look shared with the app in `src/ui/`). The preset-only parameters listed above are on its pages, and guitar setup files open and save from it. The LV2 still relies on the host's parameter list. The guitar build (strings, tuning, woods, pickups, circuit) is edited on its Strings and Build pages.

---

### 2.5 Real-Time Physical String Vibration & Contact Visualization
- **Priority:** Medium (UX & physical debugging value)
- **Current Gap:**
  - The standalone fretboard (`src/app/standalone_main.cpp`) renders each string as a static straight line whose color brightens with scalar `stringEnergyVis[s]`, paired with a mono output oscilloscope.
- **Improvement:**
  - Publish a lock-free ~60 Hz snapshot of the first 16–24 modal displacements `q[0..23]` (and saddle displacement `u`) per string from the audio thread (zero extra audio-thread math; tiny fixed-size double-buffered struct).
  - Reconstruct spatial transverse displacement $y(x)$ on the UI thread to draw **live vibrating strings** along the fretboard — visually revealing standing-wave harmonic nodes, fretted dead zones, and lateral bend deflection.
  - Add an optional **zoomed side-profile diagnostic view** displaying string displacement relative to raised fret crowns, stopping finger pad, harmonic touch, and pluck contact window to aid tuning action, buzz, and slap physics.
- **Primary Files:** `src/core/modal_sav_string.h`, `src/core/fdtd_sav_string.h`, `src/app/standalone_main.cpp`.
- **Status (2026-12-18): implemented.** `GuitarEngine::captureVis()` copies the first 24 modal amplitudes + saddle displacement per string (FDTD: 64 interpolated node displacements) into a `StringVisSnapshot` (`src/core/string_vis.h`) at ~60 Hz; `TripleBuffer` (`src/core/triple_buffer.h`) hands it to the UI wait-free. The standalone draws each course as a live vibrating string (in-plane polarization, auto-scaled per row) and, with P, a side profile of the most active string (vertical polarization against the fret crowns / fretless board, stopping position, stated vertical exaggeration). Tests: `physguitar_feature_tests` F4 (no torn reads; snapshot y(x) within 1.2% (modal, 24 modes) / 0.4% (FDTD) of the solver's own).

---

### 2.6 User-Tunable Action / Fretboard Slope & Multi-Fret Slap Contact
- **Priority:** Medium (expressive realism for slap, funk, and setup feel)
- **Current Gap:**
  - Action height (`actionAt12th`, `nutAction`) and fretboard slope are hardcoded per instrument preset in `src/core/guitar_types.h`.
  - During Slap/Pop, `StringArticulation::triggerPluck` (`src/core/articulation.h`) adds only a single extra barrier fret (`strikeFret_`) to `ModalSavString`'s candidate contact list, which can under-represent multi-fret clang near the end of the fingerboard.
- **Improvement:**
  - Expose an **Action / Fret Buzz** setup parameter that scales `actionAt12th` and `nutAction` and refreshes `fretB_` / `barrierB_`, allowing users to dial between clean high-action classical setup and low-action funk/rock buzz.
  - *Precedent:* the Weonix demo's slap animation notes that "the slope of the fretboard colliders are reduced" during slap — i.e. setup/slope is treated as a per-technique contact parameter.
  - Expand the Slap/Pop transient barrier candidate window in `ModalSavString` to include 2–3 upper frets (`strikeFret_ - 1`, `strikeFret_`, plus upper fingerboard fret) while the slap/pop strike window is active.
- **Primary Files:** `src/core/guitar_types.h`, `src/core/articulation.h`, `src/core/modal_sav_string.h`, `src/core/fdtd_sav_string.h`.
- **Status (2026-12-17, branch `roadmap/action-slap`): implemented.** `GuitarEngine::setActionScale` (x0.5–x2.0 of the preset nut + 12th-fret action, smoothstep glide so held notes do not click; CLAP param `Action`, standalone slider) refreshes modal `fretB_`, FDTD `barrierB_` (O(N) via a precomputed crown profile) and the articulation's `crownY_`, and re-syncs the SAV scalar. Slap/pop add a 3-fret strike window (`ArticulationFrame::strikeFrets`, separate from the hammer target); the modal contact set grew from 4 to 7 candidates. Tests: `test_techniques` T7b, T12. The Weonix-style per-technique slope reduction during slap is not modelled.

---

### 2.7 SIMD Lane-Packing & Block-Level Parallelism (`FdtdSavString` & >6 Strings)
- **Priority:** Medium (performance headroom for FDTD-SAV, 12-string, and hybrid IR)
- **Current Gap:**
  - All 6 strings advance serially on a single thread in `GuitarEngine::stepPhysicsTick`, and `FdtdSavString` (`src/core/fdtd_sav_string.h`) has no AVX2 SIMD vectorization (unlike `ModalSavString` via `src/core/simd_kernels.h`).
- **Architectural Note (Why Not Per-Sample Threading):**
  - Because `PhysicalGuitar` solves a **zero-lag joint bridge constraint at every physics step** (2× host rate; ~10.4 µs per step at 96 kHz), waking worker threads per sample would add synchronization latency that exceeds the per-string compute cost.
- **Improvement:**
  - Apply **SIMD node-reordering / lane-packing** to `FdtdSavString` (our own design; the Weonix pages say only "Accelerated with SIMD and multi-threading" and publish no equations or method — any specific attribution to the ICMC paper is unverified until the paper itself is located) — packing 4 spatial sub-blocks or 2 strings × 2 polarizations into `__m256d` AVX2 registers so stencil and Thomas-solver passes run vectorized on a single core with zero thread-sync overhead.
  - For 8–12 string modal setups, evaluate SoA lane-packing across strings sharing mode counts.
  - Reserve multi-threading for **block-level** workloads: partitioned FFT body IR convolution tails and multi-track offline rendering (`physguitar_render` / `physguitar_tabtool`).
- **Primary Files:** `src/core/fdtd_sav_string.h`, `src/core/simd_kernels.h`, `src/core/guitar_engine.h`, `src/core/partitioned_convolver.h`.
- **Status (2026-12-18): not started; measured baseline recorded.** FDTD-SAV runs at 10.7× real time (Strat) to ~20× (12-string), so it stays an offline/reference solver (`physguitar_render`, `physguitar_tabtool`); the plugin and app run modal. Modal costs 20–64% of one core (see 2.2), 12-string + H-bridge being the heaviest (24×24 Cholesky per physics step). Next step: profile FDTD (Thomas solve vs. stencil vs. contact passes) before lane-packing, and keep Test 10 passivity and the golden hashes as gates.

---

## 3. Suggested Implementation Order

| Phase | Item | Rationale |
| :---: | :--- | :--- |
| **1** | **#2.6 Action / Fretboard-Slope Setup & Multi-Fret Slap Contact** | Small, self-contained physics polish with big expressive payoff (buzz, slap, pop); no external data needed. |
| **2** | **#2.1a Partitioned Convolver + User mic/piezo IR Slot (bridge-force mode)** | Infrastructure and user-supplied IR path; replaces (never sums with) modal radiation. Independent of measurements. |
| **3** | **#2.3 MIDI Strumming Mode** | Unlocks natural rhythm guitar performance in DAWs and live MIDI controllers. |
| **4** | **#2.2 Variable String Count (4–12), Bass Presets & Fretless Mode** | Opens electric bass, 7/8/12-string, fretless, and native non-6-string Guitar Pro tab playback. |
| **5** | **#2.5 Live Physical String Vibration UI** | Low-risk visual upgrade showcasing the physical solver in real time. |
| **6** | **#2.4 VST3 (`clap-wrapper`), JSON Guitar Builder & Standalone Parity** | Broadens DAW compatibility and exposes deep physical customization cleanly. |
| **7** | **#2.7 `FdtdSavString` AVX2 Lane-Packing & Block-Level Threading** | Scales real-time CPU headroom cleanly once 8–12 strings and partitioned IR convolution are active. |
| **8** | **#2.1b Deconvolved HF Radiation Residual** | Blocked on a measured mic response of a modeled instrument; schedule after a measurement step, or drop. |
