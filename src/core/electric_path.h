#pragma once

#include "guitar_build.h"
#include "guitar_types.h"
#include "measured_guitar.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace pg {

// Path B: Clean Solid-Body Electric Guitar Output
//
// Components:
//  1. Solid-body structural bank coupled at the bridge (measured for the Strat, else hand-set with
//     damping per Ryniewicz et al. 2024) + neck mobility at the nut and frets (`makeNeckMobility`)
//     for true dead spots (Yudasaka et al. 2025; Fleischer & Zwicker 1998/1999; Pate et al. 2014).
//  2. Electromagnetic Magnetic Pickups (Horton & Moore 2009; Paiva, Pakarinen & Valimaki 2012):
//     - Spatial pole-piece aperture window + dual-coil humbucker comb spacing
//     - Asymmetric vertical & symmetric horizontal nonlinear distance-dependent flux map
//     - Faraday's law EMF v_emf = -N dPhi/dt
//     - Optional magnetic pull ("Stratitis") force back on string
//  3. Zero-Delay-Feedback (ZDF) Passive Guitar Electronics:
//     - Pickup coil inductance L_p, resistance R_p, parasitic capacitance C_p
//     - Volume pot (250k / 500k), Tone pot + Tone cap (22 nF / 47 nF), Cable cap (450 pF), 1 MOhm amp load
class ElectricPath {
public:
    // Bridge channels: V of strings 0..n-1, then H of strings 0..n-1 (n <= 12)
    static constexpr int kMaxBridgeCh = kMaxStrings * 2;

    enum class PickupSelector {
        Bridge = 0,
        BridgeMiddle = 1,
        Middle = 2,
        MiddleNeck = 3,
        Neck = 4
    };

    struct PickupSpec {
        double posNorm = 0.935;       // x_pu / L (Bridge ~0.935, Mid ~0.840, Neck ~0.748)
        double apertureW = 8.0e-3;    // Pole-piece magnetic aperture FWHM (m)
        double humbuckerSpacing = 0.0;// 0 for single-coil, ~19 mm for PAF humbucker
        double poleHeightZ0 = 2.8e-3; // Resting string-to-pole distance z0 (m)
        double poleRadiusA = 2.6e-3;  // Effective dipole radius a_p (m)
        double sensitivity = 1.0;     // Magnetic flux gain (calibrated to ~150-400 mV peak EMF)
        double magPullStrength = 0.0; // Optional downward magnetic attraction ("Stratitis")
        double polePitch = 10.4e-3;   // Pole-piece (string) spacing across the pickup (m)
        double poleOffsetY = 0.0;     // Optional static lateral string-to-pole misalignment (m) (Lahdevaara pp. 207, 222)
    };

    struct CircuitSpec {
        double Lp = 2.4;        // Coil inductance (H) (Strat ~2.4 H, PAF ~4.6 H)
        double Rp = 6200.0;     // Coil DC winding resistance (Ohm)
        double Cp = 110.0e-12;  // Coil parasitic capacitance (F)
        double Rvol = 250.0e3;  // Volume pot (250k single-coil, 500k humbucker)
        double Rtone = 250.0e3; // Tone pot
        double Ct = 22.0e-9;    // Tone capacitor (22 nF)
        double Ccab = 450.0e-12;// Guitar cable capacitance (~450 pF for 15 ft cable)
        double Rin = 1.0e6;     // Clean amplifier input impedance (1 MOhm Hi / 68 kOhm Lo, Lahdevaara Fig. 7.8)
        double Cbleed = 0.0;    // Optional treble-bleed cap across R_top (F) (Lahdevaara Sec. 4.2, Fig. 4.8)
        double Reddy = 0.0;     // Optional parallel eddy-current core/cover loss R (Ohm; 0 = lossless)
    };

    struct StructuralMode {
        double freqHz = 200.0;
        double zeta = 0.02;
        double mass = 3.5;
        double omega = 0.0, c = 0.0, k = 0.0, gamma = 0.0;
        double aV = 0.0, aQ = 0.0; // free-update coefficients
        std::array<double, kMaxBridgeCh> phi{};
        double q = 0.0, v = 0.0, vFree = 0.0;
    };

