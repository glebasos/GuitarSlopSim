#pragma once

#include "guitar_types.h"
#include "pluck_exciter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#if defined(_MSC_VER)
#define PG_NOINLINE __declspec(noinline)
#else
#define PG_NOINLINE __attribute__((noinline))
#endif

namespace pg {

// ============================================================================================
// Solver-independent gesture layer for expressive techniques
// (docs/expressive_techniques_research.md).
//
// The articulation owns every time-varying gesture on ONE string: stopping fingers (up to three
// slots: anchor, articulating, right-hand tap), hammer-on finger impact ODE, pull-off hook,
// fretted and bottleneck slides, harmonic touches, left-hand and palm mutes, bends, vibrato,
// the pluck exciters and the friction-squeak generator.  Each physics step it emits a frame of
// semantic point operators (centered implicit springs/dampers with moving targets) and point
// forces.  ModalSavString maps a point to a cached mode-shape vector (Woodbury operator);
// FdtdSavString maps it to a spatial window on the grid.  Nothing here allocates.
// ============================================================================================

enum class PointKind : uint8_t {
    Fret,      // fret crown idx (static, precomputed)
    Pad,       // stopping-finger pad behind fret idx (static, precomputed)
    Anchor,    // bottleneck anchor grid point idx (static, precomputed)
    Pluck,     // dynamic: pluck window (raised cosine, half-width)
    Aux,       // dynamic: pull-off hook / tapped-harmonic impulse window
    HammerPad, // dynamic: hammering fingertip window
    HarmA, HarmB, // dynamic: 2-point Gauss harmonic touch
    MuteA, MuteB, // dynamic: left-hand dead-note mute pair
    PalmA, PalmB  // dynamic: palm-mute pair
};
constexpr int kNumDynPoints = 9;
inline constexpr int dynIndex(PointKind k) { return static_cast<int>(k) - static_cast<int>(PointKind::Pluck); }
inline constexpr bool isDynamic(PointKind k) { return static_cast<int>(k) >= static_cast<int>(PointKind::Pluck); }

struct PointRef {
    PointKind kind = PointKind::Fret;
    int idx = 0;            // fret (Fret/Pad) or anchor index (Anchor)
    double x = 0.0;         // position along the string (m)
    double halfWidth = 0.0; // raised-cosine window half-width (m); 0 = point
};

struct OpRequest {
    PointRef pt{};
    double kS = 0.0;        // spring (N/m)
    double c = 0.0;         // damper (Ns/m)
    double yT[2] = {0.0, 0.0}; // spring rest position per polarization (m)
    double vT[2] = {0.0, 0.0}; // damper reference velocity per polarization (m/s)
    uint8_t polMask = 3;    // bit 0 = vertical, bit 1 = horizontal
    bool beforeContacts = false; // stiff clamps go in before the fret-contact dampers
};

struct ForceRequest {
    PointRef pt{};
    double F[2] = {0.0, 0.0};
};

struct ArticulationFrame {
    static constexpr int kMaxReq = 20;
    OpRequest ops[kMaxReq];
    int nOps = 0;
    ForceRequest forces[3];
    int nForces = 0;
    int barrierBaseFret = 0;   // speaking fret: barrier candidates are base+1, base+2 (and 12)
    int extraBarrierFret = 0;  // hammer-on target fret while the finger descends
    // Slap/pop strike window: the frets around the strike point (see strikeWindow), all above
    // the speaking fret, or the frets a pull-off uncovers (see pullWindow). Kept apart from
    // extraBarrierFret so a strike never reads as a hammer-on landing and a hammer in flight
    // never hides the strike.
    static constexpr int kMaxStrikeFrets = 3;
    int strikeFrets[kMaxStrikeFrets]{};
    int nStrikeFrets = 0;
    double chokeCoef = 0.0;    // fretboard-radius choke-out: lift(k) = lam (1 - lam) chokeCoef
    double chokeBaseX = 0.0;   // x of the fret the bend is pushed across
    // Silent fretting: the static shape the string rests in moved (triangle of height h at x,
    // h = 0 for the open string). The solver shifts its displacement by the difference, so a
    // plain fretted note starts with the string already down on its fret, as a player's does.
    bool refret = false;
    double refretFromX = 0.0, refretFromH = 0.0, refretToX = 0.0, refretToH = 0.0;
    bool obstacleChanged = false; // barrier geometry/candidates changed: re-sync the SAV scalar
};

enum class HarmonicType { Natural, Artificial, Pinch, Tapped };
enum class VibratoMode { Auto, Transverse, Axial };
// Flesh = a fretless fingertip pressing the string onto the board (roadmap 2.2)
enum class SlideMaterial { Glass, Brass, Flesh };

class StringArticulation {
public:
    static constexpr int kMaxFingers = 3;
    static constexpr double kAnchorSpacing = 3.0e-3; // bottleneck dual-anchor grid (m)

    void init(const StringParams& p, double dt) {
        p_ = p;
        dt_ = dt;
        driveRise_ = 1.0 - std::exp(-dt / 4.0e-3);
        L_ = p.length;
        mu_ = p.linearDensity;
        T0_ = p.tension;
        tMax_ = p.maxTension();
        for (int f = 0; f <= kNumFrets; ++f) {
            fretX_[f] = p.fretPosition(f);
            padX_[f] = p.padPosition(f);
            crownY_[f] = (f > 0) ? p.barrierHeight(fretX_[f]) : 0.0;
            crownOff_[f] = (f > 0) ? crownY_[f] - p.actionLine(fretX_[f]) : 0.0; // action-independent
        }
        nAnchors_ = std::max(2, static_cast<int>(std::floor(0.80 * L_ / kAnchorSpacing)));
        vibMode_ = p.isNylon ? VibratoMode::Axial : VibratoMode::Transverse;
        for (auto& f : fingers_) f = FingerSlot{};
        for (auto& d : dyn_) d = DynPoint{};
        landing_ = {};
        refretPending_ = false;
        preload_ = dTRest_ = dTLast_ = 0.0;
        bottleneck_ = Bottleneck{}; // a re-init (new instrument) must not keep a slide / fretless stop
        bendTarget_ = bendCur_ = 0.0;
        tensionOffset_ = 0.0;
        pressCents_ = pressCentsTarget_ = 0.0;
        vib_ = Vibrato{};
        palmMute_ = 0.0;
        palmDist_ = 0.018;
        placePalm();
        lhMute_ = lhMuteTarget_ = 0.0;
        squeakLevel_ = 0.5;
        resetTransients();
        tensionNow_ = T0_;
        z0_ = std::sqrt(T0_ * mu_);
        bendTensionInc_ = 0.0;
        lateralD_ = lateralDPrev_ = lateralDVel_ = 0.0;
        chokeCoef_ = 0.0;
        tensionDirty_ = true;
    }

    // Stop transient gestures (exciters, hammer flight, harmonic touch, slides); keep the hand
    void resetTransients() {
        pluck_.reset();
        aux_.reset();
        auxActive_ = false;
        harm_ = HarmonicTouch{};
        slide_ = FrettedSlide{};
        pull_ = PullHook{};
        for (auto& f : fingers_) { f.hammering = false; f.releaseIn = -1; f.slipping = false; }
        hammerSlot_ = -1;
        strikeFret_ = 0;
        strikeT_ = 0.0;
        squeak_ = Squeak{};
        bottleneck_.glideActive = false;
    }

    // ------------------------------------------------------------------ fretting / legato
    // Plain fretting: slot 0 takes the fret (teleports, keeps its press), all other fingers lift.
    // The string's rest shape moves with the finger (see ArticulationFrame::refret): pulling it
    // 1-3 mm down to the fret at note-on would act as a hidden hammer-on, as loud as the pluck
    // itself and independent of velocity. Hammer-ons, taps and pull-offs keep that motion: there
    // it is the sound.
    void setFret(int fret, double press01 = 1.0) {
        const int f = std::clamp(fret, 0, kNumFrets);
        const RestShape before = restShape();
        setFretImpl(f, press01);
        const RestShape after = restShape();
        if (before.x == after.x && before.h == after.h) return;
        if (!refretPending_) { refretPending_ = true; refretFrom_ = before; }
        refretTo_ = after;
        // The shape has moved already, so the clamps follow at once: a slow press would let the
        // string spring back up first. A slow lift would hold it on the old one.
        for (auto& s : fingers_) {
            s.press = s.pressTarget;
            if (s.press <= 0.0) s.fret = 0;
        }
    }

private:
    struct RestShape { double x = 0.0, h = 0.0; };
    // Static shape of the string under the hand as it is now (a finger still falling, or a
    // glass slide that only rests on top, does not deflect it)
    RestShape restShape() const {
        if (p_.fretless) {
            if (!(bottleneck_.on && bottleneck_.material == SlideMaterial::Flesh)) return {};
            const double x = p_.fretPositionF(bottleneck_.pos);
            return {x, p_.actionLine(x)};
        }
        const int f = speakingFretTarget();
        return (f > 0) ? RestShape{fretX_[f], crownY_[f]} : RestShape{};
    }
    void setFretImpl(int f, double press01) {
        if (p_.fretless) { fretlessStop(f, press01); return; }
        slide_.active = false;
        for (int i = 1; i < kMaxFingers; ++i) liftFinger(i, 2.5e-3);
        if (hammerSlot_ > 0) hammerSlot_ = -1;
        FingerSlot& s = fingers_[0];
        s.hammering = false;
        s.slipping = false;
        s.releaseIn = -1;
        if (f == 0) {
            s.pressTarget = 0.0;
            s.pressTau = 2.5e-3;
            if (s.press < 1e-4) { s.fret = 0; s.press = 0.0; }
            return;
        }
        s.fret = f;
        s.pressTarget = std::clamp(press01, 0.0, 1.0);
        s.pressTau = 2.5e-3;
        if (bottleneck_.on) bottleneck_.on = false;
    }

public:

