# PhysicalGuitar — Discrete Mathematical Specification & Physical Parameter Tables

**Version:** 1.0  
**References:**
- S. Bilbao, M. Ducceschi & F. Zama (2022), *Explicit Exactly Energy-conserving Methods for Hamiltonian Systems*, arXiv:2206.12391v2 (`papers/bilbao_2022_sav.pdf`)
- V. Debut & J. Antunes (2020), *Physical synthesis of six-string guitar plucks using the Udwadia-Kalaba modal formulation*, JASA 148(2) (`papers/debut_antunes_2020_6string.pdf`)
- I. Brémaud (2012), *Acoustical properties of wood in string instruments soundboards and tuned idiophones*, JASA 131(1) (`papers/bremaud_2012_tonewood.pdf`)
- O. Christensen & B. B. Vistisen (1980), *Simple model for low-frequency guitar function*, JASA 68(3)
- J. Woodhouse (2004), *On the synthesis of guitar plucks I & II*, Acta Acustica 90(5)
- N. G. Horton & T. R. Moore (2009), *Modeling the magnetic pickup of an electric guitar*, Am. J. Phys. 77(2)
- R. C. D. Paiva, J. Pakarinen & V. Välimäki (2012), *Acoustics and modeling of pickups*, JAES 60(10)

---

## 1. Global Conventions & Time Discretization

- **Host Audio Rate:** $f_{s,\text{host}} \in \{44100, 48000\}\,\text{Hz}$
- **Internal Physics Rate (2× Oversampling):** $f_s = 2 f_{s,\text{host}}$ (default $96000\,\text{Hz}$), time step $k = 1 / f_s$.
- **Precision:** `double` (IEEE-754 binary64) throughout the physics integrators so discrete energy conservation holds near machine precision ($\sim 10^{-14}$–$10^{-15}$).
- **Coordinate System (per string $s \in \{0,\dots,5\}$, from low $E_2$ to high $E_4$):**
  - $x \in [0, L]$: position along string from nut ($x=0$) to bridge saddle ($x=L$).
  - $y_\perp(x,t)$: transverse displacement **normal** to the soundboard/top (positive away from fretboard).
  - $y_\parallel(x,t)$: transverse displacement **parallel** to the soundboard/top.
  - $\zeta(x,t)$: longitudinal displacement along string axis (for full transverse–longitudinal FDTD mode).
- **Fret Geometry (12-TET):**
  - Fret $m \in \{1,\dots,22\}$ lies at $x_{f_m} = L\left(1 - 2^{-m/12}\right)$.
  - Continuous fretboard lies at height $b_{\text{fb}}(x) < 0$, with raised fret crowns of height $h_{\text{fret}} \approx 1.1\,\text{mm}$ at $x_{f_m}$ (action height above 12th fret $\approx 2.0\text{–}3.5\,\text{mm}$ depending on instrument).

---

## 2. General Split-Potential SAV Hamiltonian Integrator (Shared Core)

Both **FDTD-SAV** and **Modal-SAV** cast the conservative part of the dynamics as a separable Hamiltonian system (Bilbao et al. 2022, Eq. 1, 14):

$$H(\mathbf{p}, \mathbf{q}) = \frac{1}{2}\mathbf{p}^T \mathbf{M}^{-1}\mathbf{p} + \frac{1}{2}\mathbf{q}^T \mathbf{K}\mathbf{q} + V'(\mathbf{q}), \qquad V'(\mathbf{q}) \ge 0$$

With gauge regularization $\epsilon > 0$ (Eq. 17), introduce the Scalar Auxiliary Variable:

$$\psi = \sqrt{2(V'(\mathbf{q}) + \epsilon)}, \qquad \mathbf{g}(\mathbf{q}) = \nabla_{\mathbf{q}}\psi = \frac{1}{\sqrt{2(V'(\mathbf{q}) + \epsilon)}}\nabla_{\mathbf{q}}V'(\mathbf{q})$$

Including linear viscous/modal damping $\mathbf{C} \succeq 0$ (centered in velocity) and external forcing $\mathbf{f}_{\text{ext}}^n$, the interleaved update at step $n$ is:

$$\mathbf{q}^{n+1} = \mathbf{q}^n + k \mathbf{M}^{-1}\mathbf{p}^{n+\frac{1}{2}}$$

$$\mathbf{p}^{n+\frac{1}{2}} = \mathbf{p}^{n-\frac{1}{2}} - k\mathbf{K}\mathbf{q}^n - \frac{k}{2}\mathbf{C}\mathbf{M}^{-1}\left(\mathbf{p}^{n+\frac{1}{2}} + \mathbf{p}^{n-\frac{1}{2}}\right) - \frac{k}{2}\mathbf{g}^n\left(\psi^{n+\frac{1}{2}} + \psi^{n-\frac{1}{2}}\right) + k\mathbf{f}_{\text{ext}}^n$$

