#pragma once

// Compiles one track of a tab Song into a time-sorted list of physical engine actions
// (fret / pluck / hammer-on / slide / bend curve / harmonic / release ...) plus the data the
// standalone app needs to draw a scrolling tab staff. Built off the audio thread; the
// real-time TabPlayer only walks the finished vectors.
//
// Pipeline: expand repeats & alternate endings -> tempo map (seconds) -> note instances ->
// map tab strings to the engine's 6 strings (retuning the engine when the track's 6-string
// tuning is within reach) -> per-string pass resolving ties, hammer-ons/pull-offs, slides,
// let-ring and releases -> strum/pick-direction timing -> actions.

#include "core/articulation.h"
#include "core/guitar_types.h"
#include "core/pluck_exciter.h"
#include "tab/tab_model.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace pg::tab {

enum class Op : uint8_t {
    Fret,      // unmute, clear gestures, setFret(fret)
    Pluck,     // style, a = velocity, flag = downstroke
    Harmonic,  // style, a = velocity, idx = q, fret = HarmonicType
    Hammer,    // legato to fret (hammer-on if higher, pull-off if lower), a = velocity
    Tap,       // tapped note at fret, a = velocity
    SlideTo,   // glissando to fret over a seconds
    DeadMute,  // left hand rests on the string at fret (muted "x" note)
    Release,   // fretting hand relaxes: damps the string, clears bend & vibrato
    Vibrato,   // a = depth (semitones)
    Palm,      // a = palm-mute amount 0..1
    Bend,      // idx = bend curve (-1: no bend)
    AllOff     // end of song
};

constexpr uint8_t kStyleDefault = 255;

struct Action {
    double t = 0.0;        // song seconds
    int32_t idx = -1;
    float a = 0.0f;
    Op op = Op::Fret;
    int8_t s = 0;          // engine course 0 (lowest) .. engineCourses - 1
    int8_t fret = 0;
    uint8_t style = 0;     // PluckStyle
    uint8_t flag = 0;
};

struct CurvePoint { double t; float semis; };
struct BendCurve { int first = 0, count = 0; };

// ---- display model (tab staff) ----
enum DispFlags : uint32_t {
    DF_Tie            = 1u << 0,
    DF_Dead           = 1u << 1,
    DF_Ghost          = 1u << 2,
    DF_Harmonic       = 1u << 3,
    DF_Legato         = 1u << 4,
    DF_SlideIn        = 1u << 5,
    DF_SlideOut       = 1u << 6,
    DF_Bend           = 1u << 7,
    DF_Vibrato        = 1u << 8,
    DF_Palm           = 1u << 9,
    DF_Tap            = 1u << 10,
    DF_LetRing        = 1u << 11,
    DF_Grace          = 1u << 12,
    DF_Unplayable     = 1u << 13,
    DF_WideVibrato    = 1u << 14,
    DF_SlideInAbove   = 1u << 15,
    DF_SlideOutUp     = 1u << 16,
    DF_SlideLinkedOut = 1u << 17,
    DF_Accent         = 1u << 18,
    DF_Staccato       = 1u << 19,
    DF_Trill          = 1u << 20,
    DF_TremoloPick    = 1u << 21
};
enum class DispLinkKind : uint8_t { None = 0, Hammer, PullOff, Tie, SlideLegato, SlideShift };
struct DispNote {
    int8_t row = 0;
    int16_t fret = 0;
    uint32_t flags = 0;
    float bendSemis = 0.0f;
    DispLinkKind linkFrom = DispLinkKind::None;
    double prevTick = 0.0;
    double endTick = 0.0;
    int16_t prevFret = -1;
    int16_t trillFret = -1;
    HarmonicKind harmonicKind = HarmonicKind::None;
};
struct DispBeat {
    double tick = 0, endTick = 0, t0 = 0, t1 = 0;
    int firstNote = 0, nNotes = 0;
    int8_t stroke = 0;
};
struct DispBar {
    double tick0 = 0, tick1 = 0, t0 = 0, t1 = 0;
    int master = 0, num = 4, den = 4;
    bool showSig = false;
    bool repeatStart = false;
    int repeatCount = 0;
    std::string marker;
    int firstBeat = 0, nBeats = 0;
};

struct CompiledTab {
    // identity
    std::string title, artist, trackName, format, tuningText;
    bool legacyEncoding = false;
    int trackIndex = 0, stringRows = 6;
    // engine set-up
    // Open note per engine course, low course first (entries past engineCourses are 0)
    std::array<int, kMaxStrings> engineTuning{40, 45, 50, 55, 59, 64};
    int engineCourses = 6;
    // The instrument a native layout needs (roadmap 2.2): 4/5-string tracks play on the electric
    // bass, 7/8-string tracks on the extended-range electrics. InstrumentType::Count = any
    // 6-string preset (the player's choice).
    InstrumentType nativeInstrument = InstrumentType::Count;
    bool retuned = false, remapped = false;
    int unplayableNotes = 0;
    // performance
    std::vector<Action> actions;
    std::vector<CurvePoint> curvePts;
    std::vector<BendCurve> curves;
    double duration = 0.0;
    // display
    std::vector<DispBar> bars;
    std::vector<DispBeat> beats;
    std::vector<DispNote> notes;
    std::vector<std::pair<double, double>> anchors; // (seconds, display tick), increasing