    // Hammer-on (or two-hand tap): a 1-DOF fingertip of mass m_f falls on the string behind
    // `fret`, drives it onto the fret crown through a unilateral viscoelastic pad (moving-target
    // implicit spring), and the fret clamp takes over once the string has seated on the crown.
    // The pad is flesh: ~1-3 kN/m at first touch and stiffening as it flattens (Serina et al.
    // 1997 measured fingertip pulp in that range below 1 N). It rounds the wave the finger
    // launches; a rigid pad would hand the string the full finger speed in 0.1 ms, which
    // sounds like a second pick stroke.
    void hammerOn(int fret, double vel01, bool tapping = false) {
        const int f = std::clamp(fret, 1, kNumFrets);
        if (p_.fretless) { fretlessHammer(f, vel01, tapping); return; }
        const int cur = speakingFret();
        if (f < cur) { pullOff(f, vel01); return; }
        if (f == cur) return;
        if (hammerSlot_ >= 0) seatNow(fingers_[hammerSlot_]); // previous hammer still in flight
        slide_.active = false;
        bottleneck_.on = false;
        const int slot = acquireSlot(tapping ? 2 : 1);
        FingerSlot& s = fingers_[slot];
        const double v = std::clamp(vel01, 0.0, 1.0);
        s.fret = f;
        s.press = 0.0;
        s.pressTarget = 0.0;
        s.pressTau = 1.5e-3;
        s.releaseIn = -1;
        s.slipping = false;
        landing_[slot] = Landing{}; // an anchor lifted while still coming down leaves one behind
        s.hammering = true;
        s.hammerT = 0.0;
        s.driveEnv = 0.0;
        s.seatCount = 0;
        if (tapping) {   // Table 2.5, hard hammer / tap column
            s.mF = 4.0e-3; s.kPad = 2.6e3; s.vImp = 0.35 + 0.75 * v;
            s.fDrive = 3.0 + 5.0 * v; s.wPad = 4.5e-3;
        } else {         // soft -> hard hammer-on
            s.mF = 3.0e-3 + 1.0e-3 * v; s.kPad = 1.0e3 + 0.8e3 * v;
            s.vImp = 0.15 + 0.55 * v * v; s.fDrive = 2.0 + 4.0 * v; s.wPad = 6.5e-3 - 2.0e-3 * v;
        }
        setDyn(PointKind::HammerPad, padX_[f], s.wPad);
        s.yF = restY(padX_[f]) + 2.5e-3 * s.vImp; // lands 2.5 ms from now at any velocity
        s.vF = -s.vImp;
        s.floorY = crownY_[f] - p_.fretCrownHeight; // fretboard wood under the pad
        hammerSlot_ = slot;
        obstacleDirty_ = true;
    }

    // Pull-off to fretLow (0 = open): the anchor finger at fretLow is planted (silently: it takes
    // the string where it is and carries it down, see catchString), the upper finger hooks the
    // string laterally at x_high for tau_hook, then the fret clamp at x_high lifts in tau_lift
    // while the hook slips off (left-hand pluck at beta = 1 - 2^(-df/12)).
    void pullOff(int fretLow, double vel01) {
        if (p_.fretless) { fretlessPullOff(fretLow, vel01); return; }
        const int hi = speakingSlot();
        if (hi < 0) return;
        const int fHigh = fingers_[hi].fret;
        const int fLow = std::clamp(fretLow, 0, fHigh - 1);
        if (fLow >= fHigh) return;
        const double v = std::clamp(vel01, 0.0, 1.0);
        slide_.active = false;
        if (hammerSlot_ == hi) { seatNow(fingers_[hi]); }
        const double tHook = 1.0e-2 - 6.0e-3 * v;
        const double tRel = 1.5e-3 - 0.7e-3 * v;
        if (fLow > 0) {
            int a = -1;
            for (int i = 0; i < kMaxFingers; ++i)
                if (i != hi && fingers_[i].fret == fLow && fingers_[i].pressTarget > 0.0) a = i;
            if (a < 0) {
                a = acquireSlotExcept(hi);
                FingerSlot& an = fingers_[a];
                an.fret = fLow; an.press = 1.0; an.hammering = false; an.releaseIn = -1; an.slipping = false;
                landOn(a, std::min(kLandingSec, tHook));
            }
            fingers_[a].pressTarget = 1.0;
            fingers_[a].pressTau = 1.2e-3;
        }
        // Hook: lateral-downward force at the upper fingertip (66 deg from vertical, V < 0)
        PluckEvent ev;
        ev.posNorm = padX_[fHigh] / L_;
        ev.forceN = 1.0 + 4.2 * v * v;
        ev.angleRad = kPi - 1.15;
        ev.widthM = 5.5e-3;
        ev.attackSec = tHook;
        ev.releaseSec = tRel;
        ev.contactDamp = 0.0; // the pad damper of the pulling finger is already in place
        ev.scrapeLevel = 0.004 * v;
        ev.downstroke = true;
        triggerAux(ev);
        FingerSlot& s = fingers_[hi];
        s.releaseIn = std::max(1, static_cast<int>(std::lround(tHook / dt_)));
        s.liftTau = 0.6e-3;
        s.slipping = true;
        pull_.active = true;
        pull_.fLow = fLow;
        pull_.fHigh = fHigh;
        pull_.t = 0.0;
        pull_.tHook = tHook;
        pull_.tRel = tRel;
        pull_.cents = 5.0 + 10.0 * v; // micro-bend while the string is hooked
        tensionDirty_ = true;
    }

    // Fretted glissando of the speaking finger to `fret` (minimum-jerk finger trajectory)
    void slideTo(int fret, double durationSec) {
        const int to = std::clamp(fret, 1, kNumFrets);
        if (p_.fretless) {
            if (bottleneck_.on) glideBottleneck(static_cast<double>(to), durationSec);
            else fretlessStop(to, 1.0);
            return;
        }
        const int hi = speakingSlot();
        if (hi < 0) { setFret(to, 1.0); return; }
        if (hammerSlot_ >= 0) seatNow(fingers_[hammerSlot_]);
        for (int i = 0; i < kMaxFingers; ++i) if (i != hi) liftFinger(i, 2.0e-3);
        FingerSlot& s = fingers_[hi];
        s.pressTarget = 1.0;
        s.slipping = false;
        landing_[hi] = Landing{};
        slide_.active = true;
        slide_.slot = hi;
        slide_.from = static_cast<double>(s.fret);
        slide_.to = static_cast<double>(to);
        slide_.dur = std::max(5.0e-3, durationSec);
        slide_.t = 0.0;
        slide_.pos = slide_.from;
        slide_.xPrev = padX_[s.fret];
        slide_.lastCross = s.fret;
        slide_.bump = 0.0;
    }

    // ------------------------------------------------------------------ bottleneck slide
    // Glass/brass tube touching the string from above (no fretting): dual-anchor crossfaded
    // stiff contact at x_sl(t) plus an optional trailing behind-the-slide damper.
    void setBottleneck(bool on, double fretPos, double pressure01 = 1.0,
                       SlideMaterial mat = SlideMaterial::Glass) {
        bottleneck_.on = on;
        bottleneck_.material = mat;
        bottleneck_.pressure = std::clamp(pressure01, 0.0, 1.0);
        bottleneck_.pos = std::clamp(fretPos, 0.5, maxBottleneckFret());
        bottleneck_.glideActive = false;
        if (on) {
            slide_.active = false;
            for (int i = 0; i < kMaxFingers; ++i) liftFinger(i, 2.0e-3);
            hammerSlot_ = -1;
        }
    }
    void glideBottleneck(double toFretPos, double durationSec) {
        if (!bottleneck_.on) return;
        bottleneck_.glideActive = true;
        bottleneck_.gFrom = bottleneck_.pos;
        bottleneck_.gTo = std::clamp(toFretPos, 0.5, maxBottleneckFret());
        bottleneck_.gDur = std::max(5.0e-3, durationSec);
        bottleneck_.gT = 0.0;
    }
    void setSlideBehindMute(double amount01) { bottleneck_.behindMute = std::clamp(amount01, 0.0, 1.0); }
    bool bottleneckOn() const { return bottleneck_.on; }

