#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace pg {

constexpr double kPi = 3.1415926535897932384626433832795;
constexpr double kTwoPi = 2.0 * kPi;
constexpr int kNumStrings = 6;
constexpr int kNumFrets = 22;

enum class InstrumentType {
    ClassicalSpruce,
    ClassicalCedar,
    AcousticDreadnought,
    ElectricStrat,
    ElectricLesPaulPAF
};

enum class StringSolverType {
    FdtdSav,
    ModalSav
};

// Lightweight 3-mode flexural neck admittance for electric guitar fret dead spots
// (Fleischer & Zwicker 1998/1999; Pate et al. 2014; Ryniewicz et al. 2024).
// Mode shapes psi_r(x_f) along the cantilevered neck [0, heelFrac * L]:
//   r = 0: 1st cantilever bend  cos((pi/2) * u)        (antinode near low frets)
//   r = 1: 2nd neck bend        sin(pi * u)            (classic mid-neck dead spot, frets 5-10)
//   r = 2: 3rd neck bend        sin(2*pi * u)          (upper-neck dead spot, frets 10-12)
struct NeckMobilitySpec {
    static constexpr int kNumModes = 3;
    bool enabled = false;
    double heelFrac = 0.58; // Neck-body heel joint position x_heel / L (~fret 15)
    struct Mode {
        double freqHz = 290.0;
        double zeta = 0.016;
        double mass = 0.65; // Effective modal mass at antinode (kg)
    };
    std::array<Mode, kNumModes> modes{};

    double modeShape(int r, double xNorm) const {
        if (!enabled || r < 0 || r >= kNumModes || heelFrac <= 1e-4) return 0.0;
        if (xNorm <= 0.0 || xNorm >= heelFrac) return 0.0;
        const double u = xNorm / heelFrac;
        if (r == 0) return std::cos(0.5 * kPi * u);
        if (r == 1) return std::sin(kPi * u);
        return std::sin(2.0 * kPi * u);
    }
};

struct StringParams {
    std::string name;
    int midiNoteOpen = 40;       // E2=40, A2=45, D3=50, G3=55, B3=59, E4=64
    double f0 = 82.4068892282;   // Exact 12-TET open fundamental (Hz)
    double length = 0.6477;      // Scale length L (m)
    double linearDensity = 8.24e-3; // mu = rho * A (kg/m)
    double tension = 77.8;       // T0 (N), calibrated to exact f0 = sqrt(T0/mu)/(2L)
    double youngsModulus = 200.0e9; // E (Pa)
    double coreRadius = 0.203e-3;   // Core wire radius r_c (m) for EI & EA
    double bendingStiffness = 0.0;  // EI (N*m^2)
    double axialStiffness = 0.0;    // EA (N)
    bool isWound = false;
    bool isNylon = false;

    // Woodhouse (2004) / Debut & Antunes (2020) Eq. 49 3-parameter physical loss:
    // zeta_m = 0.5 * (T0*(etaF + etaA/omega_m) + etaB*EI*p_m^2) / (T0 + EI*p_m^2)
    double etaF = 1.8e-4;        // Internal viscoelastic friction
    double etaA = 0.90;          // Air viscous drag (rad/s)
    double etaB = 2.0e-3;        // Bending viscoelastic loss factor

    // FDTD 2-param fallback (auto-fitted from Woodhouse curve in calibrate())
    double sigma0 = 0.25;        // Frequency-independent loss (1/s)
    double sigma1 = 3.5e-5;      // Frequency-dependent loss (m^2/s)

    // Action & geometry
    double actionAt12th = 2.2e-3; // Height above 12th fret crown (m)
    double nutAction = 0.5e-3;    // Height above nut/first fret (m)
    double fretCrownHeight = 1.1e-3; // Height of fret crown above fretboard wood (m)
    double breakAngleRad = 0.45;  // Saddle break angle psi (rad) (~26 deg)
    double saddleHeightM = 0.010; // String height above top plate at saddle (m) — bridge-rocking lever arm (Carruth)
    double maxBendSemitones = 4.0; // CFL sizing headroom

