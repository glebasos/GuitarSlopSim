# PhysicalGuitar — Session Handoff

**Date:** 2026-12-17  
**Workspace:** `E:\Projects\Antigravity\PhysicalGuitar`  
**Branch:** `main`  
**Rule:** Keep all project records, docs, downloaded papers, prototypes, and source code inside `E:\Projects\Antigravity\PhysicalGuitar`. Follow `AGENTS.md` (no AI attribution in commits or metadata).

---

## 1. Completed in This Session

### Literature Review (`docs/papers_literature_review.md`)
- Reviewed all **19 newly added PDFs** in `papers/` (**17 unique works**, ~1,350 pages total) and removed 2 duplicates (`papers/01_paper.pdf` = exact copy of `On_the_Audibility_of_Electric_Guitar_Tonewood.pdf`; `papers/Misura_Ita_070222.pdf` = Italian edition of `Measuring_Eng_060222.pdf`).
- Key references synthesized: Perry (2015 Cardiff PhD, 3D spherical sound radiation), Wright (1996 Cardiff PhD, coupled modal synthesis & psychoacoustics), Jansson & Meyer (1983 KMA #38, 19 tonal quality criteria), Lähdevaara (2014, 628 pp., electric guitars & electronics), Carruth (*String Theory*), Christensen & Vistisen (1980), Firth (1977), Richardson (2010), Nicoletti (2021, 2022), Jasiński et al. (2021), Ryniewicz et al. (2024), Perov et al. (2016), Koharudin et al. (2023), Tangmongkollert (2025), Kim et al. (2024), Davis et al. (2020).

### P0/P1 Physics Upgrades Implemented & Verified
1. **4-Component Multipole Radiation & 3D Virtual Mics (`src/core/acoustic_body.h`)**
   - Replaced scalar `radL/radR` and the rising `pow(f/400, 0.35)` heuristic with exact $(G_{00}, G_{1x}, G_{1y}, G_{1z})$ per mode projected onto configurable 3D virtual microphones (`setVirtualMics(leftPos, rightPos)` in Perry coordinates: `+x` front, `+y` treble, `+z` neck).
   - Combines monopole + near-field reactive dipole ($\ddot{q}/r$) and far-field radiative dipole ($\dddot{q}/c$ via bilinear differentiator bandlimited at $f_d = 1200\text{ Hz}$, physical $kd \sim 2$ diffraction cutoff).
   - Analytically inverted Perry's (2015) modal radiation efficiency $\eta = (\Pi_S + \Pi_D)/P$ across all modes ($T(2,1) = 0.07$, $T(1,2)_2 = 0.88$, 600–2000 Hz mean $= 0.057$, 1500–2000 Hz mean $= 0.025$) and preserved Wright's (1996) signed $G_{00}$ polarities ($\sum G_{00}/m = +0.490\text{ m}^2/\text{kg}$).
2. **LF Triplet Coupling/Radiation Decoupling & 3D Offsets (`src/core/acoustic_body.h`)**
   - Separated cavity-coupling areas (`sP, sH, sB`, preserving exact SPD $K_{\text{LF}}$ and Debut & Antunes Table I driving-point mobility) from far-field radiation areas (`radSP, radSH, radSB`, Wright Ch. 5.5).
   - Added 3D displaced-source dipole moments (`dxBaffle`, `dzHole`) reproducing Perry's front/back $x$-dipole and Weinreich's sound-hole sum-rule $z$-dipole.
3. **Calibrated Steel-String Dreadnought (`src/core/acoustic_body.h`)**
   - Tuned SPD LF triplet to `95.7 / 177.9 / 213.3 Hz` (detuned `41.5¢ / 32.6¢ / 46.8¢` away from 12-TET semitones per Meyer/Nicoletti, $Q_1 \approx 15.8$, non-octave $f_2/f_1 = 1.86$, $+3.14\text{ st}$ active back), $2.2\times$ stiffer upper-mode mass scale, and ~300 Hz monopole-to-dipole crossover.
4. **Saddle-Height Bridge-Rocking Torque & Carruth Longitudinal Calibration (`src/core/guitar_types.h`, `src/core/guitar_engine.h`)**
   - Added `saddleHeightM` and longitudinal bridge-rocking torque (`fRockTotal = sum deltaT * (saddleHeightM / 0.030)`) driving acoustic $T(1,2)$ modes (stronger on classical, suppressed on X-braced dreadnought; gated under `enableBreakAngle_` to preserve exact Test 10 passivity).
   - Calibrated classical nylon and wound acoustic steel `axialStiffness` (`EA`) to Carruth's rosined-rag measurements (`maxLongErr = 2.40%` across all 12 strings).
5. **ElectricPath ZDF Electronics & Pickup Enhancements (`src/core/electric_path.h`, `src/core/guitar_engine.h`)**
   - Generalized the 4×4 ZDF $E$ matrix for optional treble-bleed capacitance `Cbleed` across $R_{\text{top}}$ (`setTrebleBleedPf`), switchable amp input load (`setAmpInputOhms`, Hi $1\text{ M}\Omega$ / Lo $68\text{ k}\Omega$), and parallel eddy-current coil damping (`setEddyLossOhms`, enabled at $280\text{ k}\Omega$ on covered PAF humbuckers).
   - Added static lateral pole offset (`setPoleOffsetY`) and wood-calibrated solid-body damping scaling (Strat ash/alder vs. Les Paul mahogany/walnut per Ryniewicz et al. 2024).
6. **Verification (`tests/test_physics.cpp`)**
   - Added **Tests 13–16** covering Perry $\eta(f)$ & Wright $\sum G_{00}/m$, 3D directivity ($T(2,1)$ side/front $= 5.51\times$, $T(1,1)_2$ front/rear $= 1.37\times$), calibrated dreadnought triplet, ZDF treble bleed (`+9.58 dB` at 4 kHz) / Lo 68k jack (`-6.89 dB`) / 1 mm pole offset, Carruth longitudinal pitches, and Tangmongkollert's B3→E2 3rd-harmonic sympathetic resonance.
   - **All 16/16 tests in `physguitar_tests.exe` PASS** (`24.6%` acoustic / `28.0%` electric of 1 CPU core; `maxRelInc = 0.000e+00` passivity).

---

## 2. Hard Invariants (Do Not Regress)

1. **Christensen–Vistisen SPD Sign Convention:** `+S_p * Delta_p` on RHS (`K_LF` strictly SPD; Test 4 driving-point mobility within 1.5 Hz and 10% of D&A Table I modes 1, 2, 4).
2. **Zero-Lag Joint Bridge Coupling:** Always solve string–body constraint jointly at step $n$ (never add a 1-sample lag or replace coupled bridge with open-loop IR convolution).
3. **Exact Passivity with Break-Angle Forcing Off:** Both `fBreak` and `fRockTotal` must stay gated by `enableBreakAngle_` (`Test 10: maxRelInc < 1e-12`).
4. **Allocation-Free Audio Thread:** All per-sample updates and mic/circuit updates must remain allocation-free on the audio thread.
5. **Windows Stack Budget in Tests:** Keep `GuitarEngine` / `AcousticBody` instances in helper functions or `std::unique_ptr` in `tests/test_physics.cpp` to stay safely below Windows' default 1 MB stack limit.

---

## 3. Working-Tree Note (Pre-Existing Uncommitted WIP Left Untouched)

The local working tree contains pre-existing uncommitted changes for an **Action Scale (`setActionScale`)** feature (`README.md`, `src/app/standalone_main.cpp`, `src/core/articulation.h`, `src/core/fdtd_sav_string.h`, `src/core/modal_sav_string.h`, `src/core/guitar_engine.h` action hunks, `src/plugin/clap_plugin.cpp`, `tests/test_techniques.cpp`). Those changes were **intentionally not committed** to `main` because two tests currently fail on that WIP:
- `test_clap_host.exe`: expects `18` CLAP params / v2 state size, while `clap_plugin.cpp` added a 19th param (`Action`).
- `physguitar_technique_tests.exe` `[T12]`: fretted rest contact & mid-sustain action-change energy checks fail.
- Also note `build/PhysicalGuitarApp.exe` was locked/running during the last build (`LNK1104`); close it before rebuilding `PhysicalGuitarApp`.

---

## 4. Prioritized Next-Session Improvements

### Priority 1 — Finish & Stabilize Uncommitted `setActionScale` WIP (or Branch It)
1. Debug `[T12]` in `tests/test_techniques.cpp` (why fretted strings at rest on `0.5x` action touch upper frets and why mid-sustain barrier shifts inject energy into the SAV contact potential—likely needs smooth ramping of barrier height or updating the SAV state consistently on action change).
2. Update `tests/test_clap_host.cpp` (and state v3 migration) to match the 19th CLAP parameter, then verify `test_clap_host.exe` and `physguitar_technique_tests.exe` pass 100%.
3. Close any open `PhysicalGuitarApp.exe` and verify a clean full `cmake --build build`.

### Priority 2 — Expose New Physics Controls in UI, CLAP Plugin & Audio Demos
1. **3D Virtual Mic Presets** (`GuitarEngine::setVirtualMics`): expose presets in standalone UI & CLAP plugin (e.g., *Studio Stereo 12th+Bridge*, *Close Soundhole*, *Audience 1 m*, *Player Perspective*, *Wide XY/Spaced*) — zero extra audio CPU cost!
2. **Electric Electronics Controls**: expose *Treble Bleed* (0 / 470 / 680 / 1000 pF), *Amp Input* (Hi $1\text{ M}\Omega$ / Lo $68\text{ k}\Omega$), *Cable Capacitance* (pF), and *Pole Offset / Cover Eddy Loss* in the Electric tab / JSON Guitar Builder preset.
3. **Re-render Demo WAVs** (`tools/render_demos.cpp` -> `renders/`) and run A/B listening checks on Classical Spruce, Classical Cedar, Calibrated Dreadnought, Strat, and Les Paul PAF.

### Priority 3 — Remaining Physics & Roadmap Upgrades (from `docs/papers_literature_review.md` & `docs/improvements_roadmap.md`)
1. **P2 Physics Upgrades (`docs/papers_literature_review.md` §4):**
   - **Per-mode horizontal energy-sink coupling** on symmetric dipole modes ($T(2,1), T(1,2)_1, T(2,2)$) with a toggleable `horizontalRocking` option (verify CPU cost vs. 6×6 fast path).
   - **Electric neck mobility / true fret dead spots** (Fleischer & Zwicker; Paté et al. 2014): add lightweight 1-DOF modal admittance at the stopping fret for electric guitars & basses (fixes the long-standing bridge-only electric structural limitation).
   - **Additional Verification Tests (`tests/test_physics.cpp`):**
     - Perov et al. (2016) Table I pickup harmonic ratios & spatial nulling check.
     - Lähdevaara (2014) Table 3.1 exact horizontal even-harmonic ratios ($f_4/f_2, f_6/f_2$ at 0.1–3.1 mm) and steel hard-pluck pitch glide (+25–40¢ at 7 mm).
     - Meyer (1983) 19-criteria 1/3-octave spectral balance check ($\Delta L_{1000} \le 6\text{ dB}$ over 6-direction averaged virtual mics).
2. **Roadmap High-Impact Features (`docs/improvements_roadmap.md`):**
   - **§2.1 Hybrid Acoustic Body:** Zero-latency partitioned FFT convolver for optional user-loaded regularized mic/piezo transfer filters (replacing modal radiation, never summed with it).
   - **§2.2 Variable String Count (4–12 Strings), Native Electric Bass & Fretless Mode:** Generalize `kNumStrings` to `kMaxStrings = 12` (fixed-capacity, allocation-free) for 4/5-string bass (with Carruth's antinode-bridge dead-spot/intonation behavior), 7/8-string electric, and 12-string acoustic.
   - **§2.3 MIDI Strumming Engine & Chord Key-Mapping** (`PlayMode::Strum` in `PerformanceLayer`).
   - **§2.4 VST3 Build (`clap-wrapper`) & JSON Guitar Builder Presets** + Standalone/CLAP parameter parity.
   - **§2.5 Real-Time Vibrating String & Fret-Profile Visualizer** (lock-free modal snapshot at ~60 Hz).

---

## 5. Build & Test Commands (Windows / MSVC)

```powershell
# Full build (load MSVC environment first)
cmd /c "call E:\Soft\VS26\VC\Auxiliary\Build\vcvars64.bat >nul && cmake --build build"

# Verification suites
.\build\physguitar_tests.exe
.\build\physguitar_tab_tests.exe
.\build\physguitar_technique_tests.exe
.\build\test_clap_host.exe
.\build\test_audio_output.exe
```
