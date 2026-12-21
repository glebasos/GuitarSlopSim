#pragma once

// Parametric guitar ("Guitar Setup"): everything about the instrument that can be changed on top
// of an instrument preset - string gauges and materials, tuning (including deliberately wrong
// tuning), scale, action, body woods and dimensions, neck, pickups and circuit.
//
// BuildOverrides is plain data (safe to copy on the audio thread). A default-constructed one
// leaves the preset bit-identical. buildStringLayout() is the single place that turns preset +
// overrides + tuning into physical strings; the engine, the setup view and the tools all use it.

#include "guitar_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace pg {

// ------------------------------------------------------------------------------- string materials
enum class StringMaterial : int {
    Preset = 0,        // the instrument's own string, scaled to the chosen gauge
    PlainSteel,
    NickelPlatedWound, // nickel-plated steel round-wound (the usual electric set)
    PureNickelWound,
    StainlessWound,
    StainlessFlat,     // flat-wound: smooth (no finger squeak), dark, heavier for its gauge
    PhosphorBronze,
    Bronze8020,
    Nylon,
    Fluorocarbon,      // "carbon" trebles: denser and thinner than nylon
    Gut,
    SilverNylonWound,  // silver-plated copper over a nylon multifilament core
    Custom,            // BuildOverrides::customMat
    Count
};
constexpr int kNumStringMaterials = static_cast<int>(StringMaterial::Count);

struct StringMaterialInfo {
    const char* key;      // preset file
    const char* label;    // UI
    bool wound;
    bool polymer;         // nylon-like: axial vibrato, no steel-string bandwidth
    double coreRho;       // kg/m^3 (plain: the whole string)
    double coreE;         // Pa, bending
    double eaFactor;      // axial stiffness relative to coreE * core area
    double wrapRho;       // kg/m^3
    double wrapFill;      // metal fraction of the wrap annulus (round wire side by side: pi/4)
    double etaF, etaB;    // loss factors, see StringParams
    double coreMagnetic;  // 1 = steel
    double wrapMagnetic;  // transverse moment of the wrap relative to solid steel
    double strength;      // breaking stress of the core (Pa)
};

// Densities and moduli are handbook values; the round-wound model reproduces D'Addario's
// catalogue tensions of the EXL110 wound strings to ~1.5 % (test F7b). Loss factors follow the
// calibrated sets in guitar_types.h; those of materials the sets do not contain (pure nickel,
// stainless, flat-wound, fluorocarbon, gut) and all strengths are hand-set typical values.
inline const StringMaterialInfo& stringMaterialInfo(StringMaterial m) {
    constexpr double kRound = 0.785398163397448;
    static constexpr StringMaterialInfo kInfo[kNumStringMaterials] = {
        {"preset", "As instrument", false, false, 7850, 200e9, 1.0, 0, 0, 0.7e-4, 2.0e-3, 1, 0, 2.5e9},
        {"plain-steel", "Plain steel", false, false, 7850, 200e9, 1.0, 0, 0, 0.7e-4, 1.8e-3, 1, 0, 2.5e9},
        {"nickel-plated", "Nickel-plated wound", true, false, 7850, 200e9, 1.0, 7850, kRound, 1.5e-4, 3.5e-3, 1, 0.35, 2.5e9},
        {"pure-nickel", "Pure nickel wound", true, false, 7850, 200e9, 1.0, 8900, kRound, 1.7e-4, 4.0e-3, 1, 0.18, 2.5e9},
        {"stainless", "Stainless wound", true, false, 7850, 200e9, 1.0, 7750, kRound, 1.3e-4, 3.0e-3, 1, 0.38, 2.5e9},
        {"flatwound", "Stainless flat-wound", true, false, 7850, 200e9, 1.1, 7750, 0.93, 4.0e-4, 9.0e-3, 1, 0.38, 2.5e9},
        {"phosphor-bronze", "Phosphor bronze", true, false, 7850, 200e9, 1.3, 8800, kRound, 1.7e-4, 4.0e-3, 1, 0, 2.5e9},
        {"80-20-bronze", "80/20 bronze", true, false, 7850, 200e9, 1.3, 8650, kRound, 1.5e-4, 3.6e-3, 1, 0, 2.5e9},
        {"nylon", "Nylon", false, true, 1140, 4.5e9, 1.25, 0, 0, 2.0e-5, 1.5e-2, 0, 0, 420e6},
        {"fluorocarbon", "Fluorocarbon", false, true, 1780, 4.0e9, 1.5, 0, 0, 2.0e-5, 1.3e-2, 0, 0, 600e6},
        {"gut", "Gut", false, true, 1300, 5.5e9, 1.0, 0, 0, 6.0e-5, 3.0e-2, 0, 0, 320e6},
        {"silver-nylon", "Silver-wound nylon", true, true, 1140, 4.5e9, 1.25, 8900, kRound, 2.0e-5, 3.2e-2, 0, 0, 1.0e9},
        {"custom", "Custom", false, false, 7850, 200e9, 1.0, 0, 0, 0.7e-4, 1.8e-3, 1, 0, 2.5e9},
    };
    return kInfo[std::clamp(static_cast<int>(m), 0, kNumStringMaterials - 1)];
}