    void init(InstrumentType type, double sampleRate, int numStrings = kStdStrings) {
        type_ = type;
        coilPerPickup_ = false;
        fs_ = sampleRate;
        dt_ = 1.0 / sampleRate;
        nStr_ = std::clamp(numStrings, 1, kMaxStrings);
        nCh_ = 2 * nStr_;
        const bool bass = isBassInstrument(type);
        const bool extended = (type == InstrumentType::Electric7String || type == InstrumentType::Electric8String);

        // 1. Configure pickups & passive RLC circuit preset
        if (bass) {
            // Jazz-style bass: two wide single coils (bridge ~84 mm, neck ~165 mm from the saddle
            // on a 34" scale), split-pole aperture, 19 mm string pitch; 250k pots, 47 nF tone cap.
            // The middle selector positions use a virtual pickup between them (as on the Les Paul).
            // Hand-set typical values, not measured.
            pickups_[0] = {0.903, 11.0e-3, 0.0, 3.4e-3, 3.0e-3, 0.80, 0.0, 19.0e-3}; // Bridge SC
            pickups_[1] = {0.856, 11.0e-3, 0.0, 3.5e-3, 3.0e-3, 0.78, 0.0, 19.0e-3}; // Mid (virtual)
            pickups_[2] = {0.810, 11.0e-3, 0.0, 3.6e-3, 3.0e-3, 0.76, 0.0, 19.0e-3}; // Neck SC
            ckt_ = {3.4, 7400.0, 130.0e-12, 250.0e3, 250.0e3, 47.0e-9, 450.0e-12, 1.0e6, 0.0, 0.0};
            selector_ = PickupSelector::Neck;
        } else if (type == InstrumentType::ElectricLesPaulPAF || extended) {
            // Dual PAF Humbuckers (500k pots, 4.6 H coils, nickel-silver cover eddy loss -> warm ~2.7 kHz peak)
            pickups_[0] = {0.930, 8.5e-3, 19.0e-3, 2.5e-3, 2.8e-3, 1.75, 0.0}; // Bridge PAF
            pickups_[1] = {0.840, 8.5e-3, 19.0e-3, 2.7e-3, 2.8e-3, 1.62, 0.0}; // Mid (virtual)
            pickups_[2] = {0.755, 8.5e-3, 19.0e-3, 3.0e-3, 2.8e-3, 1.56, 0.0}; // Neck PAF
            ckt_ = {4.6, 8200.0, 155.0e-12, 500.0e3, 500.0e3, 22.0e-9, 450.0e-12, 1.0e6, 0.0, 280.0e3};
            selector_ = PickupSelector::Neck;
        } else {
            // Classic Stratocaster 3x Alnico V Single-Coils (250k pots, 2.4 H -> glassy ~3.9 kHz peak)
            pickups_[0] = {0.938, 7.5e-3, 0.0, 2.6e-3, 2.4e-3, 1.00, 0.0}; // Bridge SC
            pickups_[1] = {0.842, 7.5e-3, 0.0, 2.8e-3, 2.4e-3, 0.96, 0.0}; // Middle SC
            pickups_[2] = {0.748, 7.5e-3, 0.0, 3.1e-3, 2.4e-3, 0.94, 0.0}; // Neck SC
            ckt_ = {2.4, 6200.0, 110.0e-12, 250.0e3, 250.0e3, 22.0e-9, 450.0e-12, 1.0e6, 0.0, 0.0};
            selector_ = PickupSelector::Neck;
        }

        volume01_ = 1.0;
        tone01_ = 0.85;
        rebuildCircuitMatrices();

        // 2. Solid-body structural modes seen at the bridge: measured for the Strat (Yudasaka et al.
        // 2025, measured_guitar.h), hand-set for the others.
        // Wood-dependent damping scaling calibrated to Ryniewicz et al. (2024, Table 3):
        //   Ash-body electric (Strat): lower damping (xi ~ 0.009) -> brighter, longer body ring
        //   Mahogany/Walnut-body (Les Paul): higher damping (xi ~ 0.020) -> ~2x faster body damping
        // Basses (ash/alder, Strat-like damping) use a lower bank (x0.75 frequency: longer, heavier
        // neck and body). The masses stay: the bass strings' ~3.5x higher wave impedance already
        // couples them more strongly to the same structure, which is Carruth's point that the
        // bass bridge sits on an active antinode (more dead spots than a guitar).
        const double woodDampScale = (type == InstrumentType::ElectricLesPaulPAF || extended) ? 1.35 : 0.72;
        const double bankFreqScale = bass ? 0.75 : 1.0;
        const double bankMassScale = extended ? 1.15 : 1.0;
        struct NeckTrap { double f; double zeta; double mass; bool horiz; };
        constexpr NeckTrap traps[] = {
            { 95.0, 0.018, 6.5, false}, // Whole-body bending
            {148.0, 0.016, 4.8, false}, // First neck flexural mode
            {218.0, 0.014, 3.6, true }, // Neck torsional / lateral mode
            {278.0, 0.012, 2.4, false},
            {342.0, 0.012, 2.8, false}, // Upper neck flexural trap (~F4)
            {445.0, 0.015, 4.2, true },
            {560.0, 0.016, 5.0, false},
            {710.0, 0.018, 6.0, false},
            {890.0, 0.020, 7.2, true },
            {1150.0,0.022, 8.5, false},
        };
        modes_.clear();
        onePoint_ = type == InstrumentType::ElectricStrat;
        if (onePoint_) {
            // Measured at the bridge of a bolt-on solid body; one point, so all strings share it
            for (const auto& t : measured_guitar::kBridge) {
                StructuralMode m;
                m.freqHz = t.freqHz;
                m.zeta = t.zeta;
                m.mass = 1.0;
                updateModeCoefs(m);
                for (int s = 0; s < nStr_; ++s) { m.phi[s] = t.v; m.phi[nStr_ + s] = t.h; }
                modes_.push_back(m);
            }
        } else for (const auto& t : traps) {
            StructuralMode m;
            m.freqHz = t.f * bankFreqScale;
            m.zeta = t.zeta * woodDampScale;
            m.mass = t.mass * bankMassScale;
            updateModeCoefs(m);
            const double half = 0.5 * (nStr_ - 1);
            for (int s = 0; s < nStr_; ++s) {
                double u = (half > 0.0) ? (s - half) / half : 0.0; // -1 (bass side) .. +1 (treble side)
                if (!t.horiz) {
                    m.phi[s] = 0.75 + 0.15 * u;
                    m.phi[nStr_ + s] = 0.12 * u;
                } else {
                    m.phi[s] = 0.15 * u;
                    m.phi[nStr_ + s] = 0.65;
                }
            }
            modes_.push_back(m);
        }

        computeBridgeMobilityMatrix();
        reset();
    }

