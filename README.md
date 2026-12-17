# PhysicalGuitar

First-principles real-time physical-modeling guitar simulator in **C++20 (AVX2 FMA)** — covering **Classical Nylon (Spruce & Cedar)**, **Steel-String Acoustic Dreadnought**, and **Clean Solid-Body Electric (Stratocaster Single-Coil & Les Paul PAF Humbucker)** guitars.

Built from the governing equations and peer-reviewed reference papers documented in [`guitar_physics_research.md`](guitar_physics_research.md) and [`docs/discrete_math_spec.md`](docs/discrete_math_spec.md).

---

## Architecture Highlights

- **2× Internal Oversampled 6-String Physical Core (96 kHz internal / 48 kHz host):**
  - Dual-polarization stiff nonlinear strings (`ModalSavString` primary real-time AVX2 engine + `FdtdSavString` reference solver) using Split-Potential Scalar Auxiliary Variable (SAV) integration (Bilbao, Ducceschi & Zama 2022, `arXiv:2206.12391v2`).
  - Exact Euler–Bernoulli inharmonicity $f_n = n f_0 \sqrt{1 + B n^2}$ with Verlet pre-warping (<0.2 cents error up to partial #15) and exact 3-parameter physical Woodhouse/Valette per-mode string damping.
  - Modal basis: exact hinged stiff-string modes plus a bridge "ramp" coordinate (bordered mass matrix), sized by the Debut & Antunes (2020) 10 kHz criterion. The pinned-free basis of D&A Eq. 19 was deliberately not used: with a truncated basis it makes the constrained string 3–12 cents sharp (see `docs/discrete_math_spec.md` §4.4).
  - $(EA - T_0)$ Kirchhoff–Carrier tension modulation (D&A use $EA$; the difference is <2% for these strings), unilateral Hunt–Crossley fret-buzz collisions, D&A Fig. 12 stopping finger (fret spring $k_{F1}=10^6$ N/m, $c_{F1}=1$ Ns/m; pad $10^4$ N/m, 10 Ns/m) as centered implicit springs with a static (residual-flexibility) correction for modal truncation, pitch bends (up to +4 semitones), hammer-ons/pull-offs, palm muting, stick-slip plectrum/fingertip plucking.
  - **Zero-lag joint bridge solve:** the kinematic constraint $Y_s(x_b)=Y_b(r_s)$ (D&A Eq. 21a) is solved for all 6 strings at every step with each string's exact $2\times 2$ saddle mobility (including the SAV cross-polarization term). The coupling does no net work; the coupled string+body energy is verified non-increasing (Test 10). With the default rigid in-plane saddle (D&A Eq. 21b) the acoustic solve reduces to $6\times 6$; the electric structural bank has in-plane entries, so it stays $12\times 12$.
  - Optional saddle break-angle forcing $\Delta T\sin\psi$ on the vertical body channel. It is an **open-loop body load** (no reaction in the string's tension potential), so it is *not* energy-conserving and is excluded from the passivity test.
- **Path A — Acoustic & Classical Body:**
  - Christensen & Vistisen (1980) 3-DOF coupled low-frequency triplet ($A_0$ Helmholtz soundhole + $T(1,1)$ top plate + $B(1,1)$ back plate, strictly SPD stiffness matrix).
  - Classical bodies: the LF triplet is fitted exactly to D&A Table I modes 1, 2 and 4 (89.4, 182.6, 310.2 Hz: frequency, damping and modal mass), so its third mode *is* the measured 310 Hz mode; modes 3 and 5–10 use the Table I frequencies, damping and modal masses with mode shapes read from D&A Fig. 3 (normalized to max $|\phi|=1$; the 848 Hz shape is not published and is assumed uniform). Above ~900 Hz, 47 statistical modes are a **model choice**, not measured. Radiation is proportional to modal volume acceleration (stereo virtual mics).
  - Cedar is a scaled variant (mass 0.84×, frequency 0.94×, damping 0.78×): Brémaud (2012) supports the direction of these changes qualitatively but gives no cedar numbers for this. The dreadnought (Sitka) body is hand-set, not calibrated to measurements.
  - The horizontal (in-plane) saddle is rigid by default (D&A Eq. 21b); the in-plane "rocking" bank is optional and unsourced.
- **Path B — Clean Solid-Body Electric:**
  - 10-mode solid-body/neck structural bank coupled **at the bridge** (hand-set, not from the papers). Neck dead spots (Fleischer & Zwicker) arise from neck mobility at the *fret*, which is not modelled, so this bank does not reproduce them.
  - Nonlinear Faraday magnetic pickups (Horton & Moore 2009 / Paiva et al. 2012) with spatial aperture, dual-coil humbucker comb filtering, 5-way selector, asymmetric vertical & symmetric horizontal flux saturation.
  - $4\times 4$ Zero-Delay-Feedback (ZDF) trapezoidal passive guitar electronics (coil $L_p, R_p, C_p$, 250k/500k Volume & Tone pots, 22 nF tone cap, 450 pF cable cap, 1 MΩ amp load).

---

## Expressive Techniques

All techniques act on the strings physically (point operators on the solvers, see [`docs/expressive_techniques_research.md`](docs/expressive_techniques_research.md)); nothing is sample-based.

- **Legato:** hammer-ons (1-DOF finger impact onto the fret), pull-offs (lateral fingertip hook + release at the higher fret), two-hand tapping.
- **Bends & vibrato:** quasi-static tension from bend semitones, Grimes (2014) lateral displacement, fretboard-radius choke-out, pole-piece offset on magnetic pickups (slight level dip, broken horizontal-flux symmetry), transverse (steel) or axial (nylon) vibrato.
- **Tremolo bridge:** hardtail / decked / floating 1-DOF bridge; a bend detunes the other strings on a floating trem, whammy dives and flutter.
- **Harmonics:** natural, artificial, pinch and tapped (rank-2 finger-width touch, impedance-matched).
- **Slides:** fretted slides and glass/brass bottleneck with wound-string friction squeak.
- **Muting & percussion:** left-hand dead notes, palm mute with variable distance, slap/pop, body taps (bridge, lower bout, golpe).

### Play modes (keyswitches, `Play Mode` parameter, standalone F1–F12)

| Keyswitch (MIDI note) | F-key | Mode | Keyswitch | F-key | Mode |
|---|---|---|---|---|---|
| 12 (C0) | F1 | Normal | 18 | F7 | Tapped Harmonic |
| 13 | F2 | Legato (overlapping notes → hammer/pull) | 19 | F8 | Fretted Slide |
| 14 | F3 | Tapping | 20 | F9 | Bottleneck |
| 15 | F4 | Natural Harmonic | 21 | F10 | Dead Note |
| 16 | F5 | Artificial Harmonic | 22 | F11 | Slap/Pop |
| 17 | F6 | Pinch Harmonic | 23 | F12 | Body Tap |

Harmonic modes map the played note onto the nearest harmonic (+12, +19, +24, +28, +31, +34 semitones for q = 2…7).

### MIDI / CLAP mapping

| Input | Effect |
|---|---|
| Pitch wheel | `Pitch Wheel` parameter: **Lead** (bends the latest string), **Whammy** (wheel down dives the tremolo; falls back to Lead on a hardtail), **MPE** (per-channel bends on member channels, ±48 st default, RPN 0 sets the range) |
| CC1 (mod wheel) | Vibrato amount (0.5 st transverse / 0.3 st axial at full), rate from `Vibrato Rate` |
| CC2 | Palm mute |
| CC11 | Palm distance from the saddle (10–45 mm) |
| CC64 | Sustain (release on pedal-up) |
| CC74 | Tone (plugin only, non-MPE) |
| Channel / poly aftertouch | Fretting-pressure pitch pull (per member channel in MPE, else the latest string; poly pressure per key) |
| CC120 / CC123 | All notes off |
| CLAP note expressions | Tuning (per-note bend), Vibrato, Pressure |

The standalone app routes the same MIDI messages but always uses the **Lead** wheel mode (no Whammy/MPE selector) and has no Vibrato Rate control (5.5 Hz); those are plugin parameters.

Plugin parameters (CLAP, state v2; older 64-byte states still load): Instrument, Solver, Pickup, Volume, Tone, Pick Position, Palm Mute, Pluck Style (Stiff/Medium/Nail/Flesh/Slap/Pop), Play Mode, Palm Distance, Harmonic Number, Harmonic Offset, Slide Time, Finger Squeak, Tremolo Bridge, Fretboard Radius, Pitch Wheel, Vibrato Rate, Action (x0.5–x2.0 of the preset's nut and 12th-fret string height; low = buzzy funk/rock setup, high = clean; changes glide smoothly (about 1 x/s) so a held note does not click; also a slider in the standalone app).

---

## Guitar Pro Tab Player

The standalone app plays Guitar Pro tablature through the physical engine (`src/tab/`, header-only):

- **Formats** (detected from the file's leading bytes, not its extension): GP3 / GP4 / GP5 binary, GP6 `.gpx` (BCFZ bit-packed LZ → BCFS sector filesystem → `score.gpif`), GP7/8 `.gp` (ZIP + built-in DEFLATE → `Content/score.gpif`).
- **Timing**: repeats with play counts, alternate endings, tempo changes (mix tables / tempo automations), tuplets, dots, grace notes, multiple voices.
- **Techniques mapped to the engine**: ties (no re-attack), hammer-ons / pull-offs, legato and shift slides, slide in/out, bend and whammy curves, vibrato, palm mute, dead notes, let ring, staccato, natural / artificial / pinch / tapped harmonics, tapping, slap / pop, trills, tremolo picking, strums with pick direction, ghost / accented dynamics.
- **Tunings**: a 6-string track within −7…+4 semitones of standard retunes the engine's strings (tension recalibrated); capo is applied as a stopped fret. Basses, 7-strings and other layouts are re-placed by pitch onto the 6 strings (bass up an octave).
- **App controls**: *Open Tab…* / Ctrl+O / drag-and-drop / a file path on the command line; Enter = play/pause, Home = stop, PgUp/PgDn or `<` `>` = track, click the tab staff to jump to a bar, mouse wheel over it to step bars, *Tab Speed* 25–150 %. The instrument, pluck style, pick position and palm-mute controls apply while a tab plays, and the fretboard follows the tab.
- **`build/physguitar_tabtool.exe`**: `scan <dir>` (parse check of every file), `info <file>` (tracks, tunings, technique counts), `dump <file> [track] [n]` (engine actions), `render <file> <out.wav> [--track N] [--start S] [--seconds S] [--instrument 0-4]` (offline render through the same player), `gpif <file.gpx> <out.xml>` (extract the GP6 score XML).

---

## Build & Run (Windows MSVC C++20 + CMake + Ninja)

```powershell
# From a VS Developer Prompt (or after calling vcvars64.bat):
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

### Deliverables in `build/`
- **`build/PhysicalGuitarApp.exe`** — Real-time standalone Windows desktop simulator (low-latency WASAPI stereo audio + WinMM USB MIDI input + interactive 6-string × 15-fret clickable/strummable fretboard, chord pads, live oscilloscope, CPU meter, Guitar Pro tab player with a scrolling tab staff).
- **`build/PhysicalGuitar.clap`** — Real-time **CLAP 1.2.2** DAW instrument plugin (copy to `C:\Program Files\Common Files\CLAP\` and scan in REAPER, Bitwig, FL Studio, Studio One, etc.).
- **`build/physguitar_technique_tests.exe`** — Expressive-technique tests: harmonic selectivity, hammer-on/pull-off pitch against the model's own fretted pitch, bend/vibrato cache and energy behaviour, floating-tremolo droop, choke-out, slide stability and squeak pitch, slap/pop, body tap, the performance layer (legato, harmonic mapping, MPE, keyswitches, all 12 modes) and pickup level under bends.
- **`build/physguitar_tests.exe`** — Automated physical verification & real-time CPU benchmark suite (energy conservation, FFT pitch/inharmonicity, fret buzz + 4-semitone bend sweep, Christensen–Vistisen SPD & modes, sympathetic resonance, RLC circuit & pickup nonlinearity, multi-chord stability audit).
- **`build/test_clap_host.exe`** — End-to-end CLAP host loader & audio verification test for `PhysicalGuitar.clap`.
- **`build/physguitar_tabtool.exe`** — Guitar Pro tab tool: parse scan, track info, action dump and offline WAV render of a tab through the engine.
- **`build/physguitar_render.exe`** — Offline 24-bit stereo WAV showcase renderer (writes 6 demos into `renders/`; `physguitar_render --expressive` writes the technique demos into `renders/expressive/` instead and leaves the six reference renders untouched).

### Rendered Audio Demos (`renders/`)
1. `renders/01_classical_spruce_arpeggio.wav` — European Spruce classical nylon arpeggio
2. `renders/02_classical_cedar_warm.wav` — Western Red Cedar classical nylon arpeggio
3. `renders/03_acoustic_dreadnought_strum.wav` — Sitka Spruce steel-string dreadnought strumming
4. `renders/04_electric_strat_neck_clean.wav` — Clean Strat neck single-coil chord + hammer-on + 2-semitone bend & vibrato
5. `renders/05_electric_strat_pos4_quack.wav` — Clean Strat Pos. 4 (Mid+Neck parallel comb-filtered "quack")
6. `renders/06_electric_lespaul_paf_jazz.wav` — Clean Les Paul PAF neck humbucker jazz chord-melody

Technique demos (`physguitar_render --expressive` → `renders/expressive/`): Strat legato / bend / pinch harmonic / tremolo dive, acoustic natural-artificial-tapped harmonics, Strat bottleneck, acoustic slap-pop-golpe groove, Les Paul legato line driven through the performance layer, Strat hammer-on/pull-off showcase (trill, pull-off cascade to an open string, hammer-ons from nowhere, legato pentatonic run), classical ligados (ascending hammer-ons, descending pull-offs, mordents).
