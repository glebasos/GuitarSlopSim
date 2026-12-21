#pragma once

// Chords for the pads, the chord builder and the loop: names, chord types, playable shapes along
// the neck, and the set of pads + loop steps (ChordBook). Shapes are always written for a 6-string
// guitar in standard tuning, low string first; shapeForInstrument() re-voices them for the others.
// findChordShapes() allocates (UI thread); everything else is safe on the audio thread.

#include "chord_voicer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace pg {

using ChordFrets = std::array<int, 6>; // -1 = muted
constexpr int kStdOpenNotes[6] = {40, 45, 50, 55, 59, 64};
constexpr int kMaxChordFret = 15;

inline const char* pitchClassName(int pc) {
    static constexpr const char* k[12] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
    return k[((pc % 12) + 12) % 12];
}

struct ChordType {
    const char* suffix; // after the root in a chord name
    const char* label;  // on the builder's button
    uint16_t tones;     // bit n = n semitones above the root
};
constexpr uint16_t chordTones(std::initializer_list<int> semis) {
    uint16_t m = 0;
    for (int s : semis) m = static_cast<uint16_t>(m | (1u << s));
    return m;
}
constexpr int kNumChordTypes = 18;
constexpr ChordType kChordTypes[kNumChordTypes] = {
    {"",      "major",  chordTones({0, 4, 7})},     {"m",    "minor", chordTones({0, 3, 7})},
    {"7",     "7",      chordTones({0, 4, 7, 10})}, {"m7",   "m7",    chordTones({0, 3, 7, 10})},
    {"maj7",  "maj7",   chordTones({0, 4, 7, 11})}, {"5",    "5 (power)", chordTones({0, 7})},
    {"sus2",  "sus2",   chordTones({0, 2, 7})},     {"sus4", "sus4",  chordTones({0, 5, 7})},
    {"7sus4", "7sus4",  chordTones({0, 5, 7, 10})}, {"6",    "6",     chordTones({0, 4, 7, 9})},
    {"m6",    "m6",     chordTones({0, 3, 7, 9})},  {"add9", "add9",  chordTones({0, 2, 4, 7})},
    {"9",     "9",      chordTones({0, 2, 4, 7, 10})}, {"m9", "m9",   chordTones({0, 2, 3, 7, 10})},
    {"maj9",  "maj9",   chordTones({0, 2, 4, 7, 11})}, {"dim", "dim", chordTones({0, 3, 6})},
    {"m7b5",  "m7b5",   chordTones({0, 3, 6, 10})}, {"aug",  "aug",   chordTones({0, 4, 8})},
};
// Chords of four or more notes are commonly played without their perfect fifth
constexpr bool fifthOptional(uint16_t tones) {
    int n = 0;
    for (int k = 0; k < 12; ++k) n += (tones >> k) & 1;
    return n >= 4 && ((tones >> 7) & 1);
}

struct ChordIdent {
    int root = -1;  // pitch class, -1 = no chord recognised
    int type = -1;  // index into kChordTypes
    int bass = -1;  // pitch class of the lowest sounding string, -1 = every string muted
};

inline ChordIdent identifyChord(const ChordFrets& f) {
    ChordIdent id;
    int mask = 0, low = 1 << 30;
    for (int s = 0; s < 6; ++s) {
        if (f[s] < 0) continue;
        const int n = kStdOpenNotes[s] + f[s];
        mask |= 1 << (n % 12);
        low = std::min(low, n);
    }
    if (!mask) return id;
    id.bass = low % 12;
    // the bass note as the root first, complete chords before ones without a fifth
    for (int k = 0; k < 12; ++k)
        for (int pass = 0; pass < 2; ++pass) {
            const int root = (id.bass + k) % 12;
            int rel = 0;
            for (int n = 0; n < 12; ++n) if ((mask >> ((root + n) % 12)) & 1) rel |= 1 << n;
            for (int t = 0; t < kNumChordTypes; ++t) {
                const int want = kChordTypes[t].tones;
                if (rel == want || (pass == 1 && fifthOptional(kChordTypes[t].tones) && rel == (want & ~(1 << 7)))) {
                    id.root = root;
                    id.type = t;
                    return id;
                }
            }
        }
    return id;
}

