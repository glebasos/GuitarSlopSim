#pragma once

// Guitar tab of the standalone app: the instrument, the string view and three cards (Playing,
// Guitar, Output), which the chord editor (builder + loop) replaces while it is open. Every control is one entry of `Ctl`: its range, default and text live in
// ctlSpec(), its value in GuitarModel::v, its rectangle in GuitarView::layout(). Painting, mouse
// handling, the preset file and the audio thread all work from that one list.
// UI thread only, except the plain Ctl / ctlSpec definitions, which the audio thread also uses.

#include "core/acoustic_body.h"
#include "core/chord_player.h"
#include "core/output_stage.h"
#include "core/performance_layer.h"
#include "core/string_vis.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace pg::ui {

enum class Ctl : int {
    Instrument, Technique,
    // playing
    PluckStyle, PickPos, PalmMute, Touch, Humanize, Action, Fretless, StrumMs, StrumAlt, SlideMs, Squeak, VibRate, WheelMode,
    // electric guitar
    Pickup, Volume, Tone, Cable, Load, Bleed, PoleOffset, DeadSpots, Tremolo,
    // acoustic guitar
    Mics, BodyOut, HBridge,
    // output
    OutMode, Trim, AmpGain, AmpBass, AmpMid, AmpTreble, Room, Master,
    // chord loop
    LoopTempo, LoopPattern, LoopSwing, LoopLevel, LoopRepeat,
    NumValues,
    // commands (no value)
    LoadIr = NumValues, PresetOpen, PresetSave, Record, Scope, TabStrip, Chord,
    LoopPlay, ChordEdit, ChordRoot, ChordKind, ShapePrev, ShapeNext, ChordHear, KeyFill,
    LoopStep, LoopAdd, LoopBeats, LoopLeft, LoopRight, LoopRemove, LoopClear,
    Count
};
constexpr int kNumCtlValues = static_cast<int>(Ctl::NumValues);
constexpr int idx(Ctl c) { return static_cast<int>(c); }

enum class CtlKind : uint8_t { Slider, Select, Segments, Toggle, Button };
struct CtlOpt { const char* text; double val; };
struct CtlSpec {
    CtlKind kind = CtlKind::Button;
    const char* label = "";
    double lo = 0.0, hi = 1.0, def = 0.0;
    bool log = false;
    const CtlOpt* opts = nullptr;
    int nOpts = 0;
};

namespace detail {
inline constexpr CtlOpt kPluck[] = {{"Stiff", 0}, {"Pick", 1}, {"Nail", 2}, {"Flesh", 3}, {"Slap", 4}, {"Pop", 5}};
inline constexpr CtlOpt kWheel[] = {{"Bend", 0}, {"Whammy", 1}, {"MPE", 2}};
inline constexpr CtlOpt kPu[] = {{"Bridge", 0}, {"B + M", 1}, {"Middle", 2}, {"M + N", 3}, {"Neck", 4}};
inline constexpr CtlOpt kCable[] = {{"Short, 250 pF", 250}, {"3 m, 450 pF", 450}, {"5 m, 750 pF", 750}, {"Long, 1 nF", 1000}};
inline constexpr CtlOpt kLoad[] = {{"1 M\xCE\xA9", 1.0e6}, {"230 k\xCE\xA9 (fuzz)", 230.0e3}, {"68 k\xCE\xA9 (Lo)", 68.0e3}};
inline constexpr CtlOpt kBleed[] = {{"Off", 0}, {"470 pF", 470}, {"680 pF", 680}, {"1 nF", 1000}};
inline constexpr CtlOpt kPole[] = {{"0 mm", 0}, {"0.5 mm", 0.5}, {"1 mm", 1.0}, {"1.5 mm", 1.5}};
inline constexpr CtlOpt kTrem[] = {{"Hardtail", 0}, {"Decked", 1}, {"Floating", 2}};
inline constexpr CtlOpt kMics[] = {{"Studio pair", 0}, {"Close, soundhole", 1}, {"Audience, 1 m", 2}, {"Player's ears", 3}, {"Wide spaced pair", 4}};
inline constexpr CtlOpt kBody[] = {{"Microphones", 0}, {"Piezo + IR", 1}};
inline constexpr auto kPatterns = [] {
    std::array<CtlOpt, kNumStrumPatterns> o{};
    for (int k = 0; k < kNumStrumPatterns; ++k) o[k] = {kStrumPatterns[k].name, static_cast<double>(k)};
    return o;
}();
inline constexpr CtlOpt kOut[] = {{"LINE OUT", 0}, {"AMP", 1}};
} // namespace detail

inline CtlSpec ctlSpec(Ctl c) {
    using K = CtlKind;
    auto sl = [](const char* l, double lo, double hi, double d, bool lg = false) { return CtlSpec{K::Slider, l, lo, hi, d, lg, nullptr, 0}; };
    auto tg = [](const char* l, double d) { return CtlSpec{K::Toggle, l, 0.0, 1.0, d, false, nullptr, 0}; };
    // lo / hi of a choice bound what a preset file may set, not only the listed options
    auto ch = []<size_t N>(K k, const char* l, const CtlOpt (&o)[N], double lo, double hi, double d) {
        return CtlSpec{k, l, lo, hi, d, false, o, static_cast<int>(N)};
    };
    switch (c) {
    case Ctl::Instrument: return {K::Segments, "Guitar", 0.0, kNumInstruments - 1.0, 0.0, false, nullptr, kNumInstruments};
    case Ctl::Technique:  return {K::Select, "Technique", 0.0, kNumPlayModes - 1.0, 0.0, false, nullptr, kNumPlayModes};
    case Ctl::PluckStyle: return ch(K::Segments, "Pick", detail::kPluck, 0, 5, 1);
    case Ctl::PickPos:    return sl("Pick position", 0.15, 0.95, 0.82);
    case Ctl::PalmMute:   return sl("Palm mute", 0.0, 1.0, 0.0);
    case Ctl::Touch:      return sl("Touch", 0.0, 1.0, 0.5);
    case Ctl::Humanize:   return sl("Humanize", 0.0, 1.0, 0.4);
    case Ctl::Action:     return sl("String height", 0.5, 2.0, 1.0, true);
    case Ctl::Fretless:   return tg("Fretless", 0.0);
    case Ctl::StrumMs:    return sl("Strum time", 2.0, 120.0, 28.0, true);
    case Ctl::StrumAlt:   return tg("Alternate strum", 1.0);
    case Ctl::SlideMs:    return sl("Slide time", 20.0, 600.0, 120.0, true);
    case Ctl::Squeak:     return sl("String squeak", 0.0, 1.0, 0.5);
    case Ctl::VibRate:    return sl("Vibrato rate", 3.0, 9.0, 5.5);
    case Ctl::WheelMode:  return ch(K::Select, "Pitch wheel", detail::kWheel, 0, 2, 0);
    case Ctl::Pickup:     return ch(K::Segments, "Pickup", detail::kPu, 0, 4, 4);
    case Ctl::Volume:     return sl("Volume", 0.0, 1.0, 1.0);
    case Ctl::Tone:       return sl("Tone", 0.0, 1.0, 0.88);
    case Ctl::Cable:      return ch(K::Select, "Cable", detail::kCable, 50.0, 1500.0, 450);
    case Ctl::Load:       return ch(K::Select, "Input load", detail::kLoad, 10.0e3, 10.0e6, 1.0e6);
    case Ctl::Bleed:      return ch(K::Select, "Treble bleed", detail::kBleed, 0.0, 1500.0, 0);
    case Ctl::PoleOffset: return ch(K::Select, "Pole offset", detail::kPole, -2.0, 2.0, 0.0);
    case Ctl::DeadSpots:  return tg("Neck dead spots", 1.0);
    case Ctl::Tremolo:    return ch(K::Select, "Bridge", detail::kTrem, 0, 2, 0);
    case Ctl::Mics:       return ch(K::Select, "Placement", detail::kMics, 0, 4, 0);
    case Ctl::BodyOut:    return ch(K::Select, "Sound from", detail::kBody, 0, 1, 0);
    case Ctl::HBridge:    return tg("Sideways bridge motion", 0.0);
    case Ctl::OutMode:    return ch(K::Segments, "Output", detail::kOut, 0, 1, 1);
    case Ctl::Trim:       return sl("Line out trim", OutputStage::kMinTrimDb, OutputStage::kMaxTrimDb, 0.0);
    case Ctl::AmpGain:    return sl("Gain", 0.0, 1.0, 0.30);
    case Ctl::AmpBass:    return sl("Bass", 0.0, 1.0, 0.5);
    case Ctl::AmpMid:     return sl("Mid", 0.0, 1.0, 0.5);
    case Ctl::AmpTreble:  return sl("Treble", 0.0, 1.0, 0.5);
    case Ctl::Room:       return sl("Room", 0.0, 1.0, 0.25);
    case Ctl::Master:     return sl("Output volume", -18.0, 18.0, 0.0);
    case Ctl::LoopTempo:  return sl("Tempo", 40.0, 240.0, 96.0);
    case Ctl::LoopPattern: return {K::Select, "Pattern", 0.0, kNumStrumPatterns - 1.0, 2.0, false, detail::kPatterns.data(), kNumStrumPatterns};
    case Ctl::LoopSwing:  return sl("Swing", 0.0, 1.0, 0.0);
    case Ctl::LoopLevel:  return sl("How hard", 0.2, 1.0, 0.65);
    case Ctl::LoopRepeat: return tg("Repeat", 1.0);
    default:              return CtlSpec{};
    }
}