    // ------------------------------------------------------------------ harmonics
    // Generic timed touch: 2-point Gauss viscoelastic damper at x_h +- w/sqrt(3), each point c/2
    // and k/2, c = cMult * Z0 with Z0 = sqrt(T mu) (impedance-matched optimum at cMult = 2).
    void touchHarmonic(double xNode, double halfWidth, double cMult, double kH,
                       double delaySec, double holdSec, double liftSec) {
        const double d = std::max(2.0e-4, halfWidth) / std::sqrt(3.0);
        const double x = std::clamp(xNode, 2.0 * d + 1e-3, L_ - 2.0 * d - 1e-3);
        setDyn(PointKind::HarmA, x - d, 0.0);
        setDyn(PointKind::HarmB, x + d, 0.0);
        harm_.active = true;
        harm_.x = x;
        harm_.cMult = cMult;
        harm_.kH = kH;
        harm_.delay = std::max(0.0, delaySec);
        harm_.hold = std::max(dt_, holdSec);
        harm_.lift = std::max(dt_, liftSec);
        harm_.t = 0.0;
        harm_.env = 0.0;
    }

    // Recipes of research doc Sec. 4.3. q = harmonic number (2..7).
    void playHarmonic(HarmonicType type, int q, double vel01, PluckStyle style, double nodeOffsetM = 0.0) {
        const int qq = std::clamp(q, 2, 9);
        const double v = std::clamp(vel01, 0.05, 1.0);
        const int f = (type == HarmonicType::Natural) ? 0 : speakingFret();
        if (type == HarmonicType::Natural) setFret(0);
        const double xf = fretX_[f];
        const double Ls = L_ - xf;
        const double f0 = speakingF0(f);
        switch (type) {
        case HarmonicType::Natural:
        case HarmonicType::Artificial: {
            // Touch at the first node, pluck at the bridge-most antinode of mode q
            const double xh = xf + Ls / qq + nodeOffsetM;
            const double xp = xf + (1.0 - 0.5 / qq) * Ls;
            PluckEvent ev = makePluckPreset(style, v, xp / L_, true);
            const double hold = ev.attackSec + std::max(0.025, 5.0 / f0);
            touchHarmonic(xh, 4.5e-3, 2.0, 100.0, 0.0, hold, 0.020);
            triggerPluck(ev);
            break;
        }
        case HarmonicType::Pinch: {
            // Pick 7 mm neck-side of the bridge-side node of q, delayed narrow thumb graze
            const double xThumb = xf + (static_cast<double>(qq - 1) / qq) * Ls + nodeOffsetM;
            const double xp = xThumb - 7.0e-3;
            PluckEvent ev = makePluckPreset(style, v, xp / L_, true);
            triggerPluck(ev);
            touchHarmonic(xThumb, 1.25e-3 * std::sqrt(3.0), 2.2, 150.0,
                          ev.attackSec + 0.6e-3, 0.015, 0.008);
            break;
        }
        case HarmonicType::Tapped: {
            // Sharp tap 3 mm off the 12-frets-up node + brief nodal damper (an impact exactly
            // at the node cannot excite the 2nd harmonic)
            const double xh = xf + 0.5 * Ls + nodeOffsetM;
            PluckEvent ev;
            ev.posNorm = (xh + 3.0e-3) / L_;
            ev.forceN = 3.0 + 3.0 * v;
            ev.angleRad = 0.10;
            ev.downstroke = false; // into the fretboard
            ev.widthM = 4.0e-3;
            ev.attackSec = 1.5e-3;
            ev.releaseSec = 1.5e-3;
            ev.contactDamp = 4.0;
            ev.scrapeLevel = 0.0;
            triggerAux(ev);
            touchHarmonic(xh, 4.0e-3, 2.0, 100.0, 0.0, 0.012, 0.006);
            break;
        }
        }
    }

    // ------------------------------------------------------------------ mutes
    // Left-hand dead-note mute: two non-commensurate dampers 27 mm apart (never one point,
    // which would ring a natural harmonic at a rational node)
    void setLeftHandMute(double amount01, double xHand = -1.0) {
        lhMuteTarget_ = std::clamp(amount01, 0.0, 1.0);
        double x = xHand;
        if (x <= 0.0) {
            const int f = speakingFret();
            x = (f > 0) ? padX_[f] + 4.0e-3 : 0.293 * L_;
        }
        x = std::clamp(x, 0.01, L_ - 0.05);
        if (std::abs(x - dyn_[dynIndex(PointKind::MuteA)].x) > 1e-9) {
            setDyn(PointKind::MuteA, x, 0.0);
            setDyn(PointKind::MuteB, x + 0.027, 0.0);
        }
    }
    void setPalmMute(double mute01) { palmMute_ = std::clamp(mute01, 0.0, 1.0); }
    void setPalmDistance(double meters) {
        const double d = std::clamp(meters, 0.010, 0.045);
        if (std::abs(d - palmDist_) < 1e-9) return;
        palmDist_ = d;
        placePalm();
    }

    // ------------------------------------------------------------------ pitch
    void setBendSemitones(double semitones) {
        const double t = std::clamp(semitones, -2.0, p_.maxBendSemitones);
        if (t != bendTarget_) { bendTarget_ = t; tensionDirty_ = true; }
    }
    void setTensionOffset(double dT) {
        if (dT != tensionOffset_) { tensionOffset_ = dT; tensionDirty_ = true; }
    }
    void setVibrato(double depthSemitones, double rateHz, VibratoMode mode = VibratoMode::Auto) {
        vib_.depthTarget = std::clamp(depthSemitones, 0.0, 2.0);
        vib_.rate = std::clamp(rateHz, 0.5, 12.0);
        if (mode != VibratoMode::Auto) vibMode_ = mode;
        else vibMode_ = p_.isNylon ? VibratoMode::Axial : VibratoMode::Transverse;
        tensionDirty_ = true;
    }
    // Fretting-pressure pitch pull (+0..20 cents), e.g. from poly aftertouch
    void setPressurePull(double amount01) {
        pressCentsTarget_ = 20.0 * std::clamp(amount01, 0.0, 1.0);
        tensionDirty_ = true;
    }
    void setSqueakLevel(double level01) { squeakLevel_ = std::clamp(level01, 0.0, 1.0); }
    void setFretboardRadius(double radiusM) { p_.fretboardRadius = std::max(0.0, radiusM); tensionDirty_ = true; }
    // Setup: string height over the nut and the 12th fret. Refreshes the crown heights the
    // finger clamps, rest line and hammer floor use, and re-syncs the SAV scalar. No allocation,
    // no transcendentals (action line + precomputed crown offset): runs per sample in a glide.
    void setActionHeights(double nutAction, double actionAt12th) {
        p_.nutAction = nutAction;
        p_.actionAt12th = actionAt12th;
        for (int f = 1; f <= kNumFrets; ++f) crownY_[f] = p_.actionLine(fretX_[f]) + crownOff_[f];
        obstacleDirty_ = true;
    }

    // ------------------------------------------------------------------ exciters
    void triggerPluck(const PluckEvent& ev) {
        pluck_.trigger(ev);
        const double x = std::clamp(ev.posNorm, 0.01, 0.99) * L_;
        setDyn(PointKind::Pluck, x, std::max(1.0e-3, ev.widthM));
        // A near-vertical strike (slap: down into the board; pop: up, then the rebound) drives
        // the string onto the frets under the strike point, which are not among the solver's
        // usual contact candidates (speaking fret + 1, + 2, 12): add the frets around the strike
        // (strikeWindow) while the strike and its rebound last.
        strikeFret_ = 0;
        strikeT_ = 0.0;
        if (std::cos(ev.angleRad) > 0.95) {
            for (int f = 1; f <= kNumFrets; ++f) if (fretX_[f] <= x) strikeFret_ = f;
            strikeT_ = ev.attackSec + ev.releaseSec + 0.030;
        }
    }
    void triggerAux(const PluckEvent& ev) {
        aux_.trigger(ev);
        auxActive_ = true;
        setDyn(PointKind::Aux, std::clamp(ev.posNorm, 0.01, 0.99) * L_, std::max(1.0e-3, ev.widthM));
    }

