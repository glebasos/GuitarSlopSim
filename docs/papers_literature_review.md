# Guitar Physics Literature Review — Newly Added Papers & Findings for `PhysicalGuitar`

**Date:** 2026-12-17  
**Scope:** Complete review of the **19 newly added PDFs** in `papers/` (beyond the 3 baseline papers already integrated: `bilbao_2022_sav.pdf`, `debut_antunes_2020_6string.pdf`, and `bremaud_2012_tonewood.pdf`).  
**Companion Docs:** [guitar_physics_research.md](../guitar_physics_research.md), [discrete_math_spec.md](discrete_math_spec.md), [expressive_techniques_research.md](expressive_techniques_research.md), [improvements_roadmap.md](improvements_roadmap.md).

---

## 1. Corpus Inventory & Triage (19 PDFs → 17 Unique Works)

Two files in the newly added batch are duplicates or translations:
- **`01_paper.pdf`** is a **100% text-identical duplicate** of **`On_the_Audibility_of_Electric_Guitar_Tonewood.pdf`** (Jasiński et al. 2021).
- **`Misura_Ita_070222.pdf`** is the **Italian edition** of **`Measuring_Eng_060222.pdf`** (Nicoletti 2022, 30 pp.).

| # | File in `papers/` | Author(s) & Year | Pages | Domain | Impact on `PhysicalGuitar` |
|---:|---|---|---:|---|---|
| 1 | `2015PerryIAphd.pdf` | Ian Perry (2014/2015, Cardiff PhD) | 218 | 3D sound radiation & multipole efficiency | **Critical** — transforms `AcousticBody` radiation & virtual mics |
| 2 | `Wright Howard The Acoustics and Psychoacoustics of the Guitar 1996.pdf` | Howard Wright (1996, Cardiff PhD) | 270 | Coupled modal synthesis, body data & psychoacoustics | **Critical** — perceptual hierarchy ($A>m>f\gg Q$), $A_{\text{cav}}\neq A_{\text{rad}}$, 8-guitar dataset |
| 3 | `kma38-ocr.pdf` | Erik V. Jansson (Ed.) & Jürgen Meyer (1983, KMA #38) | 106 | Guitar acoustics, construction & 19 tonal quality criteria | **Critical** — $T(1,2)_2$ dominance, $Q_1$ vs $Q_3$, body-thump attack, EQ targets |
| 4 | `guibook.pdf` | Jarmo Lähdevaara (2014) | 628 | Electric guitar strings, magnetic pickups & passive/active electronics | **High** — Horton–Moore pickup benchmarks, 3-/5-node cable+pot loading, pitch glide |
| 5 | `Carruth_StringTheory.pdf` | Alan Carruth (~2007+) | 17 | Experimental string transverse/tension/longitudinal forces & bridge rocking | **High** — measured longitudinal pitches, saddle-height rocking torque, dread vs classical |
| 6 | `Christensen_Simple_model_low_frequency_1980.pdf` | Ove Christensen & Bo B. Vistisen (1980, *JASA*) | 9 | Low-frequency coupled $T(1,1)$ + Helmholtz model | **High** — exact calibration ranges across 9 guitars ($A/m$, $Q_\pm$, $f_c/f_h$) |
| 7 | `Firth_Physics-of-the-guitar_1976.pdf` | Ian M. Firth (1977, *JASA*) | 6 | Bass-reflex equivalent circuit for $A_0$ & $T_1$ + Chladni maps | **Medium–High** — phase transition across $f_h$, +5 dB reflex boost, input $M, C, R$ |
| 8 | `Proceedings-ViennaTalk2010-Holographic-Interferometry_2010.pdf` | Bernard Richardson (2010, Vienna Talk) | 4 | Holographic interferometry of bracing, nodal bars & bridges | **Medium–High** — mode-hierarchy inversion (lattice vs Torres), per-string nodal shift |
| 9 | `Measuring_Eng_060222.pdf` *(+ `Misura_Ita_070222.pdf`)* | Giuliano Nicoletti (2022) | 30 | Acoustic guitar mode tuning, wolf-note avoidance & REW measurement | **Medium–High** — style-specific $T(1,1)_{1,2,3}$ preset rules & workshop IR protocol |
| 10 | `Fem_Sim_030122.pdf` | Giuliano Nicoletti & Ludovico Ausiello (2021, IOA) | 12 | Orthotropic FEM soundboard & bracing simulations | **Medium** — $E_y/E_x\approx 10$ orthotropy, cavity-repulsion frequency shift |
| 11 | `On_the_Audibility_of_Electric_Guitar_Tonewood.pdf` *(dup: `01_paper.pdf`)* | Jan Jasiński et al. (2021, *Archives of Acoustics*) | 8 | Controlled electric guitar tonewood spectral & 2AFC listening study | **Medium** — >5 dB harmonic shifts, 91.7% audibility (with setup caveats) |
| 12 | `Test-of-the-Mechanical-an.pdf` | Andrzej Ryniewicz et al. (2024, *Drewno*) | 12 | Electric body wood anisotropy (5 species) & ash vs walnut damping | **Medium** — ash ($\xi=0.009$) vs walnut ($\xi=0.020$) body damping & orthotropic tables |
| 13 | `The-physics-of-guitar-string-vibrations.pdf` | Polievkt Perov et al. (2016, *Am. J. Phys.*) | 7 | Magnetic pickup FFT validation of pluck-position harmonics | **Low–Medium** — clean 12-fret $B_n/B_1$ validation table & pickup spatial nulling |
| 14 | `Analysis_and_Synthesis_of_Guitar_Sounds_with_Hamme.pdf` | Koharudin et al. (2023, *Pillar of Physics*) | 7 | Hammer-on experimental analysis & 9-partial additive synthesis | **Low–Medium** — post-hammer amplitude drop vs $\mu$, residual pre-hammer pitch |
| 15 | `2401.13498v1.pdf` | Hounsu Kim, Soonbeom Choi & Juhan Nam (2024, KAIST) | 5 | Neural diffusion acoustic guitar synthesis (`guitarroll`) | **Low (context)** — 6-string `guitarroll` representation & MOS/FAD benchmark context |
| 16 | `1047-for+publish+2025.pdf` | Kittiwat Tangmongkollert (2025) | 7 | Educational Phyphox lab on sympathetic resonance, harmonics & beats | **Low (test case)** — clean sympathetic-resonance test (B3 harmonic vs E2 3rd partial) |
| 17 | `ojsboss,+Journal+manager,+Holes_in_the_Sound_v2.pdf` | Y. Davis et al. (2020, *J. Phys. Special Topics*) | 2 | Undergrad toy Helmholtz calculation for semi-hollow pickup holes | **Low (caveat)** — qualitative hollow-body sustain dip; model overstates effect (100–300×) |

---

## 2. Executive Synthesis: The 8 Highest-Impact Findings for `PhysicalGuitar`

Across the 17 unique works, several independent research groups (Cardiff University, PTB Braunschweig, KTH Stockholm, Copenhagen/DTU, and independent luthiers/engineers) converge on concrete physics that directly resolve known limitations in `src/core/acoustic_body.h`, `src/core/electric_path.h`, and `src/core/guitar_engine.h`:

1. **Replace `AcousticBody`'s rising HF radiation heuristic (`pow(f/400, 0.35)`) with a 4-Component Multipole Radiation Vector $(G_{00}, G_{1x}, G_{1y}, G_{1z})$ per mode (Perry 2015; Wright 1996).**
   - Perry's 324-point spherical anechoic measurements prove **quadrupoles ($l \ge 2$) are negligible below 2 kHz**, so monopole + 3 Cartesian dipoles capture virtually all radiated power.
   - Contrary to `acoustic_body.h`'s current `pow(f/400, 0.35)` boost, true power-transfer radiation efficiency $\eta = \Pi/P$ peaks in **200 Hz – $T(3,1)$ (450–600 Hz)** at mean **0.65** (peaking at **0.94–0.99**), then **collapses to $<0.2$ above $T(3,1)$** (mean **0.06–0.08** over 600–2000 Hz, **0.015–0.04** over 1500–2000 Hz).
   - Adding far-field dipole ($\dddot{q}/c$) and near-field reactive dipole ($\ddot{q}/r$) terms automatically produces authentic 3D directivity, close- vs. far-mic tonal shifts, on-axis $T(2,1)$ nulls, and player-vs-audience stereo perspectives.

2. **Decouple Cavity Coupling Area $A_{\text{cav}}$ from Radiation Area $A_{\text{rad}}$, and Offset the LF Triplet Sources in 3D (Wright 1996; Perry 2015; Christensen & Vistisen 1980).**
   - Wright proved that plugging SPL-fitted areas $A_t, A_b$ directly into the cavity coupling matrix $\alpha_{ij} = \mu A_i A_j$ over-splits the triplet by **25–50 Hz**; cavity coupling requires **$A_{\text{cav},t} \approx 0.8 A_{\text{rad},t}$** and **$A_{\text{cav},b} \approx 0.4 A_{\text{rad},b}$**.
   - Perry proved that even $T(1,1)_1$ and $T(1,1)_2$ are **not pure monopoles**: dipoles carry **32% of radiated power at $T(1,1)_1$** (including Weinreich's sound-hole sum-rule $z$-dipole) and **18% at $T(1,1)_2$** (front/back $x$-dipole). Giving the top plate, soundhole, and back plate physical 3D offsets ($\Delta z \approx 14\text{ cm}, \Delta x \approx 10\text{ cm}$) reproduces both effects automatically.

3. **Make the Asymmetric $T(1,2)_2$ Mode (~390–440 Hz) a First-Class Radiator & Preserve Signed Modal Polarities $A_n$ (Meyer 1983; Perry 2015; Wright 1996).**
   - **Independent convergence:** In Meyer's 15-guitar listening study (88%–97% predictive accuracy), the top 3 quality predictors are all $T(1,2)_2$: peak level $L_3$ ($r=0.73$), prominence $\Delta L_3$ ($r=0.69$), and **high $Q_3$** ($r=0.64$). In Perry's anechoic measurements, $T(1,2)_2$ (in-phase with the 2nd internal air mode) reaches **$\eta = 0.94\text{–}0.99$**, while anti-phase $T(1,2)_1$ sits at **0.08–0.19**.
   - Wright's listening tests establish the perceptual hierarchy **$A > m > f \gg Q$** and show that **signed $A_n$ polarity** ($T(1,1) > 0$; $T(1,2), T(3,1)$ and most mid modes $< 0$) creates the constructive midband plateau and sets perceived global brightness/loudness via the positive high-frequency residual $\sum (A_n/m_n) \in [+0.24, +1.08]\text{ m}^2/\text{kg}$.
   - **Damping asymmetry:** High-quality guitars need **heavy damping (low $Q_1$)** on $A_0$ for bass evenness, moderate $Q_2$ on $T(1,1)_2$ without back-plate splitting, and **very light damping (high $Q_3$)** on $T(1,2)_2$.

4. **Calibrate the Hand-Set Steel-String Dreadnought Preset from Measurements (Carruth; Perry 2015; Nicoletti 2021/2022).**
   - `acoustic_body.h` flags `AcousticDreadnought` as unmeasured/hand-set. Measured steel-string benchmarks show: **~3× lower vertical bridge admittance** than classical guitars (0.5 vs. 1.5–1.8 s/kg), suppression of the 350–400 Hz longitudinal bridge-rocking peak by X-bracing, stronger relative back-plate participation, and a **lower monopole-to-dipole crossover (~300 Hz vs. ~450 Hz classical)**.
   - Anti-wolf-note rules (Meyer 1983; Nicoletti 2022): place $T(1,1)_1$ **>25 cents** and $T(1,1)_2$ **>20 cents** away from all chromatic notes; avoid an exact 2:1 octave ratio between them; place an active back $T(1,1)_3$ ~3 semitones above $T(1,1)_2$.

5. **Add Saddle-Height Bridge-Rocking Torque & Wound/Nylon Longitudinal Wave Calibration (Carruth; Wright 1996; Jansson 1983).**
   - `HANDOFF.md` noted `PhysicalGuitar` lacks a bridge-rocking component in break-angle forcing. Carruth's piezo bridge experiments prove that **raising saddle height disproportionately increases octave-doubled tension-change ($\Delta T$) driving via bridge-rocking leverage**, far more than a ~5° neck/top angle alone.
   - Measured longitudinal fundamentals: plain steel **~3.8–3.9 kHz**, **wound steel 1.41–2.35 kHz** (windings mass-load the core without adding axial stiffness!), **nylon 596–2466 Hz** (with stress-dependent Young's modulus "dogleg"). On classical D3, the 7th partial (~1028 Hz) can collide with the longitudinal mode (~1020–1070 Hz) and top-to-back air mode (~1055 Hz) to cause a split-peak "mystery buzz."
   - Jansson (1983) proves the **initial static bridge preload release ("body knock/thump")** is essential for realistic pluck attacks, while Wright warns that an idealized delta impulse over-exaggerates this thump relative to a realistic 10–50 ms finger/pick release.

6. **Keep Discrete Body Modes Through at Least 600–1000 Hz & Model In-Plane Symmetric-Mode Energy Sinks (Wright 1996; Perry 2015).**
   - Wright's listening tests prove truncating above $T(1,1)$ (scores 2.5–2.9/3) or even above $T(1,2)$ (1.2–2.6/3) produces obvious timbral errors; retain **10–15 discrete modes through ~1 kHz** before transitioning to the modal-overlap continuum ($>2\text{ kHz}$ where $\Delta f < f_r/Q$, Jansson p. 38).
   - Both Wright (Ch. 6.3.3: >100% horizontal string motion induced near $T(2,1)$ from purely vertical drive!) and Perry ($Y_{xy} \approx Y_{xx}$ at $T(2,2)$ 540 Hz; peak $Y_{xy}$ at $T(2,1)$) show that symmetric dipole modes act as **in-plane mechanical energy sinks** with weak monopole radiation.

7. **Verify & Extend `ElectricPath` Passive Electronics and Pickup Nonlinearity (Lähdevaara 2014; Perov et al. 2016).**
   - **Critical ZDF topology rule:** Never lump cable capacitance $C_{\text{cab}}$ in parallel with $C_P$ ahead of the volume pot — placing $C_{\text{cab}} \| R_{\text{in}}$ **after** the volume wiper ($R_{V1}, R_{V2}$) is what physically produces **volume-pot treble roll-off**! (A 3-node ZDF solver captures $>99.9\%$ of Lähdevaara's exact 5-node cable model, and easily supports optional **treble-bleed $C_V$** across $R_{V1}$ and **Hi $1\text{ M}\Omega$ / Lo $68\text{ k}\Omega$ amp input**.)
   - **Pickup calibration:** Validate `computeStringEmf` against Lähdevaara's **Table 3.1** (exact horizontal centerline even-harmonic distortion ratios vs. amplitude $0.1\text{–}3.1\text{ mm}$) and support realistic small pole-piece lateral misalignment ($0.5\text{–}1.5\text{ mm}$), which dramatically alters horizontal fundamental vs. 2nd-harmonic balance. For future eddy-current losses (covers/baseplates), Lähdevaara's Ch. 8.2 Foster parallel $R_k\|L_k$ ladder offers a clean passive topology.

8. **Ground Electric Guitar Solid-Body Structural Presets in Measured Wood Damping & Coupling Data (Jasiński et al. 2021; Ryniewicz et al. 2024; Carruth).**
   - Jasiński et al. measured **>5 dB harmonic-level shifts** and **91.7% 2AFC audibility** across 4 solid-body plank woods (with methodological caveats noted below), while Ryniewicz et al. measured solid-body piezo damping decrement **$\xi = 0.009$ (ash) vs. $\xi = 0.020$ (walnut)** (~2.2× faster body decay) alongside 3-axis orthotropic moduli for ash, oak, walnut, lime, and fir.
   - Carruth explains why solid-body guitars bunch lower neck-body nodal lines near the bridge (long sustain) whereas electric basses place the bridge on an active antinode (more dead spots and bridge-induced intonation pull).

---

## 3. Detailed Review by Topic & Paper

### 3.1 Acoustic Guitar Low-Frequency Coupling & Body Modes

#### A. Christensen & Vistisen (1980) — *Simple Model for Low-Frequency Guitar Function* (`Christensen_Simple_model_low_frequency_1980.pdf`, 9 pp.)
The foundational paper behind `AcousticBody::LowFreqTriplet`. Key quantitative formulas and 9-guitar measurements (including 4 master-luthier guitars):
- **Coupled oscillator equations** (rigid-back 2-DOF, outward positive $x_p, x_h$, $\Delta p = -\mu(A x_p + S x_h)$, $\mu = \rho c^2 / V$):
  $$m_p \ddot{x}_p = F - (k_p + \mu A^2)x_p - R_p \dot{x}_p - \mu S A x_h, \qquad m_h \ddot{x}_h = -\mu S^2 x_h - R_h \dot{x}_h - \mu S A x_p$$
- **Exact frequency invariants:**
  $$f_+^2 + f_-^2 = f_p^2 + f_h^2, \qquad f_p^2 = f_{p,0}^2 + f_a^2 \quad \left(f_a = \frac{1}{2\pi}\sqrt{\frac{\mu A^2}{m_p}}\right), \qquad f_\pm^2 = \frac{f_p^2 + f_h^2}{2} \pm \frac{1}{2}\sqrt{(f_p^2 - f_h^2)^2 + 4 f_c^4}$$
  where **$f_h$ is the antiresonance in top-plate mobility** (122–135 Hz) — *not* the first SPL peak $f_-$ (90–120 Hz)! Naive Helmholtz calculations ($V=13\text{ L}, d=88\text{ mm} \to 142\text{ Hz}$) overestimate $f_h$ because real guitar body shape and soundhole location lower it.
- **Far-field SPL & 4th-order high-pass roll-off:**
  $$p = -\frac{i\omega\rho}{4\pi R}(A u_p + S u_h) = -\frac{i\rho}{4\pi R}\frac{A}{m_p} F \frac{\omega^4}{(\omega^2 - \omega_+^2 + i\omega\gamma_+)(\omega^2 - \omega_-^2 + i\omega\gamma_-)}$$
  Below $f_h$, plate and soundhole move 180° out of phase (volume short-circuit); above $f_h$ they move in phase (reflex boost). Fractional SPL weights are $(f^2/f_h^2 - 1)$ for the top plate and $-f^2/f_h^2$ for the soundhole.
- **Loss mixing:** Even if Helmholtz air losses were zero ($\gamma_h = 0$), coupling mixes $\gamma_p$ into $\gamma_-$ (e.g., $Q_+ = 20 \implies Q_- = 56$). Pure acoustic radiation accounts for **1/4 to 1/3 of total damping** ($Q_{\text{rad},h} \approx 85.2$, $Q_{\text{rad},p} \approx 75.5$ for a typical guitar).
- **Measured parameter ranges (9 classical guitars):**
  - $f_- \in [90, 120]\text{ Hz}$ (**92–102 Hz** on best guitars); $f_h \in [122, 135]\text{ Hz}$; $f_+ \in [170, 250]\text{ Hz}$.
  - Characteristic example: $f_-=100, f_h=123, f_+=214\text{ Hz} \implies f_p=201.7, f_c=112, f_{p,0}=174, f_a=102\text{ Hz}$.
  - Coupling ratio $f_c / f_h \in [0.7, 0.9]$ (across 83 Meyer + C&V plate measurements).
  - Equivalent mass $m_p \in [60, 110]\text{ g}$ (typical 80 g; warning: measuring mass-loading shift on $f_+$ rather than $f_p$ overestimates $m_p$ by **~30%**).
  - Equivalent piston area $A \approx 550\text{ cm}^2$ (**50–60%** of the 865–900 $\text{cm}^2$ lower bout, matching Caldersmith's 52% mean displacement).
  - **Figure of merit $A/m_p$:** mean **$8.6 \pm 3.7\text{ cm}^2/\text{g}$** (range 1.9–14.8; top 3 guitars: **8.4–11.2 $\text{cm}^2/\text{g}$**).
  - **Quality factors:** $Q_+ = 24.3 \pm 5.6$ (15.5–34.8); $Q_- = 16.5 \pm 6.7$ (6.5–29, higher on better guitars).
  - Flexible back plate splits $f_+$ (visible as extra resonance around 230–240 Hz when back is free, disappearing when damped on rockwool).

#### B. Firth (1977) — *Physics of the Guitar at the Helmholtz and First Top-Plate Resonances* (`Firth_Physics-of-the-guitar_1976.pdf`, 6 pp.)
- Demonstrates the **bass-reflex loudspeaker equivalent circuit** (series top-plate branch + parallel cavity/rose branch) on a Levin LG-17 guitar in an anechoic chamber.
- **Measured Levin LG-17 parameters:**
  - $A_0$: $f = 89.6\text{ Hz}, Q = 30$ (rises to $90.6\text{ Hz}, Q = 22$ with top damped); mobility antiresonance at $110\text{ Hz}$.
  - $T_1$: $f = 178.6\text{ Hz}, Q = 37.2$ (drops to $163.6\text{ Hz}, Q = 21$ with soundhole closed); $T_2 = 205\text{ Hz}$.
  - Equivalent series input-impedance elements at bridge center: $M = 0.53\text{ kg}, C = 6\times 10^{-6}\text{ m/N}, R = 10\text{ Ns/m}$ at $A_0$; $M = 0.31\text{ kg}, C = 2.5\times 10^{-6}\text{ m/N}, R = 9.5\text{ Ns/m}$ at $T_1$.
- **Phase & bass-reflex boost:** Below $f_{A0}$, rose and top plate are $180^\circ$ out of phase (dipole short-circuit, steep low-end roll-off of 18 dB/oct overall); above the antiresonance they become nearly in phase, yielding **~+5 dB enhancement** over a closed-box guitar across 1–2 octaves.
- **Chladni maps:** Top plate modes at 90, 179, 205, 249, 271, 316, 391, 482 Hz; back plate moves at 89 and 179 Hz, with own modes at 250, 316, 391, 405, 447, 478, 540 Hz.

#### C. Richardson (2010) — *Mode Studies of Plucked Stringed Instruments: Holographic Interferometry* (`Proceedings-ViennaTalk2010-Holographic-Interferometry_2010.pdf`, 4 pp.)
- **Mode hierarchy & bracing:** Because spruce soundboards are stiffer along the grain, conventional Torres guitars (BR11: 103, 215, 268, 436, 553 Hz) divide **across the width** ($T(2,1)$) *before* dividing longitudinally ($T(1,2)$). Dense **lattice bracing** (Paul Fischer PF958: 109, 248, 369, 522, 606, 672 Hz) stiffens cross-grain enough to **reverse the mode hierarchy** (longitudinal division occurs after transverse division).
- **Asymmetric "nodal bar" (BR8: 85, 195 Hz):** Shifts the $T(2,1)$ nodal line off the bridge centerline toward the bass strings, radically altering per-string bridge input admittance — reinforcing the need for per-string $\phi_m(x_s)$ in `AcousticBody`.
- **Bridge position (lute/oud vs. guitar):** Placing the bridge far down the lower bout (lute/oud) couples strings to a much less mobile zone than the modern guitar's centered lower-bout bridge.
- **Clamped-plate bracing sweep (Fig. 10, 5 patterns, no cavity):** Fundamental $f_{1,1}$ spans **150–238 Hz**, effective mass **$m \in [54, 88]\text{ g}$**, and free-plate **$Q \in [60, 94]$** — subtle mode-shape changes significantly alter both $m_{\text{eff}}$ and displaced air volume.

#### D. Nicoletti & Ausiello (2021) — *FEM Simulations of Acoustic Soundboards* (`Fem_Sim_030122.pdf`, 12 pp.)
- **Orthotropy is mandatory:** For quarter-sawn western red cedar ($\rho \approx 370\text{ kg/m}^3$ nominal, $500\text{ kg/m}^3$ in COMSOL fit), isotropic $E = 3\text{ GPa}$ mis-predicts the 3rd (longitudinal) clamped-plate mode at ~550 Hz instead of measured 295 Hz. Switching to orthotropic $E = (1, 10, 1)\text{ GPa}$ ($E_y/E_x = 10$) accurately recovers the first 6 modes and shapes.
- **Bracing & cavity repulsion:** Adding X-bracing shifts unbraced $T(1,1)$ from ~60 Hz to **135 Hz** (over an octave); assembling the top onto the complete guitar box with Helmholtz cavity coupling repels $T(1,1)_2$ upward from **135 Hz $\to$ 180 Hz**, while **higher-mode frequency ratios relative to $T(1,1)_2$ remain preserved**.
- **Design target:** A 20% lighter symmetric falcate/parallel bracing pattern matched X-bracing's modal spacing while increasing actuator efficiency.

#### E. Nicoletti (2022) — *Measuring and Tuning the Performances of the Acoustic Guitar* (`Measuring_Eng_060222.pdf`, 30 pp.; Italian twin `Misura_Ita_070222.pdf`)
- **Three-mode acoustic tuning targets (Cardiff nomenclature):**
  - **Blues / mid-focused:** $T(1,1)_2 \approx 200\text{ Hz}$, light reactive top.
  - **Strumming / mid-bass power:** $T(1,1)_1 > 100\text{ Hz}$, $T(1,1)_2 \in [180, 200]\text{ Hz}$.
  - **Fingerpicking / balanced + sustain:** $T(1,1)_1 \approx 95\text{ Hz}$, $T(1,1)_2 \approx 180\text{ Hz}$ (higher $m_{\text{eff}} \implies$ fewer wolf notes, more sustain).
- **Wolf-note & octave avoidance rules:** Tune $T(1,1)_1, T(1,1)_2, T(1,1)_3$ to **1 Hz accuracy** midway between adjacent equal-temperament semitones (around 90 Hz, F2–F#2 is only 5.19 Hz). Avoid an exact octave (2:1) ratio between $T(1,1)_1$ and $T(1,1)_2$ (space 1–2 semitones away from octave). Place an active back $T(1,1)_3$ **~3 semitones above $T(1,1)_2$** (in-phase radiation; too close muddies $T(1,1)_2$; thin-back gypsy guitars can even invert top/back order).
- **Physical sensitivities:** $\pm 3\text{ mm}$ soundhole diameter $\to \pm 2\text{ Hz}$ on $T(1,1)_1$; $+25\text{ g}$ at bridge $\to -10\text{ Hz}$ on $T(1,1)_2$ (for ~70 g effective mass; active top mass $\approx 60\text{–}70\%$ of total soundboard mass); $+150\text{ g}$ rim mass $\to -2\text{ Hz}$ on $T(1,1)_2$ via edge impedance decoupling.
- **Repeatable workshop IR/RTA protocol (useful for `PhysicalGuitar`'s user IR slot in Roadmap §2.1):** UMIK-1 omni mic at **25 cm** from bridge (80 cm above floor), damped tuned strings, suspended neck, 32k FFT, Hann window, 50% overlap, 32 hammer taps on bridge pins ($\pm 0.5\text{ Hz}, \pm 1\text{ dB}$ repeatability). Near-field placement (flush with rosette or 2 cm from back) isolates $T(1,1)_1$ and $T(1,1)_3$; increasing mic distance (25 cm $\to$ 50 cm $\to$ 1 m) visibly shifts higher-order mode balance and room reflections.

---

### 3.2 Acoustic Guitar Quality Criteria, Construction & Psychoacoustics

#### F. Jansson (Ed.) & Meyer (1983) — *Function, Construction and Quality of the Guitar* (`kma38-ocr.pdf`, Royal Swedish Academy of Music No. 38, 106 pp.)
- **String plucking, dual-polarization & initial body knock (Jansson, pp. 12–26, 41–46):**
  - Normal pluck range: $1/3$ to $1/10$ of string length from bridge. Angled pluck superposes perpendicular (loud attack, fast decay) and parallel (weak attack, long sustain via bridge-height lever coupling to $T(2,1)$) polarizations.
  - **Initial static bridge preload release ("body thump"):** Jansson's synthesis experiment (Sound Example 3, p. 14) proved that a partial spectrum alone sounds unnatural until the brief, weak initial body-mode impulse from static preload release is included.
  - **Measured partial decay rates (E3 165 Hz, 6th string 12th fret):** Partials 1–3 decay at **~15 dB/s**, mid partials **~50 dB/s**, highest partials **~75 dB/s** (14 partials at 0 s $\to$ 9 at 0.2 s $\to$ 7 at 0.4 s).
  - **Overcompensation paradox (pp. 21–22):** On E5 (660 Hz), a high-quality guitar decayed **~15 dB/s faster** than a medium-quality guitar, yet remained **~10 dB louder at $t=1\text{ s}$** (+25 dB initial SPL), giving **50% longer audible duration** to $-50\text{ dB}$ (1.2 s vs. 0.8 s)!
  - **Higher cavity air modes (Jansson 1977, pp. 36–37):** Measured at **370, 540, 760, 980, 1000 Hz**; the **370 Hz** internal longitudinal cavity mode couples directly with the 3rd top-plate mode (~400–460 Hz).
  - **High-frequency modal overlap (pp. 38, 45):** Above **~2 kHz**, mode spacing falls below modal bandwidth ($\Delta f < f_r/Q$), forming a diffuse continuum governed by modal density and internal loss.
- **Meyer's 15-Guitar Listening Study & 19 Objective Quality Criteria (pp. 48–72):**
  - Combining all 19 criteria predicts subjective quality across 15 classical guitars with **$r = 0.88$** (**$r = 0.97$** excluding one guitar with string pitch-drift). Resonance ranges: $f_1 \in [95, 112.5]\text{ Hz}$, $f_2 \in [184, 242.5]\text{ Hz}$, $f_3 \in [390, 440]\text{ Hz}$.
  - **Top 8 Primary Quality Criteria & Quantitative Targets:**
    1. **$L_3$ ($r = 0.73$)** — Maximize peak level of 3rd resonance (~390–440 Hz, $T(1,2)_2$). Requires asymmetric upper/lower lobes + bridge offset from nodal line (pp. 76–78).
    2. **$\Delta L_3$ ($r = 0.69$)** — Maximize prominence/rise of 3rd resonance.
    3. **$Q_3$ ($r = 0.64$)** — **Maximize $Q_3$ (minimal damping!)**; prolonged ringing at ~400 Hz improves almost all musical pieces.
    4. **$L_{80\text{–}125}$ ($r = 0.59$)** — Maximize mean 1/3-oct level in 80–125 Hz.
    5. **$L_{250\text{–}400}$ ($r = 0.58$)** — Maximize mean level in 250–400 Hz (favorable in *all* styles including fast passages).
    6. **$L_{315\text{–}500}$ ($r = 0.57$)** — Maximize mean level in 315–500 Hz.
    7. **$L_2$** — Maximize peak level of 2nd resonance (~184–242.5 Hz) with **no back-plate split cleft ($\Delta L_2$ minimized)**.
    8. **$Q_1$** — **Minimize $Q_1$ (maximal damping on $A_0$!)** so low-register bass notes stay even.
  - **Key Spectral-Balance Guardrails:**
    - **Sonority-to-clarity tilt ($\Delta L_{1000}$):** $\text{mean}(80\text{–}1000\text{ Hz}) - \text{mean}(1250\text{–}3150\text{ Hz}) \le \mathbf{6\text{ dB}}$ (exceeding 6 dB sounds feeble/blurred).
    - **Avoid jump above 1250 Hz ($\Delta L_{1250}$):** Sharp rise at 1.6–2 kHz sounds nasal/harsh.
    - **Chromatic detuning:** Keep $f_1$ **>25 cents** and $f_2$ **>20 cents** from any tempered semitone. Meyer explicitly found **no benefit** to an exact 2:1 octave ratio between $f_1$ and $f_2$ (refuting Letowski & Bartz 1971).
    - **Formant & attack bands:** Strong **800–1250 Hz** (vowel "a" clarity), moderate **630 Hz** ("ö"), and crisp **4–8 kHz** attack incisiveness.
  - **Construction perturbation rules (pp. 78–96):** Per McIntyre & Woodhouse (1978), adding bridge mass increases $Q_2$ (and $Q_1$) but **decreases $Q_3$**; gluing the bridge drops $L_{80\text{–}125}$ by **~3 dB**, and each added fan strut drops $L_{80\text{–}125}$ by **~1 dB** (optimal 5–7 diverging struts; removing heavy bridge wings boosts nearly all criteria).

#### G. Howard Wright (1996) — *The Acoustics and Psychoacoustics of the Guitar* (`Wright Howard ... 1996.pdf`, 270 pp.)
- **Modal Oscillator & Coupled 3-DOF Formulation (Ch. 4, App. A):**
  - Each body mode has 4 parameters: $(f_0, m, Q, A)$ with **signed** effective piston area $A = \Delta V / x_{\text{drive}}$.
  - Single-mode radiated pressure $p(\omega) = F \frac{A}{m} \frac{\rho}{4\pi r} \frac{\omega^2}{\omega_0^2 - \omega^2 + i\gamma\omega}$ approaches a **frequency-independent high-frequency plateau $\propto A/m$** for $\omega \gg \omega_0$.
  - **Inter-modal phase polarity:** Opposite signs of $A$ between adjacent modes (e.g., $T(1,1) > 0$, $T(1,2) < 0$) create constructive interference (broad plateau) between them and partial cancellation above; same signs create a deep antiresonance notch between them.
  - **Cavity-coupling vs. radiation area decoupling (Ch. 5.5, pp. 112–113):** Using on-axis SPL-fitted $A_t, A_b$ directly in the cavity coupling matrix over-splits the $(1,1)$ triplet by 25–50 Hz; matching the open-soundhole guitar required **$A_{\text{cav},t} \approx 0.8 A_{\text{rad},t}$** and **$A_{\text{cav},b} \approx 0.4 A_{\text{rad},b}$**.
  - **Fluid loading caveat (Ch. 4.5, pp. 83–87):** Baffled-piston fluid loading lowers $T(1,1)_{2,3}$ by 5–10 Hz and trims peaks 3–5 dB, but breaks down for higher modes where $|A| = |\Delta V/x_{\text{drive}}|$ exceeds the physical plate area.
- **8-Guitar Measured $A/m$ & Modal Benchmark Dataset (Tables 5.1–5.8, 7.1, 7.6, 8.1–8.2):**
  - Typical coupled spreads across guitars: $T(1,1)_1$: **91–117 Hz**, $T(1,1)_2$: **185–234 Hz**, $T(2,1)$: **213–292 Hz**, $T(1,2)$: **360–460 Hz**, $T(3,1)$: **415–537 Hz**. Humidity drift on BR2 over weeks: **$\pm 5\%$ ($\pm 1$ semitone)** in $f$, up to **$2\times$** in $Q$.
  - **$T(1,1)$ dominates radiative strength:** $A/m \in [+0.68, +1.40]\text{ m}^2/\text{kg}$ (3–10× larger than any other mode); almost all higher modes ($T(1,2), T(3,1)$, etc.) have **negative $A/m$** ($-0.03$ to $-0.30$); **all 8 guitars** have positive residual $\sum A/m \in [+0.24, +1.08]\text{ m}^2/\text{kg}$.
  - **Bridge-position dependence (BR2, Tables 5.1–5.6):** $T(2,1)$ shifts from $m = 0.20\text{ kg}, A = +0.010\text{ m}^2$ (Low E) to $m \approx 3\text{–}9\text{ kg}$ (G string on nodal line) to $m = 0.39\text{ kg}, A = -0.018\text{ m}^2$ (Top E)!
  - **Free-string decay & $Q_n$ (rigid bar, Tables 6.1–6.2, p. 124):**
    - B3 (247 Hz) $1/e$ decay $\tau$: Nylon 0.78–0.83 s (1st) / 0.37–0.39 s (5th); Gut 0.89–0.90 s; **Steel 3.12 s / 1.33 s (~4× nylon!)**.
    - Partial-by-partial $Q_n$ ($n=1\dots 20$): Nylon B3 $Q \approx 580\text{–}1920$; wound A2 (110 Hz) $Q \approx 2390\text{–}5380$. Varying string $Q_n$ by $2\times$ across partials 1–20 was **imperceptible** in preliminary tests (p. 148).
    - **Vertical-to-horizontal bridge coupling (Ch. 6.3.3, pp. 135–137):** Purely vertical drive on low E2 induced **~50%** horizontal motion near $T(1,1)_1$ (97 Hz) and **>100% (up to ~160%)** near $T(2,1)$ (~240 Hz)!
- **Psychoacoustic Listening Tests (Tests 1–4 across TOP26, BR2, BR1; general listeners & conservatory guitarists scored identically!):**
  - **Sensitivity ranking:** **$A > m > f \gg Q$**; mode hierarchy: **$T(1,1) > T(1,2) \sim T(3,1) > T(1,1)_1\text{ (Helmholtz)} \gg B(1,1)$**.
  - **Global vs. local:** $A$ and $m$ act **globally** across the entire fretboard (via residual $\sum A/m$, controlling loudness & brightness; decreasing $m_t$ by 33% is strongly audible while $+50\%$ is near threshold). $f$ and $Q$ act **locally** ($\pm 20\text{–}30\text{ Hz}$ around a mode, affecting scale evenness and body-knock pitch).
  - **Body $Q_n$ insensitivity:** Even a **3× change** in $Q_t$ produced $<1\text{ dB}$ partial change and was nearly imperceptible (score 0.09/3 on low notes, subtle 0.59/3 attack-thud change on mid notes) — $Q_n$ only matters strongly for **wolf-note decay** ($K = \frac{2Q_b}{n\pi}\sqrt{2m/M} > 1$, where split peaks inherit $2Q_b$) and unmasked body-knock decay.
  - **Back-plate $B(1,1)$ insensitivity:** $\pm 26\%$ in $f_b$ or $\times/\div 3$ in $m_b$ scored near the identical-pair noise floor (0.37–0.63 vs. 0.27 baseline).
  - **Mode-count truncation:** Removing modes $>T(1,1)$ caused the **largest error in all tests** (2.48–2.89/3 — overly loud/bright because negative-$A$ higher modes vanish); removing modes $>T(1,2)$ remained clearly audible (1.24–2.56/3). Retain at least **10–15 discrete modes through ~1 kHz**.

---

### 3.3 3D Sound Radiation & Directivity

#### H. Ian Perry (2014/2015) — *Sound Radiation Measurements on Guitars and Other Stringed Musical Instruments* (`2015PerryIAphd.pdf`, 218 pp.)
Measured 4 classical guitars (BR2, BR1, DLC, MAL), an experimental adjustable-bridge-bar guitar, 2 steel-string guitars (X10 carbon-fibre, S&P wooden X-braced), a violin (80–5000 Hz), a banjo, and an oud using a 324-point two-sphere ($r_1=0.45\text{ m}, r_2=0.71\text{ m}$) anechoic spherical-harmonic rig + 3D scanning laser vibrometry.
- **Multipole framework & exact time-domain synthesis equation:**
  Quadrupole power $\Pi_Q$ is **negligible** across all guitars and the violin below 2 kHz! Thus **4 real coefficients per mode $(G_{00}, G_{1x}, G_{1y}, G_{1z})$** completely reconstruct the 3D field at virtual mic $(r, \hat{\mathbf{u}})$:
  $$p(r,\hat{\mathbf{u}},t) = \frac{\rho_0}{4\pi r}\sum_m \left[G_{00,m}\ddot{q}_m(t-\tau_r) + \frac{\mathbf{G}_{1,m}\cdot\hat{\mathbf{u}}}{c}\dddot{q}_m(t-\tau_r) + \frac{\mathbf{G}_{1,m}\cdot\hat{\mathbf{u}}}{r}\ddot{q}_m(t-\tau_r)\right]$$
  with orthogonal acoustic powers $\Pi_S = \frac{\rho_0\omega^2}{4\pi c}S_\omega^2$, $\Pi_D = \frac{\rho_0\omega^4}{12\pi c^3}D_\omega^2$, and true power-transfer efficiency $\eta(\omega) = \Pi(\omega)/P(\omega) \in [0,1]$ (unlike baffled-piston $R_{\text{eff}}$, which climbs past 1 above $f_{\text{crit}}$).
- **Three frequency regimes of classical guitar radiation efficiency $\eta$:**
  1. **80–200 Hz (LF Triplet):** Monopole-dominated, **but not pure monopole**: dipoles carry **32% of power at $T(1,1)_1$** (front/back $x$-dipole + Weinreich sound-hole sum-rule $z$-dipole decaying as $\omega^{-2}$) and **18% at $T(1,1)_2$**. Peak $\eta$ occurs at the **bridge admittance antiresonance** (~113 Hz) *between* $T(1,1)_1$ and $T(1,1)_2$, not at modal peaks. Neck-bending mode (~75 Hz) absorbs $P$ with $\eta \approx 0$ (non-radiating dipole).
  2. **200 Hz – $T(3,1)$ (~450 Hz BR1/BR2; ~580 Hz DLC) — Peak Efficiency Plateau:** Highest $\eta$ of the entire instrument (**mean 0.65** on BR2; peaks **0.6–0.99**). Monopole still dominates via (i) LF triplet residual and (ii) unequal anti-nodal areas on $B(1,2)_1$ (227 Hz), $T(1,2)_2$ (**$\eta = 0.94\text{–}0.99$**, coupled in-phase with 2nd air mode), and $T(3,1)$ (446–579 Hz). Sharp $\eta$ notches occur at symmetric dipoles: $T(2,1)$ ($\eta = 0.04\text{–}0.07$, on-axis front null, pure $y$-dipole that rotates across 206–211 Hz via LF residual interference) and $T(1,2)_1$ ($\eta = 0.08\text{–}0.19$, anti-phase with 2nd air mode).
  3. **Above $T(3,1)$ (~450–600 Hz to 2000 Hz) — Dipole-Dominated Collapse:** Verified causally by thinning the cross-grain bridge bar ($T(3,1): 667 \to 609 \to 574\text{ Hz}$ directly collapsed $\eta(600\text{ Hz})$ from $0.5 \to 0.2$). Above $T(4,2)$ (~537 Hz), **$\eta < 0.2$ almost everywhere** (except isolated odd-lobe $T(5,1)$ at ~700 Hz): mean **0.043–0.080** across 600–2000 Hz (BR2 0.080, BR1 0.068, DLC 0.060, X10 0.050, MAL 0.043), dropping to **0.015–0.040** in 1500–2000 Hz. Acoustic power $\Pi$ drops $\ge 10\times$ above 450 Hz and another $10\times$ above 1300 Hz even though mechanical input power $P$ stays high.
- **Core physical insight — Symmetry & In-Plane Loss:** Symmetric modes ($T(2,1), T(1,2)_1, T(2,2)$) suffer double penalties: acoustic cancellation AND large in-plane bridge admittance ($Y_{xy}/Y_{xx} \approx 0.18, Y_{xz}/Y_{xx} \approx 0.12$ average on BR2, climbing to $Y_{xy} \approx Y_{xx}$ at $T(2,2)$ 540 Hz) that sinks mechanical power without radiating air.
- **Sound-hole blocking & back plate:** Sealing the soundhole drops BR2's 200–450 Hz mean $\eta$ from **$0.65 \to 0.43$**, halves $T(1,2)_2$ $\eta$ ($0.99 \to 0.46$), raises $T(1,2)_1$ $\eta$ ($0.08 \to 0.14$), and sharply reduces back-plate motion <650 Hz (proving air-cavity mediation). Back-to-top RMS band admittance ratio (80–2000 Hz) is **39%** on BR2 (0.7 vs 1.8 s/kg), **57%** on MAL, and **100%** on unbraced carbon-fibre X10 (0.5 vs 0.5 s/kg).
- **Steel-string vs. Classical (Ch. 8):** Stiffer steel-string tops show ~3× lower admittance (0.5 vs 1.5–1.8 s/kg) and a **lower monopole-to-dipole crossover (~300 Hz vs. ~450 Hz classical)** because the stiffer top weakens the LF triplet residual monopole.

---

### 3.4 String Physics, Nonlinearity & Expressive Articulations

#### I. Alan Carruth — *String Theory* (`Carruth_StringTheory.pdf`, 17 pp.)
A treasure trove of benchtop piezo-bridge measurements resolving physicist-vs-luthier debates:
- **Transverse vs. tension-change waveforms:** Constant-force wire-break plucks on a rigid persimmon T-beam directly confirm an asymmetric square-wave transverse force (duty cycle = pluck position) accompanied by a twice-fundamental ($2f_0$) triangular tension bump ($\Delta T \ge 0$) modulated by a regular **longitudinal standing wave**.
- **Measured longitudinal fundamentals $f_{L,1}$ (rosined-rag excitation, p. 11):**

| String | D'Addario Pro-Arte (Nylon Hard) | LaBella 2001 (Nylon X-Hard) | Steel Dread (No-Name) | Elixir Medium (Steel) |
|---|---:|---:|---:|---:|
| **E2** (6th) | 596 Hz | 818 Hz | 1450 Hz | 1408 Hz |
| **A2** (5th) | 780 Hz | 1070 Hz | 1600 Hz | 1484 Hz |
| **D3** (4th) | 1020 Hz | *(1816? — see note)* | 1850 Hz | 1804 Hz |
| **G3** (3rd) | 1700 Hz | 1816 Hz | 2350 Hz | 2232 Hz |
| **B3** (2nd) | 1858 Hz | 2427 Hz | 3860 Hz | 3855 Hz |
| **E4** (1st) | 2414 Hz | 2466 Hz | *(broke)* | 3786 Hz |

*(Note: OCR of LaBella column had 5 values aligned against 6 rows—818, 1070, 1816, 2427, 2466 Hz—likely missing E2 or A2; the physical pattern is unambiguous: wound steel strings sit 2–2.7× below plain steel ~3.8 kHz because wrap mass loads the core without adding axial stiffness, while plain nylon longitudinal pitch rises with tension due to a multi-bond stress-dependent Young's modulus "dogleg"!)*
- **Classical D-string "mystery buzz" (pp. 11–12):** The 7th partial of D3 (~1028 Hz) coincides with its longitudinal mode (~1020–1070 Hz) and the top-to-back internal air resonance (~1055–1060 Hz), producing a split peak. Multiscale ("fanned-fret") guitars shift $f_{L,1}$ independently of $f_{T,1}$, altering these coincidences.
- **Nylon vs. steel HF energy & inharmonicity (pp. 8–9):** Averaged over the first second, nylon carries ~half steel's total energy (more concentrated in the fundamental) and rolls off sharply above **6 kHz**, whereas steel stays strong to **8 kHz** with energy remaining at **10–12 kHz**. Classical G3 9th partial measured **+6.9 Hz** sharp vs. E4 **+3.1 Hz** sharp.
- **Torsional waves (p. 12):** Strobe + glitter tests show plucking excites torsional modes that phase-lock to transverse harmonics and decay rapidly (attack-transient color only; far less significant than in violins).
- **Bridge admittance, rocking leverage & intonation pull (pp. 13–17):**
  - Classical vertical bridge admittance is **~3× higher** than a dreadnought; classical longitudinal admittance approaches vertical around **350–400 Hz** (bridge rocking), which X-bracing suppresses on a dreadnought.
  - **Saddle height vs. neck angle:** Raising saddle height disproportionately injects octave-doubled $\Delta T$ energy via **bridge-rocking torque**, whereas a ~5° neck/top break angle alone (unlike a harp's $\ge 30^\circ$) barely excites even partials on a center pluck.
  - **Polarization splitting & intonation pull:** Near a 195 Hz main top mode, open G3 (196 Hz) splits into **194 Hz (horizontal)** and **199 Hz (vertical)** causing beating; air-mode coupling can pull open A2 sharp so that tuning it to a tuner leaves fretted notes slightly flat.

#### J. Perov, Johnson & Perova-Mello (2016) — *The Physics of Guitar String Vibrations* (`The-physics-of-guitar-string-vibrations.pdf`, 7 pp.)
- Clean undergraduate lab verifying triangular pluck Fourier ratios $b_n/b_1 = \sin(n\pi x_1/L)/(n^2\sin(\pi x_1/L))$ and Faraday pickup velocity scaling $V_n/V_1 = n(y_n/y_1)$ using a passive single-coil pickup at $x_m = 14.8\text{ cm}$ ($L=64.3\text{ cm}$), visibly nulling the 13th harmonic ($13\times 14.8/64.3 = 2.992 \approx 3$).
- **Table I (p. 5)** provides measured $B_2/B_1 \dots B_7/B_1$ across 12 pluck positions (frets 1–12), useful as a clean unit-test reference for `ElectricPath` + `PluckExciter`.

#### K. Koharudin et al. (2023) — *Analysis and Synthesis of Guitar Sounds with Hammer-On* (`Analysis_and_Synthesis_of_Guitar_Sounds_with_Hamme.pdf`, 7 pp.)
- Empirical FFT + 9-partial additive MATLAB study of +1 and +2 semitone hammer-ons on a Yamaha APX600ii steel-string guitar (2.5 N pluck).
- **Useful qualitative observations:** (1) Post-hammer-on amplitude drops sharply, with a **smaller drop on heavier wound strings** (higher $\mu$); (2) the **pre-hammer-on pitch persists weakly** in the post-hammer spectrum (stronger on light strings 1–3, masked on heavy strings 4–6) via residual body/sympathetic ringing; (3) post-hammer damping rate is gentler than initial attack damping; (4) bass strings 5–6 exhibited fret-collision buzz during hammer-on.
- **Methodological caveat:** Table 1 lists open-string fundamentals roughly an octave high (e.g., String 1 = 652 Hz = E5, String 6 = 173 Hz), so treat its raw frequency table as suspect and use only its qualitative trends (our physical Hunt–Crossley hammer-on in `src/core/articulation.h` is already far more physically grounded).

#### L. Tangmongkollert (2025) — *Home-Lab Experiment on Resonance & Beats Using Phyphox* (`1047-for+publish+2025.pdf`, 7 pp.)
- Educational smartphone-lab paper; no new physics equations.
- **Neat sympathetic-resonance regression test (p. 4–5):** Plucking open **B3 (247 Hz)** and muting it at $L/2$ (12th fret harmonic) should kill the 247 Hz fundamental — yet on an unmuted 6-string guitar, **247 Hz persists** because the open **low E2 string's 3rd harmonic (247.2 Hz)** rings sympathetically through the coupled bridge!

---

### 3.5 Electric Guitar Physics, Tonewood, Pickups & Electronics

#### M. Jarmo Lähdevaara (2014) — *The Science of Electric Guitars and Guitar Electronics* (`guibook.pdf`, 628 pp.)
Comprehensive engineering textbook covering strings (Ch. 2), magnetic/optical/piezo pickups (Ch. 3), passive tone/volume circuits (Ch. 4), cables (Ch. 5), analog stompboxes & spring reverb (Ch. 6), tube/SS amps (Ch. 7), loudspeakers (Ch. 8), and tuners (Ch. 9).
- **String nonlinearity, pitch glide & 3-mechanism damping (Ch. 2, PDF pp. 123–186):**
  - Dynamic tension stretch gives initial pitch glide $\frac{f'}{f} \approx 1 + \frac{\overline{\delta L}}{2\Delta L}$: measured **+2.0–2.3% (+35–40 cents)** at $a=7\text{–}8\text{ mm}$ on steel ($\Delta L \approx 2\text{ mm}$) vs. only **~0.3%** on nylon ($\Delta L_{\text{eff}} \approx 16\text{ mm}$).
  - Exact 3-term damping $1/\tau = 1/\tau_1 + 1/\tau_2 + 1/\tau_3$: Stokes air drag ($\tau_1 \propto \rho r^2$ low-$f$, $\propto \rho r^2/\sqrt{f}$ high-$f$ — dominant for thin steel), internal friction ($\tau_2 = \frac{1}{\pi f}\frac{E_1}{E_2}$), and end-support conductance ($\lambda = \frac{F_x}{L}\sum \text{Re}[Y_m]$; frequency shift $\Delta\Omega_n = \frac{F_x}{L}\sum \text{Im}[Y_m]$ — stiffness-dominated support lowers pitch, mass-dominated raises pitch). Measured clamped steel string (230 Hz): $\tau \approx 4\text{–}6\text{ s}$ at 230 Hz $\to 0.3\text{–}0.5\text{ s}$ at 5–6 kHz.
  - Full 3D Morse–Ingard coupled $(\xi, y, z)$ equations + Gough rotating-frame orbital precession.
- **Magnetic pickup field, nonlinearity & RLC impedance (Ch. 3, PDF pp. 187–228):**
  - Typical magnet flux density: $|\vec{B}| \approx 0.1\text{ T}$ (1000 G) within 1 cm of pole surface.
  - Horton & Moore surface-charge cylindrical-pole integral model ($\Phi_B \propto |\vec{B}_S|(z'-z_p)/r^3$, Octave script in App. C).
  - **Horizontal centerline frequency doubling benchmark (Table 3.1, PDF p. 203, $D=13\text{ mm}, z'=3\text{ mm}, z_p=1\text{ mm}$):** Pure horizontal sine over pole center generates **zero odd harmonics** ($f_1, f_3, f_5 = 0$) and even-harmonic ratios relative to $f_2$:
    - $a = 0.1\text{ mm}$: $f_4/f_2 = 0.00078$
    - $a = 1.1\text{ mm}$: $f_4/f_2 = 0.0828, f_6/f_2 = 0.0064$
    - $a = 2.1\text{ mm}$: $f_4/f_2 = 0.2300, f_6/f_2 = 0.0493, f_8/f_2 = 0.0102$
    - $a = 3.1\text{ mm}$: $f_4/f_2 = 0.3697, f_6/f_2 = 0.1278, f_8/f_2 = 0.0426$
  - Strictly linear flux only for $a \lesssim 0.1\text{ mm}$ (EMF roughly linear to $\sim 1\text{ mm}$); hard plucks create "shark's fin" waveforms and centerline humps (confirmed on a Tele bridge clone: $R_P=7.1\text{ k}\Omega, L_P=5.9\text{ H}$). Tiny $0.5\text{–}1.5\text{ mm}$ lateral misalignment breaks symmetry and restores strong $f_1$.
  - Typical pickup RLC: $R_P = 7\text{–}10\text{ k}\Omega$, $L_P = \text{few H}$ (sim 5 H), $C_P = 80\text{–}240\text{ pF}$; unloaded $|Z_P|$ peaks at **$\sim 2\text{ M}\Omega$** (~+20 dB peak), dropping to **100–250 k$\Omega$** under pot loading. *(Erratum on PDF p. 217: text says larger $L$ raises $f_r$, contradicting his own formula $f_r = 1/(2\pi\sqrt{LC_L})$.)*
- **Passive controls, treble bleed & full 5-node guitar+cable admittance matrix (Ch. 4–5, 7.4.2):**
  - Standard control values: SC $250\text{ k}\Omega / 22\text{ nF}$; HB $500\text{ k}\Omega / 47\text{ nF}$ (range 10–100 nF); cable $C_C = 300\text{–}1000\text{ pF}$ ($R'_C \approx 0.02\ \Omega/\text{m}, L'_C \approx 0.2\ \mu\text{H/m}$ — negligible vs. $R_P, L_P$, so a **3-node ZDF solver** matches the 5-node model to $>99.9\%$!); amp input $R_{\text{in}} = 1\text{ M}\Omega$ (Hi) / $68\text{ k}\Omega$ (Lo).
  - **Volume-pot treble loss mechanism:** Without downstream $C_C$, varying volume wiper ($R_{V1}+R_{V2}=R_V$) changes gain only, not timbre! Treble roll-off arises strictly from **$R_{V1} \| R_{V2}$ driving $C_C$**; a **treble-bleed cap $C_V$ across $R_{V1}$** compensates it (4th-order transfer function, PDF pp. 271–273).
  - **Book's blind spots (must source elsewhere, e.g., Zollner/Lemme):** No quantitative eddy-current model for pickup covers/baseplates (though Ch. 8.2's Foster parallel $R_k\|L_k$ voice-coil ladder is directly reusable!), no magnetic string-pull force equation, no wound-string permeability tables, and no parallel/out-of-phase multi-pickup interaction.

#### N. Jasiński, Oleś, Tokarczyk & Pluta (2021) — *On the Audibility of Electric Guitar Tonewood* (`On_the_Audibility_of_Electric_Guitar_Tonewood.pdf`; exact dup `01_paper.pdf`, 8 pp.)
- **Setup:** 4 CNC-identical rectangular planks — pine ($466\text{ kg/m}^3$), sapele ($640.3\text{ kg/m}^3$), plywood ($705.4\text{ kg/m}^3$), rosewood ($961.2\text{ kg/m}^3$) — fitted with the same hardtail bridge, LP bridge humbucker, Strat neck single-coil, new strings (647.7 mm scale), and spring-latch mechanical plucker on E2, D3, E4.
- **Objective findings:** Pitch-dependent spectral centroid shifts (E2: 306–347 Hz; D3: 410–560 Hz; E4: 1500–2260 Hz), 85% roll-off shifts (E4: 3220–4810 Hz), RMS differences, and **>5 dB shifts in individual harmonics** (exceeding 1 dB JND and 0.15 normalized-centroid JND) across attack (0–0.3 s), sustain (0.3–1.3 s), and decay (1.3–5.05 s) — e.g., D3 dominant partials evolved as 3rd/2nd/4th $\to$ 2nd/1st/3rd (sapele) vs. 4th/5th/3rd $\to$ 3rd/5th (plywood), and E2 7th harmonic differed by >5 dB.
- **2AFC listening test ($N=67$):** **91.7% correct** overall (93.3% D3 HB, 92.2% E4 HB, 89.7% D3 SC; non-musicians 86.5%; hardest pair plywood vs. rosewood = 76.3%).
- **Important caveats:** (1) Authors note no simple monotonic correlation with density and warn the simplified rectangular plank may overemphasize the effect vs. a real bolt-on/set-neck guitar; (2) Table 1 shows **string-to-pickup height varied by up to 0.9 mm** across planks (e.g., E2 over humbucker 6.8–7.7 mm), a non-trivial confound for pickup level and nonlinearity!

#### O. Ryniewicz et al. (2024) — *Tests of the Mechanical and Acoustic Parameters of Electric Guitar Bodies* (`Test-of-the-Mechanical-an.pdf`, 12 pp.)
- **3-axis orthotropic data (15% MC, latewood, longitudinal $W$, radial $R$, tangential $S$, Tables 1–2):**

| Species | Density ($\text{kg/m}^3$) | Brinell $H_W / H_R / H_S$ | Indentation Modulus $E_W / E_R / E_S$ (GPa)* |
|---|---:|---|---|
| **Common Ash** | 859.9 | 7.59 / 4.37 / 4.02 | 5.38 / 2.64 / 2.09 |
| **English Oak** | 697.0 | 6.21 / 3.02 / 2.66 | 2.81 / 1.74 / 1.29 |
| **Walnut** | 650.0 | 6.58 / 3.24 / 2.81 | 3.25 / 1.87 / 1.11 |
| **Small-Leaved Lime** | 486.6 | 4.54 / 1.73 / 1.51 | 2.38 / 0.47 / 0.49 |
| **Silver Fir** | 413.5 | 3.63 / 1.58 / 1.39 | 2.05 / 0.94 / 0.34 |

*\*Note: Oliver–Pharr Rockwell micro-indentation moduli ($E_W \sim 2\text{–}5.4\text{ GPa}$) measure local surface stiffness and are lower than bulk bending $E_L$ ($\sim 10\text{–}14\text{ GPa}$).*
- **Body vibroacoustic test (Table 3):** Comparing an ash-body Ibanez vs. an identical-geometry walnut-body guitar (maple necks, pendulum pick exciter, piezo sensor below bridge): **Ash body damping $\xi = 0.009$** (even decay, 4545 $\to$ 714 Hz) vs. **Walnut $\xi = 0.020$** (~2.2× faster body damping, 5000 $\to$ 625 Hz, with secondary envelope bump/"rumble"). Confirms radial stiffness exceeds tangential stiffness across all species (optimal grain orientation: length = $W$, width = $R$, thickness = $S$).

#### P. Davis et al. (2020) — *Holes in the Sound* (`ojsboss,+Journal+manager,+Holes_in_the_Sound_v2.pdf`, 2 pp.)
- Undergraduate *J. Phys. Special Topics* note modeling Malcolm Young's Gretsch Jet Firebird pickup-cavity holes via Helmholtz formula $\omega_{0,\text{air}} = c_s\sqrt{S/(V_{\text{air}} L)}$ with end correction $L = \Delta d + 1.6 r$ ($3.5\times 7.5\text{ cm}$ slot $\to r = 4.1\text{ cm}, f_{\text{air}} = 204\text{ Hz}$).
- **Caveat:** Their uncoupled per-cycle energy-subtraction heuristic predicts an unphysically extreme **100–300× sustain collapse** (down to 1–3 cycles) near a 325 Hz body resonance. Ignore the numerical collapse factor; retain only the qualitative point that open pickup/f-hole cavities in chambered/semi-hollow electrics add a Helmholtz cavity resonance and body-pickup relative vibration.

#### R. Yudasaka, Scavone, Rau & Ishizaka (2025) — *Measurement and Analysis of Electric Guitar Neck Admittance for Digital Waveguide Models* (`yudasaka_ismra2025.pdf`, 10 pp., added 2026-12-22)
- **Data:** hammer/laser admittance of a Yamaha Pacifica Standard Plus (bolt-on, solid body) at the nut, 22 frets and the bridge: vertical, horizontal and coupled, 100–2000 Hz. Vertical peaks near 175, 405, 640 and 900 Hz; they vary by more than 40 dB from fret to fret with the mode shapes, at fixed frequencies. The neck moves as much as the bridge or more.
- **Model:** waveguide with fret-dependent reflection filters; decay rates of the low E's partials agree in pattern with wire-break measurements (fast at 175 Hz on frets 1–2, 400 Hz on frets 7–9, 900 Hz on fret 7).
- **Used here:** the curves as one passive modal bank (`measured_guitar.h`), for the Strat's neck and bridge and, scaled, the 7/8-string necks. It replaced a hand-set neck whose 293 Hz mode has no counterpart in the measurement.
- **Not used:** absolute values above 2 kHz or below 100 Hz (not measured), the capo's extra loss above 700 Hz (a property of the capo), the coupled bridge curve near 735 Hz (not passive as published).

---

### 3.6 Neural Synthesis Benchmark Context

#### Q. Kim, Choi & Nam (2024) — *Expressive Acoustic Guitar Sound Synthesis with `guitarroll` and Diffusion Outpainting* (`2401.13498v1.pdf`, 5 pp.)
- Not a physics paper, but useful for **representation & evaluation benchmarking**:
  - Introduces **`guitarroll`**: a compact 6-row string-by-frame pitch matrix with explicit onset tokens (far denser than sparse 88-key pianorolls), mirroring our own string-indexed `TabCompiler` model.
  - Even with 35.5M parameters, 100+ hours of pre-training (Lakh-Ilya) + GuitarSet fine-tuning, and RePaint diffusion outpainting at 16 kHz, subjective 5-point MOS reaches only **3.05 (comp) / 3.19 (solo)** vs. **4.77 / 4.81** for real recordings — highlighting that sample/neural models still struggle with natural expressive polyphonic timbre and reinforcing the value of first-principles physical modeling.

---

## 4. Prioritized Engineering Action Plan for `PhysicalGuitar`

| Priority | Target Module(s) | Concrete Physics Upgrade | Supporting Sources |
|---|---|---|---|
| **P0** | `src/core/acoustic_body.h` | **4-Component Multipole Radiation + True 3D Virtual Mics:** Replace `radL/radR` + rising `pow(f/400, 0.35)` with $(G_{00}, G_{1x}, G_{1y}, G_{1z})$ per mode, far-field $\dddot{q}/c$ + near-field $\ddot{q}/r$ dipole synthesis, and Perry's measured HF $\eta$ roll-off ($<0.2$ above $T(3,1)$, ~0.07 in 600–2000 Hz, ~0.02 in 1500–2000 Hz). | Perry (2015), Wright (1996) |
| **P0** | `src/core/acoustic_body.h` | **LF Triplet Upgrades:** (1) Separate $A_{\text{cav}}$ ($\approx 0.8 A_{\text{rad},t}, 0.4 A_{\text{rad},b}$) from $A_{\text{rad}}$; (2) give top, soundhole, and back physical 3D coordinates ($\Delta z \approx 14\text{ cm}, \Delta x \approx 10\text{ cm}$) to naturally produce Weinreich's sound-hole $z$-dipole (32% at $T(1,1)_1$, 18% at $T(1,1)_2$); (3) enforce Meyer's chromatic detuning (>25¢ $f_1$, >20¢ $f_2$) and $Q_1 < Q_2 < Q_3$ damping profile. | Wright (1996), Perry (2015), Christensen & Vistisen (1980), Meyer (1983), Nicoletti (2022) |
| **P1** | `src/core/acoustic_body.h` | **Calibrated Classical & Steel-String Mode Banks:** Ensure $T(1,2)_2$ (~390–440 Hz) has asymmetric monopole residual ($-A/m$), high $Q_3$ (~50–65), and high $\eta$ (vs. low-$\eta$ $T(1,2)_1$); preserve positive $\sum A_n/m_n \in [0.24, 1.08]$; retain 10–15 discrete modes through ~1 kHz; recalibrate `AcousticDreadnought` with ~3× lower bridge admittance, suppressed 350–400 Hz rocking peak, and ~300 Hz monopole-to-dipole crossover. | Meyer (1983), Wright (1996), Perry (2015), Carruth, Richardson (2010), Nicoletti (2021/2022) |
| **P1** | `src/core/guitar_engine.h`, `src/core/modal_sav_string.h` | **Saddle-Height Bridge-Rocking Torque & Longitudinal Calibration:** Add bridge-rocking moment $\propto h_{\text{saddle}} \Delta T(t)$ into longitudinal/top-rocking coupling (fixing the `HANDOFF.md` gap); calibrate wound-string longitudinal wave speeds to Carruth's measured $1.4\text{–}2.35\text{ kHz}$ (steel) and $0.6\text{–}2.47\text{ kHz}$ (nylon); ensure static pluck preload releases naturally into the body ("body knock"). | Carruth, Jansson (1983), Lähdevaara (2014) |
| **P1** | `src/core/electric_path.h` | **Passive Circuit & Pickup Enhancements:** Verify $C_{\text{cab}} \| R_{\text{in}}$ sits strictly *after* the volume wiper (authentic volume-pot treble loss); add optional **treble-bleed cap $C_V$** across $R_{V1}$ and **Hi $1\text{ M}\Omega$ / Lo $68\text{ k}\Omega$ amp load**; add optional slight lateral pole misalignment ($0.5\text{–}1.5\text{ mm}$) & Foster $R\|L$ eddy-current damping; validate pickup harmonics against Lähdevaara Table 3.1 and Perov Table I. | Lähdevaara (2014), Perov et al. (2016) |
| **P2** | `src/core/electric_path.h`, `src/core/acoustic_body.h` | **Wood-Calibrated Electric Structural Modes & In-Plane Energy Sinks:** Calibrate electric solid-body structural presets (e.g., Ash $\xi \approx 0.009$ vs. Walnut $\xi \approx 0.020$; bass bridge on antinode vs. guitar bridge near node); couple horizontal bridge motion selectively into symmetric dipole modes ($T(2,1), T(1,2)_1, T(2,2)$) as low-radiation energy sinks. | Ryniewicz et al. (2024), Jasiński et al. (2021), Carruth, Perry (2015), Wright (1996) |
| **P2** | `tests/test_physics.cpp` | **Automated Physics Verification Benchmarks:** Add unit tests checking (a) Perov Table I pickup ratios & spatial nulling, (b) Lähdevaara Table 3.1 horizontal even-harmonic doubling, (c) steel pitch glide (+25–40¢ at 7 mm), (d) Tangmongkollert sympathetic test (B3 12th-fret harmonic exciting E2 3rd partial), (e) Meyer 19-criteria EQ check ($\Delta L_{1000} \le 6\text{ dB}$), and (f) Perry HF $\eta$ roll-off curve. | Perov (2016), Lähdevaara (2014), Tangmongkollert (2025), Meyer (1983), Perry (2015) |

---

### 4.1 Implementation status (2026-12-18)

| Row | Status | Where |
|---|---|---|
| P0 multipole radiation + 3D mics | Done | `acoustic_body.h` ($G_{00}, G_{1x,y,z}$ per mode, Perry $\eta(f)$), virtual-mic presets; `test_physics` Test 13 |
| P0 LF triplet upgrades | Done | separate $A_{\text{cav}}$/$A_{\text{rad}}$, 3D top/hole/back coordinates, Meyer detuning and $Q_1<Q_2<Q_3$; Test 14 |
| P1 calibrated mode banks / dreadnought | Done (dreadnought still hand-set, see roadmap 2.1b) | `acoustic_body.h`; Tests 14, 19 |
| P1 saddle-height rocking torque, longitudinal calibration | Done | `guitar_engine.h` (`fRockTotal` $\propto h_{\text{saddle}}\,\Delta T$, gated by the break-angle switch); Test 16. **Body knock** (static preload release into the body) arises from the pluck release but has no dedicated test yet |
| P1 circuit & pickup enhancements | Done, eddy loss **partial** | treble bleed, Hi/Lo amp load, pole offset, cable after the volume wiper; Tests 15, 17. Eddy currents are a single parallel $R_{\text{eddy}}$ across the coil, not a Foster $R\|L$ ladder |
| P2 wood-calibrated electric structure, in-plane sinks | Done | `electric_path.h` (ash vs. mahogany damping; bass bank 0.75× frequency with the bridge on an active antinode, Carruth: roadmap 2.2 bass presets), H-bridge coupling into symmetric dipole modes |
| P2 verification benchmarks (a)–(f) | Done | `test_physics` Tests 13, 16–19 |

Still open from this review: a Foster-ladder eddy model, a body-knock test, and the measured-data items (2.1b in the roadmap).

## 5. Housekeeping Note on `papers/`

- The duplicate `papers/01_paper.pdf` and the Italian edition `papers/Misura_Ita_070222.pdf` have been removed; `papers/` now holds one copy of each work (the inventory in §1 lists the original 19 files).
