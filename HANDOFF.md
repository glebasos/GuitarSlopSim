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

### P0/P1/P2 Physics Upgrades & UI/CLAP Exposure Implemented & Verified
1. **4-Component Multipole Radiation & 3D Virtual Mics (`src/core/acoustic_body.h`)**
   - Replaced scalar `radL/radR` and the rising `pow(f/400, 0.35)` heuristic with exact $(G_{00}, G_{1x}, G_{1y}, G_{1z})$ per mode projected onto configurable 3D virtual microphones (`setVirtualMics(leftPos, rightPos)` and 5 named `VirtualMicPreset` configurations: *Studio 12+Br*, *Close Hole*, *Audience 1m*, *Player POV*, *Wide Spaced* in Perry coordinates: `+x` front, `+y` treble, `+z` neck).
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
5. **Per-Mode Horizontal Dipole Energy-Sink Coupling (`src/core/acoustic_body.h`, `src/core/guitar_engine.h`)**
   - Coupled symmetric/cross-dipole body modes ($T(2,1)$ 229.9 Hz, anti-phase $T(1,2)_1$ 368 Hz, $T(2,2)$ 544.2 Hz, $T(4,1)$ 613.9 Hz, $T(3,2)$ 669.8 Hz) in-plane under toggleable `setHorizontalBridgeCoupling(bool)` (off by default to keep exact D&A Eq. 21b rigid-H 6×6 fast path; on activates 12×12 solve at ~29.1% CPU vs 24.1% 6×6).
   - Reproduces Perry's in-plane cross-admittance ($Y_{xy}/Y_{xx} = 0.83$ at $T(2,1)$ and $0.84$ at $T(2,2)$) and Wright Ch. 6.3.3 vertical-to-horizontal cross-polarization energy transfer with exact discrete passivity (`maxRelInc = 0.000e+00`).
6. **ElectricPath ZDF Electronics, Pickups & Passive Stopping-Fret Neck Mobility (`src/core/electric_path.h`, `src/core/modal_sav_string.h`, `src/core/guitar_engine.h`)**
   - Generalized the 4×4 ZDF $E$ matrix for optional treble-bleed capacitance `Cbleed` across $R_{\text{top}}$ (`setTrebleBleedPf`), switchable amp input load (`setAmpInputOhms`, Hi $1\text{ M}\Omega$ / Lo $68\text{ k}\Omega$), cable capacitance (`setCableCapPf`), and parallel eddy-current coil damping (`setEddyLossOhms`, enabled at $280\text{ k}\Omega$ on covered PAF humbuckers).
   - Added static lateral pole offset (`setPoleOffsetY`) and wood-calibrated solid-body damping scaling (Strat ash/alder vs. Les Paul mahogany/walnut per Ryniewicz et al. 2024).
   - Implemented an allocation-free, exact-passive 3-mode cantilevered neck flexural admittance (`NeckMobilitySpec`) coupled via exact Schur complement at the speaking fret (`ModalSavString::setNeckMobility`, `GuitarEngine::setNeckDeadSpotsEnabled`), reproducing Fleischer & Zwicker / Paté et al. electric guitar fret dead spots (e.g., Strat G3 fret 7 D4 vs. live fret 12) with exact fretted passivity (`maxRelInc = 0.000e+00`).
7. **Standalone UI & CLAP Plugin Exposure (`src/app/standalone_main.cpp`, `src/plugin/clap_plugin.cpp`, `tests/test_clap_host.cpp`)**
   - Exposed all 5 3D Virtual Mic Presets (context-aware row 2 on acoustic instruments), H-Bridge 6×6/12×12 toggle, Treble Bleed (`Off / 470 / 680 / 1000 pF`), Amp Input (`Hi 1M / Lo 68k`), Cable Cap (`250–1000 pF`), Pole Offset (`0–1.5 mm`), and Neck Dead Spots (`On/Off`) in the standalone app and as CLAP parameters `18–24` (`kNumParams = 25`).
   - Re-rendered demo WAVs in `renders/` via `physguitar_render.exe`.
8. **Verification (`tests/test_physics.cpp`, `tests/test_clap_host.cpp`)**
   - Added **Tests 13–20** covering Perry $\eta(f)$ & Wright $\sum G_{00}/m$, 3D directivity, calibrated dreadnought triplet, ZDF treble bleed / Lo 68k / pole offset, Carruth longitudinal pitches, Tangmongkollert B3→E2 sympathy, Perov Table I ratios (`V3/V1 = 0.407` vs `0.416` theory) & 13th-harmonic spatial null (`-38.0 dB`), Lähdevaara Table 3.1 horizontal distortion sweep & steel vs. nylon pitch glide (`+51.9¢` vs `+9.7¢`), Meyer 6-direction 1/3-octave $\Delta L_{1000}$ (`-3.35 dB` classical / `-1.47 dB` dreadnought, both $\le 6\text{ dB}$), horizontal dipole coupling, and electric neck dead-spot decay + fretted passivity.
   - **All 20/20 tests in `physguitar_tests.exe` PASS** (`25.1%` acoustic / `28.9%` electric of 1 CPU core; `maxRelInc = 0.000e+00`), **all CLAP host checks (`test_clap_host.exe`) PASS**, `physguitar_technique_tests.exe` PASS, `physguitar_tab_tests.exe` PASS, and `test_audio_output.exe` PASS.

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

### Priority 1 — Roadmap High-Impact Features (`docs/improvements_roadmap.md`)
1. **§2.1 Hybrid Acoustic Body:** Zero-latency partitioned FFT convolver for optional user-loaded regularized mic/piezo transfer filters (replacing modal radiation, never summed with it).
2. **§2.2 Variable String Count (4–12 Strings), Native Electric Bass & Fretless Mode:** Generalize `kNumStrings` to `kMaxStrings = 12` (fixed-capacity, allocation-free) for 4/5-string bass (with Carruth's antinode-bridge dead-spot/intonation behavior), 7/8-string electric, and 12-string acoustic.
3. **§2.3 MIDI Strumming Engine & Chord Key-Mapping** (`PlayMode::Strum` in `PerformanceLayer`).
4. **§2.4 VST3 Build (`clap-wrapper`) & JSON Guitar Builder Presets** + Standalone/CLAP parameter parity.
5. **§2.5 Real-Time Vibrating String & Fret-Profile Visualizer** (lock-free modal snapshot at ~60 Hz).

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
