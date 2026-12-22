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

3. **Stopping Finger (D&A 2020 Fig. 12, as in §4.5):**
   - A fret spring/damper ($10^6$ N/m, 1 Ns/m) at the fret and a pad spring/damper ($10^4$ N/m, 10 Ns/m) at $x_f - \min(6\,\text{mm}, 0.3\,\Delta x_\text{fret})$, ramped in with a 2.5 ms press time constant. The vertical polarization is pulled to the fret-crown height, the horizontal one to 0.
   - On the grid, each total is spread over a normalized window (so the physical totals do not depend on $h$) and applied as a centered implicit spring (added to the tridiagonal $\mathbf{M}_d$), so it is passive and its energy is counted.

---

## 4. String Architecture B: Modal-SAV (`ModalSavString`)

### 4.1 Exact Stiff-String Modes (Zero Numerical Dispersion)
For a string of length $L$, tension $T_0$, linear density $\mu = \rho A$, and bending stiffness $B_s = EI$, the pinned-pinned eigenfunctions are:

$$\phi_m(x) = \sqrt{\frac{2}{L}}\sin\left(\frac{m\pi x}{L}\right), \qquad p_m = \frac{m\pi}{L}, \qquad m = 1,\dots,N_m$$

with **exact** modal angular frequencies:

$$\omega_m = p_m \sqrt{\frac{T_0}{\mu} + \frac{EI}{\mu} p_m^2} = 2\pi m f_0 \sqrt{1 + B m^2}, \qquad B = \frac{\pi^2 EI}{T_0 L^2}$$

Modes are kept up to $f_{\max} = 10\,\text{kHz}$ (Debut & Antunes 2020, Sec. IV.A), also requiring $k\,\omega_m(T_{\max}) \le 1.8$ so bends stay stable (cap 160 per polarization). At 96 kHz this gives ~95–106 modes on $E_2$ and ~30 on $E_4$ per polarization.

### 4.2 Exact 3-Parameter Physical Woodhouse/Valette Loss Model
Following Woodhouse (2004) and Debut & Antunes (2020, Eq. 49), each mode $m$ gets its **exact measured damping ratio**:

$$\zeta_m = \frac{1}{2}\frac{T_0 \left(\eta_F + \eta_A / \omega_m\right) + \eta_B EI p_m^2}{T_0 + EI p_m^2}$$

with modal mass $M_m = \mu$, modal stiffness $K_m = \mu \omega_m^2$, and modal damping $C_m = 2\mu \zeta_m \omega_m$.
Note: under string bends ($T_{\text{eff}} = \beta_{\text{bend}} T_0$), $\omega_m(t)$ is updated with the tension. Modes are only admitted if $k\,\omega_m(T_{\max}) \le 1.8$, so the leapfrog pre-warp stays well inside its stability bound $k\omega < 2$ at maximum bend.

