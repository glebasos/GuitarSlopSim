#pragma once

#include "acoustic_body.h"
#include "electric_path.h"
#include "fdtd_sav_string.h"
#include "guitar_types.h"
#include "modal_sav_string.h"
#include "pluck_exciter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace pg {

// Simple 2-stage biquad low-pass anti-aliasing decimator (96 kHz -> 48 kHz, fc = 20 kHz)
class Decimator2x {
public:
    void init(double physFs) {
        // 4th-order Butterworth low-pass at 0.215 * physFs (~20.6 kHz at 96 kHz)
        constexpr double Q[2] = {0.54119610, 1.30656296};
        double fc = 0.215 * physFs;
        double w0 = kTwoPi * fc / physFs;
        double cw = std::cos(w0), sw = std::sin(w0);
        for (int s = 0; s < 2; ++s) {
            double alpha = sw / (2.0 * Q[s]);
            double a0 = 1.0 + alpha;
            b0_[s] = ((1.0 - cw) * 0.5) / a0;
            b1_[s] = (1.0 - cw) / a0;
            b2_[s] = ((1.0 - cw) * 0.5) / a0;
            a1_[s] = (-2.0 * cw) / a0;
            a2_[s] = (1.0 - alpha) / a0;
            z1_[s] = z2_[s] = 0.0;
        }
    }

    void reset() {
        for (int s = 0; s < 2; ++s) z1_[s] = z2_[s] = 0.0;
    }

    double filter(double x) {
        double y = x;
        for (int s = 0; s < 2; ++s) {
            double out = b0_[s] * y + z1_[s];
            z1_[s] = b1_[s] * y - a1_[s] * out + z2_[s];
            z2_[s] = b2_[s] * y - a2_[s] * out;
            y = out;
        }
        return y;
    }

private:
    double b0_[2]{}, b1_[2]{}, b2_[2]{}, a1_[2]{}, a2_[2]{};
    double z1_[2]{}, z2_[2]{};
};

// Bridge suspension for the electric tremolo (research doc Sec. 3.5)
enum class TremoloType { Hardtail, Decked, Floating };
// Where a percussive body tap lands (research doc Sec. 6.3)
enum class BodyTapLocation { Bridge, LowerBout, Golpe };

// 1-DOF tremolo bridge rotating about its knife-edge pivot:
//   I th'' + C th' + K_th th = r_s sum_i dT_bend,i + tau_bar,
//   K_th = K_sp r_sp^2 + r_s^2 sum_i EA_i / L_tot,i,   dT_trem,j = -(EA_j / L_tot,j) r_s th.
// th > 0 tilts the bridge toward the neck (all strings slacken). Decked: the bridge rests on the
// body under a spring preload torque, so th >= 0 and bends below the preload do not move it.
struct TremoloBridge {
    TremoloType type = TremoloType::Hardtail;
    double inertia = 1.2e-3;   // kg m^2
    double rS = 0.014;         // saddle moment arm (m)
    double rSp = 0.038;        // spring-block moment arm (m)
    double kSp = 4900.0;       // total cavity spring stiffness (N/m)
    double zeta = 0.04;        // pivot damping ratio
    double preloadN = 25.0;    // decked: extra string tension (N, at r_s) needed to lift the bridge
    double kStr[kNumStrings]{};// EA / L_tot per string (N/m)
    double kTheta = 0.0, cTheta = 0.0;
    double theta = 0.0, omega = 0.0, thetaApplied = 0.0;
    double barTorque = 0.0, barTarget = 0.0; // whammy torque (one-pole smoothed)

    void init(const std::array<StringParams, kNumStrings>& sp) {
        double sumK = 0.0;
        for (int s = 0; s < kNumStrings; ++s) {
            kStr[s] = sp[s].axialStiffness / sp[s].totalElasticLength();
            sumK += kStr[s];
        }
        kTheta = kSp * rSp * rSp + rS * rS * sumK;
        cTheta = 2.0 * zeta * std::sqrt(kTheta * inertia);
        theta = omega = thetaApplied = 0.0;
        barTorque = barTarget = 0.0;
    }
    double naturalFrequencyHz() const { return std::sqrt(kTheta / inertia) / kTwoPi; }
};

// Full 6-String Coupled Physical Guitar Engine (Shared Core + Dual Output Paths)
class GuitarEngine {
public:
    static constexpr int kNumBridgeCh = kNumStrings * 2;

