#pragma once

// Guitar tab of the standalone app: the strings over the fretboard and, below them, the controls (Playing, Guitar, Output),
// which the chord editor (builder and loop) replaces while it is open. Every control is one entry of
// `Ctl`: its range, default and text live in ctlSpec(), its value in GuitarModel::v, its rectangle in
// GuitarView::layout(). Painting, mouse handling, the preset file and the audio thread all work from
// that one list. Drawn with the look it shares with the plugin window (src/ui).
// UI thread only, except the plain Ctl / ctlSpec definitions, which the audio thread also uses.

#include "core/acoustic_body.h"
#include "core/chord_player.h"
#include "core/output_stage.h"
#include "core/performance_layer.h"
#include "core/string_vis.h"
#include "ui/fretboard.h"
#include "ui/look.h"
#include "ui/tips.h"
#include "ui/tooltip.h"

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
inline constexpr CtlOpt kPu[] = {{"Bridge", 0}, {"Bridge + mid", 1}, {"Middle", 2}, {"Mid + neck", 3}, {"Neck", 4}};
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
inline constexpr CtlOpt kOut[] = {{"Line out", 0}, {"Amp", 1}};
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
    case Ctl::Squeak:     return sl("Squeak", 0.0, 1.0, 0.5);
    case Ctl::VibRate:    return sl("Vibrato", 3.0, 9.0, 5.5);
    case Ctl::WheelMode:  return ch(K::Select, "Pitch wheel", detail::kWheel, 0, 2, 0);
    case Ctl::Pickup:     return ch(K::Segments, "Pickup", detail::kPu, 0, 4, 4);
    case Ctl::Volume:     return sl("Volume", 0.0, 1.0, 1.0);
    case Ctl::Tone:       return sl("Tone", 0.0, 1.0, 0.88);
    case Ctl::Cable:      return ch(K::Select, "Cable", detail::kCable, 50.0, 1500.0, 450);
    case Ctl::Load:       return ch(K::Select, "Load", detail::kLoad, 10.0e3, 10.0e6, 1.0e6);
    case Ctl::Bleed:      return ch(K::Select, "Treble bleed", detail::kBleed, 0.0, 1500.0, 0);
    case Ctl::PoleOffset: return ch(K::Select, "Pole offset", detail::kPole, -2.0, 2.0, 0.0);
    case Ctl::DeadSpots:  return tg("Dead spots", 1.0);
    case Ctl::Tremolo:    return ch(K::Select, "Bridge", detail::kTrem, 0, 2, 0);
    case Ctl::Mics:       return ch(K::Select, "Placement", detail::kMics, 0, 4, 0);
    case Ctl::BodyOut:    return ch(K::Select, "Sound from", detail::kBody, 0, 1, 0);
    case Ctl::HBridge:    return tg("Rocking bridge", 0.0);
    case Ctl::OutMode:    return ch(K::Segments, "Output", detail::kOut, 0, 1, 1);
    case Ctl::Trim:       return sl("Line trim", OutputStage::kMinTrimDb, OutputStage::kMaxTrimDb, 0.0);
    case Ctl::AmpGain:    return sl("Gain", 0.0, 1.0, 0.30);
    case Ctl::AmpBass:    return sl("Bass", 0.0, 1.0, 0.5);
    case Ctl::AmpMid:     return sl("Mid", 0.0, 1.0, 0.5);
    case Ctl::AmpTreble:  return sl("Treble", 0.0, 1.0, 0.5);
    case Ctl::Room:       return sl("Room", 0.0, 1.0, 0.25);
    case Ctl::Master:     return sl("Output", -18.0, 18.0, 0.0);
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

enum class Strip : int { SideView, Waveform }; // the picture under the fretboard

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
    bool tabPlaying = false;
};

struct GuitarHit {
    enum class Kind { None, Control, Fret, Strum, Pick } kind = Kind::None;
    Ctl ctl = Ctl::Count;
    int option = -1;   // Segments: which one; Chord: which pad; LoopStep: which step; Scope: which strip
    int course = 0, fret = 0;
    double posNorm = 0.82;
};

// The strings (look::Fretboard) over a panel of three columns: Playing, Guitar, Output. While chords
// are edited the panel shows the chord builder and the loop instead.
class GuitarView {
public:
    using RectF = look::RectF;
    struct Item { Ctl ctl; RectF r; int option = -1; };