// User-defined solid string material (StringMaterial::Custom)
struct CustomStringMaterial {
    double density = 7850.0;     // kg/m^3
    double youngsGPa = 200.0;    // GPa
    double loss = 1.8e-3;        // bending loss factor etaB
    double magnetic = 1.0;       // 0 = silent on a magnetic pickup, 1 = steel
    bool operator==(const CustomStringMaterial&) const = default;
};

// ------------------------------------------------------------------------------- woods
enum class Wood : int {
    Preset = 0, Spruce, Engelmann, Cedar, Mahogany, Maple, Koa, Rosewood, Walnut, Ash, Alder, Basswood, Carbon, Count
};
constexpr int kNumWoods = static_cast<int>(Wood::Count);

struct WoodInfo {
    const char* key;
    const char* label;
    // acoustic plates, relative to a (Sitka) spruce top
    double rho, stiff, damp, hfEta;
    // solid bodies: density (kg/m^3) and structural damping scale (Ryniewicz et al. 2024: ash
    // 0.72, mahogany / walnut 1.35; the others hand-set in between)
    double bodyRho, bodyDamp;
};
// Cedar reproduces the Classical Cedar preset exactly (rho 0.84, f x0.94, loss x0.82: Bremaud
// 2012). The other plate woods are hand-set from typical density / stiffness / loss ratios.
inline const WoodInfo& woodInfo(Wood w) {
    static constexpr WoodInfo kInfo[kNumWoods] = {
        {"preset", "As instrument", 1.0, 1.0, 1.0, 1.0, 640, 0.72},
        {"spruce", "Sitka spruce", 1.0, 1.0, 1.0, 1.0, 430, 0.80},
        {"engelmann", "Engelmann spruce", 0.89, 0.86, 0.97, 0.97, 380, 0.85},
        {"cedar", "Western red cedar", 0.84, 0.84 * 0.94 * 0.94, 0.82, 0.85, 370, 0.80},
        {"mahogany", "Mahogany", 1.28, 0.92, 1.25, 0.90, 560, 1.35},
        {"maple", "Maple", 1.55, 1.05, 1.45, 0.95, 700, 0.85},
        {"koa", "Koa", 1.42, 1.00, 1.30, 0.93, 620, 1.10},
        {"rosewood", "Rosewood", 1.90, 1.15, 0.80, 1.05, 850, 0.60},
        {"walnut", "Walnut", 1.42, 1.00, 1.35, 0.93, 620, 1.35},
        {"ash", "Ash", 1.45, 1.05, 1.20, 0.95, 640, 0.72},
        {"alder", "Alder", 1.00, 0.85, 1.25, 0.90, 450, 0.80},
        {"basswood", "Basswood", 0.95, 0.80, 1.40, 0.85, 420, 1.15},
        {"carbon", "Carbon sandwich", 1.0, 1.6, 0.50, 1.10, 900, 0.45},
    };
    return kInfo[std::clamp(static_cast<int>(w), 0, kNumWoods - 1)];
}

enum class PickupType : int { Preset = 0, SingleCoil, Humbucker, P90, Count };
constexpr int kNumPickupTypes = static_cast<int>(PickupType::Count);
struct PickupTypeInfo { const char* key; const char* label; };
inline const PickupTypeInfo& pickupTypeInfo(PickupType t) {
    static constexpr PickupTypeInfo kInfo[kNumPickupTypes] = {
        {"preset", "As instrument"}, {"single-coil", "Single coil"}, {"humbucker", "Humbucker"}, {"p90", "P90"}};
    return kInfo[std::clamp(static_cast<int>(t), 0, kNumPickupTypes - 1)];
}

