#pragma once

#include "acoustic_body.h"
#include "electric_path.h"
#include "fdtd_sav_string.h"
#include "guitar_types.h"
#include "modal_sav_string.h"
#include "partitioned_convolver.h"
#include "pluck_exciter.h"
#include "string_vis.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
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
// What the acoustic output is (roadmap 2.1a): the modal multipole radiation, or the "piezo"
// bridge load through a user mic/piezo transfer filter. The IR output REPLACES the modal
// radiation (never summed: the bridge load already carries the body's reaction).
enum class BodyOutputMode { Modal = 0, PiezoIr = 1 };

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
    double kStr[kMaxStrings]{};// EA / L_tot per string (N/m)
    int nStr = kStdStrings;
    double kTheta = 0.0, cTheta = 0.0;
    double theta = 0.0, omega = 0.0, thetaApplied = 0.0;
    double barTorque = 0.0, barTarget = 0.0; // whammy torque (one-pole smoothed)

    void init(const std::array<StringParams, kMaxStrings>& sp, int numStrings) {
        nStr = numStrings;
        double sumK = 0.0;
        for (int s = 0; s < nStr; ++s) {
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

// Coupled physical guitar engine (shared core + dual output paths) for 4..12 physical strings.
// The player-facing API addresses COURSES (a 12-string pairs two strings per course; every other
// instrument has one string per course, so course == string); diagnostics address the physical
// strings (modalString, stringEnergy, bridgeForce).
class GuitarEngine {
public:
    static constexpr int kMaxBridgeCh = kMaxStrings * 2;
    // 6-entry tuning (low string first), for the classic 6-string presets
    void init(InstrumentType instrument, double hostSampleRate, StringSolverType solver,
              const std::array<int, kStdStrings>* tuning6) {
        std::array<int, kMaxStrings> t{};
        if (tuning6) for (int s = 0; s < kStdStrings; ++s) t[s] = (*tuning6)[s];
        init(instrument, hostSampleRate, solver, tuning6 ? &t : static_cast<const std::array<int, kMaxStrings>*>(nullptr));
    }
    // Delay of the second string of a 12-string course behind the first (the pick crossing the
    // ~2 mm pair spacing): the octave string speaks first on a downstroke, the main one on an upstroke
    static constexpr double kCourseStrumDelaySec = 1.2e-3;

    // tuning (optional): open MIDI note per course, low course first (<= 0 keeps the standard note). Each string is retuned by at
    // most -7..+4 semitones from the instrument's standard set (tension recalibrated, same gauges).
    void init(InstrumentType instrument,
              double hostSampleRate = 48000.0,
              StringSolverType solver = StringSolverType::ModalSav,
              const std::array<int, kMaxStrings>* tuning = nullptr) {
        instrument_ = instrument;
        hostFs_ = hostSampleRate;
        physFs_ = 2.0 * hostSampleRate;
        solver_ = solver;

        // 1. Select calibrated physical string set and course layout
        layout_ = makeStringLayout(instrument);
        nStr_ = layout_.numStrings;
        nCh_ = 2 * nStr_;
        nCourses_ = layout_.numCourses;
        stringParams_ = layout_.strings;
        applyBuildToStrings();
        isElectric_ = isElectricInstrument(instrument);
        fretless_ = false;

        // Per-course retuning (open notes per course, low course first): both strings of a
        // course move by the same interval, each clamped to -7..+4 semitones
        if (tuning) {
            for (int c = 0; c < nCourses_; ++c) {
                if ((*tuning)[c] <= 0) continue; // 0 = keep the standard note
                const int open = stringParams_[layout_.course[c][0]].midiNoteOpen;
                const int target = std::clamp((*tuning)[c], open - 7, open + 4);
                if (target == open) continue;
                for (int j = 0; j < layout_.courseSize[c]; ++j) {
                    auto& sp = stringParams_[layout_.course[c][j]];
                    // a paired course keeps its detune; a single string lands exactly on the note
                    const double ratio = (layout_.courseSize[c] > 1) ? sp.f0 / midiToHz(sp.midiNoteOpen) : 1.0;
                    sp.midiNoteOpen += target - open;
                    sp.f0 = (ratio == 1.0) ? midiToHz(sp.midiNoteOpen) : midiToHz(sp.midiNoteOpen) * ratio;
                    sp.calibrate();
                }
            }
        }
        for (int s = 0; s < nStr_; ++s) magWeight_[s] = stringParams_[s].magneticWeight();
        instrumentRadius_ = stringParams_[0].fretboardRadius;
        for (int s = 0; s < kMaxStrings; ++s) pendingPluck_[s] = PendingPluck{};
        anyPending_ = false;
        for (int s = 0; s < nStr_; ++s) {
            baseNutAction_[s] = stringParams_[s].nutAction;
            baseAction12_[s] = stringParams_[s].actionAt12th;
        }
        actionScale_ = actionTarget_ = actionFrom_ = 1.0;
        fresh_ = true;
        knobsMoving_ = false;
        actionPhase_ = 1.0;
        for (auto& row : latCache_) for (auto& c : row) c = LatCache{};

        // 2. Initialize the strings (with rigidBridge = false for the joint 2n x 2n bridge solve!)
        for (int s = 0; s < nStr_; ++s) {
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
            // The body radiates up to ~11 kHz, so steel acoustic strings carry modes that far
            // (a pickup and its cable are already > 20 dB down at 10 kHz)
            if (!isElectric_ && !stringParams_[s].isNylon) mcfg.maxFreqHz = 12500.0;
            modalStrings_[s].init(stringParams_[s], physFs_, mcfg);
        }

        // 3. Initialize active output path (Path A Acoustic or Path B Electric)
        horizontalBridgeCoupling_ = false;
        hGain_ = hGainFrom_ = hGainTarget_ = 0.0;
        hPhase_ = 1.0;
        if (!isElectric_) {
            // Standard 6-string layouts use the measured saddle points as they are
            acousticBody_.init(instrument, physFs_, false, nStr_,
                               (nStr_ == kStdStrings && nCourses_ == kStdStrings) ? nullptr : layout_.bridgePos.data());
            neckDeadSpotsEnabled_ = false;
        } else {
            electricPath_.init(instrument, physFs_, nStr_);
            if (build_.any()) electricPath_.applyBuild(build_);
            rebuildPickupWeights();
            neckDeadSpotsEnabled_ = true;
            const auto neckSpec = ElectricPath::makeNeckMobility(instrument);
            for (int s = 0; s < nStr_; ++s) modalStrings_[s].setNeckMobility(neckSpec);
        }

        // 4. Rigid in-plane saddle (D&A Eq. 21b) <=> the body mobility has no H rows/columns.
        //    Then the H constraint forces decouple per string and the joint solve reduces to 6x6.
        updateHRigidFlag();

        // 5. Initialize anti-aliasing 2x decimators
        decimL_.init(physFs_);
        decimR_.init(physFs_);
        decimP_.init(physFs_);
        piezoPhys_ = 0.0;
        irMix_ = (bodyOutput_ == BodyOutputMode::PiezoIr && !isElectric_) ? 1.0 : 0.0;
        irSlot_.resetState();
        masterGain_ = isElectric_ ? (isBassInstrument(instrument) ? kBassOutputGain : kElectricOutputGain) : 0.85;

        // 6. Tremolo bridge (hardtail by default) and body-tap state
        trem_ = TremoloBridge{};
        trem_.init(stringParams_, nStr_);
        tap_ = BodyTap{};
    }

    void reset() {
        for (int s = 0; s < kMaxStrings; ++s) pendingPluck_[s] = PendingPluck{};
        anyPending_ = false;
        for (int s = 0; s < nStr_; ++s) {
            fdtdStrings_[s].resetState();
            modalStrings_[s].resetState();
        }
        acousticBody_.reset();
        electricPath_.reset();
        decimL_.reset();
        decimR_.reset();
        decimP_.reset();
        piezoPhys_ = 0.0;
        irSlot_.resetState();
        const TremoloType tt = trem_.type;
        trem_.init(stringParams_, nStr_);
        trem_.type = tt;
        tap_ = BodyTap{};
    }

    // ---- layout
    int numStrings() const { return nStr_; }     // physical strings
    int numCourses() const { return nCourses_; } // player-facing courses (== strings except 12-string)
    int courseSize(int c) const { return validString(c) ? layout_.courseSize[c] : 0; }
    // Physical string j of course c (j = 0: the course's fundamental string)
    int courseString(int c, int j = 0) const {
        return validString(c) ? layout_.course[c][std::clamp(j, 0, layout_.courseSize[c] - 1)] : 0;
    }
    // The fundamental string of course c (open note, gauge, scale) for the performance layer / tabs
    const StringParams& courseParams(int c) const { return stringParams_[courseString(std::clamp(c, 0, nCourses_ - 1))]; }
    const StringLayout& stringLayout() const { return layout_; }

    // String controls (course index; a 12-string course applies to both of its strings)
    void setFret(int c, int fret, double press01 = 1.0) {
        if (!validString(c)) return;
        for (int j = 0; j < layout_.courseSize[c]; ++j) {
            const int s = layout_.course[c][j];
            if (solver_ == StringSolverType::ModalSav)
                modalStrings_[s].setFret(fret, press01);
            else
                fdtdStrings_[s].setFret(fret, press01);
        }
    }

    void setBendSemitones(int c, double semitones) {
        if (!validString(c)) return;
        for (int j = 0; j < layout_.courseSize[c]; ++j) {
            const int s = layout_.course[c][j];
            if (solver_ == StringSolverType::ModalSav)
                modalStrings_[s].setBendSemitones(semitones);
            else
                fdtdStrings_[s].setBendSemitones(semitones);
        }
    }

    void setPalmMute(int c, double mute01) {
        if (!validString(c)) return;
        for (int j = 0; j < layout_.courseSize[c]; ++j) {
            const int s = layout_.course[c][j];
            if (solver_ == StringSolverType::ModalSav)
                modalStrings_[s].setPalmMute(mute01);
            else
                fdtdStrings_[s].setPalmMute(mute01);
        }
    }

    void setAllPalmMute(double mute01) {
        for (int c = 0; c < nCourses_; ++c) setPalmMute(c, mute01);
    }

    // Pluck course c. On a 12-string the pick crosses both strings of the pair: the bass-side
    // (octave) string first on a downstroke, the other kCourseStrumDelaySec later (reverse on an
    // upstroke). The delayed pluck is queued per string and fired from the physics loop.
    void pluckString(int c, const PluckEvent& event) {
        if (!validString(c)) return;
        PluckEvent ev = (humanize_ > 0.0) ? humanized(event) : event;
        if (touch_ != 0.5 && std::cos(ev.angleRad) < 0.95) { // slap / pop keep their own force
            ev.forceN *= std::exp2(1.1 * (touch_ - 0.5));
            ev.releaseSec *= std::exp2(-2.4 * (touch_ - 0.5));
        }
        if (layout_.courseSize[c] == 1) { pluckPhysical(layout_.course[c][0], ev); return; }
        const int a = std::min(layout_.course[c][0], layout_.course[c][1]);
        const int b = std::max(layout_.course[c][0], layout_.course[c][1]);
        const int first = ev.downstroke ? a : b, second = ev.downstroke ? b : a;
        pluckPhysical(first, ev);
        PendingPluck& pp = pendingPluck_[second];
        pp.ev = ev;
        pp.ticks = std::max(1, static_cast<int>(std::lround(kCourseStrumDelaySec * physFs_)));
        anyPending_ = true;
    }

    // Small natural spread of each stroke (0 = every pluck identical, 1 = loose playing):
    // where the pick lands, how hard and at what angle it pulls, how fast the string slips off.
    void setHumanize(double amount01) { humanize_ = std::clamp(amount01, 0.0, 1.0); }
    double humanize() const { return humanize_; }

    // Overall picking touch, on top of the velocity of each note: 0 = soft (the string rolls off the
    // pick: rounder attack), 0.5 = as the pluck presets have it, 1 = firm (snappier attack).
    // Mostly the release time and only a little the force, so the level barely moves.
    void setTouch(double amount01) { touch_ = std::clamp(amount01, 0.0, 1.0); }
    double touch() const { return touch_; }

    // ------------------------------------------------------------------ expressive techniques
    // Gesture layer of the active solver for course c's fundamental string (queries; the setters
    // below fan out to every string of the course)
    StringArticulation& art(int c) { return physArt(courseString(std::clamp(c, 0, nCourses_ - 1))); }
    const StringArticulation& art(int c) const { return physArt(courseString(std::clamp(c, 0, nCourses_ - 1))); }
    // Gesture layer of physical string s
    StringArticulation& physArt(int s) {
        s = std::clamp(s, 0, nStr_ - 1);
        return (solver_ == StringSolverType::ModalSav) ? modalStrings_[s].articulation()
                                                       : fdtdStrings_[s].articulation();
    }
    const StringArticulation& physArt(int s) const {
        s = std::clamp(s, 0, nStr_ - 1);
        return (solver_ == StringSolverType::ModalSav) ? modalStrings_[s].articulation()
                                                       : fdtdStrings_[s].articulation();
    }
    bool validString(int c) const { return c >= 0 && c < nCourses_; }
    // Apply fn(articulation) to every string of course c
    template <class Fn> void forCourse(int c, Fn&& fn) {
        if (!validString(c)) return;
        for (int j = 0; j < layout_.courseSize[c]; ++j) fn(physArt(layout_.course[c][j]));
    }

    void hammerOn(int c, int fret, double vel01) { forCourse(c, [&](StringArticulation& a) { a.hammerOn(fret, vel01, false); }); }
    void tap(int c, int fret, double vel01) { forCourse(c, [&](StringArticulation& a) { a.hammerOn(fret, vel01, true); }); }
    void pullOff(int c, int fretLow, double vel01) { forCourse(c, [&](StringArticulation& a) { a.pullOff(fretLow, vel01); }); }
    void slideTo(int c, int fret, double durationSec) { forCourse(c, [&](StringArticulation& a) { a.slideTo(fret, durationSec); }); }
    void setBottleneck(int c, bool on, double fretPos, double pressure01 = 1.0,
                       SlideMaterial mat = SlideMaterial::Glass) {
        forCourse(c, [&](StringArticulation& a) { a.setBottleneck(on, fretPos, pressure01, mat); });
    }
    void glideBottleneck(int c, double toFretPos, double durationSec) {
        forCourse(c, [&](StringArticulation& a) { a.glideBottleneck(toFretPos, durationSec); });
    }
    void playHarmonic(int c, HarmonicType type, int q, double vel01, PluckStyle style, double nodeOffsetM = 0.0) {
        forCourse(c, [&](StringArticulation& a) { a.playHarmonic(type, q, vel01, style, nodeOffsetM); });
    }
    void setLeftHandMute(int c, double amount01, double xHand = -1.0) {
        forCourse(c, [&](StringArticulation& a) { a.setLeftHandMute(amount01, xHand); });
    }
    void setPalmDistance(double meters) { for (int s = 0; s < nStr_; ++s) physArt(s).setPalmDistance(meters); }
    void setVibrato(int c, double depthSemitones, double rateHz, VibratoMode mode = VibratoMode::Auto) {
        forCourse(c, [&](StringArticulation& a) { a.setVibrato(depthSemitones, rateHz, mode); });
    }
    void setPressurePull(int c, double amount01) { forCourse(c, [&](StringArticulation& a) { a.setPressurePull(amount01); }); }
    void setSqueakLevel(double level01) { for (int s = 0; s < nStr_; ++s) physArt(s).setSqueakLevel(level01); }
    void setFretboardRadius(double radiusM) {
        for (int s = 0; s < nStr_; ++s) { stringParams_[s].fretboardRadius = radiusM; physArt(s).setFretboardRadius(radiusM); }
    }
    // Fretless board (roadmap 2.2): no fret crowns; notes are stopped by the fingertip pressing the
    // string onto the board (a soft, lossy dual-anchor stop), so slides are continuous. Both
    // solvers switch together; allocation-free (safe from the audio thread).
    void setFretless(bool on) {
        if (on == fretless_) return;
        fretless_ = on;
        for (int s = 0; s < nStr_; ++s) {
            stringParams_[s].fretless = on;
            modalStrings_[s].setFretless(on);
            fdtdStrings_[s].setFretless(on);
        }
    }
    bool fretless() const { return fretless_; }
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
            for (int s = 0; s < nStr_; ++s) physArt(s).setTensionOffset(0.0);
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
        static constexpr double wBridge[kStdStrings] = {1.0 / 6, 1.0 / 6, 1.0 / 6, 1.0 / 6, 1.0 / 6, 1.0 / 6};
        static constexpr double wBass[kStdStrings] = {0.30, 0.25, 0.19, 0.13, 0.08, 0.05};
        static constexpr double wTreble[kStdStrings] = {0.05, 0.08, 0.13, 0.19, 0.25, 0.30};
        const double* w = (loc == BodyTapLocation::Bridge) ? wBridge : (loc == BodyTapLocation::LowerBout) ? wBass : wTreble;
        if (nStr_ == kStdStrings && nCourses_ == kStdStrings) {
            for (int s = 0; s < kStdStrings; ++s) tap_.w[s] = w[s];
        } else {
            // Other layouts: the 6-point weights sampled at each saddle, renormalised to the same total
            double sum = 0.0;
            for (int s = 0; s < nStr_; ++s) {
                const double p = std::clamp(layout_.bridgePos[s], 0.0, kStdStrings - 1.0);
                const int i0 = std::min(static_cast<int>(p), kStdStrings - 2);
                const double t = p - i0;
                tap_.w[s] = (1.0 - t) * w[i0] + t * w[i0 + 1];
                sum += tap_.w[s];
            }
            for (int s = 0; s < nStr_; ++s) tap_.w[s] /= sum;
        }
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
    // Volume / tone pots. While playing they turn over ~30 ms (no zipper noise); before the first
    // sample after init they are set at once.
    void setElectricKnobs(double volume01, double tone01) {
        volTarget_ = std::clamp(volume01, 0.0, 1.0);
        toneTarget_ = std::clamp(tone01, 0.0, 1.0);
        if (fresh_) { volNow_ = volTarget_; toneNow_ = toneTarget_; electricPath_.setKnobs(volNow_, toneNow_); }
        else knobsMoving_ = true;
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
        for (int s = 0; s < nStr_; ++s) modalStrings_[s].setNeckMobility(spec);
    }
    bool neckDeadSpotsEnabled() const { return neckDeadSpotsEnabled_; }

    // ---- Acoustic output: modal radiation or user mic/piezo transfer filter (roadmap 2.1a)
    // Audio-thread safe; the switch crossfades over kIrMixSec. Electric instruments ignore it.
    static constexpr double kIrMixSec = 0.03;
    void setBodyOutputMode(BodyOutputMode m) { bodyOutput_ = m; }
    // Deep build overrides (roadmap 2.4); take effect at the next init()
    void setBuildOverrides(const BuildOverrides& b) { build_ = b; }
    const BuildOverrides& buildOverrides() const { return build_; }
    BodyOutputMode bodyOutputMode() const { return bodyOutput_; }
    // Main thread only (allocates): load / clear the IR, re-prepare it for this host rate.
    bool loadBodyIr(const std::string& path, std::string* err = nullptr, const IrPrepOptions& opt = {}) {
        return irSlot_.loadWav(path, hostFs_, opt, err);
    }
    void clearBodyIr() { irSlot_.clear(); }
    bool prepareBodyIrForRate() { return irSlot_.prepareForRate(hostFs_); }
    BodyIrSlot& bodyIrSlot() { return irSlot_; }
    const BodyIrSlot& bodyIrSlot() const { return irSlot_; }
    // Current modal -> IR crossfade position (0 = modal, 1 = IR)
    double bodyIrMix() const { return irMix_; }
    // Last host-rate piezo signal (total vertical saddle load, N) fed to the IR
    double lastPiezoForce() const { return lastPiezoHost_; }
    // Last host-rate voltage at the guitar's output jack (V, electric only): the raw line signal
    double lastJackVolts() const { return lastJackHost_; }
    // Scale from the piezo force (N) to the engine's acoustic output units for a unit-energy IR
    static constexpr double kPiezoToOutput = 60.0; // unit-energy delta IR ~ modal level (test_dsp D6)

    // Advance one HOST sample (runs 2 internal 96 kHz physics steps + anti-aliased decimation)
    void stepHostSample(double& outL, double& outR) {
        if (actionScale_ != actionTarget_) advanceActionGlide();
        fresh_ = false;
        if (knobsMoving_ && (++knobTick_ & 15) == 0) advanceKnobs();
        double filtL = 0.0, filtR = 0.0, filtP = 0.0;
        for (int os = 0; os < 2; ++os) {
            double pL = 0.0, pR = 0.0;
            stepPhysicsTick(pL, pR);
            filtL = decimL_.filter(pL);
            filtR = decimR_.filter(pR);
            filtP = decimP_.filter(piezoPhys_);
        }
        lastPiezoHost_ = filtP;
        lastJackHost_ = isElectric_ ? filtL : 0.0;
        outL = filtL * masterGain_;
        outR = filtR * masterGain_;
        if (!isElectric_ && (bodyOutput_ == BodyOutputMode::PiezoIr || irMix_ > 0.0)) mixBodyIr(filtP, outL, outR);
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
        if (anyPending_) firePendingPlucks();
        const int nS = nStr_, nC = nCh_;
        std::array<double, kMaxBridgeCh> vFreeS{};
        std::array<double, kMaxStrings> deltaT{};
        double Ablk[kMaxStrings][2][2]{};

        // 1. Prepare all strings (free saddle velocities, 2x2 mobilities, tension fluctuation)
        for (int s = 0; s < nS; ++s) {
            if (solver_ == StringSolverType::ModalSav) {
                auto prep = modalStrings_[s].prepareStep();
                vFreeS[s] = prep.vFree[0];
                vFreeS[nS + s] = prep.vFree[1];
                for (int a = 0; a < 2; ++a) for (int b = 0; b < 2; ++b) Ablk[s][a][b] = prep.A[a][b];
                deltaT[s] = prep.deltaTension;
            } else {
                auto prep = fdtdStrings_[s].prepareStep();
                vFreeS[s] = prep.vFree[0];
                vFreeS[nS + s] = prep.vFree[1];
                for (int a = 0; a < 2; ++a) for (int b = 0; b < 2; ++b) Ablk[s][a][b] = prep.A[a][b];
                deltaT[s] = prep.deltaTension;
            }
        }

        // 2. Body/structure free bridge velocities & mobility matrix G_B
        std::array<double, kMaxBridgeCh> vFreeB{};
        const auto& G = isElectric_ ? electricPath_.bridgeMobility() : acousticBody_.bridgeMobility();
        vFreeB = isElectric_ ? electricPath_.prepareFreeVelocities() : acousticBody_.prepareFreeVelocities();

        // 3. Saddle break-angle forcing Delta_T sin(psi) on the vertical body channel, PLUS
        //    longitudinal bridge-rocking torque force Delta_T * (h_saddle / w_bridge) on acoustic
        //    longitudinal-dipole modes (Carruth String Theory pp. 16-17). Both are gated by
        //    enableBreakAngle_ so disabling break-angle forcing preserves exact passivity (Test 10).
        std::array<double, kMaxBridgeCh> fBreak{};
        double fRockTotal = 0.0;
        bool bodyLoad = false;
        if (enableBreakAngle_) {
            constexpr double kBridgeWidthM = 0.030; // ~30 mm classical/acoustic bridge depth
            for (int s = 0; s < nS; ++s) {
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
            for (int s = 0; s < nS; ++s) fBreak[s] += F * tap_.w[s];
            tap_.t += dtPhys;
            if (tap_.t >= tap_.dur) tap_.active = false;
            bodyLoad = true;
        }

        // 4. Joint SPD solve (2n x 2n, or n x n when the body has no in-plane saddle mobility)
        std::array<double, kMaxBridgeCh> rhs{};
        for (int i = 0; i < nC; ++i) {
            double gf = 0.0;
            if (bodyLoad)
                for (int j = 0; j < nS; ++j) gf += G[i][j] * fBreak[j]; // fBreak is V-only
            rhs[i] = vFreeS[i] - vFreeB[i] - gf;
        }
        std::array<double, kMaxBridgeCh> fCoup{};
        if (hRigid_) {
            // G has no H rows/columns: per string  b F_V + d F_H = rhs_H  gives F_H; the V forces
            // solve (G_VV + diag(a - b^2/d)) F_V = rhs_V - (b/d) rhs_H  (exact Schur complement).
            const int n = nS;
            double Ared[kMaxStrings][kMaxStrings], Lr[kMaxStrings][kMaxStrings];
            double invDr[kMaxStrings], rr[kMaxStrings], bOverD[kMaxStrings];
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
            double y[kMaxStrings];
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
            double Amat[kMaxBridgeCh][kMaxBridgeCh];
            for (int i = 0; i < nC; ++i)
                for (int j = 0; j < nC; ++j) Amat[i][j] = G[i][j];
            for (int s = 0; s < nS; ++s) {
                const int iv = s, ih = nS + s;
                Amat[iv][iv] += Ablk[s][0][0];
                Amat[iv][ih] += Ablk[s][0][1];
                Amat[ih][iv] += Ablk[s][1][0];
                Amat[ih][ih] += Ablk[s][1][1];
            }
            factorSPD(Amat, choleskyL_);
            solveCholesky(choleskyL_, rhs, fCoup);
        }

        // 5. Finish all strings with the solved constraint forces
        for (int s = 0; s < nS; ++s) {
            if (solver_ == StringSolverType::ModalSav) {
                modalStrings_[s].finishStep(fCoup[s], fCoup[nS + s]);
            } else {
                fdtdStrings_[s].finishStep(fCoup[s], fCoup[nS + s]);
            }
        }

        std::array<double, kMaxBridgeCh> fBody = fCoup;
        for (int i = 0; i < nC; ++i) fBody[i] += fBreak[i];
        lastBridgeForce_ = fCoup;
        // Under-saddle piezo: it feels the TOTAL vertical saddle load on the body (constraint
        // force + break-angle load + taps), i.e. the V channels of fBody, summed over strings.
        {
            double fp = 0.0;
            for (int s = 0; s < nS; ++s) fp += fBody[s];
            piezoPhys_ = fp;
        }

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
                for (int s = 0; s < nS; ++s) {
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
                    // Steel moving over the pole: the string's magnetic cross-section
                    const double magScale = magWeight_[s];
                    // Bent string / static pole misalignment: lateral offset across the pole row
                    const auto& a = physArt(s);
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
    // Physical strings (low string first); use courseParams() for what the player plays
    const std::array<StringParams, kMaxStrings>& stringParams() const { return stringParams_; }
    // Copy the strings' shape state for live drawing (roadmap 2.5). Allocation-free and cheap
    // (copies, plus kPts linear interpolations per FDTD string); call at ~60 Hz from the audio
    // thread into a TripleBuffer slot. The UI rebuilds y(x) with StringVisSnapshot::Str.
    void captureVis(StringVisSnapshot& out) const {
        out.numStrings = nStr_;
        out.numCourses = nCourses_;
        for (int c = 0; c < nCourses_; ++c)
            for (int j = 0; j < layout_.courseSize[c]; ++j) out.courseOf[layout_.course[c][j]] = c;
        out.numPickups = isElectric_ ? 3 : 0;
        for (int i = 0; i < out.numPickups; ++i) out.pickupPos[i] = electricPath_.pickup(i).posNorm;
        ++out.frame;
        for (int s = 0; s < nStr_; ++s) {
            StringVisSnapshot::Str& o = out.str[s];
            const bool modal = (solver_ == StringSolverType::ModalSav);
            o.modal = modal;
            o.speakingFret = physArt(s).speakingFret();
            if (modal) {
                const ModalSavString& m = modalStrings_[s];
                o.setGeometry(m.params());
                o.nModes = std::min(m.numModes(), StringVisSnapshot::kModes);
                for (int pol = 0; pol < 2; ++pol) {
                    for (int k = 0; k < o.nModes; ++k) o.q[pol][k] = m.modalAmplitude(pol, k);
                    o.u[pol] = m.bridgeDisplacement(pol);
                }
            } else {
                const FdtdSavString& f = fdtdStrings_[s];
                o.setGeometry(f.params());
                o.nModes = 0;
                for (int pol = 0; pol < 2; ++pol)
                    for (int i = 0; i < StringVisSnapshot::kPts; ++i)
                        o.y[pol][i] = f.displacementAt(pol, o.L * i / (StringVisSnapshot::kPts - 1));
            }
        }
    }

    double stringEnergy(int s) const {
        if (s < 0 || s >= nStr_) return 0.0;
        return (solver_ == StringSolverType::ModalSav)
            ? modalStrings_[s].computeDiscreteEnergy()
            : fdtdStrings_[s].computeDiscreteEnergy();
    }
    // Kinetic energy of a string (modal solver; FDTD falls back to the total energy)
    double stringKineticEnergy(int s) const {
        if (s < 0 || s >= nStr_) return 0.0;
        return (solver_ == StringSolverType::ModalSav) ? modalStrings_[s].kineticEnergy() : fdtdStrings_[s].computeDiscreteEnergy();
    }
    // Total mechanical energy of strings + body (for passivity verification)
    double totalMechanicalEnergy() const {
        double e = 0.0;
        for (int s = 0; s < nStr_; ++s) e += stringEnergy(s);
        e += isElectric_ ? electricPath_.mechanicalEnergy() : acousticBody_.mechanicalEnergy();
        return e;
    }
    // Per-string solver access (diagnostics and tests: contact energy, damping version, probes)
    const ModalSavString& modalString(int s) const { return modalStrings_[std::clamp(s, 0, nStr_ - 1)]; }
    const FdtdSavString& fdtdString(int s) const { return fdtdStrings_[std::clamp(s, 0, nStr_ - 1)]; }
    void setBreakAngleForcing(bool on) { enableBreakAngle_ = on; }
    // Last joint-solve constraint force on bridge channel ch (V of string s = s, H = numStrings() + s)
    double bridgeForce(int ch) const { return lastBridgeForce_[std::clamp(ch, 0, nCh_ - 1)]; }
    bool isElectric() const { return isElectric_; }
    InstrumentType instrument() const { return instrument_; }
    StringSolverType solver() const { return solver_; }

private:
    struct BodyTap {
        bool active = false;
        double t = 0.0, dur = 2.5e-3, amp = 0.0;
        double w[kMaxStrings]{};
    };
    struct PendingPluck {
        PluckEvent ev{};
        int ticks = 0; // physics ticks until it fires (0 = none queued)
    };
    void advanceKnobs() {
        const double k = 1.0 - std::exp(-16.0 / (0.010 * hostFs_));
        volNow_ += k * (volTarget_ - volNow_);
        toneNow_ += k * (toneTarget_ - toneNow_);
        if (std::abs(volNow_ - volTarget_) < 1e-4 && std::abs(toneNow_ - toneTarget_) < 1e-4) {
            volNow_ = volTarget_; toneNow_ = toneTarget_; knobsMoving_ = false;
        }
        electricPath_.setKnobs(volNow_, toneNow_);
    }
    double spread() { // ~triangular in [-1, 1]
        auto u = [this] {
            humanRng_ = humanRng_ * 6364136223846793005ULL + 1442695040888963407ULL;
            return static_cast<double>(humanRng_ >> 11) / 9007199254740992.0;
        };
        const double a = u();
        return a - u();
    }
    PluckEvent humanized(PluckEvent ev) {
        ev.posNorm = std::clamp(ev.posNorm + 0.012 * humanize_ * spread(), 0.05, 0.97);
        ev.forceN *= 1.0 + 0.14 * humanize_ * spread();
        ev.releaseSec *= 1.0 + 0.30 * humanize_ * spread();
        if (std::cos(ev.angleRad) < 0.95) ev.angleRad += 0.10 * humanize_ * spread(); // not slap / pop
        return ev;
    }
    void pluckPhysical(int s, const PluckEvent& ev) {
        if (solver_ == StringSolverType::ModalSav)
            modalStrings_[s].triggerPluck(ev);
        else
            fdtdStrings_[s].triggerPluck(ev);
    }
    void firePendingPlucks() {
        bool any = false;
        for (int s = 0; s < nStr_; ++s) {
            PendingPluck& pp = pendingPluck_[s];
            if (pp.ticks <= 0) continue;
            if (--pp.ticks == 0) pluckPhysical(s, pp.ev);
            else any = true;
        }
        anyPending_ = any;
    }

    // Tremolo bridge ODE (semi-implicit Euler at the physics rate; w_n ~ 170 rad/s << fs) and
    // gated per-string tension offsets (a tension refresh only when the change is audible)
    void stepTremolo() {
        TremoloBridge& b = trem_;
        const double dt = 1.0 / physFs_;
        b.barTorque += (dt / 0.010) * (b.barTarget - b.barTorque);
        double sumBend = 0.0;
        for (int s = 0; s < b.nStr; ++s) sumBend += physArt(s).bendTensionIncrement();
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
        for (int s = 0; s < b.nStr; ++s) kMax = std::max(kMax, b.kStr[s]);
        const double dTmax = kMax * b.rS * std::abs(b.theta - b.thetaApplied);
        if (dTmax > 2.0e-3 || (b.theta == 0.0 && b.thetaApplied != 0.0)) {
            b.thetaApplied = b.theta;
            for (int s = 0; s < b.nStr; ++s) physArt(s).setTensionOffset(-b.kStr[s] * b.rS * b.theta);
        }
    }

    // Crossfade the modal radiation (already in out*) with the piezo force through the user IR.
    void mixBodyIr(double piezo, double& outL, double& outR) {
        const double target = (bodyOutput_ == BodyOutputMode::PiezoIr) ? 1.0 : 0.0;
        double cl = 0.0, cr = 0.0;
        const bool have = irSlot_.process(piezo * kPiezoToOutput, hostFs_, cl, cr);
        const double step = 1.0 / (kIrMixSec * hostFs_);
        // Without a usable IR the IR mode falls back to the modal output
        const double goal = have ? target : 0.0;
        irMix_ = (irMix_ < goal) ? std::min(goal, irMix_ + step) : std::max(goal, irMix_ - step);
        if (irMix_ <= 0.0) return;
        const double g = irMix_ * irMix_ * (3.0 - 2.0 * irMix_);
        outL = (1.0 - g) * outL + g * cl * masterGain_;
        outR = (1.0 - g) * outR + g * cr * masterGain_;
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
        for (int i = nStr_; i < nCh_; ++i)
            for (int j = 0; j < nCh_; ++j)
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
        for (int s = 0; s < nStr_; ++s) {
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
            for (int s = 0; s < nStr_; ++s) {
                double xPu = pu.posNorm * stringParams_[s].length;
                modalPickupWeights_[puIdx][s] =
                    modalStrings_[s].buildPickupWeights(xPu, pu.apertureW, pu.humbuckerSpacing);
            }
        }
    }

    // 2n x 2n SPD Cholesky L L^T = A (refactored every step: string mobilities vary with the SAV state)
    void factorSPD(const double A[kMaxBridgeCh][kMaxBridgeCh],
                   double L[kMaxBridgeCh][kMaxBridgeCh]) {
        const int nC = nCh_;
        for (int i = 0; i < nC; ++i) {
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

    void solveCholesky(const double L[kMaxBridgeCh][kMaxBridgeCh],
                       const std::array<double, kMaxBridgeCh>& b,
                       std::array<double, kMaxBridgeCh>& x) {
        const int nC = nCh_;
        double y[kMaxBridgeCh]{};
        for (int i = 0; i < nC; ++i) {
            double sum = b[i];
            for (int k = 0; k < i; ++k) sum -= L[i][k] * y[k];
            y[i] = sum * invDiag12_[i];
        }
        for (int i = nC - 1; i >= 0; --i) {
            double sum = y[i];
            for (int k = i + 1; k < nC; ++k) sum -= L[k][i] * x[k];
            x[i] = sum * invDiag12_[i];
        }
    }

    double choleskyL_[kMaxBridgeCh][kMaxBridgeCh]{};
    double invDiag12_[kMaxBridgeCh]{};
    bool hRigid_ = true;
    bool horizontalBridgeCoupling_ = false;
    double hGain_ = 0.0, hGainFrom_ = 0.0, hGainTarget_ = 0.0;
    double hPhase_ = 1.0, hPhaseInc_ = 0.0;
    bool neckDeadSpotsEnabled_ = false;
    std::array<double, kMaxBridgeCh> lastBridgeForce_{};
    bool enableBreakAngle_ = true;
    struct LatCache { double y = 0.0, w = 1.0, dw = 0.0; };
    LatCache latCache_[3][kMaxStrings]{};   // pole-row lateral weight per (pickup, string)
    double instrumentRadius_ = 0.0;
    double baseNutAction_[kMaxStrings]{}, baseAction12_[kMaxStrings]{}; // preset action (m)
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

    StringLayout layout_{};
    int nStr_ = kStdStrings, nCh_ = 2 * kStdStrings, nCourses_ = kStdStrings;
    bool fretless_ = false;
    PendingPluck pendingPluck_[kMaxStrings]{};
    bool anyPending_ = false;
    // Bass output level: hand-set so a bass pluck reads within a few dB (RMS) of the Strat (test F3c)
    static constexpr double kBassOutputGain = 10.0;
    // Volts at the jack -> the engine's electric output units (monitoring level)
    static constexpr double kElectricOutputGain = 10.0;

    std::array<StringParams, kMaxStrings> stringParams_{};
    double magWeight_[kMaxStrings]{}; // StringParams::magneticWeight() per physical string
    std::array<FdtdSavString, kMaxStrings> fdtdStrings_{};
    std::array<ModalSavString, kMaxStrings> modalStrings_{};

    AcousticBody acousticBody_{};
    ElectricPath electricPath_{};
    std::array<std::array<std::vector<double>, kMaxStrings>, 3> modalPickupWeights_{};

    Decimator2x decimL_{}, decimR_{}, decimP_{};
    bool fresh_ = true, knobsMoving_ = false;
    unsigned knobTick_ = 0;
    double volNow_ = 1.0, toneNow_ = 1.0, volTarget_ = 1.0, toneTarget_ = 1.0;
    double humanize_ = 0.0, touch_ = 0.5;
    uint64_t humanRng_ = 0x9E3779B97F4A7C15ULL;
    double piezoPhys_ = 0.0, lastPiezoHost_ = 0.0, lastJackHost_ = 0.0;
    BodyOutputMode bodyOutput_ = BodyOutputMode::Modal;
    double irMix_ = 0.0;
    BodyIrSlot irSlot_{};
    BuildOverrides build_{};

    void applyBuildToStrings() {
        const BuildOverrides& b = build_;
        if (!b.any()) return;
        double meanA12 = 0.0;
        for (int s = 0; s < nStr_; ++s) meanA12 += stringParams_[s].actionAt12th;
        meanA12 /= std::max(1, nStr_);
        for (int c = 0; c < nCourses_; ++c) {
            for (int j = 0; j < layout_.courseSize[c]; ++j) {
                StringParams& sp = stringParams_[layout_.course[c][j]];
                if (b.scaleLength > 0.0) sp.length = std::clamp(b.scaleLength, 0.45, 0.95) + sp.saddleSetback;
                const double g = b.gauge[c];
                if (g > 0.0 && g != 1.0) {
                    const double gc = std::clamp(g, 0.6, 1.6);
                    sp.coreRadius *= gc;
                    sp.linearDensity *= gc * gc;
                    sp.outerDiameter *= gc;
                    sp.magneticArea *= gc * gc;
                    if (sp.bendingStiffness > 0.0) sp.bendingStiffness *= gc * gc * gc * gc;
                    if (sp.axialStiffness > 0.0) sp.axialStiffness *= gc * gc;
                }
                if (b.actionAt12th > 0.0 && meanA12 > 0.0)
                    sp.actionAt12th *= std::clamp(b.actionAt12th, 0.5e-3, 6.0e-3) / meanA12;
                if (b.nutAction > 0.0) sp.nutAction = std::clamp(b.nutAction, 0.1e-3, 2.0e-3);
                if (b.fretCrownHeight > 0.0) sp.fretCrownHeight = std::clamp(b.fretCrownHeight, 0.5e-3, 1.6e-3);
                sp.calibrate();
            }
        }
    }
};

} // namespace pg
