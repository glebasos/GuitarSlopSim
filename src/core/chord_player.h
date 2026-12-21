#pragma once

// Plays a loop of chords with a strumming or picking pattern, sample by sample, through the
// performance layer's strum engine (so strokes, chucks and chokes are the same physical gestures
// as in MIDI strum mode). Audio thread only; fixed-size state, no allocation.

#include "chord_library.h"
#include "guitar_engine.h"
#include "performance_layer.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace pg {

// One bar in sixteenths. D / d = down (strong / light), U / u = up, b = down on the bass strings,
// x = muted chuck, c = choke, 1 / 2 = lowest / second sounding string, e / h / g = highest three
struct StrumPattern { const char* name; const char* grid; };
constexpr int kNumStrumPatterns = 9;
constexpr StrumPattern kStrumPatterns[kNumStrumPatterns] = {
    {"Once per chord",      "D..............."},
    {"Quarter notes",       "D...d...D...d..."},
    {"Folk (D DU UDU)",     "D...D.u...u.D.u."},
    {"Eighths, down-up",    "D.u.d.u.D.u.d.u."},
    {"Eighths, all down",   "D.d.D.d.D.d.D.d."},
    {"Bass and strum",      "1...D.u.2...D.u."},
    {"Offbeat (2 and 4)",   "....D.c.....D.c."},
    {"Funk sixteenths",     "D.xuxuD.x.uxDuxu"},
    {"Fingerpicking",       "1.g.h.e.2.g.h.g."},
};

struct ChordSequence { // what the loop plays, handed over whole by the UI
    std::array<ChordFrets, ChordBook::kMaxSteps> frets{};
    std::array<int, ChordBook::kMaxSteps> beats{};
    int count = 0;
};
inline ChordSequence makeSequence(const ChordBook& b) {
    ChordSequence q;
    q.count = std::clamp(b.numSteps, 0, ChordBook::kMaxSteps);
    for (int k = 0; k < q.count; ++k) {
        q.frets[k] = b.pads[std::clamp(b.steps[k].pad, 0, ChordBook::kPads - 1)];
        q.beats[k] = std::clamp(b.steps[k].beats, 1, 16);
    }
    return q;
}

class ChordPlayer {
public:
    // Also after an engine re-init: a running loop carries on
    void init(double hostFs) { fs_ = hostFs; dirty_ = true; }

    void setTempo(double bpm) { bpm_ = std::clamp(bpm, 30.0, 300.0); }
    void setPattern(int p) { pattern_ = std::clamp(p, 0, kNumStrumPatterns - 1); }
    void setSwing(double s) { swing_ = std::clamp(s, 0.0, 1.0); }
    void setLevel(double v) { level_ = std::clamp(v, 0.1, 1.0); }
    void setRepeat(bool r) { repeat_ = r; }

    // Takes effect at once, also while playing: the loop keeps its place
    void setSequence(const ChordSequence& q) {
        seq_ = q;
        dirty_ = true;
        if (step_ >= seq_.count) { step_ = 0; pos_ = 0.0; slot_ = 0; left_ = false; }
    }

    void play() {
        if (seq_.count <= 0) return;
        playing_ = true;
        dirty_ = true;
        left_ = false;
        step_ = slot_ = 0;
        pos_ = 0.0;
    }
    void stop(GuitarEngine& engine, PerformanceLayer& perf) {
        if (!playing_) return;
        playing_ = false;
        perf.strumAction(engine, StrumAction::Choke, level_);
    }
    bool playing() const { return playing_; }
    int step() const { return step_; }
    double stepPhase() const { return seq_.count > 0 ? std::clamp(pos_ / seq_.beats[step_], 0.0, 1.0) : 0.0; }