    // tuning (optional): open-string MIDI notes, low E string first. Each string is retuned by at
    // most -7..+4 semitones from the instrument's standard set (tension recalibrated, same gauges).
    void init(InstrumentType instrument,
              double hostSampleRate = 48000.0,
              StringSolverType solver = StringSolverType::ModalSav,
              const std::array<int, kNumStrings>* tuning = nullptr) {
        instrument_ = instrument;
        hostFs_ = hostSampleRate;
        physFs_ = 2.0 * hostSampleRate;
        solver_ = solver;

        // 1. Select calibrated physical string set
        if (instrument == InstrumentType::ClassicalSpruce ||
            instrument == InstrumentType::ClassicalCedar) {
            stringParams_ = makeClassicalNylonSet();
            isElectric_ = false;
        } else if (instrument == InstrumentType::AcousticDreadnought) {
            stringParams_ = makeAcousticSteelSet();
            isElectric_ = false;
        } else {
            stringParams_ = makeElectricSteelSet();
            isElectric_ = true;
        }

        // Les Paul: 12" fretboard radius, 3+3 headstock
        if (instrument == InstrumentType::ElectricLesPaulPAF) {
            for (auto& sp : stringParams_) { sp.fretboardRadius = 0.3048; sp.nutToPostLength = 0.08; }
        }
        if (tuning) {
            for (int s = 0; s < kNumStrings; ++s) {
                auto& sp = stringParams_[s];
                const int target = std::clamp((*tuning)[s], sp.midiNoteOpen - 7, sp.midiNoteOpen + 4);
                if (target == sp.midiNoteOpen) continue;
                sp.midiNoteOpen = target;
                sp.f0 = midiToHz(target);
                sp.calibrate();
            }
        }
        instrumentRadius_ = stringParams_[0].fretboardRadius;
        for (int s = 0; s < kNumStrings; ++s) {
            baseNutAction_[s] = stringParams_[s].nutAction;
            baseAction12_[s] = stringParams_[s].actionAt12th;
        }
        actionScale_ = actionTarget_ = actionFrom_ = 1.0;
        actionPhase_ = 1.0;
        for (auto& row : latCache_) for (auto& c : row) c = LatCache{};

        // 2. Initialize 6 strings (with rigidBridge = false for joint 12x12 bridge solve!)
        for (int s = 0; s < kNumStrings; ++s) {
            FdtdSavString::Config fcfg;
            fcfg.rigidBridge = false;
            fcfg.enableNonlinearity = true;
            fcfg.enableBarriers = true;
            fcfg.enableDamping = true;
            fdtdStrings_[s].init(stringParams_[s], physFs_, fcfg);

            ModalSavString::Config mcfg;
            mcfg.rigidBridge = false;
            mcfg.enableNonlinearity = true;
            mcfg.enableBarriers = true;
            mcfg.enableDamping = true;
            modalStrings_[s].init(stringParams_[s], physFs_, mcfg);
        }

        // 3. Initialize active output path (Path A Acoustic or Path B Electric)
        horizontalBridgeCoupling_ = false;
        hGain_ = hGainFrom_ = hGainTarget_ = 0.0;
        hPhase_ = 1.0;
        if (!isElectric_) {
            acousticBody_.init(instrument, physFs_, false);
            neckDeadSpotsEnabled_ = false;
        } else {
            electricPath_.init(instrument, physFs_);
            rebuildPickupWeights();
            neckDeadSpotsEnabled_ = true;
            const auto neckSpec = ElectricPath::makeNeckMobility(instrument);
            for (int s = 0; s < kNumStrings; ++s) modalStrings_[s].setNeckMobility(neckSpec);
        }

        // 4. Rigid in-plane saddle (D&A Eq. 21b) <=> the body mobility has no H rows/columns.
        //    Then the H constraint forces decouple per string and the joint solve reduces to 6x6.
        updateHRigidFlag();

        // 5. Initialize anti-aliasing 2x decimators
        decimL_.init(physFs_);
        decimR_.init(physFs_);
        masterGain_ = isElectric_ ? 2.4 : 0.85;

        // 6. Tremolo bridge (hardtail by default) and body-tap state
        trem_ = TremoloBridge{};
        trem_.init(stringParams_);
        tap_ = BodyTap{};
    }

    void reset() {
        for (int s = 0; s < kNumStrings; ++s) {
            fdtdStrings_[s].resetState();
            modalStrings_[s].resetState();
        }
        acousticBody_.reset();
        electricPath_.reset();
        decimL_.reset();
        decimR_.reset();
        const TremoloType tt = trem_.type;
        trem_.init(stringParams_);
        trem_.type = tt;
        tap_ = BodyTap{};
    }

    // String controls
    void setFret(int stringIdx, int fret, double press01 = 1.0) {
        if (stringIdx < 0 || stringIdx >= kNumStrings) return;
        if (solver_ == StringSolverType::ModalSav)
            modalStrings_[stringIdx].setFret(fret, press01);
        else
            fdtdStrings_[stringIdx].setFret(fret, press01);
    }

    void setBendSemitones(int stringIdx, double semitones) {
        if (stringIdx < 0 || stringIdx >= kNumStrings) return;
        if (solver_ == StringSolverType::ModalSav)
            modalStrings_[stringIdx].setBendSemitones(semitones);
        else
            fdtdStrings_[stringIdx].setBendSemitones(semitones);
    }

    void setPalmMute(int stringIdx, double mute01) {
        if (stringIdx < 0 || stringIdx >= kNumStrings) return;
        if (solver_ == StringSolverType::ModalSav)
            modalStrings_[stringIdx].setPalmMute(mute01);
        else
            fdtdStrings_[stringIdx].setPalmMute(mute01);
    }

    void setAllPalmMute(double mute01) {
        for (int s = 0; s < kNumStrings; ++s) setPalmMute(s, mute01);
    }

    void pluckString(int stringIdx, const PluckEvent& ev) {
        if (stringIdx < 0 || stringIdx >= kNumStrings) return;
        if (solver_ == StringSolverType::ModalSav)
            modalStrings_[stringIdx].triggerPluck(ev);
        else
            fdtdStrings_[stringIdx].triggerPluck(ev);
    }

    // ------------------------------------------------------------------ expressive techniques
    // Per-string gesture layer of the active solver (fingers, exciters, harmonics, mutes, pitch)
    StringArticulation& art(int s) {
        s = std::clamp(s, 0, kNumStrings - 1);
        return (solver_ == StringSolverType::ModalSav) ? modalStrings_[s].articulation()
                                                       : fdtdStrings_[s].articulation();
    }
    const StringArticulation& art(int s) const {
        s = std::clamp(s, 0, kNumStrings - 1);
        return (solver_ == StringSolverType::ModalSav) ? modalStrings_[s].articulation()
                                                       : fdtdStrings_[s].articulation();
    }
    static bool validString(int s) { return s >= 0 && s < kNumStrings; }