$$\psi^{n+\frac{1}{2}} = \psi^{n-\frac{1}{2}} + \frac{k}{2}(\mathbf{g}^n)^T \mathbf{M}^{-1}\left(\mathbf{p}^{n+\frac{1}{2}} + \mathbf{p}^{n-\frac{1}{2}}\right)$$

### Closed-Form $O(N)$ Sherman–Morrison Update (No Iteration)

Define the diagonal (or banded) damping-modified mass operator $\mathbf{D} = \mathbf{I} + \frac{k}{2}\mathbf{C}\mathbf{M}^{-1}$, and write the momentum update in terms of $\mathbf{v}^{n+\frac{1}{2}} = \mathbf{M}^{-1}\mathbf{p}^{n+\frac{1}{2}}$:

$$\left(\mathbf{M}_d + \boldsymbol{\beta}^n (\boldsymbol{\beta}^n)^T\right)\mathbf{v}^{n+\frac{1}{2}} = \mathbf{r}^n$$

where:
- $\mathbf{M}_d = \mathbf{M} + \frac{k}{2}\mathbf{C}$ (symmetric positive definite; strictly diagonal for both FDTD with $\sigma_0$ and Modal strings!)
- $\boldsymbol{\beta}^n = \frac{k}{2}\mathbf{g}^n$
- $\mathbf{r}^n = \left(\mathbf{M} - \frac{k}{2}\mathbf{C}\right)\mathbf{v}^{n-\frac{1}{2}} - k\mathbf{K}\mathbf{q}^n - k\mathbf{g}^n \psi^{n-\frac{1}{2}} - \boldsymbol{\beta}^n\left((\boldsymbol{\beta}^n)^T \mathbf{v}^{n-\frac{1}{2}}\right) + k\mathbf{f}_{\text{ext}}^n$

By Sherman–Morrison (Bilbao et al. 2022, Eq. 29):

$$\mathbf{v}_0 = \mathbf{M}_d^{-1}\mathbf{r}^n, \qquad \mathbf{w} = \mathbf{M}_d^{-1}\boldsymbol{\beta}^n$$

$$\mathbf{v}^{n+\frac{1}{2}} = \mathbf{v}_0 - \frac{(\boldsymbol{\beta}^n)^T \mathbf{v}_0}{1 + (\boldsymbol{\beta}^n)^T \mathbf{w}}\,\mathbf{w}$$

$$\mathbf{q}^{n+1} = \mathbf{q}^n + k\mathbf{v}^{n+\frac{1}{2}}, \qquad \psi^{n+\frac{1}{2}} = \psi^{n-\frac{1}{2}} + (\boldsymbol{\beta}^n)^T\left(\mathbf{v}^{n+\frac{1}{2}} + \mathbf{v}^{n-\frac{1}{2}}\right)$$

### Exact Discrete Energy Balance (Verification Invariant)

Define the discrete Hamiltonian (Eq. 37):

$$H^{n+\frac{1}{2}} = \frac{1}{2}(\mathbf{v}^{n+\frac{1}{2}})^T \mathbf{M} \mathbf{v}^{n+\frac{1}{2}} + \frac{1}{2}(\mathbf{q}^{n+1})^T \mathbf{K}\mathbf{q}^n + \frac{1}{2}\left(\psi^{n+\frac{1}{2}}\right)^2$$

Multiplying the momentum update by $\frac{1}{2}(\mathbf{v}^{n+\frac{1}{2}} + \mathbf{v}^{n-\frac{1}{2}})^T$ yields the **exact algebraic identity**:

$$H^{n+\frac{1}{2}} - H^{n-\frac{1}{2}} = -k\,\bar{\mathbf{v}}^T \mathbf{C} \bar{\mathbf{v}} + k\,\bar{\mathbf{v}}^T \mathbf{f}_{\text{ext}}^n, \qquad \bar{\mathbf{v}} = \frac{1}{2}\left(\mathbf{v}^{n+\frac{1}{2}} + \mathbf{v}^{n-\frac{1}{2}}\right)$$

- **Lossless, unforced ($\mathbf{C} = \mathbf{0}, \mathbf{f}_{\text{ext}} = \mathbf{0}$):** $H^{n+\frac{1}{2}} = H^{n-\frac{1}{2}}$ to machine precision ($\sim 10^{-14}$).
- **Damped, unforced ($\mathbf{C} \succeq \mathbf{0}, \mathbf{f}_{\text{ext}} = \mathbf{0}$):** $H^{n+\frac{1}{2}} \le H^{n-\frac{1}{2}}$ monotonically at every step.
- **Linear Stability Condition (Eq. 39–40, corrected square root):**
  $$H^{n+\frac{1}{2}} \ge 0 \iff k \le \frac{2}{\sqrt{\lambda_{\max}\!\left(\mathbf{M}^{-1/2}\mathbf{K}\mathbf{M}^{-T/2}\right)}}$$

---

## 3. String Architecture A: 1D FDTD-SAV (`FdtdSavString`)

### 3.1 Spatial Discretization & Bend-Safe CFL Sizing
Divide $[0, L]$ into $M$ segments of length $h = L/M$, with $N = M - 1$ interior grid points $x_l = lh$, $l = 1,\dots,M-1$.