    // ------------------------------------------------------------------ per-step
    // Probe: double disp(const PointRef&, int pol) const; double vel(const PointRef&, int pol) const;
    template <class Probe>
    void advance(const Probe& probe, ArticulationFrame& fr) {
        fr.nOps = 0;
        fr.nForces = 0;
        fr.extraBarrierFret = 0;
        fr.refret = refretPending_;
        if (refretPending_) {
            fr.refretFromX = refretFrom_.x; fr.refretFromH = refretFrom_.h;
            fr.refretToX = refretTo_.x;     fr.refretToH = refretTo_.h;
            refretPending_ = false;
            obstacleDirty_ = true;
            landing_ = {}; // the solver calls catchString() once it has moved the rest shape
        }
        const double dt = dt_;
        const double Z0 = z0_;

        // 1. Finger slots: delayed releases and press ramps
        for (auto& s : fingers_) {
            if (s.releaseIn > 0 && --s.releaseIn == 0) {
                s.pressTarget = 0.0;
                s.pressTau = s.liftTau;
                s.releaseIn = -1;
            }
            if (std::abs(s.pressTarget - s.press) > 1e-7) {
                s.press += (1.0 - std::exp(-dt / s.pressTau)) * (s.pressTarget - s.press);
            }
            if (s.pressTarget <= 0.0 && s.press < 1e-4 && !s.hammering) { s.press = 0.0; s.fret = 0; s.slipping = false; }
        }

        // 2. Fretted slide trajectory
        if (slide_.active) advanceSlide();

        // 3. Hammer-on finger ODE (cold paths live out of line so the hot prologue stays light)
        if (hammerSlot_ >= 0) advanceHammer(probe, fr);
        fr.nStrikeFrets = 0;
        if (strikeT_ > 0.0) {
            strikeT_ -= dt;
            strikeWindow(fr);
        }
        if (pull_.active) pullWindow(fr);

        // 4. Fret clamps + finger pads of every pressed slot (D&A Fig. 12 parameters)
        for (int i = 0; i < kMaxFingers; ++i) {
            const FingerSlot& s = fingers_[i];
            if (s.fret <= 0 || s.press <= 1e-4) continue;
            if (slide_.active && slide_.slot == i) { emitSlideOps(fr, s.press); continue; }
            // A pulling finger drags the string sideways over the crown: it still holds it down
            // (vertical clamp) but no longer pins it horizontally, so the hook can load the string.
            // It never grips again: the clamp still has some 1e5 N/m when the hook has slipped
            // off, and pinning the string then, at full sideways speed, rings like a fret buzz.
            emitFinger(fr, s.fret, s.press, 1.0, 1.0, 1.0, s.slipping ? 1 : 3);
            Landing& ld = landing_[i];
            if (ld.pending) catchFinger(probe, fr, i);
            else if (ld.fret == s.fret) carryDown(fr, ld);
        }

        // 5. Bottleneck (dual-anchor crossfade)
        if (bottleneck_.on || bottleneck_.env > 1e-4) emitBottleneck(fr, Z0);

        // 6.-10. Exciters, harmonic touch, mutes, friction
        if (pluck_.isActive() || auxActive_ || pull_.active || harm_.active || lhMute_ > 1e-4 ||
            lhMuteTarget_ != lhMute_ || palmMute_ > 1e-4)
            advanceTouches(fr, Z0);
        if (slide_.active || bottleneck_.glideActive || lateralDVel_ != 0.0 || squeak_.lastF != 0.0 ||
            squeak_.ridgeHz != 0.0)
            advanceFriction(fr);

        // 11. Barrier bookkeeping for the solver
        const int base = speakingFretTarget();
        const int strikeKey = fr.nStrikeFrets > 0 ? fr.strikeFrets[0] * 4 + fr.nStrikeFrets : 0;
        if (base != lastBase_ || fr.extraBarrierFret != lastExtra_ || strikeKey != lastStrike_) obstacleDirty_ = true;
        lastBase_ = base;
        lastExtra_ = fr.extraBarrierFret;
        lastStrike_ = strikeKey;
        fr.barrierBaseFret = base;
        fr.chokeCoef = chokeCoef_;
        fr.chokeBaseX = fretX_[chokeFret_];
        fr.obstacleChanged = obstacleDirty_;
        obstacleDirty_ = false;

        // 12. Per-step pitch-gesture state (transcendentals deferred to updateControl)
        if (bendCur_ != bendTarget_ || vib_.depth > 0.0 || vib_.depthTarget > 0.0 ||
            pressCents_ != pressCentsTarget_)
            advancePitchGestures();
    }

    // Control-rate update (every ~16 physics ticks): effective tension, Grimes (2014) lateral
    // bend displacement d, fretboard choke-out coefficient. Returns true if anything changed.
    bool updateControl() {
        // The preload follows the hand's actual static pull slowly (after legato moves)
        const RestShape rs = restShape();
        preload_ += (16.0 * dt_ / 0.4) * (tensionNow_ * rs.h / (L_ - rs.x) - preload_);
        if (!tensionDirty_) { lateralDVel_ = 0.0; return false; }
        tensionDirty_ = false;
        double vibSemi = 0.0, vibLat = 0.0;
        if (vib_.depth > 0.0) {
            if (vibMode_ == VibratoMode::Axial) vibSemi = vib_.depth * std::sin(vib_.phase);  // bipolar
            else { vibSemi = vib_.depth * 0.5 * (1.0 - std::cos(vib_.phase)); vibLat = vibSemi; } // unipolar
        }
        double hookEnv = 0.0;
        if (pull_.active) {
            const double t = pull_.t;
            if (t < pull_.tHook) hookEnv = 0.5 * (1.0 - std::cos(kPi * t / pull_.tHook));
            else hookEnv = 0.5 * (1.0 + std::cos(kPi * std::min(1.0, (t - pull_.tHook) / pull_.tRel)));
        }
        const double semis = bendCur_ + vibSemi + (pull_.cents * hookEnv + pressCents_) / 100.0;
        const double tQuasi = T0_ * std::exp2(semis / 6.0);
        bendTensionInc_ = tQuasi - T0_;
        tensionNow_ = std::clamp(tQuasi + tensionOffset_, 0.25 * T0_, tMax_);
        z0_ = std::sqrt(tensionNow_ * mu_);

        // Lateral displacement across the speaking fret from the transverse part of the bend:
        //   d = sqrt(2 x_f (L - x_f) L_el dT / (L EA)),  L_el = L_s + L_tail + eta (x_f + L_nut)
        const int f = speakingFretTarget();
        lateralDPrev_ = lateralD_;
        double d = 0.0;
        const double semLat = std::max(0.0, bendCur_) + vibLat;
        if (f > 0 && semLat > 1e-6 && p_.axialStiffness > 0.0) {
            const double xf = fretX_[f];
            const double Ls = L_ - xf;
            const double dT = T0_ * (std::exp2(semLat / 6.0) - 1.0);
            const double Lel = Ls + p_.tailLength + p_.fretSlip * (xf + p_.nutToPostLength);
            d = std::sqrt(2.0 * xf * Ls * Lel * dT / (L_ * p_.axialStiffness));
        }
        lateralD_ = d;
        lateralDVel_ = (lateralD_ - lateralDPrev_) / (16.0 * dt_);
        lateralFret_ = f;
        // Choke-out: the fretboard is a cylinder of radius R; the bent string is a straight
        // chord from (x_f, s0 - d) to the saddle (x = L, s0). Under fret k (lam = (L-x_k)/(L-x_f))
        // the clearance shrinks by lam (1 - lam) d^2 / (2 R). (The linear term in s0 cancels
        // because the fretted point rises together with the crowns beneath it.)
        const double R = p_.fretboardRadius;
        const double coef = (R > 0.0 && d > 0.0) ? d * d / (2.0 * R) : 0.0;
        if (std::abs(coef - chokeCoef_) > 1e-12) obstacleDirty_ = true;
        chokeCoef_ = coef;
        chokeFret_ = f;
        if (vib_.depth > 0.0 || pull_.active || bendCur_ != bendTarget_ || pressCents_ != pressCentsTarget_)
            tensionDirty_ = true; // still moving
        return true;
    }

