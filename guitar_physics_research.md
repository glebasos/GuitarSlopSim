# Mathematical & Physical Modeling of Guitar Sound Emission: Literature Review & VST Engineering Guide

This report synthesizes the foundational physics, governing equations, seminal research papers, and real-time numerical synthesis architectures required to build a physically accurate guitar simulator application and VST3/AU plugin (covering both **acoustic/classical** and **solid-body electric** guitars).

---

## 1. End-to-End Physical Signal Chain

A guitar is a **coupled, multi-physics vibro-acoustic system**. Sound does not come directly from the strings (which are acoustically tiny dipoles with poor radiation efficiency); it emerges from energy transfer across every stage of the instrument.

```mermaid
flowchart LR
    E["Excitation: Finger / Plectrum (Contact, Slip, Release)"] --> S["Vibrating Strings (2 Transverse Polarizations + Longitudinal + Stiffness + Nonlinearity)"]
    F["Frets, Fretboard & Stopping Finger (Collisions, Buzz, Bending)"] <--> S
    S <--> B["Bridge & Nut Coupling (Admittance Matrix, Sympathetic Strings)"]
    
    subgraph Acoustic["Acoustic / Classical Guitar Path"]
        B <--> TP["Orthotropic Braced Top Plate (Soundboard)"]
        TP <--> AC["Internal Air Cavity & Soundhole (Helmholtz A0 Mode)"]
        AC <--> BP["Back Plate & Ribs"]
        TP --> RAD["3D Acoustic Radiation (Monopole + Multipole Directivity)"]
        AC --> RAD
    end

    subgraph Electric["Solid-Body Electric Guitar Path"]
        B <--> NB["Neck & Body Structure (Point Conductance & Dead Spots)"]
        S --> PU["Magnetic Pickup (Spatial Aperture + Nonlinear Flux + Magnet Pull)"]
        PU --> RLC["Electrical Circuit (Coil Inductance, Capacitance, Pots, Cable Load)"]
        RLC --> AMP["Preamp / Amp / Cabinet"]
    end
```

---

## 2. Governing Mathematical & Physical Models

### 2.1 Linear & Stiff Damped String Vibration

A real steel or nylon guitar string is not an ideal wave equation—it has **bending stiffness** (causing inharmonicity where upper partials stretch sharp) and **frequency-dependent losses** (air drag, internal viscoelastic friction, and boundary losses).

The damped **Euler–Bernoulli stiff string PDE** for transverse displacement $y(x,t)$ along length $x \in [0, L]$ is:

$$\rho A \frac{\partial^2 y}{\partial t^2} = T_0 \frac{\partial^2 y}{\partial x^2} - E I \frac{\partial^4 y}{\partial x^4} - 2 \rho A \sigma_0 \frac{\partial y}{\partial t} + 2 \rho A \sigma_1 \frac{\partial^3 y}{\partial t \, \partial x^2}$$

Where:
- $\rho$ = material density, $A = \pi r^2$ = cross-sectional area (effective linear density $\mu = \rho A$)
- $T_0$ = resting string tension, wave speed $c = \sqrt{T_0 / (\rho A)}$
- $E$ = Young's modulus, $I = \frac{\pi r^4}{4}$ = area moment of inertia (for wound strings, $I$ is dominated by the inner core wire while $\mu$ includes the winding mass)
- $\sigma_0 \ge 0$ = frequency-independent damping (dominated by air viscosity and low-frequency loss)
- $\sigma_1 \ge 0$ = frequency-dependent viscoelastic damping (causes higher partials to decay faster)

From this PDE, the modal frequencies $f_n$ exhibit **inharmonicity**:

$$f_n = n f_0 \sqrt{1 + B n^2}, \qquad B = \frac{\pi^3 E r^4}{4 T_0 L^2}$$

> [!NOTE]
> $B$ is small on guitar strings (roughly $10^{-5}$ to $2 \times 10^{-4}$). On steel strings it is **highest on the plain G** (≈ $1.1 \times 10^{-4}$ for a .017" string at ~74 N on a 648 mm scale) and **lowest on the plain high E** (≈ $1.3 \times 10^{-5}$ for a .010" string); wound strings use the core diameter only. On classical guitars, although nylon's Young's modulus (~4–5 GPa) is ~40× lower than steel's, $B$ scales with $d^4$, so a thick ~1.02 mm nylon G at ~55 N reaches $B \approx 1 \times 10^{-4}$ (comparable to a plain steel G, while a 0.71 mm nylon high E sits near $1.8 \times 10^{-5}$). Unlike the piano, guitar inharmonicity sits near the threshold of audibility for many notes (Järveläinen et al. 2001), so it matters most for plain G strings and high fret positions. It costs nothing to include in FDTD or modal strings, so keep it, but don't expect it to carry realism on its own.

---

### 2.2 Dual Polarizations, Bridge Coupling & Two-Stage Decay

A plucked string vibrates simultaneously in **two orthogonal transverse planes**:
1. **Vertical (perpendicular to the top plate)**: $y_{\perp}(x,t)$ — couples strongly into the acoustic soundboard, radiating loud initial energy and decaying faster.
2. **Horizontal (parallel to the top plate)**: $y_{\parallel}(x,t)$ — couples weakly into the top plate, sustaining much longer.

Because the bridge saddle and soundboard have anisotropic mechanical admittance $\mathbf{Y}_b(\omega)$ (a $2 \times 2$ complex matrix per string, or $12 \times 12$ across all 6 strings), slight detuning between the vertical and horizontal boundary conditions causes **polarization beating** and the characteristic **two-stage decay** (prompt sound followed by long aftersound), originally formulated by Gabriel Weinreich (1977) and extended to guitars by Woodhouse (2004) and Välimäki et al.

At the bridge ($x = L$), the force $\mathbf{F}_b(t)$ exerted by the strings relates to bridge velocity $\mathbf{v}_b(t)$ via:

$$\mathbf{V}_b(\omega) = \mathbf{Y}_b(\omega) \mathbf{F}_b(\omega), \qquad F_{b,i}(t) = -T_{0,i} \left.\frac{\partial y_i}{\partial x}\right|_{x=L} + E_i I_i \left.\frac{\partial^3 y_i}{\partial x^3}\right|_{x=L}$$