    void hammerOn(int s, int fret, double vel01) { if (validString(s)) art(s).hammerOn(fret, vel01, false); }
    void tap(int s, int fret, double vel01) { if (validString(s)) art(s).hammerOn(fret, vel01, true); }
    void pullOff(int s, int fretLow, double vel01) { if (validString(s)) art(s).pullOff(fretLow, vel01); }
    void slideTo(int s, int fret, double durationSec) { if (validString(s)) art(s).slideTo(fret, durationSec); }
    void setBottleneck(int s, bool on, double fretPos, double pressure01 = 1.0,
                       SlideMaterial mat = SlideMaterial::Glass) {
        if (validString(s)) art(s).setBottleneck(on, fretPos, pressure01, mat);
    }
    void glideBottleneck(int s, double toFretPos, double durationSec) {
        if (validString(s)) art(s).glideBottleneck(toFretPos, durationSec);
    }
    void playHarmonic(int s, HarmonicType type, int q, double vel01, PluckStyle style, double nodeOffsetM = 0.0) {
        if (validString(s)) art(s).playHarmonic(type, q, vel01, style, nodeOffsetM);
    }
    void setLeftHandMute(int s, double amount01, double xHand = -1.0) {
        if (validString(s)) art(s).setLeftHandMute(amount01, xHand);
    }
    void setPalmDistance(double meters) { for (int s = 0; s < kNumStrings; ++s) art(s).setPalmDistance(meters); }
    void setVibrato(int s, double depthSemitones, double rateHz, VibratoMode mode = VibratoMode::Auto) {
        if (validString(s)) art(s).setVibrato(depthSemitones, rateHz, mode);
    }
    void setPressurePull(int s, double amount01) { if (validString(s)) art(s).setPressurePull(amount01); }
    void setSqueakLevel(double level01) { for (int s = 0; s < kNumStrings; ++s) art(s).setSqueakLevel(level01); }
    void setFretboardRadius(double radiusM) {
        for (int s = 0; s < kNumStrings; ++s) { stringParams_[s].fretboardRadius = radiusM; art(s).setFretboardRadius(radiusM); }
    }
    // The instrument's own radius (flat classical, 9.5" Strat, 12" Les Paul, 16" acoustic)
    double instrumentFretboardRadius() const { return instrumentRadius_; }

    // Setup: action (string height) as a multiple of the preset's nut and 12th-fret action.
    // Scaling both keeps the board slope's shape, so the clearance over every fret scales with
    // it: < 1 is a low, buzzy funk/rock setup, > 1 a high, clean one. Always relative to the
    // preset (repeated calls never compound); engine.init restores 1.0. Allocation-free.
    // A change glides (smoothstep, refreshed every host sample, |delta| / kActionGlidePerSec
    // long, at least kMinActionGlideSec) so a fretted string's clamp target moves
    // quasi-statically: a step would release the stiff fret clamp's energy into the string, and
    // a stair-stepped or linear ramp clicks. immediate = true snaps (setup before playing, tests).
    static constexpr double kMinActionScale = 0.5, kMaxActionScale = 2.0;
    static constexpr double kActionGlidePerSec = 1.0; // mean glide rate (scale units per second)
    static constexpr double kMinActionGlideSec = 0.25;
    void setActionScale(double scale, bool immediate = false) {
        const double target = std::clamp(scale, kMinActionScale, kMaxActionScale);
        if (immediate) {
            actionTarget_ = actionFrom_ = target;
            actionPhase_ = 1.0;
            if (target != actionScale_) applyActionScale(target);
            return;
        }
        if (target == actionTarget_) return;
        actionTarget_ = target;
        actionFrom_ = actionScale_;
        actionPhase_ = 0.0;
        const double dur = std::max(kMinActionGlideSec, std::abs(target - actionScale_) / kActionGlidePerSec);
        actionPhaseInc_ = 1.0 / (dur * hostFs_);
    }
    double actionScale() const { return actionScale_; }
    double actionScaleTarget() const { return actionTarget_; }
    int speakingFret(int s) const { return validString(s) ? art(s).speakingFret() : 0; }

    // Tremolo bridge (electric only; acoustic bridges are glued)
    void setTremoloType(TremoloType t) {
        trem_.type = isElectric_ ? t : TremoloType::Hardtail;
        if (trem_.type == TremoloType::Hardtail) {
            trem_.theta = trem_.omega = trem_.thetaApplied = 0.0;
            trem_.barTarget = trem_.barTorque = 0.0;
            for (int s = 0; s < kNumStrings; ++s) art(s).setTensionOffset(0.0);
        }
    }
    TremoloType tremoloType() const { return trem_.type; }
    // Whammy bar: positive = dive (semitones of pitch drop on the low E at equilibrium),
    // negative = pull-up (floating only). Smoothed over ~10 ms.
    void setWhammy(double diveSemitones) {
        if (trem_.type == TremoloType::Hardtail) { trem_.barTarget = 0.0; return; }
        const double T0 = stringParams_[0].tension;
        const double dT = T0 * (std::exp2(-std::clamp(diveSemitones, -3.0, 24.0) / 6.0) - 1.0);
        const double th = -dT / (trem_.kStr[0] * trem_.rS);
        trem_.barTarget = trem_.kTheta * th + ((trem_.type == TremoloType::Decked && th > 0.0) ? trem_.rS * trem_.preloadN : 0.0);
    }
    // Flick the bar: angular-velocity kick that rings the bridge at its natural frequency
    void flickTremolo(double strength01) {
        if (trem_.type == TremoloType::Hardtail) return;
        const double wn = std::sqrt(trem_.kTheta / trem_.inertia);
        trem_.omega += 3.0e-3 * std::clamp(strength01, 0.0, 1.0) * wn;
    }
    double tremoloAngle() const { return trem_.theta; }
    const TremoloBridge& tremolo() const { return trem_; }

