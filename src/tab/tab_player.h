#pragma once

// Real-time tab player: walks a CompiledTab's sorted action list once per host sample and
// drives the physical engine directly (frets, plucks, hammer-ons, slides, bend curves,
// harmonics, mutes). No allocation, no locks: the CompiledTab is built and owned elsewhere
// and must outlive its use here (the app retires it only after the audio thread lets go).

#include "core/guitar_engine.h"
#include "tab/tab_compiler.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace pg::tab {

class TabPlayer {
public:
    void init(double hostSampleRate) { dt_ = 1.0 / hostSampleRate; }

    // Load a tab (or nullptr to unload). Position goes to the start, playback stops.
    void setTab(GuitarEngine& engine, const CompiledTab* tab) {
        if (tab_) releaseAll(engine);
        tab_ = tab;
        time_ = 0.0;
        next_ = 0;
        playing_ = false;
        curve_.fill(-1);
        fret_.fill(-1);
    }
    const CompiledTab* tab() const { return tab_; }

    void play() { if (tab_) { if (time_ >= tab_->duration) seekTimeOnly(0.0); playing_ = true; } }
    void pause(GuitarEngine& engine) { if (playing_) { playing_ = false; releaseAll(engine); } }
    void stop(GuitarEngine& engine) { playing_ = false; releaseAll(engine); seekTimeOnly(0.0); }
    void seek(GuitarEngine& engine, double t) { releaseAll(engine); seekTimeOnly(t); }
    void setSpeed(double s) { speed_ = std::clamp(s, 0.1, 2.0); }
    void setPluckStyle(PluckStyle s) { style_ = s; }
    void setPickPosition(double p) { pickPos_ = std::clamp(p, 0.12, 0.95); }
    void setUserPalm(double p) { userPalm_ = std::clamp(p, 0.0, 1.0); }

    bool playing() const { return playing_; }
    double time() const { return time_; }
    double speed() const { return speed_; }
    int stringFret(int s) const { return GuitarEngine::validString(s) ? fret_[s] : -1; }

    // Call once per host sample, before engine.stepHostSample()
    void tick(GuitarEngine& engine) {
        if (!playing_ || !tab_) return;
        time_ += dt_ * speed_;
        const auto& acts = tab_->actions;
        while (next_ < acts.size() && acts[next_].t <= time_) apply(engine, acts[next_++]);
        if (++bendCounter_ >= 16) {
            bendCounter_ = 0;
            for (int s = 0; s < kNumStrings; ++s) if (curve_[s] >= 0) engine.setBendSemitones(s, evalCurve(curve_[s]));
        }
        if (next_ >= acts.size() && time_ > tab_->duration + 2.5) playing_ = false; // let the last chord ring out
    }

private:
    void seekTimeOnly(double t) {
        time_ = std::max(0.0, t);
        next_ = 0;
        if (!tab_) return;
        const auto& acts = tab_->actions;
        next_ = static_cast<size_t>(std::lower_bound(acts.begin(), acts.end(), time_,
                                                     [](const Action& a, double v) { return a.t < v; }) - acts.begin());
    }

    void releaseAll(GuitarEngine& engine) {
        for (int s = 0; s < kNumStrings; ++s) release(engine, s);
    }
    void release(GuitarEngine& engine, int s) {
        engine.setLeftHandMute(s, 0.55);
        engine.setVibrato(s, 0.0, kVibRate);
        engine.setBendSemitones(s, 0.0);
        curve_[s] = -1;
        fret_[s] = -1;
    }

    double evalCurve(int c) const {
        const BendCurve& bc = tab_->curves[static_cast<size_t>(c)];
        const CurvePoint* p = tab_->curvePts.data() + bc.first;
        if (bc.count <= 0) return 0.0;
        if (time_ <= p[0].t) return p[0].semis;
        for (int i = 1; i < bc.count; ++i) {
            if (time_ <= p[i].t) {
                const double span = p[i].t - p[i - 1].t;
                const double u = (span > 0) ? (time_ - p[i - 1].t) / span : 1.0;
                return p[i - 1].semis + u * (p[i].semis - p[i - 1].semis);
            }
        }
        return p[bc.count - 1].semis;
    }

    PluckStyle styleOf(uint8_t st) const { return (st == kStyleDefault) ? style_ : static_cast<PluckStyle>(std::min<int>(st, 5)); }

    void apply(GuitarEngine& engine, const Action& a) {
        const int s = a.s;
        switch (a.op) {
        case Op::Fret:
            if (engine.art(s).bottleneckOn()) engine.setBottleneck(s, false, 1.0);
            engine.setLeftHandMute(s, 0.0);
            engine.setFret(s, a.fret, 1.0);
            fret_[s] = a.fret;
            break;
        case Op::Pluck: {
            const double jitter = 0.006 * (s - 2.5);
            engine.pluckString(s, makePluckPreset(styleOf(a.style), std::clamp<double>(a.a, 0.05, 1.0),
                                                  pickPos_ + jitter, a.flag != 0));
            break;
        }
        case Op::Harmonic:
            engine.playHarmonic(s, static_cast<HarmonicType>(a.fret), a.idx, std::clamp<double>(a.a, 0.05, 1.0), styleOf(a.style));
            break;
        case Op::Hammer: {
            engine.setLeftHandMute(s, 0.0);
            const int cur = engine.speakingFret(s);
            if (a.fret > cur) engine.hammerOn(s, a.fret, a.a);
            else if (a.fret < cur) engine.pullOff(s, a.fret, a.a);
            fret_[s] = a.fret;
            break;
        }
        case Op::Tap:
            engine.setLeftHandMute(s, 0.0);
            engine.tap(s, a.fret, a.a);
            fret_[s] = a.fret;
            break;
        case Op::SlideTo:
            engine.slideTo(s, a.fret, std::max(0.01, a.a / speed_));
            fret_[s] = a.fret;
            break;
        case Op::DeadMute: {
            const auto& sp = engine.stringParams()[s];
            engine.setFret(s, 0, 1.0);
            engine.setLeftHandMute(s, 1.0, (a.fret > 0) ? sp.padPosition(a.fret) + 4.0e-3 : 0.293 * sp.length);
            fret_[s] = -1;
            break;
        }
        case Op::Release:
            release(engine, s);
            break;
        case Op::Vibrato:
            engine.setVibrato(s, (engine.speakingFret(s) > 0) ? a.a : 0.0, kVibRate);
            break;
        case Op::Palm:
            engine.setPalmMute(s, std::max<double>(a.a, userPalm_));
            break;
        case Op::Bend:
            curve_[s] = a.idx;
            engine.setBendSemitones(s, (a.idx >= 0) ? evalCurve(a.idx) : 0.0);
            break;
        case Op::AllOff:
            releaseAll(engine);
            break;
        }
    }

    static constexpr double kVibRate = 5.5;
    const CompiledTab* tab_ = nullptr;
    double dt_ = 1.0 / 48000.0;
    double time_ = 0.0, speed_ = 1.0, pickPos_ = 0.82, userPalm_ = 0.0;
    size_t next_ = 0;
    bool playing_ = false;
    int bendCounter_ = 0;
    PluckStyle style_ = PluckStyle::MediumPick;
    std::array<int, kNumStrings> curve_{-1, -1, -1, -1, -1, -1};
    std::array<int, kNumStrings> fret_{-1, -1, -1, -1, -1, -1};
};

} // namespace pg::tab