// "x32010"; frets above 9 are set apart: "x 10 12 12 11 10"
inline std::string chordFretText(const ChordFrets& f) {
    const bool wide = *std::max_element(f.begin(), f.end()) > 9;
    std::string s;
    for (int v : f) {
        if (wide && !s.empty()) s += ' ';
        s += v < 0 ? std::string("x") : std::to_string(v);
    }
    return s;
}

inline std::string chordName(const ChordFrets& f) {
    const ChordIdent id = identifyChord(f);
    if (id.bass < 0) return "(empty)";
    if (id.root < 0) return chordFretText(f);
    std::string s = std::string(pitchClassName(id.root)) + kChordTypes[id.type].suffix;
    if (id.bass != id.root) s += std::string("/") + pitchClassName(id.bass);
    return s;
}

struct ChordShapes {
    std::vector<ChordFrets> list; // low on the neck first
    int best = 0;                 // the one most players would grab
};

// Playable shapes with the root in the bass: one per neck position and bass string. Four fingers
// (the lowest fret may be a barre), a four-fret reach, no muted string between sounding ones.
inline ChordShapes findChordShapes(int root, int type) {
    const uint16_t tones = kChordTypes[std::clamp(type, 0, kNumChordTypes - 1)].tones;
    const bool power = tones == chordTones({0, 7});
    const uint16_t need = fifthOptional(tones) ? static_cast<uint16_t>(tones & ~(1u << 7)) : tones;
    root = ((root % 12) + 12) % 12;
    struct Cand { ChordFrets f; double score; int minFret, bassString; };
    std::vector<Cand> best;
    for (int b = 0; b < (power ? 3 : 4); ++b) {
        for (int p = 1; p <= 12; ++p) {
            const int hi = p + 3;
            int opt[6][6], nOpt[6]{};
            for (int s = b; s < 6; ++s) {
                if (s > b) opt[s][nOpt[s]++] = -1; // may only end the chord (checked below)
                auto add = [&](int f) {
                    const int iv = ((kStdOpenNotes[s] + f - root) % 12 + 12) % 12;
                    if (((tones >> iv) & 1) && (s > b || iv == 0)) opt[s][nOpt[s]++] = f;
                };
                if (p <= 2) add(0);
                for (int f = p; f <= hi && nOpt[s] < 6; ++f) add(f);
            }
            if (!nOpt[b]) continue;
            int at[6]{};
            while (true) {
                ChordFrets f;
                f.fill(-1);
                for (int s = b; s < 6; ++s) f[s] = opt[s][at[s]];
                // ---- judge
                int top = 5;
                while (top > b && f[top] < 0) --top;
                bool ok = true;
                int got = 0, fretted = 0, mn = 99, mx = 0, atMin = 0, open = 0, innerOpen = 0, firstMin = 6;
                for (int s = b; s <= top; ++s) {
                    if (f[s] < 0) { ok = false; break; }
                    got |= 1 << (((kStdOpenNotes[s] + f[s] - root) % 12 + 12) % 12);
                    if (f[s] == 0) { ++open; continue; }
                    ++fretted;
                    mx = std::max(mx, f[s]);
                    if (f[s] < mn) { mn = f[s]; atMin = 1; firstMin = s; } else if (f[s] == mn) ++atMin;
                }
                const int n = top - b + 1;
                ok = ok && (got & need) == need && (power ? n == 3 : n >= 4) && (fretted == 0 || mn == p || (p == 1 && mn <= 4));
                if (ok) {
                    bool openAfterBarre = false;
                    for (int s = firstMin; s <= top; ++s) openAfterBarre = openAfterBarre || f[s] == 0;
                    const int fingers = (atMin >= 2 && !openAfterBarre) ? fretted - atMin + 1 : fretted;
                    for (int s = b + 1; s < top; ++s) innerOpen += f[s] == 0 && f[s - 1] != 0; // groups of open strings to clear
                    ok = fingers <= 4;
                    const bool full = (got & tones) == tones;
                    const double score = n - 0.4 * fingers - (full ? 0.0 : 0.8) - 0.3 * innerOpen
                                       - 0.3 * (fretted ? mn : 0) - (fretted && mx - mn > 2 ? 1.0 : 0.0);
                    if (ok) {
                        const int key = fretted ? mn : 0;
                        auto it = std::find_if(best.begin(), best.end(), [&](const Cand& c) { return c.minFret == key && c.bassString == b; });
                        if (it == best.end()) best.push_back({f, score, key, b});
                        else if (score > it->score) { it->f = f; it->score = score; }
                    }
                }
                int s = 5;
                while (s >= b && ++at[s] >= nOpt[s]) at[s--] = 0;
                if (s < b) break;
            }
        }
    }
    std::stable_sort(best.begin(), best.end(), [](const Cand& a, const Cand& b) { return a.minFret != b.minFret ? a.minFret < b.minFret : a.score > b.score; });
    ChordShapes out;
    double top = -1e9;
    for (const Cand& c : best) {
        if (c.score > top) { top = c.score; out.best = static_cast<int>(out.list.size()); }
        out.list.push_back(c.f);
    }
    return out;
}

