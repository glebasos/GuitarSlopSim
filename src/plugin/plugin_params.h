#pragma once

// The plugin's parameters: ids, names and ranges, shared by the plugin and its window.

#include "clap_abi.h"
#include "core/guitar_engine.h"
#include "core/output_stage.h"
#include "core/performance_layer.h"

namespace pg::plugin {

// Parameter ids are stable: never renumber (saved projects and automation refer to them).
enum ParamId : clap_id {
    kParamInstrument = 0,
    kParamPluckStyle = 1,
    kParamPickPos    = 2,
    kParamPickupSel  = 3,
    kParamElecVol    = 4,
    kParamElecTone   = 5,
    kParamPalmMute   = 6,
    kParamGainDb     = 7,
    // --- expressive techniques (v0.2) ---
    kParamPlayMode   = 8,
    kParamPalmDistMm = 9,
    kParamHarmonicQ  = 10,
    kParamHarmOffMm  = 11,
    kParamSlideMs    = 12,
    kParamSqueak     = 13,
    kParamTremolo    = 14,
    kParamFbRadius   = 15,
    kParamWheelMode  = 16,
    kParamVibRateHz  = 17,
    // --- 3D mics, electronics & structural physics (v0.3) ---
    kParamMicPreset     = 18,
    kParamHBridge       = 19,
    kParamTrebleBleed   = 20,
    kParamAmpLoad       = 21,
    kParamCableCapPf    = 22,
    kParamPoleOffsetMm  = 23,
    kParamNeckDeadSpots = 24,
    // --- setup ---
    kParamAction        = 25,
    // v0.5: string layouts, strum mode and the acoustic body output (appended: ids are stable)
    kParamFretless      = 26,
    kParamBodyOutput    = 27,
    kParamStrumMs       = 28,
    kParamStrumAlt      = 29,
    kParamStrumKey      = 30,
    // v0.6: line out / amp / room (OutputStage) and stroke spread
    kParamElecOutput    = 31,
    kParamLineTrim      = 32,
    kParamAmpGain       = 33,
    kParamAmpBass       = 34,
    kParamAmpMid        = 35,
    kParamAmpTreble     = 36,
    kParamRoom          = 37,
    kParamHumanize      = 38,
    kParamTouch         = 39,
    kNumParams          = 40
};
constexpr int kNumLegacyParams = 8; // v0.1 state blob: 8 raw doubles, no header

// Fretboard Radius: what its steps stand for, in metres (0 = the instrument's own)
inline constexpr double kRadiusM[5] = {0.0, 0.1842, 0.2413, 0.3048, 0.4064};

struct ParamDef {
    const char* name;
    double minV, maxV, defV;
    bool stepped;
};
inline constexpr ParamDef kParamDefs[kNumParams] = {
    {"Instrument",            0.0,  static_cast<double>(pg::kNumInstruments - 1), 0.0, true},
    {"Pluck Style",           0.0,   5.0,  1.0,  true},
    {"Pick Position",         0.15,  0.95, 0.82, false},
    {"Pickup Selector",       0.0,   4.0,  4.0,  true},
    {"Electric Volume",       0.0,   1.0,  1.0,  false},
    {"Electric Tone",         0.0,   1.0,  0.88, false},
    {"Palm Mute",             0.0,   1.0,  0.0,  false},
    {"Output Gain (dB)",    -18.0,  18.0,  0.0,  false},
    {"Play Mode",             0.0,  static_cast<double>(pg::kNumPlayModes - 1), 0.0, true},
    {"Palm Distance (mm)",   10.0,  45.0, 18.0,  false},
    {"Harmonic Number",       2.0,   7.0,  3.0,  true},
    {"Harmonic Offset (mm)", -3.0,   3.0,  0.0,  false},
    {"Slide Time (ms)",      20.0, 600.0, 120.0, false},
    {"Finger Squeak",         0.0,   1.0,  0.5,  false},
    {"Tremolo Bridge",        0.0,   2.0,  0.0,  true},
    {"Fretboard Radius",      0.0,   4.0,  0.0,  true},
    {"Pitch Wheel",           0.0,   2.0,  0.0,  true},
    {"Vibrato Rate (Hz)",     3.0,   9.0,  5.5,  false},
    {"3D Mic Preset",         0.0,   static_cast<double>(pg::kNumVirtualMicPresets - 1), 0.0, true},
    {"H-Bridge Coupling",     0.0,   1.0,  0.0,  true},
    {"Treble Bleed (pF)",     0.0, 1500.0, 0.0,  false},
    {"Amp Input Load",        0.0,   1.0,  0.0,  true},
    {"Cable Cap (pF)",       50.0, 1500.0, 450.0, false},
    {"Pole Offset (mm)",     -2.0,   2.0,  0.0,  false},
    {"Neck Dead Spots",       0.0,   1.0,  1.0,  true},
    {"Action",                pg::GuitarEngine::kMinActionScale, pg::GuitarEngine::kMaxActionScale, 1.0, false},
    {"Fretless",              0.0,   1.0,  0.0,  true},
    {"Body Output",           0.0,   1.0,  0.0,  true},
    {"Strum Speed (ms)",      2.0, 120.0, 22.0,  false},
    {"Strum Alternate",       0.0,   1.0,  1.0,  true},
    {"Strum Trigger Key",    36.0, 108.0, 84.0,  true},
    {"Electric Output",       0.0,   1.0,  0.0,  true},   // in a DAW the amp sim comes after us
    {"Line Out Trim (dB)",  pg::OutputStage::kMinTrimDb, pg::OutputStage::kMaxTrimDb, 0.0, false},
    {"Amp Gain",              0.0,   1.0,  0.30, false},
    {"Amp Bass",              0.0,   1.0,  0.5,  false},
    {"Amp Mid",               0.0,   1.0,  0.5,  false},
    {"Amp Treble",            0.0,   1.0,  0.5,  false},
    {"Room",                  0.0,   1.0,  0.25, false},
    {"Humanize",              0.0,   1.0,  0.4,  false},
    {"Touch",                 0.0,   1.0,  0.5,  false},   // soft .. firm picking attack
};

} // namespace pg::plugin