// ------------------------------------------------------------------------------- the overrides
// Applied by GuitarEngine::init on top of the instrument preset. 0 keeps the preset value unless
// a comment says otherwise. Tensions are recalculated so every string still lands on its note.
struct BuildOverrides {
    // ---- strings, per course (low string first)
    std::array<double, kMaxStrings> gauge{};         // relative: diameter x g
    std::array<double, kMaxStrings> gaugeInch{};     // absolute outside diameter (inches); wins over gauge
    std::array<int, kMaxStrings> material{};         // StringMaterial
    std::array<double, kMaxStrings> coreRatio{};     // wound: core / outside diameter (0 = typical)
    std::array<double, kMaxStrings> cents{};         // detune from the open note (+ = sharp)
    std::array<double, kMaxStrings> saddleShift{};   // m, saddle moved back (+) or forward (-): intonation
    CustomStringMaterial customMat{};
    double stringAge = 0.0;                          // 0 = fresh .. 1 = long dead
    double pairDetuneCents = -1.0;                   // 12-string: second string of a pair (< 0 = preset 1.5)
    double a4Hz = 0.0;                               // reference pitch (0 = 440)
    // ---- scale and setup
    double scaleLength = 0.0;    // m, nut to (compensated) saddle; setbacks are kept
    double scaleTreble = 0.0;    // m, multi-scale: scale of the highest course (0 = same as the low one)
    double actionAt12th = 0.0;   // m, average 12th-fret action (per-string profile kept)
    double actionBass = 0.0;     // m, 12th-fret action of the lowest course (wins over actionAt12th)
    double actionTreble = 0.0;   // m, same for the highest course
    double nutAction = 0.0;      // m
    double fretCrownHeight = 0.0;// m
    double breakAngleDeg = 0.0;  // string angle over the saddle
    double saddleHeight = 0.0;   // m, strings above the top (acoustic bridge rocking)
    double nutToPost = 0.0;      // m, string length behind the nut
    double tailLength = 0.0;     // m, string length behind the saddle
    // ---- acoustic body
    int topWood = 0, backWood = 0; // Wood
    double topThickness = 0.0;   // m
    double bodySize = 0.0;       // linear outline scale (1 = preset)
    double bodyDepth = 0.0;      // m
    double soundhole = 0.0;      // m, diameter
    double bodyDamping = 0.0;    // x preset losses (also solid bodies)
    // ---- solid body and neck
    int bodyWood = 0;            // Wood
    double neckStiffness = 0.0;  // x preset neck mode stiffness (dead spots move with its square root)
    double neckMass = 0.0;       // x preset neck modal mass (light = deeper dead spots)
    double tremSpring = 0.0;     // N/m, total cavity spring rate
    // ---- pickups and circuit
    int pickupType[3] = {0, 0, 0};             // PickupType of bridge, middle, neck
    double pickupPos[3] = {0.0, 0.0, 0.0};     // x / L
    double pickupHeight[3] = {0.0, 0.0, 0.0};  // resting string-to-pole distance z0 (m)
    double pickupOutput[3] = {0.0, 0.0, 0.0};  // x flux (hotter / weaker magnets and windings)
    double coilL = 0.0, coilR = 0.0, coilC = 0.0;      // H, Ohm, F
    double volPot = 0.0, tonePot = 0.0, toneCap = 0.0; // Ohm, Ohm, F

    bool operator==(const BuildOverrides&) const = default;
    bool any() const { return !(*this == BuildOverrides{}); }
};

// Allowed ranges, shared by the builder, the preset reader and the setup view
namespace build_range {
constexpr double kGaugeInch[2] = {0.006, 0.160};
constexpr double kCoreRatio[2] = {0.15, 0.85};
constexpr double kCents[2] = {-100.0, 100.0};
constexpr double kSaddleShift[2] = {-6.0e-3, 20.0e-3};
constexpr double kA4[2] = {380.0, 480.0};
constexpr double kPairCents[2] = {0.0, 50.0};
constexpr double kScale[2] = {0.45, 0.95};
constexpr double kAction12[2] = {0.5e-3, 8.0e-3};
constexpr double kNutAction[2] = {0.1e-3, 2.5e-3};
constexpr double kFretHeight[2] = {0.4e-3, 1.8e-3};
constexpr double kBreakAngle[2] = {2.0, 45.0};
constexpr double kSaddleHeight[2] = {2.0e-3, 25.0e-3};
constexpr double kNutToPost[2] = {0.01, 0.30};
constexpr double kTail[2] = {0.005, 0.30};
constexpr double kTopThickness[2] = {1.2e-3, 5.0e-3};
constexpr double kBodySize[2] = {0.75, 1.25};
constexpr double kBodyDepth[2] = {0.04, 0.18};
constexpr double kSoundhole[2] = {0.05, 0.13};
constexpr double kBodyDamping[2] = {0.3, 4.0};
constexpr double kNeck[2] = {0.4, 2.5};
constexpr double kTremSpring[2] = {1000.0, 15000.0};
constexpr double kPickupPos[2] = {0.55, 0.98};
constexpr double kPickupHeight[2] = {0.8e-3, 8.0e-3};
constexpr double kPickupOutput[2] = {0.1, 4.0};
constexpr int kTuneDown = 12, kTuneUp = 12; // open-note range around the standard note (semitones)
} // namespace build_range
inline double inRange(double v, const double (&r)[2]) { return std::clamp(v, r[0], r[1]); }