Coupling all 6 strings through a shared bridge admittance naturally reproduces **sympathetic string resonance** (unplucked open strings ringing when harmonically related notes are played).

#### Tension Fluctuations Drive the Bridge Directly
The string passes over the saddle at a **break angle** $\psi$ (set by saddle height and tie-block/pin geometry). Any change in string tension $\Delta T(t)$ — from the Kirchhoff–Carrier term or from longitudinal waves arriving at the saddle — therefore produces an extra bridge force $\approx \Delta T(t)\sin\psi$ perpendicular to the top, plus a longitudinal component that rocks the bridge. Because $\Delta T$ contains the *squares* of the transverse motion, this path injects double-frequency and sum/difference components (and longitudinal-mode energy) straight into the body. It is the main route by which string nonlinearity becomes audible in the radiated sound, and it is absent if the bridge is driven only by $-T_0\,\partial_x y$.

---

### 2.3 Nonlinear String Dynamics: Tension Modulation & Longitudinal Modes

When a string is plucked hard, finite transverse displacement stretches its total length, dynamically increasing tension. This creates:
- **Downward pitch glide** right after a hard pluck (as tension relaxes back to $T_0$)
- **Harmonic regeneration** ("missing modes" re-appearing even if plucked at a node, Legge & Fletcher 1984)
- **Longitudinal waves** traveling much faster ($c_L = \sqrt{E/\rho} \gg c_T$), generating audible high-frequency "phantom partials" and metallic attack transients

#### Kirchhoff–Carrier Approximation (Spatially Averaged Tension Modulation)
The simplest physically grounded nonlinear extension replaces $T_0$ with instantaneous tension $T(t)$:

$$T(t) = T_0 + \frac{E A}{2 L} \int_0^L \left[ \left(\frac{\partial y_\perp}{\partial x}\right)^2 + \left(\frac{\partial y_\parallel}{\partial x}\right)^2 \right] dx$$

Kirchhoff–Carrier assumes longitudinal waves travel infinitely fast (tension is uniform along the string at every instant), so it has no longitudinal resonances and cannot produce phantom partials.

#### Coupled Transverse–Longitudinal System (Third-Order Approximation; Morse–Ingard / Bilbao)
For longitudinal–transverse energy exchange (important for aggressive steel-string acoustic and slap transients), transverse displacement $\mathbf{y}(x,t) = (y_\perp, y_\parallel)$ couples to longitudinal displacement $\zeta(x,t)$. Expanding the geometrically exact string model to third order in the displacements gives (Bilbao 2009, ch. 8):

$$\rho A \frac{\partial^2 \zeta}{\partial t^2} = \frac{\partial}{\partial x} \left[ E A \frac{\partial \zeta}{\partial x} + \frac{E A - T_0}{2} \left|\frac{\partial \mathbf{y}}{\partial x}\right|^2 \right]$$

$$\rho A \frac{\partial^2 \mathbf{y}}{\partial t^2} = \frac{\partial}{\partial x} \left[ \left( T_0 + (E A - T_0) \left( \frac{\partial \zeta}{\partial x} + \frac{1}{2} \left|\frac{\partial \mathbf{y}}{\partial x}\right|^2 \right) \right) \frac{\partial \mathbf{y}}{\partial x} \right] - E I \frac{\partial^4 \mathbf{y}}{\partial x^4} + \text{damping}$$

> [!NOTE]
> This is **not** the geometrically exact model: that one keeps the full nonlinearity of the strain (square roots of $(1+\zeta_x)^2 + |\mathbf{y}_x|^2$) and is only needed for very large amplitudes. The coefficient is $(EA - T_0)$, not $EA$. For steel strings ($EA \approx 10\,\text{kN}$ vs. $T_0 \approx 70\,\text{N}$) the difference is ~1%; for nylon ($EA \approx 2\,\text{kN}$) it is a few percent.

---

### 2.4 Excitation Mechanics: Plectrum & Finger Plucking

Plucking position $x_p = \beta L$ imposes a spatial comb-filter envelope on the excited modal amplitudes:

$$A_n \propto \frac{\sin(n \pi \beta)}{n^2}$$

However, a real pluck is **not** an instantaneous ideal triangular release:
1. **Contact / Stick-Deformation Phase**: The fingertip (viscoelastic flesh + rigid nail) or flexible plectrum pushes and pulls the string in both vertical and horizontal planes at angle $\theta$, introducing localized damping and finite contact width $w_p$ (which rolls off high harmonics faster than $1/n^2$).
2. **Slip / Release Phase**: As restoring force overcomes friction/geometry, the string slides off the tip/nail/pick over a finite release time $\tau_r$, creating a short burst of scraping noise and asymmetrical wave fronts. $\tau_r$ depends strongly on the plucking device: a stiff plectrum releases very quickly (often well under a millisecond), while flesh-only finger plucks release more slowly. Take values from plucking measurements (e.g. Pavlidou 1997) or your own high-speed recordings rather than a single fixed figure. The pluck angle $\theta$ at release also sets how the initial energy splits between the two polarizations.
3. **Re-striking an Already Vibrating String**: If the string is already moving when the pick approaches, the pick damps/scatters existing traveling waves before releasing the new pluck—accurately modeled via **passive scattering junctions** (Cuzzucoli & Lombardo 1999; Evangelista & Eckerholm 2010; Evangelista & Smith 2010).

---

### 2.5 Frets, Fretboard, Stopping Fingers & Collisions

Real guitar playability depends heavily on unilateral contact mechanics:
- **Fret & Fretboard Collisions**: For a rigid barrier located at height $b(x)$ (a continuous fretboard profile plus discrete raised fret crowns at positions $x_{f_k}$), the string experiences a one-sided penalty force when $y_\perp(x,t) < b(x)$:

$$f_{\text{barrier}}(x,t) = \begin{cases} K_b \left[ b(x) - y_\perp(x,t) \right]^{\alpha} \left( 1 - \gamma_b \frac{\partial y_\perp}{\partial t} \right)_+, & y_\perp(x,t) < b(x) \\ 0, & y_\perp(x,t) \ge b(x) \end{cases}$$

