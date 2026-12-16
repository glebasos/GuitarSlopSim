# PhysicalGuitar — Session Handoff

> **Status note (review against the papers, 2026-12-16):** this file records the original plan. Where it
> disagrees with the code, `README.md` and `docs/discrete_math_spec.md` are authoritative. In particular:
> the bridge coupling is not "strictly passive" once break-angle forcing is on (that forcing is an open-loop
> body load); there is no rocking component in the break-angle forcing; the classical body is D&A Table I + Fig. 3
> (not a 60–120-mode bank calibrated from Brémaud), with 47 statistical upper modes; and the electric
> structural bank sits at the bridge, so neck dead spots are not modelled.

**Date:** 2026-12-16  
**Workspace:** `E:\Projects\Antigravity\PhysicalGuitar`  
**Rule:** Keep **all** project records, docs, downloaded papers, prototypes, and source code inside `E:\Projects\Antigravity\PhysicalGuitar`.

---

## 1. Locked-In Project Scope & Requirements

1. **Target Instruments:**
   - **Acoustic / Classical Guitar** (both steel-string and nylon classical models)
   - **Solid-Body Electric Guitar (Clean Sound)** — no distortion/amp sim required initially; focus on pristine physical clean electric tone (string + neck/body coupling + nonlinear magnetic pickups + passive RLC tone/volume/cable electronics)
2. **Design Priority:** **Highest physical authenticity** (first-principles physical modeling, not sample playback or simplified Karplus–Strong).
3. **Implementation Language:** **C++ (C++20 + JUCE/CLAP)** or **Rust (`nih-plug`)** — exact choice to be finalized at the start of the next session based on local toolchain and preference.
4. **Deliverables:** Real-time **VST3 / CLAP (or AU) plugin** + **standalone desktop simulator app**.

---

## 2. Current Workspace Contents

- `guitar_physics_research.md` — Complete, peer-reviewed mathematical & physical reference (equations, end-to-end acoustic/electric signal chain, seminal bibliography, real-time architecture trade-offs, engineering pitfalls, and verified 2020–2026 DOIs / open-access PDFs via OpenAlex and arXiv).
- `.licenses/` — API Terms of Use notice records for the `literature-search-arxiv` and `literature-search-openalex` skills.
- `HANDOFF.md` — This handoff document.

---

## 3. Target Architecture (Maximum Physical Fidelity — Architecture 1)

Use a **shared 6-string physical core** feeding two switchable/modular physical output paths:

### Shared Physical Core (2× Internal Oversampling: 88.2 / 96 kHz)
- **Strings (6 strings × 2 transverse polarizations + tension/longitudinal coupling):**
  - Primary candidate: **1D FDTD with Scalar Auxiliary Variable (SAV) / Invariant Energy Quadratisation (IEQ)** (Bilbao, Russo, Webb & Ducceschi, *DAFx24*; Bilbao, Ducceschi & Zama, arXiv `2206.12391v2`).
  - Strong alternative to benchmark in Phase 1: **Modal string + SAV nonlinearities/collisions** (Issanchou et al. 2017/2018; Debut & Antunes 2020), which gives zero numerical dispersion and exact per-mode measured damping curves.
  - Includes Euler–Bernoulli bending stiffness ($B$), realistic frequency-dependent loss (beyond naive 2-param $\sigma_0/\sigma_1$), and third-order $(EA - T_0)$ tension modulation / longitudinal coupling.
- **Unilateral Contact Mechanics (Frets, Fretboard, Fingers, Pluck):**
  - Hunt–Crossley penalty-potential barriers for continuous fretboard + raised fret crowns (naturally producing fretting, hammer-ons, pull-offs, fret buzz/rattle, slap).
  - Moving lumped mass-spring-damper stopping finger (with damping on the nut-side segment) + controlled horizontal/tension string bends.
  - Biomechanical / flexible plectrum & fingertip-nail pluck interaction (contact width, pluck angle $\theta$ splitting polarizations, slip/release transient, passive re-strike scattering).
- **Bridge & Sympathetic Coupling:**
  - $12 \times 12$ coupled bridge interface solved **jointly at every time step** (small linear solve for bridge forces & velocities — strictly passive, zero 1-sample lag).
  - Includes saddle **break-angle forcing** ($\approx \Delta T(t)\sin\psi$ + rocking component) so tension modulation and longitudinal waves audibly drive the body.

### Path A — Acoustic & Classical Guitar Output
- Separate **vertical and horizontal** bridge admittances ($2 \times 2$ per string) and **separate radiation transfer paths** to the virtual microphone(s).
- **Coupled Low-Frequency Resonators** ($<300\,\text{Hz}$): Christensen & Vistisen (1980) coupled top plate $T(1,1)$ + Helmholtz soundhole air mode $A_0$ + back plate $B(1,1)$ with symmetric positive-definite stiffness matrix.
- **Modal Body Bank** (60–120 modes calibrated from measured guitar bridge admittance / Woodhouse 2004 / Hill & Richardson 2004 / Brémaud 2012 tonewood parameters), optionally blended with a short partitioned convolution tail for diffuse high-frequency wood radiation.