    // A finger that frets a ringing string meets it somewhere in its swing and carries it down to
    // the crown. Clamping it to its rest place at once would yank it there through the 1e6 N/m
    // spring: 1 mm off is 0.5 J, hundreds of times the energy of a pluck, heard as a click. The
    // finger starts with the string's own place and speed and comes to rest on the crown. Called
    // by the solver in the step of a refret, after shiftRestShape(): even a few micrometres
    // between the string and the target would be newtons, so the place is measured, not derived.
    template <class Probe>
    void catchString(const Probe& probe, ArticulationFrame& fr) {
        landing_ = {};
        catchFinger(probe, fr, 0);
    }

private:
    // The same for the finger of one slot, whose two clamps are already in the frame
    template <class Probe>
    void catchFinger(const Probe& probe, ArticulationFrame& fr, int slot) {
        const int f = fingers_[slot].fret;
        Landing& ld = landing_[slot];
        ld.pending = false;
        if (f <= 0) return;
        for (int i = 0; i < std::min(fr.nOps, ArticulationFrame::kMaxReq); ++i) {
            OpRequest& op = fr.ops[i];
            const bool crown = op.pt.kind == PointKind::Fret, pad = op.pt.kind == PointKind::Pad;
            if ((!crown && !pad) || op.pt.idx != f) continue;
            for (int pol = 0; pol < 2; ++pol) {
                // (a hard pull-off swings a low string 5-7 mm sideways: what the limit cuts off is yanked)
                const double y = std::clamp(probe.disp(op.pt, pol) - op.yT[pol], -15.0e-3, 15.0e-3);
                const double v = std::clamp(probe.vel(op.pt, pol), -8.0, 8.0);
                (crown ? ld.fretOff : ld.padOff)[pol] = y;
                (crown ? ld.fretVel : ld.padVel)[pol] = v;
                op.yT[pol] += y;
                op.vT[pol] += v;
            }
            ld.fret = f;
        }
    }

public:
    // ------------------------------------------------------------------ queries
    // Static downward pull of the fretted string's angle on the saddle (N, <= 0). The body is
    // already at rest under it, so the solver cancels it at the saddle: otherwise each new
    // fretted note would hit the top with a small force step.
    double bridgePreload() const { return preload_; }
    void addPreload(double forceN) { preload_ += forceN; }
    // The same for the tension the string gained by being stretched down to the fret: the body
    // is driven by dT minus its resting part. Call once per step with the solver's dT(z^n).
    double dynamicTension(double dT, bool refretted) {
        if (refretted) dTRest_ += dT - dTLast_;
        else dTRest_ += (dt_ / 0.4) * (dT - dTRest_);
        dTLast_ = dT;
        return dT - dTRest_;
    }
    double tension() const { return tensionNow_; }
    double bendTensionIncrement() const { return bendTensionInc_; } // quasi-static, excludes tremolo
    double baseTension() const { return T0_; }
    bool tensionDirty() const { return tensionDirty_; }
    void markTensionDirty() { tensionDirty_ = true; }
    int speakingFret() const {
        if (p_.fretless)
            return (bottleneck_.on && bottleneck_.material == SlideMaterial::Flesh)
                ? std::clamp(static_cast<int>(std::lround(bottleneck_.pos)), 0, kNumFrets) : 0;
        const int s = speakingSlot();
        return s >= 0 ? fingers_[s].fret : 0;
    }
    bool fretless() const { return p_.fretless; }
    // Fretless board (no crowns: the board is the barrier; stopping by the fingertip flesh).
    // Allocation-free; a stopped note is carried over to the other stopping mechanism.
    void setFretless(bool on) {
        if (on == p_.fretless) return;
        const int f = speakingFret();
        p_.fretless = on;
        for (int k = 1; k <= kNumFrets; ++k) {
            crownY_[k] = p_.barrierHeight(fretX_[k]);
            crownOff_[k] = crownY_[k] - p_.actionLine(fretX_[k]);
        }
        obstacleDirty_ = true;
        if (on) {
            for (int i = 0; i < kMaxFingers; ++i) liftFinger(i, 2.0e-3);
            hammerSlot_ = -1;
            slide_.active = false;
            if (f > 0) fretlessStop(f, 1.0);
        } else {
            if (bottleneck_.on && bottleneck_.material == SlideMaterial::Flesh) bottleneck_.on = false;
            if (f > 0) setFret(f, 1.0);
        }
    }
    // Frets a slap/pop strike can drive the string onto: pushed down at x_s, the string meets
    // the nearest crowns on both sides (the bridge-side neighbour or, past the end of the board,
    // a second nut-side fret) plus the one before. Only frets above the speaking fret.
    void strikeWindow(ArticulationFrame& fr) const {
        const int sp = speakingFretTarget();
        int cand[ArticulationFrame::kMaxStrikeFrets] = {strikeFret_ + 1, strikeFret_, strikeFret_ - 1};
        if (strikeFret_ + 1 > kNumFrets) cand[0] = strikeFret_ - 2;
        for (int f : cand)
            if (f > sp && f >= 1 && f <= kNumFrets) fr.strikeFrets[fr.nStrikeFrets++] = f;
    }
    // The frets the string will speak over once the pulling finger has left (the solver's usual
    // candidates low + 1, + 2 and 12) take part from the start of the hook: it pulls the string
    // down on them, and a crown that only appeared at the release would find the string some
    // 0.1 mm inside it and kick it out with tens of newtons.
    void pullWindow(ArticulationFrame& fr) const {
        for (int f : {pull_.fLow + 1, pull_.fLow + 2, 12})
            if (f > pull_.fLow && f < pull_.fHigh && fr.nStrikeFrets < ArticulationFrame::kMaxStrikeFrets)
                fr.strikeFrets[fr.nStrikeFrets++] = f;
    }
    int speakingFretTarget() const {
        int f = 0;
        for (const auto& s : fingers_) if (s.fret > f && (s.pressTarget > 0.0 || s.releaseIn > 0)) f = s.fret;
        return f;
    }
    double lateralDisplacement() const { return lateralD_; }
    // Static horizontal offset of the bent string over a pickup at xPu (and its time derivative)
    double lateralOffsetAt(double xPu) const {
        const double xf = fretX_[lateralFret_];
        return (lateralD_ > 0.0 && xPu > xf) ? lateralD_ * (L_ - xPu) / (L_ - xf) : 0.0;
    }
    double lateralOffsetVelAt(double xPu) const {
        const double xf = fretX_[lateralFret_];
        return (xPu > xf) ? lateralDVel_ * (L_ - xPu) / (L_ - xf) : 0.0;
    }
    double chokeLift(int fret) const {
        if (chokeCoef_ <= 0.0 || fret <= chokeFret_) return 0.0;
        const double lam = (L_ - fretX_[fret]) / (L_ - fretX_[chokeFret_]);
        return lam * (1.0 - lam) * chokeCoef_;
    }
    // Rest line of the string with the current speaking clamp (0 when open)
    double restY(double x) const {
        const int f = speakingFretTarget();
        if (f <= 0) return 0.0;
        const double xf = fretX_[f];
        return (x >= xf) ? crownY_[f] * (L_ - x) / (L_ - xf) : crownY_[f] * x / xf;
    }
    double lastFrictionForce() const { return squeak_.lastF; }
    double lastFrictionRidgeHz() const { return squeak_.ridgeHz; }
    double palmMuteLevel() const { return palmMute_; }
    double leftHandMuteTarget() const { return lhMuteTarget_; }
    bool hammerActive() const { return hammerSlot_ >= 0; }
    bool harmonicActive() const { return harm_.active; }
    void reportFretContact(bool inContact) { targetContact_ = inContact; }

    // Dynamic point geometry, versioned so a solver rebuilds its buffer only when it moved
    struct DynPoint { double x = 0.0, halfWidth = 0.0; uint32_t version = 0; };
    const DynPoint& dyn(PointKind k) const { return dyn_[dynIndex(k)]; }
    int numAnchors() const { return nAnchors_; }
    static double anchorPosition(int a) { return kAnchorSpacing * a; }
    const StringParams& params() const { return p_; }

private:
    struct FingerSlot {
        int fret = 0;
        double press = 0.0, pressTarget = 0.0, pressTau = 2.5e-3, liftTau = 0.6e-3;
        int releaseIn = -1;
        bool hammering = false;
        bool slipping = false; // pulling off: holds the string down but not sideways, until it has left
        double yF = 0.0, vF = 0.0, mF = 3e-3, kPad = 1.5e3, vImp = 1.0, fDrive = 8.0;
        double wPad = 6e-3, floorY = -3e-3, hammerT = 0.0, driveEnv = 0.0;
        int seatCount = 0;
    };
    static constexpr double kLandingSec = 5.0e-3;
    struct Landing {
        int fret = 0;
        bool pending = false; // the finger has just come down: measure the string at the next step
        double dur = kLandingSec, t = 0.0, fretOff[2]{}, padOff[2]{}, fretVel[2]{}, padVel[2]{};
    };
    struct HarmonicTouch {
        bool active = false;
        double x = 0.0, cMult = 2.0, kH = 100.0, delay = 0.0, hold = 0.02, lift = 0.02, t = 0.0, env = 0.0;
    };
    struct FrettedSlide {
        bool active = false;
        int slot = 0;
        double from = 0.0, to = 0.0, dur = 0.1, t = 0.0, pos = 0.0, xPrev = 0.0, vx = 0.0, bump = 0.0;
        int lastCross = 0;
    };
    struct Bottleneck {
        bool on = false, glideActive = false;
        SlideMaterial material = SlideMaterial::Glass;
        double pos = 12.0, pressure = 1.0, behindMute = 0.0, env = 0.0;
        double gFrom = 0.0, gTo = 0.0, gDur = 0.1, gT = 0.0, xPrev = -1.0, vx = 0.0;
    };
    struct PullHook { bool active = false; int fLow = 0, fHigh = 0; double t = 0.0, tHook = 0.01, tRel = 1e-3, cents = 0.0; };
    struct Vibrato { double depthTarget = 0.0, depth = 0.0, rate = 5.5, phase = 0.0, drift = 0.0; };
    struct Squeak {
        double ic1[2]{}, ic2[2]{}, hpZ = 0.0, hpPrev = 0.0, lastF = 0.0, ridgeHz = 0.0;
    };

    // Raised-cosine minimum-jerk profile 10s^3 - 15s^4 + 6s^5
    static double minJerk(double s) {
        s = std::clamp(s, 0.0, 1.0);
        return s * s * s * (10.0 + s * (-15.0 + 6.0 * s));
    }

    double maxBottleneckFret() const { return std::min(24.0, -12.0 * std::log2(1.0 - (nAnchors_ - 2) * kAnchorSpacing / L_)); }

    double speakingF0(int fret) const {
        return p_.f0 * std::exp2(fret / 12.0) * std::sqrt(tensionNow_ / T0_);
    }

    int speakingSlot() const {
        int best = -1;
        for (int i = 0; i < kMaxFingers; ++i) {
            const auto& s = fingers_[i];
            if (s.fret <= 0 || (s.pressTarget <= 0.0 && !s.hammering && s.releaseIn <= 0)) continue;
            if (best < 0 || s.fret > fingers_[best].fret) best = i;
        }
        return best;
    }

    void liftFinger(int i, double tau) {
        FingerSlot& s = fingers_[i];
        s.pressTarget = 0.0;
        s.pressTau = tau;
        s.releaseIn = -1;
        if (s.hammering) { s.hammering = false; if (hammerSlot_ == i) hammerSlot_ = -1; }
    }