    // Expressive-technique geometry (docs/expressive_techniques_research.md). Hand-set model
    // choices, not measured: they only scale secondary effects (bend displacement, choke-out,
    // tremolo coupling, finger squeak pitch).
    double fretboardRadius = 0.0;  // Cylindrical fretboard radius R_fb (m); 0 = flat (classical)
    double nutToPostLength = 0.08; // String length from nut to tuning post L_nut (m)
    double tailLength = 0.05;      // String length from saddle to anchor L_tail (m)
    double fretSlip = 0.5;         // eta_slip: 1 = frictionless over fret/nut, 0 = pinned at the fret
    double windingPitch = 0.0;     // Helical wrap-wire pitch p_w (m); 0 = plain string (no squeak)

    // Compute derived constants and exact tuning tension T0 = 4 * L^2 * f0^2 * mu
    // (accounting for fundamental inharmonicity shift so actual f1 == f0!)
    void calibrate() {
        double r = coreRadius;
        double areaCore = kPi * r * r;
        double inertia = 0.25 * kPi * r * r * r * r;
        if (bendingStiffness <= 0.0) {
            bendingStiffness = youngsModulus * inertia;
        }
        if (axialStiffness <= 0.0) {
            axialStiffness = youngsModulus * areaCore;
        }
        // Solve exact tension so fundamental mode omega_1 = 2*pi*f0:
        // (2*pi*f0)^2 = (pi/L)^2 * (T0/mu + EI/mu * (pi/L)^2)
        double p1 = kPi / length;
        double tTarget = linearDensity * (kTwoPi * f0 / p1) * (kTwoPi * f0 / p1)
                       - bendingStiffness * p1 * p1;
        tension = std::max(5.0, tTarget);

        // Fit FDTD (sigma0, sigma1) to Woodhouse curve at modes m=1 and m=10
        auto woodhouseDecayRate = [&](int m) {
            double pm = m * kPi / length;
            double om = pm * std::sqrt((tension + bendingStiffness * pm * pm) / linearDensity);
            double zeta = 0.5 * (tension * (etaF + etaA / om) + etaB * bendingStiffness * pm * pm)
                        / (tension + bendingStiffness * pm * pm);
            return zeta * om; // decay rate alpha_m (1/s)
        };
        double a1 = woodhouseDecayRate(1);
        double a10 = woodhouseDecayRate(10);
        double p1sq = p1 * p1;
        double p10sq = (10.0 * p1) * (10.0 * p1);
        sigma1 = std::max(1.0e-7, (a10 - a1) / (p10sq - p1sq));
        sigma0 = std::max(0.05, a1 - sigma1 * p1sq);
    }

    double waveSpeed() const { return std::sqrt(tension / linearDensity); }
    double longitudinalFundHz() const { return std::sqrt(axialStiffness / linearDensity) / (2.0 * length); }
    double maxTension() const {
        return tension * std::pow(2.0, maxBendSemitones / 6.0);
    }
    double inharmonicityB() const {
        return (kPi * kPi * bendingStiffness) / (tension * length * length);
    }
    double fretPosition(int fret) const {
        if (fret <= 0) return 0.0;
        return length * (1.0 - std::pow(2.0, -static_cast<double>(fret) / 12.0));
    }
    // Continuous fret coordinate (fractional frets) -> position along the string
    double fretPositionF(double fret) const {
        if (fret <= 0.0) return 0.0;
        return length * (1.0 - std::pow(2.0, -fret / 12.0));
    }
    // Stopping-finger pad position: just nut-side of the fret crown
    double padPosition(int fret) const {
        if (fret <= 0) return 0.0;
        const double xf = fretPosition(fret);
        const double xfPrev = (fret > 1) ? fretPosition(fret - 1) : 0.0;
        return xf - std::min(6.0e-3, 0.30 * (xf - xfPrev));
    }
    // Total elastic length from tuning post to tail anchor
    double totalElasticLength() const { return nutToPostLength + length + tailLength; }
    // Straight crown line -(h_nut + 2 t (h_12 - h_nut)), t = x / L: the part of barrierHeight
    // that depends on the action (the fret-crown profile below it does not)
    double actionLine(double x) const {
        const double t = std::clamp(x / length, 0.0, 1.0);
        return -(nutAction + 2.0 * t * (actionAt12th - nutAction));
    }
    // Barrier profile b(x) <= 0 along [0, L]: continuous fretboard + raised fret crowns
    double barrierHeight(double x, double fretWidth = 2.0e-3) const {
        // Linear action slope from nut to bridge
        double t = std::clamp(x / length, 0.0, 1.0);
        double crownLine = -(nutAction + 2.0 * t * (actionAt12th - nutAction));
        double woodLine = crownLine - fretCrownHeight;
        // Check proximity to each fret crown (smooth raised-cosine bump)
        double h = woodLine;
        for (int f = 1; f <= kNumFrets; ++f) {
            double xf = fretPosition(f);
            double dx = std::abs(x - xf);
            if (dx < fretWidth) {
                double bump = 0.5 * (1.0 + std::cos(kPi * dx / fretWidth));
                double hf = woodLine + fretCrownHeight * bump;
                if (hf > h) h = hf;
            }
        }
        return h;
    }
};