Where $K_b$ is contact stiffness, $\alpha \in [1, 2.5]$ is the Hunt–Crossley power-law exponent, and $\gamma_b$ adds nonlinear impact dissipation.
- This single physical mechanism simultaneously produces **fretting, hammer-ons, pull-offs, fret buzz/rattle, string slap, and sitar-like bridge/fret grazing** without ad-hoc sample triggers.
- **Finger Stopping**: Modeled as a moving lumped mass-spring-damper ($m_f, k_f, r_f$) pressing the string down against a fret crown, naturally producing finger-slide noise, vibrato, and muted/palm-muted dead notes. The finger pad also damps the short segment between the fret and the nut-side of the finger, so that segment should not be left as a free, lossless string.
- **String Bends**: A real bend is a large *horizontal* displacement (several mm) of the string across the fret crown, with friction holding it there; the pitch rise comes from the geometric stretching of the string. The barrier model above only acts in the vertical polarization and has no friction, so it cannot reproduce a held bend on its own. Practical options: (a) add a frictional horizontal contact at the stopping fret, or (b) impose the bend as a controlled increase in $T_0$ (a +2-semitone bend needs ≈ +26% tension, since $f \propto \sqrt{T}$). Either way, choose the FDTD grid spacing $h$ for the **highest** tension you will allow, or the scheme will violate its stability (CFL) condition mid-bend.

---

### 2.6 Acoustic Guitar Body, Air Cavity & Sound Radiation

#### Low-Frequency Coupled Resonator Model (Christensen & Vistisen 1980)
Between $80\,\text{Hz}$ and $300\,\text{Hz}$, an acoustic guitar behaves like a **bass-reflex enclosure** driven by the bridge force $F_b(t)$. The fundamental top-plate monopole mode $T(1,1)$ (effective mass $m_p$, stiffness $k_p$, damping $r_p$, effective area $S_p$) couples to the air slug oscillating in the soundhole (effective mass $m_h$, area $S_h$) via the cavity air compliance (volume $V$, air density $\rho_a$, speed of sound $c_a$):

With plate and air-slug displacements $x_p, x_h$ both taken **positive outward** and $\Delta p$ the internal overpressure:

$$m_p \ddot{x}_p + r_p \dot{x}_p + k_p x_p = F_b(t) + S_p \Delta p$$

$$m_h \ddot{x}_h + r_h \dot{x}_h = S_h \Delta p$$

$$\Delta p = -\frac{\rho_a c_a^2}{V} \left( S_p x_p + S_h x_h \right)$$

Substituting $\Delta p$, the cavity air acts as a spring $K_a = \rho_a c_a^2 / V$ that **stiffens** the plate ($k_p \to k_p + K_a S_p^2$), sets the Helmholtz frequency ($\omega_h^2 = K_a S_h^2 / m_h$), and couples the two through the symmetric term $K_a S_p S_h$. Keep the stiffness matrix symmetric: a sign slip here (e.g. $-S_p \Delta p$ in the plate equation) makes the air spring soften the plate and breaks passivity, which can blow up a time-domain simulation.

Solving this coupled ODE splits the uncoupled top-plate frequency $f_p$ and Helmholtz cavity frequency $f_h$ into two prominent coupled peaks:
- **$A_0$ (~95–110 Hz)**: Air slug and top plate move out of phase (strong soundhole radiation).
- **$T(1,1)$ (~180–220 Hz)**: Top plate and air slug move in phase (strong top-plate radiation).
- Adding a flexible back plate ($m_b, k_b, r_b$) yields the classic **three-oscillator low-frequency triplet** seen in real guitars.
- **Validity**: this lumped model only holds up to roughly 300 Hz. Above that, body modes depend on the exact bracing, thickness and wood of one particular instrument and cannot be predicted from nominal material data accurately enough for synthesis. For a physically faithful *specific* guitar, fit the modal bank to measured bridge admittance and bridge-force-to-microphone transfer functions (impact hammer + accelerometer/microphone).

#### Full 3D Fluid–Structure Interaction (Derveaux, Chaigne, Joly & Bécache 2003)
At mid and high frequencies ($>300\,\text{Hz}$), the soundboard exhibits dozens of orthotropic plate bending modes shaped by fan or X-bracing:
1. **Soundboard**: Damped heterogeneous orthotropic **thin-plate** equation for $w(x,y,t)$ with directional bending rigidities $D_x, D_y, D_{xy}, \nu_{xy}$. Derveaux et al. (2003) solved a damped orthotropic **Kirchhoff–Love** plate with a spectral method; later finite-element studies of heavily braced or thicker soundboards often upgrade to **Reissner–Mindlin** plate theory to include transverse shear and rotary inertia.
2. **Air Field**: 3D linear acoustic wave equation $\frac{1}{c_a^2}\frac{\partial^2 p}{\partial t^2} - \nabla^2 p = 0$ inside the cavity and radiating into free space through the soundhole.
3. **Boundary Coupling**: Kinematic velocity continuity on the plate surface $\mathbf{u}\cdot\mathbf{n} = \frac{\partial w}{\partial t}$ and net pressure jump driving the plate.

#### Acoustic Radiation
In the far field at distance $R$ and angle $(\theta, \phi)$, each structural body mode $m$ acts as a radiator with frequency-dependent radiation efficiency (monopole modes radiate efficiently at low frequencies; dipole/quadrupole modes cancel locally at low frequencies and become directional above the coincidence frequency). For real-time synthesis, the entire linear body + radiation path from bridge force to microphone position can be represented either as a **parallel bank of complex modal oscillators (2nd-order resonant filters)** or via **commuted/partitioned impulse response convolution**. Full 3D fluid–structure simulation (above) is an offline reference tool, not a real-time option.

> [!IMPORTANT]
> **Use one transfer path per force direction.** The vertical polarization pushes the bridge perpendicular to the top (driving the monopole-like modes), while the horizontal polarization mostly **rocks** the bridge about its long axis. These have different bridge admittances *and* different radiation transfer functions to the microphone. A single shared body filter for both polarizations gets the two-stage decay right only by accident and misrepresents the aftersound's timbre. Model at least a 2×2 (vertical/horizontal) admittance and two radiation filters per string position, measured separately.

---

### 2.7 Solid-Body Electric Guitar: Neck/Body Coupling & Magnetic Pickups