    void layout(const RECT& area, const GuitarModel& m, const GuitarLive& live, bool chordEdit, Strip strip) {
        edit_ = chordEdit;
        stripMode_ = strip;
        loopTempo_ = m[Ctl::LoopTempo];
        items_.clear();
        notes_.clear();
        heads_.clear();
        dividers_.clear();
        const auto inst = static_cast<InstrumentType>(m.i(Ctl::Instrument));
        electric_ = isElectricInstrument(inst);
        six_ = instrumentNumCoursesHint(inst) == 6;
        const float left = static_cast<float>(area.left), winW = static_cast<float>(area.right - area.left);
        const float W = std::min(winW - 2 * kMargin, 1440.0f), x0 = left + 0.5f * (winW - W), x1 = x0 + W;
        float y = static_cast<float>(area.top);

        // guitars, grouped: acoustic, electric, bass
        {
            constexpr float groupGap = 20.0f;
            const float w = (W + 16 - 2 * groupGap) / kNumInstruments;
            float x = x0 - 8;
            for (int k = 0; k < kNumInstruments; ++k) {
                put(Ctl::Instrument, RectF(x, y + 2, w, 30), look::kGuitarOrder[k]);
                x += w;
                if (k == 3 || k == 7) { groupLine_[k == 7] = x + 0.5f * groupGap; x += groupGap; }
            }
            y += 38;
        }
        const float bottom = static_cast<float>(area.bottom) - kStatusH;
        // the fretboard, and under it the waveform or the side view of a string
        const float room = std::max(266.0f, bottom - y - kPadsH - kPanelH);
        const float boardH = std::clamp(room - 126.0f, 170.0f, 250.0f), stripY = y + 10 + boardH, stripH = std::min(room - 10 - boardH, 190.0f);
        board_ = RectF(x0, y + 10, W, boardH);
        strip_ = RectF(x0, stripY, W, stripH);
        put(Ctl::Scope, RectF(x0 - 8, stripY + stripH - 24, 76, 24), static_cast<int>(Strip::Waveform));
        put(Ctl::Scope, RectF(x0 + 70, stripY + stripH - 24, 76, 24), static_cast<int>(Strip::SideView));
        y = stripY + stripH;
        fretboard_.setView(board_, static_cast<int>(inst));

        {   // chord pads
            constexpr int n = ChordBook::kPads;
            constexpr float loopW = 104, editW = 104, gap = 6;
            const float w = (W - loopW - editW - 24 - gap - (n - 1) * gap) / n;
            for (int k = 0; k < n; ++k) put(Ctl::Chord, RectF(x0 + static_cast<float>(k) * (w + gap), y + 12, w, 34), k);
            put(Ctl::LoopPlay, RectF(x1 - editW - gap - loopW, y + 12, loopW, 34));
            put(Ctl::ChordEdit, RectF(x1 - editW, y + 12, editW, 34));
            y += kPadsH;
        }
        if (edit_) layoutChordEditor(x0, y, W, live);
        else layoutPanel(x0, y, W, m, live);

        status_ = RectF(x0, bottom, W, kStatusH - 4);
        put(Ctl::TabStrip, RectF(x1 - 340, bottom, 340, kStatusH - 4));
    }

    GuitarHit hit(int mx, int my, const std::array<int, kMaxStrings>& frets) const {
        using Part = look::Fretboard::Part;
        GuitarHit h;
        const float x = static_cast<float>(mx), y = static_cast<float>(my);
        for (const Item& it : items_)
            if (look::in(it.r, x, y)) { h.kind = GuitarHit::Kind::Control; h.ctl = it.ctl; h.option = it.option; return h; }
        const auto a = fretboard_.hit(x, y, pickPos_);
        h.course = a.course;
        switch (a.part) {
        case Part::Fret: h.kind = GuitarHit::Kind::Fret; h.fret = a.fret; break;
        case Part::Strings: h.kind = GuitarHit::Kind::Strum; h.fret = frets[static_cast<size_t>(a.course)]; h.posNorm = a.pos; break;
        case Part::Pick: h.kind = GuitarHit::Kind::Pick; break;
        case Part::None: break;
        }
        return h;
    }
    // Where on the string the mouse is while the pick is dragged
    double pickPosAt(int mx) const { return fretboard_.posAt(static_cast<float>(mx)); }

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
                        (look::wide(pitchClassName(k % 12)) + (k < 12 ? L" major" : L" minor")).c_str());
        return runMenu(hwnd, menu, Ctl::KeyFill);
    }

    // Drop-down of a Select control; returns the chosen value or `cur`
    double popup(HWND hwnd, Ctl c, double cur) const {
        const CtlSpec s = ctlSpec(c);
        HMENU menu = CreatePopupMenu();
        for (int i = 0; i < s.nOpts; ++i) {
            const double val = s.opts ? s.opts[i].val : i;
            std::wstring w = look::wide(s.opts ? s.opts[i].text : playModeName(static_cast<PlayMode>(i)));
            if (c == Ctl::Technique && i < 12) w += L"\tF" + std::to_wstring(i + 1);
            AppendMenuW(menu, MF_STRING | (std::abs(val - cur) < 1e-9 ? MF_CHECKED : 0u), static_cast<UINT_PTR>(i + 1), w.c_str());
        }
        const int r = runMenu(hwnd, menu, c);
        return r > 0 ? (s.opts ? s.opts[r - 1].val : r - 1.0) : cur;
    }

    void setHover(int mx, int my) { hx_ = static_cast<float>(mx); hy_ = static_cast<float>(my); }
    void setActive(Ctl c) { active_ = c; } // the control being dragged, Ctl::Count = none

    void paint(HDC hdc, const look::Fonts& fonts, const GuitarModel& m, const GuitarLive& live) {
        pickPos_ = m[Ctl::PickPos];
        Gdiplus::Graphics g(hdc);
        look::Painter p(g, fonts);
        for (float x : groupLine_) p.vline(x, board_.Y - 38, board_.Y - 24);
        paintBoard(p, m, live);
        paintStrip(p, live);
        for (float x : dividers_) p.vline(x, heads_.front().first.Y + 2, status_.Y - 10);
        for (const auto& h : heads_) p.text(h.first, h.second, look::Type::Head, look::ink());
        for (const auto& n : notes_) p.wrapped(n.first, n.second, look::Type::Label, look::dim());
        for (const Item& it : items_) paintItem(p, it, m, live);
        if (edit_) {
            const std::wstring sh = live.chords ? look::wide(chordFretText(live.chords->pads[live.activeChord])) : std::wstring();
            p.text(shapeText_, live.shapeIdx >= 0 ? look::fmt(L"Shape %d of %d:   ", live.shapeIdx + 1, live.numShapes) + sh : L"Your own shape:   " + sh,
                   look::Type::Body, look::ink(), look::Align::Centre);
        } else {
            paintMeter(p, m, live);
        }
        p.text(RectF(status_.X, status_.Y, status_.Width - p.width(live.tabStatus, look::Type::Label) - 30, status_.Height), helpLine(live), look::Type::Label, look::dim());
    }

    bool isElectric() const { return electric_; }

    // What the control under the mouse does; empty while one is being dragged
    look::Tip tip(const GuitarModel& m, const GuitarLive& live) const {
        look::Tip t;
        if (active_ != Ctl::Count) return t;
        for (const Item& it : items_)
            if (look::in(it.r, hx_, hy_)) {
                t.at = it.r;
                describe(t, it, m, live);
                break;
            }
        return t;
    }