    // Builder overrides (init time, right after init()): body wood, pickups, coil and pots
    void applyBuild(const BuildOverrides& b) {
        // Solid body: heavier wood = heavier modes at the same shape, damping per wood
        double massS = 1.0, dampS = (b.bodyDamping > 0.0) ? inRange(b.bodyDamping, build_range::kBodyDamping) : 1.0;
        const Wood w0 = solidBodyDefault(type_);
        if (b.bodyWood > 0 && static_cast<Wood>(b.bodyWood) != w0) {
            const WoodInfo& w = woodInfo(static_cast<Wood>(b.bodyWood));
            massS = w.bodyRho / woodInfo(w0).bodyRho;
            dampS *= w.bodyDamp / woodInfo(w0).bodyDamp;
        }
        if (massS != 1.0 || dampS != 1.0) {
            for (auto& m : modes_) { m.mass *= massS; m.zeta *= dampS; updateModeCoefs(m); }
            computeBridgeMobilityMatrix();
        }

        coilPerPickup_ = false;
        for (auto& c : coils_) c = {ckt_.Lp, ckt_.Rp, ckt_.Cp, ckt_.Reddy};
        const bool humPreset = pickups_[0].humbuckerSpacing > 0.0;
        for (int i = 0; i < 3; ++i) {
            PickupSpec& pu = pickups_[i];
            const PickupType t = static_cast<PickupType>(std::clamp(b.pickupType[i], 0, kNumPickupTypes - 1));
            const bool same = t == PickupType::Preset || t == (humPreset ? PickupType::Humbucker : PickupType::SingleCoil);
            if (!same) {
                // Typical coils (Strat single, PAF and P90 values; the P90's are hand-set)
                coilPerPickup_ = true;
                const double heightTrim = 1.0 - 0.03 * i; // presets: slightly weaker towards the neck
                if (t == PickupType::Humbucker) {
                    pu.apertureW = 8.5e-3; pu.humbuckerSpacing = 19.0e-3; pu.poleRadiusA = 2.8e-3; pu.sensitivity = kHumSens * heightTrim;
                    coils_[i] = {4.6, 8200.0, 155.0e-12, 280.0e3};
                } else if (t == PickupType::P90) {
                    pu.apertureW = 10.5e-3; pu.humbuckerSpacing = 0.0; pu.poleRadiusA = 2.8e-3; pu.sensitivity = kP90Sens * heightTrim;
                    coils_[i] = {6.6, 8000.0, 110.0e-12, 0.0};
                } else {
                    pu.apertureW = 7.5e-3; pu.humbuckerSpacing = 0.0; pu.poleRadiusA = 2.4e-3; pu.sensitivity = kSingleSens * heightTrim;
                    coils_[i] = {2.4, 6200.0, 110.0e-12, 0.0};
                }
            }
            if (b.pickupPos[i] > 0.0) pu.posNorm = inRange(b.pickupPos[i], build_range::kPickupPos);
            if (b.pickupHeight[i] > 0.0) pu.poleHeightZ0 = inRange(b.pickupHeight[i], build_range::kPickupHeight);
            if (b.pickupOutput[i] > 0.0) pu.sensitivity *= inRange(b.pickupOutput[i], build_range::kPickupOutput);
        }
        if (b.coilL > 0.0) ckt_.Lp = std::clamp(b.coilL, 0.5, 15.0);
        if (b.coilR > 0.0) ckt_.Rp = std::clamp(b.coilR, 500.0, 25.0e3);
        if (b.coilC > 0.0) ckt_.Cp = std::clamp(b.coilC, 10.0e-12, 1.0e-9);
        if (b.volPot > 0.0) ckt_.Rvol = std::clamp(b.volPot, 10.0e3, 2.0e6);
        if (b.tonePot > 0.0) ckt_.Rtone = std::clamp(b.tonePot, 10.0e3, 2.0e6);
        if (b.toneCap > 0.0) ckt_.Ct = std::clamp(b.toneCap, 1.0e-9, 220.0e-9);
        for (auto& c : coils_) { // explicit coil values win over the pickup type
            if (b.coilL > 0.0) c.L = ckt_.Lp;
            if (b.coilR > 0.0) c.R = ckt_.Rp;
            if (b.coilC > 0.0) c.C = ckt_.Cp;
        }
        selectCoil();
        rebuildCircuitMatrices();
    }