    double tickAt(double t) const { return interp(t, true); }
    double timeAt(double tick) const { return interp(tick, false); }
    int barAtTime(double t) const {
        int lo = 0, hi = static_cast<int>(bars.size()) - 1, ans = 0;
        while (lo <= hi) { const int mid = (lo + hi) / 2; if (bars[mid].t0 <= t) { ans = mid; lo = mid + 1; } else hi = mid - 1; }
        return ans;
    }
    int barAtTick(double tick) const {
        int lo = 0, hi = static_cast<int>(bars.size()) - 1, ans = 0;
        while (lo <= hi) { const int mid = (lo + hi) / 2; if (bars[mid].tick0 <= tick) { ans = mid; lo = mid + 1; } else hi = mid - 1; }
        return ans;
    }

private:
    double interp(double x, bool fromTime) const {
        if (anchors.empty()) return 0.0;
        auto key = [&](const std::pair<double, double>& p) { return fromTime ? p.first : p.second; };
        auto val = [&](const std::pair<double, double>& p) { return fromTime ? p.second : p.first; };
        if (x <= key(anchors.front())) return val(anchors.front());
        int lo = 0, hi = static_cast<int>(anchors.size()) - 1;
        while (hi - lo > 1) { const int mid = (lo + hi) / 2; if (key(anchors[mid]) <= x) lo = mid; else hi = mid; }
        const auto& a = anchors[lo];
        const auto& b = anchors[hi];
        if (x >= key(b)) return val(b) + (x - key(b)) * ((hi > 0 && key(b) > key(a)) ? (val(b) - val(a)) / (key(b) - key(a)) : 1.0);
        const double span = key(b) - key(a);
        return (span > 0) ? val(a) + (x - key(a)) / span * (val(b) - val(a)) : val(a);
    }
};

struct CompileOptions {
    // Play 4-, 5-, 7- and 8-string tracks on the matching native instrument instead of folding
    // them by pitch onto a 6-string guitar
    bool nativeLayouts = true;
};

// Tracks worth offering in a player: not drums, 3..10 strings, with at least one note
inline std::vector<int> playableTracks(const Song& song) {
    std::vector<int> out;
    for (int i = 0; i < static_cast<int>(song.tracks.size()); ++i) {
        const Track& t = song.tracks[i];
        if (!t.playable()) continue;
        bool any = false;
        for (const auto& bar : t.bars) {
            for (const auto& v : bar.voices) {
                for (const auto& b : v) if (!b.notes.empty()) { any = true; break; }
                if (any) break;
            }
            if (any) break;
        }
        if (any) out.push_back(i);
    }
    return out;
}