### 4.3 Modal Nonlinearity & Pointwise Unilateral Fret Collisions via SAV
1. **Exact Kirchhoff–Carrier Nonlinear Potential:**
   Since $\int_0^L (\partial_x y)^2 dx = \sum_{m=1}^{N_m} p_m^2 q_m^2$:
   $$S(\mathbf{q}) = \frac{1}{2}\sum_{m=1}^{N_m} p_m^2 \left((q_{\perp,m})^2 + (q_{\parallel,m})^2\right), \qquad V'_{\text{KC}}(\mathbf{q}) = \frac{EA - T_0}{2 L} S(\mathbf{q})^2 \ge 0$$
   $$\frac{\partial V'_{\text{KC}}}{\partial q_{p,m}} = \frac{EA - T_0}{L}\, S(\mathbf{q})\, p_m^2 q_{p,m}$$
   Notice this evaluates in strictly **$O(N_m)$** operations!
2. **Unilateral Fret/Fretboard Contacts:**
   Evaluate $y_\perp(x_c) = \sum_m \phi_m(x_c) q_{\perp,m}$ at active contact locations $x_c$ (e.g. target fret crown, adjacent fret crowns for buzz, and finger-stopping point):
   $$V'_{\text{bar}}(\mathbf{q}_\perp) = \sum_{c} \frac{K_{b,c}}{\alpha + 1}\left[b_c - y_\perp(x_c)\right]_+^{\alpha + 1} \ge 0$$
   with gradient projected onto modes via $\phi_m(x_c)$ and passive Hunt–Crossley damping $\gamma_b$. The contact set is the frets just beyond the stopping fret plus the 12th fret (for low frets / open strings); there is no amplitude gating, so $V'$ is a function of the state only.

### 4.4 Bridge Coordinate, Bordered Mass Matrix and the Joint Constraint
Each polarization is $y_p(x,t) = \frac{x}{L}u_p(t) + \sum_m \phi_m(x) q_{p,m}(t)$, where $u_p$ is the saddle displacement. Then
$$\mathbf{M} = \mu\begin{bmatrix} L/3 & \boldsymbol{\gamma}^T \\ \boldsymbol{\gamma} & \mathbf{I}\end{bmatrix},\quad \gamma_m = \int_0^L \tfrac{x}{L}\phi_m\,dx = \sqrt{\tfrac{2}{L}}\frac{(-1)^{m+1}}{p_m},\qquad K_{uu} = T/L,\ K_{qq} = \operatorname{diag}(T p_m^2 + EI p_m^4).$$
Bilbao et al. (2022, Sec. 2.1) allow any constant SPD $\mathbf{M}$, so the SAV scheme and its energy identity carry over unchanged. $\mathbf{M} + \tfrac{k}{2}\mathbf{C}$ is inverted in $O(N)$ through its Schur complement.

**Deviation from Debut & Antunes Eq. 19 (documented on purpose):** D&A use a pinned-free basis with the bridge constraint imposed by Udwadia–Kalaba. In a *truncated* basis that constraint is a Rayleigh–Ritz approximation: at their 10 kHz basis size the rigid-bridge string is +2.9 / +6.9 / +11.7 cents sharp on E2 / G3 / E4 (worse when fretted, and not fixable by static correction because of bending). The ramp + hinged-mode basis is exact in the rigid-bridge limit and still couples to the body through the exact kinematic constraint $Y_s(x_b) = Y_b(r_s)$ (D&A Eq. 21a).

### 4.5 Stopping Finger and Static Correction
The finger follows D&A Fig. 12: a stiff spring/damper at the fret ($k_{F1} = 10^6$ N/m, $c_{F1} = 1$ Ns/m) and a soft pad just behind it ($10^4$ N/m, 10 Ns/m), pulling the vertical polarization to the fret-crown height and the horizontal one to 0. They enter as centered implicit springs ($P \mathrel{+}= \tfrac{k}{2}c + \tfrac{k^2}{2}k_S$ per operator), so each contributes a non-negative spring energy and the step stays passive. All point operators are applied with Woodbury on cached $\mathbf{M}_d^{-1}\mathbf{a}_i$.

A point spring on a truncated basis is over-stiff by the static compliance of the discarded modes, $R(x) = \sum_{m>N}\phi_m(x)^2/(T p_m^2 + EI p_m^4)$, which makes fretted notes 7–14 cents sharp on E4. The spring is replaced by $k_\text{eff} = 1/(1/k + R(x))$, with $R(x)$ summed exactly over 4000 tail modes plus the integral of the remainder (rescaled by the averaged residual under bends). Test 11 compares the time-domain pitch with the exact eigenfrequency of the continuous model (secular equation of the rank-2 spring update over 20000 modes): agreement is within 0.3 cents.

**Fretted notes are not at 12-TET in this model.** A point constraint on a continuous stiff string keeps the slope continuous across the fret, so the dead segment partly clamps the speaking length while nut and saddle are hinged. The exact continuous model is +2.3 / +2.9 / +3.6 cents sharp at frets 1 / 5 / 9 on a wound E2 (+0.9 to +1.4 on E4). This is a consequence of the model's boundary conditions (the same ones as D&A: hinged nut, point-spring finger); no claim is made here about how much of it real, compensated instruments show.

---

## 5. Excitation Mechanics (Biomechanical Plectrum & Finger Pluck)

A pluck at normalized position $\beta = x_p / L$ with pluck angle $\theta$ (angle from vertical normal to top plate) is modeled as a physical 2-phase contact-slip interaction:
1. **Stick / Deformation Phase ($0 \le t < t_{\text{rel}}$):**
   - Plectrum/fingertip moves along $(\cos\theta, \sin\theta)$ applying a spatially distributed Gaussian/raised-cosine force window $w(x - x_p; w_p)$ of width $w_p$ ($2.5\,\text{mm}$ stiff pick, $6.0\,\text{mm}$ flesh fingertip) with local pick-string stiffness $k_p$ and damping $r_p$ (naturally scattering and damping existing vibrations on re-strike!).
   - Peak force scales with MIDI velocity ($F_{\max} \in [0.4, 8.0]\,\text{N}$).
2. **Slip / Release Phase ($t_{\text{rel}} \le t < t_{\text{rel}} + \tau_r$):**
   - Smooth cosine release over finite release time $\tau_r$ ($0.25\text{–}0.6\,\text{ms}$ for stiff pick, $1.2\text{–}3.0\,\text{ms}$ for flesh finger) plus a tiny velocity-scaled contact friction micro-transient (bandlimited noise burst proportional to slip speed during release).

---

## 6. Joint 6-String Bridge Coupling (Zero 1-Sample Lag, No Net Coupling Work)

At the bridge ($x = L$), all 6 strings in both polarizations ($12$ string channels: $s \in \{0..5\}, p \in \{\perp, \parallel\}$) couple to the body/neck modes simultaneously at step $n$ with **zero sample delay** (Invariant #3).

### 6.1 Linearized Joint Solve at Step $n$
For each string channel $i \in \{0..11\}$:
- Each string returns its free saddle velocity $u_p^\text{free}$ and its exact $2\times 2$ saddle mobility $\mathbf{A}_s$ (from $P^{-1}$, including the point operators and the SAV rank-1 cross-polarization term), so that $u_p^{n+1/2} = u_p^\text{free} - \sum_{p'} A_{s,pp'}F_{p'}$.
- For the body/neck modal bank with $N_B$ modes (including the Christensen–Vistisen low-frequency modes), each mode $r$ has mass $m_r$, damping $c_r$, stiffness $k_r$, and mode-shape coupling vector $\boldsymbol{\phi}_r \in \mathbb{R}^{12}$ (vertical components from D&A Fig. 3; horizontal components are zero by default, i.e. a rigid in-plane saddle per D&A Eq. 21b).
- Under centered trapezoidal / Verlet integration, mode $r$'s velocity at step $n+\frac{1}{2}$ depends linearly on the 12 bridge forces $\mathbf{F}^n$:
  $$v_{B,r}^{n+\frac{1}{2}} = v_{B,r}^{\text{free}} + \gamma_r \boldsymbol{\phi}_r^T \mathbf{F}^n, \qquad \gamma_r = \frac{k}{m_r + \frac{k}{2}c_r + \frac{k^2}{4}k_r} > 0$$
- The body velocity vector at the 12 string-saddle channels is:
  $$\mathbf{v}_B^{n+\frac{1}{2}} = \mathbf{v}_B^{\text{free}} + \mathbf{G}_B \mathbf{F}^n, \qquad \mathbf{G}_B = \sum_{r=1}^{N_B} \gamma_r \boldsymbol{\phi}_r \boldsymbol{\phi}_r^T \succeq 0 \quad (12\times 12\text{ SPD/SPSD})$$
- Kinematic continuity at the saddle ($\mathbf{v}_s^{n+\frac{1}{2}} = \mathbf{v}_B^{n+\frac{1}{2}}$, D&A Eq. 21a) gives a $12 \times 12$ SPD system:
  $$\left(\operatorname{blockdiag}(\mathbf{A}_s) + \mathbf{G}_B\right)\mathbf{F}^n = \mathbf{v}_s^{\text{free}} - \mathbf{v}_B^{\text{free}} - \mathbf{G}_B\mathbf{f}_\text{break}$$
- $\mathbf{A}_s$ changes every step (finger springs, SAV term), so the system is factored every step. With a rigid in-plane saddle ($\mathbf{G}_B$ has no H rows/columns, D&A Eq. 21b) the H forces are eliminated per string and a $6\times 6$ Schur complement is factored instead.
- Because both sides see the same force and the same constraint velocity, the coupling does no net work: the total string + body energy is non-increasing (Test 10, all four solver/body combinations).

### 6.2 Saddle Break-Angle Forcing (Longitudinal/Tension Coupling to Body)
Optionally, the dynamic tension fluctuation $\Delta T_s(t)$ over the saddle break angle $\psi_s$ loads the vertical body channel:
$$F_{\text{break},\perp,s}^n = \Delta T_s^n \sin\psi_s$$
It is applied inside the joint solve, so the kinematic constraint still holds exactly. It is an **open-loop** load: the string's tension potential has no matching reaction, so it is not energy-conserving and is switched off in the passivity test. The former horizontal term $\Delta T\cos\psi\,\rho_\text{rock}$ was removed: it put a longitudinal force into a transverse channel.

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
- **Classical Concert (Friederich #694, Debut & Antunes 2020 Table I and Fig. 3):**
  - Low-frequency triplet fitted exactly to D&A Table I modes 1, 2 and 4 (89.4 Hz / 1.5 % / 0.40 kg, 182.6 Hz / 1.82 % / 0.08 kg, 310.2 Hz / 0.89 % / 0.47 kg): its third (back-plate) mode is the measured monopole-like 310 Hz mode, so the bridge mobility has exactly the 10 Table I peaks below 900 Hz (Test 4 checks frequency and peak mobility $1/(2m\zeta\omega)$). Fitted $V = 12.5$ L. Approximation: the three triplet modes share one top-plate shape across the strings (mean of Fig. 3 modes 1–2), whereas Fig. 3's 310 Hz mode falls off more towards the treble strings.
  - D&A Table I modes 3 and 5–10 (229.9 … 848.4 Hz) with the published $\zeta$ and modal masses; shapes across the six strings read from D&A Fig. 3 and normalized to $\max|\phi| = 1$ (848.4 Hz: shape not published, uniform assumed).
  - 47 statistical modes 0.9–6.2 kHz with random smooth shapes: a model choice to extend the measured band, not measured.
  - Horizontal saddle channels are rigid by default (D&A Eq. 21b). An optional in-plane rocking bank exists but is not sourced from the papers.
  - Tonewoods: European spruce matches Brémaud (2012) ($\rho = 450\,\text{kg/m}^3$, $E_L/\rho = 28.4$, $\tan\delta = 0.0071$). Cedar is a scaled spruce body (mass 0.84×, frequency 0.94×, damping 0.78×); Brémaud supports the direction qualitatively but gives no numbers for it. The Sitka dreadnought body is hand-set, not calibrated.
  - Radiation is proportional to modal volume acceleration only (no ad-hoc velocity term).
- **Stereo Virtual Mic Output:** Two spatial radiation weight vectors $\mathbf{w}_{\text{micL}}, \mathbf{w}_{\text{micR}}$ (e.g., 12th-fret mic emphasizing upper clarity & string articulation + lower-bout/bridge mic emphasizing $A_0$/$T(1,1)$ warmth and wood body).

---

## 8. Path B — Clean Solid-Body Electric Guitar

### 8.1 Structural Modes at the Bridge, the Nut and the Frets
**Bridge.** The Strat uses 11 modes fitted to the bridge admittance of Yudasaka et al. (2025); it was measured at one point, so all saddles share one V and one H motion and the joint solve is an exact $2\times 2$. The other electrics use a hand-set 10-mode bank (95–1150 Hz, modal masses 2.4–8.5 kg, $\zeta$ 1.4–3%), not taken from the papers.

**Neck.** Modes $r$ with real shapes $(\psi_{\perp,r}, \psi_{\parallel,r})$ at the nut and every fret give the $2\times 2$ admittance
$$Y_{pq}(f,\omega) = \sum_r \frac{\psi_{p,r}(f)\,\psi_{q,r}(f)}{m_r}\,\frac{j\omega}{\omega_r^2-\omega^2+2j\zeta_r\omega_r\omega},$$
reciprocal and passive by construction. For the Strat, $\omega_r, \zeta_r, \psi_r$ are fitted to the curves of Yudasaka et al. (2025, Fig. 2), read off the figures (`measured_guitar.h`): 20 modes, 109–1730 Hz.

- *Speaking fret:* the clamp $F = k_F(y - y_T - y_N) + c_F(\dot y - \dot y_N)$ (centered) stands on the neck. Eliminating the neck modes' centered update gives $\mathbf{F} = \mathbf{D}^{-1}\mathbf{F}_\text{free}$, $\mathbf{D} = \mathbf{I} + \tfrac12(k\,k_F + c_F)\mathbf{Y}_k$ with the $2\times 2$ step mobility $\mathbf{Y}_k$. The diagonal of $\mathbf{D}^{-1}$ softens the clamp of each polarisation; the off-diagonal couples them and enters the closed-form solve as a $2\times 2$ low-rank update between the Woodbury and Sherman–Morrison steps.
- *Nut:* the string's end moves with the neck, $y(0)=n$. With $g_m = \sqrt{2/L}/p_m$ (projection of $1-x/L$) the elastic energy is $\tfrac12\sum_m K_m(q_m - g_m n)^2 + \tfrac{T}{2L}(u-n)^2$. Its cross terms are forces at step $n$, like $K z^n$, so no solve is needed and the discrete energy stays exact.
- *Checks (Test 20B):* lossless energy constant to $<10^{-10}$; extra decay of a partial equals $2 f_1 Z_0\,\mathrm{Re}\,Y$ at nut and frets; the low E's fast-decaying partials sit where the paper measured them. Against the paper's measured decay rates (Fig. 9b, 110 partials below 1 kHz, frets 0–14) the correlation is 0.59 (the paper's own waveguide model: 0.58; the hand-set neck used before: 0.24), with one line fitted to each partial's level from 0.1 to 1.45 s. The paper does not state its window, and the result depends on it: from 0.05 to 0.65 s it is 0.47, mostly because of one beating partial (fret 9, 418 Hz); the rank correlation stays at 0.65–0.67.
- *Two-stage decay:* near 175 Hz the neck at fret 1 moves along one line tilted about 29° from vertical (the paper's V, H and coupled curves agree on this within about 2 dB), so a vertical pluck decays fast and then leaves a slow tail: 3.1 /s at first, 0.3 /s after 1 s (rigid bridge). The low E's second partial there gives 0.96 /s over the long window and 2.63 /s over the early one; measured: 2.46 /s.
- *Known misses* (low E, rates in 1/s, 0.1–1.45 s). They are left as they are rather than tuned by hand; better data (neck and string measured with the same capo or finger in place) would be needed.

  | Partials | Measured | This model | Paper's model |
  |---|---:|---:|---:|
  | 2nd, fret 3, 197 Hz | 0.54 | 2.76 | 1.77 |
  | 2nd, fret 4, 208 Hz | 0.55 | 1.50 | 1.46 |
  | 2nd, fret 5, 221 Hz | 0.12 | 1.44 | 1.36 |
  | 2nd, fret 6, 234 Hz | 0.28 | 1.59 | 0.93 |
  | 3rd, fret 9, 418 Hz | 0.95 | 2.07 | 1.99 |
  | 3rd, fret 12, 498 Hz | 0.91 | 2.18 | 0.74 |
  | 6th, fret 5, 664 Hz | 1.13 | 2.63 | 1.30 |
  | 6th, fret 8, 790 Hz | 1.46 | 2.75 | 1.68 |
  | 10th, fret 2, 931 Hz | 4.10 | 1.63 | 1.85 |

  The first five are too fast in the paper's model as well, so its admittance and string data do not fully agree there. The next three are this model's own; about half to two thirds of their excess is the damping of the stopping finger's soft pad (10 Ns/m, D&A Fig. 12), where the paper used a capo, which it expects to damp less than a finger:

  | Partial | Measured (capo) | This model | Without pad damping | String alone, with / without pad damping |
  |---|---:|---:|---:|---:|
  | Fret 12, 498 Hz | 0.91 | 2.18 | 1.58 | 1.09 / 0.51 |
  | Fret 5, 664 Hz | 1.13 | 2.63 | 1.59 | 1.02 / 0.64 |
  | Fret 8, 790 Hz | 1.46 | 2.75 | 1.98 | 1.43 / 0.78 |

  The rest is bridge and neck. At fret 12 the partial sits closer to the narrow 498 Hz bridge mode than the paper's did (497.5 against 494.2 Hz). At fret 5 the fitted neck and bridge alone predict about 1.6 /s, more than the measured total. At fret 8 the prediction is also too high, with no specific cause known. The pad damping stays: it is a published finger model, and without it the rms error over all 110 partials rises from 0.72 to 0.84 /s (below 700 Hz it falls from 0.63 to 0.54).

  Above about 800 Hz several measured partials die faster than in both models (last row is the largest); the paper blames the capo.

- *Limits:* nothing is known outside 100–2000 Hz; the paper's coupled bridge curve exceeds what a passive single point allows near 735 Hz and is not reproduced there; every string has its own copy of the neck; the FDTD solver has no neck.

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
