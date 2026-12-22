# PhysicalGuitar — Expressive Guitar Techniques: Physical Modeling Research & Discrete Design Specification

**Date:** 2026-12-16  
**Scope:** Research & discrete mathematical design for adding first-principles expressive guitar articulations (**hammer-ons, pull-offs, two-hand tapping, string bends, vibrato, floating tremolo, natural/artificial/pinch/tapped flageolets, fretted & bottleneck slides, finger squeak, left-hand dead-note muting, enhanced palm muting, slap/pop, and body percussion**) to `PhysicalGuitar`'s existing `ModalSavString` (primary real-time AVX2 solver) and `FdtdSavString` (reference solver) architecture.  
**Status:** Implemented (`src/core/articulation.h`, solver integration, `PerformanceLayer`, CLAP plugin, standalone app; tests in `tests/test_techniques.cpp`). Section 10 lists corrections to this specification found during implementation; where they disagree, Section 10 wins.

---

## 1. Executive Audit of the Current Engine

Before designing new articulations, an audit of `src/core/modal_sav_string.h`, `src/core/fdtd_sav_string.h`, `src/core/guitar_engine.h`, `src/core/pluck_exciter.h`, and `src/core/performance_layer.h` identifies what the simulator already provides for free and where the exact physics/numerical gaps lie:

### 1.1 Existing Capabilities We Can Leverage Directly
- **Rank-$K$ Centered Woodbury Point Operators (`ModalSavString::addOp`, `kMaxOps = 8`):** Unconditionally stable implicit centered point springs ($k_S$, target $y_T$) and dampers ($c$) at arbitrary string coordinates $x_c$, with cached $\mathbf{M}_d^{-1}\mathbf{a}_i$ responses, cached Gram matrix, and series static-correction flexibility for truncated modes.
- **Unilateral Hunt–Crossley Fret Barriers:** Active fret-crown collisions (`barrierK`, `barrierAlpha = 1.5`, `barrierGamma`) integrated inside the split-potential SAV solver (and continuous fretboard + raised fret crowns in `FdtdSavString`).
- **Dual-Polarization Kirchhoff–Carrier Tension Modulation & Joint $12 \times 12$ Bridge Coupling:** Exact $(EA - T_0)$ nonlinear tension shift and zero-lag passive bridge/body coupling (Acoustic body + Electric magnetic pickup & ZDF RLC circuit).
- **Bend-Safe CFL Headroom:** Both `ModalSavString` and `FdtdSavString` already size mode truncation / grid spacing $h$ for $T_{\max} = T_0 \cdot 2^{\Delta_{\text{bend,max}}/6}$ ($\Delta_{\text{bend,max}} = +4$ semitones).

### 1.2 Physics & Numerical Gaps Identified
| Technique | Current Behavior in Engine | Key Physics / Numerical Gaps |
| :--- | :--- | :--- |
| **Hammer-Ons** | `legatoFret()` teleports `fretTarget_` while `fingerPress_` stays `1.0`. | No simultaneous two-finger state (anchor + hammer); no descending finger mass/velocity impact; no fret-crown slam impulse; cannot sound "hammer-on from nowhere". |
| **Pull-Offs** | Same instant `setFret()` swap to lower fret. | Missing lateral fingertip hook & release pluck at $x_{f_{\text{high}}}$ ($\beta_{\text{PO}} = 1 - 2^{-\Delta f / 12}$); sounds weak or clicks instead of crisp left-hand pluck. |
| **Bends & Vibrato** | `setBendSemitones()` scales $T_{\text{eff}}$ and calls `updateLinearModalParams()` on every change $>10^{-6}$. | **Cache thrashing:** recomputing `cMode_`/`invD_` invalidates `dVersion_`, `cacheEpoch_`, and all Woodbury caches on every smooth bend tick! Missing geometric stretch/fret-friction law, fretboard-radius choke-out, pickup horizontal pole offset, axial vs. transverse vibrato, and floating-tremolo cross-string droop. |
| **Flageolets (Harmonics)** | Not implemented. | Needs impedance-matched ($c_h \approx 2 Z_0$) **rank-2 finite-width** viscoelastic nodal dampers, exact rational vs. 12-TET node offsets, timed touch-and-release envelopes, and pinch/tapped harmonic excitation geometries. |
| **Slides & Squeak** | Not implemented. | Needs moving finger/slide constraint, intermediate fret-crossing modulation (fretted) vs. hard unilateral tube contact (bottleneck), and velocity-modulated helical winding-pitch friction squeak ($f = |v_x| / p_w$). |
| **Dead Notes & Palm Mute** | Single-point `palmMute_` damper at $L - 18\,\text{mm}$; note-off uses palm mute. | Single-point left-hand mute accidentally excites harmonics if placed near a rational node; palm mute lacks finite pad width, position control, and palm-stiffness pitch sharpening (+5–25 cents). |
| **Woodbury Operator Capacity** | `ModalSavString::kMaxOps = 8`. | Simultaneous 2-finger legato (4) + 2-point harmonic (2) + palm mute (2) + pluck (1) + buzz contacts (3) can reach **10–12 ops**; raising `kMaxOps` to `12` or `16` prevents silent operator drops. |

---

## 2. Hammer-Ons, Pull-Offs & Two-Hand Tapping (Multi-Finger Legato)

### 2.1 Multi-Finger Architecture (Anchor + Active Finger)
On a real guitar, legato never happens by teleporting a single finger. At least **two independent left-hand finger slots** (plus an optional third slot for right-hand tapping / artificial harmonics) must coexist on a string:
- **Anchor Finger (`finger[0]`):** Holds the lower fret $f_{\text{low}}$ continuously *before, during, and after* a hammer-on ($f_{\text{low}} \to f_{\text{high}}$) or pull-off ($f_{\text{high}} \to f_{\text{low}}$).
- **Articulating Finger (`finger[1]`):** Strikes onto $f_{\text{high}}$ (hammer-on / tap) or hooks and releases from $f_{\text{high}}$ (pull-off).

```mermaid
stateDiagram-v2
    [*] --> Open : fret = 0
    Open --> Fretted : setFret(f)
    Fretted --> HammerImpact : hammerOn(f_new > f_cur, vel)
    Open --> HammerImpact : hammerOn(f_new > 0, vel)
    HammerImpact --> HammerClamped : string seats on fret crown b(x_f)
    HammerClamped --> Fretted : anchor released / promoted
    Fretted --> PullHook : pullOff(f_low < f_cur, vel)
    PullHook --> PullRelease : lateral slip off fingertip at x_high
    PullRelease --> Fretted : f_low > 0
    PullRelease --> Open : f_low == 0
```

### 2.2 Hammer-On Physics (1-DOF Lumped Finger Impact + Fret Slam)
A hammer-on is a **vertical transverse impact** of a fingertip mass $m_f$ onto the string just behind the target fret crown $x_{f_{\text{new}}}$, driving the string downward across the action gap $h_{\text{act}} = |b(x_{f_{\text{new}}})|$ ($1.2\text{–}3.2\,\text{mm}$) until it collides with the metal fret wire (Evangelista & Eckerholm 2010; Grimes 2014; Debut & Antunes 2020).

#### Governing Equations
Let finger vertical coordinate $y_f(t)$ start at clearance $y_f(0) = +y_{\text{clear}} \approx 2\text{–}5\,\text{mm}$ above the resting string with downward velocity $\dot{y}_f(0) = -v_{\text{imp}}$, driven by downward muscular force $F_{\text{drive}} \in [4, 18]\,\text{N}$:

$$m_f \ddot{y}_f = -F_{\text{drive}} - F_{\text{pad}}(t) - F_{\text{stop}}(y_f)$$

The unilateral viscoelastic finger-pad contact force acting **on the string** (negative = downward toward fretboard) at $x_{\text{finger}} = x_{f_{\text{new}}} - \delta_f$ ($\delta_f = \min(5.5\,\text{mm},\; 0.30\,\Delta x_{\text{fret}})$) is:

$$\delta_p = \max\!\left(0,\; y_\perp(x_{\text{finger}}, t) - y_f(t)\right)$$
$$F_{\text{pad}}(t) = -\begin{cases} k_{\text{pad}}\,\delta_p + c_{\text{pad}}\!\left(\dot{y}_\perp(x_{\text{finger}}, t) - \dot{y}_f(t)\right) & \text{if } \delta_p > 0 \text{ (clamped } \le 0\text{)} \\ 0 & \text{otherwise} \end{cases}$$

where $F_{\text{stop}}(y_f)$ is the rigid fretboard/fret bottom-out constraint at $y_f \ge b(x_{f_{\text{new}}}) - \delta_{\text{comp}}$ (flesh compression $\delta_{\text{comp}} \approx 0.5\text{–}1.0\,\text{mm}$).

#### Three Distinct Acoustic Phases Emerge Naturally
1. **Capture & Travel ($0.8\text{–}4.0\,\text{ms}$):** The descending finger accelerates the string downward at $x_{\text{finger}}$, injecting mechanical energy $W_{\text{HO}} = \int F_{\text{pad}} \dot{y}_\perp\,dt > 0$. This launches a predominantly **vertical** ($y_\perp$) traveling wave toward both the bridge and the nut — allowing a clean **"hammer-on from nowhere"** even when the string starts completely silent!
2. **Fret-Crown Impact ("Clack"):** When $y_\perp(x_{f_{\text{new}}}) < b(x_{f_{\text{new}}})$, the existing Hunt–Crossley unilateral barrier at $x_{f_{\text{new}}}$ engages automatically! This creates the authentic metallic fret-wire transient and immediately establishes the new speaking node at $x_{f_{\text{new}}}$ without discontinuous state resets.
3. **Clamped Hold & Nut-Side Damping:** Once $y_\perp(x_{f_{\text{new}}})$ seats at $b(x_{f_{\text{new}}})$ (detected by penetration $\delta_{\text{fret}} > 0$ for $\sim 0.3\,\text{ms}$), the Woodbury fret constraint ($k_{F1} = 10^6\,\text{N/m}, c_{F1} = 1\,\text{Ns/m}$) smoothly takes over at $x_{f_{\text{new}}}$ while the finger pad ($k_{\text{pad}} = 10^4\,\text{N/m}, c_{\text{pad}} = 10\,\text{Ns/m}$) damps out the brief nut-side ghost click on $[0, x_{f_{\text{new}}}]$.