// The same chord on the instrument in hand: open[c] = open note of each course. Six courses take
// the shape as it is (so a retuned guitar sounds retuned); others get their own fingering.
inline std::array<int, kMaxStrings> shapeForInstrument(const ChordFrets& f, const int* open, int numCourses) {
    std::array<int, kMaxStrings> out;
    out.fill(-1);
    if (numCourses == 6) {
        for (int s = 0; s < 6; ++s) out[s] = f[s];
        return out;
    }
    int notes[6], n = 0;
    for (int s = 0; s < 6; ++s) if (f[s] >= 0) notes[n++] = kStdOpenNotes[s] + f[s];
    const ChordVoicing v = voiceChord(open, numCourses, notes, n, 2.0);
    for (int c = 0; c < std::min(numCourses, kMaxStrings); ++c) out[c] = v.valid ? v.frets[c] : -1;
    return out;
}

// Ten chord pads and a loop made of them. A step names a pad, so editing a pad (or filling the
// pads from another key) changes the loop with it.
struct ChordBook {
    static constexpr int kPads = 10, kMaxSteps = 16;
    struct Step { int pad = 0; int beats = 4; };

    std::array<ChordFrets, kPads> pads = openChords();
    std::array<Step, kMaxSteps> steps{{{0, 4}, {2, 4}, {3, 4}, {4, 4}}}; // Em C G D
    int numSteps = 4;
    double bpm = 96.0, swing = 0.0, level = 0.65;
    int pattern = 2;
    bool repeat = true;

    static constexpr std::array<ChordFrets, kPads> openChords() {
        return {{{0, 2, 2, 0, 0, 0},   {-1, 0, 2, 2, 1, 0}, {-1, 3, 2, 0, 1, 0}, {3, 2, 0, 0, 0, 3}, {-1, -1, 0, 2, 3, 2},
                 {0, 2, 2, 1, 0, 0},   {-1, 0, 2, 2, 2, 0}, {1, 3, 3, 2, 1, 1},  {-1, 5, 3, 5, 5, -1}, {-1, 3, 2, 4, 3, -1}}};
    }

    // The chords that belong to a key: its triads first, then a few common colours
    void fillFromKey(int root, bool minor) {
        struct D { int semis, type; };
        static constexpr D kMajor[kPads] = {{0, 0}, {2, 1}, {4, 1}, {5, 0}, {7, 0}, {9, 1}, {7, 2}, {0, 4}, {2, 3}, {10, 0}};
        static constexpr D kMinor[kPads] = {{0, 1}, {3, 0}, {5, 1}, {7, 1}, {8, 0}, {10, 0}, {7, 2}, {0, 3}, {5, 3}, {2, 16}};
        for (int k = 0; k < kPads; ++k) {
            const D d = minor ? kMinor[k] : kMajor[k];
            const ChordShapes s = findChordShapes(root + d.semis, d.type);
            if (!s.list.empty()) pads[k] = s.list[s.best];
        }
    }

    bool addStep(int pad, int beats) {
        if (numSteps >= kMaxSteps) return false;
        steps[numSteps++] = {std::clamp(pad, 0, kPads - 1), std::clamp(beats, 1, 16)};
        return true;
    }
    void removeStep(int i) {
        if (i < 0 || i >= numSteps) return;
        for (int k = i; k + 1 < numSteps; ++k) steps[k] = steps[k + 1];
        --numSteps;
    }
    // Swaps step i with its neighbour; returns where it ended up
    int moveStep(int i, int dir) {
        const int j = i + dir;
        if (i < 0 || i >= numSteps || j < 0 || j >= numSteps) return i;
        std::swap(steps[i], steps[j]);
        return j;
    }
    int totalBeats() const { int n = 0; for (int k = 0; k < numSteps; ++k) n += steps[k].beats; return n; }
};

} // namespace pg