    void seatNow(FingerSlot& s) {
        s.hammering = false;
        s.pressTarget = 1.0;
        s.press = 1.0;
        landOn(static_cast<int>(&s - fingers_.data()), kLandingSec);
        hammerSlot_ = -1;
        obstacleDirty_ = true;
    }
    // The clamps of a finger that has just come down start where the string is (catchFinger at the
    // next step) and carry it to the crown in `dur`. For a hammer-on it is the sideways motion
    // that matters: the falling pad only pushes down, so the string reaches the crown up to a
    // millimetre off centre, and the clamp would snap it back with many times a pluck's energy.
    void landOn(int slot, double dur) {
        landing_[slot] = Landing{};
        landing_[slot].pending = true;
        landing_[slot].dur = dur;
    }

    int acquireSlot(int preferred) {
        if (fingers_[preferred].fret == 0) return preferred;
        for (int i = 0; i < kMaxFingers; ++i) if (fingers_[i].fret == 0) return i;
        return acquireSlotExcept(speakingSlot());
    }
    // A free slot, else the lowest-fret slot that is not `except` (its finger lifts silently:
    // it sits on the dead side of the speaking fret)
    int acquireSlotExcept(int except) {
        for (int i = 0; i < kMaxFingers; ++i) if (i != except && fingers_[i].fret == 0) return i;
        int best = -1;
        for (int i = 0; i < kMaxFingers; ++i) {
            if (i == except) continue;
            if (best < 0 || fingers_[i].fret < fingers_[best].fret) best = i;
        }
        FingerSlot& s = fingers_[best];
        s.fret = 0; s.press = 0.0; s.pressTarget = 0.0; s.hammering = false; s.releaseIn = -1; s.slipping = false;
        return best;
    }

    void setDyn(PointKind k, double x, double halfWidth) {
        DynPoint& d = dyn_[dynIndex(k)];
        if (d.x != x || d.halfWidth != halfWidth) { d.x = x; d.halfWidth = halfWidth; ++d.version; }
    }
    PointRef dynRef(PointKind k) const {
        const DynPoint& d = dyn_[dynIndex(k)];
        return PointRef{k, 0, d.x, d.halfWidth};
    }
    void placePalm() {
        setDyn(PointKind::PalmA, L_ - palmDist_ - 6.0e-3, 0.0);
        setDyn(PointKind::PalmB, L_ - palmDist_ + 6.0e-3, 0.0);
    }

    // Hammer-on finger ODE (symplectic Euler; reaction from y^n, v^{n-1/2})
    template <class Probe>
    PG_NOINLINE void advanceHammer(const Probe& probe, ArticulationFrame& fr) {
        const double dt = dt_;
        FingerSlot& s = fingers_[hammerSlot_];
        const PointRef hp = dynRef(PointKind::HammerPad);
        const double y = probe.disp(hp, 0);
        const double v = probe.vel(hp, 0);
        const double delta = y - s.yF;
        const bool contact = delta > 0.0;
        // Stiffening flesh: secant stiffness k (1 + delta / 0.8 mm), damping growing with contact
        const double squash = contact ? std::min(delta / 0.8e-3, 6.0) : 0.0;
        const double kFlesh = s.kPad * (1.0 + squash);
        const double cFlesh = 0.8 * std::min(squash, 4.0);
        const double fReact = contact ? std::max(0.0, kFlesh * delta + cFlesh * (v - s.vF)) : 0.0;
        // The muscle force builds only once the pad touches the string (~4 ms rise): in free
        // flight the fingertip keeps its launch speed, so v_imp is the impact speed. A drive
        // that acts from the start, or rises within the ~1 ms the string takes to reach the
        // fret, speeds the finger up and makes every hammer-on as bright as a pick stroke.
        if (contact || s.driveEnv > 0.0) s.driveEnv += (1.0 - s.driveEnv) * driveRise_;
        s.vF += dt * (fReact - s.driveEnv * s.fDrive) / s.mF;
        s.yF += dt * s.vF;
        if (s.yF < s.floorY) { s.yF = s.floorY; s.vF = std::max(0.0, s.vF); }
        s.hammerT += dt;
        s.seatCount = targetContact_ ? s.seatCount + 1 : 0;
        if (s.pressTarget <= 0.0 && (s.seatCount * dt >= 0.3e-3 || s.hammerT > 0.04)) {
            s.pressTarget = 1.0;   // string seated on the crown: the fret clamp takes over
            s.pressTau = 1.5e-3;
            landOn(hammerSlot_, kLandingSec);
        }
        if (s.press > 0.95) {
            s.hammering = false;
            hammerSlot_ = -1;
            obstacleDirty_ = true;
        } else {
            fr.extraBarrierFret = s.fret;
            if (contact) {
                OpRequest& op = pushOp(fr, hp, true);
                const double w = 1.0 - s.press;
                op.kS = kFlesh * w;
                op.c = cFlesh * w;
                op.yT[0] = s.yF;
                op.vT[0] = s.vF;
                op.polMask = 1;
            }
        }
    }

    PG_NOINLINE void advanceTouches(ArticulationFrame& fr, double Z0) {
        const double dt = dt_;
        // 6. Exciter forces and contact dampers
        if (pluck_.isActive()) {
            auto ps = pluck_.step(dt);
            const PointRef pr = dynRef(PointKind::Pluck);
            pushForce(fr, pr, ps.forceV, ps.forceH);
            if (ps.dampTouch > 1e-9) { OpRequest& op = pushOp(fr, pr, false); op.c = ps.dampTouch; }
        }
        if (auxActive_) {
            if (aux_.isActive()) {
                auto ps = aux_.step(dt);
                const PointRef pr = dynRef(PointKind::Aux);
                pushForce(fr, pr, ps.forceV, ps.forceH);
                if (ps.dampTouch > 1e-9) { OpRequest& op = pushOp(fr, pr, false); op.c = ps.dampTouch; }
            } else {
                auxActive_ = false;
            }
        }
        if (pull_.active) {
            pull_.t += dt;
            if (pull_.t > pull_.tHook + pull_.tRel) { pull_.active = false; }
            tensionDirty_ = true;
        }

        // 7. Harmonic touch envelope: delay -> hold -> raised-cosine lift
        if (harm_.active) {
            harm_.t += dt;
            const double t = harm_.t - harm_.delay;
            if (t < 0.0) harm_.env = 0.0;
            else if (t < harm_.hold) harm_.env = std::min(1.0, harm_.env + dt / 1.0e-3); // 1 ms touch-down
            else if (t < harm_.hold + harm_.lift) harm_.env = 0.5 * (1.0 + std::cos(kPi * (t - harm_.hold) / harm_.lift));
            else { harm_.env = 0.0; harm_.active = false; }
            if (harm_.env > 1e-6) {
                const double c = 0.5 * harm_.cMult * Z0 * harm_.env;
                const double k = 0.5 * harm_.kH * harm_.env;
                for (PointKind pk : {PointKind::HarmA, PointKind::HarmB}) {
                    OpRequest& op = pushOp(fr, dynRef(pk), false);
                    op.kS = k; op.c = c; op.yT[0] = restY(op.pt.x);
                }
            }
        }

        // 8. Left-hand dead-note mute (soft flesh spring + 2.5 Z0 per point)
        if (std::abs(lhMuteTarget_ - lhMute_) > 1e-7) lhMute_ += (1.0 - std::exp(-dt / 3.0e-3)) * (lhMuteTarget_ - lhMute_);
        else lhMute_ = lhMuteTarget_;
        if (lhMute_ > 1e-4) {
            for (PointKind pk : {PointKind::MuteA, PointKind::MuteB}) {
                OpRequest& op = pushOp(fr, dynRef(pk), false);
                op.kS = 800.0 * lhMute_; op.c = 2.5 * Z0 * lhMute_; op.yT[0] = restY(op.pt.x);
            }
        }

        // 9. Palm mute: 2-point pad at L - d +- 6 mm, total damping 3 m^2 Z0 (as the previous
        //    single-point model) and a soft palm spring that sharpens the pitch slightly
        if (palmMute_ > 1e-4) {
            const double m2 = palmMute_ * palmMute_;
            const double kPalm = 16.0 * tensionNow_ * m2;
            for (PointKind pk : {PointKind::PalmA, PointKind::PalmB}) {
                OpRequest& op = pushOp(fr, dynRef(pk), false);
                op.kS = 0.5 * kPalm; op.c = 1.5 * m2 * Z0; op.yT[0] = restY(op.pt.x);
            }
        }


    }

    PG_NOINLINE void advancePitchGestures() {
        const double dt = dt_;
        if (bendCur_ != bendTarget_) {
            bendCur_ += (1.0 - std::exp(-dt / 2.0e-3)) * (bendTarget_ - bendCur_);
            if (std::abs(bendTarget_ - bendCur_) < 1e-7) bendCur_ = bendTarget_;
            tensionDirty_ = true;
        }
        if (vib_.depth > 0.0 || vib_.depthTarget > 0.0) {
            const double tau = (vibMode_ == VibratoMode::Axial) ? 0.20 : 0.12;
            vib_.depth += (dt / tau) * (vib_.depthTarget - vib_.depth);
            if (vib_.depthTarget == 0.0 && vib_.depth < 1e-5) vib_.depth = 0.0;
            vib_.phase += kTwoPi * vib_.rate * (1.0 + vib_.drift) * dt;
            if (vib_.phase > kTwoPi) {
                vib_.phase -= kTwoPi;
                // +-5 % organic rate drift, renewed once per cycle
                rng_ = rng_ * 6364136223846793005ULL + 1442695040888963407ULL;
                const double u = static_cast<double>((rng_ >> 11) & ((1ULL << 53) - 1)) / 9007199254740992.0;
                vib_.drift = 0.7 * vib_.drift + 0.3 * 0.10 * (u - 0.5) * 2.0;
            }
            tensionDirty_ = true;
        }
        if (pressCents_ != pressCentsTarget_) {
            pressCents_ += (1.0 - std::exp(-dt / 0.01)) * (pressCentsTarget_ - pressCents_);
            if (std::abs(pressCents_ - pressCentsTarget_) < 1e-6) pressCents_ = pressCentsTarget_;
            tensionDirty_ = true;
        }
    }