#### Discrete Implementation in `ModalSavString` & `FdtdSavString`
- **Cost:** One 1-DOF trapezoidal/Verlet ODE per hammering finger ($\sim 12$ FLOPs/step).
- **Important detail in `ModalSavString::evaluateNonlinearPotential()`:** Currently only frets `fretTarget_ + 1`, `fretTarget_ + 2`, and `12` are checked as Hunt–Crossley barriers. During a hammer-on to $f_{\text{new}}$, **`f_new` itself MUST be included** in the active Hunt–Crossley barrier list until the Woodbury clamp locks in!
- **Finite Finger Width Projection:** Distribute $F_{\text{pad}}(t)$ onto modes using the same raised-cosine spatial low-pass window already implemented in `triggerPluck()` (`wp = 5.0–7.0 mm`), giving hammer-ons their characteristic warm, rounded high-frequency rolloff compared to a narrow plectrum.

### 2.3 Pull-Off Physics (Lateral Hook + Left-Hand Pluck at $x_{f_{\text{high}}}$)
A real pull-off from $f_{\text{high}}$ to $f_{\text{low}}$ ($f_{\text{low}} < f_{\text{high}}$, including $f_{\text{low}} = 0$ open string) is **not** a vertical lift: it is a **left-hand flesh pluck** executed laterally across the string at $x_{f_{\text{high}}}$ while the anchor finger remains firmly planted at $f_{\text{low}}$.

#### Exact Spatial Comb-Filter Invariant of a Pull-Off
When the upper finger hooks and releases the string at $x_{f_{\text{high}}}$ on the newly exposed speaking segment $[x_{f_{\text{low}}}, L]$, the normalized pluck coordinate along the speaking segment is:

$$\beta_{\text{PO}} = \frac{x_{f_{\text{high}}} - x_{f_{\text{low}}}}{L - x_{f_{\text{low}}}} = \frac{L(1 - 2^{-f_{\text{high}}/12}) - L(1 - 2^{-f_{\text{low}}/12})}{L \cdot 2^{-f_{\text{low}}/12}} = 1 - 2^{-\Delta f / 12}, \qquad \Delta f = f_{\text{high}} - f_{\text{low}}$$

Notice $\beta_{\text{PO}}$ is **strictly scale-invariant** (depends only on the interval $\Delta f$ in semitones):
- **1 semitone ($\Delta f = 1$):** $\beta_{\text{PO}} = 0.056$ (very bright, thin, near-boundary pluck)
- **2 semitones ($\Delta f = 2$):** $\beta_{\text{PO}} = 0.109$
- **3 semitones ($\Delta f = 3$):** $\beta_{\text{PO}} = 0.159$
- **5 semitones ($\Delta f = 5$):** $\beta_{\text{PO}} = 0.251$ (rich, vocal mid-range comb envelope)
- **7 semitones ($\Delta f = 7$):** $\beta_{\text{PO}} = 0.333$ (strong 3rd-harmonic notch, classic tapping/legato voice)

Because our full-string solvers (`ModalSavString` and `FdtdSavString`) simulate the entire $[0, L]$ domain, injecting the pull-off release force directly at **$x_{\text{PO}} = x_{f_{\text{high}}}$** (while holding the anchor constraint at $x_{f_{\text{low}}}$) reproduces this exact interval-dependent comb filter and phase-coherent wave expansion **automatically**!

#### Two-Phase Pull-Off Trajectory
1. **Lateral Hook / Micro-Bend Loading ($0 \le t < \tau_{\text{hook}}$, $\tau_{\text{hook}} \approx 4\text{–}12\,\text{ms}$):**
   - Anchor finger at $f_{\text{low}}$ is clamped at `press = 1.0`.
   - Pulling finger at $x_{f_{\text{high}}}$ applies a lateral-downward pluck force with predominantly **horizontal polarization** ($\theta_{\text{PO}} \approx 68^\circ\text{–}82^\circ$ from vertical, i.e. $\sim 93\text{–}99\%$ horizontal / $14\text{–}37\%$ vertical), peak force $F_{\text{PO}} \in [0.5, 4.5]\,\text{N}$ scaled by velocity, and fingertip contact width $w_{\text{PO}} \approx 5.0\text{–}7.0\,\text{mm}$.
   - Optional micro-bend tension bump during the hook ($\Delta_{\text{hook}} \approx +5\text{ to }+25$ cents) captures expressive blues/rock pull-offs!
2. **Simultaneous Fret Unclamp + Flesh Slip Release ($\tau_{\text{hook}} \le t < \tau_{\text{hook}} + \tau_{\text{rel}}$, $\tau_{\text{rel}} \approx 0.7\text{–}1.6\,\text{ms}$):**
   - The Woodbury constraint at $x_{f_{\text{high}}}$ ramps smoothly to zero over $\tau_{\text{lift}} \approx 0.4\text{–}0.8\,\text{ms}$ synchronously with the raised-cosine slip release of $F_{\text{PO}}$ (plus tiny skin-release friction micro-noise).
   - Existing standing-wave energy on $[x_{f_{\text{high}}}, L]$ seamlessly propagates into $[x_{f_{\text{low}}}, L]$ alongside the newly excited left-hand pluck impulse.

### 2.4 Two-Hand Tapping
Two-hand tapping is physically a **high-velocity hammer-on** ($v_{\text{imp}} \in [1.5, 3.0]\,\text{m/s}$, slightly firmer fingertip/callus $k_{\text{pad}} \approx 2.0\times 10^4\,\text{N/m}$, narrower $w_f \approx 4.5\,\text{mm}$) executed at high frets ($f_{\text{tap}} \in [10, 22]$) while the left hand anchors $f_{\text{low}}$, followed by a pull-off back to $f_{\text{low}}$.
- **Authentic "Behind-the-Tap" Ghost Tone:** Because the left-hand finger at $f_{\text{low}}$ does not mute the segment $[x_{f_{\text{low}}}, x_{f_{\text{tap}}}]$, the impact briefly excites the nut-side segment between the two hands at pitch $f_{\text{ghost}} = \frac{c}{2(x_{f_{\text{tap}}} - x_{f_{\text{low}}})}$. On electric guitars, this behind-the-tap vibration slightly modulates the neck pickup flux and couples through the fret until the tapping finger pad damps it — our full-length string solver captures this **for free**!

### 2.5 Calibrated Legato Parameter Table
| Parameter | Soft Hammer-On | Hard Hammer-On / Tap | Pull-Off (Legato) | Units |
| :--- | :---: | :---: | :---: | :--- |
| Effective finger mass $m_f$ | $3.0$ | $4.0$ | — | $\text{g}$ |
| Downward impact velocity $v_{\text{imp}}$ | $0.5\text{–}0.9$ | $1.4\text{–}2.8$ | — | $\text{m/s}$ |
| Pad stiffness $k_{\text{pad}}$ | $8\times 10^3$ | $1.8\times 10^4$ | $1.0\times 10^4$ | $\text{N/m}$ |
| Pad damping $c_{\text{pad}}$ | $10.0$ | $8.0$ | $6.0\text{ (releasing)}$ | $\text{Ns/m}$ |
| Spatial half-width $w_f$ | $6.5$ | $4.5$ | $5.5$ | $\text{mm}$ |
| Pull-off hook duration $\tau_{\text{hook}}$ | — | — | $4.0\text{–}10.0$ | $\text{ms}$ |
| Pull-off release time $\tau_{\text{rel}}$ | — | — | $0.8\text{–}1.5$ | $\text{ms}$ |
| Pull-off force $F_{\text{PO}}$ | — | — | $0.6\text{–}4.2$ | $\text{N}$ |
| Pull-off angle $\theta_{\text{PO}}$ (from V) | — | — | $72^\circ\text{–}82^\circ$ | deg |

---

## 3. String Bends, Vibrato & Floating Tremolo Systems

### 3.1 Exact Geometric Stretch, Behind-Nut/Bridge Compliance & Fret Friction
Following Grimes (2014, *PLoS ONE* `10.1371/journal.pone.0102088`), when a string fretted at $x_f = L(1 - 2^{-f/12})$ (speaking length $L_s = L - x_f$) is displaced laterally across fret $f$ by distance $d(t)$, the geometric path-length increase is:

$$\Delta L(d) = \left(\sqrt{x_f^2 + d^2} - x_f\right) + \left(\sqrt{L_s^2 + d^2} - L_s\right) \approx \frac{d^2 L}{2 x_f (L - x_f)}$$

On a real guitar, the string extends past the nut to the tuning post ($L_{\text{nut}} \approx 0.06\text{–}0.16\,\text{m}$) and past the saddle to the tailpiece/block ($L_{\text{tail}} \approx 0.02\text{–}0.12\,\text{m}$), giving total elastic length $L_{\text{tot}} = L_{\text{nut}} + L + L_{\text{tail}}$. Incorporating partial **Capstan / Coulomb friction** across fret crown $f$ (friction coupling factor $\eta_{\text{slip}} \in [0, 1]$, where $1 =$ frictionless slide over fret/nut and $0 =$ fully pinned at fret $f$), the effective elastic compliance length is:

$$L_{\text{el}} = L_s + L_{\text{tail}} + \eta_{\text{slip}}(x_f + L_{\text{nut}})$$