struct GuitarModel {
    std::array<double, kNumCtlValues> v{};
    GuitarModel() { for (int k = 0; k < kNumCtlValues; ++k) v[k] = ctlSpec(static_cast<Ctl>(k)).def; }
    double& operator[](Ctl c) { return v[idx(c)]; }
    double operator[](Ctl c) const { return v[idx(c)]; }
    int i(Ctl c) const { return static_cast<int>(std::lround(v[idx(c)])); }
};

constexpr int kLoopBeats[4] = {1, 2, 4, 8}; // lengths offered for a loop step

// What the view shows but does not own
struct GuitarLive {
    const StringVisSnapshot* vis = nullptr;
    const double* energy = nullptr;           // per course
    std::array<int, kMaxStrings> frets{};     // per course, -1 = muted
    std::array<std::string, kMaxStrings> openNotes{};
    int numCourses = 6;
    int activeChord = 0;                      // pad last played, and the one the builder edits
    const ChordBook* chords = nullptr;
    ChordIdent ident{};                       // of the active pad
    int shapeIdx = -1, numShapes = 0;         // the active pad among the known shapes (-1 = hand-made)
    int selStep = -1;
    int playStep = -1;                        // loop step sounding now, -1 = stopped
    double playPhase = 0.0;                   // 0..1 through it
    const float* scope = nullptr;             // ring of scopeRing samples; scopeN of them are shown
    int scopeRing = 1, scopeN = 0, scopeStart = 0;
    double peakL = 0.0, peakR = 0.0;          // full scale = 1
    double lineVolts = 0.0;                   // held peak at the guitar's jack
    double linePeak = 0.0;                    // held peak of the DI signal, full scale = 1
    double recordSec = -1.0;                  // < 0 = not recording
    std::string irName;                       // empty = none
    std::wstring tabStatus;
    bool sideProfile = false;
};

struct GuitarHit {
    enum class Kind { None, Control, Fret, Strum } kind = Kind::None;
    Ctl ctl = Ctl::Count;
    int option = -1;   // Segments: which one; Chord: which pad; LoopStep: which step
    int course = 0, fret = 0;
    double posNorm = 0.82;
};

class GuitarView {
public:
    static constexpr int kMargin = 16;

    struct Item { Ctl ctl; RECT r; int option = -1; };

    void layout(const RECT& area, const GuitarModel& m, const ChordBook& chords, bool chordEdit) {
        edit_ = chordEdit;
        items_.clear();
        notes_.clear();
        const auto inst = static_cast<InstrumentType>(m.i(Ctl::Instrument));
        electric_ = isElectricInstrument(inst);
        six_ = instrumentNumCoursesHint(inst) == 6;
        const int W = std::min<int>(area.right - area.left - 2 * kMargin, 1500);
        const int x0 = (area.left + area.right - W) / 2;
        int y = area.top + 10;

        // guitars, grouped: acoustic | electric | bass
        {
            constexpr int gap = 6, groupGap = 18;
            const int w = (W - 7 * gap - 2 * groupGap) / 10;
            int x = x0;
            for (int k = 0; k < 10; ++k) {
                items_.push_back({Ctl::Instrument, {x, y, x + w, y + 32}, kInstOrder[k]});
                x += w + ((k == 3 || k == 7) ? groupGap : gap);
            }
            y += 32 + 10;
        }
        const int cardsH = 30 + 8 * kRow + 6;
        const int spare = area.bottom - 34 - y - (34 + 10 + cardsH + 10); // board + scope
        const int boardH = std::clamp(spare - 130, 170, 250);
        board_ = {x0, y, x0 + W, y + boardH};
        y += boardH + 10;

        {
            constexpr int n = ChordBook::kPads, loopW = 96, editW = 104;
            const int w = (W - loopW - editW - 12 - 12 - (n - 1) * 6) / n;
            for (int k = 0; k < n; ++k)
                items_.push_back({Ctl::Chord, {x0 + k * (w + 6), y, x0 + k * (w + 6) + w, y + 34}, k});
            items_.push_back({Ctl::LoopPlay, {x0 + W - editW - 6 - loopW, y, x0 + W - editW - 6, y + 34}});
            items_.push_back({Ctl::ChordEdit, {x0 + W - editW, y, x0 + W, y + 34}});
            y += 34 + 10;
        }

        numCards_ = edit_ ? 2 : 3;
        const int cw = (W - (numCards_ - 1) * 12) / numCards_;
        for (int k = 0; k < numCards_; ++k) card_[k] = {x0 + k * (cw + 12), y, x0 + k * (cw + 12) + cw, y + cardsH};
        auto cell = [&](int k, int r, int col, int cols, int hRows = 1) {
            const int in = 12, g = 12;
            const int w = (cw - 2 * in - (cols - 1) * g) / cols;
            const int cx = card_[k].left + in + col * (w + g);
            const int cy = card_[k].top + 30 + r * kRow;
            return RECT{cx, cy, cx + w, cy + hRows * kRow - 6};
        };
        auto put = [&](Ctl c, const RECT& r, int opt = -1) { items_.push_back({c, r, opt}); };
        auto segs = [&](Ctl c, int k, int r, int hRows = 1) {
            const int n = ctlSpec(c).nOpts;
            const RECT f = cell(k, r, 0, 1, hRows);
            for (int o = 0; o < n; ++o)
                put(c, {f.left + (f.right - f.left) * o / n, f.top, f.left + (f.right - f.left) * (o + 1) / n, f.bottom}, o);
        };
        if (edit_) layoutChordEditor(cell, put, chords, six_);
        else {
        // Playing
        put(Ctl::Technique, cell(0, 0, 0, 1));
        segs(Ctl::PluckStyle, 0, 1);
        static constexpr Ctl kPlay[6][2] = {{Ctl::Touch, Ctl::Humanize}, {Ctl::PickPos, Ctl::PalmMute}, {Ctl::Action, Ctl::Fretless},
                                            {Ctl::StrumMs, Ctl::StrumAlt}, {Ctl::SlideMs, Ctl::Squeak}, {Ctl::VibRate, Ctl::WheelMode}};
        for (int r = 0; r < 6; ++r) for (int c = 0; c < 2; ++c) put(kPlay[r][c], cell(0, 2 + r, c, 2));
        // Guitar
        if (electric_) {
            segs(Ctl::Pickup, 1, 0);
            static constexpr Ctl kEl[4][2] = {{Ctl::Volume, Ctl::Tone}, {Ctl::Cable, Ctl::Load}, {Ctl::Bleed, Ctl::PoleOffset}, {Ctl::Tremolo, Ctl::DeadSpots}};
            for (int r = 0; r < 4; ++r) for (int c = 0; c < 2; ++c) put(kEl[r][c], cell(1, 1 + r, c, 2));
        } else {
            put(Ctl::BodyOut, cell(1, 0, 0, 1));
            put(m.i(Ctl::BodyOut) == 0 ? Ctl::Mics : Ctl::LoadIr, cell(1, 1, 0, 1));
            put(Ctl::HBridge, cell(1, 2, 0, 1));
        }
        put(Ctl::PresetOpen, cell(1, 7, 0, 2));
        put(Ctl::PresetSave, cell(1, 7, 1, 2));
        // Output
        if (electric_) {
            segs(Ctl::OutMode, 2, 0, 2);
            if (m.i(Ctl::OutMode) == 0) {
                put(Ctl::Trim, cell(2, 2, 0, 1));
                notes_.push_back({cell(2, 3, 0, 1, 2), L"Dry signal from the jack: no amp, cab or room. 0 dBFS = 12.2 dBu, the usual level for amp sims; use the trim if yours expects more or less."});
            } else {
                static constexpr Ctl kAmp[3][2] = {{Ctl::AmpGain, Ctl::AmpBass}, {Ctl::AmpMid, Ctl::AmpTreble}, {Ctl::Room, Ctl::Master}};
                for (int r = 0; r < 3; ++r) for (int c = 0; c < 2; ++c) put(kAmp[r][c], cell(2, 2 + r, c, 2));
            }
        } else {
            put(Ctl::Room, cell(2, 0, 0, 2));
            put(Ctl::Master, cell(2, 0, 1, 2));
        }
        meter_ = cell(2, electric_ ? 5 : 1, 0, 1, 2);
        put(Ctl::Record, cell(2, 7, 0, 1));
        }
        y += cardsH + 10;

        const int bottom = area.bottom - 34;
        scope_ = (bottom - y >= 56) ? RECT{x0, y, x0 + W, bottom} : RECT{0, 0, 0, 0};
        if (scope_.right > scope_.left) put(Ctl::Scope, scope_);
        strip_ = {x0, area.bottom - 28, x0 + W, area.bottom - 6};
        put(Ctl::TabStrip, {strip_.right - 330, strip_.top, strip_.right, strip_.bottom});

        // string geometry: nut at the left, saddle at the right, to scale
        nutX_ = board_.left + 50;
        saddleX_ = board_.right - 26;
        numFrets_ = fretCount(inst);
        endX_ = fretX(numFrets_) + 8;
    }

