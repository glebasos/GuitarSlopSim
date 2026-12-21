#pragma once

#include "guitar_types.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pg {

enum class PluckStyle {
    StiffPick,      // Fast slip/release, narrow width, crisp attack
    MediumPick,     // Balanced acoustic/electric strumming pick
    FingerNail,     // Classical flesh + nail hybrid release
    FingerFlesh,    // Warm thumb/flesh pluck (wide width, slower release)
    Slap,           // Thumb slap: fast, wide, DOWNWARD strike that drives the string into the frets
    Pop             // Pop / Bartok pizzicato: vertical upward pull, rebound slams the upper frets
};

struct PluckEvent {
    double posNorm = 0.80;      // beta = x_p / L (0.80 = near soundhole/neck; 0.90 = near bridge)
    double forceN = 2.5;        // Peak plucking force (N), ~0.4 (pp) to ~5 (ff)
    // Pull direction from the top's normal (0 = pure V, pi/2 = pure H). A pick or finger pulls the
    // string mostly ACROSS the strings (~55-65 deg); steeper pulls throw it into the frets.
    double angleRad = 1.0;
    double widthM = 3.0e-3;     // Spatial contact half-width w_p (m)
    double attackSec = 4.5e-3;  // Stick/loading phase duration (s)
    double releaseSec = 0.55e-3;// Slip/release duration tau_r (s)
    double contactDamp = 3.5;   // Pick-string damping during contact (Ns/m) for passive re-strike
    double scrapeLevel = 0.015; // Micro-friction slip noise amplitude (N)
    bool downstroke = true;     // Alternates polarity & subtle vertical angle
};

inline PluckEvent makePluckPreset(PluckStyle style, double velocity01,
                                  double posNorm = 0.82, bool downstroke = true) {
    PluckEvent e;
    e.posNorm = std::clamp(posNorm, 0.08, 0.96);
    double v = std::clamp(velocity01, 0.05, 1.0);
    // Playing-force curve: 0.6 N (v 0.2), 1.8 N (0.6), 3.2 N (0.8), 5.2 N (1.0). Normal playing
    // (v <= 0.8) rings clear of the frets at the preset action; only a hard dig-in slaps them.
    e.forceN = 0.3 + 1.2 * v + 3.7 * v * v * v;
    // Digging in also turns the stroke toward the top (up to ~10 deg at full velocity)
    const double dig = 0.18 * std::max(0.0, v - 0.85) / 0.15;
    e.downstroke = downstroke;

    // Release times: the string slides off a pick edge in 0.1-0.5 ms and off a fingertip in about
    // 1 ms, faster when played harder: the pick, not the frets, sets the brightness. Below
    // ~0.28 ms the medium pick only adds 4-10 kHz click to the attack, not brightness to the ring.
    switch (style) {
    case PluckStyle::StiffPick:
        e.widthM = 1.5e-3;
        e.attackSec = 3.0e-3 - 1.2e-3 * v;
        e.releaseSec = 0.26e-3 - 0.14e-3 * v;
        e.angleRad = downstroke ? 0.98 : 1.12;
        e.contactDamp = 5.0;
        e.scrapeLevel = 0.025 * v;
        e.angleRad -= dig;
        break;
    case PluckStyle::MediumPick:
        e.widthM = 2.2e-3;
        e.attackSec = 4.2e-3 - 1.5e-3 * v;
        e.releaseSec = 0.48e-3 - 0.20e-3 * v;
        e.angleRad = downstroke ? 1.00 : 1.14;
        e.contactDamp = 4.0;
        e.scrapeLevel = 0.018 * v;
        e.angleRad -= dig;
        break;
    case PluckStyle::FingerNail:
        e.widthM = 3.5e-3;
        e.attackSec = 6.0e-3 - 2.0e-3 * v;
        e.releaseSec = 0.66e-3 - 0.26e-3 * v;
        e.angleRad = 0.85; // free stroke: the fingertip also presses the string toward the top
        e.contactDamp = 6.5;
        e.scrapeLevel = 0.012 * v;
        e.angleRad -= dig;
        break;
    case PluckStyle::FingerFlesh:
        e.widthM = 6.5e-3;
        e.attackSec = 7.5e-3 - 2.0e-3 * v;
        e.releaseSec = 1.5e-3 - 0.5e-3 * v;
        e.angleRad = 0.95;
        e.contactDamp = 9.0;
        e.scrapeLevel = 0.005 * v;
        break;
    case PluckStyle::Slap:
        // Research doc Sec. 6.3: F_max 6-14 N, 5-15 deg from vertical, thumb half-width ~8 mm.
        // downstroke = false makes the vertical force negative (toward the fretboard).
        e.forceN = 6.0 + 8.0 * v * v;
        e.widthM = 8.0e-3;
        e.attackSec = 0.9e-3 - 0.3e-3 * v;
        e.releaseSec = 0.35e-3;
        e.angleRad = 0.17;
        e.downstroke = false;
        // The contact damper is referenced to a fixed point, but the thumb travels down with the
        // string at 1-3 m/s: a pick-like 8 Ns/m (~10 Z0 on E2) would hold the string back and
        // keep it off the frets. ~2 Z0 of a wound string models the soft, moving thumb pad.
        e.contactDamp = 1.5;
        e.scrapeLevel = 0.01 * v;
        break;
    case PluckStyle::Pop:
        // Pure vertical upward pull then release: the string rebounds into the upper frets
        e.forceN = 2.5 + 5.5 * v * v;
        e.widthM = 5.0e-3;
        e.attackSec = 6.0e-3 - 2.0e-3 * v;
        e.releaseSec = 0.30e-3;
        e.angleRad = 0.09;
        e.downstroke = true;
        e.contactDamp = 5.0;
        e.scrapeLevel = 0.008 * v;
        break;
    }
    return e;
}