// ------------------------------------------------------------------------------- strings
// Typical core / outside diameter ratio of a wound string of diameter d (m)
inline double typicalCoreRatio(StringMaterial m, double d) {
    if (stringMaterialInfo(m).polymer) // fitted to the mass of the calibrated classical basses
        return std::clamp(0.64 - 0.86 * (1.0e3 * d - 0.76), 0.33, 0.70);
    const double g = d / 25.4e-3;      // steel cores of the calibrated 6-string and bass sets
    return std::clamp((0.0074 + 0.195 * g) / g, 0.20, 0.80);
}

// Turn s into a string of the given material and outside diameter (m). Length, note, action and
// the other setup fields are kept; the caller recalibrates the tension.
inline void setStringMaterial(StringParams& s, StringMaterial m, double d, double coreRatio,
                              const CustomStringMaterial& cm) {
    StringMaterialInfo mi = stringMaterialInfo(m);
    if (m == StringMaterial::Custom) {
        mi.coreRho = std::clamp(cm.density, 500.0, 20000.0);
        mi.coreE = 1.0e9 * std::clamp(cm.youngsGPa, 0.5, 450.0);
        mi.etaB = std::clamp(cm.loss, 1.0e-4, 0.2);
        mi.coreMagnetic = std::clamp(cm.magnetic, 0.0, 2.0);
        mi.polymer = mi.coreE < 20.0e9;
    }
    const double r = mi.wound ? ((coreRatio > 0.0) ? inRange(coreRatio, build_range::kCoreRatio) : typicalCoreRatio(m, d)) : 1.0;
    const double dc = r * d;
    const double aCore = 0.25 * kPi * dc * dc, aWrap = 0.25 * kPi * (d * d - dc * dc);
    s.outerDiameter = d;
    s.isWound = mi.wound;
    s.isNylon = mi.polymer;
    s.youngsModulus = mi.coreE;
    s.coreRadius = 0.5 * dc;
    s.linearDensity = mi.coreRho * aCore + mi.wrapRho * mi.wrapFill * aWrap;
    s.bendingStiffness = mi.coreE * 0.25 * kPi * std::pow(0.5 * dc, 4.0);
    s.axialStiffness = mi.eaFactor * mi.coreE * aCore;
    s.windingPitch = (mi.wound && m != StringMaterial::StainlessFlat) ? 0.5 * (d - dc) : 0.0;
    s.etaF = mi.etaF;
    s.etaB = mi.etaB;
    if (mi.wound && mi.polymer) {
        // Multifilament core: stiffness fitted to the calibrated (measured) classical basses
        s.bendingStiffness = 8.5e-5 * std::pow(d / 1.12e-3, 1.94);
        s.axialStiffness = 3700.0;
    } else if (mi.wound && d > 0.06 * 25.4e-3) {
        s.etaF = std::max(s.etaF, 3.0e-4); // multi-layer wrap, as on the bass presets
        s.etaB = std::max(s.etaB, 5.0e-3);
    }
    // 0 would mean "core only" to StringParams: a non-magnetic string needs a tiny area instead
    s.magneticArea = std::max(1.0e-16, mi.coreMagnetic * aCore + mi.wrapMagnetic * 0.90 * aWrap);
    s.maxBendSemitones = (!mi.polymer && d > 0.06 * 25.4e-3) ? 2.0 : 4.0;
}

// Preset string scaled to another diameter: same construction, every section property follows
inline void scaleStringGauge(StringParams& sp, double g) {
    sp.coreRadius *= g;
    sp.linearDensity *= g * g;
    sp.outerDiameter *= g;
    sp.magneticArea *= g * g;
    if (sp.windingPitch > 0.0) sp.windingPitch *= g;
    if (sp.bendingStiffness > 0.0) sp.bendingStiffness *= g * g * g * g;
    if (sp.axialStiffness > 0.0) sp.axialStiffness *= g * g;
}

// Upper limit of EA (N) for custom strings. The heaviest real core (.130 bass) has ~1.2e5. The
// engine loads the saddle with dT sin(break angle) as an explicit force, which is not passive: rod-
// like strings (3-4 mm solid steel, EA > 1e6) on a light top feed back through it and blow up.
constexpr double kMaxAxialStiffness = 1.5e5;