#### Mechanical Coupling & "Dead Spots"
Even on a solid-body electric guitar, energy leaks from strings into the neck and body through the nut, frets, and bridge. As shown by **Fleischer & Zwicker (1998, 1999)** and **Paté, Le Carrou & Fabre (2014)**, the decay rate of a partial depends on the real part of the **mechanical point conductance** $\operatorname{Re}\{Y(\omega)\}$ at the string terminations. Whenever a string mode aligns with a flexural resonance of the neck (commonly around the 10th–15th frets on the G/B strings), energy drains rapidly—creating **dead spots**.

#### Electromagnetic Pickup Physics
A magnetic pickup senses the **rate of change of magnetic flux** $\Phi$ linked through its coil of $N$ turns (Faraday's Law):

$$v_{\text{emf}}(t) = -N \frac{d\Phi(y_\perp, y_\parallel)}{dt} = -N \left( \frac{\partial \Phi}{\partial y_\perp} \dot{y}_\perp + \frac{\partial \Phi}{\partial y_\parallel} \dot{y}_\parallel \right)$$

Four physical effects define authentic electric guitar tone:
1. **Pickup Position & Spatial Aperture Comb Filtering**: Sampling at $x_{pu}$ acts like a comb filter with notches at harmonics where $x_{pu}$ is a node. Finite magnetic pole-piece aperture width $W$ acts as a spatial low-pass window (wider apertures attenuate high frequencies; dual-coil **humbuckers** add a second comb filter due to coil spacing $d_{\text{coils}}$).
2. **Nonlinear Flux Saturation (Static Waveshaping)**: Because magnetic field strength falls nonlinearly with distance from the pole piece ($z_0 - y_\perp$), the induced flux $\Phi(y_\perp, y_\parallel)$ is asymmetric in $y_\perp$ (producing **even harmonics**, especially 2nd harmonic) and symmetric in $y_\parallel$ (producing **odd/doubled frequency** components when the string swings horizontally over the pole piece). See **Horton & Moore (2009)** and **Paiva, Pakarinen & Välimäki (2012)**.
3. **Magnetic Pull ("Stratitis")**: The permanent magnet exerts a nonlinear downward attractive force on ferromagnetic strings, locally softening the effective stiffness and causing warbling/inharmonicity if pickup height is too close.
4. **Electrical RLC Resonance & Circuit Loading**: The coil inductance $L_p$ (typically $2\text{–}8\,\text{H}$), winding resistance $R_p$ ($5\text{–}15\,\text{k}\Omega$), parasitic winding capacitance $C_p$, volume/tone potentiometers ($250\text{–}500\,\text{k}\Omega$), tone capacitor ($22\text{–}47\,\text{nF}$), and guitar cable capacitance ($300\text{–}1000\,\text{pF}$) form a resonant low-pass filter peaking at $2\text{–}5\,\text{kHz}$—crucial to the "bite" of single-coils vs. the "warmth" of humbuckers.

---

## 3. Seminal Papers & Reference Bibliography

### Foundational Reference Textbooks
| Author(s) | Title | Publisher / Year | Why It Matters for Your Simulator |
| :--- | :--- | :--- | :--- |
| **N. H. Fletcher & T. D. Rossing** | *The Physics of Musical Instruments* (2nd ed.) | Springer, 1998 | Gold-standard reference for string acoustics, coupled guitar top/back/air cavity circuits, and radiation physics. |
| **A. Chaigne & J. Kergomard** | *Acoustics of Musical Instruments* | Springer, 2016 | Deep mathematical derivations of stiff/nonlinear strings, orthotropic plates, modal coupling, and fluid–structure interaction. |
| **S. Bilbao** | *Numerical Sound Synthesis: Finite Difference Schemes and Simulation in Musical Acoustics* | John Wiley & Sons, 2009 | The complete blueprint for energy-conserving FDTD schemes (stiff strings, nonlinear tension, barriers/frets, plates). |
| **J. O. Smith III** | *Physical Audio Signal Processing* | W3K Publishing / CCRMA Online, 2010 | Exhaustive DSP reference for Digital Waveguides, fractional delays, dispersion allpass filters, and commuted synthesis. |
| **L. Trautmann & R. Rabenstein** | *Digital Sound Synthesis by Physical Modeling Using the Functional Transformation Method* | Springer, 2003 | Analytical PDE-to-modal discretization framework (FTM) for real-time stiff/damped strings and plates. |

### Strings, Digital Waveguides & Nonlinear Tension Modulation
| Author(s) | Title | Venue / Year | Key Contribution for Implementation |
| :--- | :--- | :--- | :--- |
| **K. Karplus & A. Strong** | *Digital Synthesis of Plucked-String and Drum Timbres* | *Computer Music Journal*, 7(2), 43–55, 1983 | Original single delay-loop plucked-string algorithm. |
| **D. A. Jaffe & J. O. Smith** | *Extensions of the Karplus-Strong Plucked-String Algorithm* | *Computer Music Journal*, 7(2), 56–69, 1983 | Added fine pitch tuning (allpass), pick position comb filter, dynamic level lowpass, and decay stretching. |
| **J. O. Smith III** | *Physical Modeling Using Digital Waveguides* | *Computer Music Journal*, 16(4), 74–91, 1992 | Formalized bidirectional traveling-wave waveguide theory and scattering junctions. |
| **V. Välimäki, J. Huopaniemi, M. Karjalainen & Z. Jánosy** | *Physical Modeling of Plucked String Instruments with Application to Real-Time Sound Synthesis* | *JAES*, 44(5), 331–353, 1996 | Definitive commuted waveguide guitar architecture + parameter extraction from real recordings. |
| **M. Karjalainen, V. Välimäki & T. Tolonen** | *Plucked-String Models: From the Karplus-Strong Algorithm to Digital Waveguides and Beyond* | *Computer Music Journal*, 22(3), 17–32, 1998 | Comprehensive survey covering dual-polarization, fractional delays, excitation shaping, and body modeling. |
| **G. Weinreich** | *Coupled Piano Strings* | *JASA*, 62(6), 1474–1484, 1977 | Mathematical theory of bridge-admittance string coupling, beating, and two-stage decay. |
| **K. A. Legge & N. H. Fletcher** | *Nonlinear Generation of Missing Modes on a Vibrating String* | *JASA*, 76(1), 5–12, 1984 | Experimental & theoretical foundation for tension-modulation harmonic coupling. |
| **T. Tolonen, V. Välimäki & M. Karjalainen** | *Modeling of Tension Modulation Nonlinearity in Plucked Strings* | *IEEE Trans. Speech Audio Process.*, 8(3), 300–310, 2000 | Low-cost waveguide implementation of tension modulation via time-varying fractional delay. |
| **S. Bilbao** | *Conservative Numerical Methods for Nonlinear Strings* | *JASA*, 118(5), 3316–3327, 2005 | Provably energy-stable FDTD schemes for coupled transverse–longitudinal nonlinear strings. |
| **C. Valette & C. Cuesta** | *Mécanique de la corde vibrante* | Hermès, 1993 | Physical string loss model (air viscosity, internal friction, thermoelasticity) used for realistic frequency-dependent damping. |
| **H. Järveläinen, V. Välimäki & M. Karjalainen** | *Audibility of the Timbral Effects of Inharmonicity in Stringed Instrument Tones* | *Acoustics Research Letters Online*, 2(3), 2001 | Perceptual thresholds for inharmonicity — shows when string stiffness is actually audible. |

### Plucking, Touch, Frets & Real-Time FDTD Guitar Synthesis
| Author(s) | Title | Venue / Year | Key Contribution for Implementation |
| :--- | :--- | :--- | :--- |
| **M. Pavlidou & B. E. Richardson** | *The String-Finger Interaction in the Classical Guitar* (+ Pavlidou PhD Thesis, Cardiff 1997) | *ISMA* 1995 / *Proc. Inst. Acoust.* 1997 | Detailed biomechanical model of fingertip flesh + nail deformation, slip, and release transients. |
| **G. Cuzzucoli & V. Lombardo** | *A Physical Model of the Classical Guitar, Including the Player's Touch* | *Computer Music Journal*, 23(2), 52–69, 1999 | Classic coupled waveguide model of finger-string plucking and damping mechanics. |
| **G. Evangelista & F. Eckerholm** | *Player-Instrument Interaction Models for Digital Waveguide Synthesis of Guitar Touch and Collisions* | *IEEE TASLP*, 18(4), 822–832, 2010 | Waveguide scattering formulation for plucking, fretting, and string-fret collisions. |
| **G. Evangelista & J. O. Smith III** | *Structurally Passive Scattering Element for Modeling Guitar Pluck Action* | *Proc. DAFx-10*, Graz, 2010 | Guarantees strict passivity/stability for interactive plucking junctions in digital waveguides. |
| **M. Ducceschi, S. Bilbao & C. Desvages** | *Modelling Collisions of Nonlinear Strings Against Rigid Barriers: Conservative Finite Difference Schemes with Application to Sound Synthesis* | *Proc. 22nd International Congress on Acoustics (ICA)*, Buenos Aires, 2016 | Energy-conserving barrier/fret collision formulation without spurious energy blow-up. |
| **S. Bilbao, A. Torin & V. Chatziioannou** | *Numerical Modeling of Collisions in Musical Instruments* | *Acta Acustica united with Acustica*, 101(1), 2015 | Energy-conserving penalty-potential collision framework for strings, mallets and barriers. |
| **V. Chatziioannou & M. van Walstijn** | *Energy Conserving Schemes for the Simulation of Musical Instrument Contact Dynamics* | *J. Sound Vib.*, 339, 2015 | Provably stable time-stepping for Hunt–Crossley-type contact forces. |
| **C. Issanchou, S. Bilbao, J.-L. Le Carrou, C. Touzé & O. Doaré** | *A Modal-Based Approach to the Nonlinear Vibration of Strings Against a Unilateral Obstacle: Simulations and Experiments in the Pointwise Case* | *J. Sound Vib.*, 393, 2017 | Modal string + collision scheme validated against measurements — shows modal strings handle contact. |
| **C. Issanchou, V. Acary, F. Pérignon, C. Touzé & J.-L. Le Carrou** | *Nonsmooth Contact Dynamics for the Numerical Simulation of Collisions in Musical String Instruments* | *JASA*, 143(5), 2018 | Distributed string–obstacle contact (fretboard-like) compared with experiments. |
| **S. Bilbao, R. Russo, C. J. Webb & M. Ducceschi** | *Real-Time Guitar Synthesis* | *Proc. DAFx24*, Guildford, 2024 | **State-of-the-art real-time guitar FDTD**: combines geometric nonlinearity, fretboard, fret rattle, and finger stopping using non-iterative IEQ/SAV methods suitable for real-time VSTs. |

### Acoustic Guitar Body, Air Cavity & Radiation
| Author(s) | Title | Venue / Year | Key Contribution for Implementation |
| :--- | :--- | :--- | :--- |
| **O. Christensen & B. B. Vistisen** | *Simple Model for Low-Frequency Guitar Function* | *JASA*, 68(3), 758–766, 1980 | Analytical coupled-oscillator equations for the $A_0$ Helmholtz and $T(1,1)$ top-plate resonance doublet. |
| **J. Meyer** | *Function, Construction and Quality of the Guitar* (ed. E. V. Jansson) | Royal Swedish Academy of Music, 1983 | Links top-plate/cavity frequency response curves and directivity to perceived guitar tonal quality. |
| **M. J. Elejabarrieta, A. Ezcurra & C. Santamaría** | *Coupled Modes of the Resonance Box of the Guitar* (& 2000 soundboard evolution paper) | *JASA*, 111(5), 2283–2292, 2002 | Experimental modal shapes and frequencies of top plate, back plate, and cavity air modes. |
| **G. Derveaux, A. Chaigne, P. Joly & E. Bécache** | *Time-Domain Simulation of a Guitar: Model and Method* | *JASA*, 114(6), 3368–3383, 2003 | Full 3D time-domain PDE simulation coupling string, orthotropic soundboard, air cavity, and exterior acoustic radiation. |
| **J. Woodhouse** | *On the Synthesis of Guitar Plucks* (Part I) & *Plucked Guitar Transients: Comparison of Measurements and Synthesis* (Part II) | *Acta Acustica united with Acustica*, 90(5), 928–965, 2004 | Benchmarks modal synthesis against real guitar measurements; quantifies exact string intrinsic damping & bridge coupling requirements. |
| **T. J. W. Hill, B. E. Richardson & S. J. Richardson** | *Acoustical Parameters for the Characterisation of the Classical Guitar* | *Acta Acustica united with Acustica*, 90(2), 335–348, 2004 | Effective modal masses, frequencies, Q-factors, and radiation parameters for synthesizing realistic acoustic bodies. |

### Electric Guitar Vibro-Acoustics & Magnetic Pickups
| Author(s) | Title | Venue / Year | Key Contribution for Implementation |
| :--- | :--- | :--- | :--- |
| **T. Jungmann** | *Theoretical and Practical Studies on the Behavior of Electric Guitar Pick-ups* | Master's Thesis, Helsinki University of Technology (HUT), 1994 | Classic electromagnetic and electrical circuit analysis of single-coil and humbucker pickups. |
| **H. Fleischer & T. Zwicker** | *Mechanical Vibrations of Electric Guitars* (1998) & *Investigating Dead Spots of Electric Guitars* (1999) | *Acta Acustica united with Acustica*, 84 & 85 | Explains electric guitar sustain variation and dead spots via neck/body mechanical point conductance. |
| **N. G. Horton & T. R. Moore** | *Modeling the Magnetic Pickup of an Electric Guitar* | *American Journal of Physics*, 77(2), 144–150, 2009 | Clean magnetic-charge mathematical model accurately predicting induced voltage and pickup nonlinearity. |
| **R. C. D. Paiva, J. Pakarinen & V. Välimäki** | *Acoustics and Modeling of Pickups* | *JAES*, 60(10), 768–782, 2012 | Audio-DSP-ready pickup model combining nonlinear distance-dependent flux distortion with RLC tone/cable circuit modeling. |
| **A. Paté, J.-L. Le Carrou & B. Fabre** | *Predicting the Decay Time of Solid Body Electric Guitar Tones* | *JASA*, 135(5), 3045–3055, 2014 | Predictive quantitative model of string sustain combining intrinsic string loss and neck/body joint coupling. |

---

## 4. Choosing a Real-Time Synthesis Architecture for Your VST / App

Different physical modeling paradigms trade off **CPU budget**, **nonlinear physical realism** (fret buzz, slap, dynamic pitch bend), and **parameter editability** (changing wood, bracing, scale length, or string gauge on the fly).

| Method | Best For | CPU Cost (6 Strings @ 48 kHz) | Strengths | Limitations |
| :--- | :--- | :--- | :--- | :--- |
| **Commuted Digital Waveguide (DWG)** | Acoustic & electric VSTs needing ultra-low CPU & high polyphony | **Very Low** (~1–3% of 1 core) | Trivial to run 6+ dual-polarization strings; exact pitch via fractional delay; body IR can be commuted into pluck excitation. | Commuting breaks down for continuous nonlinearities (fret buzz, re-plucking, bowing, sympathetic coupling). |
| **Full Bidirectional DWG + Scattering Junctions** | Expressive acoustic/electric VSTs with re-plucking, sympathetic coupling & pickups | **Low** (~3–8% of 1 core) | Physical access to string velocity/displacement at any point $x$ (ideal for pickups & pluck position); easy dual-polarization + bridge matrix. | Stiffness requires tuned allpass cascades; distributed fretboard collisions are tricky compared to FDTD. |
| **FDTD with IEQ / SAV** (Bilbao et al. 2024) | Ultra-authentic physical simulators (fret rattle, slap, bends, exact stiffness & tension modulation) | **Medium–High** (~10–25% of 1 core with SIMD/AVX2) | Captures stiff strings, geometric nonlinearity, continuous fretboard, discrete frets, and finger stopping *from first principles* with provable non-iterative stability. | Higher memory bandwidth & SIMD engineering required; CFL stability condition ties spatial grid spacing $h$ to sample rate $f_s$ (requiring care for slides/tuning changes). |
| **Modal Synthesis / FTM** | Acoustic guitar body (top/back/air cavity), electric neck resonances, **and strings** | **Low–Medium** (40–150 body resonators; strings need all modes up to Nyquist, comparable to FDTD) | Zero numerical dispersion; exact mode frequencies and **arbitrary per-mode damping** (so measured string loss curves can be matched directly); trivial real-time editing of body parameters and microphone directivity; naturally couples to DWG or FDTD strings at the bridge. | Collisions require all modes up to Nyquist and a careful time-stepping scheme. This has been done and validated against measurements (Issanchou et al. 2017, 2018), so collisions are a cost issue rather than a fundamental limitation. |

### Recommended Production Hybrid Architectures

For a modern **C++ / JUCE (or CLAP/VST3/AU)** guitar simulator, the strongest approach is a **hybrid physical engine** that uses the optimal solver for each physical domain:

> [!TIP]
> **Architecture 1 — Maximum Physical Fidelity (Next-Gen Simulator)**
> - **Strings + Frets + Fingers**: 6 dual-polarization **1D FDTD strings using Scalar Auxiliary Variable (SAV) / Invariant Energy Quadratisation (IEQ)** (following Bilbao, Russo, Webb & Ducceschi, *DAFx24*). Run with AVX2/NEON SIMD vectorization across grid points or strings. **Alternative**: a modal description of the linear string (exact frequencies, per-mode measured damping) with the nonlinear tension and collision forces handled by SAV — same stability guarantees, without FDTD's numerical dispersion or the two-parameter $\sigma_0/\sigma_1$ loss model.
> - **Acoustic Guitar Body**: Coupled directly at the bridge via an **explicit/semi-implicit Modal Bank** (60–120 modes parameterized by top plate, back plate, and Helmholtz cavity physics, optionally blended with a short partitioned convolution tail for high-frequency wood diffuse reflections).
> - **Electric Guitar Path**: Read $y_\perp(x_{pu},t)$ and $y_\parallel(x_{pu},t)$ across the pickup spatial window $\rightarrow$ **Paiva/Horton nonlinear flux & derivative model** $\rightarrow$ **Wave Digital Filter (WDF)** or zero-delay-feedback (ZDF) RLC pickup + volume/tone pot + cable circuit.

> [!TIP]
> **Architecture 2 — Lightweight / Ultra-Responsive (Mobile + Desktop VST)**
> - **Strings**: 6 dual-polarization **Bidirectional Digital Waveguides** with:
>   - Lagrange or Thiran allpass **fractional delay** (for smooth pitch bends & vibrato without zipper noise)
>   - 2nd–4th order **dispersion allpass filter** (tuned to Euler–Bernoulli $B$)
>   - Low-order **loop loss filter** (shelving/biquad matching Woodhouse's measured intrinsic string damping)
>   - **Tolonen et al. (2000)** tension-modulation fractional delay modulation
>   - **Evangelista & Smith (2010)** passive plucking & finger-touch scattering junctions
> - **Bridge & Body**: $12 \times 12$ bridge scattering/admittance coupling into a **Modal Body Bank** (acoustic) or **Neck-Admittance Modal Traps** (electric dead spots) + **Nonlinear Pickup + RLC Circuit**.

---

## 5. Key Engineering Pitfalls for VST / App Implementation

1. **Numerical Stability Under Real-Time Parameter Modulation**:
   - Pitch bends, slides, and tension modulation change string length/tension every sample. Naive delay-line interpolation or explicit FDTD grids can inject energy and blow up. Use **energy-balanced / passive schemes** (SAV/IEQ for FDTD; structurally passive scattering junctions and allpass/Lagrange fractional delays for DWG).
2. **Sample-Rate Independence & Oversampling**:
   - Nonlinearities (magnetic pickup flux saturation, fret/barrier impacts, tension modulation) generate high-frequency harmonics that alias harshly at 44.1/48 kHz. Running the string/collision/pickup core at **2× oversampling (88.2/96 kHz)** dramatically reduces both aliasing and FDTD numerical dispersion, while keeping the acoustic body modal bank/convolution at the host sample rate.
3. **Physical Calibration (Parameter Estimation)**:
   - Even exact PDEs sound unconvincing with guessed constants. Calibrate string parameters ($\mu, T_0, B, \sigma_0, \sigma_1$) from real string manufacturer specs (D'Addario/Savarez tension charts) and calibrate acoustic body modes ($f_m, Q_m, \text{modal mass } M_m$) from bridge admittance measurements (see Woodhouse 2004 Part II and Hill/Richardson 2004).
4. **Realistic String Damping**:
   - The $\sigma_0/\sigma_1$ terms in §2.1 give a decay rate that rises with the square of frequency through only two parameters. Measured string losses (air viscosity, internal friction, thermoelasticity; Valette & Cuesta 1993, Woodhouse 2004) do not follow that shape across the whole band. Fit $\sigma_0, \sigma_1$ to two measured $T_{60}$ values and accept the error elsewhere, or use per-mode damping (modal strings) or a higher-order loss filter (waveguides) to match the measured curve.
5. **Passive String–Body Coupling**:
   - Coupling an FDTD or modal string to a modal body bank must be solved **jointly** at each time step (a small linear solve for the bridge force and velocity). Updating the string with last sample's bridge motion and the body with this sample's force adds a one-sample delay that is not passive and can make strongly coupled modes (e.g. near $T(1,1)$) grow instead of decay.
6. **Playability & Performance Layer (MIDI $\rightarrow$ Physics)**:
   - A physical model only sounds like a guitarist when driven by realistic physical gestures: automatic fretboard string-assignment/voicing, pick direction alternation (downstroke/upstroke angle $\theta$), strum timing offsets ($8\text{–}40\,\text{ms}$ across strings), left-hand damping during chord changes, and subtle pitch-pull under fretting force.

---

## 6. Verified Open-Access Papers, DOIs & 2020–2026 Research Frontier

Retrieved and verified using the **OpenAlex** (`literature-search-openalex`) and **arXiv** (`literature-search-arxiv`) academic search databases.

### 6.1 Cutting-Edge 2020–2026 Physical, Hybrid & Differentiable Guitar Papers
| Paper & Authors | Year / Venue | Key Contribution for Modern Guitar VSTs | Direct Link / Open-Access PDF |
| :--- | :--- | :--- | :--- |
| **Towards Physics-Informed Neural Networks for Stiff Guitar String Vibrations** — X. Luan, K. Okada, R. Tabata & G. Scavone | 2026 (arXiv) | Benchmarks Physics-Informed Neural Networks (PINNs) against FDTD and wire-breaking laser-profiler measurements of stiff guitar strings. | https://arxiv.org/pdf/2609.21795v1 |
| **PolyMap: A 64-Channel Polyphonic Guitar Pickup System** — D. Wieland, J. Roth & C. Studer (ETH Zürich) | 2026 (DAFx26 / arXiv) | 8 magnetic pickups per string (64 channels) for high-resolution spatial sensing of string vibration along $x$ and pickup-position synthesis validation. | https://arxiv.org/pdf/2608.27522v1 |
| **Stable Differentiable Modal Synthesis for Learning Nonlinear Dynamics** — V. Zheleznov, S. Bilbao, A. Wright & S. King | 2026 (JAES / arXiv) | Combines gradient-based parameter learning with provably stable nonlinear modal synthesis—ideal for calibrating physical guitar models from real audio. | https://arxiv.org/pdf/2601.10453v3 |
| **Learning Nonlinear Dynamics in Physical Modelling Synthesis using Neural ODEs** — V. Zheleznov, S. Bilbao, A. Wright & S. King | 2025 (DAFx25 / arXiv) | Learns unmodeled nonlinearities directly inside physical-modeling ODEs while preserving physical interpretability. | https://arxiv.org/pdf/2505.10511v1 |
| **Explicit Exactly Energy-Conserving Methods for Hamiltonian Systems** — S. Bilbao, M. Ducceschi & F. Zama | 2022 (arXiv) | Mathematical core behind explicit, non-iterative energy-conserving SAV/IEQ solvers used in real-time nonlinear guitar FDTD plugins. | https://arxiv.org/pdf/2206.12391v2 |
| **Physical Synthesis of Six-String Guitar Plucks Using the Udwadia–Kalaba Modal Formulation** — V. Debut & J. V. Antunes | 2020 (*JASA*) | Complete 6-string coupled modal synthesis with exact constrained-dynamics handling for bridge coupling, plucking, and fretting. | https://doi.org/10.1121/10.0001635 · [OA PDF](https://hal.science/hal-03604430/document) |
| **A Review of Finite Element Studies in String Musical Instruments** — E. Kaselouris, M. Bakarezos, M. Tatarakis & N. A. Papadogiannis | 2022 (*Acoustics*) | Comprehensive FEM review of guitar top/back bracing, soundboard modes, and cavity coupling—great for building parametric modal body banks. | https://doi.org/10.3390/acoustics4010012 · [OA PDF](https://www.mdpi.com/2624-599X/4/1/12/pdf?version=1645609873) |
| **Expressive Guitar Synthesis via Controllable Latent Flow Matching** — H.-W. Fu, Y.-T. Yeh & Y.-H. Yang | 2026 (arXiv) | Two-stage MIDI-to-performance-control ($f_0$ and amplitude trajectories per string) useful as an expressive performance driver ahead of a physical engine. | https://arxiv.org/pdf/2610.36786v1 |
| **GuitarFlow: Realistic Electric Guitar Synthesis From Tablatures** — J. Loth, P. Sarmento, M. Sandler & M. Barthet | 2025 (CMMR / arXiv) | Shows how tablature-driven control (bends, mutes, legatos) bridges symbolic notation and realistic electric guitar expression. | https://arxiv.org/pdf/2510.21872v1 |

### 6.2 Verified DOIs & Open-Access Full-Text Links for Core Foundations
- **K. Karplus & A. Strong (1983)** — *Digital Synthesis of Plucked-String and Drum Timbres* (467 cites): https://doi.org/10.2307/3680062
- **D. A. Jaffe & J. O. Smith (1983)** — *Extensions of the Karplus-Strong Plucked-String Algorithm* (294 cites): https://doi.org/10.2307/3680063
- **M. Karjalainen, V. Välimäki & Z. Jánosy (1993)** — *Towards High-Quality Sound Synthesis of the Guitar and String Instruments* (82 cites, OA): http://hdl.handle.net/2027/spo.bbp2372.1993.010
- **M. Karjalainen, V. Välimäki & T. Tolonen (1998)** — *Plucked-String Models: From the Karplus-Strong Algorithm to Digital Waveguides and Beyond* (180 cites): https://doi.org/10.2307/3681155
- **N. H. Fletcher (1999)** — *The Nonlinear Physics of Musical Instruments* (160 cites): https://doi.org/10.1088/0034-4885/62/5/202
- **V. Välimäki, T. Tolonen & M. Karjalainen (1999)** — *Plucked-String Synthesis Algorithms with Tension Modulation Nonlinearity*: https://doi.org/10.1109/icassp.1999.759860
- **C. Traube & J. O. Smith (2001, IEEE WASPAA)** — *Extracting the Fingering and the Plucking Points on a Guitar String from a Recording*: https://doi.org/10.1109/aspaa.2001.969529
- **J. Bensa, S. Bilbao, R. Kronland-Martinet & J. O. Smith (2003)** — *The Simulation of Piano String Vibration: From Physical Models to Finite Difference Schemes and Digital Waveguides* (128 cites): https://doi.org/10.1121/1.1587146 · [OA PDF](https://www.research.ed.ac.uk/files/11222473/1.1587146.pdf)
- **J. Riionheimo & V. Välimäki (2003)** — *Parameter Estimation of a Plucked String Synthesis Model Using a Genetic Algorithm with Perceptual Fitness Calculation* (53 cites): https://doi.org/10.1155/s1110865703302100 · [OA PDF](https://asp-eurasipjournals.springeropen.com/counter/pdf/10.1155/S1110865703302100)
- **É. Bécache, A. J. Chaigne, G. P. Derveaux & P. Joly (2005, *Computers & Structures* 83)** — *Numerical Simulation of a Guitar* (62 cites): https://doi.org/10.1016/j.compstruc.2004.04.018 · [OA PDF](https://ensta-paris.hal.science/hal-00982757/document)
- **C. Traube (2004)** — *An Interdisciplinary Study of the Timbre of the Classical Guitar* (80 cites): https://doi.org/10.82308/28386 · [OA PDF](https://mcgill.scholaris.ca/bitstreams/6537ba36-1616-46df-99ab-c809883788bb/download)
- **J. Pakarinen & D. T. Yeh (2009)** — *A Review of Digital Techniques for Modeling Vacuum-Tube Guitar Amplifiers* (150 cites, useful for electric guitar VST amp stages): https://doi.org/10.1162/comj.2009.33.2.85 · [OA PDF](https://direct.mit.edu/comj/article-pdf/33/2/85/1855308/comj.2009.33.2.85.pdf)
- **G. Evangelista & F. Eckerholm (2010)** — *Player–Instrument Interaction Models for Digital Waveguide Synthesis of Guitar: Touch and Collisions* (62 cites): https://doi.org/10.1109/tasl.2009.2038822 · [OA Repository](http://urn.kb.se/resolve?urn=urn:nbn:se:liu:diva-55524)
- **I. Brémaud (2012)** — *Acoustical Properties of Wood in String Instruments Soundboards and Tuned Idiophones* (162 cites — physical tonewood parameters $E_L, E_R, \rho, \tan\delta$): https://doi.org/10.1121/1.3651233 · [OA PDF](https://www.dora.lib4ri.ch/empa/dload/empa:5119/PDF/view)
- **H. Järveläinen, V. Välimäki & M. Karjalainen (2001)** — *Audibility of the Timbral Effects of Inharmonicity in Stringed Instrument Tones* (75 cites): https://doi.org/10.1121/1.1374756
- **G. Derveaux, A. Chaigne, P. Joly & É. Bécache (2003)** — *Time-Domain Simulation of a Guitar: Model and Method* (90 cites): https://doi.org/10.1121/1.1629302
- **S. Bilbao, A. Torin & V. Chatziioannou (2015)** — *Numerical Modeling of Collisions in Musical Instruments* (111 cites): https://doi.org/10.3813/aaa.918813
- **V. Chatziioannou & M. van Walstijn (2015)** — *Energy Conserving Schemes for the Simulation of Musical Instrument Contact Dynamics* (69 cites): https://doi.org/10.1016/j.jsv.2014.11.017
- **C. Issanchou, S. Bilbao, J.-L. Le Carrou, C. Touzé & O. Doaré (2017)** — *A Modal-Based Approach to the Nonlinear Vibration of Strings Against a Unilateral Obstacle: Simulations and Experiments in the Pointwise Case* (55 cites): https://doi.org/10.1016/j.jsv.2016.12.025
- **C. Issanchou, V. Acary, F. Pérignon, C. Touzé & J.-L. Le Carrou (2018)** — *Nonsmooth Contact Dynamics for the Numerical Simulation of Collisions in Musical String Instruments* (24 cites): https://doi.org/10.1121/1.5039740