To guarantee CFL stability under pitch bends up to $\Delta_{\text{bend,max}} = +4\,\text{semitones}$ ($T_{\max} = T_0 \cdot 2^{4/6} \approx 1.5874\,T_0$), the linear stiff-string operator $\mathbf{K}$ has maximum eigenvalue:

$$\lambda_{\max}(\mathbf{M}^{-1}\mathbf{K}) \le \frac{4 c_{\max}^2}{h^2} + \frac{16 \kappa^2}{h^4}, \qquad c_{\max} = \sqrt{\frac{T_{\max}}{\mu}}, \quad \kappa = \sqrt{\frac{EI}{\mu}}$$

Therefore choose $h \ge h_{\min}$ from:

$$h_{\min} = \sqrt{\frac{c_{\max}^2 k^2 + \sqrt{c_{\max}^4 k^4 + 16 \kappa^2 k^2}}{2}} \cdot \gamma_{\text{safety}}, \qquad \gamma_{\text{safety}} = 1.02$$

Set $M = \lfloor L / h_{\min} \rfloor$, $h = L / M$.

### 3.2 Linear Operators
With simply-supported (pinned) boundary conditions $y_0 = y_M = 0$ and $D_2 y_0 = D_2 y_M = 0$:
- $D_+ y_l = (y_{l+1} - y_l)/h$, $D_- y_l = (y_l - y_{l-1})/h$, $D_2 = D_+ D_-$, $D_4 = D_2 D_2$.
- Mass matrix: $\mathbf{M} = \mu h \mathbf{I}$ (per polarization).
- Linear stiffness matrix (for instantaneous base tension $T_{\text{eff}} \in [T_0, T_{\max}]$):
  $$\mathbf{K}_{\text{lin}} = h\left(-T_{\text{eff}} \mathbf{D}_2 + EI \mathbf{D}_4\right) \succeq 0$$
- Damping operator: $\mathbf{C} = 2\mu h \left(\sigma_0 \mathbf{I} - \sigma_1 \mathbf{D}_2\right) \succeq 0$. Notice $\mathbf{M}_d = \mathbf{M} + \frac{k}{2}\mathbf{C}$ is symmetric positive definite **tridiagonal** — inverted in exact $O(N)$ via the Thomas algorithm!
  - Even better: we fit $(\sigma_0, \sigma_1)$ from Woodhouse's physical curve at $f_0$ and $10 f_0$ (and compare directly against Modal-SAV's exact 3-parameter Woodhouse loss curve in Milestone 1).

