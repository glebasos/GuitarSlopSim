#pragma once

#include "guitar_engine.h"
#include "guitar_types.h"
#include "pluck_exciter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace pg {

// Expressive Guitarist Performance Layer (MIDI / MPE / Tablature -> Physical Engine)
// Zero dynamic allocations on the audio thread.
class PerformanceLayer {
public:
    struct PendingAction {
        bool active = false;
        int64_t triggerSample = 0;
        int stringIdx = 0;
        int fret = 0;
        bool doPluck = true;
        PluckEvent pluck{};
    };

    static constexpr int kMaxPending = 64;

    void init(double hostSampleRate) {
        hostFs_ = hostSampleRate;
        reset();
    }

    void reset() {
        sampleClock_ = 0;
        handFretPos_ = 2.0;
        nextDownstroke_ = true;
        sustainPedal_ = false;
        pickPosNorm_ = 0.82;
        pluckStyle_ = PluckStyle::MediumPick;
        for (int s = 0; s < kNumStrings; ++s) {
            stringMidi_[s] = -1;
            stringFret_[s] = 0;
            stringAge_[s] = 0;
            stringMuted_[s] = false;
        }
        for (auto& p : pending_) p.active = false;
    }

    void setPluckStyle(PluckStyle style) { pluckStyle_ = style; }
    void setPickPosition(double posNorm) { pickPosNorm_ = std::clamp(posNorm, 0.12, 0.95); }
    void setSustainPedal(bool down) { sustainPedal_ = down; }
    void setHandPosition(double fret) { handFretPos_ = std::clamp(fret, 0.0, 17.0); }

    // Schedule a physical chord strum across strings (frets[s] < 0 means muted/skipped string)
    void strumChord(GuitarEngine& engine,
                    const std::array<int, kNumStrings>& frets,
                    bool downstroke,
                    double strumDurationMs,
                    double velocity01,
                    PluckStyle style) {
        // Count sounded strings
        int order[kNumStrings];
        int count = 0;
        if (downstroke) {
            for (int s = 0; s < kNumStrings; ++s) if (frets[s] >= 0) order[count++] = s;
        } else {
            for (int s = kNumStrings - 1; s >= 0; --s) if (frets[s] >= 0) order[count++] = s;
        }

        // Mute skipped strings gently with left hand
        for (int s = 0; s < kNumStrings; ++s) {
            if (frets[s] < 0) {
                engine.setPalmMute(s, 0.92);
                stringMuted_[s] = true;
            } else {
                engine.setPalmMute(s, 0.0);
                stringMuted_[s] = false;
                engine.setFret(s, frets[s], 1.0);
                stringFret_[s] = frets[s];
                stringMidi_[s] = engine.stringParams()[s].midiNoteOpen + frets[s];
            }
        }

        if (count == 0) return;
        const double stepSec = (count > 1) ? ((strumDurationMs * 1.0e-3) / (count - 1)) : 0.0;

        for (int idx = 0; idx < count; ++idx) {
            int s = order[idx];
            // Natural slight pick-position & velocity taper across a human strum
            double posJitter = 0.008 * (s - 2.5);
            double velAccent = velocity01 * (downstroke ? (1.0 - 0.04 * idx) : (0.90 + 0.02 * idx));
            PluckEvent ev = makePluckPreset(style, std::clamp(velAccent, 0.1, 1.0),
                                            pickPosNorm_ + posJitter, downstroke);
            int64_t delaySamples = static_cast<int64_t>(std::llround(idx * stepSec * hostFs_));
            scheduleAction(sampleClock_ + delaySamples, s, frets[s], true, ev);
        }
        nextDownstroke_ = !downstroke;
    }