    // Percussive tap on the top / body: raised-cosine force pulse on the bridge V channels,
    // applied inside the joint solve like the break-angle load (excites body + sympathetic strings)
    void bodyTap(BodyTapLocation loc, double vel01) {
        const double v = std::clamp(vel01, 0.0, 1.0);
        static constexpr double wBridge[kNumStrings] = {1.0 / 6, 1.0 / 6, 1.0 / 6, 1.0 / 6, 1.0 / 6, 1.0 / 6};
        static constexpr double wBass[kNumStrings] = {0.30, 0.25, 0.19, 0.13, 0.08, 0.05};
        static constexpr double wTreble[kNumStrings] = {0.05, 0.08, 0.13, 0.19, 0.25, 0.30};
        const double* w = (loc == BodyTapLocation::Bridge) ? wBridge : (loc == BodyTapLocation::LowerBout) ? wBass : wTreble;
        for (int s = 0; s < kNumStrings; ++s) tap_.w[s] = w[s];
        tap_.dur = (loc == BodyTapLocation::Golpe) ? 1.5e-3 : (loc == BodyTapLocation::Bridge) ? 2.5e-3 : 4.0e-3;
        tap_.amp = 5.0 + 20.0 * v;
        tap_.t = 0.0;
        tap_.active = true;
    }

    // Acoustic 3D virtual microphone placement (Perry coordinates: +x front, +y treble, +z neck)
    void setVirtualMics(Vec3 leftPos, Vec3 rightPos) {
        acousticBody_.setVirtualMics(leftPos, rightPos);
    }
    void setVirtualMicPreset(VirtualMicPreset preset) {
        acousticBody_.setVirtualMicPreset(preset);
    }
    VirtualMicPreset virtualMicPreset() const { return acousticBody_.micPreset(); }

    // Toggle acoustic in-plane horizontal dipole bridge coupling (Perry 2015; Wright Ch. 6.3.3).
    // Off by default (D&A Eq. 21b rigid-H 6x6 fast path); on enables 12x12 joint solve with
    // symmetric dipole energy sinks on T(2,1), T(1,2)_1, T(2,2), T(4,1), T(3,2).
    // The coupling gain glides 0 <-> 1 (smoothstep, kHBridgeGlideSec, updated every physics
    // step) so a ringing body is never reset and nothing clicks; allocation-free. The 6x6 path
    // returns once the gain is back at exactly 0. immediate = true snaps (setup, tests).
    static constexpr double kHBridgeGlideSec = 0.05;
    void setHorizontalBridgeCoupling(bool on, bool immediate = false) {
        if (isElectric_) return;
        horizontalBridgeCoupling_ = on;
        const double target = on ? 1.0 : 0.0;
        if (immediate) {
            hGainFrom_ = hGainTarget_ = target;
            hPhase_ = 1.0;
            applyHGain(target);
            return;
        }
        if (target == hGainTarget_) return;
        hGainTarget_ = target;
        hGainFrom_ = hGain_;
        hPhase_ = 0.0;
        hPhaseInc_ = 1.0 / (kHBridgeGlideSec * physFs_);
    }
    // Current in-plane coupling gain (0..1; mid-glide values while a toggle is fading)
    double horizontalBridgeGain() const { return hGain_; }
    bool horizontalBridgeCoupling() const { return horizontalBridgeCoupling_; }

    // Electric-specific controls
    void setPickupSelector(ElectricPath::PickupSelector sel) {
        electricPath_.setSelector(sel);
    }
    void setElectricKnobs(double volume01, double tone01) {
        electricPath_.setKnobs(volume01, tone01);
    }
    void setElectricCableCapPf(double pf) {
        electricPath_.setCableCapPf(pf);
    }
    void setElectricTrebleBleedPf(double pf) {
        electricPath_.setTrebleBleedPf(pf);
    }
    void setElectricAmpInputOhms(double ohms) {
        electricPath_.setAmpInputOhms(ohms);
    }
    void setElectricEddyLossOhms(double ohms) {
        electricPath_.setEddyLossOhms(ohms);
    }
    void setElectricPoleOffsetY(double meters) {
        electricPath_.setPoleOffsetY(meters);
    }
    void setNeckDeadSpotsEnabled(bool on) {
        neckDeadSpotsEnabled_ = isElectric_ && on;
        NeckMobilitySpec spec = neckDeadSpotsEnabled_ ? ElectricPath::makeNeckMobility(instrument_) : NeckMobilitySpec{};
        for (int s = 0; s < kNumStrings; ++s) modalStrings_[s].setNeckMobility(spec);
    }
    bool neckDeadSpotsEnabled() const { return neckDeadSpotsEnabled_; }

