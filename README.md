# PhysicalGuitar

First-principles real-time physical-modeling guitar simulator in **C++20 (AVX2 FMA)** — covering **Classical Nylon (Spruce & Cedar)**, **Steel-String Acoustic Dreadnought**, and **Clean Solid-Body Electric (Stratocaster Single-Coil & Les Paul PAF Humbucker)** guitars.

Built from the governing equations and peer-reviewed reference papers documented in [`guitar_physics_research.md`](guitar_physics_research.md) and [`docs/discrete_math_spec.md`](docs/discrete_math_spec.md).

---

## Architecture Highlights

- **2× Internal Oversampled 6-String Physical Core (96 kHz internal / 48 kHz host):**
  - Dual-polarization stiff nonlinear strings (`ModalSavString` primary real-time AVX2 engine + `FdtdSavString` reference solver) using Split-Potential Scalar Auxiliary Variable (SAV) integration (Bilbao, Ducceschi & Zama 2022, `arXiv:2206.12391v2`).
  - Exact Euler–Bernoulli inharmonicity $f_n = n f_0 \sqrt{1 + B n^2}$ with Verlet pre-warping (<0.2 cents error up to partial #15) and exact 3-parameter physical Woodhouse/Valette per-mode string damping.
  - Exact $(EA - T_0)$ Kirchhoff–Carrier tension modulation, unilateral Hunt–Crossley fret-buzz collisions, exact $2\times 2$ SPD Woodbury implicit fretting/finger-pad clamping, live pitch bends (up to +4 semitones), hammer-ons/pull-offs, palm muting, and biomechanical stick-slip plectrum/fingertip plucking.
  - **Strictly passive zero-lag $12\times 12$ joint bridge coupling** (port-Hamiltonian bridge port + cached Cholesky solve + saddle break-angle forcing $\Delta T(t)\sin\psi$), producing natural sympathetic resonance and polarization two-stage decay.
- **Path A — Acoustic & Classical Body:**
  - Christensen & Vistisen (1980) 3-DOF coupled low-frequency triplet ($A_0$ Helmholtz soundhole + $T(1,1)$ top plate + $B(1,1)$ back plate, strictly SPD stiffness matrix).
  - 60-mode orthotropic body bank calibrated to Friederich #694 measurements (Debut & Antunes 2020) and Brémaud (2012) tonewood constants (European Spruce, Western Red Cedar, Sitka Spruce Dreadnought), with separate vertical/horizontal bridge admittances and stereo virtual microphones.
- **Path B — Clean Solid-Body Electric:**
  - 10-mode neck/body structural traps for realistic sustain curves and neck dead spots.
  - Nonlinear Faraday magnetic pickups (Horton & Moore 2009 / Paiva et al. 2012) with spatial aperture, dual-coil humbucker comb filtering, 5-way selector, asymmetric vertical & symmetric horizontal flux saturation.
  - $4\times 4$ Zero-Delay-Feedback (ZDF) trapezoidal passive guitar electronics (coil $L_p, R_p, C_p$, 250k/500k Volume & Tone pots, 22 nF tone cap, 450 pF cable cap, 1 MΩ amp load).

---

## Build & Run (Windows MSVC C++20 + CMake + Ninja)

```powershell
# From a VS Developer Prompt (or after calling vcvars64.bat):
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

### Deliverables in `build/`
- **`build/PhysicalGuitarApp.exe`** — Real-time standalone Windows desktop simulator (low-latency WASAPI stereo audio + WinMM USB MIDI input + interactive 6-string × 15-fret clickable/strummable fretboard, chord pads, live oscilloscope, CPU meter).
- **`build/PhysicalGuitar.clap`** — Real-time **CLAP 1.2.2** DAW instrument plugin (copy to `C:\Program Files\Common Files\CLAP\` and scan in REAPER, Bitwig, FL Studio, Studio One, etc.).
- **`build/physguitar_tests.exe`** — Automated physical verification & real-time CPU benchmark suite (energy conservation, FFT pitch/inharmonicity, fret buzz + 4-semitone bend sweep, Christensen–Vistisen SPD & modes, sympathetic resonance, RLC circuit & pickup nonlinearity, multi-chord stability audit).
- **`build/test_clap_host.exe`** — End-to-end CLAP host loader & audio verification test for `PhysicalGuitar.clap`.
- **`build/physguitar_render.exe`** — Offline 24-bit stereo WAV showcase renderer (writes 6 demos into `renders/`).

### Rendered Audio Demos (`renders/`)
1. `renders/01_classical_spruce_arpeggio.wav` — European Spruce classical nylon arpeggio
2. `renders/02_classical_cedar_warm.wav` — Western Red Cedar classical nylon arpeggio
3. `renders/03_acoustic_dreadnought_strum.wav` — Sitka Spruce steel-string dreadnought strumming
4. `renders/04_electric_strat_neck_clean.wav` — Clean Strat neck single-coil chord + hammer-on + 2-semitone bend & vibrato
5. `renders/05_electric_strat_pos4_quack.wav` — Clean Strat Pos. 4 (Mid+Neck parallel comb-filtered "quack")
6. `renders/06_electric_lespaul_paf_jazz.wav` — Clean Les Paul PAF neck humbucker jazz chord-melody