    void tick(GuitarEngine& engine, PerformanceLayer& perf) {
        if (!playing_) return;
        if (seq_.count <= 0) { stop(engine, perf); return; }
        if (dirty_) {
            dirty_ = false;
            perf.setChordShape(engine, shape(engine, step_));
        }
        const int beats = seq_.beats[step_];
        while (slot_ < 4 * beats && pos_ >= slotBeat(slot_)) { strike(engine, perf, slot_, beats); ++slot_; }
        const double lead = std::min(kLeaveSec * bpm_ / 60.0, 0.2); // beats
        if (!left_ && pos_ >= beats - lead) {
            left_ = true;
            if (step_ + 1 < seq_.count || repeat_) perf.leaveChordFor(engine, shape(engine, (step_ + 1) % seq_.count));
        }
        pos_ += bpm_ / (60.0 * fs_);
        if (pos_ >= beats) {
            pos_ -= beats;
            slot_ = 0;
            dirty_ = true;
            left_ = false;
            if (++step_ >= seq_.count) {
                step_ = 0;
                if (!repeat_) { playing_ = false; pos_ = 0.0; } // the last chord rings out
            }
        }
    }

private:
    static constexpr double kLeaveSec = 0.060; // how long before a chord change the fingers let go

    std::array<int, kMaxStrings> shape(const GuitarEngine& engine, int step) const {
        int open[kMaxStrings];
        const int nc = engine.numCourses();
        for (int c = 0; c < nc; ++c) open[c] = engine.courseParams(c).midiNoteOpen;
        return shapeForInstrument(seq_.frets[step], open, nc);
    }

    // Swing moves the off-beat eighth from the middle of the beat towards the last triplet
    double slotBeat(int k) const {
        const double f = 0.25 * (k % 4), mid = 0.5 + swing_ / 6.0;
        return k / 4 + (f <= 0.5 ? f * 2.0 * mid : mid + (f - 0.5) * 2.0 * (1.0 - mid));
    }

    void strike(GuitarEngine& engine, PerformanceLayer& perf, int slot, int beats) {
        const char* grid = kStrumPatterns[pattern_].grid;
        char c = grid[slot % 16];
        if (slot == 0) { // a chord too short for the pattern to reach its first stroke still sounds
            bool any = false;
            for (int k = 0; k < std::min(16, 4 * beats); ++k) any = any || (grid[k] != '.' && grid[k] != 'c');
            if (!any) c = 'D';
        }
        if (pattern_ == 0 && slot > 0) c = '.';
        const double v = level_;
        switch (c) {
        case 'D': perf.strumAction(engine, StrumAction::DownForce, v); break;
        case 'd': perf.strumAction(engine, StrumAction::DownForce, 0.80 * v); break;
        case 'U': perf.strumAction(engine, StrumAction::Up, 0.92 * v); break;
        case 'u': perf.strumAction(engine, StrumAction::Up, 0.76 * v); break;
        case 'b': perf.strumAction(engine, StrumAction::DownBass, 0.92 * v); break;
        case 'x': perf.strumAction(engine, StrumAction::Chuck, 0.70 * v); break;
        case 'c': perf.strumAction(engine, StrumAction::Choke, v); break;
        case '1': case '2': pick(engine, perf, c - '1', false, v); break;
        case 'e': pick(engine, perf, 0, true, 0.86 * v); break;
        case 'h': pick(engine, perf, 1, true, 0.82 * v); break;
        case 'g': pick(engine, perf, 2, true, 0.80 * v); break;
        default: break;
        }
    }
    // n-th sounding string of the shape, counted from the bass or from the treble side
    static void pick(GuitarEngine& engine, PerformanceLayer& perf, int n, bool fromTop, double vel) {
        int s[kMaxStrings], k = 0;
        for (int c = 0; c < engine.numCourses(); ++c) if (perf.strumFret(c) >= 0) s[k++] = c;
        if (k == 0) return;
        n = std::min(n, k - 1);
        perf.pickChordString(engine, s[fromTop ? k - 1 - n : n], vel);
    }

    ChordSequence seq_{};
    double fs_ = 48000.0, bpm_ = 96.0, swing_ = 0.0, level_ = 0.65;
    int pattern_ = 2;
    bool repeat_ = true, playing_ = false, dirty_ = true, left_ = false;
    int step_ = 0, slot_ = 0;
    double pos_ = 0.0; // beats into the current step
};

} // namespace pg