    void reset() {
        for (auto& m : modes_) m.q = m.v = m.vFree = 0.0;
        for (int i = 0; i < 4; ++i) z_[i] = 0.0;
        vEmfPrev_ = 0.0;
    }

    void setSelector(PickupSelector sel) {
        selector_ = sel;
        selectCoil();
        rebuildCircuitMatrices();
    }

    void setKnobs(double volume01, double tone01) {
        volume01_ = std::clamp(volume01, 0.0, 1.0);
        tone01_ = std::clamp(tone01, 0.0, 1.0);
        rebuildCircuitMatrices();
    }

    void setCableCapPf(double pf) {
        ckt_.Ccab = std::clamp(pf, 50.0, 2000.0) * 1.0e-12;
        rebuildCircuitMatrices();
    }

    // Optional treble-bleed capacitor across R_top (Lahdevaara Sec. 4.2, Fig. 4.8; typical 470-1000 pF)
    void setTrebleBleedPf(double pf) {
        ckt_.Cbleed = std::clamp(pf, 0.0, 5000.0) * 1.0e-12;
        rebuildCircuitMatrices();
    }

    // Amplifier input resistance (Lahdevaara Fig. 7.8: Hi jack = 1 MOhm, Lo jack = 68 kOhm)
    void setAmpInputOhms(double ohms) {
        ckt_.Rin = std::clamp(ohms, 10.0e3, 10.0e6);
        rebuildCircuitMatrices();
    }

    // Optional eddy-current parallel damping resistance across pickup coil (0 = disabled)
    void setEddyLossOhms(double ohms) {
        ckt_.Reddy = std::max(0.0, ohms);
        rebuildCircuitMatrices();
    }

    // Static lateral string-to-pole misalignment across all pickups (m; typical 0..1.5 mm)
    void setPoleOffsetY(double meters) {
        double off = std::clamp(meters, -5.0e-3, 5.0e-3);
        for (auto& pu : pickups_) pu.poleOffsetY = off;
    }

    const CircuitSpec& circuit() const { return ckt_; }

    // Neck mobility at the nut and the frets. The Strat takes the bank measured on a bolt-on
    // 25.5" solid body (measured_guitar.h, Yudasaka et al. 2025). No such data exist for the set neck
    // and the basses, which keep hand-set vertical cantilever modes (Fleischer & Zwicker 1998/1999;
    // Pate et al. 2014).
    static NeckMobilitySpec makeNeckMobility(InstrumentType type) {
        NeckMobilitySpec spec{};
        if (isBassInstrument(type)) {
            // Bolt-on 34" bass neck: long, heavy cantilever -> lower modes; the classic bass dead
            // spot sits on the G string around frets 5-7 (C3-D3, ~131-147 Hz). Heel ~fret 16-17.
            spec.setCantilever(0.62, {{{78.0, 0.020, 0.90}, {140.0, 0.016, 0.42}, {300.0, 0.020, 0.65}}});
        } else if (type == InstrumentType::ElectricLesPaulPAF) {
            // Set mahogany neck: heavier modal mass & higher wood damping -> gentler, higher-pitched
            // dead spots (F4: G3 fret 10 / B3 fret 6). Heel ~fret 14-15.
            spec.setCantilever(0.55, {{{198.0, 0.024, 0.65}, {348.0, 0.022, 0.45}, {535.0, 0.024, 0.55}}});
        } else if (isElectricInstrument(type)) {
            // Strat; the 7/8-strings' wider neck is taken as the same one ~20% heavier (hand-set)
            const bool extended = type != InstrumentType::ElectricStrat;
            static_assert(measured_guitar::kNeckModes <= NeckMobilitySpec::kMaxModes);
            spec.enabled = true;
            spec.numModes = measured_guitar::kNeckModes;
            for (int r = 0; r < spec.numModes; ++r) {
                const auto& m = measured_guitar::kNeck[r];
                spec.modes[r] = {m.freqHz * (extended ? 0.97 : 1.0), m.zeta, extended ? 1.2 : 1.0};
                for (int f = 0; f <= kNumFrets; ++f) { spec.shapeV[r][f] = m.v[f]; spec.shapeH[r][f] = m.h[f]; }
            }
        }
        return spec;
    }

    const PickupSpec& pickup(int idx) const { return pickups_[std::clamp(idx, 0, 2)]; }
    PickupSelector selector() const { return selector_; }

    int numStrings() const { return nStr_; }
    int numBridgeChannels() const { return nCh_; }

    // 2n x 2n structural bridge step mobility G_B = sum_r gamma_r phi_r phi_r^T (symmetric PSD)
    const std::array<std::array<double, kMaxBridgeCh>, kMaxBridgeCh>& bridgeMobility() const {
        return G_;
    }

    // All saddles move as one point (one V and one H motion): the joint bridge solve is then 2x2
    bool onePointBridge() const { return onePoint_; }