// Track to open by default: the first playable 6-string track, else the first playable one (-1: none)
// Track to open first: the busiest guitar-named 6-string track (unless a generic 6-string
// track has 3x more notes); else the busiest 6-string track that is not obviously another
// instrument; else any playable track.
inline int defaultTrack(const Song& song) {
    const auto p = playableTracks(song);
    if (p.empty()) return -1;
    auto lower = [](std::string s) {
        for (auto& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return s;
    };
    auto has = [](const std::string& s, std::initializer_list<const char*> keys) {
        for (const char* k : keys) if (s.find(k) != std::string::npos) return true;
        return false;
    };
    auto noteCount = [](const Track& tr) {
        size_t n = 0;
        for (const auto& bar : tr.bars)
            for (const auto& v : bar.voices)
                for (const auto& b : v) n += b.notes.size();
        return n;
    };
    int bestGuitar = -1, bestOther = -1;
    size_t nGuitar = 0, nOther = 0;
    for (int t : p) {
        const Track& tr = song.tracks[static_cast<size_t>(t)];
        if (tr.stringCount() != 6) continue;
        const std::string nm = lower(tr.name);
        const size_t n = noteCount(tr);
        // "guitar"/"gtr", plus Russian "...итар" in UTF-8 and CP1251
        if (has(nm, {"guit", "gtr", "\xD0\xB8\xD1\x82\xD0\xB0\xD1\x80", "\xE8\xF2\xE0\xF0"})) {
            if (n > nGuitar) { nGuitar = n; bestGuitar = t; }
        } else if (!has(nm, {"vocal", "voice", "vox", "drum", "bass", "string", "brass", "synth", "piano",
                             "key", "organ", "whistle", "flute", "horn", "violin", "cello", "pad"})) {
            if (n > nOther) { nOther = n; bestOther = t; }
        }
    }
    // a guitar-named track wins unless it is a sparse part next to a much busier generic one
    if (bestGuitar >= 0 && (bestOther < 0 || nGuitar * 3 >= nOther)) return bestGuitar;
    if (bestOther >= 0) return bestOther;
    for (int t : p) if (song.tracks[static_cast<size_t>(t)].stringCount() == 6) return t;
    return p.front();
}

// Playback order of master bars: repeats (with counts) and alternate endings
inline std::vector<int> expandRepeats(const std::vector<MasterBar>& mbs) {
    std::vector<int> order;
    const int n = static_cast<int>(mbs.size());
    int repeatStart = 0, pass = 1, i = 0;
    while (i < n && order.size() < 8192) {
        const MasterBar& mb = mbs[i];
        if (mb.repeatStart && i != repeatStart) { repeatStart = i; pass = 1; }
        if (mb.altEndings != 0 && pass <= 32 && !(mb.altEndings & (1u << (pass - 1)))) {
            // not this pass's ending; but if no later bar of the section matches either, play it anyway
            ++i;
            continue;
        }
        order.push_back(i);
        if (mb.repeatCount > 0) {
            if (pass < mb.repeatCount) { ++pass; i = repeatStart; continue; }
            pass = 1;
            repeatStart = i + 1;
        }
        ++i;
    }
    return order;
}

inline std::string midiNoteName(int midi) {
    static const char* const kN[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (midi < 0 || midi > 127) return "?";
    return std::string(kN[midi % 12]) + std::to_string(midi / 12 - 1);
}

class TabCompiler {
public:
    static CompiledTab compile(const Song& song, int trackIndex, const CompileOptions& opt = {}) {
        TabCompiler c(song, trackIndex, opt);
        c.run();
        return std::move(c.out_);
    }

private:
    struct Inst {
        double t0 = 0, t1 = 0, len = 0;  // attack, release, written length
        int s = 0, fret = 0;              // engine string / fret
        int tabRow = 0, tabFret = 0;
        const Note* n = nullptr;
        const Beat* b = nullptr;
        float vel = 0.7f;
        double strum = 0.0;
        bool down = true;
        int disp = -1;
        double dispTick = 0.0;
        int lastDisp = -1;
        double lastDispTick = 0.0;
        int lastDispFret = -1;
        bool merged = false;              // absorbed into a previous instance (tie)
        // resolved
        enum class Attack : uint8_t { Pluck, Hammer, SlideLegato, SlideShift } attack = Attack::Pluck;
        bool linkNext = false;            // hammer/slide continues into the next instance
        bool hammerOut = false;
        SlideOut slideOut = SlideOut::None;
        bool letRing = false;
        uint8_t vibrato = 0;
        std::vector<CurvePoint> bend;
        double tremoloSec = 0.0;
    };

    TabCompiler(const Song& song, int ti, const CompileOptions& opt)
        : song_(song), tr_(song.tracks.at(static_cast<size_t>(ti))), opt_(opt) {
        out_.trackIndex = ti;
    }

    static int harmonicQForFret(double f) {
        if (f <= 0.0) return 2;
        const double r = 1.0 - std::pow(2.0, -f / 12.0);
        int bestQ = 2;
        double best = 1e9;
        for (int q = 2; q <= 7; ++q)
            for (int k = 1; k < q; ++k) {
                const double err = std::abs(r - static_cast<double>(k) / q);
                if (err < best - 1e-9) { best = err; bestQ = q; }
            }
        return bestQ;
    }
    static int harmonicQForSemis(int semis) {
        switch (semis) { case 19: return 3; case 24: return 4; case 28: return 5; case 31: return 6; default: return 2; }
    }

    // ------------------------------------------------------------------ string mapping
    void setupMapping() {
        const int n = tr_.stringCount();
        // Engine layout: a native instrument for 4/5/7/8 strings, else the 6-string guitar
        InstrumentType native = InstrumentType::Count;
        if (opt_.nativeLayouts) {
            if (n == 4) native = InstrumentType::ElectricBass4;
            else if (n == 5) native = InstrumentType::ElectricBass5;
            else if (n == 7) native = InstrumentType::Electric7String;
            else if (n == 8) native = InstrumentType::Electric8String;
        }
        int kStd[kMaxStrings] = {40, 45, 50, 55, 59, 64};
        int nE = kStdStrings;
        if (native != InstrumentType::Count) {
            const StringLayout lay = makeStringLayout(native);
            nE = lay.numCourses;
            for (int e = 0; e < nE; ++e) kStd[e] = lay.strings[lay.course[e][0]].midiNoteOpen;
        }
        out_.nativeInstrument = native;
        out_.engineCourses = nE;
        bool direct = (n == nE);
        if (direct) {
            for (int e = 0; e < nE; ++e) {
                const int open = tr_.tuning[nE - 1 - e];
                if (open < kStd[e] - 7 || open > kStd[e] + 4) direct = false;
            }
        }
        direct_ = direct;
        out_.engineTuning.fill(0);
        for (int e = 0; e < nE; ++e) out_.engineTuning[e] = direct ? tr_.tuning[nE - 1 - e] : kStd[e];
        for (int e = 0; e < nE; ++e) if (out_.engineTuning[e] != kStd[e]) out_.retuned = true;
        out_.remapped = !direct;
        std::string t;
        for (int i = n - 1; i >= 0; --i) t += midiNoteName(tr_.tuning[i]) + (i ? " " : "");
        out_.tuningText = t;
    }

    // tab string (1 = highest) + fret -> engine string & fret; false if unplayable
    bool mapNote(int stringNum, int fret, int& eS, int& eF) const {
        const int n = tr_.stringCount();
        if (stringNum < 1 || stringNum > n) return false;
        int pitch = tr_.tuning[stringNum - 1] + tr_.capo + fret;
        const int hint = fret + tr_.capo;
        const int nE = out_.engineCourses;
        if (direct_) {
            eS = nE - stringNum;
            eF = hint;
            if (eF >= 0 && eF <= kNumFrets) return true;
        }
        while (pitch < out_.engineTuning[0]) pitch += 12;
        while (pitch > out_.engineTuning[nE - 1] + kNumFrets) pitch -= 12;
        const int pref = (n >= nE) ? nE - stringNum : n - stringNum;
        if (pref >= 0 && pref < nE) {
            const int f = pitch - out_.engineTuning[pref];
            if (f >= 0 && f <= kNumFrets) { eS = pref; eF = f; return true; }
        }
        int best = -1, bestCost = 1 << 30, bestF = 0;
        for (int e = 0; e < nE; ++e) {
            const int f = pitch - out_.engineTuning[e];
            if (f < 0 || f > kNumFrets) continue;
            const int cost = std::abs(f - hint) + std::abs(e - pref) * 2;
            if (cost < bestCost) { bestCost = cost; best = e; bestF = f; }
        }
        if (best < 0) return false;
        eS = best;
        eF = bestF;
        return true;
    }

    // ------------------------------------------------------------------ timeline
    void run() {
        out_.title = song_.title;
        out_.artist = song_.artist;
        out_.format = song_.format;
        out_.trackName = tr_.name;
        out_.legacyEncoding = song_.legacyEncoding;
        out_.stringRows = std::max(1, tr_.stringCount());
        setupMapping();

        const std::vector<int> order = expandRepeats(song_.masterBars);
        double time = 0.0, tick = 0.0;
        double bpm = song_.tempo;
        int lastNum = -1, lastDen = -1;

        for (int m : order) {
            const MasterBar& mb = song_.masterBars[m];
            const Bar* bar = (m < static_cast<int>(tr_.bars.size())) ? &tr_.bars[m] : nullptr;
            int barTicks = mb.lengthTicks();
            if (bar)
                for (const auto& v : bar->voices)
                    for (const auto& b : v) barTicks = std::max(barTicks, b.startTick + b.durationTicks);

            // tempo segments inside the bar
            std::vector<std::pair<int, double>> seg{{0, bpm}};
            for (const auto& tc : mb.tempos) {
                if (tc.tick <= 0) seg[0].second = tc.bpm;
                else if (tc.tick < barTicks) seg.push_back({tc.tick, tc.bpm});
            }
            auto secAt = [&](double tk) {
                double s = 0.0;
                for (size_t k = 0; k < seg.size(); ++k) {
                    const double a = seg[k].first;
                    const double b = (k + 1 < seg.size()) ? seg[k + 1].first : 1e18;
                    if (tk <= a) break;
                    s += (std::min(tk, b) - a) * 60.0 / (seg[k].second * kTicksPerQuarter);
                }
                return s;
            };
            for (const auto& sg : seg) out_.anchors.push_back({time + secAt(sg.first), tick + sg.first});

            DispBar db;
            db.tick0 = tick;
            db.tick1 = tick + barTicks;
            db.t0 = time;
            db.t1 = time + secAt(barTicks);
            db.master = m;
            db.num = mb.num;
            db.den = mb.den;
            db.showSig = (mb.num != lastNum || mb.den != lastDen);
            db.repeatStart = mb.repeatStart;
            db.repeatCount = mb.repeatCount;
            db.marker = mb.marker;
            db.firstBeat = static_cast<int>(out_.beats.size());
            lastNum = mb.num;
            lastDen = mb.den;

            if (bar) {
                // merge voices by start tick for display; instances for playback
                std::vector<const Beat*> beats;
                for (const auto& v : bar->voices) for (const auto& b : v) if (!b.notes.empty()) beats.push_back(&b);
                std::stable_sort(beats.begin(), beats.end(), [](const Beat* x, const Beat* y) {
                    if (x->startTick != y->startTick) return x->startTick < y->startTick;
                    return x->graceBeat && !y->graceBeat;
                });
                for (const Beat* b : beats) {
                    double t0 = time + secAt(b->startTick);
                    double t1 = time + secAt(b->startTick + b->durationTicks);
                    double dispTick = tick + b->startTick;
                    if (b->graceBeat) {
                        const double g = std::clamp(b->graceTicks * 60.0 / (seg.back().second * kTicksPerQuarter), 0.03, 0.09);
                        t1 = t0;
                        t0 -= g;
                        dispTick -= 0.18 * kTicksPerQuarter;
                    }
                    addBeat(*b, t0, t1, dispTick, b->startTick, seg.front().second);
                }
            }
            db.nBeats = static_cast<int>(out_.beats.size()) - db.firstBeat;
            out_.bars.push_back(std::move(db));

            bpm = seg.back().second;
            time += secAt(barTicks);
            tick += barTicks;
        }
        out_.anchors.push_back({time, tick});
        out_.duration = time;
        resolveStrings();
        emit();
    }

    // Pick direction when the tab gives none: on-beat down, off-beat up, at the beat's own grid
    static bool autoDown(const Beat& b) {
        if (b.durationTicks <= 0 || b.durationTicks >= kTicksPerQuarter) return true;
        const int unit = std::max(1, b.durationTicks);
        return ((b.startTick / unit) % 2) == 0;
    }

    void addBeat(const Beat& b, double t0, double t1, double dispTick, int /*tickInBar*/, double bpm) {
        DispBeat dbt;
        dbt.tick = dispTick;
        dbt.endTick = dispTick + (b.graceBeat ? 0.18 * kTicksPerQuarter : std::max(0, b.durationTicks));
        dbt.t0 = t0;
        dbt.t1 = t1;
        dbt.stroke = b.stroke;
        dbt.firstNote = static_cast<int>(out_.notes.size());
        const double len = std::max(0.0, t1 - t0);
        const bool down = (b.pickStroke != 0) ? (b.pickStroke > 0) : (b.stroke != 0) ? (b.stroke > 0) : autoDown(b);

        for (const Note& n : b.notes) {
            DispNote dn;
            dn.row = static_cast<int8_t>(std::clamp(n.string - 1, 0, 9));
            dn.fret = static_cast<int16_t>(n.fret);
            dn.endTick = dbt.endTick;
            dn.harmonicKind = n.harmonic;
            dn.trillFret = static_cast<int16_t>(n.trillFret);
            uint32_t f = 0;
            if (n.tie) f |= DF_Tie;
            if (n.dead) f |= DF_Dead;
            if (n.ghost) f |= DF_Ghost;
            if (n.harmonic != HarmonicKind::None && n.harmonic != HarmonicKind::Semi) f |= DF_Harmonic;
            if (n.slideIn != SlideIn::None) {
                f |= DF_SlideIn;
                if (n.slideIn == SlideIn::FromAbove) f |= DF_SlideInAbove;
            }
            if (n.slideOut != SlideOut::None) {
                f |= DF_SlideOut;
                if (n.slideOut == SlideOut::OutUp) f |= DF_SlideOutUp;
            }
            if (!n.bend.empty() || !b.whammy.empty()) f |= DF_Bend;
            const uint8_t vib = n.vibrato ? n.vibrato : b.vibrato;
            if (vib) {
                f |= DF_Vibrato;
                if (vib >= 2) f |= DF_WideVibrato;
            }
            if (n.palmMute) f |= DF_Palm;
            if (n.tapped || b.tap) f |= DF_Tap;
            if (n.letRing) f |= DF_LetRing;
            if (b.graceBeat) f |= DF_Grace;
            if (n.accent || n.heavyAccent) f |= DF_Accent;
            if (n.staccato) f |= DF_Staccato;
            if (n.trillFret >= 0 && n.trillTicks > 0) f |= DF_Trill;
            if (n.tremoloPickTicks > 0 || b.tremoloPickTicks > 0) f |= DF_TremoloPick;
            float maxBend = 0.0f;
            for (const auto& p : n.bend) maxBend = std::max(maxBend, p.semis);
            dn.bendSemis = maxBend;

            int eS = 0, eF = 0;
            if (!mapNote(n.string, n.fret, eS, eF)) {
                f |= DF_Unplayable;
                dn.flags = f;
                out_.notes.push_back(dn);
                ++out_.unplayableNotes;
                continue;
            }
            dn.flags = f;
            const int dispIdx = static_cast<int>(out_.notes.size());
            out_.notes.push_back(dn);

            // GP3-5 grace note attached to this note
            if (n.graceFret >= 0 && !n.tie) {
                Note& g = extraNotes_.emplace_back();
                g.string = n.string;
                g.fret = n.graceFret;
                g.dead = n.graceDead;
                g.velocity = n.velocity;
                g.hammer = (n.graceTransition == GraceTransition::Hammer);
                g.slideOut = (n.graceTransition == GraceTransition::Slide) ? SlideOut::Legato : SlideOut::None;
                int gS = 0, gF = 0;
                if (mapNote(g.string, g.fret, gS, gF) && gS == eS) {
                    const double gd = std::clamp(n.graceTicks * 60.0 / (bpm * kTicksPerQuarter), 0.03, 0.09);
                    Inst gi;
                    gi.t0 = t0 - gd; gi.t1 = t0; gi.len = gd;
                    gi.s = gS; gi.fret = gF; gi.tabRow = n.string - 1; gi.tabFret = g.fret;
                    gi.n = &g; gi.b = &b; gi.vel = velocityOf(g) * 0.85f; gi.down = down;
                    // resolveStrings links on the instance, not the note: a hammer / slide
                    // transition must reach it or the main note is picked a second time
                    gi.hammerOut = g.hammer;
                    gi.slideOut = g.slideOut;
                    insts_.push_back(std::move(gi));
                }
            }

            Inst in;
            in.t0 = t0;
            in.len = len;
            double rel = len * std::clamp(static_cast<double>(n.durationPercent), 0.05, 1.0);
            if (n.staccato) rel = std::min(rel, 0.5 * len);
            in.t1 = t0 + rel;
            in.s = eS;
            in.fret = eF;
            in.tabRow = n.string - 1;
            in.tabFret = n.fret;
            in.n = &n;
            in.b = &b;
            in.vel = velocityOf(n);
            in.down = down;
            in.disp = dispIdx;
            in.dispTick = dispTick;
            in.lastDisp = dispIdx;
            in.lastDispTick = dispTick;
            in.lastDispFret = n.fret;
            in.letRing = n.letRing;
            in.vibrato = vib;
            in.hammerOut = n.hammer;
            in.slideOut = n.slideOut;
            const int tp = n.tremoloPickTicks ? n.tremoloPickTicks : b.tremoloPickTicks;
            if (tp > 0) in.tremoloSec = tp * 60.0 / (bpm * kTicksPerQuarter);
            const auto& bendSrc = !n.bend.empty() ? n.bend : b.whammy;
            for (const auto& p : bendSrc) in.bend.push_back({t0 + p.pos * std::max(len, 0.02), p.semis});
            insts_.push_back(std::move(in));
        }
        dbt.nNotes = static_cast<int>(out_.notes.size()) - dbt.firstNote;
        out_.beats.push_back(dbt);
    }

    static float velocityOf(const Note& n) {
        // Forte (95, what most tabs leave everywhere) is relaxed playing, 0.58; accents and fff
        // have room above it before the strings start to slap
        float v = 0.05f + 0.71f * std::clamp(n.velocity, 1, 127) / 127.0f;
        if (n.ghost) v *= 0.55f;
        if (n.accent) v *= 1.18f;
        if (n.heavyAccent) v *= 1.35f;
        return std::clamp(v, 0.08f, 1.0f);
    }

    // ------------------------------------------------------------------ per-string resolution
    void resolveStrings() {
        std::stable_sort(insts_.begin(), insts_.end(), [](const Inst& a, const Inst& b) { return a.t0 < b.t0; });
        std::array<int, kMaxStrings> last;
        last.fill(-1);
        for (int i = 0; i < static_cast<int>(insts_.size()); ++i) {
            Inst& cur = insts_[i];
            const int pi = last[cur.s];
            Inst* prev = (pi >= 0) ? &insts_[pi] : nullptr;
            const bool contiguous = prev && (cur.t0 - prev->t1) < 0.08 && (cur.t0 - prev->t0) > 1e-4;
            const bool tieReach = prev && (cur.t0 - (prev->t0 + prev->len)) < 0.08 && (cur.t0 - prev->t0) > 1e-4;
            if (cur.n->tie && prev && (tieReach || prev->letRing)) {
                // tie: extend the sounding note, keep its attack
                if (cur.disp >= 0 && prev->lastDisp >= 0 && prev->tabRow == cur.tabRow) {
                    DispNote& dn = out_.notes[cur.disp];
                    dn.linkFrom = DispLinkKind::Tie;
                    dn.prevTick = prev->lastDispTick;
                    dn.prevFret = static_cast<int16_t>(prev->lastDispFret);
                }
                if (cur.disp >= 0) {
                    prev->lastDisp = cur.disp;
                    prev->lastDispTick = cur.dispTick;
                    prev->lastDispFret = cur.tabFret;
                }
                prev->t1 = std::max(prev->t1, cur.t1);
                prev->len = std::max(prev->len, cur.t0 + cur.len - prev->t0);
                for (const auto& p : cur.bend) prev->bend.push_back(p);
                prev->hammerOut = cur.hammerOut;
                prev->slideOut = cur.slideOut;
                prev->letRing = prev->letRing || cur.letRing;
                if (cur.vibrato) prev->vibrato = cur.vibrato;
                cur.merged = true;
                continue;
            }
            if (cur.n->tie && prev && cur.t0 - prev->t0 <= 1e-4) { cur.merged = true; continue; } // duplicate (two voices)
            if (prev && contiguous && !cur.n->dead && !prev->n->dead) {
                if (prev->hammerOut && cur.fret != prev->fret) {
                    cur.attack = Inst::Attack::Hammer;
                    prev->linkNext = true;
                } else if ((prev->slideOut == SlideOut::Legato || prev->slideOut == SlideOut::Shift) &&
                           cur.fret != prev->fret && cur.fret > 0 && prev->fret > 0) {
                    cur.attack = (prev->slideOut == SlideOut::Legato) ? Inst::Attack::SlideLegato : Inst::Attack::SlideShift;
                    prev->linkNext = true;
                }
            }
            if (prev && prev->t1 > cur.t0) prev->t1 = cur.t0; // one note per string
            if (cur.disp >= 0 && cur.attack != Inst::Attack::Pluck) {
                DispNote& dn = out_.notes[cur.disp];
                dn.flags |= DF_Legato;
                if (prev && prev->lastDisp >= 0 && prev->tabRow == cur.tabRow) {
                    dn.prevTick = prev->lastDispTick;
                    dn.prevFret = static_cast<int16_t>(prev->lastDispFret);
                    if (cur.attack == Inst::Attack::Hammer) {
                        dn.linkFrom = (cur.tabFret >= prev->lastDispFret) ? DispLinkKind::Hammer : DispLinkKind::PullOff;
                    } else if (cur.attack == Inst::Attack::SlideLegato) {
                        dn.linkFrom = DispLinkKind::SlideLegato;
                        out_.notes[prev->lastDisp].flags |= DF_SlideLinkedOut;
                    } else if (cur.attack == Inst::Attack::SlideShift) {
                        dn.linkFrom = DispLinkKind::SlideShift;
                        out_.notes[prev->lastDisp].flags |= DF_SlideLinkedOut;
                    }
                }
            }
            last[cur.s] = i;
        }

        // strum spread among the plucked attacks that share an onset (one beat / chord)
        size_t i = 0;
        while (i < insts_.size()) {
            size_t j = i;
            std::vector<Inst*> group;
            while (j < insts_.size() && insts_[j].t0 - insts_[i].t0 < 1e-6) {
                Inst& x = insts_[j];
                if (!x.merged && x.attack == Inst::Attack::Pluck) group.push_back(&x);
                ++j;
            }
            if (group.size() >= 2) {
                const Beat& b = *group.front()->b;
                const bool down = group.front()->down;
                std::sort(group.begin(), group.end(), [&](const Inst* a, const Inst* c) { return down ? a->s < c->s : a->s > c->s; });
                double spread;
                if (b.stroke != 0) {
                    const double beatSec = std::max(1e-3, group.front()->len);
                    const double perTick = beatSec / std::max(1, b.durationTicks);
                    spread = std::clamp(b.strokeTicks * perTick, 0.012, 0.10);
                } else {
                    spread = (group.size() >= 3) ? 0.010 : 0.003;
                }
                spread = std::min(spread, 0.45 * group.front()->len);
                for (size_t k = 0; k < group.size(); ++k)
                    group[k]->strum = spread * static_cast<double>(k) / static_cast<double>(group.size() - 1);
            }
            i = j;
        }
    }

    // ------------------------------------------------------------------ actions
    void push(double t, Op op, int s, int fret = 0, float a = 0.0f, int32_t idx = -1, uint8_t style = 0, uint8_t flag = 0) {
        Action ac;
        ac.t = std::max(0.0, t);
        ac.op = op;
        ac.s = static_cast<int8_t>(s);
        ac.fret = static_cast<int8_t>(std::clamp(fret, -1, 127));
        ac.a = a;
        ac.idx = idx;
        ac.style = style;
        ac.flag = flag;
        out_.actions.push_back(ac);
    }

    int addCurve(const std::vector<CurvePoint>& pts) {
        if (pts.empty()) return -1;
        bool flat = true;
        for (const auto& p : pts) if (std::abs(p.semis) > 1e-3f) flat = false;
        if (flat) return -1;
        BendCurve c;
        c.first = static_cast<int>(out_.curvePts.size());
        auto sorted = pts;
        std::stable_sort(sorted.begin(), sorted.end(), [](const CurvePoint& a, const CurvePoint& b) { return a.t < b.t; });
        out_.curvePts.insert(out_.curvePts.end(), sorted.begin(), sorted.end());
        c.count = static_cast<int>(sorted.size());
        out_.curves.push_back(c);
        return static_cast<int>(out_.curves.size()) - 1;
    }

    // kStyleDefault: the player applies the user's current pluck style at play time
    static uint8_t styleFor(const Inst& in) {
        if (in.b->slap) return static_cast<uint8_t>(PluckStyle::Slap);
        if (in.b->pop) return static_cast<uint8_t>(PluckStyle::Pop);
        return kStyleDefault;
    }

    void emit() {
        // next sounding instance on the same string, for releases and slides
        std::vector<int> next(insts_.size(), -1);
        {
            std::array<int, kMaxStrings> lastIdx;
            lastIdx.fill(-1);
            for (int i = 0; i < static_cast<int>(insts_.size()); ++i) {
                if (insts_[i].merged) continue;
                const int s = insts_[i].s;
                if (lastIdx[s] >= 0) next[lastIdx[s]] = i;
                lastIdx[s] = i;
            }
        }
        constexpr double kSettle = 0.0015;
        for (int i = 0; i < static_cast<int>(insts_.size()); ++i) {
            const Inst& in = insts_[i];
            if (in.merged) continue;
            const Note& n = *in.n;
            const int s = in.s;
            const double ta = in.t0 + in.strum;
            const uint8_t style = styleFor(in);
            const float palm = n.palmMute ? 0.62f : 0.0f;
            const int curve = addCurve(in.bend);
            const float vibDepth = in.vibrato == 2 ? 0.6f : in.vibrato == 1 ? 0.3f : 0.0f;
            const bool tapped = (n.tapped || in.b->tap) && in.fret > 0;

            switch (in.attack) {
            case Inst::Attack::Hammer:
                push(in.t0, Op::Palm, s, 0, palm);
                push(in.t0, Op::Bend, s, 0, 0, curve);
                push(in.t0, tapped ? Op::Tap : Op::Hammer, s, in.fret, in.vel * 0.85f);
                break;
            case Inst::Attack::SlideLegato:
                push(in.t0, Op::Bend, s, 0, 0, curve);
                break;
            case Inst::Attack::SlideShift:
                push(in.t0, Op::Bend, s, 0, 0, curve);
                push(ta, Op::Pluck, s, 0, in.vel, -1, style, in.down);
                break;
            case Inst::Attack::Pluck:
            default: {
                const int pi = prevOf(i, next);
                const bool prevSounding = pi >= 0 && insts_[pi].t1 >= in.t0 - 0.03;
                if (tapped) {
                    if (!prevSounding) push(ta, Op::Fret, s, 0);
                    push(ta, Op::Palm, s, 0, palm);
                    push(ta, Op::Bend, s, 0, 0, curve);
                    push(ta, Op::Tap, s, in.fret, in.vel);
                    break;
                }
                if (n.dead) {
                    push(ta, Op::DeadMute, s, in.fret);
                    push(ta, Op::Palm, s, 0, palm);
                    push(ta, Op::Pluck, s, 0, in.vel * 0.9f, -1, style, in.down);
                    break;
                }
                if (n.harmonic != HarmonicKind::None && n.harmonic != HarmonicKind::Semi) {
                    HarmonicType ht = HarmonicType::Natural;
                    int q = 2, stop = in.fret;
                    switch (n.harmonic) {
                    case HarmonicKind::Natural: ht = HarmonicType::Natural; q = harmonicQForFret(n.harmonicFret); stop = 0; break;
                    case HarmonicKind::Artificial: ht = HarmonicType::Artificial; q = harmonicQForSemis(n.harmonicSemis); break;
                    case HarmonicKind::Pinch: ht = HarmonicType::Pinch; q = 3; break;
                    case HarmonicKind::Tapped: ht = HarmonicType::Tapped; q = harmonicQForFret(n.harmonicFret - n.fret); break;
                    default: break;
                    }
                    if (ht == HarmonicType::Natural) stop = 0;
                    push(ta, Op::Fret, s, stop);
                    push(ta, Op::Palm, s, 0, palm);
                    push(ta, Op::Bend, s, 0, 0, curve);
                    push(ta + (stop > 0 ? kSettle : 0.0), Op::Harmonic, s, static_cast<int>(ht), in.vel, q,
                         (ht == HarmonicType::Pinch) ? static_cast<uint8_t>(PluckStyle::StiffPick) : style);
                    break;
                }
                if (n.slideIn != SlideIn::None && in.fret > 0) {
                    const int from = std::clamp(in.fret + (n.slideIn == SlideIn::FromBelow ? -3 : 3), 1, kNumFrets);
                    const double dur = std::clamp(0.3 * in.len, 0.03, 0.08);
                    push(ta, Op::Fret, s, from);
                    push(ta, Op::Palm, s, 0, palm);
                    push(ta, Op::Bend, s, 0, 0, curve);
                    push(ta + kSettle, Op::Pluck, s, 0, in.vel, -1, style, in.down);
                    push(ta + kSettle + 0.004, Op::SlideTo, s, in.fret, static_cast<float>(dur));
                    break;
                }
                push(ta, Op::Fret, s, in.fret);
                push(ta, Op::Palm, s, 0, palm);
                push(ta, Op::Bend, s, 0, 0, curve);
                push(ta + (in.fret > 0 ? kSettle : 0.0), Op::Pluck, s, 0, in.vel, -1, style, in.down);
                break;
            }
            }
            push(in.t0 + 0.001, Op::Vibrato, s, 0, vibDepth);

            // trill (rapid legato alternation) / tremolo picking
            if (n.trillFret >= 0 && n.trillTicks > 0 && n.trillFret != n.fret) {
                int tS = 0, tF = 0;
                if (mapNote(n.string, n.trillFret, tS, tF) && tS == s) {
                    const double step = std::max(0.03, in.len / std::max(2.0, std::round(in.len / std::max(0.03, ticksToSec(n.trillTicks, in)))));
                    bool up = true;
                    for (double t = in.t0 + step; t < in.t1 - 0.5 * step; t += step, up = !up)
                        push(t, Op::Hammer, s, up ? tF : in.fret, in.vel * 0.75f);
                }
            }
            if (in.tremoloSec > 0.0) {
                const double step = std::max(0.035, in.tremoloSec);
                bool dn = !in.down;
                for (double t = in.t0 + step; t < in.t1 - 0.5 * step; t += step, dn = !dn)
                    push(t, Op::Pluck, s, 0, in.vel * 0.85f, -1, style, dn);
            }

            // ending: slide into the next note, slide out, or release
            const int ni = next[i];
            const Inst* nx = (ni >= 0) ? &insts_[ni] : nullptr;
            const double sounding = in.t1 - in.t0;
            if (in.linkNext && nx && (nx->attack == Inst::Attack::SlideLegato || nx->attack == Inst::Attack::SlideShift)) {
                const double dur = std::clamp(0.35 * sounding, 0.03, 0.15);
                push(std::max(in.t0 + 0.25 * sounding, nx->t0 - dur), Op::SlideTo, s, nx->fret, static_cast<float>(dur));
                continue;
            }
            if (in.linkNext) continue; // hammer-on/pull-off into the next note
            if ((in.slideOut == SlideOut::OutDown || in.slideOut == SlideOut::OutUp ||
                 ((in.slideOut == SlideOut::Shift || in.slideOut == SlideOut::Legato) && !in.linkNext)) && in.fret > 0) {
                const int to = std::clamp(in.fret + (in.slideOut == SlideOut::OutUp ? 5 : -5), 1, kNumFrets);
                const double dur = std::clamp(0.4 * sounding, 0.04, 0.2);
                push(in.t1 - dur, Op::SlideTo, s, to, static_cast<float>(dur));
            }
            if (in.letRing) continue;
            if (nx && nx->t0 - in.t1 < 0.03) continue; // the next attack on this string takes over
            push(in.t1, Op::Release, s);
        }
        push(out_.duration + 0.05, Op::AllOff, 0);
        std::stable_sort(out_.actions.begin(), out_.actions.end(), [](const Action& a, const Action& b) { return a.t < b.t; });
    }

    static double ticksToSec(int ticks, const Inst& in) {
        const int bt = std::max(1, in.b->durationTicks);
        return ticks * (in.len / bt);
    }

    int prevOf(int i, const std::vector<int>& next) const {
        // the instance whose `next` is i (linear scan backwards over the same string)
        for (int k = i - 1; k >= 0 && k >= i - 64; --k) if (next[k] == i) return k;
        return -1;
    }

    const Song& song_;
    const Track& tr_;
    CompileOptions opt_;
    CompiledTab out_;
    bool direct_ = true;
    std::vector<Inst> insts_;
    std::deque<Note> extraNotes_;
};

} // namespace pg::tab