inline double midiToHz(int midiNote) {
    return 440.0 * std::pow(2.0, (midiNote - 69) / 12.0);
}

// Calibrated Electric Steel .010-.046 (D'Addario EXL110, 25.5" scale)
inline std::array<StringParams, kNumStrings> makeElectricSteelSet() {
    struct Spec {
        const char* name; int midi; double mu; double coreDiaMm; bool wound;
        double wrapMm;   // wrap-wire pitch p_w = (d_outer - d_core) / 2
        double nutPostM; // 6-in-line headstock: nut-to-post length grows toward the treble side
    };
    constexpr Spec specs[6] = {
        {"E2 (.046w)", 40, 8.24e-3, 0.406, true, 0.381, 0.050},
        {"A2 (.036w)", 45, 5.20e-3, 0.356, true, 0.279, 0.072},
        {"D3 (.026w)", 50, 2.75e-3, 0.305, true, 0.178, 0.094},
        {"G3 (.017p)", 55, 1.15e-3, 0.432, false, 0.0, 0.116},
        {"B3 (.013p)", 59, 0.673e-3, 0.330, false, 0.0, 0.138},
        {"E4 (.010p)", 64, 0.398e-3, 0.254, false, 0.0, 0.160},
    };
    std::array<StringParams, kNumStrings> set{};
    for (int i = 0; i < kNumStrings; ++i) {
        auto& s = set[i];
        s.name = specs[i].name;
        s.midiNoteOpen = specs[i].midi;
        s.f0 = midiToHz(specs[i].midi);
        s.length = 0.6477;
        s.linearDensity = specs[i].mu;
        s.youngsModulus = 200.0e9;
        s.coreRadius = 0.5e-3 * specs[i].coreDiaMm;
        s.isWound = specs[i].wound;
        s.isNylon = false;
        s.etaF = specs[i].wound ? 2.4e-4 : 1.5e-4;
        s.etaA = 0.85;
        s.etaB = specs[i].wound ? 3.5e-3 : 1.8e-3;
        s.actionAt12th = 2.0e-3 - 0.08e-3 * i;
        s.nutAction = 0.45e-3;
        s.breakAngleRad = 0.35; // ~20 deg electric saddle
        s.windingPitch = 1.0e-3 * specs[i].wrapMm;
        s.nutToPostLength = specs[i].nutPostM;
        s.tailLength = 0.06;           // saddle to tremolo block / ferrule
        s.fretboardRadius = 0.2413;    // 9.5" modern Fender radius (GuitarEngine sets 12" for the Les Paul)
        s.calibrate();
    }
    return set;
}

