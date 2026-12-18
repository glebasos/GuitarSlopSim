#pragma once

// Chord -> playable fretting (roadmap 2.3, MIDI strum mode).
//
// Held MIDI notes give a pitch-class set and a bass note (the lowest held key). The voicer tries
// every hand position (a 4-fret window, plus open strings) and every string as the bass string,
// greedily fills the strings above it with chord tones (uncovered pitch classes first), and keeps
// the best-scoring shape that four fingers can hold (the lowest fret may be a barre). Strings
// below the bass string, and strings with no chord tone in reach, are muted by the fretting hand.
// Fixed-size state, no allocation: safe on the audio thread.

#include "guitar_types.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace pg {

constexpr int kMaxVoicedStrings = 12;

struct ChordVoicing {
    std::array<int, kMaxVoicedStrings> frets{}; // -1 = muted
    int numStrings = 0;
    int position = 0;   // window start fret (0 = open position)
    int bassString = 0;
    int missingPcs = 0; // chord tones that found no string
    bool valid = false;
};

// openNotes[s]: open MIDI note of string s (low string first). notes: held MIDI notes.
inline ChordVoicing voiceChord(const int* openNotes, int numStrings, const int* notes, int nNotes,
                               double handPos = 2.0, int maxFret = kNumFrets) {
    ChordVoicing best;
    best.numStrings = std::clamp(numStrings, 0, kMaxVoicedStrings);
    best.frets.fill(-1);
    if (nNotes <= 0 || best.numStrings == 0) return best;
    int mask = 0, bass = 1 << 30;
    for (int i = 0; i < nNotes; ++i) { mask |= 1 << (((notes[i] % 12) + 12) % 12); bass = std::min(bass, notes[i]); }
    const int bassPc = ((bass % 12) + 12) % 12;
    const int n = best.numStrings;
    auto pcOf = [&](int s, int f) { return (openNotes[s] + f) % 12; };

    double bestScore = -1e18;
    for (int p = 0; p <= std::min(12, maxFret - 3); ++p) {
        const int lo = (p == 0) ? 1 : p, hi = std::min(maxFret, (p == 0) ? 4 : p + 3);
        for (int b = 0; b < n; ++b) {
            // Bass string: lowest fret in reach that sounds the bass pitch class
            int fb = -1;
            if (pcOf(b, 0) == bassPc) fb = 0;
            for (int f = lo; f <= hi && fb < 0; ++f) if (pcOf(b, f) == bassPc) fb = f;
            if (fb < 0) continue;
            std::array<int, kMaxVoicedStrings> fr{};
            fr.fill(-1);
            fr[b] = fb;
            int covered = 1 << bassPc;
            for (int s = b + 1; s < n; ++s) {
                int pick = -1;
                double pickScore = -1e9;
                auto consider = [&](int f) {
                    const int pc = pcOf(s, f);
                    if (!((mask >> pc) & 1)) return;
                    double sc = ((covered >> pc) & 1) ? 0.0 : 3.0;
                    sc += (f == 0) ? ((p <= 3) ? 0.6 : -0.8) : -0.05 * (f - lo);
                    if (sc > pickScore) { pickScore = sc; pick = f; }
                };
                consider(0);
                for (int f = lo; f <= hi; ++f) consider(f);
                fr[s] = pick;
                if (pick >= 0) covered |= 1 << pcOf(s, pick);
            }
            // Fingers: fretted strings, with a barre on the lowest fret counting once
            int fretted = 0, fmin = 99, fmax = 0, atMin = 0, sounding = 0, innerMutes = 0, lastSounding = -1;
            for (int s = b; s < n; ++s) {
                if (fr[s] < 0) continue;
                ++sounding;
                if (lastSounding >= 0 && s - lastSounding > 1) innerMutes += s - lastSounding - 1;
                lastSounding = s;
                if (fr[s] == 0) continue;
                ++fretted;
                fmax = std::max(fmax, fr[s]);
                if (fr[s] < fmin) { fmin = fr[s]; atMin = 1; } else if (fr[s] == fmin) ++atMin;
            }
            bool openUnderBarre = false;
            if (atMin >= 2) for (int s = b; s < n; ++s) if (fr[s] == 0) openUnderBarre = true;
            const int fingers = (atMin >= 2 && !openUnderBarre) ? fretted - atMin + 1 : fretted;
            if (fingers > 4) continue;
            int missing = 0;
            for (int k = 0; k < 12; ++k) if (((mask >> k) & 1) && !((covered >> k) & 1)) ++missing;
            // Prefer complete chords, more strings, no muted inner strings, the bass on a low
            // string, low (open-position) shapes near the current hand position, small stretches
            const double score = -8.0 * missing + 1.0 * sounding - 3.0 * innerMutes - 0.7 * b
                               - 0.15 * std::abs((p == 0 ? 1.5 : p + 1.5) - handPos) - 0.6 * p
                               - ((fretted > 0 && fmax - fmin > 2) ? 0.5 * (fmax - fmin - 2) : 0.0);
            if (score > bestScore) {
                bestScore = score;
                best.frets = fr;
                best.position = p;
                best.bassString = b;
                best.missingPcs = missing;
                best.valid = true;
            }
        }
    }
    return best;
}

} // namespace pg