    // Advance one HOST sample (runs 2 internal 96 kHz physics steps + anti-aliased decimation)
    void stepHostSample(double& outL, double& outR) {
        if (actionScale_ != actionTarget_) advanceActionGlide();
        double filtL = 0.0, filtR = 0.0;
        for (int os = 0; os < 2; ++os) {
            double pL = 0.0, pR = 0.0;
            stepPhysicsTick(pL, pR);
            filtL = decimL_.filter(pL);
            filtR = decimR_.filter(pR);
        }
        outL = filtL * masterGain_;
        outR = filtR * masterGain_;
    }

    // Single internal coupled physics step (exposed for unit tests & diagnostics)
    //
    // String/body coupling follows the kinematic constraint of Debut & Antunes (2020) Eq. 21:
    // the saddle displacement of every string equals the body displacement at its contact point,
    // per polarization. The constraint forces F (12 channels) are solved jointly at step n:
    //   (blockdiag(A_s) + G_B) F = v_s^free - v_B^free - G_B f_break
    // where A_s is each string's exact 2x2 saddle mobility (incl. the SAV cross-polarization
    // term) and G_B the body mobility. No one-sample lag; the coupling does no net work.
    void stepPhysicsTick(double& outL, double& outR) {
        if (hGain_ != hGainTarget_) advanceHGlide();
        if (trem_.type != TremoloType::Hardtail) stepTremolo();
        std::array<double, kNumBridgeCh> vFreeS{};
        std::array<double, kNumStrings> deltaT{};
        double Ablk[kNumStrings][2][2]{};

        // 1. Prepare all 6 strings (free saddle velocities, 2x2 mobilities, tension fluctuation)
        for (int s = 0; s < kNumStrings; ++s) {
            if (solver_ == StringSolverType::ModalSav) {
                auto prep = modalStrings_[s].prepareStep();
                vFreeS[s] = prep.vFree[0];
                vFreeS[kNumStrings + s] = prep.vFree[1];
                for (int a = 0; a < 2; ++a) for (int b = 0; b < 2; ++b) Ablk[s][a][b] = prep.A[a][b];
                deltaT[s] = prep.deltaTension;
            } else {
                auto prep = fdtdStrings_[s].prepareStep();
                vFreeS[s] = prep.vFree[0];
                vFreeS[kNumStrings + s] = prep.vFree[1];
                for (int a = 0; a < 2; ++a) for (int b = 0; b < 2; ++b) Ablk[s][a][b] = prep.A[a][b];
                deltaT[s] = prep.deltaTension;
            }
        }

        // 2. Body/structure free bridge velocities & mobility matrix G_B
        std::array<double, kNumBridgeCh> vFreeB{};
        const auto& G = isElectric_ ? electricPath_.bridgeMobility() : acousticBody_.bridgeMobility();
        vFreeB = isElectric_ ? electricPath_.prepareFreeVelocities() : acousticBody_.prepareFreeVelocities();

        // 3. Saddle break-angle forcing Delta_T sin(psi) on the vertical body channel, PLUS
        //    longitudinal bridge-rocking torque force Delta_T * (h_saddle / w_bridge) on acoustic
        //    longitudinal-dipole modes (Carruth String Theory pp. 16-17). Both are gated by
        //    enableBreakAngle_ so disabling break-angle forcing preserves exact passivity (Test 10).
        std::array<double, kNumBridgeCh> fBreak{};
        double fRockTotal = 0.0;
        bool bodyLoad = false;
        if (enableBreakAngle_) {
            constexpr double kBridgeWidthM = 0.030; // ~30 mm classical/acoustic bridge depth
            for (int s = 0; s < kNumStrings; ++s) {
                fBreak[s] = deltaT[s] * std::sin(stringParams_[s].breakAngleRad);
                if (!isElectric_) {
                    fRockTotal += deltaT[s] * (stringParams_[s].saddleHeightM / kBridgeWidthM);
                }
            }
            bodyLoad = true;
        }
        // Percussive body tap: external open-loop load on the V channels (same path as fBreak)
        if (tap_.active) {
            const double dtPhys = 1.0 / physFs_;
            const double F = tap_.amp * 0.5 * (1.0 - std::cos(kTwoPi * std::min(1.0, tap_.t / tap_.dur)));
            for (int s = 0; s < kNumStrings; ++s) fBreak[s] += F * tap_.w[s];
            tap_.t += dtPhys;
            if (tap_.t >= tap_.dur) tap_.active = false;
            bodyLoad = true;
        }

        // 4. Joint SPD solve (12x12, or 6x6 when the body has no in-plane saddle mobility)
        std::array<double, kNumBridgeCh> rhs{};
        for (int i = 0; i < kNumBridgeCh; ++i) {
            double gf = 0.0;
            if (bodyLoad)
                for (int j = 0; j < kNumStrings; ++j) gf += G[i][j] * fBreak[j]; // fBreak is V-only
            rhs[i] = vFreeS[i] - vFreeB[i] - gf;
        }
        std::array<double, kNumBridgeCh> fCoup{};
        if (hRigid_) {
            // G has no H rows/columns: per string  b F_V + d F_H = rhs_H  gives F_H; the V forces
            // solve (G_VV + diag(a - b^2/d)) F_V = rhs_V - (b/d) rhs_H  (exact Schur complement).
            constexpr int n = kNumStrings;
            double Ared[n][n], Lr[n][n], invDr[n], rr[n], bOverD[n];
            for (int i = 0; i < n; ++i) {
                const double a = Ablk[i][0][0], b = Ablk[i][0][1], d = Ablk[i][1][1];
                bOverD[i] = b / d;
                for (int j = 0; j < n; ++j) Ared[i][j] = G[i][j];
                Ared[i][i] += a - b * bOverD[i];
                rr[i] = rhs[i] - bOverD[i] * rhs[n + i];
            }
            for (int i = 0; i < n; ++i) {
                for (int j = 0; j <= i; ++j) {
                    double sum = Ared[i][j];
                    for (int k = 0; k < j; ++k) sum -= Lr[i][k] * Lr[j][k];
                    if (i == j) { Lr[i][i] = std::sqrt(std::max(1e-300, sum)); invDr[i] = 1.0 / Lr[i][i]; }
                    else Lr[i][j] = sum * invDr[j];
                }
            }
            double y[n];
            for (int i = 0; i < n; ++i) {
                double sum = rr[i];
                for (int k = 0; k < i; ++k) sum -= Lr[i][k] * y[k];
                y[i] = sum * invDr[i];
            }
            for (int i = n - 1; i >= 0; --i) {
                double sum = y[i];
                for (int k = i + 1; k < n; ++k) sum -= Lr[k][i] * fCoup[k];
                fCoup[i] = sum * invDr[i];
            }
            for (int i = 0; i < n; ++i)
                fCoup[n + i] = (rhs[n + i] - Ablk[i][1][0] * fCoup[i]) / Ablk[i][1][1];
        } else {
            double Amat[kNumBridgeCh][kNumBridgeCh];
            for (int i = 0; i < kNumBridgeCh; ++i)
                for (int j = 0; j < kNumBridgeCh; ++j) Amat[i][j] = G[i][j];
            for (int s = 0; s < kNumStrings; ++s) {
                const int iv = s, ih = kNumStrings + s;
                Amat[iv][iv] += Ablk[s][0][0];
                Amat[iv][ih] += Ablk[s][0][1];
                Amat[ih][iv] += Ablk[s][1][0];
                Amat[ih][ih] += Ablk[s][1][1];
            }
            factorSPD12x12(Amat, choleskyL_);
            solveCholesky12x12(choleskyL_, rhs, fCoup);
        }

        // 5. Finish all 6 strings with the solved constraint forces
        for (int s = 0; s < kNumStrings; ++s) {
            if (solver_ == StringSolverType::ModalSav) {
                modalStrings_[s].finishStep(fCoup[s], fCoup[kNumStrings + s]);
            } else {
                fdtdStrings_[s].finishStep(fCoup[s], fCoup[kNumStrings + s]);
            }
        }

        std::array<double, kNumBridgeCh> fBody = fCoup;
        for (int i = 0; i < kNumBridgeCh; ++i) fBody[i] += fBreak[i];
        lastBridgeForce_ = fCoup;

        // 6. Advance output path
        if (!isElectric_) {
            acousticBody_.finishStep(fBody, fRockTotal, outL, outR);
        } else {
            electricPath_.finishBridgeStep(fBody);
            double vEmfTotal = 0.0;
            const auto mix = electricPath_.pickupMixWeights();
            for (int puIdx = 0; puIdx < 3; ++puIdx) {
                if (mix[puIdx] <= 1e-6) continue;
                const auto& pu = electricPath_.pickup(puIdx);
                for (int s = 0; s < kNumStrings; ++s) {
                    double yV = 0.0, vV = 0.0, yH = 0.0, vH = 0.0;
                    if (solver_ == StringSolverType::ModalSav) {
                        const auto& w = modalPickupWeights_[puIdx][s];
                        modalStrings_[s].weightedDispAndVel(0, w, yV, vV);
                        modalStrings_[s].weightedDispAndVel(1, w, yH, vH);
                    } else {
                        // 3-point Gaussian aperture sampling on FDTD grid
                        double xPu = pu.posNorm * stringParams_[s].length;
                        double d = 0.5 * pu.humbuckerSpacing;
                        auto sampleCoil = [&](double xc) {
                            double sig = pu.apertureW / 2.355;
                            double yv = 0.5 * fdtdStrings_[s].displacementAt(0, xc)
                                      + 0.25 * fdtdStrings_[s].displacementAt(0, xc - sig)
                                      + 0.25 * fdtdStrings_[s].displacementAt(0, xc + sig);
                            double vv = 0.5 * fdtdStrings_[s].velocityAt(0, xc)
                                      + 0.25 * fdtdStrings_[s].velocityAt(0, xc - sig)
                                      + 0.25 * fdtdStrings_[s].velocityAt(0, xc + sig);
                            double yh = 0.5 * fdtdStrings_[s].displacementAt(1, xc)
                                      + 0.25 * fdtdStrings_[s].displacementAt(1, xc - sig)
                                      + 0.25 * fdtdStrings_[s].displacementAt(1, xc + sig);
                            double vh = 0.5 * fdtdStrings_[s].velocityAt(1, xc)
                                      + 0.25 * fdtdStrings_[s].velocityAt(1, xc - sig)
                                      + 0.25 * fdtdStrings_[s].velocityAt(1, xc + sig);
                            yV += yv; vV += vv; yH += yh; vH += vh;
                        };
                        if (d > 1e-4) {
                            sampleCoil(xPu - d);
                            sampleCoil(xPu + d);
                            yV *= 0.5; vV *= 0.5; yH *= 0.5; vH *= 0.5;
                        } else {
                            sampleCoil(xPu);
                        }
                    }
                    // Ferromagnetic string core area scaling (wound strings have slightly stronger magnetic signature)
                    double magScale = 0.75 + 0.50 * (stringParams_[s].coreRadius / 0.216e-3);
                    // Bent string / static pole misalignment: lateral offset across the pole row
                    const auto& a = art(s);
                    const double xPu = pu.posNorm * stringParams_[s].length;
                    const double yB = ((a.lateralDisplacement() > 0.0) ? a.lateralOffsetAt(xPu) : 0.0) + pu.poleOffsetY;
                    const double vB = a.lateralOffsetVelAt(xPu);
                    if (yB != 0.0 || vB != 0.0) {
                        // The offset only changes at control rate: re-evaluate the pole-row profile on change
                        LatCache& lc = latCache_[puIdx][s];
                        if (yB != lc.y) {
                            lc.y = yB;
                            lc.w = ElectricPath::lateralWeight(pu, yB, lc.dw);
                        }
                        vEmfTotal += mix[puIdx] * ElectricPath::computeStringEmfBent(pu, yV, vV, yH, vH, lc.w, lc.dw, vB, magScale);
                    } else {
                        vEmfTotal += mix[puIdx] * ElectricPath::computeStringEmf(pu, yV, vV, yH, vH, magScale);
                    }
                }
            }
            double vOut = electricPath_.processCircuitSample(vEmfTotal);
            outL = vOut;
            outR = vOut;
        }
    }