    // Two cards: the builder for the active pad, and the loop
    template <class Cell, class Put>
    void layoutChordEditor(const Cell& cell, const Put& put, const ChordBook& chords, bool six) {
        for (int k = 0; k < 12; ++k) {
            const RECT f = cell(0, 0, 0, 1);
            put(Ctl::ChordRoot, {f.left + (f.right - f.left) * k / 12, f.top, f.left + (f.right - f.left) * (k + 1) / 12, f.bottom}, k);
        }
        for (int k = 0; k < kNumChordTypes; ++k) {
            const RECT f = cell(0, 1 + k / 6, 0, 1);
            const int c = k % 6;
            put(Ctl::ChordKind, {f.left + (f.right - f.left) * c / 6, f.top, f.left + (f.right - f.left) * (c + 1) / 6, f.bottom}, k);
        }
        const RECT sh = cell(0, 4, 0, 1);
        put(Ctl::ShapePrev, {sh.left, sh.top, sh.left + 40, sh.bottom});
        put(Ctl::ShapeNext, {sh.right - 40, sh.top, sh.right, sh.bottom});
        shapeText_ = {sh.left + 44, sh.top, sh.right - 44, sh.bottom};
        put(Ctl::ChordHear, cell(0, 5, 0, 2));
        put(Ctl::KeyFill, cell(0, 5, 1, 2));
        notes_.push_back({cell(0, 6, 0, 1, 2), six ? L"Pick a root and a type, or make your own shape: click a fret to put a finger there, click the string name to open or mute the string."
                                                   : L"Pick a root and a type. Shapes are written for six strings; this guitar plays the same chord with its own fingering, shown above."});

        for (int k = 0; k < ChordBook::kMaxSteps; ++k) {
            if (k > chords.numSteps) break;
            const RECT f = cell(1, k / 8, 0, 1);
            const int c = k % 8;
            const RECT r{f.left + (f.right - f.left) * c / 8, f.top, f.left + (f.right - f.left) * (c + 1) / 8 - 3, f.bottom};
            if (k < chords.numSteps) put(Ctl::LoopStep, r, k); else put(Ctl::LoopAdd, r);
        }
        for (int k = 0; k < 4; ++k) {
            const RECT f = cell(1, 2, 0, 1);
            put(Ctl::LoopBeats, {f.left + (f.right - f.left) * k / 4, f.top, f.left + (f.right - f.left) * (k + 1) / 4 - 3, f.bottom}, k);
        }
        static constexpr Ctl kStep[4] = {Ctl::LoopLeft, Ctl::LoopRight, Ctl::LoopRemove, Ctl::LoopClear};
        for (int k = 0; k < 4; ++k) {
            const RECT f = cell(1, 3, 0, 1);
            put(kStep[k], {f.left + (f.right - f.left) * k / 4, f.top, f.left + (f.right - f.left) * (k + 1) / 4 - 3, f.bottom});
        }
        put(Ctl::LoopPattern, cell(1, 4, 0, 2));
        put(Ctl::LoopRepeat, cell(1, 4, 1, 2));
        put(Ctl::LoopTempo, cell(1, 5, 0, 2));
        put(Ctl::LoopSwing, cell(1, 5, 1, 2));
        put(Ctl::LoopLevel, cell(1, 6, 0, 2));
        put(Ctl::StrumMs, cell(1, 6, 1, 2));
        notes_.push_back({cell(1, 7, 0, 1), L"Ctrl+Space plays and stops. Change a pad and its steps change too."});
    }

    GuitarHit hit(int mx, int my, const std::array<int, kMaxStrings>& frets, int numCourses) const {
        GuitarHit h;
        const POINT p{mx, my};
        for (const Item& it : items_)
            if (PtInRect(&it.r, p)) { h.kind = GuitarHit::Kind::Control; h.ctl = it.ctl; h.option = it.option; return h; }
        if (PtInRect(&board_, p)) {
            const int nC = std::clamp(numCourses, 1, kMaxStrings);
            const int row = std::clamp(static_cast<int>(std::lround((my - rowY(nC - 1, nC)) / std::max(1.0, rowGap(nC)))), 0, nC - 1);
            h.course = nC - 1 - row;
            if (mx > endX_) {
                h.kind = GuitarHit::Kind::Strum;
                h.fret = frets[static_cast<size_t>(h.course)];
                h.posNorm = std::clamp(static_cast<double>(mx - nutX_) / (saddleX_ - nutX_), 0.70, 0.95);
            } else {
                h.kind = GuitarHit::Kind::Fret;
                for (int f = 1; f <= numFrets_ && mx > nutX_; ++f) { h.fret = f; if (mx <= fretX(f)) break; }
            }
        }
        return h;
    }

