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

struct LoopSettings {
    bool enabled = false;
    double startSec = 0.0;
    double endSec = 0.0;       // if <= startSec + 0.05, loops full song [0, duration]
    bool progressive = false;  // Speed Trainer: gradually ramp speed each N loop passes
    double startSpeed = 0.70;
    double endSpeed = 1.00;
    double stepSpeed = 0.10;
    int repeatsPerStep = 1;
};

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
        loop_.enabled = false;
        loop_.startSec = 0.0;
        loop_.endSec = 0.0;
        loopPass_ = 0;
        loopTotalPasses_ = 0;
        ++clockGen_;
        curve_.fill(-1);
        fret_.fill(-1);
    }
    const CompiledTab* tab() const { return tab_; }

    double effectiveLoopStart() const {
        if (!tab_) return 0.0;
        if (loop_.endSec > loop_.startSec + 0.05) return std::clamp(loop_.startSec, 0.0, tab_->duration);
        return 0.0;
    }
    double effectiveLoopEnd() const {
        if (!tab_) return 0.0;
        if (loop_.endSec > loop_.startSec + 0.05) return std::clamp(loop_.endSec, 0.0, tab_->duration);
        return tab_->duration;
    }
    bool loopActive() const {
        return loop_.enabled && tab_ && (effectiveLoopEnd() > effectiveLoopStart() + 0.05);
    }

    void setLoop(GuitarEngine& engine, const LoopSettings& rawCfg, bool resetProgress = false) {
        LoopSettings cfg = rawCfg;
        cfg.startSec = std::max(0.0, cfg.startSec);
        cfg.endSec = std::max(0.0, cfg.endSec);
        cfg.startSpeed = std::clamp(cfg.startSpeed, 0.25, 1.50);
        cfg.endSpeed = std::clamp(cfg.endSpeed, 0.25, 1.50);
        cfg.stepSpeed = std::clamp(cfg.stepSpeed, 0.01, 0.50);
        cfg.repeatsPerStep = std::clamp(cfg.repeatsPerStep, 1, 16);

        const bool wasProgressive = loop_.progressive;
        const bool rangeChanged = (std::abs(cfg.startSec - loop_.startSec) > 1e-4 ||
                                   std::abs(cfg.endSec - loop_.endSec) > 1e-4);
        loop_ = cfg;

        if (loop_.progressive && (resetProgress || !wasProgressive || rangeChanged)) {
            speed_ = loop_.startSpeed;
            loopPass_ = 0;
            loopTotalPasses_ = 0;
        } else if (!loop_.progressive) {
            loopPass_ = 0;
        }

        if (loopActive()) {
            const double ls = effectiveLoopStart();
            const double le = effectiveLoopEnd();
            if (resetProgress || time_ >= le - 1e-4 || (playing_ && time_ < ls - 0.01)) {
                releaseAll(engine);
                seekTimeOnly(ls);
                ++clockGen_;
            }
        }
    }

    void resetTrainerProgress(GuitarEngine& engine, bool seekToLoopStart = true) {
        loopPass_ = 0;
        loopTotalPasses_ = 0;
        if (loop_.progressive) speed_ = loop_.startSpeed;
        if (seekToLoopStart && loopActive()) {
            releaseAll(engine);
            seekTimeOnly(effectiveLoopStart());
            ++clockGen_;
        }
    }

    void play() {
        if (!tab_) return;
        if (loopActive()) {
            const double ls = effectiveLoopStart();
            const double le = effectiveLoopEnd();
            if (time_ < ls - 0.01 || time_ >= le - 0.01) {
                seekTimeOnly(ls);
                ++clockGen_;
            }
        } else if (time_ >= tab_->duration) {
            seekTimeOnly(0.0);
            ++clockGen_;
        }
        playing_ = true;
    }
    void pause(GuitarEngine& engine) { if (playing_) { playing_ = false; releaseAll(engine); } }
    void stop(GuitarEngine& engine) {
        playing_ = false;
        releaseAll(engine);
        loopPass_ = 0;
        loopTotalPasses_ = 0;
        if (loop_.progressive) speed_ = loop_.startSpeed;
        const double target = loopActive() ? effectiveLoopStart() : 0.0;
        seekTimeOnly(target);
        ++clockGen_;
    }
    void seek(GuitarEngine& engine, double t) { releaseAll(engine); seekTimeOnly(t); ++clockGen_; }
    void setSpeed(double s) { speed_ = std::clamp(s, 0.1, 2.0); }
    void setPluckStyle(PluckStyle s) { style_ = s; }
    void setPickPosition(double p) { pickPos_ = std::clamp(p, 0.12, 0.95); }
    void setUserPalm(double p) { userPalm_ = std::clamp(p, 0.0, 1.0); }

    bool playing() const { return playing_; }
    double time() const { return time_; }
    double speed() const { return speed_; }
    uint32_t clockGen() const { return clockGen_; }
    int loopPass() const { return loopPass_; }
    int loopTotalPasses() const { return loopTotalPasses_; }
    const LoopSettings& loopSettings() const { return loop_; }
    int stringFret(int s) const { return (s >= 0 && s < kMaxStrings) ? fret_[s] : -1; }

    // Call once per host sample, before engine.stepHostSample()
    void tick(GuitarEngine& engine) {
        if (!playing_ || !tab_) return;
        time_ += dt_ * speed_;
        const auto& acts = tab_->actions;

        if (loopActive()) {
            const double ls = effectiveLoopStart();
            const double le = effectiveLoopEnd();
            while (next_ < acts.size() && acts[next_].t <= time_ && acts[next_].t < le - 1e-6) {
                apply(engine, acts[next_++]);
            }
            if (time_ >= le) {
                const double overflow = std::min(time_ - le, 0.01);
                releaseAll(engine);
                ++loopTotalPasses_;
                if (loop_.progressive) {
                    ++loopPass_;
                    if (loopPass_ >= loop_.repeatsPerStep) {
                        loopPass_ = 0;
                        if (loop_.startSpeed <= loop_.endSpeed) {
                            speed_ = std::min(loop_.endSpeed, std::round((speed_ + loop_.stepSpeed) * 1000.0) / 1000.0);
                        } else {
                            speed_ = std::max(loop_.endSpeed, std::round((speed_ - loop_.stepSpeed) * 1000.0) / 1000.0);
                        }
                    }
                }
                seekTimeOnly(ls);
                time_ = ls + overflow;
                ++clockGen_;
                while (next_ < acts.size() && acts[next_].t <= time_ && acts[next_].t < le - 1e-6) {
                    apply(engine, acts[next_++]);
                }
            }
            if (++bendCounter_ >= 16) {
                bendCounter_ = 0;
                for (int s = 0; s < engine.numCourses(); ++s) if (curve_[s] >= 0) engine.setBendSemitones(s, evalCurve(curve_[s]));
            }
            return;
        }

        while (next_ < acts.size() && acts[next_].t <= time_) apply(engine, acts[next_++]);
        if (++bendCounter_ >= 16) {
            bendCounter_ = 0;
            for (int s = 0; s < engine.numCourses(); ++s) if (curve_[s] >= 0) engine.setBendSemitones(s, evalCurve(curve_[s]));
        }
        if (next_ >= acts.size() && time_ > tab_->duration + 2.5) playing_ = false; // let the last chord ring out
    }

private:
    void seekTimeOnly(double t) {
        time_ = std::max(0.0, t);
        next_ = 0;
        if (!tab_) return;
        const auto& acts = tab_->actions;
        const double key = std::max(0.0, time_ - 1e-6);
        next_ = static_cast<size_t>(std::lower_bound(acts.begin(), acts.end(), key,
                                                     [](const Action& a, double v) { return a.t < v; }) - acts.begin());
    }

    void releaseAll(GuitarEngine& engine) {
        for (int s = 0; s < engine.numCourses(); ++s) release(engine, s);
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
            const auto& sp = engine.courseParams(s);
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
    LoopSettings loop_{};
    int loopPass_ = 0;
    int loopTotalPasses_ = 0;
    uint32_t clockGen_ = 0;
    PluckStyle style_ = PluckStyle::MediumPick;
    std::array<int, kMaxStrings> curve_{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    std::array<int, kMaxStrings> fret_{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
};

} // namespace pg::tab