    OpRequest& pushOp(ArticulationFrame& fr, const PointRef& pt, bool beforeContacts) {
        OpRequest& op = fr.ops[std::min(fr.nOps, ArticulationFrame::kMaxReq - 1)];
        if (fr.nOps < ArticulationFrame::kMaxReq) ++fr.nOps; else ++droppedRequests_;
        // Field-wise reset (a whole-struct temporary assignment is measurably slower here)
        op.pt = pt;
        op.kS = 0.0;
        op.c = 0.0;
        op.yT[0] = op.yT[1] = 0.0;
        op.vT[0] = op.vT[1] = 0.0;
        op.polMask = 3;
        op.beforeContacts = beforeContacts;
        return op;
    }
    void pushForce(ArticulationFrame& fr, const PointRef& pt, double fV, double fH) {
        if (fr.nForces >= 3) return;
        ForceRequest& f = fr.forces[fr.nForces++];
        f.pt = pt;
        f.F[0] = fV;
        f.F[1] = fH;
    }

    // Fret clamp (k_F1, c_F1) + soft pad (k_Fj, c_Fj) at the precomputed per-fret points
    void emitFinger(ArticulationFrame& fr, int fret, double press, double wFret, double wPad,
                    double padDampMul = 1.0, uint8_t polMask = 3) {
        const double bf = crownY_[fret];
        if (wFret > 1e-6) {
            OpRequest& op = pushOp(fr, PointRef{PointKind::Fret, fret, fretX_[fret], 0.0}, true);
            op.kS = 1.0e6 * press * wFret; op.c = 1.0 * press * wFret; op.yT[0] = bf; op.polMask = polMask;
        }
        if (wPad > 1e-6) {
            OpRequest& op = pushOp(fr, PointRef{PointKind::Pad, fret, padX_[fret], 0.0}, true);
            op.kS = 1.0e4 * press * wPad; op.c = 10.0 * press * wPad * padDampMul; op.polMask = polMask;
            op.yT[0] = bf * padX_[fret] / fretX_[fret]; // on the nut-to-fret line: it holds, it does not push
        }
    }

    void carryDown(ArticulationFrame& fr, Landing& ld) { // moves the targets of the two ops emitFinger just added
        ld.t += dt_;
        if (ld.t >= ld.dur || fr.nOps < 2) { ld.fret = 0; return; }
        // cubic from (offset, velocity) to (0, 0)
        const double s = ld.t / ld.dur, r = 1.0 - s;
        const double y0 = r * r * (1.0 + 2.0 * s), y1 = ld.dur * s * r * r;
        const double v0 = -6.0 * s * r / ld.dur, v1 = r * (1.0 - 3.0 * s);
        OpRequest &a = fr.ops[fr.nOps - 2], &b = fr.ops[fr.nOps - 1];
        for (int pol = 0; pol < 2; ++pol) {
            a.yT[pol] += y0 * ld.fretOff[pol] + y1 * ld.fretVel[pol];
            a.vT[pol] += v0 * ld.fretOff[pol] + v1 * ld.fretVel[pol];
            b.yT[pol] += y0 * ld.padOff[pol] + y1 * ld.padVel[pol];
            b.vT[pol] += v0 * ld.padOff[pol] + v1 * ld.padVel[pol];
        }
    }

    PG_NOINLINE void advanceSlide() {
        FrettedSlide& sl = slide_;
        sl.t += dt_;
        const double s = sl.t / sl.dur;
        sl.pos = sl.from + (sl.to - sl.from) * minJerk(s);
        const double x = padXF(sl.pos);
        sl.vx = (x - sl.xPrev) / dt_;
        sl.xPrev = x;
        sl.bump = std::max(0.0, sl.bump - dt_ / 3.0e-3);
        const int cross = static_cast<int>(std::floor(sl.pos + 0.5));
        if (cross != sl.lastCross) { sl.lastCross = cross; sl.bump = 1.0; } // flesh passes a fret wire
        FingerSlot& f = fingers_[sl.slot];
        if (s >= 1.0) {
            sl.active = false;
            f.fret = static_cast<int>(std::lround(sl.to));
            obstacleDirty_ = true;
        } else {
            const int clampFret = std::clamp(static_cast<int>(std::lround(sl.pos)), 1, kNumFrets);
            if (clampFret != f.fret) { f.fret = clampFret; obstacleDirty_ = true; }
        }
    }
    double padXF(double fretPos) const {
        const int k = std::clamp(static_cast<int>(std::floor(fretPos)), 0, kNumFrets - 1);
        const double a = fretPos - k;
        const double x0 = (k == 0) ? 0.0 : padX_[k];
        return x0 + a * (padX_[k + 1] - x0);
    }
    // Sliding finger between frets k and k+1: the pad crossfades linearly between the two
    // per-fret pad points (exact cache hits); the clamp hops from fret k to k+1 when the
    // flesh passes over wire k (~20 % of the way) with a short smoothstep crossfade.
    void emitSlideOps(ArticulationFrame& fr, double press) {
        const double pos = std::clamp(slide_.pos, 1.0, static_cast<double>(kNumFrets));
        const int k = std::min(static_cast<int>(std::floor(pos)), kNumFrets - 1);
        const double a = pos - k;
        const double wire = (fretX_[k] - padX_[k]) / (padX_[k + 1] - padX_[k]);
        double w = std::clamp((a - wire) / 0.12 + 0.5, 0.0, 1.0);
        w = w * w * (3.0 - 2.0 * w);
        const double bumpMul = 1.0 + 0.4 * slide_.bump;
        if (k + 1 > kNumFrets || a < 1e-9) { emitFinger(fr, k, press, 1.0, 1.0, bumpMul); return; }
        emitFinger(fr, k, press, 1.0 - w, 1.0 - a, bumpMul);
        emitFinger(fr, k + 1, press, w, a, bumpMul);
    }

    // ---- fretless stopping: the fingertip as a soft dual-anchor stop pressing onto the board
    void fretlessStop(int fret, double press01) {
        if (fret <= 0) {
            if (bottleneck_.on && bottleneck_.material == SlideMaterial::Flesh) bottleneck_.on = false;
            return;
        }
        setBottleneck(true, static_cast<double>(fret), std::max(0.05, press01), SlideMaterial::Flesh);
    }
    void fretlessHammer(int fret, double vel01, bool tapping) {
        const bool silent = !(bottleneck_.on && bottleneck_.material == SlideMaterial::Flesh);
        fretlessStop(fret, 1.0);
        // The fingertip slaps the string onto the board: a short downward strike at the stop
        // (stronger for a tap, and the only excitation when the string was not ringing)
        const double v = std::clamp(vel01, 0.0, 1.0);
        PluckEvent ev;
        ev.posNorm = std::clamp(p_.fretPosition(fret) / L_ + 0.01, 0.02, 0.95);
        ev.forceN = (tapping || silent ? 1.2 : 0.4) + (tapping ? 4.0 : 2.0) * v * v;
        ev.angleRad = 0.0;
        ev.widthM = 5.0e-3;
        ev.attackSec = 1.0e-3;
        ev.releaseSec = 0.4e-3;
        ev.contactDamp = 0.0;
        ev.scrapeLevel = 0.0;
        ev.downstroke = true;
        triggerAux(ev);
    }
    void fretlessPullOff(int fretLow, double vel01) {
        if (!(bottleneck_.on && bottleneck_.material == SlideMaterial::Flesh)) return;
        const double xHigh = p_.fretPositionF(bottleneck_.pos);
        const int fLow = std::clamp(fretLow, 0, std::max(0, speakingFret() - 1));
        fretlessStop(fLow, 1.0);
        // The leaving fingertip plucks sideways (left-hand pluck), as on a fretted pull-off
        const double v = std::clamp(vel01, 0.0, 1.0);
        PluckEvent ev;
        ev.posNorm = std::clamp(xHigh / L_, 0.02, 0.95);
        ev.forceN = 1.0 + 4.2 * v * v;
        ev.angleRad = kPi - 1.15;
        ev.widthM = 5.5e-3;
        ev.attackSec = 1.0e-2 - 6.0e-3 * v;
        ev.releaseSec = 1.5e-3 - 0.7e-3 * v;
        ev.contactDamp = 0.0;
        ev.scrapeLevel = 0.004 * v;
        ev.downstroke = true;
        triggerAux(ev);
    }