    double sliderValue(Ctl c, int mx) const {
        const RECT r = rectOf(c);
        return fromNorm(ctlSpec(c), static_cast<double>(mx - r.left) / std::max<int>(1, r.right - r.left));
    }
    static double toNorm(const CtlSpec& s, double v) {
        const double t = s.log ? std::log(std::max(v, s.lo) / s.lo) / std::log(s.hi / s.lo) : (v - s.lo) / (s.hi - s.lo);
        return std::clamp(t, 0.0, 1.0);
    }
    static double fromNorm(const CtlSpec& s, double t) {
        t = std::clamp(t, 0.0, 1.0);
        return s.log ? s.lo * std::pow(s.hi / s.lo, t) : s.lo + (s.hi - s.lo) * t;
    }

    // Menu of the pad sets. Returns 0 = cancelled, 1 = the open chords, 2.. = 2 + key (major) or 14 + key (minor)
    int popupPads(HWND hwnd) const {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, 1, L"Open chords (the first set)");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        for (int k = 0; k < 24; ++k)
            AppendMenuW(menu, MF_STRING | (k == 12 ? MF_MENUBARBREAK : 0u), static_cast<UINT_PTR>(k + 2),
                        (wide(pitchClassName(k % 12)) + (k < 12 ? L" major" : L" minor")).c_str());
        POINT p{rectOf(Ctl::KeyFill).left, rectOf(Ctl::KeyFill).bottom};
        ClientToScreen(hwnd, &p);
        const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        return r;
    }

    // Drop-down of a Select control; returns the chosen value or `cur`
    double popup(HWND hwnd, Ctl c, double cur) const {
        const CtlSpec s = ctlSpec(c);
        HMENU menu = CreatePopupMenu();
        for (int i = 0; i < s.nOpts; ++i) {
            const double val = s.opts ? s.opts[i].val : i;
            std::wstring w = wide(s.opts ? s.opts[i].text : playModeName(static_cast<PlayMode>(i)));
            if (c == Ctl::Technique && i < 12) w += L"\tF" + std::to_wstring(i + 1);
            AppendMenuW(menu, MF_STRING | (std::abs(val - cur) < 1e-9 ? MF_CHECKED : 0u), static_cast<UINT_PTR>(i + 1), w.c_str());
        }
        POINT p{rectOf(c).left, rectOf(c).bottom};
        ClientToScreen(hwnd, &p);
        const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        return r > 0 ? (s.opts ? s.opts[r - 1].val : r - 1.0) : cur;
    }

    void setHover(int mx, int my) { hover_ = {mx, my}; }

    void paint(HDC hdc, const GuitarModel& m, const GuitarLive& live) {
        ensureFonts();
        Gdiplus::Graphics g(hdc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        paintBoard(g, m, live);
        std::wstring kTitle[3] = {L"PLAYING", L"GUITAR", L"OUTPUT"};
        if (edit_ && live.chords) {
            kTitle[0] = L"CHORD ON PAD " + std::to_wstring(live.activeChord + 1) + L":  " + wide(chordName(live.chords->pads[live.activeChord]));
            const int beats = live.chords->totalBeats();
            const double sec = beats * 60.0 / m[Ctl::LoopTempo];
            kTitle[1] = beats ? fmt(L"LOOP:  %d beats, %.1f s", beats, sec) : std::wstring(L"LOOP");
        }
        for (int k = 0; k < numCards_; ++k) {
            box(g, card_[k], rgb(27, 30, 37), rgb(44, 49, 60), 8);
            text(g, {card_[k].left + 12, card_[k].top + 6, card_[k].right - 12, card_[k].top + 26}, kTitle[k], *fSmallB_, rgb(120, 130, 150), 0);
        }
        for (const Item& it : items_) paintItem(g, it, m, live);
        for (const auto& n : notes_) text(g, n.first, n.second.c_str(), *fSmall_, rgb(150, 158, 175), 0, true);
        if (edit_) {
            const std::wstring sh = live.chords ? wide(chordFretText(live.chords->pads[live.activeChord])) : std::wstring();
            text(g, shapeText_, live.shapeIdx >= 0 ? fmt(L"Shape %d of %d:   ", live.shapeIdx + 1, live.numShapes) + sh : L"Your own shape:   " + sh, *fUi_, rgb(226, 230, 240), 1);
        } else {
            if (!electric_) paintMicInfo(g, m, live);
            paintMeter(g, m, live);
        }
        if (scope_.right > scope_.left) paintScope(g, live);
        text(g, {strip_.left, strip_.top, strip_.right - 340, strip_.bottom},
             L"Z\u2013M, Q\u2013P, digits play (Shift = harder)   Space strums   \u2190\u2192 chord   \u2191\u2193 bend   F1\u2013F12 technique   Ctrl+Space loop   Ctrl+1\u20260 guitar",
             *fSmall_, rgb(110, 118, 135), 0);
    }

    bool isElectric() const { return electric_; }
    void destroy() { fSmall_.reset(); fSmallB_.reset(); fUi_.reset(); fBig_.reset(); }

private:
    static constexpr int kRow = 34;
    static constexpr int kInstOrder[10] = {0, 1, 2, 9, 3, 4, 7, 8, 5, 6};
    using Col = Gdiplus::Color;
    static Col rgb(int r, int g, int b, int a = 255) { return Col(static_cast<BYTE>(a), static_cast<BYTE>(r), static_cast<BYTE>(g), static_cast<BYTE>(b)); }

    static int fretCount(InstrumentType t) {
        switch (t) {
        case InstrumentType::ClassicalSpruce: case InstrumentType::ClassicalCedar: return 19;
        case InstrumentType::AcousticDreadnought: case InstrumentType::Acoustic12String: return 20;
        case InstrumentType::ElectricBass4: case InstrumentType::ElectricBass5: return 21;
        case InstrumentType::Electric7String: case InstrumentType::Electric8String: return 24;
        default: return 22;
        }
    }
    static const wchar_t* shortName(int i) {
        static constexpr const wchar_t* k[10] = {L"Classical", L"Cedar classical", L"Dreadnought", L"Strat", L"Les Paul",
                                                 L"4-string bass", L"5-string bass", L"7-string", L"8-string", L"12-string"};
        return k[std::clamp(i, 0, 9)];
    }

    RECT rectOf(Ctl c) const { for (const Item& it : items_) if (it.ctl == c) return it.r; return {0, 0, 1, 1}; }
    int fretX(int f) const { return nutX_ + static_cast<int>(std::lround((saddleX_ - nutX_) * (1.0 - std::exp2(-f / 12.0)))); }
    double rowGap(int nC) const { return nC > 1 ? (board_.bottom - board_.top - 56.0) / (nC - 1) : 0.0; }
    int rowY(int course, int nC) const { return board_.top + 28 + static_cast<int>(std::lround((nC - 1 - course) * rowGap(nC))); }

    void ensureFonts() {
        if (fUi_) return;
        auto mk = [](float px, int style) { return std::make_unique<Gdiplus::Font>(L"Segoe UI", px, style, Gdiplus::UnitPixel); };
        fSmall_ = mk(12.0f, Gdiplus::FontStyleRegular);
        fSmallB_ = mk(11.5f, Gdiplus::FontStyleBold);
        fUi_ = mk(13.0f, Gdiplus::FontStyleRegular);
        fBig_ = mk(17.0f, Gdiplus::FontStyleBold);
    }
    static std::wstring wide(const std::string& s) {
        wchar_t w[256];
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w, 256);
        return n > 0 ? std::wstring(w) : std::wstring();
    }
    template <class... A>
    static std::wstring fmt(const wchar_t* f, A... a) {
        wchar_t w[256];
        const int n = std::swprintf(w, 256, f, a...);
        return n > 0 ? std::wstring(w, static_cast<size_t>(n)) : std::wstring();
    }
    // align: 0 left, 1 centre, 2 right
    void text(Gdiplus::Graphics& g, const RECT& r, const std::wstring& s, const Gdiplus::Font& f, Col c, int align, bool wrap = false) const {
        Gdiplus::StringFormat sf;
        sf.SetAlignment(align == 0 ? Gdiplus::StringAlignmentNear : align == 1 ? Gdiplus::StringAlignmentCenter : Gdiplus::StringAlignmentFar);
        sf.SetLineAlignment(wrap ? Gdiplus::StringAlignmentNear : Gdiplus::StringAlignmentCenter);
        sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        if (!wrap) sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        Gdiplus::SolidBrush b(c);
        g.DrawString(s.c_str(), static_cast<INT>(s.size()), &f,
                     Gdiplus::RectF(static_cast<float>(r.left), static_cast<float>(r.top), static_cast<float>(r.right - r.left), static_cast<float>(r.bottom - r.top)), &sf, &b);
    }
    static void path(Gdiplus::GraphicsPath& p, const RECT& r, int rad) {
        const int l = r.left, t = r.top, R = r.right - 1, B = r.bottom - 1;
        const int d = std::max(1, std::min({2 * rad, R - l, B - t}));
        p.AddArc(l, t, d, d, 180.0f, 90.0f);
        p.AddArc(R - d, t, d, d, 270.0f, 90.0f);
        p.AddArc(R - d, B - d, d, d, 0.0f, 90.0f);
        p.AddArc(l, B - d, d, d, 90.0f, 90.0f);
        p.CloseFigure();
    }
    static void box(Gdiplus::Graphics& g, const RECT& r, Col fill, Col line, int rad) {
        Gdiplus::GraphicsPath p;
        path(p, r, rad);
        Gdiplus::SolidBrush b(fill);
        Gdiplus::Pen pen(line, 1.0f);
        g.FillPath(&b, &p);
        g.DrawPath(&pen, &p);
    }
    static void fillRect(Gdiplus::Graphics& g, int x, int y, int w, int h, Col c) {
        if (w <= 0 || h <= 0) return;
        Gdiplus::SolidBrush b(c);
        g.FillRectangle(&b, x, y, w, h);
    }
    static void disc(Gdiplus::Graphics& g, int cx, int cy, int rad, Col c) {
        Gdiplus::SolidBrush b(c);
        g.FillEllipse(&b, cx - rad, cy - rad, 2 * rad, 2 * rad);
    }

    static std::wstring valueText(Ctl c, double v) {
        const CtlSpec s = ctlSpec(c);
        if (s.kind == CtlKind::Select && s.opts) {
            for (int i = 0; i < s.nOpts; ++i) if (std::abs(s.opts[i].val - v) < 1e-6 * std::max(1.0, std::abs(v))) return wide(s.opts[i].text);
            if (c == Ctl::Load) return fmt(L"%.0f k\u03A9", v / 1000.0);
            return c == Ctl::PoleOffset ? fmt(L"%.1f mm", v) : fmt(L"%.0f pF", v);
        }
        switch (c) {
        case Ctl::Technique: return wide(playModeName(static_cast<PlayMode>(static_cast<int>(std::lround(v)))));
        case Ctl::Touch: return std::abs(v - 0.5) < 0.02 ? L"normal" : fmt(v < 0.5 ? L"softer %.0f" : L"firmer %.0f", std::abs(v - 0.5) * 200.0);
        case Ctl::PickPos: return v > 0.89 ? fmt(L"%.0f%%, bridge", 100.0 * v) : v < 0.74 ? fmt(L"%.0f%%, neck", 100.0 * v) : fmt(L"%.0f%%", 100.0 * v);
        case Ctl::Action: return fmt(L"\u00D7%.2f", v);
        case Ctl::StrumMs: case Ctl::SlideMs: return fmt(L"%.0f ms", v);
        case Ctl::VibRate: return fmt(L"%.1f Hz", v);
        case Ctl::LoopTempo: return fmt(L"%.0f BPM", v);
        case Ctl::Trim: case Ctl::Master: return fmt(L"%+.1f dB", v);
        case Ctl::AmpGain: case Ctl::AmpBass: case Ctl::AmpMid: case Ctl::AmpTreble: return fmt(L"%.1f", 10.0 * v);
        default: return fmt(L"%.0f%%", 100.0 * v);
        }
    }

    void paintItem(Gdiplus::Graphics& g, const Item& it, const GuitarModel& m, const GuitarLive& live) const {
        const RECT& r = it.r;
        const bool h = PtInRect(&r, hover_) != 0;
        const Col face = h ? rgb(47, 52, 64) : rgb(37, 41, 50), edge = rgb(58, 64, 78);
        const Col on = rgb(45, 118, 210), onEdge = rgb(100, 175, 255), white = rgb(255, 255, 255);
        const Col ink = rgb(226, 230, 240), soft = rgb(200, 206, 218), dim = rgb(150, 158, 175);
        switch (it.ctl) {
        case Ctl::Scope: return;
        case Ctl::TabStrip:
            text(g, r, live.tabStatus, *fSmall_, h ? rgb(170, 210, 255) : rgb(120, 165, 225), 2);
            return;
        case Ctl::Chord: {
            const bool act = live.activeChord == it.option;
            const bool sounding = live.playStep >= 0 && live.chords->steps[live.playStep].pad == it.option;
            box(g, r, sounding ? rgb(38, 120, 78) : act && edit_ ? on : face, act ? onEdge : sounding ? rgb(110, 220, 160) : edge, 6);
            text(g, r, wide(chordName(live.chords->pads[it.option])), *fUi_, ink, 1);
            return;
        }
        case Ctl::LoopPlay: {
            const bool p = live.playStep >= 0;
            box(g, r, p ? rgb(38, 120, 78) : face, p ? rgb(110, 220, 160) : edge, 6);
            text(g, r, p ? L"\u25A0  Stop loop" : L"\u25B6  Play loop", *fUi_, live.chords->numSteps ? ink : dim, 1);
            return;
        }
        case Ctl::ChordEdit:
            box(g, r, edit_ ? on : face, edit_ ? onEdge : edge, 6);
            text(g, r, edit_ ? L"Done" : L"Edit chords", *fUi_, ink, 1);
            return;
        case Ctl::ChordRoot: case Ctl::ChordKind: case Ctl::LoopBeats: {
            const bool step = live.selStep >= 0 && live.selStep < live.chords->numSteps;
            const bool sel = it.ctl == Ctl::ChordRoot ? live.ident.root == it.option
                           : it.ctl == Ctl::ChordKind ? live.ident.type == it.option
                           : step && live.chords->steps[live.selStep].beats == kLoopBeats[it.option];
            const std::wstring s = it.ctl == Ctl::ChordRoot ? wide(pitchClassName(it.option))
                                 : it.ctl == Ctl::ChordKind ? wide(kChordTypes[it.option].label)
                                 : fmt(it.option ? L"%d beats" : L"%d beat", kLoopBeats[it.option]);
            box(g, {r.left, r.top, r.right - 2, r.bottom}, sel ? on : face, sel ? onEdge : edge, 5);
            text(g, {r.left, r.top, r.right - 2, r.bottom}, s, *fSmall_, sel ? white : it.ctl == Ctl::LoopBeats && !step ? rgb(100, 108, 125) : soft, 1);
            return;
        }
        case Ctl::LoopStep: {
            const ChordBook::Step& st = live.chords->steps[it.option];
            const bool sel = live.selStep == it.option;
            box(g, r, face, sel ? onEdge : edge, 5);
            if (live.playStep == it.option)
                box(g, {r.left, r.top, r.left + 6 + static_cast<int>((r.right - r.left - 6) * live.playPhase), r.bottom}, rgb(38, 120, 78), rgb(110, 220, 160), 5);
            text(g, {r.left, r.top, r.right, r.bottom - 10}, wide(chordName(live.chords->pads[st.pad])), *fSmall_, ink, 1);
            for (int b = 0; b < st.beats; ++b) { // one dot per beat
                const int gap = std::min<int>(6, (r.right - r.left - 8) / std::max(1, st.beats));
                disc(g, (r.left + r.right) / 2 - gap * (st.beats - 1) / 2 + gap * b, r.bottom - 7, 1, sel ? rgb(170, 210, 255) : dim);
            }
            return;
        }
        case Ctl::LoopAdd: case Ctl::ShapePrev: case Ctl::ShapeNext: case Ctl::ChordHear: case Ctl::KeyFill:
        case Ctl::LoopLeft: case Ctl::LoopRight: case Ctl::LoopRemove: case Ctl::LoopClear: {
            const bool needsStep = it.ctl == Ctl::LoopLeft || it.ctl == Ctl::LoopRight || it.ctl == Ctl::LoopRemove;
            const bool off = (needsStep && live.selStep < 0) || (it.ctl == Ctl::LoopClear && live.chords->numSteps == 0) ||
                             ((it.ctl == Ctl::ShapePrev || it.ctl == Ctl::ShapeNext) && live.numShapes == 0);
            const std::wstring s = it.ctl == Ctl::LoopAdd ? L"+ " + wide(chordName(live.chords->pads[live.activeChord]))
                                 : it.ctl == Ctl::ShapePrev ? L"\u25C0" : it.ctl == Ctl::ShapeNext ? L"\u25B6"
                                 : it.ctl == Ctl::ChordHear ? L"Hear it" : it.ctl == Ctl::KeyFill ? L"Fill the pads\u2026"
                                 : it.ctl == Ctl::LoopLeft ? L"Move left" : it.ctl == Ctl::LoopRight ? L"Move right"
                                 : it.ctl == Ctl::LoopRemove ? L"Remove" : L"Clear all";
            box(g, r, off ? rgb(31, 34, 42) : face, off ? rgb(44, 49, 60) : it.ctl == Ctl::LoopAdd ? rgb(80, 130, 195) : edge, 5);
            text(g, r, s, *fSmall_, off ? rgb(100, 108, 125) : ink, 1);
            return;
        }
        case Ctl::Instrument: {
            const bool sel = m.i(Ctl::Instrument) == it.option;
            box(g, r, sel ? on : face, sel ? onEdge : edge, 6);
            text(g, r, shortName(it.option), *fUi_, sel ? white : soft, 1);
            return;
        }
        case Ctl::OutMode: {
            const bool sel = m.i(Ctl::OutMode) == it.option;
            RECT q = r;
            if (it.option == 0) q.right -= 3; else q.left += 3;
            box(g, q, sel ? on : face, sel ? onEdge : edge, 8);
            const int mid = (q.top + q.bottom) / 2;
            text(g, {q.left, q.top + 6, q.right, mid + 7}, it.option == 0 ? L"LINE OUT" : L"AMP", *fBig_, sel ? white : soft, 1);
            text(g, {q.left, mid + 5, q.right, q.bottom - 5}, it.option == 0 ? L"dry DI for amp sims" : L"built-in amp + cab", *fSmall_, sel ? rgb(214, 232, 255) : dim, 1);
            return;
        }
        case Ctl::Record: {
            const bool rec = live.recordSec >= 0.0;
            const int t = static_cast<int>(std::max(0.0, live.recordSec));
            box(g, r, rec ? rgb(150, 40, 44) : face, rec ? rgb(235, 100, 100) : edge, 6);
            text(g, r, rec ? fmt(L"\u25A0  Stop and save   %d:%02d", t / 60, t % 60)
                           : std::wstring(electric_ && m.i(Ctl::OutMode) == 1 ? L"\u25CF  Record to WAV (output + dry DI)" : L"\u25CF  Record to WAV"), *fUi_, ink, 1);
            return;
        }
        case Ctl::PresetOpen: case Ctl::PresetSave: case Ctl::LoadIr:
            box(g, r, face, edge, 6);
            text(g, r, it.ctl == Ctl::PresetOpen ? std::wstring(L"Open preset\u2026") : it.ctl == Ctl::PresetSave ? std::wstring(L"Save preset\u2026")
                       : live.irName.empty() ? std::wstring(L"Load a body IR (WAV)\u2026") : L"IR: " + wide(live.irName) + L"  (right-click clears)",
                 *fUi_, ink, 1);
            return;
        default: break;
        }
        const CtlSpec s = ctlSpec(it.ctl);
        const double v = m[it.ctl];
        switch (s.kind) {
        case CtlKind::Segments: {
            const bool sel = std::abs(v - s.opts[it.option].val) < 1e-9;
            const RECT q{r.left, r.top, r.right - 2, r.bottom};
            box(g, q, sel ? on : face, sel ? onEdge : edge, 5);
            text(g, q, wide(s.opts[it.option].text), *fSmall_, sel ? white : soft, 1);
            break;
        }
        case CtlKind::Select:
            box(g, r, face, edge, 5);
            text(g, {r.left + 6, r.top, r.right - 20, r.bottom}, wide(s.label), *fSmall_, dim, 0);
            text(g, {r.left + 64, r.top, r.right - 18, r.bottom}, valueText(it.ctl, v), *fSmall_, ink, 2);
            text(g, {r.right - 20, r.top, r.right - 2, r.bottom}, L"\u25BE", *fSmall_, dim, 1);
            break;
        case CtlKind::Toggle: {
            const bool sel = v > 0.5;
            const int cy = (r.top + r.bottom) / 2;
            text(g, {r.left, r.top, r.right - 38, r.bottom}, wide(s.label), *fSmall_, h ? ink : soft, 0);
            box(g, {r.right - 34, cy - 8, r.right, cy + 9}, sel ? on : rgb(50, 55, 67), sel ? onEdge : rgb(76, 83, 99), 8);
            disc(g, sel ? r.right - 10 : r.right - 25, cy, 6, sel ? white : rgb(160, 168, 184));
            break;
        }
        default: {
            const RECT cap{r.left, r.top, r.right, r.bottom - 9};
            text(g, cap, wide(s.label), *fSmall_, dim, 0);
            text(g, {r.left + 60, cap.top, cap.right, cap.bottom}, valueText(it.ctl, v), *fSmall_, ink, 2);
            const int ty = r.bottom - 6, w = r.right - r.left;
            const int x = r.left + static_cast<int>(w * toNorm(s, v));
            const double t0 = toNorm(s, s.def);
            box(g, {r.left, ty - 2, r.right, ty + 3}, rgb(48, 53, 65), rgb(48, 53, 65), 2);
            if (x > r.left + 3) box(g, {r.left, ty - 2, x, ty + 3}, on, on, 2);
            if (t0 > 0.02 && t0 < 0.98) fillRect(g, r.left + static_cast<int>(w * t0), ty - 5, 1, 11, rgb(120, 130, 150)); // default mark
            disc(g, std::clamp<int>(x, r.left + 5, r.right - 5), ty, 5, h ? white : rgb(215, 222, 235));
        }
        }
    }

    void paintMicInfo(Gdiplus::Graphics& g, const GuitarModel& m, const GuitarLive& live) const {
        const RECT& c = card_[1];
        std::wstring s;
        if (m.i(Ctl::BodyOut) == 0) {
            Vec3 a{}, b{};
            virtualMicPresetPositions(static_cast<VirtualMicPreset>(m.i(Ctl::Mics)), a, b);
            s = fmt(L"Left mic at (%.2f, %.2f, %.2f) m, right mic at (%.2f, %.2f, %.2f) m from the bridge.", a.x, a.y, a.z, b.x, b.y, b.z);
            std::replace(s.begin(), s.end(), L'-', L'\u2212'); // a hyphen would break the line there
        } else {
            s = live.irName.empty() ? L"No IR loaded: this is the bare under-saddle pickup." : L"Under-saddle pickup through your microphone IR.";
        }
        text(g, {c.left + 12, c.top + 30 + 3 * kRow + 4, c.right - 12, c.top + 30 + 6 * kRow}, s, *fSmall_, rgb(130, 138, 155), 0, true);
    }

    void paintMeter(Gdiplus::Graphics& g, const GuitarModel& m, const GuitarLive& live) const {
        const bool line = electric_ && m.i(Ctl::OutMode) == 0;
        const RECT r = meter_;
        const double pk[2] = {live.peakL, live.peakR};
        const int barL = r.left + 14, barR = r.right;
        auto toX = [&](double dB) { return barL + 1 + static_cast<int>((barR - barL - 2) * std::clamp((dB + 60.0) / 60.0, 0.0, 1.0)); };
        for (int c = 0; c < 2; ++c) {
            const int y = r.top + 4 + c * 13;
            text(g, {r.left, y - 3, r.left + 14, y + 12}, c ? L"R" : L"L", *fSmallB_, rgb(120, 130, 150), 0);
            box(g, {barL, y, barR, y + 9}, rgb(18, 20, 25), rgb(44, 49, 60), 2);
            const int x = toX(20.0 * std::log10(std::max(1e-6, pk[c]))), g0 = toX(-12.0), y0 = toX(-3.0);
            fillRect(g, barL + 1, y + 1, std::min(x, g0) - barL - 1, 7, rgb(70, 200, 130));
            fillRect(g, g0, y + 1, std::min(x, y0) - g0, 7, rgb(225, 190, 70));
            fillRect(g, y0, y + 1, x - y0, 7, rgb(235, 90, 80));
        }
        const double dB = 20.0 * std::log10(std::max(1e-6, line ? live.linePeak : std::max(live.peakL, live.peakR)));
        std::wstring s = dB < -59.0 ? std::wstring(L"silent") : fmt(L"peak %.1f dBFS", dB);
        if (line && dB >= -59.0) s = fmt(L"peak %.2f V at the jack = %.1f dBFS", live.lineVolts, dB) + (dB >= 0.0 ? L", clipping: lower the trim" : L"");
        text(g, {barL, r.top + 32, r.right, r.bottom}, s, *fSmall_, dB >= 0.0 ? rgb(255, 120, 110) : rgb(170, 178, 195), 0);
    }

    void paintBoard(Gdiplus::Graphics& g, const GuitarModel& m, const GuitarLive& live) const {
        const auto inst = static_cast<InstrumentType>(m.i(Ctl::Instrument));
        const bool bass = isBassInstrument(inst);
        const int left = board_.left, top = board_.top, bot = board_.bottom, H = bot - top;
        const int cy = (top + bot) / 2;
        auto toX = [&](double pos) { return nutX_ + static_cast<int>(std::lround((saddleX_ - nutX_) * pos)); };
        // body: spruce / cedar top or a dark electric finish
        Col body = rgb(196, 160, 104), bodyEdge = rgb(150, 118, 74);
        if (inst == InstrumentType::ClassicalCedar) { body = rgb(158, 104, 62); bodyEdge = rgb(118, 76, 44); }
        if (electric_) { body = rgb(44, 58, 74); bodyEdge = rgb(70, 88, 108); }
        if (inst == InstrumentType::ElectricLesPaulPAF) { body = rgb(110, 44, 26); bodyEdge = rgb(150, 80, 48); }
        if (bass) { body = rgb(58, 48, 44); bodyEdge = rgb(92, 78, 70); }
        box(g, board_, body, bodyEdge, 10);
        Gdiplus::GraphicsPath clip;
        path(clip, board_, 10);
        g.SetClip(&clip);
        if (!electric_) { // soundhole with its rosette
            const int cx = toX(0.795), rad = std::min((saddleX_ - nutX_) * 75 / 1000, H / 2 - 14);
            Gdiplus::Pen ring(rgb(92, 60, 36), 7.0f);
            g.DrawEllipse(&ring, cx - rad - 7, cy - rad - 7, 2 * rad + 14, 2 * rad + 14);
            disc(g, cx, cy, rad, rgb(26, 20, 16));
        }
        // fretboard and headstock end
        const bool maple = inst == InstrumentType::ElectricStrat || bass;
        fillRect(g, left, top, endX_ - left, H, maple ? rgb(178, 138, 88) : rgb(56, 37, 27));
        fillRect(g, left, top, nutX_ - left - 3, H, maple ? rgb(150, 114, 70) : rgb(40, 27, 20));
        const bool fretless = m[Ctl::Fretless] > 0.5;
        const Col dot = maple ? rgb(40, 32, 26) : rgb(214, 208, 192);
        for (int f = 1; f <= numFrets_; ++f) {
            const int x = fretX(f), xp = fretX(f - 1);
            fillRect(g, x - 1, top, fretless ? 1 : 2, H, fretless ? rgb(150, 130, 105, 110) : rgb(196, 199, 206));
            const int k = f % 12;
            if (k == 3 || k == 5 || k == 7 || k == 9 || k == 0) {
                const int cx = (xp + x) / 2, rad = std::clamp((x - xp - 5) / 2, 2, 4);
                if (k == 0) { disc(g, cx, cy - H / 5, rad, dot); disc(g, cx, cy + H / 5, rad, dot); }
                else disc(g, cx, cy, rad, dot);
                text(g, {cx - 14, bot - 16, cx + 14, bot - 1}, std::to_wstring(f), *fSmallB_, maple ? rgb(60, 44, 30) : rgb(170, 150, 128), 1);
            }
        }
        fillRect(g, nutX_ - 5, top, 5, H, rgb(236, 230, 212));
        const StringVisSnapshot* vis = (live.vis && live.vis->frame > 0 && live.vis->numCourses == live.numCourses) ? live.vis : nullptr;
        if (electric_ && vis) { // pickups, the selected ones lit
            const int sel = m.i(Ctl::Pickup);
            const bool act[3] = {sel <= 1, sel >= 1 && sel <= 3, sel >= 3};
            const bool hum = inst != InstrumentType::ElectricStrat && !bass;
            for (int i = 0; i < vis->numPickups; ++i) {
                if (hum && i == 1 && !act[1]) continue; // these guitars have no middle pickup; the selector still offers one
                const int x = toX(vis->pickupPos[i]), hw = hum ? 17 : 9;
                box(g, {x - hw, top + 14, x + hw, bot - 20}, act[i] ? rgb(232, 230, 222) : rgb(28, 30, 35), act[i] ? rgb(255, 214, 130) : rgb(84, 90, 102), 7);
            }
        }
        fillRect(g, saddleX_ - 3, top + 12, 14, H - 24, electric_ ? rgb(176, 182, 192) : rgb(48, 32, 24));
        if (m[Ctl::PalmMute] > 0.02) fillRect(g, saddleX_ - 34, top, 34, H, rgb(222, 170, 140, static_cast<int>(40 + 130 * m[Ctl::PalmMute])));
        // where the pick strikes
        const int px = toX(m[Ctl::PickPos]);
        Gdiplus::Pen pk(electric_ ? rgb(110, 190, 255, 200) : rgb(20, 80, 150, 210), 1.5f);
        pk.SetDashStyle(Gdiplus::DashStyleDash);
        g.DrawLine(&pk, px, top + 14, px, bot - 3);
        const Gdiplus::Point tri[3] = {Gdiplus::Point(px - 7, top + 3), Gdiplus::Point(px + 7, top + 3), Gdiplus::Point(px, top + 15)};
        Gdiplus::SolidBrush pb(rgb(70, 150, 240));
        g.FillPolygon(&pb, tri, 3);

        // strings with their live shape (in-plane motion, as seen from the front)
        const int nC = std::clamp(live.numCourses, 1, kMaxStrings);
        const double gap = nC > 1 ? rowGap(nC) : 40.0;
        for (int s = 0; s < nC; ++s) {
            const int y = rowY(s, nC);
            double e = live.energy ? live.energy[s] : 0.0;
            if (!std::isfinite(e) || e < 0.0) e = 0.0;
            const int glow = static_cast<int>(std::clamp(std::sqrt(e * 150.0) * 180.0, 0.0, 180.0));
            const float thick = 1.2f + 2.4f * static_cast<float>(nC - 1 - s) / static_cast<float>(std::max(1, nC - 1)) + (bass ? 1.3f : 0.0f);
            Gdiplus::Pen shadow(rgb(0, 0, 0, 70), thick);
            g.DrawLine(&shadow, left + 34, y + 3, saddleX_, y + 3);
            Gdiplus::Pen sp(rgb(std::min(255, 200 + glow), std::min(255, 200 + glow / 3), std::max(110, 196 - glow / 2)), thick);
            int phys = -1;
            if (vis) for (int k = 0; k < vis->numStrings; ++k) if (vis->courseOf[k] == s) { phys = k; break; }
            constexpr int kSeg = 110;
            Gdiplus::PointF pts[kSeg + 1];
            double disp[kSeg + 1]{}, peak = 0.0;
            for (int i = 0; i <= kSeg; ++i) {
                if (phys >= 0) disp[i] = vis->str[phys].displacement(1, vis->str[phys].L * i / kSeg);
                peak = std::max(peak, std::abs(disp[i]));
            }
            const double k = std::min(7000.0, peak > 1e-12 ? 0.45 * gap / peak : 7000.0); // at most 1 mm = 7 px
            for (int i = 0; i <= kSeg; ++i)
                pts[i] = Gdiplus::PointF(static_cast<float>(nutX_ + (saddleX_ - nutX_) * static_cast<double>(i) / kSeg), static_cast<float>(y - disp[i] * k));
            g.DrawLine(&sp, left + 34, y, nutX_, y);
            g.DrawLines(&sp, pts, kSeg + 1);
            const int f = live.frets[static_cast<size_t>(s)];
            text(g, {left + 4, y - 9, left + 36, y + 9}, f < 0 ? std::wstring(L"\u00D7") : wide(live.openNotes[static_cast<size_t>(s)]), *fSmallB_,
                 maple ? rgb(40, 28, 18) : rgb(226, 220, 208), 1);
            if (f > 0 && f <= numFrets_) {
                const int cx = (fretX(f - 1) + fretX(f)) / 2, rad = std::min(9, (fretX(f) - fretX(f - 1)) / 2);
                disc(g, cx, y, rad + 1, rgb(225, 240, 255));
                disc(g, cx, y, rad, rgb(60, 150, 245));
            }
        }
        g.ResetClip();
        const int hx = (endX_ + saddleX_) / 2;
        box(g, {hx - 108, bot - 20, hx + 108, bot - 3}, rgb(16, 18, 23, 170), rgb(16, 18, 23, 0), 8);
        text(g, {hx - 108, bot - 20, hx + 108, bot - 3}, edit_ && six_ ? L"click frets to build the chord" : L"drag across the strings here to strum", *fSmall_, rgb(214, 220, 230, 220), 1);
    }

    void paintScope(Gdiplus::Graphics& g, const GuitarLive& live) const {
        box(g, scope_, rgb(14, 16, 20), rgb(44, 49, 60), 8);
        const RECT cap{scope_.left + 12, scope_.top + 5, scope_.right - 12, scope_.top + 22};
        text(g, cap, live.sideProfile ? L"Side view of the loudest string (height exaggerated)" : L"Output waveform", *fSmall_, rgb(150, 158, 175), 0);
        text(g, cap, live.sideProfile ? L"click for the waveform" : L"click for a side view of the string", *fSmall_, rgb(100, 108, 125), 2);
        if (live.sideProfile) { paintSide(g, live); return; }
        if (!live.scope || live.scopeN < 2) return;
        std::vector<Gdiplus::PointF> p(static_cast<size_t>(live.scopeN));
        const float x0 = static_cast<float>(scope_.left + 10), w = static_cast<float>(scope_.right - scope_.left - 20);
        const float mid = 0.5f * static_cast<float>(scope_.top + scope_.bottom) + 6.0f, amp = 0.5f * static_cast<float>(scope_.bottom - scope_.top) - 16.0f;
        for (int i = 0; i < live.scopeN; ++i)
            p[static_cast<size_t>(i)] = Gdiplus::PointF(x0 + w * static_cast<float>(i) / static_cast<float>(live.scopeN - 1),
                                                        mid - amp * std::clamp(live.scope[(live.scopeStart + i) % live.scopeRing], -1.0f, 1.0f));
        Gdiplus::Pen pen(rgb(80, 215, 155), 1.6f);
        g.DrawLines(&pen, p.data(), live.scopeN);
    }

    // Vertical motion of the loudest string over the frets
    void paintSide(Gdiplus::Graphics& g, const GuitarLive& live) const {
        if (!live.vis || live.vis->frame == 0 || live.vis->numStrings < 1) return;
        const StringVisSnapshot& vis = *live.vis;
        int best = 0;
        for (int s = 1; s < vis.numStrings; ++s) if (vis.str[s].energy > vis.str[best].energy) best = s;
        const auto& st = vis.str[best];
        const StringParams geo = st.geometry();
        constexpr int kN = 360;
        double yS[kN + 1], yB[kN + 1], lo = -1.0e-3, hi = 0.5e-3;
        for (int i = 0; i <= kN; ++i) {
            const double x = st.L * i / kN;
            yS[i] = st.displacement(0, x);
            yB[i] = geo.barrierHeight(x);
            lo = std::min({lo, yS[i], yB[i]});
            hi = std::max(hi, yS[i]);
        }
        const float x0 = static_cast<float>(scope_.left + 12), w = static_cast<float>(scope_.right - scope_.left - 24);
        const float yT = static_cast<float>(scope_.top + 24), yH = static_cast<float>(scope_.bottom - 8) - yT;
        std::vector<Gdiplus::PointF> a(kN + 1), b(kN + 1);
        for (int i = 0; i <= kN; ++i) {
            const float x = x0 + w * static_cast<float>(i) / kN;
            a[static_cast<size_t>(i)] = Gdiplus::PointF(x, yT + yH * static_cast<float>((hi - yB[i]) / (hi - lo)));
            b[static_cast<size_t>(i)] = Gdiplus::PointF(x, yT + yH * static_cast<float>((hi - yS[i]) / (hi - lo)));
        }
        Gdiplus::Pen board(geo.fretless ? rgb(150, 120, 90) : rgb(170, 175, 186), 1.6f), str(rgb(255, 210, 110), 1.8f);
        g.DrawLines(&board, a.data(), kN + 1);
        g.DrawLines(&str, b.data(), kN + 1);
    }

    std::vector<Item> items_;
    std::vector<std::pair<RECT, std::wstring>> notes_;
    RECT board_{}, card_[3]{}, meter_{}, scope_{}, strip_{}, shapeText_{};
    int nutX_ = 0, saddleX_ = 1, endX_ = 1, numFrets_ = 22;
    int numCards_ = 3;
    bool electric_ = false, edit_ = false, six_ = true;
    POINT hover_{-1, -1};
    std::unique_ptr<Gdiplus::Font> fSmall_, fSmallB_, fUi_, fBig_;
};

} // namespace pg::ui