### 3.3 Nonlinear Potentials (Strictly Non-Negative $V'(\mathbf{q}) \ge 0$)
1. **Tension Modulation (Kirchhoff–Carrier + optional longitudinal wave $\zeta$):**
   - **Kirchhoff–Carrier form (exact coefficient $EA - T_0$, invariant #2):**
     $$S(\mathbf{y}) = \frac{h}{2}\sum_{l=1}^{M} \left[ (D_- y_{\perp,l})^2 + (D_- y_{\parallel,l})^2 \right], \qquad V'_{\text{KC}}(\mathbf{y}) = \frac{EA - T_0}{2 L} S(\mathbf{y})^2 \ge 0$$
     Gradient: $\nabla_{\mathbf{y}_p} V'_{\text{KC}} = -\frac{(EA - T_0) S(\mathbf{y})}{L}\, h \mathbf{D}_2 \mathbf{y}_p$ for $p \in \{\perp, \parallel\}$.
     Instantaneous dynamic tension increment: $\Delta T(t) = \frac{EA - T_0}{L} S(\mathbf{y})$.
   - **Optional Full Transverse–Longitudinal Geometrically Exact Potential (Bilbao et al. 2022 Eq. 51b, 59):**
     $$V'_{\text{TL}}(\mathbf{y}, \zeta) = \frac{h(EA - T_0)}{2}\sum_{l=1}^{M}\left(\sqrt{(1 + D_-\zeta_l)^2 + (D_- y_{\perp,l})^2 + (D_- y_{\parallel,l})^2} - 1\right)^2 \ge 0$$
2. **Unilateral Fret & Fretboard Barrier Potential (Hunt–Crossley):**
   For barrier profile $b_l \le 0$ at each grid point $x_l$ (continuous fretboard + raised fret crowns):
   $$\delta_l = \max(0, b_l - y_{\perp,l}), \qquad V'_{\text{bar}}(\mathbf{y}_\perp) = \sum_{l=1}^{N} \frac{h K_b}{\alpha + 1}\,\delta_l^{\alpha + 1} \ge 0$$
   - Default parameters: $\alpha = 1.5$ (Hertzian cylinder-wire contact), $K_b = 10^{10}\text{–}10^{11}\,\text{N/m}^{\alpha+1}$.
   - Conservative barrier gradient: $\frac{\partial V'_{\text{bar}}}{\partial y_{\perp,l}} = -h K_b \delta_l^{\alpha}$ (pushes string upward when $y_{\perp,l} < b_l$).
   - Dissipative Hunt–Crossley impact loss (strictly passive, added to diagonal damping $\mathbf{C}$ when $\delta_l > 0$):
     $$c_{\text{bar},l} = h K_b \gamma_b \delta_l^{\alpha} \ge 0$$
   - Because $c_{\text{bar},l} \ge 0$ enters $\mathbf{M}_d$ diagonally, it is **unconditionally passive** and adds zero instability even during violent slap/fret buzz!

3. **Moving Stopping Finger:**
   - Placed slightly nut-side of target fret $x_{f_m}$ (at $x_{\text{finger}} = x_{f_m} - 5\,\text{mm}$).
   - Applies downward pressing force $F_{\text{press}}(t)$ (ramped smoothly over $2\text{–}6\,\text{ms}$ for hammer-on/fretting) driving the string down against the fret crown $b(x_{f_m})$ AND adds localized finger-pad stiffness $k_f$ + heavy damping $r_f$ over the finger width ($12\,\text{mm}$) behind the fret (damping the nut-side segment so it never rings artificially).

---

## 4. String Architecture B: Modal-SAV (`ModalSavString`)

### 4.1 Exact Stiff-String Modes (Zero Numerical Dispersion)
For a string of length $L$, tension $T_0$, linear density $\mu = \rho A$, and bending stiffness $B_s = EI$, the pinned-pinned eigenfunctions are:

$$\phi_m(x) = \sqrt{\frac{2}{L}}\sin\left(\frac{m\pi x}{L}\right), \qquad p_m = \frac{m\pi}{L}, \qquad m = 1,\dots,N_m$$

with **exact** modal angular frequencies:

$$\omega_m = p_m \sqrt{\frac{T_0}{\mu} + \frac{EI}{\mu} p_m^2} = 2\pi m f_0 \sqrt{1 + B m^2}, \qquad B = \frac{\pi^2 EI}{T_0 L^2}$$

Modes are truncated at $f_{\max} = \min(0.45 f_s, 18000\,\text{Hz})$ (typically $N_m \in [50, 180]$ per polarization; e.g., $E_2$ at $82.4\,\text{Hz}$ has $\sim 160$ modes up to $15\,\text{kHz}$, high $E_4$ at $329.6\,\text{Hz}$ has $\sim 52$ modes!).

### 4.2 Exact 3-Parameter Physical Woodhouse/Valette Loss Model
Following Woodhouse (2004) and Debut & Antunes (2020, Eq. 49), each mode $m$ gets its **exact measured damping ratio**:

$$\zeta_m = \frac{1}{2}\frac{T_0 \left(\eta_F + \eta_A / \omega_m\right) + \eta_B EI p_m^2}{T_0 + EI p_m^2}$$

with modal mass $M_m = \mu$, modal stiffness $K_m = \mu \omega_m^2$, and modal damping $C_m = 2\mu \zeta_m \omega_m$.
Note: under string bends ($T_{\text{eff}} = \beta_{\text{bend}} T_0$), $\omega_m(t)$ scales smoothly while maintaining CFL bound $k \omega_{\max} \le 2$ (easily satisfied at $f_s = 96\,\text{kHz}$ since $k \omega_{\max} \approx 2\pi \cdot 18000 / 96000 = 1.18 < 2$!).

### 4.3 Modal Nonlinearity & Pointwise Unilateral Fret Collisions via SAV
1. **Exact Kirchhoff–Carrier Nonlinear Potential:**
   Since $\int_0^L (\partial_x y)^2 dx = \sum_{m=1}^{N_m} p_m^2 q_m^2$:
   $$S(\mathbf{q}) = \frac{1}{2}\sum_{m=1}^{N_m} p_m^2 \left((q_{\perp,m})^2 + (q_{\parallel,m})^2\right), \qquad V'_{\text{KC}}(\mathbf{q}) = \frac{EA - T_0}{2 L} S(\mathbf{q})^2 \ge 0$$
   $$\frac{\partial V'_{\text{KC}}}{\partial q_{p,m}} = \frac{EA - T_0}{L}\, S(\mathbf{q})\, p_m^2 q_{p,m}$$
   Notice this evaluates in strictly **$O(N_m)$** operations!
2. **Unilateral Fret/Fretboard Contacts:**
   Evaluate $y_\perp(x_c) = \sum_m \phi_m(x_c) q_{\perp,m}$ at active contact locations $x_c$ (e.g. target fret crown, adjacent fret crowns for buzz, and finger-stopping point):
   $$V'_{\text{bar}}(\mathbf{q}_\perp) = \sum_{c} \frac{K_{b,c}}{\alpha + 1}\left[b_c - y_\perp(x_c)\right]_+^{\alpha + 1} \ge 0$$
   with gradient projected onto modes via $\phi_m(x_c)$ and passive Hunt–Crossley damping $\gamma_b$.

---

## 5. Excitation Mechanics (Biomechanical Plectrum & Finger Pluck)

A pluck at normalized position $\beta = x_p / L$ with pluck angle $\theta$ (angle from vertical normal to top plate) is modeled as a physical 2-phase contact-slip interaction:
1. **Stick / Deformation Phase ($0 \le t < t_{\text{rel}}$):**
   - Plectrum/fingertip moves along $(\cos\theta, \sin\theta)$ applying a spatially distributed Gaussian/raised-cosine force window $w(x - x_p; w_p)$ of width $w_p$ ($2.5\,\text{mm}$ stiff pick, $6.0\,\text{mm}$ flesh fingertip) with local pick-string stiffness $k_p$ and damping $r_p$ (naturally scattering and damping existing vibrations on re-strike!).
   - Peak force scales with MIDI velocity ($F_{\max} \in [0.4, 8.0]\,\text{N}$).
2. **Slip / Release Phase ($t_{\text{rel}} \le t < t_{\text{rel}} + \tau_r$):**
   - Smooth cosine release over finite release time $\tau_r$ ($0.25\text{–}0.6\,\text{ms}$ for stiff pick, $1.2\text{–}3.0\,\text{ms}$ for flesh finger) plus a tiny velocity-scaled contact friction micro-transient (bandlimited noise burst proportional to slip speed during release).

---

## 6. Joint 6-String Bridge Coupling (Strictly Passive, Zero 1-Sample Lag)

At the bridge ($x = L$), all 6 strings in both polarizations ($12$ string channels: $s \in \{0..5\}, p \in \{\perp, \parallel\}$) couple to the body/neck modes simultaneously at step $n$ with **zero sample delay** (Invariant #3).

### 6.1 Linearized Joint Solve at Step $n$
For each string channel $i \in \{0..11\}$:
- The unconstrained string bridge-end velocity update at step $n$ is $v_{s,i}^{\text{free}}$, and an unknown bridge reaction force $F_i^{n}$ modifies the string velocity by $-\alpha_{s,i} F_i^n$ (where $\alpha_{s,i} = k / m_{\text{eff},i} > 0$ is the string's instantaneous boundary mobility at the saddle).
- For the body/neck modal bank with $N_B$ modes (including the Christensen–Vistisen low-frequency modes), each mode $r$ has mass $m_r$, damping $c_r$, stiffness $k_r$, and mode-shape coupling vector $\boldsymbol{\phi}_r \in \mathbb{R}^{12}$ (separate vertical and horizontal components, Invariant #5!).
- Under centered trapezoidal / Verlet integration, mode $r$'s velocity at step $n+\frac{1}{2}$ depends linearly on the 12 bridge forces $\mathbf{F}^n$:
  $$v_{B,r}^{n+\frac{1}{2}} = v_{B,r}^{\text{free}} + \gamma_r \boldsymbol{\phi}_r^T \mathbf{F}^n, \qquad \gamma_r = \frac{k}{m_r + \frac{k}{2}c_r + \frac{k^2}{4}k_r} > 0$$
- The body velocity vector at the 12 string-saddle channels is:
  $$\mathbf{v}_B^{n+\frac{1}{2}} = \mathbf{v}_B^{\text{free}} + \mathbf{G}_B \mathbf{F}^n, \qquad \mathbf{G}_B = \sum_{r=1}^{N_B} \gamma_r \boldsymbol{\phi}_r \boldsymbol{\phi}_r^T \succeq 0 \quad (12\times 12\text{ SPD/SPSD})$$
- Kinematic continuity at the saddle ($\mathbf{v}_s^{n+\frac{1}{2}} = \mathbf{v}_B^{n+\frac{1}{2}}$) gives a tiny **$12 \times 12$ symmetric positive-definite linear system**:
  $$\left(\operatorname{diag}(\boldsymbol{\alpha}_s) + \mathbf{G}_B\right)\mathbf{F}^n = \mathbf{v}_s^{\text{free}} - \mathbf{v}_B^{\text{free}}$$
- Because $\mathbf{A}_{\text{bridge}} = \operatorname{diag}(\boldsymbol{\alpha}_s) + \mathbf{G}_B$ is **constant** (or updated only when instrument preset changes), we **pre-factor its $12 \times 12$ Cholesky decomposition $\mathbf{L}\mathbf{L}^T$ once**! Each time step requires only a 12-element forward/backward substitution ($\sim 144$ FLOPs — negligible CPU!) and guarantees **strict passivity with zero 1-sample delay**!

### 6.2 Saddle Break-Angle Forcing (Longitudinal/Tension Coupling to Body)
In addition to the transverse shear force $F_i^n$, dynamic tension fluctuation $\Delta T_s(t)$ acting over saddle break angle $\psi_s$ ($\approx 25^\circ\text{–}35^\circ$ acoustic, $\approx 15^\circ\text{–}25^\circ$ electric) drives the bridge normal and rocking DOFs directly:
$$F_{\text{break},\perp,s}^n = \Delta T_s^n \sin\psi_s, \qquad F_{\text{break},\parallel,s}^n = \Delta T_s^n \cos\psi_s \cdot \rho_{\text{rock}}$$
where $\rho_{\text{rock}}$ is the saddle-height-to-bridge-width lever ratio ($\approx 0.15\text{–}0.25$). This injects double-frequency nonlinear partials and longitudinal attack energy straight into the body.

---

## 7. Path A — Acoustic & Classical Guitar Body & Radiation

### 7.1 Low-Frequency Coupled Triplet (Christensen–Vistisen 1980 — Exact Sign Convention)
With top plate $x_p$, soundhole air slug $x_h$, and back plate $x_b$ all **positive outward** (Invariant #1), and internal overpressure:
$$\Delta p = -K_a \left(S_p x_p + S_h x_h + S_b x_b\right), \qquad K_a = \frac{\rho_a c_a^2}{V}$$

The coupled equations of motion are:
$$\mathbf{M}_{LF}\ddot{\mathbf{x}} + \mathbf{R}_{LF}\dot{\mathbf{x}} + \mathbf{K}_{LF}\mathbf{x} = \begin{bmatrix} F_{b,\perp}^{\text{tot}}(t) \\ 0 \\ 0 \end{bmatrix}$$

with **symmetric positive-definite** stiffness matrix:
$$\mathbf{K}_{LF} = \begin{bmatrix} k_p + K_a S_p^2 & K_a S_p S_h & K_a S_p S_b \\ K_a S_h S_p & K_a S_h^2 & K_a S_h S_b \\ K_a S_b S_p & K_a S_b S_h & k_b + K_a S_b^2 \end{bmatrix} \succ 0$$

Notice the $+S_p \Delta p$ sign convention ensures $+K_a S_p^2$ **stiffens** the top plate and keeps $\mathbf{K}_{LF}$ strictly symmetric positive definite!
Acoustic volume-velocity monopole radiation to the far field:
$$p_{LF}(t) \propto \frac{\rho_a}{2\pi R}\left(S_p \ddot{x}_p + S_h \ddot{x}_h + \alpha_{\text{back}} S_b \ddot{x}_b\right)$$

### 7.2 Full Modal Body Bank (Vertical & Horizontal Paths + Stereo Microphones)
- **Classical Concert (Friederich #694, Debut & Antunes Table I + Brémaud Spruce/Cedar scaling):**
  - Low-frequency triplet calibrated to $A_0 \approx 92\text{–}98\,\text{Hz}$, $T(1,1) \approx 183\,\text{Hz}$, $B(1,1) \approx 230\,\text{Hz}$.
  - Mid/high modal bank ($300\,\text{Hz}$ to $6.5\,\text{kHz}$, 60 modes total) with distinct vertical coupling $\phi_{r,\perp}(s)$ and horizontal rocking coupling $\phi_{r,\parallel}(s)$ (typically $15\text{–}30\%$ of vertical mobility, shifted in modal peaks — producing authentic two-stage decay and polarization beating).
  - Tonewood scaling (Brémaud 2012):
    - **European Spruce (`Picea abies`)**: $\rho = 450\,\text{kg/m}^3$, $E_L/\rho = 28.4$, $\tan\delta = 0.0071$ (baseline 1.0× frequency & damping).
    - **Western Red Cedar (`Thuja plicata`)**: $\rho = 360\,\text{kg/m}^3$, lower $m_{\text{eff}}$ (0.82×), slightly warmer resonances (0.94× $f_r$), lower internal friction (0.76× $\tan\delta$ — immediate response & warmth).
    - **Sitka Spruce Steel Dreadnought**: larger air cavity $V \approx 18.5\,\text{L}$ ($A_0 \approx 102\,\text{Hz}$), stiffer X-braced top ($T(1,1) \approx 195\,\text{Hz}$), extended bright high-mid radiation ($1.2\text{–}5\,\text{kHz}$).
- **Stereo Virtual Mic Output:** Two spatial radiation weight vectors $\mathbf{w}_{\text{micL}}, \mathbf{w}_{\text{micR}}$ (e.g., 12th-fret mic emphasizing upper clarity & string articulation + lower-bout/bridge mic emphasizing $A_0$/$T(1,1)$ warmth and wood body).

---

## 8. Path B — Clean Solid-Body Electric Guitar

### 8.1 Neck & Body Mechanical Coupling ("Dead Spots")
Instead of a large radiating soundboard, the bridge and neck are coupled to a 12-mode structural modal bank representing the solid-body + bolt-on/set-neck flexural modes ($80\text{–}1200\,\text{Hz}$, high effective modal mass $M_r \approx 1.5\text{–}8\,\text{kg}$, low damping $\zeta_r \approx 1\text{–}3\%$), including classic neck bending resonances near $260\text{–}370\,\text{Hz}$ (frets 10–15 on G/B strings) that naturally create authentic electric guitar sustain variation and subtle dead spots.

### 8.2 Nonlinear Magnetic Pickup (Horton & Moore 2009; Paiva et al. 2012)
For a pickup centered at $x_{pu}$ (e.g., Bridge $x_{pu} = 0.935 L$, Middle $x_{pu} = 0.840 L$, Neck $x_{pu} = 0.748 L$) with finite magnetic pole aperture $W$ ($W \approx 8\,\text{mm}$):
1. **Spatial Aperture Integration:**
   $$\bar{y}_p(t) = \int_0^L g_W(x - x_{pu})\, y_p(x, t)\, dx, \qquad p \in \{\perp, \parallel\}$$
   where $g_W$ is a normalized Gaussian spatial window of standard deviation $\sigma_W = W / 2.355$.
   For a **dual-coil humbucker** (coil spacing $d_{\text{coils}} = 19\,\text{mm}$), sum the two coil apertures: $\bar{y}_{p,\text{hb}} = \frac{1}{2}(\bar{y}_p(x_{pu} - d/2) + \bar{y}_p(x_{pu} + d/2))$.
2. **Nonlinear Flux Function (Distance-Dependent Saturation):**
   With resting string-to-pole gap $z_0 \in [2.0, 4.5]\,\text{mm}$ and pole radius $a_p \approx 2.5\,\text{mm}$:
   $$\Phi(y_\perp, y_\parallel) = \frac{\Phi_0}{\left((z_0 + y_\perp)^2 + y_\parallel^2 + a_p^2\right)^{3/2}}$$
   Notice:
   - In $y_\perp$ (vertical): **asymmetric** around $y_\perp = 0$ (stronger flux as string moves down toward pole piece) $\rightarrow$ generates **even harmonics** (2nd harmonic warmth!).
   - In $y_\parallel$ (horizontal): **even/symmetric** around $y_\parallel = 0$ $\rightarrow$ generates **doubled-frequency & odd harmonics**!
3. **Faraday's Law EMF (Exact Chain Rule):**
   $$v_{\text{emf}}(t) = -N \frac{d\Phi}{dt} = 3 N \Phi_0 \frac{(z_0 + \bar{y}_\perp)\dot{\bar{y}}_\perp + \bar{y}_\parallel \dot{\bar{y}}_\parallel}{\left((z_0 + \bar{y}_\perp)^2 + \bar{y}_\parallel^2 + a_p^2\right)^{5/2}}$$
4. **Optional Magnetic Pull ("Stratitis"):**
   $F_{\text{mag}}(y_\perp) \propto -\frac{\partial}{\partial y_\perp}\left(\Phi^2\right)$ downward attraction localized at $x_{pu}$ (can be dialed from 0 to realistic Alnico V pull).

### 8.3 Passive Guitar Electronics — ZDF Trapezoidal State-Space RLC Circuit
The pickup coil ($L_p, R_p, C_p$) drives the passive volume potentiometer ($R_{\text{vol}}$ with wiper $\alpha_v \in [0, 1]$), tone potentiometer ($R_{\text{tone}}$ with wiper $\alpha_t \in [0, 1]$) + tone capacitor $C_t$, and guitar cable capacitance $C_{\text{cab}}$ into a $R_{\text{in}} = 1\,\text{M}\Omega$ amplifier input.

State vector $\mathbf{z} = [i_L, v_{\text{coil}}, v_{C_t}, v_{\text{out}}]^T$ satisfies a linear 3rd/4th-order passive circuit ODE $\mathbf{E}_{\text{ckt}}\dot{\mathbf{z}} = \mathbf{A}_{\text{ckt}}\mathbf{z} + \mathbf{b}_{\text{ckt}} v_{\text{emf}}(t)$, discretized via **Zero-Delay-Feedback Trapezoidal Rule (Bilinear Transform)** at $f_s = 96\,\text{kHz}$:

$$\left(\mathbf{E}_{\text{ckt}} - \frac{k}{2}\mathbf{A}_{\text{ckt}}\right)\mathbf{z}^{n+1} = \left(\mathbf{E}_{\text{ckt}} + \frac{k}{2}\mathbf{A}_{\text{ckt}}\right)\mathbf{z}^n + \frac{k}{2}\mathbf{b}_{\text{ckt}}\left(v_{\text{emf}}^{n+1} + v_{\text{emf}}^n\right)$$

- **Strat Single-Coil Preset:** $L_p = 2.4\,\text{H}$, $R_p = 6.2\,\text{k}\Omega$, $C_p = 110\,\text{pF}$, $R_{\text{vol}} = R_{\text{tone}} = 250\,\text{k}\Omega$, $C_t = 22\,\text{nF}$, $C_{\text{cab}} = 450\,\text{pF}$ $\implies$ resonant peak $\approx 4.0\,\text{kHz}$ (glassy sparkle).
- **PAF Humbucker Preset:** $L_p = 4.6\,\text{H}$, $R_p = 8.2\,\text{k}\Omega$, $C_p = 150\,\text{pF}$, $R_{\text{vol}} = R_{\text{tone}} = 500\,\text{k}\Omega$, $C_t = 22\,\text{nF}$, $C_{\text{cab}} = 450\,\text{pF}$ $\implies$ resonant peak $\approx 2.8\,\text{kHz}$ (warm vocal midrange).

---

## 9. Calibrated Physical String Parameter Tables

### Table 9.1 — Electric Steel `.010–.046` (Scale $L = 0.6477\,\text{m}$ / 25.5")
| Str | Note | $f_0$ (Hz) | Gauge (in) | Core $d_c$ (mm) | $\mu$ (g/m) | $T_0$ (N) | $E$ (GPa) | $EI$ ($\text{N}\cdot\text{m}^2$) | $EA$ (kN) | Inharm. $B$ |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| 6 | E2 | 82.41 | .046w | 0.406 | 8.24 | 77.8 | 200 | $2.67\times 10^{-4}$ | 25.9 | $8.1\times 10^{-5}$ |
| 5 | A2 | 110.00 | .036w | 0.356 | 5.20 | 87.3 | 200 | $1.58\times 10^{-4}$ | 19.9 | $4.3\times 10^{-5}$ |
| 4 | D3 | 146.83 | .026w | 0.305 | 2.75 | 82.1 | 200 | $8.49\times 10^{-5}$ | 14.6 | $2.4\times 10^{-5}$ |
| 3 | G3 | 196.00 | .017p | 0.432 | 1.15 | 74.0 | 200 | $3.42\times 10^{-4}$ | 29.3 | $1.09\times 10^{-4}$ |
| 2 | B3 | 246.94 | .013p | 0.330 | 0.673 | 68.7 | 200 | $1.16\times 10^{-4}$ | 17.1 | $4.0\times 10^{-5}$ |
| 1 | E4 | 329.63 | .010p | 0.254 | 0.398 | 72.3 | 200 | $4.08\times 10^{-5}$ | 10.1 | $1.3\times 10^{-5}$ |

*(Steel Woodhouse damping: $\eta_F \approx 1.8\times 10^{-4}$, $\eta_A \approx 0.9$, $\eta_B \approx 2.0\times 10^{-3}$; tuned so $T_{60}$ is ~8–14 s on electric low E, ~4–7 s on high E before neck/body absorption.)*

### Table 9.2 — Acoustic Steel `.012–.053` Phosphor Bronze (Scale $L = 0.645\,\text{m}$ / 25.4")
| Str | Note | $f_0$ (Hz) | Gauge (in) | Core $d_c$ (mm) | $\mu$ (g/m) | $T_0$ (N) | $E$ (GPa) | $EI$ ($\text{N}\cdot\text{m}^2$) | $EA$ (kN) |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| 6 | E2 | 82.41 | .053w | 0.432 | 11.40 | 107.6 | 200 | $3.42\times 10^{-4}$ | 29.3 |
| 5 | A2 | 110.00 | .042w | 0.381 | 7.22 | 121.2 | 200 | $2.07\times 10^{-4}$ | 22.8 |
| 4 | D3 | 146.83 | .032w | 0.356 | 4.25 | 126.9 | 200 | $1.58\times 10^{-4}$ | 19.9 |
| 3 | G3 | 196.00 | .024w | 0.305 | 2.38 | 126.5 | 200 | $8.49\times 10^{-5}$ | 14.6 |
| 2 | B3 | 246.94 | .016p | 0.406 | 1.02 | 103.5 | 200 | $2.67\times 10^{-4}$ | 25.9 |
| 1 | E4 | 329.63 | .012p | 0.305 | 0.573 | 103.6 | 200 | $8.49\times 10^{-5}$ | 14.6 |

### Table 9.3 — Classical Nylon Normal-High Tension (Scale $L = 0.650\,\text{m}$)
| Str | Note | $f_0$ (Hz) | $d$ (mm) | $\mu$ (g/m) | $T_0$ (N) | $E$ (GPa) | $EI$ ($\text{N}\cdot\text{m}^2$) | $EA$ (kN) |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| 6 | E2 | 82.41 | 1.12w | 6.26 | 71.8 | 6.0 (core) | $8.5\times 10^{-5}$ | 3.20 |
| 5 | A2 | 110.00 | 0.91w | 3.55 | 72.5 | 6.0 (core) | $5.5\times 10^{-5}$ | 2.80 |
| 4 | D3 | 146.83 | 0.76w | 2.08 | 75.8 | 6.0 (core) | $4.0\times 10^{-5}$ | 2.40 |
| 3 | G3 | 196.00 | 1.02p | 0.93 | 60.4 | 4.5 | $2.39\times 10^{-4}$ | 3.68 |
| 2 | B3 | 246.94 | 0.81p | 0.59 | 60.8 | 4.5 | $9.51\times 10^{-5}$ | 2.32 |
| 1 | E4 | 329.63 | 0.71p | 0.45 | 82.6 | 4.5 | $5.61\times 10^{-5}$ | 1.78 |

*(Nylon Woodhouse damping: $\eta_F \approx 1.2\times 10^{-3}$, $\eta_A \approx 1.4$, $\eta_B \approx 1.8\times 10^{-2}$ — much stronger high-frequency viscoelastic bending loss than steel, creating nylon's warm, rounded attack and decay.)*