// Preset + overrides + tuning -> the physical strings. tuning: open MIDI note per course, low
// course first (<= 0 keeps the standard note).
inline StringLayout buildStringLayout(InstrumentType instrument, const BuildOverrides& b,
                                      const std::array<int, kMaxStrings>* tuning = nullptr) {
    StringLayout lay = makeStringLayout(instrument);
    const int nC = lay.numCourses;
    const bool custom = b.any();
    if (custom) {
        double meanA12 = 0.0;
        for (int s = 0; s < lay.numStrings; ++s) meanA12 += lay.strings[s].actionAt12th;
        meanA12 /= std::max(1, lay.numStrings);
        const double firstA12 = lay.strings[lay.course[0][0]].actionAt12th;
        const double lastA12 = lay.strings[lay.course[nC - 1][0]].actionAt12th;
        const double a12Scale = (b.actionAt12th > 0.0 && meanA12 > 0.0) ? inRange(b.actionAt12th, build_range::kAction12) / meanA12 : 1.0;
        for (int c = 0; c < nC; ++c) {
            const double t = (nC > 1) ? static_cast<double>(c) / (nC - 1) : 0.0; // 0 = bass .. 1 = treble side
            const double mainD = lay.strings[lay.course[c][0]].outerDiameter;
            for (int j = 0; j < lay.courseSize[c]; ++j) {
                StringParams& sp = lay.strings[lay.course[c][j]];
                // scale (multi-scale: linear between the outer courses) and intonation
                if (b.scaleLength > 0.0 || b.scaleTreble > 0.0) {
                    const double own = sp.length - sp.saddleSetback;
                    const double bass = (b.scaleLength > 0.0) ? inRange(b.scaleLength, build_range::kScale) : own;
                    const double treble = (b.scaleTreble > 0.0) ? inRange(b.scaleTreble, build_range::kScale) : bass;
                    sp.length = bass + t * (treble - bass) + sp.saddleSetback;
                }
                if (b.saddleShift[c] != 0.0) {
                    const double sh = inRange(b.saddleShift[c], build_range::kSaddleShift);
                    sp.saddleSetback += sh;
                    sp.length += sh;
                }
                // gauge and material. On a 12-string both strings of a pair follow the main one.
                double g = (b.gauge[c] > 0.0) ? std::clamp(b.gauge[c], 0.4, 2.5) : 1.0;
                if (b.gaugeInch[c] > 0.0) g = inRange(b.gaugeInch[c], build_range::kGaugeInch) * 25.4e-3 / mainD;
                StringMaterial m = static_cast<StringMaterial>(std::clamp(b.material[c], 0, kNumStringMaterials - 1));
                // a wound material on a plain octave / unison partner would need an impossible wrap
                if (j > 0 && stringMaterialInfo(m).wound && !sp.isWound && sp.outerDiameter * g < 0.022 * 25.4e-3)
                    m = stringMaterialInfo(m).polymer ? StringMaterial::Nylon : StringMaterial::PlainSteel;
                if (m != StringMaterial::Preset) setStringMaterial(sp, m, sp.outerDiameter * g, b.coreRatio[c], b.customMat);
                else if (g != 1.0) scaleStringGauge(sp, g);
                if (b.stringAge > 0.0) {
                    // Sweat and dirt in the windings: mostly high-frequency loss, a little extra
                    // mass. Hand-set: 1 is a string nobody has changed for years.
                    const double a = std::clamp(b.stringAge, 0.0, 1.0) * (sp.isWound ? 1.0 : 0.4);
                    sp.etaF = sp.etaF * (1.0 + 6.0 * a) + 4.0e-4 * a * a;
                    sp.etaB *= 1.0 + 14.0 * a;
                    sp.linearDensity *= 1.0 + 0.015 * a;
                }
                // setup
                sp.actionAt12th *= a12Scale;
                if (b.actionBass > 0.0 || b.actionTreble > 0.0) {
                    const double lo = (b.actionBass > 0.0) ? inRange(b.actionBass, build_range::kAction12) : firstA12 * a12Scale;
                    const double hi = (b.actionTreble > 0.0) ? inRange(b.actionTreble, build_range::kAction12) : lastA12 * a12Scale;
                    sp.actionAt12th = lo + t * (hi - lo);
                }
                if (b.nutAction > 0.0) sp.nutAction = inRange(b.nutAction, build_range::kNutAction);
                if (b.fretCrownHeight > 0.0) sp.fretCrownHeight = inRange(b.fretCrownHeight, build_range::kFretHeight);
                if (b.breakAngleDeg > 0.0) sp.breakAngleRad = inRange(b.breakAngleDeg, build_range::kBreakAngle) * kPi / 180.0;
                if (b.saddleHeight > 0.0) sp.saddleHeightM = inRange(b.saddleHeight, build_range::kSaddleHeight);
                if (b.nutToPost > 0.0) sp.nutToPostLength = inRange(b.nutToPost, build_range::kNutToPost);
                if (b.tailLength > 0.0) sp.tailLength = inRange(b.tailLength, build_range::kTail);
                sp.axialStiffness = std::min(sp.axialStiffness, kMaxAxialStiffness);
                sp.calibrate();
            }
        }
    }

    // Per-course retuning: both strings of a course move by the same interval
    if (tuning) {
        for (int c = 0; c < nC; ++c) {
            if ((*tuning)[c] <= 0) continue; // 0 = keep the standard note
            const int open = lay.strings[lay.course[c][0]].midiNoteOpen;
            const int target = std::clamp((*tuning)[c], open - build_range::kTuneDown, open + build_range::kTuneUp);
            if (target == open) continue;
            for (int j = 0; j < lay.courseSize[c]; ++j) {
                auto& sp = lay.strings[lay.course[c][j]];
                // a paired course keeps its detune; a single string lands exactly on the note
                const double ratio = (lay.courseSize[c] > 1) ? sp.f0 / midiToHz(sp.midiNoteOpen) : 1.0;
                sp.midiNoteOpen += target - open;
                sp.f0 = (ratio == 1.0) ? midiToHz(sp.midiNoteOpen) : midiToHz(sp.midiNoteOpen) * ratio;
                sp.calibrate();
            }
        }
    }

    // Reference pitch, detune in cents, 12-string pair detune
    if (custom) {
        const double ref = (b.a4Hz > 0.0) ? inRange(b.a4Hz, build_range::kA4) / 440.0 : 1.0;
        for (int c = 0; c < nC; ++c)
            for (int j = 0; j < lay.courseSize[c]; ++j) {
                StringParams& sp = lay.strings[lay.course[c][j]];
                double ratio = ref;
                if (b.cents[c] != 0.0) ratio *= std::pow(2.0, inRange(b.cents[c], build_range::kCents) / 1200.0);
                if (lay.courseSize[c] > 1 && b.pairDetuneCents >= 0.0) {
                    const bool upper = lay.course[c][j] > lay.course[c][1 - j]; // the detuned one in the preset
                    sp.f0 = midiToHz(sp.midiNoteOpen) * (upper ? std::pow(2.0, inRange(b.pairDetuneCents, build_range::kPairCents) / 1200.0) : 1.0);
                } else if (ratio == 1.0) {
                    continue;
                }
                sp.f0 *= ratio;
                sp.calibrate();
            }
    }
    return lay;
}