### Path B — Clean Solid-Body Electric Guitar Output
- **Neck & Body Mechanical Coupling:** Point-conductance modal traps at nut/frets/bridge to capture realistic string sustain curves and natural neck "dead spots" (Fleischer & Zwicker 1998/1999; Paté, Le Carrou & Fabre 2014).
- **Electromagnetic Magnetic Pickups:** Faraday's law $v_{\text{emf}}(t) = -N\frac{d\Phi(y_\perp, y_\parallel)}{dt}$ over finite pole-piece spatial aperture (single-coil & dual-coil humbucker comb filtering), asymmetric/symmetric nonlinear distance-dependent flux saturation (Horton & Moore 2009; Paiva, Pakarinen & Välimäki 2012), and optional magnetic pull force on the string.
- **Passive Guitar Electronics:** Zero-delay-feedback (ZDF) or Wave Digital Filter (WDF) circuit model for pickup coil inductance $L_p$, winding resistance $R_p$, parasitic capacitance $C_p$, volume/tone pots ($250/500\,\text{k}\Omega$), tone capacitor, and cable capacitance.

---

## 4. Hard Physics & Numerical Invariants (Already Verified — Do Not Regress)

1. **Christensen–Vistisen sign convention (`§2.6`):** With $x_p, x_h$ positive outward and $\Delta p = -K_a(S_p x_p + S_h x_h)$, the plate equation MUST use $+S_p \Delta p$ (not $-S_p \Delta p$) so the air cavity *stiffens* the plate and preserves a symmetric positive-definite stiffness matrix.
2. **Third-order string coupling coefficient (`§2.3`):** Coupling coefficient is $(EA - T_0)$, not $EA$.
3. **Passive string–body coupling (`§5 #5`):** Never introduce a 1-sample delay between string update and modal body update; always solve the bridge coupling jointly at step $n$.
4. **CFL stability under string bends (`§2.5`):** Size FDTD spatial grid spacing $h$ for the **maximum allowed bend tension** (e.g., +2 to +4 semitones requires +26% to +59% tension).
5. **Per-polarization body/radiation paths (`§2.6`):** Do not feed both vertical and horizontal string polarizations into one shared scalar body filter.
6. **String damping (`§5 #4`):** Do not rely solely on 2-parameter $\sigma_0/\sigma_1$ if targeting studio-grade realism across the full audio band; match measured loss curves (Valette & Cuesta 1993; Woodhouse 2004).

---

## 5. Recommended Next-Session Plan

### Step 1 — Pick Stack & Check Local Toolchain
Decide between:
- **C++20 + CMake + JUCE (or CLAP + custom UI):** Maturest audio/VST3/AU ecosystem, explicit AVX2/NEON SIMD intrinsics (`xsimd` / raw intrinsics), abundant physical-modeling references.
- **Rust + `nih-plug`:** Single-command Cargo build for VST3 + CLAP + standalone, strict memory/audio-thread safety, fast iteration, `wide` / portable SIMD.

Verify installed compiler/tooling (`cl`/`clang++`/`cmake` or `rustc`/`cargo`) on Windows.

### Step 2 — Extract Exact Discrete Equations (`papers/` & `docs/discrete_math_spec.md`)
Download key open-access PDFs into `papers/` (using `literature-search-arxiv` / `literature-search-openalex`):
- `https://arxiv.org/pdf/2206.12391v2` (Bilbao, Ducceschi & Zama — explicit energy-conserving Hamiltonian/SAV methods)
- `https://hal.science/hal-03604430/document` (Debut & Antunes 2020 — 6-string coupled modal synthesis)
- `https://www.research.ed.ac.uk/files/11222473/1.1587146.pdf` (Bensa, Bilbao, Kronland-Martinet & Smith 2003 — FDTD/DWG stiff string comparison)
- `https://ensta-paris.hal.science/hal-00982757/document` (Bécache, Chaigne, Derveaux & Joly 2005 — guitar body numerical simulation)
- `https://www.dora.lib4ri.ch/empa/dload/empa:5119/PDF/view` (Brémaud 2012 — real tonewood material constants)

Write `docs/discrete_math_spec.md` containing exact discrete-time update equations, discrete Hamiltonian energy checks, and physical parameter tables (steel `.010–.046` / `.012–.053` + classical nylon sets).

### Step 3 — Prototype & Validate Single-String Core (Milestone 1)
Build a headless CLI/test harness that renders `.wav` files and runs automated physical verification tests:
- Discrete energy non-increase test (lossless $\Delta H = 0$ to machine precision; damped $\Delta H \le 0$).
- Pitch & inharmonicity FFT check against $f_n = n f_0 \sqrt{1 + B n^2}$.
- Fret collision / buzz stability & bend CFL sweep test.
- Benchmark **FDTD-SAV** vs. **Modal-SAV** single-string CPU cost and audio realism before scaling to 6 strings.

### Step 4 — Full 6-String Coupled Engine + Dual Output Paths (Milestone 2)
- 6-string joint bridge solve + break-angle forcing + sympathetic resonance.
- Acoustic/Classical modal body bank (spruce/cedar classical + steel-string dreadnought presets).
- Clean Electric pickup (Strat single-coil + PAF humbucker) + ZDF/WDF RLC tone/volume/cable circuit + neck dead-spot admittance.

### Step 5 — Real-Time VST3 / CLAP Plugin & Standalone App (Milestone 3)
- Lock-free parameter smoothing & SIMD optimization (target <25% of 1 CPU core at 48 kHz host / 96 kHz internal).
- Expressive MIDI/MPE performance layer (string/fret voicing, pick alternation & angle, strum timing, palm muting, bends/slides).
- Real-time UI & audio-thread allocation-free verification.