    std::array<double, kMaxBridgeCh> prepareFreeVelocities() {
        std::array<double, kMaxBridgeCh> vFree{};
        if (onePoint_) {
            double vV = 0.0, vH = 0.0;
            for (auto& m : modes_) {
                m.vFree = m.aV * m.v - m.aQ * m.q;
                vV += m.phi[0] * m.vFree;
                vH += m.phi[nStr_] * m.vFree;
            }
            for (int s = 0; s < nStr_; ++s) { vFree[s] = vV; vFree[nStr_ + s] = vH; }
            return vFree;
        }
        for (auto& m : modes_) {
            m.vFree = m.aV * m.v - m.aQ * m.q;
            for (int ch = 0; ch < nCh_; ++ch) {
                vFree[ch] += m.phi[ch] * m.vFree;
            }
        }
        return vFree;
    }

    void finishBridgeStep(const std::array<double, kMaxBridgeCh>& fBridge) {
        double fV = 0.0, fH = 0.0;
        if (onePoint_) for (int s = 0; s < nStr_; ++s) { fV += fBridge[s]; fH += fBridge[nStr_ + s]; }
        for (auto& m : modes_) {
            double fm = 0.0;
            if (onePoint_) fm = m.phi[0] * fV + m.phi[nStr_] * fH;
            else for (int ch = 0; ch < nCh_; ++ch) fm += m.phi[ch] * fBridge[ch];
            double vNew = m.vFree + m.gamma * fm;
            m.q += 0.5 * dt_ * (m.v + vNew);
            m.v = vNew;
        }
    }

    // Mechanical energy 1/2 m v^2 + 1/2 k q^2 of the structural modes (trapezoidal invariant)
    double mechanicalEnergy() const {
        double e = 0.0;
        for (const auto& m : modes_) e += 0.5 * m.mass * m.v * m.v + 0.5 * m.k * m.q * m.q;
        return e;
    }

    // Nonlinear Faraday EMF for a single string under a pickup (Horton & Moore 2009 / Paiva et al. 2012)
    // yV, vV = aperture-averaged vertical displacement & velocity (m, m/s)
    // yH, vH = aperture-averaged horizontal displacement & velocity (m, m/s)
    // steelMassFactor = ferromagnetic cross-section scaling (plain/wound core)
    // EMF per 1 m/s of string velocity at rest height, for a plain .017 string and sensitivity 1.
    // Sets the absolute output: a hard Strat strum peaks near 1 V at the jack, a PAF near 2 V,
    // and single notes sit at 0.1-0.3 V, as real passive guitars do (so a line out can be
    // calibrated in volts). Hand-set to those typical levels, not measured on one instrument.
    static constexpr double kEmfPerMps = 0.175;

    static double computeStringEmf(const PickupSpec& pu,
                                   double yV, double vV,
                                   double yH, double vH,
                                   double steelMassFactor = 1.0) {
        // Clamp distance above pole piece so string never hits pole singularity
        double zEff = std::max(0.4e-3, pu.poleHeightZ0 + yV);
        double r2 = zEff * zEff + yH * yH + pu.poleRadiusA * pu.poleRadiusA;
        double r2_0 = pu.poleHeightZ0 * pu.poleHeightZ0 + pu.poleRadiusA * pu.poleRadiusA;
        // Normalized exact derivative of Phi(yV, yH) = Phi0 / r^3:
        // -dPhi/dt = 3 * Phi0 * (zEff * vV + yH * vH) / r^5
        // Normalize at rest (yV=yH=0) so unit velocity produces the physical EMF scale (kEmfPerMps)
        double r5 = r2 * r2 * std::sqrt(r2);
        double r5_0 = r2_0 * r2_0 * std::sqrt(r2_0);
        double normGain = kEmfPerMps * pu.sensitivity * steelMassFactor * (r5_0 / pu.poleHeightZ0);
        return normGain * (zEff * vV + yH * vH) / r5;
    }

    // Lateral sensitivity of a pole-piece row to a string displaced sideways by y (bends, transverse
    // vibrato; research doc Sec. 3.4 B). The pole is rotationally symmetric, so its lateral field
    // profile g(y) = (1 + y^2/a_L^2)^(-5/2) is given the same FWHM as the longitudinal aperture
    // (FWHM = 2 a_L sqrt(2^(2/5) - 1) = apertureW), and the coil, which encloses the whole row, sums
    // the neighbouring poles at the string pitch. Normalised to w(0) = 1, w'(0) = 0, so an unbent
    // string is unaffected. With the defaults the string midway between two poles reads -4 dB (the
    // "slight level dip" of Sec. 3.4 B); a lone r^-5 dipole would instead read about -25 dB at the
    // 5.6 mm neck-pickup offset of a full-step bend at fret 10.
    static double lateralWeight(const PickupSpec& pu, double y, double& dwdy) {
        const double aL = 0.5 * pu.apertureW / std::sqrt(std::pow(2.0, 0.4) - 1.0);
        const double inv2 = 1.0 / (aL * aL);
        double w = 0.0, dw = 0.0, w0 = 0.0;
        for (int k = -3; k <= 3; ++k) {
            const double u = y - k * pu.polePitch;
            const double q = 1.0 + u * u * inv2;
            const double g = 1.0 / (q * q * std::sqrt(q));
            w += g;
            dw += -5.0 * u * inv2 * g / q;
            const double u0 = k * pu.polePitch;
            const double q0 = 1.0 + u0 * u0 * inv2;
            w0 += 1.0 / (q0 * q0 * std::sqrt(q0));
        }
        dwdy = dw / w0;
        return w / w0;
    }