// Stateful real-time biomechanical pluck exciter (zero allocations)
class PluckExciter {
public:
    void trigger(const PluckEvent& ev) {
        ev_ = ev;
        t_ = 0.0;
        active_ = true;
    }

    void reset() {
        active_ = false;
        t_ = 0.0;
    }

    bool isActive() const { return active_; }
    const PluckEvent& event() const { return ev_; }

    struct Sample {
        double forceV = 0.0;     // Vertical force (N)
        double forceH = 0.0;     // Horizontal force (N)
        double dampTouch = 0.0;  // Passive contact damping (Ns/m) during stick phase
    };

    Sample step(double dt) {
        Sample out{};
        if (!active_) return out;

        const double tAtt = std::max(dt, ev_.attackSec);
        const double tRel = std::max(dt, ev_.releaseSec);
        const double sign = ev_.downstroke ? 1.0 : -1.0;

        double env = 0.0;
        double dampEnv = 0.0;
        double scrape = 0.0;

        if (t_ < tAtt) {
            // Smooth stick-deformation ramp (half-raised cosine)
            double u = t_ / tAtt;
            env = 0.5 * (1.0 - std::cos(kPi * u));
            dampEnv = env;
        } else if (t_ < tAtt + tRel) {
            // Fast slip/release transient off the pick bevel / fingernail
            double u = (t_ - tAtt) / tRel;
            env = 0.5 * (1.0 + std::cos(kPi * u));
            dampEnv = 0.35 * env;
            // Deterministic band-shaped friction micro-transient during slip
            double slipVel = std::sin(kPi * u);
            rngState_ = rngState_ * 6364136223846793005ULL + 1442695040888963407ULL;
            double white = (static_cast<double>((rngState_ >> 33) & 0x7FFFFFFF) / 1073741823.5) - 1.0;
            scrapeLp_ = 0.65 * scrapeLp_ + 0.35 * white;
            scrape = ev_.scrapeLevel * slipVel * (white - 0.5 * scrapeLp_);
        } else {
            active_ = false;
            return out;
        }

        double fMag = ev_.forceN * env + scrape;
        // Vertical push (downstroke pulls slightly toward top or away depending on angle)
        out.forceV = sign * fMag * std::cos(ev_.angleRad);
        out.forceH = sign * fMag * std::sin(ev_.angleRad);
        out.dampTouch = ev_.contactDamp * dampEnv;

        t_ += dt;
        return out;
    }

private:
    PluckEvent ev_{};
    double t_ = 0.0;
    bool active_ = false;
    uint64_t rngState_ = 0x9E3779B97F4A7C15ULL;
    double scrapeLp_ = 0.0;
};

} // namespace pg