// Calibrated Acoustic Steel .012-.053 Phosphor Bronze (25.4" scale)
inline std::array<StringParams, kNumStrings> makeAcousticSteelSet() {
    struct Spec {
        const char* name; int midi; double mu; double coreDiaMm; bool wound;
    };
    constexpr Spec specs[6] = {
        {"E2 (.053w)", 40, 11.40e-3, 0.432, true},
        {"A2 (.042w)", 45, 7.22e-3, 0.381, true},
        {"D3 (.032w)", 50, 4.25e-3, 0.356, true},
        {"G3 (.024w)", 55, 2.38e-3, 0.305, true},
        {"B3 (.016p)", 59, 1.02e-3, 0.406, false},
        {"E4 (.012p)", 64, 0.573e-3, 0.305, false},
    };
    // Outer gauges (inch) for the wrap pitch p_w = (d_outer - d_core) / 2
    constexpr double outerInch[6] = {0.053, 0.042, 0.032, 0.024, 0.016, 0.012};
    std::array<StringParams, kNumStrings> set{};
    for (int i = 0; i < kNumStrings; ++i) {
        auto& s = set[i];
        s.name = specs[i].name;
        s.midiNoteOpen = specs[i].midi;
        s.f0 = midiToHz(specs[i].midi);
        s.length = 0.645;
        s.linearDensity = specs[i].mu;
        s.youngsModulus = 200.0e9;
        s.coreRadius = 0.5e-3 * specs[i].coreDiaMm;
        s.isWound = specs[i].wound;
        s.isNylon = false;
        s.etaF = specs[i].wound ? 2.8e-4 : 1.7e-4;
        s.etaA = 0.95;
        s.etaB = specs[i].wound ? 4.0e-3 : 2.0e-3;
        s.actionAt12th = 2.6e-3 - 0.12e-3 * i;
        s.nutAction = 0.55e-3;
        s.breakAngleRad = 0.56; // ~32 deg acoustic saddle
        s.saddleHeightM = 0.011; // ~11 mm dreadnought saddle height above soundboard
        // Wound bronze wrap adds ~20-30% axial stiffness over bare core (Carruth measured f_L1 = 1425..2290 Hz)
        constexpr double woundEa[4] = {38520.0, 28490.0, 23560.0, 20770.0};
        if (specs[i].wound && i < 4) s.axialStiffness = woundEa[i];
        s.windingPitch = specs[i].wound ? 0.5 * (outerInch[i] * 25.4e-3 - 1.0e-3 * specs[i].coreDiaMm) : 0.0;
        s.nutToPostLength = 0.08;
        s.tailLength = 0.03;           // saddle to bridge pin
        s.fretboardRadius = 0.4064;    // 16" steel-string acoustic radius
        s.calibrate();
    }
    return set;
}

// Calibrated Classical Nylon Normal-High Tension (650 mm scale)
inline std::array<StringParams, kNumStrings> makeClassicalNylonSet() {
    struct Spec {
        const char* name; int midi; double mu; double diaMm; double ea; double ei; bool wound;
    };
    // EA calibrated to Carruth's rosined-rag longitudinal pitch measurements (D'Addario Pro-Arte:
    // 596, 780, 1020, 1700, 1858, 2414 Hz — capturing nylon's stress-stiffened modulus "dogleg").
    constexpr Spec specs[6] = {
        {"E2 (Nylon Wound)", 40, 6.26e-3, 1.12, 3758.0, 8.5e-5, true},
        {"A2 (Nylon Wound)", 45, 3.55e-3, 0.91, 3650.0, 5.5e-5, true},
        {"D3 (Nylon Wound)", 50, 2.08e-3, 0.76, 3657.0, 4.0e-5, true},
        {"G3 (Nylon Plain)", 55, 0.93e-3, 1.02, 4542.0, 2.39e-4, false},
        {"B3 (Nylon Plain)", 59, 0.59e-3, 0.81, 3442.0, 9.51e-5, false},
        {"E4 (Nylon Plain)", 64, 0.45e-3, 0.71, 4432.0, 5.61e-5, false},
    };
    std::array<StringParams, kNumStrings> set{};
    for (int i = 0; i < kNumStrings; ++i) {
        auto& s = set[i];
        s.name = specs[i].name;
        s.midiNoteOpen = specs[i].midi;
        s.f0 = midiToHz(specs[i].midi);
        s.length = 0.650;
        s.linearDensity = specs[i].mu;
        s.youngsModulus = specs[i].wound ? 6.0e9 : 4.5e9;
        s.coreRadius = 0.5e-3 * specs[i].diaMm;
        s.axialStiffness = specs[i].ea;
        s.bendingStiffness = specs[i].ei;
        s.isWound = specs[i].wound;
        s.isNylon = true;
        // Higher viscoelastic loss than steel (especially in bending)
        s.etaF = specs[i].wound ? 1.1e-3 : 1.5e-3;
        s.etaA = 1.35;
        s.etaB = specs[i].wound ? 1.4e-2 : 2.2e-2;
        s.actionAt12th = 3.5e-3 - 0.15e-3 * i;
        s.nutAction = 0.65e-3;
        s.breakAngleRad = 0.52; // ~30 deg classical tie-block saddle
        // Silver-plated copper wrap over a multifilament core (wrap-wire diameter, model choice)
        constexpr double wrapMm[6] = {0.18, 0.16, 0.14, 0.0, 0.0, 0.0};
        s.windingPitch = 1.0e-3 * wrapMm[i];
        s.nutToPostLength = 0.12;      // slotted headstock roller
        s.tailLength = 0.03;           // tie block
        s.fretboardRadius = 0.0;       // flat classical fingerboard
        s.calibrate();
    }
    return set;
}

} // namespace pg