    // EMF of a string whose rest position over the pickup is shifted laterally by yBend (moving at
    // vBend). The local dipole law above acts on the vibration around the shifted rest position;
    // the pole-row profile w scales it, and its slope w' converts horizontal motion into EMF
    // directly (the broken H-flux symmetry): Phi = Phi0 w(yB + yH) / r^3 differentiated in time.
    // w, dw = lateralWeight(pu, yBend) (cached by the caller: the offset moves at control rate)
    static double computeStringEmfBent(const PickupSpec& pu,
                                       double yV, double vV, double yH, double vH,
                                       double w, double dw, double vBend, double steelMassFactor = 1.0) {
        const double zEff = std::max(0.4e-3, pu.poleHeightZ0 + yV);
        const double r2 = zEff * zEff + yH * yH + pu.poleRadiusA * pu.poleRadiusA;
        const double r2_0 = pu.poleHeightZ0 * pu.poleHeightZ0 + pu.poleRadiusA * pu.poleRadiusA;
        const double r5 = r2 * r2 * std::sqrt(r2);
        const double r5_0 = r2_0 * r2_0 * std::sqrt(r2_0);
        const double normGain = kEmfPerMps * pu.sensitivity * steelMassFactor * (r5_0 / pu.poleHeightZ0);
        const double vHt = vH + vBend;
        // -dPhi/dt = Phi0 [3 w (z vV + yH vHt) / r^5 - w' vHt / r^3];  normGain carries 3 Phi0
        return normGain * (w * (zEff * vV + yH * vHt) / r5 - dw * vHt * r2 / (3.0 * r5));
    }

    // Process total induced pickup EMF through the ZDF trapezoidal RLC + Volume + Tone + Cable circuit
    // Returns the voltage at the guitar's output jack (V)
    double processCircuitSample(double vEmf) {
        double vAvg = 0.5 * (vEmf + vEmfPrev_);
        vEmfPrev_ = vEmf;

        // z^{n+1} = T * z^n + g * vAvg
        double zNext[4];
        for (int i = 0; i < 4; ++i) {
            double s = gVec_[i] * vAvg;
            for (int j = 0; j < 4; ++j) s += trans_[i][j] * z_[j];
            zNext[i] = s;
        }
        for (int i = 0; i < 4; ++i) z_[i] = zNext[i];
        return z_[3]; // v_out at guitar output jack
    }

    // Analytical frequency response magnitude |H(f)| of the passive RLC circuit (for verification tests!)
    double circuitMagnitudeAtHz(double freqHz) const {
        // Evaluate ZDF discrete transfer function H(z) at z = exp(j * 2*pi*f*dt)
        // z_next = T z + g * 0.5*(1 + z^{-1}) u  =>  (z I - T) Z = g * 0.5*(z + 1) U
        // Even cleaner: evaluate continuous-time exact RLC + pots + cable transfer function
        // and compare against ZDF! Here we evaluate the exact discrete ZDF transfer function.
        // Using power/direct impulse or 4x4 complex solve — let's use simple 4x4 complex Gaussian elim.
        double w = kTwoPi * freqHz * dt_;
        double cr = std::cos(w), ci = std::sin(w);
        // Solve (e^{jw} I - T) X = 0.5*(e^{jw} + 1) g
        double Ar[4][4], Ai[4][4], br[4], bi[4];
        for (int i = 0; i < 4; ++i) {
            br[i] = 0.5 * (cr + 1.0) * gVec_[i];
            bi[i] = 0.5 * ci * gVec_[i];
            for (int j = 0; j < 4; ++j) {
                Ar[i][j] = ((i == j) ? cr : 0.0) - trans_[i][j];
                Ai[i][j] = ((i == j) ? ci : 0.0);
            }
        }
        // Complex Gaussian elimination with partial pivoting
        for (int col = 0; col < 4; ++col) {
            int piv = col;
            double maxA = 0.0;
            for (int r = col; r < 4; ++r) {
                double m = Ar[r][col] * Ar[r][col] + Ai[r][col] * Ai[r][col];
                if (m > maxA) { maxA = m; piv = r; }
            }
            if (piv != col) {
                for (int j = col; j < 4; ++j) {
                    std::swap(Ar[col][j], Ar[piv][j]);
                    std::swap(Ai[col][j], Ai[piv][j]);
                }
                std::swap(br[col], br[piv]);
                std::swap(bi[col], bi[piv]);
            }
            double pr = Ar[col][col], pi = Ai[col][col];
            double pNorm = pr * pr + pi * pi;
            if (pNorm < 1e-30) return 0.0;
            for (int r = col + 1; r < 4; ++r) {
                double fr = (Ar[r][col] * pr + Ai[r][col] * pi) / pNorm;
                double fi = (Ai[r][col] * pr - Ar[r][col] * pi) / pNorm;
                for (int j = col; j < 4; ++j) {
                    Ar[r][j] -= fr * Ar[col][j] - fi * Ai[col][j];
                    Ai[r][j] -= fr * Ai[col][j] + fi * Ar[col][j];
                }
                br[r] -= fr * br[col] - fi * bi[col];
                bi[r] -= fr * bi[col] + fi * br[col];
            }
        }
        double xr[4]{}, xi[4]{};
        for (int r = 3; r >= 0; --r) {
            double sr = br[r], si = bi[r];
            for (int j = r + 1; j < 4; ++j) {
                sr -= Ar[r][j] * xr[j] - Ai[r][j] * xi[j];
                si -= Ar[r][j] * xi[j] + Ai[r][j] * xr[j];
            }
            double pr = Ar[r][r], pi = Ai[r][r];
            double pNorm = pr * pr + pi * pi;
            xr[r] = (sr * pr + si * pi) / pNorm;
            xi[r] = (si * pr - sr * pi) / pNorm;
        }
        return std::sqrt(xr[3] * xr[3] + xi[3] * xi[3]);
    }

