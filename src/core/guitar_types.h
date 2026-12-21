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
constexpr int kMaxStrings = 12; // physical strings (a 12-string is 6 courses x 2)
constexpr int kStdStrings = 6;  // the standard guitar layout of the calibrated string sets
constexpr int kNumFrets = 22;

// New instruments are appended (plugin state and automation store the index).
enum class InstrumentType {
    ClassicalSpruce,
    ClassicalCedar,
    AcousticDreadnought,
    ElectricStrat,
    ElectricLesPaulPAF,
    ElectricBass4,      // 34" Jazz-style 4-string bass (E1 A1 D2 G2, .045-.105)
    ElectricBass5,      // 34" 5-string bass (B0 E1 A1 D2 G2, .045-.130)
    Electric7String,    // 25.5" 7-string, humbuckers (B1 E2 A2 D3 G3 B3 E4)
    Electric8String,    // 27" 8-string, humbuckers (F#1 B1 E2 A2 D3 G3 B3 E4)
    Acoustic12String,   // dreadnought body, 6 courses: octave pairs on E A D G, unison B E
    Count
};
constexpr int kNumInstruments = static_cast<int>(InstrumentType::Count);

inline const char* instrumentName(InstrumentType t) {
    static const char* const kNames[kNumInstruments] = {
        "Classical Spruce", "Classical Cedar", "Acoustic Dreadnought", "Clean Strat", "Clean Les Paul PAF",
        "Electric Bass 4", "Electric Bass 5", "Electric 7-String", "Electric 8-String", "Acoustic 12-String"};
    const int i = static_cast<int>(t);
    return (i >= 0 && i < kNumInstruments) ? kNames[i] : "?";
}
inline bool isElectricInstrument(InstrumentType t) {
    return t == InstrumentType::ElectricStrat || t == InstrumentType::ElectricLesPaulPAF ||
           t == InstrumentType::ElectricBass4 || t == InstrumentType::ElectricBass5 ||
           t == InstrumentType::Electric7String || t == InstrumentType::Electric8String;
}
inline bool isBassInstrument(InstrumentType t) {
    return t == InstrumentType::ElectricBass4 || t == InstrumentType::ElectricBass5;
}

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
    bool fretless = false;       // no fret crowns: the board itself is the barrier (roadmap 2.2)

    // Woodhouse (2004) / Debut & Antunes (2020) Eq. 49 loss law with a physical air term:
    // zeta_m = 0.5 * (T0*(etaF + etaAir(omega_m)) + etaB*EI*p_m^2) / (T0 + EI*p_m^2)
    // etaAir is the viscous drag on a vibrating cylinder (airLossFactor below), so it follows
    // from the string's diameter and mass instead of being a hand-set 1/omega constant.
    // etaF / etaB are fitted to Wright (1996) Tables 6.1 and 6.2 (Q of strings on a rigid bar):
    //   nylon B: 580..1920, wound classical A: 2390..5380, steel B: 2420 (mode 1), 5170 (mode 5).
    double etaF = 0.7e-4;        // Internal / inter-winding friction (frequency independent)
    double etaB = 2.0e-3;        // Bending viscoelastic loss factor (of EI)
    double outerDiameter = 0.0;  // Outside diameter incl. winding (m); 0 = solid string (2 r_core)
    double magneticArea = 0.0;   // Steel cross-section seen by a magnetic pickup (m^2); 0 = core only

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
    // Intonation setback of the saddle behind the nominal scale (m): frets are laid out on
    // the scale (length - saddleSetback), the string vibrates over the full length. 0 for the
    // guitar presets; the bass presets use it as real basses do (thick, stiff wound strings
    // fret sharp).
    double saddleSetback = 0.0;
    double fretSlip = 0.5;         // eta_slip: 1 = frictionless over fret/nut, 0 = pinned at the fret
    double windingPitch = 0.0;     // Helical wrap-wire pitch p_w (m); 0 = plain string (no squeak)

    // Loss factor (1/Q) of air drag on the string at angular frequency w: Stokes' result as given
    // by Fletcher & Rossing, eta = (rho_a/rho) (2 sqrt2 M + 1) / M^2 with M = (d/4) sqrt(w/nu),
    // times the empirical (d[mm] + 0.2) correction for real strings (euphonics.org 5.4.5).
    double airLossFactor(double w) const {
        constexpr double rhoAir = 1.2, nuAir = 1.5e-5;
        const double d = (outerDiameter > 0.0) ? outerDiameter : 2.0 * coreRadius;
        const double rho = linearDensity / (0.25 * kPi * d * d); // effective density incl. voids
        const double M = 0.25 * d * std::sqrt(std::max(1.0, w) / nuAir);
        return (rhoAir / rho) * (2.8284271247461903 * M + 1.0) / (M * M) * (1.0e3 * d + 0.2);
    }
    // Damping ratio of the transverse mode with wavenumber p at tension T (shared by both solvers)
    double modeZeta(double T, double p, double omega) const {
        const double b = bendingStiffness * p * p;
        return 0.5 * (T * (etaF + airLossFactor(omega)) + etaB * b) / (T + b);
    }
    // Pickup signal per unit velocity relative to a plain .017 G string: a thin steel cylinder
    // magnetised across its axis carries a dipole moment proportional to its cross-section.
    double magneticWeight() const {
        const double a = (magneticArea > 0.0) ? magneticArea : kPi * coreRadius * coreRadius;
        return a / 1.4644e-7;
    }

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
            return modeZeta(tension, pm, om) * om; // decay rate alpha_m (1/s)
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
        return (length - saddleSetback) * (1.0 - std::pow(2.0, -static_cast<double>(fret) / 12.0));
    }
    // Continuous fret coordinate (fractional frets) -> position along the string
    double fretPositionF(double fret) const {
        if (fret <= 0.0) return 0.0;
        return (length - saddleSetback) * (1.0 - std::pow(2.0, -fret / 12.0));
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
        // Fretless: the action is measured to the (smooth) board itself
        if (fretless) return crownLine;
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

// Ferromagnetic cross-section of a wound electric string: the steel core plus the nickel-steel
// wrap. The wrap's turns are separate rings with a much weaker transverse moment, so only
// kWrapMagnetic of its (90% filled) area counts. Hand-set: it puts the open-string DI balance
// at about 0 / -2.5 / -4.5 / -1 / -3.5 / -6 dB (E A D G B E) for equal pick force, close to what
// flat-pole single coils do. Phosphor-bronze wraps are not magnetic at all.
inline double woundMagneticArea(double outerDia, double coreDia) {
    constexpr double kWrapMagnetic = 0.35, kFill = 0.90;
    return 0.25 * kPi * (coreDia * coreDia + kWrapMagnetic * kFill * (outerDia * outerDia - coreDia * coreDia));
}

inline double midiToHz(int midiNote) {
    return 440.0 * std::pow(2.0, (midiNote - 69) / 12.0);
}

// Calibrated Electric Steel .010-.046 (D'Addario EXL110, 25.5" scale)
inline std::array<StringParams, kStdStrings> makeElectricSteelSet() {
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
    std::array<StringParams, kStdStrings> set{};
    for (int i = 0; i < kStdStrings; ++i) {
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
        s.etaF = specs[i].wound ? 1.5e-4 : 0.7e-4;
        s.etaB = specs[i].wound ? 3.5e-3 : 1.8e-3;
        s.outerDiameter = 1.0e-3 * (specs[i].coreDiaMm + 2.0 * specs[i].wrapMm);
        s.magneticArea = woundMagneticArea(s.outerDiameter, 1.0e-3 * specs[i].coreDiaMm);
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
inline std::array<StringParams, kStdStrings> makeAcousticSteelSet() {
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
    std::array<StringParams, kStdStrings> set{};
    for (int i = 0; i < kStdStrings; ++i) {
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
        s.etaF = specs[i].wound ? 1.7e-4 : 0.7e-4;
        s.etaB = specs[i].wound ? 4.0e-3 : 2.0e-3;
        s.outerDiameter = outerInch[i] * 25.4e-3;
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
inline std::array<StringParams, kStdStrings> makeClassicalNylonSet() {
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
    std::array<StringParams, kStdStrings> set{};
    for (int i = 0; i < kStdStrings; ++i) {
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
        // Least-squares fit to the 12 measured modes per string of Wright (1996) Table 6.2, with
        // the air term above: rms factor 1.23 (nylon B) and 1.19 (wound A). The light, thick
        // treble strings lose most of their energy to the air, not inside the nylon.
        s.etaF = 2.0e-5;
        s.etaB = specs[i].wound ? 3.2e-2 : 1.5e-2;
        s.outerDiameter = 1.0e-3 * specs[i].diaMm;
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

// ------------------------------------------------------------------------------------------
// Variable string layouts (roadmap 2.2). Gauges are standard catalogue sets; linear densities
// are computed from the gauges: plain steel rho = 7850 kg/m^3; round-wound mu ~ k d^2 kg/m with d
// in inches, k = 4.1 (phosphor bronze: the calibrated acoustic set above to 2%), 4.0 (electric
// nickel: the EXL110 set to 3%), 3.1 (long-scale bass, from EXL170 catalogue tensions, +-10%).
// Hand-set from catalogue data, not measured.

// Plain steel string of gauge g (inches)
inline double plainSteelMu(double gaugeInch) {
    const double r = 0.5 * gaugeInch * 25.4e-3;
    return 7850.0 * kPi * r * r;
}
// Round-wound steel/nickel string of outer gauge g (inches); k as above
inline double woundSteelMu(double gaugeInch, double k = 4.1) { return k * gaugeInch * gaugeInch; }

struct StringSpec {
    const char* name;
    int midi;
    double gaugeInch;
    bool wound;
    double coreInch;   // core wire diameter (wound) / gauge (plain)
};

// Fill one steel string from a catalogue spec (electric/acoustic steel loss model)
inline StringParams makeSteelString(const StringSpec& sp, double scaleM, double action12, double nutAction,
                                    bool acoustic, double centsDetune = 0.0, double woundK = 0.0) {
    StringParams s;
    s.name = sp.name;
    s.midiNoteOpen = sp.midi;
    s.f0 = midiToHz(sp.midi) * std::pow(2.0, centsDetune / 1200.0);
    s.length = scaleM;
    if (woundK <= 0.0) woundK = acoustic ? 4.1 : 4.0;
    s.linearDensity = sp.wound ? woundSteelMu(sp.gaugeInch, woundK) : plainSteelMu(sp.gaugeInch);
    s.youngsModulus = 200.0e9;
    s.coreRadius = 0.5 * 25.4e-3 * (sp.wound ? sp.coreInch : sp.gaugeInch);
    s.isWound = sp.wound;
    s.isNylon = false;
    s.etaF = sp.wound ? (acoustic ? 1.7e-4 : 1.5e-4) : 0.7e-4;
    s.outerDiameter = sp.gaugeInch * 25.4e-3;
    if (!acoustic) s.magneticArea = sp.wound ? woundMagneticArea(s.outerDiameter, sp.coreInch * 25.4e-3) : 0.0;
    s.etaB = sp.wound ? (acoustic ? 4.0e-3 : 3.5e-3) : (acoustic ? 2.0e-3 : 1.8e-3);
    s.actionAt12th = action12;
    s.nutAction = nutAction;
    s.breakAngleRad = acoustic ? 0.56 : 0.35;
    s.saddleHeightM = acoustic ? 0.011 : 0.010;
    s.windingPitch = sp.wound ? 0.5 * 25.4e-3 * (sp.gaugeInch - sp.coreInch) : 0.0;
    s.nutToPostLength = 0.08;
    s.tailLength = acoustic ? 0.03 : 0.06;
    s.fretboardRadius = acoustic ? 0.4064 : 0.3048;
    s.maxBendSemitones = sp.gaugeInch > 0.06 ? 2.0 : 4.0; // bass strings: smaller bend range
    s.calibrate();
    return s;
}

// Physical string layout of an instrument: strings (low string first), and the courses the
// player sees (a 12-string pairs strings; everything else has one string per course).
struct StringLayout {
    std::array<StringParams, kMaxStrings> strings{};
    int numStrings = kStdStrings;
    int numCourses = kStdStrings;
    std::array<std::array<int, 2>, kMaxStrings> course{}; // physical strings of course c
    std::array<int, kMaxStrings> courseSize{};
    // Bridge position of each physical string in "6-string index units" (0 = low E saddle,
    // 5 = high E saddle): where the body's measured 6-point saddle shapes are sampled.
    std::array<double, kMaxStrings> bridgePos{};

    void singleCourses() {
        numCourses = numStrings;
        for (int c = 0; c < numStrings; ++c) { course[c] = {c, -1}; courseSize[c] = 1; }
        for (int s = 0; s < numStrings; ++s)
            bridgePos[s] = (numStrings > 1) ? (kStdStrings - 1) * static_cast<double>(s) / (numStrings - 1) : 0.0;
    }
};

// 34" long-scale electric bass (Jazz-style), 4 or 5 strings. Long-scale nickel round-wound
// .045-.105 (+ .130 B). Core diameters give open-string inharmonicity B ~ 2.5e-4 on the E
// (thicker cores fret far sharper than real basses do). Saddles are set back for intonation
// as on a real bass (12 mm B .. 4.5 mm G; with them frets 3-17 of the E land within ~10 cents).
// Bends limited to 2 semitones. Hand-set, not measured.
inline StringLayout makeBassLayout(int numStrings) {
    static constexpr StringSpec k5[5] = {
        {"B0 (.130w)", 23, 0.130, true, 0.036},
        {"E1 (.105w)", 28, 0.105, true, 0.030},
        {"A1 (.085w)", 33, 0.085, true, 0.026},
        {"D2 (.065w)", 38, 0.065, true, 0.022},
        {"G2 (.045w)", 43, 0.045, true, 0.018},
    };
    static constexpr double kSetback[5] = {12.0e-3, 10.0e-3, 8.0e-3, 6.0e-3, 4.5e-3};
    static constexpr double kAction12[5] = {2.3e-3, 2.2e-3, 2.1e-3, 2.0e-3, 1.9e-3};
    StringLayout lay;
    lay.numStrings = (numStrings >= 5) ? 5 : 4;
    const int first = (lay.numStrings == 5) ? 0 : 1;
    for (int i = 0; i < lay.numStrings; ++i) {
        const auto& sp = k5[first + i];
        StringParams s = makeSteelString(sp, 0.8636 + kSetback[first + i], kAction12[first + i], 0.60e-3, false, 0.0, 3.1);
        s.saddleSetback = kSetback[first + i];
        s.etaF = 3.0e-4;       // multi-layer wrap: more inter-winding friction (dominant on bass, cf.
                               // Pate et al. 2014 Sec. III.D)
        s.etaB = 5.0e-3;
        s.fretboardRadius = 0.3048;
        s.tailLength = 0.05;
        s.nutToPostLength = 0.06 + 0.035 * i; // 4-in-line headstock
        s.calibrate();
        lay.strings[i] = s;
    }
    lay.singleCourses();
    return lay;
}

// Extended-range electric (humbuckers): 7-string 25.5" (B1 ..) or 8-string 27" (F#1 B1 ..)
inline StringLayout makeExtendedLayout(int numStrings) {
    static constexpr StringSpec k8[8] = {
        {"F#1 (.074w)", 30, 0.074, true, 0.026},
        {"B1 (.059w)", 35, 0.059, true, 0.022},
        {"E2 (.046w)", 40, 0.046, true, 0.016},
        {"A2 (.036w)", 45, 0.036, true, 0.014},
        {"D3 (.026w)", 50, 0.026, true, 0.012},
        {"G3 (.017p)", 55, 0.017, false, 0.017},
        {"B3 (.013p)", 59, 0.013, false, 0.013},
        {"E4 (.010p)", 64, 0.010, false, 0.010},
    };
    StringLayout lay;
    lay.numStrings = (numStrings >= 8) ? 8 : 7;
    const int first = 8 - lay.numStrings;
    const double scale = (lay.numStrings == 8) ? 0.6858 : 0.6477;
    for (int i = 0; i < lay.numStrings; ++i) {
        StringParams s = makeSteelString(k8[first + i], scale, 2.0e-3 - 0.06e-3 * i, 0.45e-3, false);
        s.nutToPostLength = 0.05 + 0.022 * i;
        s.fretboardRadius = 0.4064; // flatter 16" radius on wide extended-range necks
        s.calibrate();
        lay.strings[i] = s;
    }
    lay.singleCourses();
    return lay;
}

// 12-string acoustic (light 12-string set .010-.047): octave string first (bass side) on the
// E A D G courses, unison pairs on B and E. The second string of each pair sits +1.5 cents
// (a typical setup offset: the slight mistuning is part of the 12-string chorus).
inline StringLayout makeTwelveStringLayout() {
    static constexpr StringSpec k[12] = {
        {"E3 (.027w oct)", 52, 0.027, true, 0.012}, {"E2 (.047w)", 40, 0.047, true, 0.016},
        {"A3 (.018p oct)", 57, 0.018, false, 0.018}, {"A2 (.039w)", 45, 0.039, true, 0.014},
        {"D4 (.012p oct)", 62, 0.012, false, 0.012}, {"D3 (.030w)", 50, 0.030, true, 0.013},
        {"G4 (.008p oct)", 67, 0.008, false, 0.008}, {"G3 (.023w)", 55, 0.023, true, 0.012},
        {"B3 (.014p)", 59, 0.014, false, 0.014},      {"B3 (.014p)", 59, 0.014, false, 0.014},
        {"E4 (.010p)", 64, 0.010, false, 0.010},      {"E4 (.010p)", 64, 0.010, false, 0.010},
    };
    StringLayout lay;
    lay.numStrings = 12;
    lay.numCourses = 6;
    for (int c = 0; c < 6; ++c) {
        for (int j = 0; j < 2; ++j) {
            const int idx = 2 * c + j;
            lay.strings[idx] = makeSteelString(k[idx], 0.645, 2.6e-3 - 0.12e-3 * c, 0.55e-3, true, j == 1 ? 1.5 : 0.0);
            lay.bridgePos[idx] = std::clamp(c + (j == 0 ? -0.18 : 0.18), 0.0, 5.0);
        }
        // The fundamental string carries the course's name and pitch: octave courses list the
        // octave string first physically, so the course's primary is the lower one.
        const bool octave = lay.strings[2 * c].midiNoteOpen != lay.strings[2 * c + 1].midiNoteOpen;
        lay.course[c] = octave ? std::array<int, 2>{2 * c + 1, 2 * c} : std::array<int, 2>{2 * c, 2 * c + 1};
        lay.courseSize[c] = 2;
    }
    return lay;
}

// Player-facing courses of an instrument preset (without building its strings)
inline int instrumentNumCoursesHint(InstrumentType t) {
    switch (t) {
    case InstrumentType::ElectricBass4: return 4;
    case InstrumentType::ElectricBass5: return 5;
    case InstrumentType::Electric7String: return 7;
    case InstrumentType::Electric8String: return 8;
    default: return 6;
    }
}

// The physical strings and player-facing courses of each instrument preset (roadmap 2.2)
inline StringLayout makeStringLayout(InstrumentType instrument) {
    StringLayout lay;
    auto six = [&](const std::array<StringParams, kStdStrings>& set) {
        lay.numStrings = kStdStrings;
        for (int s = 0; s < kStdStrings; ++s) lay.strings[s] = set[s];
        lay.singleCourses();
    };
    switch (instrument) {
    case InstrumentType::ClassicalSpruce:
    case InstrumentType::ClassicalCedar: six(makeClassicalNylonSet()); break;
    case InstrumentType::AcousticDreadnought: six(makeAcousticSteelSet()); break;
    case InstrumentType::ElectricBass4: lay = makeBassLayout(4); break;
    case InstrumentType::ElectricBass5: lay = makeBassLayout(5); break;
    case InstrumentType::Electric7String: lay = makeExtendedLayout(7); break;
    case InstrumentType::Electric8String: lay = makeExtendedLayout(8); break;
    case InstrumentType::Acoustic12String: lay = makeTwelveStringLayout(); break;
    default: six(makeElectricSteelSet()); break;
    }
    // Les Paul: 12" fretboard radius, 3+3 headstock
    if (instrument == InstrumentType::ElectricLesPaulPAF)
        for (int s = 0; s < lay.numStrings; ++s) { lay.strings[s].fretboardRadius = 0.3048; lay.strings[s].nutToPostLength = 0.08; }
    return lay;
}

// Deep instrument build ("Guitar Builder", roadmap 2.4). Applied by GuitarEngine::init on top of
// the instrument preset; 0 keeps the preset value. Tensions are recalibrated so every string
// still lands on its note.
struct BuildOverrides {
    double scaleLength = 0.0;                  // m, nut to (compensated) saddle; setbacks are kept
    std::array<double, kMaxStrings> gauge{};   // per course: core radius x g (density x g^2, EI x g^4)
    double actionAt12th = 0.0;                 // m, average 12th-fret action (per-string profile kept)
    double nutAction = 0.0;                    // m
    double fretCrownHeight = 0.0;              // m
    // electric
    double pickupPos[3] = {0.0, 0.0, 0.0};     // x / L of the bridge, middle and neck pickups
    double pickupHeight[3] = {0.0, 0.0, 0.0};  // resting string-to-pole distance z0 (m)
    double coilL = 0.0, coilR = 0.0, coilC = 0.0; // H, Ohm, F
    double volPot = 0.0, tonePot = 0.0, toneCap = 0.0; // Ohm, Ohm, F

    bool any() const {
        bool a = scaleLength > 0.0 || actionAt12th > 0.0 || nutAction > 0.0 || fretCrownHeight > 0.0 ||
                 coilL > 0.0 || coilR > 0.0 || coilC > 0.0 || volPot > 0.0 || tonePot > 0.0 || toneCap > 0.0;
        for (double g : gauge) a = a || (g > 0.0 && g != 1.0);
        for (int i = 0; i < 3; ++i) a = a || pickupPos[i] > 0.0 || pickupHeight[i] > 0.0;
        return a;
    }
};

} // namespace pg