private:
    static constexpr float kMargin = 28.0f, kPadsH = 60.0f, kPanelH = 312.0f, kStatusH = 30.0f, kRow = 28.0f;

    void put(Ctl c, const RectF& r, int opt = -1) { items_.push_back({c, r, opt}); }
    void head(float x, float y, float w, std::wstring s) { heads_.push_back({RectF(x, y, w, 22), std::move(s)}); }
    void row(Ctl c, float x, float y, float w, int n, float h, float gap = 2.0f) {
        const float each = w / static_cast<float>(n);
        for (int k = 0; k < n; ++k) put(c, RectF(x + each * static_cast<float>(k), y, each - gap, h), k);
    }
    void knobs(float x, float y, float step, std::initializer_list<Ctl> list) {
        for (Ctl c : list) { put(c, RectF(x, y, step, look::Painter::kKnobH)); x += step; }
    }
    // Select and toggle rows, two to a line
    void pair(Ctl a, Ctl b, float x, float y, float w) {
        const float half = 0.5f * (w - 16);
        put(a, RectF(x - 4, y, half + 4, kRow - 2));
        put(b, RectF(x + half + 12, y, half + 4, kRow - 2));
    }

    void layoutPanel(float x0, float y, float W, const GuitarModel& m, const GuitarLive& live) {
        constexpr float gap = 48.0f;
        const float cw = (W - 2 * gap) / 3.0f, a = x0, b = x0 + cw + gap, c = x0 + 2 * (cw + gap), step = cw / 4.0f;
        const float last = y + kPanelH - 38; // the buttons at the foot of the columns
        dividers_ = {b - 0.5f * gap, c - 0.5f * gap};

        head(a, y, cw, L"Playing");
        put(Ctl::Technique, RectF(a - 4, y + 26, cw + 8, kRow - 2));
        row(Ctl::PluckStyle, a, y + 58, cw + 2, ctlSpec(Ctl::PluckStyle).nOpts, 28);
        knobs(a, y + 96, step, {Ctl::Touch, Ctl::Humanize, Ctl::PickPos, Ctl::PalmMute});
        knobs(a, y + 185, step, {Ctl::StrumMs, Ctl::SlideMs, Ctl::Squeak, Ctl::VibRate});
        pair(Ctl::WheelMode, Ctl::StrumAlt, a, last + 2, cw);

        head(b, y, cw, L"Guitar");
        if (electric_) {
            {
                static constexpr float share[5] = {0.17f, 0.27f, 0.18f, 0.23f, 0.15f}; // as wide as their names need
                float x = b;
                for (int k = 0; k < 5; ++k) { put(Ctl::Pickup, RectF(x, y + 26, share[k] * (cw + 2) - 2, 28), k); x += share[k] * (cw + 2); }
            }
            knobs(b, y + 64, step, {Ctl::Volume, Ctl::Tone, Ctl::Action});
            const float yr = y + 158;
            pair(Ctl::Cable, Ctl::Load, b, yr, cw);
            pair(Ctl::Bleed, Ctl::PoleOffset, b, yr + kRow, cw);
            pair(Ctl::Tremolo, Ctl::DeadSpots, b, yr + 2 * kRow, cw);
            put(Ctl::Fretless, RectF(b + 0.5f * (cw - 16) + 12, yr + 3 * kRow, 0.5f * (cw - 16) + 4, kRow - 2));
        } else {
            put(Ctl::BodyOut, RectF(b - 4, y + 26, cw + 8, kRow - 2));
            const bool mics = m.i(Ctl::BodyOut) == 0;
            if (mics) put(Ctl::Mics, RectF(b - 4, y + 54, cw + 8, kRow - 2));
            else put(Ctl::LoadIr, RectF(b, y + 58, cw, 30));
            knobs(b, y + 100, step, {Ctl::Action});
            notes_.push_back({RectF(b + step + 12, y + 108, cw - step - 12, 70), micInfo(m, live)});
            pair(Ctl::HBridge, Ctl::Fretless, b, y + 158 + 2 * kRow - 10, cw);
        }
        const float half = 0.5f * (cw - 8);
        put(Ctl::PresetOpen, RectF(b, last, half, 30));
        put(Ctl::PresetSave, RectF(b + half + 8, last, half, 30));

        head(c, y, cw, L"Output");
        float yk = y + 34;
        const bool line = electric_ && m.i(Ctl::OutMode) == 0;
        if (electric_) { row(Ctl::OutMode, c, y + 26, cw + 4, 2, 52, 4.0f); yk = y + 92; }
        if (line) {
            knobs(c, yk, step, {Ctl::Trim, Ctl::Master});
            notes_.push_back({RectF(c + 2 * step + 10, yk + 2, cw - 2 * step - 10, 86), L"Dry signal from the jack: no amp, cab or room. 0 dBFS is 12.2 dBu, the usual level for amp sims."});
        } else if (electric_) knobs(c, yk, cw / 6.0f, {Ctl::AmpGain, Ctl::AmpBass, Ctl::AmpMid, Ctl::AmpTreble, Ctl::Room, Ctl::Master});
        else knobs(c, yk, step, {Ctl::Room, Ctl::Master});
        meter_ = RectF(c, yk + 106, cw, 44);
        put(Ctl::Record, RectF(c, last, cw, 30));
    }

    // Two columns: the builder for the active pad, and the loop
    void layoutChordEditor(float x0, float y, float W, const GuitarLive& live) {
        const ChordBook& chords = *live.chords;
        constexpr float gap = 48.0f;
        const float cw = 0.5f * (W - gap), b = x0 + cw + gap;
        dividers_ = {b - 0.5f * gap};
        head(x0, y, cw, L"Chord on pad " + std::to_wstring(live.activeChord + 1) + L": " + look::wide(chordName(chords.pads[live.activeChord])));
        row(Ctl::ChordRoot, x0, y + 28, cw + 2, 12, 28);
        for (int k = 0; k < kNumChordTypes; ++k) {
            const float each = (cw + 2) / 6.0f;
            put(Ctl::ChordKind, RectF(x0 + each * static_cast<float>(k % 6), y + 64 + 30.0f * static_cast<float>(k / 6), each - 2, 28), k);
        }
        const float ys = y + 64 + 30.0f * static_cast<float>((kNumChordTypes + 5) / 6) + 8;
        put(Ctl::ShapePrev, RectF(x0, ys, 40, 30));
        put(Ctl::ShapeNext, RectF(x0 + cw - 40, ys, 40, 30));
        shapeText_ = RectF(x0 + 44, ys, cw - 88, 30);
        const float half = 0.5f * (cw - 8);
        put(Ctl::ChordHear, RectF(x0, ys + 38, half, 30));
        put(Ctl::KeyFill, RectF(x0 + half + 8, ys + 38, half, 30));
        notes_.push_back({RectF(x0, ys + 78, cw, 36), six_ ? L"Pick a root and a type, or make your own shape: click a fret to put a finger there, click left of the nut to open or mute a string."
                                                           : L"Pick a root and a type. Shapes are written for six strings; this guitar plays the same chord with its own fingering, shown above."});

        const int beats = chords.totalBeats();
        head(b, y, cw, beats ? look::fmt(L"Loop: %d beats, %.1f s", beats, beats * 60.0 / loopTempo_) : std::wstring(L"Loop"));
        for (int k = 0; k < ChordBook::kMaxSteps && k <= chords.numSteps; ++k) {
            const float each = (cw + 4) / 8.0f;
            const RectF r(b + each * static_cast<float>(k % 8), y + 28 + 38.0f * static_cast<float>(k / 8), each - 4, 34);
            if (k < chords.numSteps) put(Ctl::LoopStep, r, k); else put(Ctl::LoopAdd, r);
        }
        row(Ctl::LoopBeats, b, y + 110, cw + 2, 4, 28);
        static constexpr Ctl kStep[4] = {Ctl::LoopLeft, Ctl::LoopRight, Ctl::LoopRemove, Ctl::LoopClear};
        const float each = (cw + 6) / 4.0f;
        for (int k = 0; k < 4; ++k) put(kStep[k], RectF(b + each * static_cast<float>(k), y + 144, each - 6, 28));
        pair(Ctl::LoopPattern, Ctl::LoopRepeat, b, y + 180, cw);
        knobs(b, y + 214, cw / 4.0f, {Ctl::LoopTempo, Ctl::LoopSwing, Ctl::LoopLevel, Ctl::StrumMs});
    }

    RectF rectOf(Ctl c) const { for (const Item& it : items_) if (it.ctl == c) return it.r; return RectF(0, 0, 1, 1); }
    int runMenu(HWND hwnd, HMENU menu, Ctl under) const {
        const RectF r = rectOf(under);
        POINT p{static_cast<LONG>(r.X), static_cast<LONG>(r.Y + r.Height)};
        ClientToScreen(hwnd, &p);
        const int k = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        return k;
    }

    static std::wstring valueText(Ctl c, double v) {
        using look::fmt;
        const CtlSpec s = ctlSpec(c);
        if (s.kind == CtlKind::Select && s.opts) {
            for (int i = 0; i < s.nOpts; ++i) if (std::abs(s.opts[i].val - v) < 1e-6 * std::max(1.0, std::abs(v))) return look::wide(s.opts[i].text);
            if (c == Ctl::Load) return fmt(L"%.0f k\u03A9", v / 1000.0);
            return c == Ctl::PoleOffset ? fmt(L"%.1f mm", v) : fmt(L"%.0f pF", v);
        }
        switch (c) {
        case Ctl::Technique: return look::wide(playModeName(static_cast<PlayMode>(static_cast<int>(std::lround(v)))));
        case Ctl::Touch: return std::abs(v - 0.5) < 0.02 ? std::wstring(L"Normal") : fmt(v < 0.5 ? L"Softer %.0f" : L"Firmer %.0f", std::abs(v - 0.5) * 200.0);
        case Ctl::PickPos: return fmt(v > 0.89 ? L"Bridge %.0f" : v < 0.74 ? L"Neck %.0f" : L"%.0f%%", 100.0 * v);
        case Ctl::Action: return fmt(L"\u00D7%.2f", v);
        case Ctl::StrumMs: case Ctl::SlideMs: return fmt(L"%.0f ms", v);
        case Ctl::VibRate: return fmt(L"%.1f Hz", v);
        case Ctl::LoopTempo: return fmt(L"%.0f BPM", v);
        case Ctl::Trim: case Ctl::Master: return std::abs(v) < 0.05 ? std::wstring(L"0 dB") : fmt(v < 0 ? L"\u2212%.1f dB" : L"+%.1f dB", std::abs(v));
        case Ctl::AmpGain: case Ctl::AmpBass: case Ctl::AmpMid: case Ctl::AmpTreble: return fmt(L"%.1f", 10.0 * v);
        default: return fmt(L"%.0f%%", 100.0 * v);
        }
    }

    static void describe(look::Tip& t, const Item& it, const GuitarModel& m, const GuitarLive& live) {
        using look::wide;
        const int o = it.option, v = it.ctl < Ctl::NumValues ? m.i(it.ctl) : 0;
        const CtlSpec s = ctlSpec(it.ctl);
        t.title = wide(s.label);
        if (it.ctl < Ctl::NumValues) t.how = s.kind == CtlKind::Slider ? tips::kKnobHow : s.kind == CtlKind::Segments ? L"" : tips::kChoiceHow;
        auto say = [&](const wchar_t* text) { t.text = text; };
        auto full = [&](std::wstring title, const wchar_t* text, const wchar_t* how = L"") { t.title = std::move(title); t.text = text; t.how = how; };
        auto chord = [&](int pad) { return wide(chordName(live.chords->pads[static_cast<size_t>(pad)])); };
        switch (it.ctl) {
        case Ctl::Instrument: full(look::guitarTitle(o), tips::guitar(o)); t.how = L"Ctrl+" + std::to_wstring((o + 1) % 10); break;
        case Ctl::Technique: t.title += L": " + valueText(it.ctl, m[it.ctl]); say(tips::playMode(v)); t.how = L"Click to choose. F1\u2013F12 choose too. Right-click = default"; break;
        case Ctl::PluckStyle: full(wide(s.opts[o].text), tips::pluck(o)); break;
        case Ctl::Pickup: full(wide(s.opts[o].text), tips::pickup(o)); break;
        case Ctl::WheelMode: say(tips::wheel(v)); break;
        case Ctl::Mics: say(tips::mics(v)); break;
        case Ctl::BodyOut: say(tips::soundFrom(v)); break;
        case Ctl::Tremolo: say(tips::bridge(v)); break;
        case Ctl::OutMode: full(o ? L"Amp" : L"Line out", tips::output(o), L"Ctrl+L switches"); break;
        case Ctl::PickPos: say(tips::kPickPos); break;
        case Ctl::PalmMute: say(tips::kPalmMute); break;
        case Ctl::Touch: say(tips::kTouch); break;
        case Ctl::Humanize: say(tips::kHumanize); break;
        case Ctl::Action: say(tips::kAction); break;
        case Ctl::Fretless: say(tips::kFretless); break;
        case Ctl::StrumMs: say(tips::kStrumMs); break;
        case Ctl::StrumAlt: say(tips::kStrumAlt); break;
        case Ctl::SlideMs: say(tips::kSlideMs); break;
        case Ctl::Squeak: say(tips::kSqueak); break;
        case Ctl::VibRate: say(tips::kVibrato); break;
        case Ctl::Volume: say(tips::kVolume); break;
        case Ctl::Tone: say(tips::kTone); break;
        case Ctl::Cable: say(tips::kCable); break;
        case Ctl::Load: say(tips::kLoad); break;
        case Ctl::Bleed: say(tips::kBleed); break;
        case Ctl::PoleOffset: say(tips::kPoles); break;
        case Ctl::DeadSpots: say(tips::kDeadSpots); break;
        case Ctl::HBridge: say(tips::kRocking); break;
        case Ctl::Trim: say(tips::kTrim); break;
        case Ctl::AmpGain: say(tips::kGain); break;
        case Ctl::AmpBass: say(tips::kBass); break;
        case Ctl::AmpMid: say(tips::kMid); break;
        case Ctl::AmpTreble: say(tips::kTreble); break;
        case Ctl::Room: say(tips::kRoom); break;
        case Ctl::Master: say(tips::kMaster); break;
        case Ctl::LoopTempo: say(L"Speed of the loop, in beats per minute."); break;
        case Ctl::LoopPattern: say(L"The strumming or picking rhythm played on every chord of the loop."); break;
        case Ctl::LoopSwing: say(L"Plays every second eighth note later: from even to a shuffle."); break;
        case Ctl::LoopLevel: say(L"How hard the loop is strummed."); break;
        case Ctl::LoopRepeat: say(L"Starts the loop again when it ends. Off = plays it once."); break;
        case Ctl::LoadIr: full(L"Body impulse response", tips::kLoadIr, live.irName.empty() ? L"" : L"Right-click removes it"); break;
        case Ctl::PresetOpen: full(L"Open preset", L"Opens a saved guitar with all its settings and chords.", L"Ctrl+Shift+O, or drop the file on the window"); break;
        case Ctl::PresetSave: full(L"Save preset", L"Saves this guitar with all its settings and chords. The plugin can open the file too.", L"Ctrl+S"); break;
        case Ctl::Record:
            if (live.recordSec >= 0.0) full(L"Stop and save", L"Ends the recording and saves it.", L"Ctrl+R");
            else full(L"Record", m.i(Ctl::OutMode) == 1 && isElectricInstrument(static_cast<InstrumentType>(m.i(Ctl::Instrument)))
                          ? L"Records what you hear to a WAV file, and the dry line out to a second one." : L"Records what you hear to a WAV file.", L"Ctrl+R");
            break;
        case Ctl::Scope:
            if (o == static_cast<int>(Strip::SideView)) full(L"Side view", L"Shows the loudest string from the side, over its frets.", L"Ctrl+P switches");
            else full(L"Waveform", L"Shows the sound that is playing.", L"Ctrl+P switches");
            break;
        case Ctl::TabStrip: full(L"Tab player", L"Opens the Tab Player page."); break;
        case Ctl::Chord: full(chord(o), L"Strums this chord and makes it the current one.", L"Right-click = upstroke. Space strums it again"); break;
        case Ctl::LoopPlay:
            if (live.playStep >= 0) full(L"Stop loop", L"Stops the chord loop.", L"Ctrl+Space");
            else full(L"Play loop", live.chords->numSteps ? L"Plays the chord loop. Edit chords changes it." : L"The loop is empty. Put chords into it with Edit chords.", L"Ctrl+Space");
            break;
        case Ctl::ChordEdit: t.title = L"Edit chords"; say(L"Change the chords on the pads and build a loop from them. Click again to go back."); break;
        case Ctl::ChordRoot: full(wide(pitchClassName(o)), L"Root note of the chord on this pad."); break;
        case Ctl::ChordKind: full(wide(kChordTypes[o].label), L"Kind of chord on this pad: together with the root note it makes the chord."); break;
        case Ctl::ShapePrev: full(L"Previous shape", L"The same chord, fingered another way."); break;
        case Ctl::ShapeNext: full(L"Next shape", L"The same chord, fingered another way."); break;
        case Ctl::ChordHear: full(L"Hear it", L"Strums the chord on this pad.", L"Right-click = upstroke"); break;
        case Ctl::KeyFill: full(L"Fill the pads", L"Replaces all ten chords with those of a key, or with the open chords."); break;
        case Ctl::LoopStep: full(chord(live.chords->steps[o].pad), L"A step of the loop. Click it to change its length or place.", L"Right-click removes it"); break;
        case Ctl::LoopAdd: full(L"Add " + chord(live.activeChord), L"Puts the current chord at the end of the loop."); break;
        case Ctl::LoopBeats: full(L"Step length", L"How many beats the selected step of the loop lasts."); break;
        case Ctl::LoopLeft: full(L"Move left", L"Moves the selected step earlier in the loop."); break;
        case Ctl::LoopRight: full(L"Move right", L"Moves the selected step later in the loop."); break;
        case Ctl::LoopRemove: full(L"Remove", L"Takes the selected step out of the loop."); break;
        case Ctl::LoopClear: full(L"Clear all", L"Empties the loop. The chords on the pads stay."); break;
        case Ctl::Count: break;
        }
    }

    std::wstring helpLine(const GuitarLive& live) const {
        using Part = look::Fretboard::Part;
        const auto a = boardHover();
        if (a.part == Part::Pick) return L"Drag the marker to where the strings are struck: bright near the bridge, round near the neck";
        if (a.part == Part::Strings) return L"Drag across the strings to strum. A string sounds as if picked where you touch it";
        if (a.part == Part::Fret && !edit_)
            return look::wide(live.openNotes[static_cast<size_t>(a.course)]) + (a.fret ? L" string, fret " + std::to_wstring(a.fret) : std::wstring(L" string, open"));
        return L"Z\u2013M, Q\u2013P and digits play (Shift = harder)    Space strums    \u2190 \u2192 chord    \u2191 \u2193 bend    F1\u2013F12 technique    Ctrl+Space loop    Ctrl+1\u20260 guitar";
    }

    look::Fretboard::Hit boardHover() const {
        if (active_ != Ctl::Count) return {};
        for (const Item& it : items_) if (look::in(it.r, hx_, hy_)) return {};
        return fretboard_.hit(hx_, hy_, pickPos_);
    }

    void paintBoard(look::Painter& p, const GuitarModel& m, const GuitarLive& live) const {
        look::Fretboard::Live l;
        l.vis = live.vis;
        l.energy = live.energy;
        l.frets = live.frets;
        for (int c = 0; c < live.numCourses; ++c) l.openNotes[static_cast<size_t>(c)] = look::wide(live.openNotes[static_cast<size_t>(c)]);
        l.pickPos = pickPos_;
        l.palmMute = m[Ctl::PalmMute];
        l.selector = m.i(Ctl::Pickup);
        l.fretless = m[Ctl::Fretless] > 0.5;
        l.hint = edit_ && six_ ? L"click frets to build the chord" : L"drag across the strings here to strum";
        fretboard_.paint(p, l);
    }

    void paintItem(look::Painter& p, const Item& it, const GuitarModel& m, const GuitarLive& live) const {
        using namespace look;
        const RectF& r = it.r;
        St st;
        st.active = it.ctl == active_ && it.ctl != Ctl::PickPos;
        st.hover = st.active || (active_ == Ctl::Count && in(r, hx_, hy_));
        switch (it.ctl) {
        case Ctl::Scope: {
            const bool on = static_cast<int>(stripMode_) == it.option;
            p.text(r, it.option == static_cast<int>(Strip::SideView) ? L"Side view" : L"Waveform", Type::Label, on || st.hover ? ink() : dim(), Align::Centre);
            if (on) p.fill(RectF(r.X + 8, r.Y + r.Height - 3, r.Width - 16, 2), amber());
            return;
        }
        case Ctl::TabStrip:
            p.text(r, live.tabStatus, Type::Label, st.hover ? ink() : soft(), Align::Right);
            if (live.tabPlaying) p.arrow(r.X + r.Width - p.width(live.tabStatus, Type::Label) - 12, r.Y + 0.5f * r.Height, 2, amber(), 4.0f);
            return;
        case Ctl::Instrument: p.tab(r, guitarShort(it.option), m.i(Ctl::Instrument) == it.option, st, Type::Body); return;
        case Ctl::Chord: { // lit while it sounds in the loop, underlined when it is the one in hand
            const bool act = live.activeChord == it.option;
            const bool sounding = live.playStep >= 0 && live.chords->steps[live.playStep].pad == it.option;
            p.round(r, 4, sounding ? amber() : act || st.hover ? raised2() : raised());
            if (act && !sounding) p.fill(RectF(r.X + 4, r.Y + r.Height - 2, r.Width - 8, 2), amber());
            p.text(r, wide(chordName(live.chords->pads[it.option])), Type::Body, sounding ? onAmber() : ink(), Align::Centre);
            return;
        }
        case Ctl::LoopPlay: {
            const bool on = live.playStep >= 0;
            st.enabled = live.chords->numSteps > 0;
            st.active = on;
            p.button(r, L"", st);
            const Col c = !st.enabled ? off() : on ? onAmber() : ink();
            if (on) p.fill(RectF(r.X + 14, r.Y + 0.5f * r.Height - 4, 8, 8), c); else p.arrow(r.X + 18, r.Y + 0.5f * r.Height, 2, c, 5.0f);
            p.text(RectF(r.X + 28, r.Y, r.Width - 30, r.Height), on ? L"Stop loop" : L"Play loop", Type::Label, c);
            return;
        }
        case Ctl::ChordEdit:
            if (edit_) p.option(r, L"Done", true, st); else p.button(r, L"Edit chords", st);
            return;
        case Ctl::ChordRoot: p.option(r, wide(pitchClassName(it.option)), live.ident.root == it.option, st); return;
        case Ctl::ChordKind: p.option(r, wide(kChordTypes[it.option].label), live.ident.type == it.option, st); return;
        case Ctl::LoopBeats:
            st.enabled = live.selStep >= 0 && live.selStep < live.chords->numSteps;
            p.option(r, fmt(it.option ? L"%d beats" : L"%d beat", kLoopBeats[it.option]), st.enabled && live.chords->steps[live.selStep].beats == kLoopBeats[it.option], st);
            return;
        case Ctl::LoopStep: {
            const ChordBook::Step& s = live.chords->steps[it.option];
            const bool sel = live.selStep == it.option, now = live.playStep == it.option;
            p.round(r, 4, sel || st.hover ? raised2() : raised());
            if (now) p.round(RectF(r.X, r.Y, std::max(8.0f, r.Width * static_cast<float>(live.playPhase)), r.Height), 4, rgb(150, 100, 34));
            p.text(RectF(r.X, r.Y, r.Width, r.Height - 9), wide(chordName(live.chords->pads[s.pad])), Type::Label, ink(), Align::Centre);
            const float gap = std::min(6.0f, (r.Width - 10) / static_cast<float>(std::max(1, s.beats))); // one dot per beat
            for (int b = 0; b < s.beats; ++b) p.disc(r.X + 0.5f * r.Width + gap * (static_cast<float>(b) - 0.5f * static_cast<float>(s.beats - 1)), r.Y + r.Height - 8, 1.4f, soft());
            if (sel) p.fill(RectF(r.X + 4, r.Y + r.Height - 2, r.Width - 8, 2), amber());
            return;
        }
        case Ctl::LoopAdd: p.option(r, L"+ " + wide(chordName(live.chords->pads[live.activeChord])), false, st); return;
        case Ctl::ShapePrev: case Ctl::ShapeNext:
            st.enabled = live.numShapes > 0;
            p.button(r, L"", st);
            p.arrow(r.X + 0.5f * r.Width, r.Y + 0.5f * r.Height, it.ctl == Ctl::ShapePrev ? 1 : 2, st.enabled ? ink() : off(), 5.0f);
            return;
        case Ctl::ChordHear: p.button(r, L"Hear it", st); return;
        case Ctl::KeyFill: p.button(r, L"Fill the pads\u2026", st); return;
        case Ctl::LoopLeft: case Ctl::LoopRight: case Ctl::LoopRemove: case Ctl::LoopClear:
            st.enabled = it.ctl == Ctl::LoopClear ? live.chords->numSteps > 0 : live.selStep >= 0;
            p.button(r, it.ctl == Ctl::LoopLeft ? L"Move left" : it.ctl == Ctl::LoopRight ? L"Move right" : it.ctl == Ctl::LoopRemove ? L"Remove" : L"Clear all", st);
            return;
        case Ctl::OutMode: {
            const bool on = m.i(Ctl::OutMode) == it.option;
            p.option(r, L"", on, st);
            p.text(RectF(r.X, r.Y + 7, r.Width, 20), it.option ? L"Amp" : L"Line out", Type::Head, on || st.hover ? ink() : soft(), Align::Centre);
            p.text(RectF(r.X, r.Y + 28, r.Width, 16), it.option ? L"built-in amp and speaker" : L"dry, for an amp sim", Type::Small, on ? soft() : dim(), Align::Centre);
            return;
        }
        case Ctl::Record: {
            const bool rec = live.recordSec >= 0.0;
            const int t = static_cast<int>(std::max(0.0, live.recordSec));
            const std::wstring s = rec ? fmt(L"Stop and save   %d:%02d", t / 60, t % 60)
                                       : std::wstring(electric_ && m.i(Ctl::OutMode) == 1 ? L"Record to WAV, with the dry line out" : L"Record to WAV");
            p.button(r, s, st);
            const float x = r.X + 0.5f * (r.Width - p.width(s, Type::Label)) - 14, yc = r.Y + 0.5f * r.Height;
            if (rec) p.fill(RectF(x - 4, yc - 4, 8, 8), red()); else p.disc(x, yc, 4.5f, red());
            return;
        }
        case Ctl::PresetOpen: p.button(r, L"Open preset\u2026", st); return;
        case Ctl::PresetSave: p.button(r, L"Save preset\u2026", st); return;
        case Ctl::LoadIr: p.button(r, live.irName.empty() ? std::wstring(L"Load a body IR (WAV)\u2026") : L"IR: " + wide(live.irName) + L"  (right-click removes)", st); return;
        default: break;
        }
        const CtlSpec s = ctlSpec(it.ctl);
        const double v = m[it.ctl];
        switch (s.kind) {
        case CtlKind::Segments: p.option(r, wide(s.opts[it.option].text), std::abs(v - s.opts[it.option].val) < 1e-9, st); break;
        case CtlKind::Select: p.select(r, wide(s.label), valueText(it.ctl, v), st); break;
        case CtlKind::Toggle: p.toggle(r, wide(s.label), v > 0.5, st); break;
        default:
            p.knob(r, wide(s.label), valueText(it.ctl, v), toNorm(s, v), toNorm(s, s.def),
                   it.ctl == Ctl::Touch || it.ctl == Ctl::Trim || it.ctl == Ctl::Master || it.ctl == Ctl::AmpBass || it.ctl == Ctl::AmpMid || it.ctl == Ctl::AmpTreble, st);
        }
    }

    static std::wstring micInfo(const GuitarModel& m, const GuitarLive& live) {
        if (m.i(Ctl::BodyOut) != 0) return live.irName.empty() ? L"No IR loaded: this is the bare under-saddle pickup." : L"Under-saddle pickup through your microphone IR.";
        Vec3 a{}, b{};
        virtualMicPresetPositions(static_cast<VirtualMicPreset>(m.i(Ctl::Mics)), a, b);
        std::wstring s = look::fmt(L"Left mic %.2f, %.2f, %.2f m\nRight mic %.2f, %.2f, %.2f m\nfrom the bridge (along, across, in front)", a.x, a.y, a.z, b.x, b.y, b.z);
        std::replace(s.begin(), s.end(), L'-', L'\u2212'); // a hyphen would break the line there
        return s;
    }

    void paintMeter(look::Painter& p, const GuitarModel& m, const GuitarLive& live) const {
        using namespace look;
        const bool line = electric_ && m.i(Ctl::OutMode) == 0;
        p.meterBar(RectF(meter_.X, meter_.Y, meter_.Width, 6), live.peakL);
        p.meterBar(RectF(meter_.X, meter_.Y + 8, meter_.Width, 6), live.peakR);
        const double dB = 20.0 * std::log10(std::max(1e-6, line ? live.linePeak : std::max(live.peakL, live.peakR)));
        std::wstring s = dB < -59.0 ? std::wstring(L"Silent") : fmt(L"Peak %.1f dBFS", dB);
        if (line && dB >= -59.0) s += fmt(L", %.2f V at the jack", live.lineVolts);
        if (dB >= 0.0) s += line ? L". Clipping: lower the trim" : L". Clipping: lower the output";
        p.text(RectF(meter_.X, meter_.Y + 20, meter_.Width, 20), s, Type::Label, dB >= 0.0 ? red() : dim());
    }

    void paintStrip(look::Painter& p, const GuitarLive& live) const {
        const float x0 = status_.X, w = status_.Width;
        if (stripMode_ == Strip::SideView) {
            p.text(RectF(x0, strip_.Y + strip_.Height - 26, w, 18), L"The loudest string from the side, over its frets (height exaggerated)", look::Type::Small, look::dim(), look::Align::Right);
            paintSide(p.g, live, x0, w);
            return;
        }
        if (!live.scope || live.scopeN < 2) return;
        std::vector<Gdiplus::PointF> q(static_cast<size_t>(live.scopeN));
        const float amp = 0.5f * (strip_.Height - 34.0f), mid = strip_.Y + 6.0f + amp;
        for (int i = 0; i < live.scopeN; ++i)
            q[static_cast<size_t>(i)] = Gdiplus::PointF(x0 + w * static_cast<float>(i) / static_cast<float>(live.scopeN - 1),
                                                        mid - amp * std::clamp(live.scope[(live.scopeStart + i) % live.scopeRing], -1.0f, 1.0f));
        Gdiplus::Pen pen(look::soft(), 1.4f);
        p.g.DrawLines(&pen, q.data(), live.scopeN);
    }

    // Vertical motion of the loudest string over the frets
    void paintSide(Gdiplus::Graphics& g, const GuitarLive& live, float x0, float w) const {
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
        const float yT = strip_.Y + 10, yH = strip_.Height - 42;
        std::vector<Gdiplus::PointF> a(kN + 1), b(kN + 1);
        for (int i = 0; i <= kN; ++i) {
            const float x = x0 + w * static_cast<float>(i) / kN;
            a[static_cast<size_t>(i)] = Gdiplus::PointF(x, yT + yH * static_cast<float>((hi - yB[i]) / (hi - lo)));
            b[static_cast<size_t>(i)] = Gdiplus::PointF(x, yT + yH * static_cast<float>((hi - yS[i]) / (hi - lo)));
        }
        Gdiplus::Pen board(look::rgb(122, 114, 102), 1.5f), str(look::amber(), 1.7f);
        g.DrawLines(&board, a.data(), kN + 1);
        g.DrawLines(&str, b.data(), kN + 1);
    }

    look::Fretboard fretboard_;
    std::vector<Item> items_;
    std::vector<std::pair<RectF, std::wstring>> notes_, heads_;
    std::vector<float> dividers_;
    float groupLine_[2]{};
    RectF board_{}, strip_{}, meter_{}, status_{}, shapeText_{};
    Strip stripMode_ = Strip::Waveform;
    bool electric_ = false, edit_ = false, six_ = true;
    float hx_ = -1.0f, hy_ = -1.0f;
    double pickPos_ = 0.82;
    double loopTempo_ = 96.0;
    Ctl active_ = Ctl::Count;
};

} // namespace pg::ui