    // Active pickup mix weights (bridge, middle, neck) for the 5-way selector
    std::array<double, 3> pickupMixWeights() const {
        switch (selector_) {
        case PickupSelector::Bridge:       return {1.0, 0.0, 0.0};
        case PickupSelector::BridgeMiddle: return {0.5, 0.5, 0.0};
        case PickupSelector::Middle:       return {0.0, 1.0, 0.0};
        case PickupSelector::MiddleNeck:   return {0.0, 0.5, 0.5};
        case PickupSelector::Neck:         return {0.0, 0.0, 1.0};
        }
        return {0.0, 0.0, 1.0};
    }

private:
    static constexpr double kSingleSens = 1.00, kHumSens = 1.75, kP90Sens = 1.40; // PickupSpec::sensitivity by type
    struct Coil { double L = 0.0, R = 0.0, C = 0.0, eddy = 0.0; };
    // Mixed pickup types: the circuit sees the coil(s) of the selected position (mean of two;
    // rebuildCircuitMatrices handles their parallel connection)
    void selectCoil() {
        if (!coilPerPickup_) return;
        const auto w = pickupMixWeights();
        Coil c;
        for (int i = 0; i < 3; ++i) { c.L += w[i] * coils_[i].L; c.R += w[i] * coils_[i].R; c.C += w[i] * coils_[i].C; c.eddy += (coils_[i].eddy > 0.0) ? w[i] / coils_[i].eddy : 0.0; } // conductance
        c.eddy = (c.eddy > 0.0) ? 1.0 / c.eddy : 0.0;
        ckt_.Lp = c.L; ckt_.Rp = c.R; ckt_.Cp = c.C; ckt_.Reddy = c.eddy;
    }
    void updateModeCoefs(StructuralMode& m) const {
        m.omega = kTwoPi * m.freqHz;
        m.c = 2.0 * m.mass * m.zeta * m.omega;
        m.k = m.mass * m.omega * m.omega;
        m.gamma = dt_ / (m.mass + 0.5 * dt_ * m.c + 0.25 * dt_ * dt_ * m.k);
        m.aV = (m.mass - 0.5 * dt_ * m.c - 0.25 * dt_ * dt_ * m.k) * m.gamma / dt_;
        m.aQ = m.k * m.gamma;
    }

    void computeBridgeMobilityMatrix() {
        for (int i = 0; i < kMaxBridgeCh; ++i)
            for (int j = 0; j < kMaxBridgeCh; ++j)
                G_[i][j] = 0.0;
        for (const auto& m : modes_) {
            for (int i = 0; i < nCh_; ++i)
                for (int j = 0; j < nCh_; ++j)
                    G_[i][j] += m.gamma * m.phi[i] * m.phi[j];
        }
    }