    const AcousticBody& acousticBody() const { return acousticBody_; }
    const ElectricPath& electricPath() const { return electricPath_; }
    const std::array<StringParams, kNumStrings>& stringParams() const { return stringParams_; }
    double stringEnergy(int s) const {
        if (s < 0 || s >= kNumStrings) return 0.0;
        return (solver_ == StringSolverType::ModalSav)
            ? modalStrings_[s].computeDiscreteEnergy()
            : fdtdStrings_[s].computeDiscreteEnergy();
    }
    // Total mechanical energy of strings + body (for passivity verification)
    double totalMechanicalEnergy() const {
        double e = 0.0;
        for (int s = 0; s < kNumStrings; ++s) e += stringEnergy(s);
        e += isElectric_ ? electricPath_.mechanicalEnergy() : acousticBody_.mechanicalEnergy();
        return e;
    }
    // Per-string solver access (diagnostics and tests: contact energy, damping version, probes)
    const ModalSavString& modalString(int s) const { return modalStrings_[std::clamp(s, 0, kNumStrings - 1)]; }
    const FdtdSavString& fdtdString(int s) const { return fdtdStrings_[std::clamp(s, 0, kNumStrings - 1)]; }
    void setBreakAngleForcing(bool on) { enableBreakAngle_ = on; }
    double bridgeForce(int ch) const { return lastBridgeForce_[std::clamp(ch, 0, kNumBridgeCh - 1)]; }
    bool isElectric() const { return isElectric_; }
    InstrumentType instrument() const { return instrument_; }
    StringSolverType solver() const { return solver_; }

private:
    struct BodyTap {
        bool active = false;
        double t = 0.0, dur = 2.5e-3, amp = 0.0;
        double w[kNumStrings]{};
    };