// Core stress relative to breaking (1 = snaps). A real string this far up would break; the
// simulation keeps playing, so this only drives warnings.
inline double stringStressRatio(const StringParams& sp, StringMaterial m) {
    double strength = stringMaterialInfo(m).strength;
    double rc = sp.coreRadius;
    if (m == StringMaterial::Preset && sp.isNylon) strength = sp.isWound ? 240.0e6 : 420.0e6; // coreRadius = outside
    if (m == StringMaterial::Custom) strength = 0.0125 * sp.youngsModulus;                    // steel-like ratio
    return sp.tension / (kPi * rc * rc * strength);
}

// ------------------------------------------------------------------------------- body
struct BodyDefaults { Wood top, back; double topThickness, depth, soundhole; };
inline BodyDefaults bodyDefaults(InstrumentType t) {
    if (t == InstrumentType::ClassicalSpruce) return {Wood::Spruce, Wood::Rosewood, 2.5e-3, 0.095, 0.086};
    if (t == InstrumentType::ClassicalCedar) return {Wood::Cedar, Wood::Rosewood, 2.5e-3, 0.095, 0.086};
    return {Wood::Spruce, Wood::Rosewood, 2.9e-3, 0.120, 0.100};
}
inline Wood solidBodyDefault(InstrumentType t) {
    return (t == InstrumentType::ElectricLesPaulPAF || t == InstrumentType::Electric7String || t == InstrumentType::Electric8String)
        ? Wood::Mahogany : Wood::Ash;
}