    void rebuildCircuitMatrices() {
        // When two pickups are in parallel (pos 2 or 4), effective inductance & resistance halve
        // and coil capacitance doubles -> shifts resonant peak higher ("quack" position!)
        bool parallelTwo = (selector_ == PickupSelector::BridgeMiddle ||
                            selector_ == PickupSelector::MiddleNeck);
        const double Lp = parallelTwo ? (0.5 * ckt_.Lp) : ckt_.Lp;
        const double Rp = parallelTwo ? (0.5 * ckt_.Rp) : ckt_.Rp;
        const double Cp = parallelTwo ? (2.0 * ckt_.Cp) : ckt_.Cp;

        // Audio-taper volume & tone pots (with tiny epsilon floors to avoid division by zero)
        double aVol = std::clamp(volume01_, 0.0, 1.0);
        double aTone = std::clamp(tone01_, 0.0, 1.0);
        // Audio-taper feel: 0.5 on the volume knob -> 25% of the track (-12 dB)
        double volTaper = std::pow(aVol, 2.0);
        double toneTaper = std::pow(aTone, 2.2);

        const double Rtop = std::max(50.0, (1.0 - volTaper) * ckt_.Rvol);
        const double Rbot = std::max(50.0, volTaper * ckt_.Rvol);
        const double RtoneEff = std::max(300.0, toneTaper * ckt_.Rtone);

        // State z = [i_L, v_p, v_Ct, v_out]^T, E * z' = A * z + b * v_emf
        // Including optional treble-bleed capacitor Cbleed across Rtop (between v_p and v_out,
        // Lahdevaara Sec. 4.2 Fig. 4.8) and optional eddy-current parallel coil damping Reddy:
        //  Eq 0: Lp * di_L/dt = -Rp * i_L - v_p + v_emf
        //  Eq 1: (Cp + Cbleed)*dv_p/dt - Cbleed*dv_out/dt =
        //          i_L - (1/RtoneEff + 1/Rtop + G_eddy)*v_p + (1/RtoneEff)*v_Ct + (1/Rtop)*v_out
        //  Eq 2: Ct * dv_Ct/dt = (1/RtoneEff)*v_p - (1/RtoneEff)*v_Ct
        //  Eq 3: -Cbleed*dv_p/dt + (Ccab + Cbleed)*dv_out/dt =
        //          (1/Rtop)*v_p - (1/Rtop + 1/Rbot + 1/Rin)*v_out
        const double Cbl = std::max(0.0, ckt_.Cbleed);
        const double Geddy = (ckt_.Reddy > 1.0) ? ((parallelTwo ? 2.0 : 1.0) / ckt_.Reddy) : 0.0;

        double E[4][4]{};
        E[0][0] = Lp;
        E[1][1] = Cp + Cbl;
        E[1][3] = -Cbl;
        E[2][2] = ckt_.Ct;
        E[3][1] = -Cbl;
        E[3][3] = ckt_.Ccab + Cbl;

        double A[4][4]{};
        A[0][0] = -Rp;
        A[0][1] = -1.0;

        A[1][0] = 1.0;
        A[1][1] = -(1.0 / RtoneEff + 1.0 / Rtop + Geddy);
        A[1][2] = 1.0 / RtoneEff;
        A[1][3] = 1.0 / Rtop;

        A[2][1] = 1.0 / RtoneEff;
        A[2][2] = -1.0 / RtoneEff;

        A[3][1] = 1.0 / Rtop;
        A[3][3] = -(1.0 / Rtop + 1.0 / Rbot + 1.0 / ckt_.Rin);

        double b[4] = {1.0, 0.0, 0.0, 0.0};

        // Trapezoidal ZDF: (E - (dt/2)A) z^{n+1} = (E + (dt/2)A) z^n + dt * b * v_avg
        double Mplus[4][4]{}, Mminus[4][4]{};
        const double halfDt = 0.5 * dt_;
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                Mplus[i][j]  = E[i][j] - halfDt * A[i][j];
                Mminus[i][j] = E[i][j] + halfDt * A[i][j];
            }
        }
        double invMplus[4][4]{};
        invert4x4(Mplus, invMplus);

        for (int i = 0; i < 4; ++i) {
            gVec_[i] = 0.0;
            for (int k = 0; k < 4; ++k) gVec_[i] += invMplus[i][k] * (dt_ * b[k]);
            for (int j = 0; j < 4; ++j) {
                double s = 0.0;
                for (int k = 0; k < 4; ++k) s += invMplus[i][k] * Mminus[k][j];
                trans_[i][j] = s;
            }
        }
    }

    static void invert4x4(const double A[4][4], double inv[4][4]) {
        double aug[4][8]{};
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                aug[i][j] = A[i][j];
                aug[i][4 + j] = (i == j) ? 1.0 : 0.0;
            }
        }
        for (int col = 0; col < 4; ++col) {
            int piv = col;
            double maxV = std::abs(aug[col][col]);
            for (int r = col + 1; r < 4; ++r) {
                if (std::abs(aug[r][col]) > maxV) { maxV = std::abs(aug[r][col]); piv = r; }
            }
            if (piv != col) {
                for (int j = 0; j < 8; ++j) std::swap(aug[col][j], aug[piv][j]);
            }
            double d = aug[col][col];
            for (int j = 0; j < 8; ++j) aug[col][j] /= d;
            for (int r = 0; r < 4; ++r) {
                if (r == col) continue;
                double f = aug[r][col];
                for (int j = 0; j < 8; ++j) aug[r][j] -= f * aug[col][j];
            }
        }
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                inv[i][j] = aug[i][4 + j];
    }

    InstrumentType type_ = InstrumentType::ElectricStrat;
    double fs_ = 96000.0;
    double dt_ = 1.0 / 96000.0;

    std::array<PickupSpec, 3> pickups_{};
    CircuitSpec ckt_{};
    std::array<Coil, 3> coils_{};
    bool coilPerPickup_ = false; // pickup types were mixed by the build overrides
    PickupSelector selector_ = PickupSelector::Neck;
    double volume01_ = 1.0;
    double tone01_ = 0.85;

    bool onePoint_ = false;
    std::vector<StructuralMode> modes_;
    std::array<std::array<double, kMaxBridgeCh>, kMaxBridgeCh> G_{};
    int nStr_ = kStdStrings, nCh_ = 2 * kStdStrings;

    double trans_[4][4]{};
    double gVec_[4]{};
    double z_[4]{};
    double vEmfPrev_ = 0.0;
};

} // namespace pg