    // Tremolo bridge ODE (semi-implicit Euler at the physics rate; w_n ~ 170 rad/s << fs) and
    // gated per-string tension offsets (a tension refresh only when the change is audible)
    void stepTremolo() {
        TremoloBridge& b = trem_;
        const double dt = 1.0 / physFs_;
        b.barTorque += (dt / 0.010) * (b.barTarget - b.barTorque);
        double sumBend = 0.0;
        for (int s = 0; s < kNumStrings; ++s) sumBend += art(s).bendTensionIncrement();
        double tau = b.rS * sumBend + b.barTorque;
        const bool decked = (b.type == TremoloType::Decked);
        if (decked) tau -= b.rS * b.preloadN;  // spring preload holds the plate on the body
        if (decked && b.theta <= 0.0 && b.omega <= 0.0 && tau <= 0.0) {
            b.theta = 0.0; b.omega = 0.0;       // resting on the body: no motion
        } else {
            b.omega += dt * (tau - b.kTheta * b.theta - b.cTheta * b.omega) / b.inertia;
            b.theta += dt * b.omega;
            if (decked && b.theta < 0.0) { b.theta = 0.0; b.omega = 0.0; } // inelastic landing
        }
        // Gate: re-tension the strings when the largest per-string change exceeds 2 mN
        double kMax = 0.0;
        for (int s = 0; s < kNumStrings; ++s) kMax = std::max(kMax, b.kStr[s]);
        const double dTmax = kMax * b.rS * std::abs(b.theta - b.thetaApplied);
        if (dTmax > 2.0e-3 || (b.theta == 0.0 && b.thetaApplied != 0.0)) {
            b.thetaApplied = b.theta;
            for (int s = 0; s < kNumStrings; ++s) art(s).setTensionOffset(-b.kStr[s] * b.rS * b.theta);
        }
    }

    void advanceHGlide() {
        hPhase_ = std::min(1.0, hPhase_ + hPhaseInc_);
        const double w = hPhase_ * hPhase_ * (3.0 - 2.0 * hPhase_); // smoothstep
        applyHGain(hPhase_ >= 1.0 ? hGainTarget_ : hGainFrom_ + (hGainTarget_ - hGainFrom_) * w);
    }
    void applyHGain(double g) {
        hGain_ = g;
        acousticBody_.setHorizontalCouplingGain(g);
        hRigid_ = (g == 0.0); // the acoustic G_B has H rows exactly when the gain is nonzero
    }