// How an acoustic build changes the calibrated body, all relative to the preset. The braced top
// and back are treated as uniform plates: f ~ (h / size^2) sqrt(E / rho), m ~ rho h size^2.
struct BodyScales {
    double topF = 1.0, topM = 1.0, topD = 1.0, hfEta = 1.0; // frequency, mass, loss, HF radiation
    double backF = 1.0, backM = 1.0, backD = 1.0;
    double area = 1.0, volume = 1.0, size = 1.0, hole = 1.0; // hole = diameter ratio
};
inline BodyScales bodyScales(InstrumentType t, const BuildOverrides& b) {
    BodyScales s;
    const BodyDefaults d = bodyDefaults(t);
    if (b.topWood > 0 && static_cast<Wood>(b.topWood) != d.top) {
        const WoodInfo &w = woodInfo(static_cast<Wood>(b.topWood)), &w0 = woodInfo(d.top);
        s.topF = std::sqrt((w.stiff / w.rho) / (w0.stiff / w0.rho));
        s.topM = w.rho / w0.rho;
        s.topD = w.damp / w0.damp;
        s.hfEta = w.hfEta / w0.hfEta;
    }
    if (b.backWood > 0 && static_cast<Wood>(b.backWood) != d.back) {
        const WoodInfo &w = woodInfo(static_cast<Wood>(b.backWood)), &w0 = woodInfo(d.back);
        s.backF = std::sqrt((w.stiff / w.rho) / (w0.stiff / w0.rho));
        s.backM = w.rho / w0.rho;
        s.backD = w.damp / w0.damp;
    }
    if (b.topThickness > 0.0) {
        const double h = inRange(b.topThickness, build_range::kTopThickness) / d.topThickness;
        s.topF *= h;
        s.topM *= h;
    }
    if (b.bodySize > 0.0) {
        s.size = inRange(b.bodySize, build_range::kBodySize);
        s.area = s.size * s.size;
        s.volume = s.area;
        s.topF /= s.area; s.backF /= s.area;
        s.topM *= s.area; s.backM *= s.area;
    }
    if (b.bodyDepth > 0.0) s.volume *= inRange(b.bodyDepth, build_range::kBodyDepth) / d.depth;
    if (b.soundhole > 0.0) s.hole = inRange(b.soundhole, build_range::kSoundhole) / d.soundhole;
    if (b.bodyDamping > 0.0) {
        const double k = inRange(b.bodyDamping, build_range::kBodyDamping);
        s.topD *= k; s.backD *= k;
    }
    return s;
}

inline void applyNeckBuild(NeckMobilitySpec& n, const BuildOverrides& b) {
    const double kS = (b.neckStiffness > 0.0) ? inRange(b.neckStiffness, build_range::kNeck) : 1.0;
    const double mS = (b.neckMass > 0.0) ? inRange(b.neckMass, build_range::kNeck) : 1.0;
    if (kS == 1.0 && mS == 1.0) return;
    for (auto& m : n.modes) { m.mass *= mS; m.freqHz *= std::sqrt(kS / mS); }
}

// ------------------------------------------------------------------------------- ready-made sets
struct TuningPreset { const char* name; int courses; int notes[8]; };
inline constexpr TuningPreset kTuningPresets[] = {
    {"Drop D", 6, {38, 45, 50, 55, 59, 64}},
    {"Double drop D", 6, {38, 45, 50, 55, 59, 62}},
    {"DADGAD", 6, {38, 45, 50, 55, 57, 62}},
    {"Open D", 6, {38, 45, 50, 54, 57, 62}},
    {"Open E", 6, {40, 47, 52, 56, 59, 64}},
    {"Open G", 6, {38, 43, 50, 55, 59, 62}},
    {"Open A", 6, {40, 45, 52, 57, 61, 64}},
    {"Open C", 6, {36, 43, 48, 55, 60, 64}},
    {"Drop C", 6, {36, 43, 48, 53, 57, 62}},
    {"Drop B", 6, {35, 42, 47, 52, 56, 61}},
    {"B standard (baritone)", 6, {35, 40, 45, 50, 54, 59}},
    {"All fourths", 6, {40, 45, 50, 55, 60, 65}},
    {"New standard (fifths)", 6, {36, 43, 50, 57, 64, 67}},
    {"Drop D", 4, {26, 33, 38, 43}},
    {"BEAD", 4, {23, 28, 33, 38}},
    {"Fifths (CGDA)", 4, {24, 31, 38, 45}},
    {"Drop A", 5, {21, 28, 33, 38, 43}},
    {"Tenor (EADGC)", 5, {28, 33, 38, 43, 48}},
    {"Drop A", 7, {33, 40, 45, 50, 55, 59, 64}},
    {"Drop E", 8, {28, 35, 40, 45, 50, 55, 59, 64}},
};