    PG_NOINLINE void emitBottleneck(ArticulationFrame& fr, double Z0) {
        Bottleneck& b = bottleneck_;
        if (b.glideActive) {
            b.gT += dt_;
            const double s = b.gT / b.gDur;
            b.pos = b.gFrom + (b.gTo - b.gFrom) * minJerk(s);
            if (s >= 1.0) b.glideActive = false;
        }
        const double target = b.on ? b.pressure : 0.0;
        b.env += (1.0 - std::exp(-dt_ / 4.0e-3)) * (target - b.env);
        if (!b.on && b.env < 1e-4) { b.env = 0.0; b.xPrev = -1.0; return; }
        const double x = p_.fretPositionF(b.pos);
        b.vx = (b.xPrev < 0.0) ? 0.0 : (x - b.xPrev) / dt_;
        b.xPrev = x;
        // Flesh (fretless fingertip): softer and far lossier than glass/brass (the pad flesh), and
        // it presses the string down onto the board instead of resting on top of it
        const bool flesh = (b.material == SlideMaterial::Flesh);
        const double kSl = flesh ? 1.5e5 : (b.material == SlideMaterial::Glass) ? 4.0e5 : 8.0e5;
        const double cSl = flesh ? 3.0 : (b.material == SlideMaterial::Glass) ? 0.25 : 0.12;
        const double u = x / kAnchorSpacing;
        const int a = std::clamp(static_cast<int>(std::floor(u)), 1, nAnchors_ - 2);
        const double al = std::clamp(u - a, 0.0, 1.0);
        for (int j = 0; j < 2; ++j) {
            const double w = (j == 0) ? (1.0 - al) : al;
            if (w < 1e-6) continue;
            OpRequest& op = pushOp(fr, PointRef{PointKind::Anchor, a + j, anchorPosition(a + j), 0.0}, true);
            op.kS = kSl * b.env * w;
            op.c = cSl * b.env * w;
            if (flesh) op.yT[0] = p_.actionLine(anchorPosition(a + j)); // the board under the anchor
        }
        const double behind = flesh ? 1.0 : b.behindMute; // the rest of the fingertip damps the nut side
        if (behind > 1e-4) {
            const int ab = std::clamp(static_cast<int>(std::lround((x - 0.018) / kAnchorSpacing)), 1, nAnchors_ - 1);
            OpRequest& op = pushOp(fr, PointRef{PointKind::Anchor, ab, anchorPosition(ab), 0.0}, false);
            op.c = 2.0 * Z0 * behind * b.env;
        }
    }

    // Helical-winding stick-slip squeak (research doc Sec. 5.3):
    //   f_ridge = |v_x| / p_w,  F = g mu_skin F_N sqrt|v_x| [BP_Q8(f_r) + 0.4 BP_Q6(2 f_r) + 0.25 HP] eta
    // plus a broadband fret-crown scrape proportional to the lateral bend speed |d'|.
    PG_NOINLINE void advanceFriction(ArticulationFrame& fr) {
        double vx = 0.0, fN = 0.0, gain = squeakLevel_;
        PointRef at{};
        bool moving = false;
        if (slide_.active) {
            vx = slide_.vx; fN = 6.0;
            const int f = std::clamp(static_cast<int>(std::lround(slide_.pos)), 1, kNumFrets);
            at = PointRef{PointKind::Pad, f, padX_[f], 0.0};
            moving = true;
        } else if (bottleneck_.on && bottleneck_.glideActive) {
            vx = bottleneck_.vx; fN = 3.0 * bottleneck_.pressure;
            gain *= (bottleneck_.material == SlideMaterial::Brass) ? 1.0 : 0.6;
            const int a = std::clamp(static_cast<int>(std::lround(p_.fretPositionF(bottleneck_.pos) / kAnchorSpacing)), 1, nAnchors_ - 1);
            at = PointRef{PointKind::Anchor, a, anchorPosition(a), 0.0};
            moving = true;
        }
        double F = 0.0;
        const double av = std::abs(vx);
        if (moving && gain > 0.0 && av > 0.02) {
            const double pw = p_.windingPitch;
            const double g = (pw > 0.0) ? gain : 0.05 * gain; // plain strings: faint whisper only
            const double fr1 = (pw > 0.0) ? av / pw : 0.0;
            squeak_.ridgeHz = fr1;
            const double eta = white();
            double band = 0.0;
            const double fsMax = 0.45 / dt_;
            if (fr1 > 20.0 && fr1 < fsMax) band += svfBand(0, fr1, 8.0, eta);
            if (2.0 * fr1 > 20.0 && 2.0 * fr1 < fsMax) band += 0.4 * svfBand(1, 2.0 * fr1, 6.0, eta);
            // 2 kHz one-pole high-pass of the same noise
            const double aHp = std::exp(-kTwoPi * 2000.0 * dt_);
            squeak_.hpZ = aHp * (squeak_.hpZ + eta - squeak_.hpPrev);
            squeak_.hpPrev = eta;
            band += 0.25 * squeak_.hpZ;
            const double onset = std::min(1.0, (av - 0.02) / 0.05);
            F = g * 0.4 * fN * std::sqrt(av) * band * onset;
        } else {
            squeak_.ridgeHz = 0.0;
        }
        // Fret-crown scrape while the bend displacement changes (strongest on wound strings)
        const double dv = std::abs(lateralDVel_);
        if (!moving && dv > 1e-4 && lateralFret_ > 0) {
            const double eta = white();
            const double aHp = std::exp(-kTwoPi * 2000.0 * dt_);
            squeak_.hpZ = aHp * (squeak_.hpZ + eta - squeak_.hpPrev);
            squeak_.hpPrev = eta;
            const double g = (p_.windingPitch > 0.0) ? 1.0 : 0.3;
            F = 0.004 * g * squeakLevel_ * 8.0 * std::min(1.0, dv / 0.1) * squeak_.hpZ;
            at = PointRef{PointKind::Fret, lateralFret_, fretX_[lateralFret_], 0.0};
        }
        squeak_.lastF = F;
        if (F != 0.0) pushForce(fr, at, 0.4 * F, 0.6 * F);
    }
    double white() {
        rng_ = rng_ * 6364136223846793005ULL + 1442695040888963407ULL;
        // Uniform [-1, 1) scaled to unit variance
        const double u = static_cast<double>((rng_ >> 11) & ((1ULL << 53) - 1)) / 9007199254740992.0;
        return std::sqrt(3.0) * (2.0 * u - 1.0);
    }
    // Simper TPT state-variable band-pass with unit peak gain
    double svfBand(int i, double fc, double Q, double x) {
        const double g = std::tan(kPi * fc * dt_);
        const double kq = 1.0 / Q;
        const double a1 = 1.0 / (1.0 + g * (g + kq));
        const double a2 = g * a1;
        const double a3 = g * a2;
        const double v3 = x - squeak_.ic2[i];
        const double v1 = a1 * squeak_.ic1[i] + a2 * v3;
        const double v2 = squeak_.ic2[i] + a2 * squeak_.ic1[i] + a3 * v3;
        squeak_.ic1[i] = 2.0 * v1 - squeak_.ic1[i];
        squeak_.ic2[i] = 2.0 * v2 - squeak_.ic2[i];
        return kq * v1;
    }

    StringParams p_{};
    double dt_ = 1.0 / 96000.0, L_ = 0.65, mu_ = 1e-3, T0_ = 70.0, tMax_ = 100.0;
    std::array<double, kNumFrets + 1> fretX_{}, padX_{}, crownY_{}, crownOff_{};
    int nAnchors_ = 2;

    std::array<FingerSlot, kMaxFingers> fingers_{};
    int hammerSlot_ = -1;
    double driveRise_ = 0.003; // per-step rise of a hammering finger's drive force (4 ms)
    int strikeFret_ = 0;     // slap/pop: extra contact fret under the strike point
    double strikeT_ = 0.0;   // remaining strike-contact time (s)
    bool targetContact_ = false;
    std::array<DynPoint, kNumDynPoints> dyn_{};
    PluckExciter pluck_{}, aux_{};
    bool auxActive_ = false;
    HarmonicTouch harm_{};
    FrettedSlide slide_{};
    Bottleneck bottleneck_{};
    PullHook pull_{};
    Vibrato vib_{};
    VibratoMode vibMode_ = VibratoMode::Transverse;
    Squeak squeak_{};
    uint64_t rng_ = 0x2545F4914F6CDD1DULL;

    double palmMute_ = 0.0, palmDist_ = 0.018;
    double lhMute_ = 0.0, lhMuteTarget_ = 0.0;
    double squeakLevel_ = 0.5;

    double bendTarget_ = 0.0, bendCur_ = 0.0, tensionOffset_ = 0.0;
    double pressCents_ = 0.0, pressCentsTarget_ = 0.0;
    double tensionNow_ = 70.0, z0_ = 1.0, bendTensionInc_ = 0.0;
    bool tensionDirty_ = true;
    double lateralD_ = 0.0, lateralDPrev_ = 0.0, lateralDVel_ = 0.0;
    int lateralFret_ = 0;
    double chokeCoef_ = 0.0;
    int chokeFret_ = 0;
    int lastBase_ = -1, lastExtra_ = -1, lastStrike_ = 0;
    bool obstacleDirty_ = true;
    double preload_ = 0.0, dTRest_ = 0.0, dTLast_ = 0.0;
    std::array<Landing, kMaxFingers> landing_{};
    bool refretPending_ = false;
    RestShape refretFrom_{}, refretTo_{};

public:
    unsigned droppedRequests_ = 0;
};

} // namespace pg