    void updateHRigidFlag() {
        const auto& G = isElectric_ ? electricPath_.bridgeMobility() : acousticBody_.bridgeMobility();
        hRigid_ = true;
        for (int i = kNumStrings; i < kNumBridgeCh; ++i)
            for (int j = 0; j < kNumBridgeCh; ++j)
                if (G[i][j] != 0.0 || G[j][i] != 0.0) hRigid_ = false;
    }

    void advanceActionGlide() {
        actionPhase_ = std::min(1.0, actionPhase_ + actionPhaseInc_);
        const double w = actionPhase_ * actionPhase_ * (3.0 - 2.0 * actionPhase_); // smoothstep
        const bool done = actionPhase_ >= 1.0;
        applyActionScale(done ? actionTarget_ : actionFrom_ + (actionTarget_ - actionFrom_) * w, done);
    }
    // Mid-glide only the running solver is refreshed (per sample); the other one is brought in
    // line once the glide ends (or on a snap).
    void applyActionScale(double scale, bool allSolvers = true) {
        actionScale_ = scale;
        const bool modal = allSolvers || solver_ == StringSolverType::ModalSav;
        const bool fdtd = allSolvers || solver_ == StringSolverType::FdtdSav;
        for (int s = 0; s < kNumStrings; ++s) {
            const double nut = baseNutAction_[s] * scale, a12 = baseAction12_[s] * scale;
            stringParams_[s].nutAction = nut;
            stringParams_[s].actionAt12th = a12;
            if (modal) modalStrings_[s].setActionHeights(nut, a12);
            if (fdtd) fdtdStrings_[s].setActionHeights(nut, a12);
        }
    }

    void rebuildPickupWeights() {
        for (int puIdx = 0; puIdx < 3; ++puIdx) {
            const auto& pu = electricPath_.pickup(puIdx);
            for (int s = 0; s < kNumStrings; ++s) {
                double xPu = pu.posNorm * stringParams_[s].length;
                modalPickupWeights_[puIdx][s] =
                    modalStrings_[s].buildPickupWeights(xPu, pu.apertureW, pu.humbuckerSpacing);
            }
        }
    }

    // 12x12 SPD Cholesky L L^T = A (refactored every step: string mobilities vary with the SAV state)
    void factorSPD12x12(const double A[kNumBridgeCh][kNumBridgeCh],
                        double L[kNumBridgeCh][kNumBridgeCh]) {
        for (int i = 0; i < kNumBridgeCh; ++i) {
            for (int j = 0; j <= i; ++j) {
                double sum = A[i][j];
                for (int k = 0; k < j; ++k) sum -= L[i][k] * L[j][k];
                if (i == j) {
                    L[i][i] = std::sqrt(std::max(1e-300, sum));
                    invDiag12_[i] = 1.0 / L[i][i];
                } else {
                    L[i][j] = sum * invDiag12_[j];
                }
            }
        }
    }

    void solveCholesky12x12(const double L[kNumBridgeCh][kNumBridgeCh],
                                   const std::array<double, kNumBridgeCh>& b,
                                   std::array<double, kNumBridgeCh>& x) {
        double y[kNumBridgeCh]{};
        for (int i = 0; i < kNumBridgeCh; ++i) {
            double sum = b[i];
            for (int k = 0; k < i; ++k) sum -= L[i][k] * y[k];
            y[i] = sum * invDiag12_[i];
        }
        for (int i = kNumBridgeCh - 1; i >= 0; --i) {
            double sum = y[i];
            for (int k = i + 1; k < kNumBridgeCh; ++k) sum -= L[k][i] * x[k];
            x[i] = sum * invDiag12_[i];
        }
    }

    double choleskyL_[kNumBridgeCh][kNumBridgeCh]{};
    double invDiag12_[kNumBridgeCh]{};
    bool hRigid_ = true;
    bool horizontalBridgeCoupling_ = false;
    double hGain_ = 0.0, hGainFrom_ = 0.0, hGainTarget_ = 0.0;
    double hPhase_ = 1.0, hPhaseInc_ = 0.0;
    bool neckDeadSpotsEnabled_ = false;
    std::array<double, kNumBridgeCh> lastBridgeForce_{};
    bool enableBreakAngle_ = true;
    struct LatCache { double y = 0.0, w = 1.0, dw = 0.0; };
    LatCache latCache_[3][kNumStrings]{};   // pole-row lateral weight per (pickup, string)
    double instrumentRadius_ = 0.0;
    double baseNutAction_[kNumStrings]{}, baseAction12_[kNumStrings]{}; // preset action (m)
    double actionScale_ = 1.0, actionTarget_ = 1.0, actionFrom_ = 1.0;
    double actionPhase_ = 1.0, actionPhaseInc_ = 0.0;
    TremoloBridge trem_{};
    BodyTap tap_{};

    InstrumentType instrument_ = InstrumentType::ClassicalSpruce;
    StringSolverType solver_ = StringSolverType::ModalSav;
    bool isElectric_ = false;
    double hostFs_ = 48000.0;
    double physFs_ = 96000.0;
    double masterGain_ = 1.0;

    std::array<StringParams, kNumStrings> stringParams_{};
    std::array<FdtdSavString, kNumStrings> fdtdStrings_{};
    std::array<ModalSavString, kNumStrings> modalStrings_{};

    AcousticBody acousticBody_{};
    ElectricPath electricPath_{};
    std::array<std::array<std::vector<double>, kNumStrings>, 3> modalPickupWeights_{};

    Decimator2x decimL_{}, decimR_{};
};

} // namespace pg