// firstWound..: courses below plainFrom are wound with `wound`, the rest use `plain`
struct StringSetPreset { const char* name; int courses; double gauge[8]; int plainFrom; StringMaterial wound, plain; };
inline constexpr StringSetPreset kStringSets[] = {
    {"Electric 9-42 nickel", 6, {.042, .032, .024, .016, .011, .009}, 3, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"Electric 10-46 nickel", 6, {.046, .036, .026, .017, .013, .010}, 3, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"Electric 10-52 heavy bottom", 6, {.052, .042, .030, .017, .013, .010}, 3, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"Electric 11-49 nickel", 6, {.049, .038, .028, .018, .014, .011}, 3, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"Electric 11-49 pure nickel", 6, {.049, .038, .028, .018, .014, .011}, 3, StringMaterial::PureNickelWound, StringMaterial::PlainSteel},
    {"Electric 12-54 drop tuning", 6, {.054, .042, .032, .020, .016, .012}, 3, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"Jazz 12-52 flat-wound", 6, {.052, .042, .032, .024, .016, .012}, 4, StringMaterial::StainlessFlat, StringMaterial::PlainSteel},
    {"Baritone 14-68", 6, {.068, .056, .044, .034, .018, .014}, 4, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"Acoustic 11-52 phosphor bronze", 6, {.052, .040, .030, .022, .015, .011}, 4, StringMaterial::PhosphorBronze, StringMaterial::PlainSteel},
    {"Acoustic 12-53 phosphor bronze", 6, {.053, .042, .032, .024, .016, .012}, 4, StringMaterial::PhosphorBronze, StringMaterial::PlainSteel},
    {"Acoustic 13-56 80/20 bronze", 6, {.056, .045, .035, .026, .017, .013}, 4, StringMaterial::Bronze8020, StringMaterial::PlainSteel},
    {"Classical nylon", 6, {.043, .035, .029, .0403, .0322, .0280}, 3, StringMaterial::SilverNylonWound, StringMaterial::Nylon},
    {"Classical fluorocarbon", 6, {.043, .035, .029, .0327, .0264, .0224}, 3, StringMaterial::SilverNylonWound, StringMaterial::Fluorocarbon},
    {"Gut trebles", 6, {.043, .035, .029, .0390, .0310, .0260}, 3, StringMaterial::SilverNylonWound, StringMaterial::Gut},
    {"Bass 40-95 nickel", 4, {.095, .075, .060, .040}, 4, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"Bass 45-105 nickel", 4, {.105, .085, .065, .045}, 4, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"Bass 45-105 stainless", 4, {.105, .085, .065, .045}, 4, StringMaterial::StainlessWound, StringMaterial::PlainSteel},
    {"Bass 45-105 flat-wound", 4, {.105, .085, .065, .045}, 4, StringMaterial::StainlessFlat, StringMaterial::PlainSteel},
    {"Bass 45-130 nickel", 5, {.130, .105, .085, .065, .045}, 5, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"Bass 45-130 flat-wound", 5, {.130, .105, .085, .065, .045}, 5, StringMaterial::StainlessFlat, StringMaterial::PlainSteel},
    {"7-string 10-59", 7, {.059, .046, .036, .026, .017, .013, .010}, 4, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"7-string 11-64", 7, {.064, .049, .038, .028, .018, .014, .011}, 4, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
    {"8-string 10-74", 8, {.074, .059, .046, .036, .026, .017, .013, .010}, 5, StringMaterial::NickelPlatedWound, StringMaterial::PlainSteel},
};
inline void applyStringSet(BuildOverrides& b, const StringSetPreset& set) {
    for (int c = 0; c < set.courses; ++c) {
        b.gauge[c] = 0.0;
        b.coreRatio[c] = 0.0;
        b.gaugeInch[c] = set.gauge[c];
        b.material[c] = static_cast<int>(c < set.plainFrom ? set.wound : set.plain);
    }
}

// Deliberately out of tune: random cents per course (uniform in +-spread), repeatable per seed
inline void randomDetune(BuildOverrides& b, int courses, double spreadCents, uint64_t seed) {
    uint64_t x = seed * 0x9E3779B97F4A7C15ULL + 0x632BE59BD9B4E019ULL;
    for (int c = 0; c < std::min(courses, kMaxStrings); ++c) {
        x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
        const double u = static_cast<double>((x * 0x2545F4914F6CDD1DULL) >> 11) / 9007199254740992.0;
        b.cents[c] = std::round(10.0 * spreadCents * (2.0 * u - 1.0)) / 10.0;
    }
}

} // namespace pg