    // Automatic MIDI note -> best string & fret assignment
    int noteOn(GuitarEngine& engine, int midiNote, double velocity01, int preferredString = -1) {
        int bestS = -1;
        int bestFret = 0;
        double bestScore = 1e9;

        for (int s = 0; s < kNumStrings; ++s) {
            if (preferredString >= 0 && s != preferredString) continue;
            int openMidi = engine.stringParams()[s].midiNoteOpen;
            int fret = midiNote - openMidi;
            if (fret < 0 || fret > kNumFrets) continue;

            // Cost heuristic: prefer close to current hand position, prefer open strings near nut,
            // prefer free strings over interrupting a ringing note
            double dist = (fret == 0 && handFretPos_ <= 4.5) ? 0.5 : std::abs(fret - handFretPos_);
            double occupiedPenalty = (stringMidi_[s] >= 0) ? 4.5 : 0.0;
            double highFretPenalty = (fret > 15) ? 0.35 * (fret - 15) : 0.0;
            double score = dist + occupiedPenalty + highFretPenalty;
            if (score < bestScore) {
                bestScore = score;
                bestS = s;
                bestFret = fret;
            }
        }
        if (bestS < 0) return -1;

        if (bestFret > 0) {
            handFretPos_ = 0.7 * handFretPos_ + 0.3 * bestFret;
        }
        stringMidi_[bestS] = midiNote;
        stringFret_[bestS] = bestFret;
        stringAge_[bestS] = sampleClock_;
        stringMuted_[bestS] = false;

        engine.setPalmMute(bestS, 0.0);
        engine.setFret(bestS, bestFret, 1.0);
        PluckEvent ev = makePluckPreset(pluckStyle_, velocity01, pickPosNorm_, nextDownstroke_);
        nextDownstroke_ = !nextDownstroke_;
        // Tiny 1.5 ms settle for finger fretting before pick strikes if changing fret
        int64_t settle = (bestFret > 0) ? static_cast<int64_t>(0.0015 * hostFs_) : 0;
        scheduleAction(sampleClock_ + settle, bestS, bestFret, true, ev);
        return bestS;
    }

    void noteOff(GuitarEngine& engine, int midiNote) {
        if (sustainPedal_) return;
        for (int s = 0; s < kNumStrings; ++s) {
            if (stringMidi_[s] == midiNote) {
                // Realistic guitar release: soft left-hand damping on the released string
                engine.setPalmMute(s, 0.75);
                stringMidi_[s] = -1;
            }
        }
    }

    // Physical hammer-on / pull-off (legato without re-plucking!)
    void legatoFret(GuitarEngine& engine, int stringIdx, int newFret) {
        if (stringIdx < 0 || stringIdx >= kNumStrings) return;
        stringFret_[stringIdx] = std::clamp(newFret, 0, kNumFrets);
        engine.setFret(stringIdx, stringFret_[stringIdx], 1.0);
        stringMidi_[stringIdx] = engine.stringParams()[stringIdx].midiNoteOpen + stringFret_[stringIdx];
    }

    // Apply pitch bend to the most recently played fretted string (or all active strings)
    void setGlobalPitchBend(GuitarEngine& engine, double semitones) {
        int latestS = -1;
        int64_t latestAge = -1;
        for (int s = 0; s < kNumStrings; ++s) {
            if (stringMidi_[s] >= 0 && stringAge_[s] >= latestAge) {
                latestAge = stringAge_[s];
                latestS = s;
            }
        }
        if (latestS >= 0) {
            engine.setBendSemitones(latestS, semitones);
        } else {
            for (int s = 0; s < kNumStrings; ++s) engine.setBendSemitones(s, semitones);
        }
    }

    // Advance one host sample, firing any due scheduled actions
    void tick(GuitarEngine& engine) {
        for (auto& p : pending_) {
            if (p.active && sampleClock_ >= p.triggerSample) {
                engine.setFret(p.stringIdx, p.fret, 1.0);
                if (p.doPluck) {
                    engine.pluckString(p.stringIdx, p.pluck);
                }
                p.active = false;
            }
        }
        ++sampleClock_;
    }

    int64_t sampleClock() const { return sampleClock_; }

private:
    void scheduleAction(int64_t atSample, int s, int fret, bool doPluck, const PluckEvent& ev) {
        for (auto& p : pending_) {
            if (!p.active) {
                p.active = true;
                p.triggerSample = atSample;
                p.stringIdx = s;
                p.fret = fret;
                p.doPluck = doPluck;
                p.pluck = ev;
                return;
            }
        }
    }

    double hostFs_ = 48000.0;
    int64_t sampleClock_ = 0;
    double handFretPos_ = 2.0;
    bool nextDownstroke_ = true;
    bool sustainPedal_ = false;
    double pickPosNorm_ = 0.82;
    PluckStyle pluckStyle_ = PluckStyle::MediumPick;

    std::array<int, kNumStrings> stringMidi_{};
    std::array<int, kNumStrings> stringFret_{};
    std::array<int64_t, kNumStrings> stringAge_{};
    std::array<bool, kNumStrings> stringMuted_{};
    std::array<PendingAction, kMaxPending> pending_{};
};

} // namespace pg