Yielding the tension increment and exact sounding pitch ratio (including speaking-length hypotenuse elongation $L_s' = \sqrt{L_s^2 + d^2}$):

$$\Delta T_{\text{bend}}(d) = \frac{EA}{L_{\text{el}}}\,\Delta L_{\text{eff}}(d), \qquad \frac{f(d)}{f_{\text{fret}}} = \frac{L_s}{\sqrt{L_s^2 + d^2}}\sqrt{\frac{T_0 + \Delta T_{\text{bend}}(d)}{T_0}}\sqrt{\frac{1 + B(T, L_s')}{1 + B(T_0, L_s)}}$$

**Practical Inversion for MIDI / Musical Semitone Control:**  
Musicians and DAWs typically specify a target bend in **semitones** $\Delta s(t)$ rather than millimeters $d(t)$. We can compute **both** directions cleanly:
1. From target semitones $\Delta s$: required tension is $T_{\text{eff}} = T_0 \cdot 2^{\Delta s / 6}$ (neglecting the tiny ~0.8 cent hypotenuse term, or solving 1 Newton iteration for exact $d(\Delta s)$).
2. From $T_{\text{eff}} - T_0$, invert the geometric law to obtain the physical lateral string displacement $d(\Delta s)$:
   $$d(\Delta s) \approx \sqrt{\frac{2 x_f (L - x_f) L_{\text{el}}}{L \cdot EA}\,(T_{\text{eff}} - T_0)}$$
   This physical $d(t)$ directly drives **three realistic secondary physical effects** that simple tension scaling misses!

### 3.2 Three Secondary Physical Effects Driven by $d(t)$

#### A. Fretboard-Radius Choke-Out ("Fretting Out" on Vintage Necks)
A curved cylindrical fretboard of radius $R_{\text{fb}}$ (vintage Strat $7.25'' = 184\,\text{mm}$, modern Fender $9.5'' = 241\,\text{mm}$, Gibson $12'' = 305\,\text{mm}$, shred/classical flat $\ge 16'' = 406\,\text{mm}$) rises toward the center of the neck. When an outer string at distance $s_0$ from the neck centerline (e.g. high E at $s_0 \approx 22\,\text{mm}$) bends inward by $d$, the fret crown height beneath the string rises by the sagitta:

$$\Delta b_{\text{rad}}(d) = \sqrt{R_{\text{fb}}^2 - (s_0 - d)^2} - \sqrt{R_{\text{fb}}^2 - s_0^2} \approx \frac{2 s_0 d - d^2}{2 R_{\text{fb}}}$$

*Example:* On a $7.25''$ Strat, a +2 semitone bend on high E ($d \approx 12\,\text{mm}$) raises the fretboard crown by **$+1.04\,\text{mm}$**, narrowing clearance over upper frets ($f+1, f+2, \dots$) from $1.6\,\text{mm}$ to $0.56\,\text{mm}$! Adding $+\Delta b_{\text{rad}}(d)$ to `fretB_[k]` for candidate barrier frets $k > f$ in `ModalSavString` / `FdtdSavString` naturally produces **authentic blues fret-sizzle and choke-out** on low-action vintage setups while remaining cleanly ringing on flat/modern radii!

#### B. Electric Pickup Pole-Piece Lateral Offset
When a string bends laterally by $d(t)$ at fret $f$, the static horizontal string position over a magnetic pickup at $x_{pu} > x_f$ shifts by:

$$y_{\parallel,\text{bend}}(x_{pu}, t) = d(t)\,\frac{L - x_{pu}}{L - x_f}$$

Substituting $y_\parallel \to y_\parallel + y_{\parallel,\text{bend}}$ into the Horton–Moore / Paiva nonlinear flux equation (`docs/discrete_math_spec.md` §8.2):

$$\Phi(y_\perp, y_\parallel) = \frac{\Phi_0}{\left((z_0 + y_\perp)^2 + (y_\parallel + y_{\parallel,\text{bend}})^2 + a_p^2\right)^{3/2}}$$

produces two unmistakable electric-guitar traits on pole-piece pickups (automatically absent on blade/rail pickups):
1. Slight level dip and warmer midrange as the string moves off the pole center (typically $4\text{–}6\,\text{mm}$ at the neck pickup during a full-step bend at fret 12).
2. **Broken horizontal flux symmetry:** $\left.\partial\Phi/\partial y_\parallel\right|_{y_\parallel=0} \ne 0$, causing horizontal string vibration to directly generate fundamental-frequency EMF instead of purely doubled-frequency harmonics!

#### C. Fret-Crown Sliding Friction & Scrape Noise
As the string drags laterally across the metal fret crown at speed $|\dot{d}(t)|$ under normal fretting force $F_N \approx 6\text{–}15\,\text{N}$, Coulomb/stick-slip friction introduces:
- A subtle velocity-proportional micro-scrape force injected into $y_\parallel$ at $x_f$ (stronger on wound strings, faint metallic whisper on plain steel).
- Optional slight release hysteresis ($\sim 1\text{–}3\,\text{ms}$ stick-slip lag on direction reversal).

### 3.3 CRITICAL NUMERICAL FIX: Eliminating Woodbury Cache Thrashing & Analyzing Parametric Energy Under Time-Varying Tension

#### Problem in Current `ModalSavString::setBendSemitones()`
In `src/core/modal_sav_string.h` (lines 160–166 & 766–830), every call to `setBendSemitones()` with $|\Delta s| > 10^{-6}$ calls `updateLinearModalParams()` $\to$ `updateDampingPrecomp()`, which increments `dVersion_` and `cacheEpoch_`, **flushing the entire Woodbury response cache (`cache_`) and Gram matrix (`gram_`) on every single sample/block during a bend or vibrato!**

#### Clean Two-Tier Solution (Zero Cache Thrashing)
1. **Decouple Stiffness Updates (`kMode_`, `kKMode_`, `kuu_`) from Damping Precomputation (`invD_`, `w0_`, `dVersion_`):**
   - Notice in Woodhouse's loss law $C_m = \mu \omega_m \frac{T(\eta_F + \eta_A/\omega_m) + \eta_B EI p_m^2}{T + EI p_m^2}$ that for a $+2$ semitone bend ($+26\%$ tension), $C_m$ changes by only $\sim 3\text{–}8\%$ (imperceptible dynamically during a bend).
   - Keeping `cMode_` / `invD_` / `w0_` **constant** (or updating them lazily only when $|\Delta s - \Delta s_{\text{cached}}| \ge 1.5$ semitones) means `dVersion_` and `cacheEpoch_` **never increment during smooth bends or vibrato**!
   - The Woodbury response vectors $\mathbf{t}_i = \mathbf{M}_d^{-1}\mathbf{a}_i$ and Gram matrix $\mathbf{G}_{ij}$ remain **100% cache-hot**! Only `kMode_[m]` and `kKMode_[m]` update (and `staticR_` updates cheaply, modifying only the scalar diagonal $1/W_i$ of the tiny $K \times K$ Cholesky factor, NOT the $O(N_m)$ cached modal vectors).
2. **Sample-Rate Linear Smoothing vs. Block-Rate Pre-Warping:**
   - Recomputing exact Verlet pre-warped $\omega_{\text{disc},m} = \frac{2}{k}\sin\!\left(\frac{k}{2}\omega_m(T)\right)$ at control rate (e.g. every $16\text{–}32$ physics ticks = $3\text{–}6\,\text{kHz}$) and linearly interpolating `kKMode_` (or updating every tick via fast $T$-scaling for low/mid modes where $\frac{k}{2}\omega_m \ll 1$) eliminates zipper noise completely at negligible CPU cost.
3. **Energy & Passivity Behavior Under Time-Varying Tension:**
   - Under Verlet leapfrog with time-varying $\mathbf{K}^n$, the exact one-step energy balance is:
     $$H^{n+\frac{1}{2}} - H^{n-\frac{1}{2}} = \frac{1}{2}(\mathbf{q}^n)^T \left(\mathbf{K}^n - \mathbf{K}^{n-1}\right)\mathbf{q}^n - k\,\bar{\mathbf{v}}^T \mathbf{C}\,\bar{\mathbf{v}} + k\,\bar{\mathbf{v}}^T \mathbf{f}_{\text{ext}}^n$$
   - Physically, this is **exact adiabatic work**! Stretching a vibrating string ($\dot{T} > 0$) genuinely pumps work $W = \frac{1}{2}\int \dot{T} y_x^2\,dx\,dt$ into the string so the adiabatic invariant $E / \omega = \text{const}$ is preserved ($E \propto \omega$, meaning a $+2$ semitone bend raises energy by $+12.2\%$ and releasing it returns energy back to $1.000\times$!).
   - **Stability Safeguard:** To guarantee zero numerical blow-up under extreme rapid modulation (e.g. fast whammy dive/pull or vibrato), enforce:
     1. Smooth slew-rate limiting on $T_{\text{eff}}(t)$ ($\tau_{\text{bend}} \ge 1.5\text{–}3.0\,\text{ms}$, matching human biomechanical speed).
     2. CFL headroom $k \omega_{\max}(T_{\max}) \le 1.80$ (already guaranteed in `init()` for bends up to $+4$ semitones; downward whammy dives to $-12$ semitones *decrease* $\omega_{\max}$ and are unconditionally safer for CFL!).
     3. **Optional Strictly-Passive SAV Variant (for arbitrary step jumps in tension):** Write $T(t) = T_{\min} + \Delta T_{\text{ext}}(t)$ with $\Delta T_{\text{ext}}(t) \ge 0$ and absorb $\frac{1}{2}\Delta T_{\text{ext}}(t)\int |\nabla y|^2 dx$ into a time-dependent SAV potential if discontinuous tension steps are ever permitted; for smooth physical gestures, the direct $\mathbf{K}(t)$ update with slew limiting is cleaner, faster, and preserves exact pre-warping!

### 3.4 Vibrato Modes: Transverse (Electric/Steel) vs. Axial (Classical/Nylon)
| Property | Transverse Vibrato (Electric / Steel) | Axial / Longitudinal Vibrato (Classical / Nylon) |
| :--- | :--- | :--- |
| **Physical Gesture** | Cyclic lateral micro-bend across fret crown | Finger rocks parallel to string axis along neck |
| **Pitch Symmetry** | **Unipolar ($\ge 0$)** from fretted pitch (unless pre-bent): $\Delta s(t) = A_{\text{vib}} \cdot \frac{1 - \cos\phi(t)}{2}$ | **Bipolar ($\pm$)** symmetric around fretted pitch: $\Delta s(t) = A_{\text{vib}} \sin\phi(t)$ |
| **Typical Depth** | $25\text{–}150$ cents (blues/rock up to $200+$ cents) | $10\text{–}45$ cents (subtle, vocal) |
| **Typical Rate** | $4.5\text{–}7.0\,\text{Hz}$ (with $\pm 5\%$ organic rate drift & $150\text{–}350\,\text{ms}$ delayed onset) | $4.5\text{–}6.2\,\text{Hz}$ (smooth onset) |
| **Timbral Side-Effects** | Periodic pole-piece horizontal modulation + fret scrape | Periodic soft pad rolling across fret crown (subtle damping modulation) |

### 3.5 Floating Tremolo Bridge (Stratocaster / Floyd Rose) & Cross-String Detuning
A floating tremolo bridge rotates by angle $\theta(t)$ around its knife-edge pivot, balancing all 6 string tensions (saddle moment arm $r_s \approx 14\,\text{mm}$) against $N_{\text{sp}} \in \{2..5\}$ cavity coil springs (block moment arm $r_{\text{sp}} \approx 38\,\text{mm}$, total stiffness $K_{\text{sp}} \approx 3.6\text{–}9.0\,\text{kN/m}$):

$$I_{\text{br}}\ddot{\theta} + C_{\text{br}}\dot{\theta} + \underbrace{\left(K_{\text{sp}} r_{\text{sp}}^2 + r_s^2 \sum_{i=1}^{6}\frac{EA_i}{L_{\text{tot},i}}\right)}_{K_\theta}\,\theta = r_s \sum_{i=1}^{6}\Delta T_{\text{bend},i}(t) + \tau_{\text{bar}}(t)$$

Each string $j \in \{0..5\}$ then receives the coupled tension shift:

$$\Delta T_{\text{trem},j}(t) = -\frac{EA_j}{L_{\text{tot},j}}\, r_s\,\theta(t)$$

#### Quantitative Predictions (Electric `.010–.046` Floating Strat Setup)
- **Cross-String Unison-Bend Droop:** With $K_\theta \approx 35.8\,\text{N}\cdot\text{m/rad}$, bending the B3 string up $+2$ semitones ($\Delta T_{\text{bend}} \approx +18\,\text{N}$) rotates the bridge forward by $\theta \approx 0.40^\circ$, shortening the unbent strings by $\sim 0.10\,\text{mm}$ and dropping the open low E2 by **$\approx -38$ cents** — matching measured floating-Strat behavior!
- **String-Gauge-Dependent Whammy Dive Ratios:** Pressing the whammy bar ($\tau_{\text{bar}} > 0$) lowers each string's pitch in proportion to $EA_j / (2 T_{0,j} L_{\text{tot},j})$. From Table 9.1 of `docs/discrete_math_spec.md`, the plain G3 ($EA/T_0 \approx 396$) dives nearly **$2.8\times$ faster in cents** than the plain high E4 ($EA/T_0 \approx 140$) — reproducing the exact non-uniform chord detuning of a real whammy bar!
- **Tremolo Flutter ("Cricket"):** Setting bridge inertia $I_{\text{br}} \approx 1.0\text{–}1.5\times 10^{-3}\,\text{kg}\cdot\text{m}^2$ and low pivot damping ($\zeta_{\text{br}} \approx 0.03\text{–}0.06$) produces a natural $20\text{–}28\,\text{Hz}$ flutter oscillation when $\tau_{\text{bar}}(t)$ receives a brief impulse (flicking the bar).
- **Hardtail / Decked Mode:** Set $\theta \equiv 0$ (hardtail) or clamp $\theta \ge 0$ (Strat decked against body, allowing dive-only without bend-up droop!).

---

## 4. Flageolets / Harmonics (Natural, Artificial, Pinch & Tapped)

Flageolets are among the most rewarding techniques in physical modeling because **all four harmonic families** (natural, artificial/harp, pinch, and tapped) emerge from one unified physical mechanism: a **timed, impedance-matched, finite-width viscoelastic damper** placed at a rational node $x_h$.

### 4.1 Exact Rational Node Geometry vs. 12-TET Frets
For a string with effective speaking length $L_{\text{eff}} = L - x_f$ (where $x_f = 0$ for open-string natural harmonics, or $x_f = x_{f_m}$ for artificial/pinch/tapped harmonics), the $(p, q)$ harmonic node lies at:

$$x_h = x_f + \frac{p}{q}(L - x_f), \qquad \gcd(p, q) = 1,\; 1 \le p < q$$

| Harmonic $q$ | Node Fraction $p/q$ | Closest 12-TET Fret (Open) | Position Offset $\Delta x = x_h - x_{\text{fret}}$ ($L=648\,\text{mm}$) | Exact Pitch vs. 12-TET (before stiffness) |
| :---: | :---: | :--- | :---: | :---: |
| **2** | $1/2$ | Fret 12 ($0.5000 L$) | $0.0\,\text{mm}$ | $+1200.0$ cents ($0.0$¢) |
| **3** | $1/3,\; 2/3$ | Fret 7 ($0.3326 L$), Fret 19 ($0.6663 L$) | $+0.5\,\text{mm}$ / $+0.25\,\text{mm}$ | $+1902.0$ cents ($+1.96$¢) |
| **4** | $1/4,\; 3/4$ | Fret 5 ($0.2508 L$), Fret 24 ($0.7500 L$) | $-0.5\,\text{mm}$ / $0.0\,\text{mm}$ | $+2400.0$ cents ($0.0$¢) |
| **5** | $1/5,\; 2/5,\; 3/5,\; 4/5$ | Fret 4 ($0.2063 L$), Fret 9 ($0.4054 L$), Fret 16 ($0.6032 L$) | **$-4.1\,\text{mm}$** / $-3.5\,\text{mm}$ | $+2786.3$ cents (**$-13.69$¢**) |
| **6** | $1/6,\; 5/6$ | ~Fret 3.17 (above Fret 3) | $+4.9\,\text{mm}$ above Fret 3 | $+3102.0$ cents ($+1.96$¢) |
| **7** | $1/7,\; 2/7,\; \dots$ | ~Fret 2.67 (below Fret 3) | **$-10.5\,\text{mm}$** below Fret 3 | $+3368.8$ cents (**$-31.17$¢**) |

> [!NOTE]
> Because `ModalSavString` and `FdtdSavString` simulate Euler–Bernoulli stiffness $EI$, the $q$-th natural harmonic automatically sounds at $f_q = q f_0 \sqrt{1 + B q^2}$ (e.g., on plain steel G3 with $B = 1.09\times 10^{-4}$, the 7th harmonic stretches sharp by $+4.6$ cents) and participates in full-length sympathetic resonance and Kirchhoff–Carrier tension modulation after the finger lifts!

### 4.2 Two Critical Physical Theorems for Realistic Flageolets

#### Theorem 1 — The Impedance-Matching Optimum (Avoiding the Over-Damping Clamp Trap!)
A common mistake in physical modeling is setting the harmonic touch damper $c_h$ very large (e.g. $c_h = 50\,\text{Ns/m}$). On a string with characteristic wave impedance $Z_0 = \sqrt{T_0 \mu}$, the fraction of incident wave power absorbed per pass by a point damper $c_h$ is:

$$A(c_h) = 1 - |r|^2 - |t|^2 = \frac{4 Z_0 c_h}{(2 Z_0 + c_h)^2}$$

- **Maximum absorption ($A_{\max} = 50\%$ per pass)** occurs at the exact impedance-matched value:
  $$c_{h,\text{opt}} = 2 Z_0 = 2\sqrt{T_0 \mu}$$
- **Over-damping trap:** If $c_h \gg 2 Z_0$, then $|r| = \frac{c_h}{2 Z_0 + c_h} \to 1$ and $A \to 0$ — the damper **reflects** waves instead of absorbing them, acting like a **rigid fret clamp** at $x_h$ and producing an unwanted fretted pitch instead of damping non-nodal modes!
- **Calibrated $c_{h,\text{opt}} = 2 Z_0$ values (Electric `.010–.046`):**
  - Low E2: $1.60\,\text{Ns/m}$ · A2: $1.35\,\text{Ns/m}$ · D3: $0.95\,\text{Ns/m}$ · G3: $0.58\,\text{Ns/m}$ · B3: $0.43\,\text{Ns/m}$ · High E4: $0.34\,\text{Ns/m}$.
- At $c_h \approx 1.5 Z_0 \text{ to } 2.5 Z_0$ (with very soft flesh compliance $k_h \approx 50\text{–}250\,\text{N/m}$, **no** fret-crown contact!), non-nodal energy drops by $-3\,\text{dB}$ per wave pass ($-6 f_0\,\text{dB/s}$ on a half-string node, i.e., **$-30\,\text{dB}$ in $\sim 30\,\text{ms}$ on E2 and $\sim 8\,\text{ms}$ on E4**!).

#### Theorem 2 — Why Finite Finger Width Requires a Rank-2 (2-Point Gauss) Damper in `ModalSavString`
A naive rank-1 spatially averaged damper $c_h \bar{\phi}\bar{\phi}^T$ fails to capture real finger-width damping of high harmonics: because $\sin(m\pi x/L)$ is **antisymmetric** about a node $x_h = (p/q)L$ for $m = kq$, its symmetric spatial average $\bar{\phi}_{kq}$ is **identically zero** regardless of width $w_h$!

To physically model a fingertip pad of half-width $w_h$ ($3\text{–}6\,\text{mm}$ for natural/artificial harmonics, $1.5\text{–}2.5\,\text{mm}$ for narrow thumb-edge pinch harmonics), replace the single point with a **2-point Gauss–Legendre quadrature** pair at:

$$x_- = x_h - \delta_h, \qquad x_+ = x_h + \delta_h, \qquad \delta_h = \frac{w_h}{\sqrt{3}}$$

each applying damping $c_h / 2$ and soft compliance $k_h / 2$ via **two `addOp()` calls** in `ModalSavString` (and automatically via the distributed window in `FdtdSavString`).

Evaluating the modal dissipation of this rank-2 operator via the trigonometric identity $\sin^2(A-\theta) + \sin^2(A+\theta) = 2\sin^2 A\cos^2\theta + 2\cos^2 A\sin^2\theta$:
- **Non-nodal modes ($m \ne kq$):** Strongly damped at $\Delta\alpha_m \propto c_h \sin^2(p_m x_h)\cos^2(p_m \delta_h)$.
- **Nodal harmonic modes ($m = kq$):** Experience realistic width-induced slope damping:
  $$\Delta\alpha_{kq} \approx \frac{c_h}{\mu L}\sin^2\!\left(\frac{k q \pi \delta_h}{L}\right) \approx \frac{c_h}{\mu L}\left(\frac{k q \pi \delta_h}{L}\right)^2$$
  - For $q = 2, k = 1$ with $\delta_h = 2.5\,\text{mm}$: $(2\pi\delta_h/L)^2 \approx 5.8\times 10^{-4}$ (virtually lossless, pure bell ring!).
  - For $q = 7$ or high overtone $kq = 20$: **$\sim 100\times$ stronger damping** — faithfully reproducing why fat fingers dull high harmonics, why lifting the finger promptly after plucking increases sustain, and why an intentional small **node mistouch offset** $\epsilon_x \in [0, 3\,\text{mm}]$ adds authentic organic harmonic "chiff"!

### 4.3 Recipes for All Four Harmonic Techniques

1. **Natural Flageolets (Open String):**
   - `fret = 0`; place 2-point Gauss damper ($c_h = 2.0 Z_0$, $k_h = 100\,\text{N/m}$, $\delta_h = 2.5\,\text{mm}$) at $x_h = \frac{p}{q}L$ (optionally $+ \epsilon_x$ human imperfection) **before** pluck.
   - Pluck normally at $x_p$ (ensure $x_p$ is NOT near a node of $q$, e.g. $x_p \approx 0.85 L$ works well for $q=2,3,4,5$; for $q=5$ avoid $0.80 L$!).
   - Hold touch for $\tau_{\text{hold}} \approx \max(20\,\text{ms},\; 3.5 / (q f_0))$, then smoothly ramp $c_h, k_h \to 0$ over $\tau_{\text{lift}} \approx 15\text{–}30\,\text{ms}$ so the harmonic sustains freely.
2. **Artificial / Harp Harmonics (Fretted String):**
   - Left hand clamps fret $f$ normally (2 Woodbury ops: fret + pad).
   - Right-hand index finger places the 2-point Gauss damper at $x_h = x_f + \frac{1}{q}(L - x_f)$ (most commonly $q = 2$, i.e. 12 frets above $f$; also $q = 3$ for +19 frets or $q = 4$ for +24 frets).
   - Right-hand thumb/ring finger/pick plucks behind the touch at $x_p \in (x_h, L)$, e.g. $x_p = x_h + 0.5(L - x_h)$ (exact antinode of $q=2$!).
   - Lift harmonic damper after $\tau_{\text{hold}}$ while left hand continues holding fret $f$ (allowing **vibrato and bends on artificial harmonics**!).
3. **Pinch Harmonics ("Squealies" — Electric Guitar):**
   - Left hand holds fret $f$ (often with wide vibrato!).
   - Pick strikes at $x_p$ near a bridge-side node of desired harmonic $q \in \{3, 4, 5, 6, 7\}$, offset by $\Delta x_{\text{pt}} \approx 5\text{–}8\,\text{mm}$ toward the bridge or neck so the pick strongly excites an antinode of $q$:
     $$x_{\text{thumb}} = x_f + \frac{q - 1}{q}(L - x_f) \quad (\text{or } \frac{q-2}{q}), \qquad x_p = x_{\text{thumb}} - \Delta x_{\text{pt}}$$
   - **Delayed Thumb Graze:** $0.3\text{–}1.2\,\text{ms}$ *after* pick release begins, engage a **narrow** 2-point damper ($\delta_h \approx 1.0\text{–}1.5\,\text{mm}$, $c_h = 2.2 Z_0$) at $x_{\text{thumb}}$ for a brief $\tau_{\text{graze}} \approx 10\text{–}25\,\text{ms}$, then lift over $5\text{–}10\,\text{ms}$.
   - **Electric Pickup Synergy:** Because `ModalSavString` feeds real string motion into the pickup aperture at $x_{pu}$, selecting Bridge pickup ($x_{pu} = 0.935 L$) produces searing high-harmonic squeals while Neck pickup ($0.748 L$) alters which $q$ modes sit at pickup antinodes — 100% physically emergent!
4. **Tapped Harmonics:**
   - Left hand holds fret $f$.
   - Right-hand finger impacts near $x_h = x_f + \frac{1}{2}(L - x_f)$ with a brief sharp impulse ($F_{\perp} \approx 3\text{–}6\,\text{N}$, duration $2\text{–}5\,\text{ms}$) **offset by $2\text{–}4\,\text{mm}$** from the nodal point $x_h$ while simultaneously applying a brief 2-point nodal damper at $x_h$ for $8\text{–}18\,\text{ms}$, then rebounding cleanly! (The tiny offset between impact center and nodal damper center is physically essential: an impact centered *exactly* at $x_h$ has $\phi_2(x_h) = 0$ and cannot excite the 2nd harmonic!)

---

## 5. Slides / Glissando & Wound-String Friction Squeak

### 5.1 Fretted Legato Slide ($f_1 \to f_2$)
When sliding a pressed finger across frets $f_1 \to f_2$ over duration $T_{\text{slide}}$ ($50\text{–}450\,\text{ms}$):
- **Finger Trajectory:** $x_{\text{finger}}(t)$ follows a smooth minimum-jerk (S-curve) or velocity-profiled path from $x_{f_1}$ to $x_{f_2}$ with speed $v_x(t) = \dot{x}_{\text{finger}}(t)$.
- **Discrete Fret-Crown Quantization + Transition Damping:**
  - The rigid fret clamp (`kF`) stays on the highest fret crown $f_k$ behind $x_{\text{finger}}(t)$.
  - As $x_{\text{finger}}(t)$ crosses each intermediate fret crown $x_{f_k}$ (within $\pm 4\,\text{mm}$):
    1. `kF` crossfades rapidly ($2\text{–}5\,\text{ms}$) from $f_{k-1}$ to $f_k$ while pad damping $c_{\text{pad}}$ briefly rises ($\times 1.4$) as flesh passes over the wire.
    2. A small downward micro-impulse / Hunt–Crossley engagement at $x_{f_k}$ produces the subtle **fret-bump articulation** characteristic of acoustic and electric slides.
  - Because `kF` snaps discretely between precomputed `fretPhi_[f]` vectors, `ModalSavString` gets **exact cache hits on `fretPhi_`** throughout the entire slide! Only the pad vector `fingerPhi_` moves continuously (updated at control rate $\sim 2\text{–}4\,\text{kHz}$ or crossfaded between two fixed adjacent nodes to keep CPU tiny!).

### 5.2 Bottleneck / Glass / Brass Slide (Continuous Fretless Glissando)
Following Pakarinen, Puputti & Välimäki (2008, `10.1162/comj.2008.32.3.42`):
- The slide tube touches the string from above at continuous $x_{\text{sl}}(t)$ **without** pressing the string onto the frets ($y_T = 0$ or slight $+0.2\,\text{mm}$).
- **Slide Contact Parameters:**
  - **Glass slide:** Hard stiffness $k_{\text{sl}} \approx 4\times 10^5\,\text{N/m}$, very low damping $c_{\text{sl}} \approx 0.15\text{–}0.4\,\text{Ns/m}$ (warm, clear sustain), slight unilateral buzz/rattle if light touch pressure lets the string chatter against the glass wall (modeled as an upper-side unilateral Hunt–Crossley barrier at $x_{\text{sl}}(t)$!).
  - **Brass / Steel slide:** Higher stiffness $k_{\text{sl}} \approx 8\times 10^5\,\text{N/m}$, minimal damping $c_{\text{sl}} \approx 0.08\text{–}0.2\,\text{Ns/m}$, brighter metallic scraping friction.
  - **Behind-the-Slide Damping:** Slide guitarists drag a trailing finger behind the tube ($x_{\text{damp}} = x_{\text{sl}} - 18\,\text{mm}$, $c_{\text{damp}} \approx 2 Z_0$) to suppress behind-the-slide ringing; exposing this as a parameter (`slideBehindMute`) lets users dial between clean vocal slide and raw delta-blues overtones!
- **Numerical Stability of Moving Constraint (`ModalSavString`):**
  - Moving a point spring across a string at speed $|v_x| \le 2\,\text{m/s}$ has Mach number $M = |v_x| / c \le 0.02 \ll 1$.
  - To avoid zipper noise and excessive Woodbury cache invalidations during continuous slides, **dual-anchor spatial crossfading** works cleanly: place two Woodbury ops at adjacent anchor points $x_A, x_B$ spaced by $\Delta x_{\text{anchor}} = 3\,\text{mm}$ with weights $(1 - \alpha) k_{\text{sl}}$ and $\alpha k_{\text{sl}}$ ($\alpha \in [0, 1]$), advancing the anchor pair only when $x_{\text{sl}}$ crosses $x_B$. Even at $1\,\text{m/s}$, cache slots only rotate every $3\,\text{ms}$! (Verify with a 40 ms full-neck slide energy test.)

### 5.3 Wound-String Friction Squeak ("Finger Zip" / Hand-Shift Noise)
Finger squeaks occur on **wound strings** (`p_.isWound == true`: E2, A2, D3, and acoustic G3) when a finger moves longitudinally at speed $|v_x(t)| \in [0.05, 1.8]\,\text{m/s}$ under light-to-medium normal force $F_N$.

#### Physical Helical-Winding Excitation Model
A roundwound string has outer wrap wire diameter (helical pitch) $p_w$:
| String | Gauge | Core $d_c$ (mm) | Wrap Pitch $p_w \approx (d_{\text{outer}} - d_c)/2$ (mm) | Ridge Freq at $v_x = 0.5\,\text{m/s}$ |
| :--- | :---: | :---: | :---: | :---: |
| Electric E2 | `.046w` | $0.406$ | $0.38$ | $1.32\,\text{kHz}$ |
| Electric A2 | `.036w` | $0.356$ | $0.28$ | $1.79\,\text{kHz}$ |
| Electric D3 | `.026w` | $0.305$ | $0.18$ | $2.78\,\text{kHz}$ |
| Acoustic E2 | `.053w` | $0.432$ | $0.46$ | $1.09\,\text{kHz}$ |
| Acoustic G3 | `.024w` | $0.305$ | $0.15$ | $3.33\,\text{kHz}$ |
| Classical E2 | $1.12\,\text{mm}$ | $0.76$ | $0.18$ | $2.78\,\text{kHz}$ |

As skin ridges sweep across the windings at velocity $v_x(t)$, stick-slip friction generates a velocity-pitched **quasi-periodic chirp + broadband scrape force** injected directly into the string at $x_{\text{finger}}(t)$:

$$f_{\text{ridge}}(t) = \frac{|v_x(t)|}{p_w}$$

$$F_{\text{squeak}}(t) = g_{\text{age}}\,\mu_{\text{skin}}\,F_N(t)\,\sqrt{|v_x(t)|}\;\Big[\, \text{BP}_{Q\approx 8}\!\big(f_{\text{ridge}}(t)\big) + 0.4\,\text{BP}_{Q\approx 6}\!\big(2 f_{\text{ridge}}(t)\big) + 0.25\,\text{HP}_{2\,\text{kHz}}\,\Big]\,\eta(t)$$

where $\eta(t)$ is unit-variance white noise (optionally mixed with a phase-jittered ridge pulse train $\sum \delta(\phi_{\text{ridge}} - 2\pi k)$ where $\dot{\phi}_{\text{ridge}} = 2\pi f_{\text{ridge}}(t)$), and $g_{\text{age}} \in [0.2, 1.0]$ models string brightness/newness (roundwound vs. flatwound: $g_{\text{age}} \to 0.05$ for flatwound or plain strings!).
- **Why injecting $F_{\text{squeak}}(t)$ into the physical string beats sample triggers:** The squeak travels through the string modes, resonates through the acoustic guitar top/cavity OR passes through the electric pickup spatial comb filter and RLC tone circuit — automatically matching the guitar's exact room, mic, and tone knob!

---

## 6. Additional Expressive Techniques ("Etc.")

### 6.1 Left-Hand Muting, Ghost Notes & Funk "Chucks" (Avoiding Accidental Harmonics!)
- **Physics:** Unlike a flageolet (narrow touch at one rational node), a left-hand muted "dead note" uses **2–3 fingers resting lightly across $25\text{–}45\,\text{mm}$** with no fret-crown contact (`kF = 0`).
- **Key Modeling Rule:** Never implement left-hand mute as a single point damper — if placed at fret 5, 7, or 12 it will accidentally ring as a bright natural harmonic! Instead, place **two non-commensurate Woodbury dampers** at $x_{\text{hand}}$ and $x_{\text{hand}} + 27\,\text{mm}$ (an irrational/non-nodal spacing relative to $L$), each with $c_{\text{mute}} \approx 2.0\text{–}3.5 Z_0$ and soft flesh spring $k_{\text{mute}} \approx 800\,\text{N/m}$. Every mode (including $q = 2, 3, 4, 5$) decays in $<15\,\text{ms}$, leaving an authentic crisp percussive funk "chuck"!

### 6.2 Enhanced Right-Hand Palm Muting (Pizzicato & Metal "Chug")
Upgrading the current single-point `palmMute_` damper at $L - 18\,\text{mm}$:
1. **Variable Bridge Distance (`palmDistMm` $\in [10, 45]\,\text{mm}$):**
   - $12\text{–}18\,\text{mm}$: tight electric rock/metal "chug" (fundamental rings clearly, highs muted).
   - $25\text{–}42\,\text{mm}$: warm classical/jazz pizzicato thump.
2. **2-Point Distributed Flesh Pad ($w_{\text{palm}} \approx 16\,\text{mm}$):** Two dampers at $L - d_{\text{palm}} \pm 6\,\text{mm}$ create realistic progressive high-frequency rolloff (since $\sin^2(p_m d_{\text{palm}})$ grows as $m^2$ near the saddle!).
3. **Palm Compliance Pitch Sharpening:** Adding a soft progressive palm spring $k_{\text{palm}} = 8000 \cdot \text{mute01}^2\,\text{N/m}$ subtly sharpens pitch by $+5\text{ to }+22$ cents under heavy palm pressure — a signature acoustic cue of heavy palm-muted riffs!

### 6.3 Slap, Pop (Bartók Pizzicato) & Acoustic Body Percussion (Golpe)
- **Slap (Thumb Strike):** High-velocity **downward** vertical impulse ($F_{\perp} < 0$, $\theta \approx 5^\circ\text{–}15^\circ$, $F_{\max} \approx 6\text{–}14\,\text{N}$, wide thumb width $w_p \approx 8\,\text{mm}$) near the end of the fingerboard ($x \approx 0.72\text{–}0.78 L$). Drives the string hard into frets 19–22, triggering bright Hunt–Crossley fret rattle automatically!
- **Pop / Bartók Pizzicato:** Pure vertical upward pull ($\theta \approx 0^\circ\text{–}10^\circ$, $F_{\perp} > 0$, release from $y_\perp \approx 4\text{–}7\,\text{mm}$) so the downward rebound slams violently against the upper frets.
- **Acoustic Body Percussion (Golpe / Fingerstyle Tap):** Inject a short raised-cosine impulse ($1.5\text{–}4.0\,\text{ms}$, amplitude $5\text{–}25\,\text{N}$) directly into the `AcousticBody` modal bank (`T(1,1)` + selected mid-body modes weighted by tap location: bridge tap, lower-bout bass thump, or fingernail *golpe* tap). Because `GuitarEngine` solves the $12\times 12$ joint bridge coupling every step, the body tap **automatically excites sympathetic ringing across all 6 open strings**!

### 6.4 Pick Scrape & Fretting-Pressure Intonation
- **Pick Scrape (Wound Strings):** Identical helical-pitch model to §5.3 ($f_{\text{ridge}} = |v_{\text{pick}}| / p_w$), except with a rigid plectrum edge (sharper harmonic pulse train, $Q \approx 12$, strong 2nd–5th harmonics, traveling along $x_{\text{pick}}(t)$ from bridge toward nut) and simultaneous damping of the string's fundamental!
- **Fretting-Force Pitch Pull:** Pressing excessively hard (`press01 > 1.0`, or tall jumbo frets / scalloped fretboard) deflects the string downward between frets $f-1$ and $f$ by $\delta_{\text{press}}$, slightly stretching it by $\Delta s_{\text{press}} \approx +3\text{ to }+25$ cents — useful for humanizing MIDI performances and simulating scalloped-neck vibrato.

---

## 7. Unified Engine & Control Architecture (Zero-Allocation Real-Time Plan)

### 7.1 Required Per-String State Additions (`ModalSavString` & `FdtdSavString`)
All additions are fixed-size structs — **strictly zero dynamic heap allocation on the audio thread**:

1. **Increase `ModalSavString::kMaxOps` from `8` to `12` (or `16`):**
   - Worst-case active operator count on one polarization:
     - Anchor finger (fret + pad): `2`
     - Active/hammer/pull/slide finger (fret + pad): `2`
     - 2-point Gauss flageolet damper OR 2-point left-hand mute: `2`
     - 2-point palm mute: `2`
     - Active pluck/pull contact damper: `1`
     - Unilateral Hunt–Crossley fret-buzz contacts: `3`
     - **Total max = 12 ops** (12×12 Cholesky is $<300$ FLOPs and only factored when operator signature changes!).
2. **Decouple Tension-Stiffness Update from Damping Precomputation:**
   - Add `updateTensionStiffnessOnly()` so smooth bends, vibrato, and tremolo updates **never** invalidate `dVersion_`, `cacheEpoch_`, or cached $\mathbf{M}_d^{-1}\mathbf{a}_i$ vectors.
3. **Per-String Articulation State Structs:**
   - `FingerSlot fingers[2]` (anchor + articulating, each with `fret`, `posX`, `press`, `pressTarget`, plus 1-DOF hammer ODE state `yF, vF, activeImpact` and pull-off exciter state).
   - `HarmonicTouch harmonic` (`active`, `nodeX`, `halfWidth`, `dampCoeff`, `stiffCoeff`, `timer`, `delaySec`, `holdSec`, `liftSec`).
   - `SlideState slide` (`active`, `isBottleneck`, `startX`, `targetX`, `curX`, `velX`, `duration`, `elapsed`, `squeakPhase`, `bpState`).
   - `BendState bend` (`semitones`, `lateralDispM`, `fretRadiusM`, `vibMode`, `vibDepthSemi`, `vibRateHz`, `vibPhase`).
4. **Engine-Level Floating Bridge State (`GuitarEngine`):**
   - `FloatingBridgeState` (mode: `Hardtail`, `Decked`, `Floating`; 1-DOF rotational ODE `theta, omega, I_br, C_br, K_sp, r_s, r_sp, tau_bar`).

### 7.2 MIDI / MPE / CLAP Note Expression Mapping (`PerformanceLayer` & `clap_plugin.cpp`)
| Musical Control / Protocol | Physical Engine Action |
| :--- | :--- |
| **Overlapping Notes on Same String** (Legato Mode or Keyswitch) | `newFret > curFret` $\to$ **Hammer-On** (MIDI vel $\to v_{\text{imp}}$); `newFret < curFret` $\to$ **Pull-Off** (MIDI vel $\to F_{\text{PO}}$). |
| **CLAP `CLAP_NOTE_EXPRESSION_TUNING`** / **MPE Per-Channel Pitch Bend** | **Per-String `bendSemitones`** (enables true unison bends, pedal-steel bends, and floating-bridge cross-string droop!). |
| **Global MIDI Pitch Wheel (`0xE0`)** | Routes either to **most recent fretted string bend** (lead mode) OR **whammy bar torque $\tau_{\text{bar}}$** across all 6 strings (configurable parameter!). |
| **CLAP `CLAP_NOTE_EXPRESSION_VIBRATO`** / **CC1 (Mod Wheel)** | Scales vibrato depth (automatically selects **axial** vibrato for Classical Nylon presets and **transverse** vibrato for Steel/Electric presets, user-overridable). |
| **CLAP `CLAP_NOTE_EXPRESSION_PRESSURE`** / **Poly Aftertouch** | Modulates fretting-pressure pitch pull (+0–20 cents) or bend-choke / vibrato intensity. |
| **Articulation Keyswitches (C0–B0) / Tablature API** | Selects: Normal, Hammer/Pull Legato, Two-Hand Tap, Natural Harmonic ($q = 2..7$), Artificial Harmonic (+12/+19/+24), Pinch Harmonic ($q = 3..7$), Fretted Slide, Bottleneck Slide, Left-Hand Dead Note, Slap/Pop, Body Tap. |
| **CC2 / CC11 / Dedicated Params** | Palm mute depth & bridge distance (`palmDistMm`), harmonic node offset/imperfection, slide speed & squeak level, tremolo bridge mode (`Hardtail / Decked / Floating`), fretboard radius (`7.25" / 9.5" / 12" / 16"`). |

### 7.3 Phased Implementation Priority (Once Current Build Stabilizes)
1. **Phase 1 — Foundation & Flageolets (Highest Sonic Impact, Lowest Risk):**
   - Bump `kMaxOps` to `12`, decouple tension-stiffness updates from Woodbury cache invalidation.
   - Add 2-point Gauss impedance-matched flageolet damper (`Natural`, `Artificial`, `Pinch`, `Tapped`) + 2-point left-hand dead-note mute + enhanced 2-point palm mute.
2. **Phase 2 — True Multi-Finger Legato (Hammer-Ons, Pull-Offs, Tapping):**
   - Add 2-slot finger system (`anchor` + `active`), 1-DOF hammer impact ODE + active-fret Hunt–Crossley contact, and lateral pull-off exciter at $x_{f_{\text{high}}}$.
3. **Phase 3 — Physical Bends, Vibrato & Floating Tremolo:**
   - Add Grimes geometric $d(\Delta s)$ inversion, fretboard-radius choke-out sagitta, electric pickup lateral offset $y_{\parallel,\text{bend}}$, axial vs. transverse vibrato, and 1-DOF floating tremolo bridge ODE.
4. **Phase 4 — Slides, Squeak, Slap/Pop & CLAP Note Expressions:**
   - Add fretted/bottleneck slide trajectories + helical winding-pitch squeak generator, slap/pop/golpe presets, and CLAP polyphonic note-expression wiring (`CLAP_EVENT_NOTE_EXPRESSION`).

---

## 8. Quantitative Verification Tests (implemented in `tests/test_techniques.cpp`; see Sec. 10 for the restated ones)

Every new articulation should ship with a deterministic physical invariant test:

1. **Flageolet Modal Selectivity & Impedance-Matching Test:**
   - Trigger natural harmonic at $L/2$ ($q=2$) and $L/3$ ($q=3$) on E2. Verify via FFT that non-nodal fundamental $f_0$ is attenuated by **$>25\,\text{dB}$** relative to $q f_0$ within $40\,\text{ms}$, and that $q f_0$ matches $q f_0 \sqrt{1 + B q^2}$ within $<0.5$ cents.
   - Verify rank-2 width scaling: increasing $w_h$ from $2\,\text{mm}$ to $12\,\text{mm}$ measurably increases decay rate of $q=5$ while keeping $q=2$ nearly unchanged.
2. **Hammer-On From Nowhere & Pull-Off Comb-Filter Test:**
   - Start with zero string energy (`resetState()`); trigger hammer-on to fret 7. Verify non-zero RMS output, FFT peak at exact fret-7 pitch ($\pm 1$ cent), and strictly bounded energy after finger seats.
   - Trigger 3-semitone pull-off ($f_7 \to f_4$) from a decayed note; verify output energy rises cleanly, fundamental shifts to fret 4, and spectral envelope exhibits expected $\beta_{\text{PO}} = 1 - 2^{-3/12} \approx 0.159$ notch near harmonic 6!
3. **Smooth Bend Zero-Cache-Thrash & Energy-Boundedness Test:**
   - Sweep a $+2$ semitone bend and $6\,\text{Hz}$ vibrato for 2 seconds; assert `dVersion_` does not increment during smooth modulation, discrete energy stays bounded (no parametric divergence), and final released pitch matches $f_{\text{fret}}$ within $<0.5$ cents.
4. **Floating Tremolo Cross-String Droop & Flutter Test:**
   - On Floating Strat mode, bend B3 $+2$ semitones while open E2 rings; verify E2 pitch drops by **$25\text{–}45$ cents** (and drops by **$0.0$ cents** in Hardtail mode).
5. **Fretboard Radius Choke-Out Test:**
   - Compare high-E fret-15 $+2.5$ semitone bend on $7.25''$ vs. $16''$ radius; verify measurably higher Hunt–Crossley fret-barrier contact energy on $7.25''$ radius.
6. **Continuous Slide Passivity & Winding-Pitch Squeak Test:**
   - Execute a fast $40\,\text{ms}$ bottleneck slide from fret 2 to fret 14; assert zero NaNs and bounded energy.
   - Slide on wound E2 at constant $v_x = 0.5\,\text{m/s}$; verify spectral peak of friction excitation tracks $f_{\text{ridge}} = v_x / p_w \approx 1.32\,\text{kHz}$.

---

## 10. Errata & Implementation Findings (2026-12-17)

### 10.1 Corrections to this specification
1. **Choke-out sagitta (Sec. 3.2 A) overstated 4–10×.** The fretted point rises with the crowns beneath it, so the linear $2 s_0 d$ term cancels. The bent string is a straight chord from $(x_f, s_0 - d)$ to the saddle, and under fret $k$ with $\lambda = (L - x_k)/(L - x_f)$ the clearance shrinks by $\lambda(1-\lambda)\, d^2 / (2R_{\text{fb}})$: at most $d^2/(8R)$, i.e. **≈0.1–0.25 mm** for $d$ = 12–19 mm on a 7.25″ board, not 1.04 mm. Consequence: choke-out only shows on low-action setups. T5 measures it with a pre-bent pick at 1.4 mm action (7.25″ contact energy 2.2e-3 J vs 6.6e-4 J on 16″; at stock action the difference is small, 3.7e-4 vs 3.1e-4 J).
2. **Harmonic touch decay (Sec. 4.2, Theorem 1) about 2× too optimistic.** The quoted −30 dB in ≈30 ms on E2 for the non-nodal partials is roughly twice the decay rate the impedance-matched touch actually achieves; treat it as ≈−30 dB in ≈60 ms. Selectivity is still large (T1: the partial-q-over-f0 ratio is 127/105/63 dB higher than for a plain pluck, q = 2/3/4).
3. **Palm spring (Sec. 6.2 item 3).** $k_{\text{palm}} = 8000\,\text{mute}^2$ N/m sharpens the note by 40+ cents, not 5–22. The implementation uses $k_{\text{palm}} = 16\,T\,\text{mute}^2$ N/m (≈1.1 kN/m on B3 at full mute), split over the two pad points.
4. **Hammer-on / pull-off pitch reference (Sec. 8 item 2).** The model's fretted pitch is 2–4 cents sharp of 12-TET on wound strings (finite finger stiffness, fret height; see `physguitar_tests` Test 11). Legato pitch must be compared with the model's own fretted pitch (`frettedPitch()` in the tests), not equal temperament. Measured: 0.010 c (hammer-on), 0.004 c (pull-off).
5. **Pickup lateral offset (Sec. 3.2 B).** Feeding the bend offset into the single-pole $r^{-5}$ dipole law gave a **−12 to −15 dB** level drop on the neck pickup for a full-step bend at fret 10 ($d$ ≈ 12 mm at the fret, 5.6 mm at the pickup), not the "slight dip" specified. Pole pieces are rotationally symmetric and the coil encloses the whole row, so the lateral profile is now a sum over the neighbouring poles at the string pitch, each with the longitudinal aperture's FWHM (`ElectricPath::lateralWeight`). Midway between poles reads −4 dB. T10 measures −3.8 / −2.0 dB (neck, +1/+2 st), −0.5 / −2.9 dB (middle), +0.6 / +0.5 dB (bridge), and ≈2 dB peak-to-peak ripple under full transverse vibrato (2.05 dB neck, 0.98 middle, 0.60 bridge). The profile is cached per (pickup, string) and re-evaluated only when the offset changes (control rate): full vibrato on a 6-string chord through two pickups costs +34 ms per second of audio (+113 ms uncached). This is calibrated to the spec's "slight dip", not to a measurement; no measured lateral-sensitivity data was found.

### 10.2 Implementation findings
- **Lazy damping refresh.** Stiffness follows the tension at control rate (every 16 ticks) with no cache flush. The damping matrix, and with it the Woodbury caches, is refreshed only once the tension drifts ≥ 1.5 semitones from the value it was computed at. Sec. 8 item 3's "`dVersion_` never increments" holds for ±1 st; a +2 st round trip refreshes it ≤ 2 times (T3: 0 and 2 refreshes over ~10 k tension updates).
- **Pull-off horizontal clamp.** The pulling finger's fret clamp pinned the horizontal polarisation at 10⁶ N/m and halved the energy the hook should inject. While the hook is active the pulling finger's operators are vertical-only.
- **Hammer-on drive landed every hammer at pick brightness.** The fingertip's drive force $F_{\text{drive}}$ (4–18 N on 3–4 g) acted from launch, so over the 2.5 mm fall it sped the finger to ≈2.7 m/s at velocity 0.1 and >4 m/s at 1.0, whatever $v_{\text{imp}}$ said: the 0.5–0.9 m/s soft column of Table 2.5 was never reached. The seat-on-crown click then matched a pick: on the Strat at velocity 0.6, the >2 kHz level 20 ms after the event rose 13.0 dB over the ringing note (a re-pick: 14.0 dB), and on the dreadnought it was brighter than a re-pick. The drive now builds only after the pad touches the string (1 ms rise), so $v_{\text{imp}}$ is the impact speed: 3.9 dB (Strat) and 2.8 dB (dreadnought) at velocity 0.6, rising with velocity to 11.6 dB at 1.0. Taps share the ODE and dropped from 18.1 to 12.5 dB. Picked notes are bit-identical.
- **Pull-offs barely raise the output (not fixed).** The hook is ≈97 % horizontal and its vertical part pushes into the pulling finger's own vertical clamp, so the injected energy goes to the horizontal polarisation. The electric pickup hears horizontal motion only through the second-order $y_H \dot{y}_H$ term (no pole offset by default) and the acoustic's in-plane bridge coupling (H-Bridge) is off by default, so a pull-off at velocity 0.6 changes the output level by −0.2 dB (Strat) / −1.1 dB (dreadnought) over 20 ms. Turning on H-Bridge with a 1 mm pole offset, a 0.6× release time or an angle within 68–82° moved it by ≤ 0.4 dB. Making pull-offs audible needs polarisation coupling or a different output weighting, an engine-wide timbre decision.
- **Slap.** A ground-referenced 8 Ns/m contact damper held the string back while the thumb moved with it, and frets 19–22 were not contact candidates. Slap damping is now 1.5 Ns/m and a hard (near-perpendicular) strike adds the struck fret as a contact candidate for the attack. T7: slap 22×, pop 20× the contact energy of a pick.
- **Choke test needs low action** (see 10.1 item 1). The contact comes from the pick transient on a pre-bent string; a held bend alone produced none at stock action.
- **Fast fretted slides inject energy.** A 40 ms fretted slide (≈13 m/s peak finger speed, unrealistic) raised the energy ×3.2 (modal) and ×7.6 (FDTD). The test uses 250 ms; the 40 ms case is a known limit. Bottleneck slides at 40 ms stay within ×2.
- **Fretting transient (fixed 2026-12-22).** `setFret` yanked the string 1–3 mm down onto the fret at every note-on, which excited ≈2.8 mJ of ringing, more than a medium pick at velocity 0.6. It was the hard "slap back" heard on every fretted note and strum: strum peaks were about the same at any velocity and grew with the action. Now the change of the string's *static* shape is applied as such (`shiftRestShape`, with the matching preload at the bridge that relaxes over 0.4 s), so only motion about the new rest line rings. Fretting is now 13–20 dB below a normal pluck and the strum level follows velocity, not action (dsp tests P1–P3).
- **Hammer-ons sounded re-picked (fixed 2026-12-22).** After the drive fix above the strike was still up to 6 dB louder than a re-pick and 10 dB louder at 1–3 kHz, because the fingertip hit as a stiff body (10⁴ N/m from first contact). The pad is now flesh: ≈1–1.8 kN/m at first touch, stiffening with compression and lossy, $v_{imp} = 0.15+0.55v^2$ m/s, drive $2+4v$ N building over 4 ms. Against a clean pick of the same note on a quiet string, a hammer-on at velocity 0.6 is 3–4 dB quieter, and its first 50 ms are 3–5 dB brighter (second difference) because the string lands on the fret wire; the original engine was +18.0 / +9.8 / +5.6 dB brighter (classical / dreadnought / Strat) and its sharpest edge 8–20× larger (dsp test P4). An earlier note here said "12–16 dB less bright than a re-pick": that reference carried the fretting slap described below. Table 2.5's hammer column and the 3.9 / 2.8 dB figures above describe the earlier model.
- **Fretting a ringing string slapped (fixed 2026-12-22).** `setFret` clamped the string to the crown wherever it was in its swing; through the 10⁶ N/m clamp a fraction of a millimetre is an audible blow. In a let-ring riff the low E going from fret 9 to 11 had an edge 4.5× (Strat) to 7× (dreadnought) as sharp as its neighbours at the same velocity, and chord changes over ringing strings up to 20×. The clamp and pad now start at the string's measured place and speed (`StringArticulation::catchString`) and carry it to the crown in 5 ms. Measured after the rest-shape shift, because an error of 6 µm is already 6 N (dsp test P5).
- **Pull-offs buzzed (fixed 2026-12-22).** Three faults around the hook, none of them a real fret buzz. (1) The pulling finger's clamp was vertical-only just while the hook lasted; when the hook had slipped off, the lifting clamp still had ≈15 % of its 10⁶ N/m and pinned the string again at full sideways speed (high-mode energy ×500 in one step). The slot now stays `slipping` until the finger has left. (2) The anchor finger came down through the stiff clamp wherever the string was; it now lands like a refretting finger (`catchFinger` / `carryDown`, within the hook time). (3) The frets between the two fingers became contact candidates only at the release, with the string already ≈0.1 mm inside them; they now take part from the start of the hook (`pullWindow`). Energy in modes > 20, 5–20 ms after the release, against a medium pick of the same note: median +20 to +32 dB before, −6 to −13 dB now, worst case +54 → +8 dB (12 → 5 at velocity 0.9; 8 instruments, 7 intervals, 3 velocities; dsp test P6). Faults 1 and 2 were in both solvers, 3 only in the modal one.
- **Hammer-ons snapped a swinging string sideways (fixed 2026-12-22).** The falling pad acts on the vertical polarisation only, so the string reached the crown wherever it was sideways, and the fret clamp taking over (10⁶ N/m in both polarisations) pulled it to the centre line. All 190 energy jumps found in a random legato run fell on that step; in the 27 printed ones the string was within 15 µm of the crown vertically. The seating finger now catches the string and carries it in, as in fretting (`landOn`). After one medium pick the hammer-on's peak kinetic energy is at most 2.2× the pick's on the Strat (was 4.5×), median 0.6–1.0×; the peak energy of a 1000-step legato run without a pick on the low E fell from 4.0 J (before this and the pull-off fix) to 0.05 J (dsp test P7). The catch's displacement limit went from 5 to 15 mm, because a hard pull-off swings the low E 5–7 mm sideways.
- **Pick release.** The release time sets the attack click: below ≈0.28 ms a medium pick adds only 4–10 kHz click, not brightness to the sustained note. Release is 0.48–0.20·v ms (medium), 0.26–0.14·v ms (stiff), 0.66–0.26·v ms (nail). `GuitarEngine::setTouch` scales it.
- **Harmonics at pickup nodes are physically silent.** For fret 5, the neck pickup sits at 0.663 of the speaking length, on the q = 3 node, so a q = 3 pinch harmonic there reads ≈25 dB below q = 2/4. That is correct behaviour, not a bug.

---

## 9. Verified Reference Bibliography

| Authors | Year | Title & Venue | Verified DOI / Link | Relevance |
| :--- | :---: | :--- | :--- | :--- |
| **M. Laurson, C. Erkut & V. Välimäki** | 2001 | *Methods for Modeling Realistic Playing in Acoustic Guitar Synthesis*, *Computer Music Journal*, 25(3), 38–49 | https://doi.org/10.1162/014892601753189529 | Expressive guitar performance rules for flageolets, hammer-ons, pull-offs, slides, and vibrato. |
| **J. Pakarinen, T. Puputti & V. Välimäki** | 2008 | *Virtual Slide Guitar*, *Computer Music Journal*, 32(3), 42–54 | https://doi.org/10.1162/comj.2008.32.3.42 | Slide-string continuous pitch gliding and parametric slide/winding friction noise synthesis. |
| **G. Evangelista & F. Eckerholm** | 2010 | *Player–Instrument Interaction Models for Digital Waveguide Synthesis of Guitar: Touch and Collisions*, *IEEE TASLP*, 18(4), 822–832 | https://doi.org/10.1109/tasl.2009.2038822 | Passive finger-string-fret contact, hammer-ons, pull-offs, and fret-collision mechanics. |
| **D. R. Grimes** | 2014 | *String Theory – The Physics of String-Bending and Other Electric Guitar Techniques*, *PLoS ONE*, 9(7): e102088 | https://doi.org/10.1371/journal.pone.0102088 | Experimental & analytical equations for string bending geometry, tension strain, vibrato, and fretting force. |
| **C. Desvages & S. Bilbao** | 2016 | *Two-Polarisation Physical Model of Bowed Strings with Nonlinear Contact and Friction Forces, and Application to Gesture-Based Sound Synthesis*, *Applied Sciences*, 6(5): 135 | https://doi.org/10.3390/app6050135 | Moving finger stopping & nonlinear friction contact in dual-polarization stiff strings. |
| **C. Issanchou, S. Bilbao, J.-L. Le Carrou, C. Touzé & O. Doaré** | 2017 | *A Modal-Based Approach to the Nonlinear Vibration of Strings Against a Unilateral Obstacle*, *J. Sound Vib.*, 393 | https://doi.org/10.1016/j.jsv.2016.12.025 | Modal string collision dynamics validated against measurements (direct basis for our modal fret contacts). |
| **V. Debut & J. V. Antunes** | 2020 | *Physical Synthesis of Six-String Guitar Plucks Using the Udwadia–Kalaba Modal Formulation*, *JASA*, 148(2) | https://doi.org/10.1121/10.0001635 | Calibrated fret-clamp & finger-pad stiffness/damping parameters ($k_{F1}, c_{F1}, k_{\text{pad}}, c_{\text{pad}}$). |
| **S. Bilbao, M. Ducceschi & F. Zama** | 2022 | *Explicit Exactly Energy-Conserving Methods for Hamiltonian Systems*, arXiv:2206.12391v2 | https://arxiv.org/pdf/2206.12391v2 | Split-potential SAV framework underpinning `ModalSavString` and `FdtdSavString`. |
| **S. Willemsen, S. Bilbao, M. Ducceschi & S. Serafin** | 2022 | *The Dynamic Grid: Time-Varying Parameters for Musical Instrument Simulations Based on FDTD Schemes*, *JAES*, 70(9) | https://doi.org/10.17743/jaes.2022.0043 | Energy-stable time-varying string length and tension modulation during continuous slides and bends. |
| **S. Bilbao, R. Russo, C. J. Webb & M. Ducceschi** | 2024 | *Real-Time Guitar Synthesis*, *Proc. DAFx24*, Guildford, UK | (DAFx24 Proceedings) | Real-time non-iterative IEQ/SAV guitar synthesis combining nonlinear strings, fretboard, fret rattle, and finger stopping. |
