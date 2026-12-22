#pragma once

// Guitar setup: every parameter of guitar_build.h, editable while playing. The app shows all of it
// on its "Guitar Setup" tab, the plugin window on two pages, Strings and Build.
// Number fields: drag sideways, mouse wheel (Shift = fine) or click and type; right-click puts
// the instrument's own value back. The view edits its own copy of the setup; the owner collects
// finished edits with takeCommit() (debounced, because applying one re-initialises the strings).

#include "core/electric_path.h"
#include "core/guitar_build.h"
#include "core/guitar_types.h"

#include "ui/look.h"
#include "ui/tips.h"
#include "ui/tooltip.h"

#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace pg::ui {

struct GuitarSetup {
    int instrument = 0;
    std::array<int, kMaxStrings> notes{};  // absolute open notes per course
    BuildOverrides build{};
    double fretboardRadiusM = 0.0;         // 0 = the instrument's own
    int tremolo = 0;                       // TremoloType
    bool fretless = false;
    bool operator==(const GuitarSetup&) const = default;
};

enum class SetupAction { None, SelectInstrument, LoadPreset, SavePreset, Strum };

class SetupView {
public:
    // All: with the guitar menu, for a window without one of its own
    enum class Page { All, Strings, Build };

    SetupView() = default;
    ~SetupView() { *alive_ = false; }
    SetupView(const SetupView&) = delete;
    SetupView& operator=(const SetupView&) = delete;

    // Follow the owner's state unless the user is in the middle of an edit. True = something changed
    bool sync(const GuitarSetup& now) {
        if (dirty_ || dragging_ || editId_ >= 0 || inMenu_ || m_ == now) return false;
        m_ = now;
        return true;
    }
    // Fretboard radii (m) to choose from, where only these can be set. Empty = any
    void setRadiusChoices(std::vector<double> radii) { radii_ = std::move(radii); }
    const GuitarSetup& setup() const { return m_; }
    bool isDragging() const { return dragging_; }
    bool isEditing() const { return editId_ >= 0; }
    int chosenInstrument() const { return chosenInstrument_; }
    // True once after an edit has settled
    bool takeCommit() {
        if (!dirty_ || dragging_ || GetTickCount64() - dirtyMs_ < 150) return false;
        dirty_ = false;
        return true;
    }
    // Same without waiting (before auditioning or saving)
    bool flush() {
        finishEdit(true);
        const bool d = dirty_;
        dirty_ = false;
        return d;
    }
    void leave() { finishEdit(true); dragging_ = false; }
    // What the row, cell or button under the mouse is; empty while a value is dragged or typed
    look::Tip tip() const {
        if (!dragging_ && editId_ < 0 && !inMenu_)
            for (const auto& t : tips_) if (look::in(t.at, static_cast<float>(hover_.x), static_cast<float>(hover_.y))) return t;
        return {};
    }

    // area and the mouse positions are in units of 1 / scale pixels
    void paint(HDC hdc, RECT area, const look::Fonts& fonts, Page page = Page::All, float scale = 1.0f) {
        k_ = scale;
        colW_ = page == Page::All ? 235 : 300;
        refresh();
        cells_.clear();
        tips_.clear();
        nextId_ = 0;
        hdc_ = hdc; fUi_ = fonts.get(look::Type::Head, k_); fSmall_ = fonts.get(look::Type::Label, k_);
        const int w = 1000;
        const int x0 = area.left + std::max(20, static_cast<int>(area.right - area.left - w) / 2);
        int y = area.top + 12;
        paintHeader(x0, y, page);
        y += 42;
        if (page != Page::Build) y = paintStrings(x0, y, w) + 16;
        const int gap = page == Page::All ? 20 : 50;
        const auto col = [&](int i) { return x0 + i * (colW_ + gap); };
        if (page == Page::All) {
            const int end = paintPitch(col(0), y);
            paintCustomMaterial(col(0), end + 8);
            paintBuild(col(1), col(2), col(3), y);
        } else if (page == Page::Strings) {
            paintPitch(col(0), y);
            paintCustomMaterial(col(1), y);
        } else {
            paintBuild(col(0), col(1), col(2), y);
        }
        SelectObject(hdc, fSmall_);
        RECT hint{x0, area.bottom - 24, x0 + w, area.bottom - 6};
        text(hint, L"Drag, scroll (Shift = fine) or click and type to change a value.  Right-click: back to the instrument's own.  "
                   L"Bright values are yours, dim ones the instrument's.", kDim, DT_LEFT);
    }

    SetupAction onMouseDown(HWND hwnd, int mx, int my, bool right) {
        const int prevEdit = editId_;
        finishEdit(true);
        const int hit = cellAt(mx, my);
        if (hit < 0) return SetupAction::None;
        const Cell c = cells_[static_cast<size_t>(hit)]; // copy: a menu's message loop repaints
        if (right) {
            if (c.reset) { c.reset(); touch(); }
            return SetupAction::None;
        }
        if (c.action) return c.action(hwnd);
        if (c.nudge) {
            dragging_ = true; dragMoved_ = false; dragId_ = c.id; dragX_ = mx; dragAcc_ = 0.0;
            wasEditing_ = prevEdit == c.id;
            SetCapture(hwnd);
        }
        return SetupAction::None;
    }
    void onMouseMove(int mx, int my) {
        hover_ = {mx, my};
        if (!dragging_) return;
        if (!dragMoved_ && std::abs(mx - dragX_) < 4) return;
        dragMoved_ = true;
        dragAcc_ += (mx - dragX_) / 5.0; // 5 px per step
        dragX_ = mx;
        const int steps = static_cast<int>(dragAcc_);
        if (steps == 0) return;
        dragAcc_ -= steps;
        nudge(dragId_, steps);
    }
    void onMouseUp() {
        if (!dragging_) return;
        dragging_ = false;
        if (dragMoved_) { if (dirty_) dirtyMs_ = GetTickCount64(); }
        else if (!wasEditing_) beginEdit(dragId_);
    }
    // False when there is nothing to change under the mouse
    bool onMouseWheel(int mx, int my, int delta, bool fine) {
        const int hit = cellAt(mx, my);
        if (hit < 0) return false;
        finishEdit(true);
        nudge(cells_[static_cast<size_t>(hit)].id, delta > 0 ? 1 : -1, fine);
        return true;
    }
    // While a value is being typed the keyboard belongs to the field
    void onKeyDown(WPARAM vk) {
        if (vk == VK_ESCAPE) finishEdit(false);
        else if (vk == VK_RETURN) finishEdit(true);
        else if (vk == VK_TAB) {
            const int from = editId_;
            finishEdit(true);
            for (size_t k = 0; k < cells_.size(); ++k)
                if (cells_[k].id > from && cells_[k].parse) { beginEdit(cells_[k].id); break; }
        }
    }
    void onChar(wchar_t ch) {
        if (editId_ < 0) return;
        if (ch == L'\b') { if (!editText_.empty()) editText_.pop_back(); editFresh_ = false; return; }
        if (ch < 32) return;
        if (editFresh_) editText_.clear(); // typing replaces the old value
        editFresh_ = false;
        if (editText_.size() >= 14) return;
        editText_ += (ch == L',') ? L'.' : ch;
    }

private:
    struct Cell {
        int id = 0;
        RECT r{};
        std::wstring label;                       // shown value
        std::function<void(int, bool)> nudge;     // steps, fine
        std::function<bool(const std::wstring&)> parse;
        std::function<void()> reset;
        std::function<SetupAction(HWND)> action;  // menus and buttons
    };

    GuitarSetup m_{};
    std::vector<double> radii_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true); // a menu may outlive a plugin's window
    float k_ = 1.0f;     // pixels per unit
    int colW_ = 235;     // column of the lower half
    bool dirty_ = false;
    ULONGLONG dirtyMs_ = 0;
    std::vector<Cell> cells_;
    std::vector<look::Tip> tips_;
    int nextId_ = 0;
    bool dragging_ = false, dragMoved_ = false, wasEditing_ = false, inMenu_ = false;
    int dragId_ = -1, dragX_ = 0;
    double dragAcc_ = 0.0;
    int editId_ = -1;
    bool editFresh_ = false;
    std::wstring editText_;
    int chosenInstrument_ = 0;
    uint64_t detuneSeed_ = 1;
    POINT hover_{-1, -1};
    HDC hdc_ = nullptr;
    HFONT fUi_ = nullptr, fSmall_ = nullptr;
    const COLORREF kInk = look::ref(look::ink()), kSoft = look::ref(look::soft()), kDim = look::ref(look::dim()), kOff = look::ref(look::off());
    const COLORREF kAmber = look::ref(look::amber()), kRed = look::ref(look::red());

    // Cached physics of the shown setup and of the untouched instrument
    int defInst_ = -1;
    StringLayout def_{}, cur_{};
    GuitarSetup curKey_{};
    bool curValid_ = false;
    std::array<ElectricPath::PickupSpec, 3> defPu_{};
    ElectricPath::CircuitSpec defCkt_{};

    InstrumentType inst() const { return static_cast<InstrumentType>(std::clamp(m_.instrument, 0, kNumInstruments - 1)); }
    bool electric() const { return isElectricInstrument(inst()); }
    int courses() const { return def_.numCourses; }
    const StringParams& defStr(int c) const { return def_.strings[def_.course[c][0]]; }
    const StringParams& curStr(int c) const { return cur_.strings[cur_.course[c][0]]; }

    void refresh() {
        if (defInst_ != m_.instrument) {
            defInst_ = m_.instrument;
            def_ = makeStringLayout(inst());
            if (electric()) {
                auto ep = std::make_unique<ElectricPath>();
                ep->init(inst(), 96000.0, def_.numStrings);
                for (int i = 0; i < 3; ++i) defPu_[i] = ep->pickup(i);
                defCkt_ = ep->circuit();
            }
            curValid_ = false;
        }
        if (!curValid_ || !(curKey_ == m_)) {
            curKey_ = m_;
            curValid_ = true;
            cur_ = buildStringLayout(inst(), m_.build, &m_.notes);
        }
    }

    // ---------------------------------------------------------------- editing
    void touch() { dirty_ = true; dirtyMs_ = GetTickCount64(); }
    int cellAt(int mx, int my) const {
        const POINT p{mx, my};
        for (size_t i = 0; i < cells_.size(); ++i) if (PtInRect(&cells_[i].r, p)) return static_cast<int>(i);
        return -1;
    }
    const Cell* byId(int id) const {
        for (const auto& c : cells_) if (c.id == id) return &c;
        return nullptr;
    }
    void nudge(int id, int steps, bool fine = false) {
        const Cell* c = byId(id);
        if (!c || !c->nudge || steps == 0) return;
        c->nudge(steps, fine);
        touch();
    }
    void beginEdit(int id) {
        const Cell* c = byId(id);
        if (!c || !c->parse) return;
        editId_ = id;
        editText_ = c->label;
        editFresh_ = true;
    }
    void finishEdit(bool commit) {
        if (editId_ < 0) return;
        const Cell* c = byId(editId_);
        const bool apply = commit && !editFresh_ && c && c->parse;
        editId_ = -1;
        if (apply && c->parse(editText_)) touch();
    }

    static std::wstring wide(const char* s) { return std::wstring(s, s + std::strlen(s)); }
    static std::wstring noteName(int midi) {
        static const wchar_t* const k[12] = {L"C", L"C#", L"D", L"D#", L"E", L"F", L"F#", L"G", L"G#", L"A", L"A#", L"B"};
        return std::wstring(k[((midi % 12) + 12) % 12]) + std::to_wstring(midi / 12 - 1);
    }
    // "D2", "f#1", "Bb1" or a MIDI number
    static int parseNote(const std::wstring& t) {
        size_t i = 0;
        while (i < t.size() && std::iswspace(t[i])) ++i;
        if (i >= t.size()) return -1;
        static constexpr int kSemi[7] = {9, 11, 0, 2, 4, 5, 7}; // A..G
        const wchar_t ch = static_cast<wchar_t>(std::towupper(t[i]));
        if (ch < L'A' || ch > L'G') return static_cast<int>(std::wcstol(t.c_str() + i, nullptr, 10));
        int n = kSemi[ch - L'A'];
        ++i;
        if (i < t.size() && t[i] == L'#') { ++n; ++i; }
        else if (i < t.size() && (t[i] == L'b' || t[i] == L'B')) { --n; ++i; }
        wchar_t* end = nullptr;
        const long oct = std::wcstol(t.c_str() + i, &end, 10);
        return (end == t.c_str() + i) ? -1 : static_cast<int>(n + 12 * (oct + 1));
    }

    // ---------------------------------------------------------------- drawing
    int px(int v) const { return static_cast<int>(std::lround(k_ * static_cast<float>(v))); }
    RECT px(const RECT& r) const { return {px(r.left), px(r.top), px(r.right), px(r.bottom)}; }
    void box(RECT r, COLORREF f, COLORREF border) {
        r = px(r);
        const int rad = px(6);
        HBRUSH br = CreateSolidBrush(f);
        HPEN pen = CreatePen(PS_SOLID, 1, border);
        HGDIOBJ ob = SelectObject(hdc_, br), op = SelectObject(hdc_, pen);
        RoundRect(hdc_, r.left, r.top, r.right, r.bottom, rad, rad);
        SelectObject(hdc_, ob); SelectObject(hdc_, op);
        DeleteObject(br); DeleteObject(pen);
    }
    void box(RECT r, COLORREF f) { box(r, f, f); }
    void text(RECT r, const std::wstring& t, COLORREF c, UINT align) {
        r = px(r);
        SetTextColor(hdc_, c);
        SetBkMode(hdc_, TRANSPARENT);
        DrawTextW(hdc_, t.c_str(), static_cast<int>(t.size()), &r, align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    void drawCell(const Cell& c, bool own, bool menu) {
        const bool hov = PtInRect(&c.r, hover_) != 0, ed = editId_ == c.id;
        const COLORREF face = ed ? RGB(14, 13, 12) : hov || own ? look::ref(look::raised2()) : RGB(36, 34, 31);
        box(c.r, face, ed ? kAmber : face);
        SelectObject(hdc_, fSmall_);
        RECT t{c.r.left + 7, c.r.top, c.r.right - (menu ? 18 : 7), c.r.bottom};
        text(t, ed ? editText_ + (editFresh_ ? L"" : L"|") : c.label, ed || own ? kInk : kDim,
             menu ? DT_LEFT : DT_CENTER);
        if (menu) { RECT a{c.r.right - 18, c.r.top, c.r.right - 4, c.r.bottom}; arrow((a.left + a.right) / 2, (a.top + a.bottom) / 2, hov ? kAmber : kDim); }
    }
    void arrow(int x, int y, COLORREF c) {
        HBRUSH br = CreateSolidBrush(c);
        HGDIOBJ ob = SelectObject(hdc_, br), op = SelectObject(hdc_, GetStockObject(NULL_PEN));
        const POINT t[3] = {{px(x - 4), px(y - 2)}, {px(x + 5), px(y - 2)}, {px(x), px(y + 3)}};
        Polygon(hdc_, t, 3);
        SelectObject(hdc_, ob); SelectObject(hdc_, op);
        DeleteObject(br);
    }
    void menuButton(RECT r, const std::wstring& label, std::function<SetupAction(HWND)> fn) {
        button(r, label, std::move(fn));
        arrow(r.right - 14, (r.top + r.bottom) / 2, PtInRect(&r, hover_) ? kAmber : kDim);
    }
    void button(RECT r, const std::wstring& label, std::function<SetupAction(HWND)> fn, bool accent = false) {
        Cell c;
        c.id = nextId_++; c.r = r; c.label = label; c.action = std::move(fn);
        const bool hov = PtInRect(&r, hover_) != 0;
        box(r, accent ? (hov ? RGB(250, 188, 88) : kAmber) : look::ref(hov ? look::raised2() : look::raised()));
        SelectObject(hdc_, fSmall_);
        text(r, label, accent ? look::ref(look::onAmber()) : kInk, DT_CENTER);
        cells_.push_back(std::move(c));
    }
    // Native popup menu; returns the chosen index or -1
    int popup(HWND hwnd, RECT r, const std::vector<std::wstring>& items, int checked) {
        HMENU menu = CreatePopupMenu();
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].empty()) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            else AppendMenuW(menu, MF_STRING | (static_cast<int>(i) == checked ? MF_CHECKED : 0u), i + 1, items[i].c_str());
        }
        POINT p{px(r.left), px(r.bottom + 2)};
        ClientToScreen(hwnd, &p);
        const auto life = alive_;
        inMenu_ = true;
        const int sel = static_cast<int>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, 0, hwnd, nullptr));
        DestroyMenu(menu);
        if (!*life) return -1;
        inMenu_ = false;
        return sel - 1;
    }

    // Number stored as *v (SI), shown as *v * mul. neutral = "instrument's own", shown as def.
    struct Num { double* v; double mul, def; const double (&range)[2]; double step; int dec; const wchar_t* unit; double neutral = 0.0; };
    void numCell(RECT r, const Num& n) {
        Cell c;
        c.id = nextId_++; c.r = r;
        const bool own = *n.v != n.neutral;
        wchar_t b[48];
        std::swprintf(b, 48, L"%.*f%ls%ls", n.dec, (own ? *n.v : n.def) * n.mul, n.unit[0] ? L" " : L"", n.unit);
        c.label = b;
        double* v = n.v;
        const double lo = n.range[0], hi = n.range[1], def = n.def, mul = n.mul, step = n.step, neutral = n.neutral;
        const double q = std::pow(10.0, n.dec);
        // A value that would read as "own setting not set" (0) can only be reached on purpose
        c.nudge = [=](int steps, bool fine) {
            const double cur = (*v != neutral) ? *v : def;
            const double shown = std::round((cur * mul + steps * (fine ? 0.2 * step : step)) * q) / q;
            *v = std::clamp(shown / mul, lo, hi);
        };
        c.parse = [=](const std::wstring& t) {
            wchar_t* end = nullptr;
            const double x = std::wcstod(t.c_str(), &end);
            if (end == t.c_str() || !std::isfinite(x)) return false;
            *v = std::clamp(x / mul, lo, hi);
            return true;
        };
        c.reset = [=] { *v = neutral; };
        drawCell(c, own, false);
        cells_.push_back(std::move(c));
    }
    void menuCell(RECT r, std::wstring label, bool own, std::vector<std::wstring> items, int checked, std::function<void(int)> pick, std::function<void()> reset) {
        Cell c;
        c.id = nextId_++; c.r = r; c.label = std::move(label); c.reset = std::move(reset);
        c.action = [this, r, items = std::move(items), checked, pick = std::move(pick)](HWND h) {
            const int s = popup(h, r, items, checked);
            if (s >= 0) { pick(s); touch(); }
            return SetupAction::None;
        };
        drawCell(c, own, true);
        cells_.push_back(std::move(c));
    }
    static constexpr int kRow = 24;
    void label(int x, int y, int w, const wchar_t* t) { SelectObject(hdc_, fSmall_); text({x, y, x + w, y + kRow}, t, kSoft, DT_LEFT); }
    void title(int x, int y, const wchar_t* t) { SelectObject(hdc_, fUi_); text({x, y, x + 240, y + 22}, t, kInk, DT_LEFT); }
    static constexpr int kValW = 96;
    void about(RECT r, std::wstring name, const wchar_t* what) { tips_.push_back({look::toF(r), std::move(name), what, {}}); }
    // What a row of the lower half sets, by its label
    static const wchar_t* rowTip(const wchar_t* l) {
        static constexpr const wchar_t* k[][2] = {
            {L"Reference A4", L"The pitch of A that the whole guitar is tuned to. 440 Hz is standard."},
            {L"String age", L"From fresh to years old. Old strings lose their treble and ring shorter."},
            {L"Pair detune", L"How far the two strings of each pair are out of tune with each other. A little gives the shimmer of a 12-string."},
            {L"String behind nut", L"String between the nut and the tuning peg. It stretches too, so a longer piece makes bends change the pitch less."},
            {L"String behind saddle", L"String between the saddle and where it is anchored. It stretches too, so a longer piece makes bends change the pitch less."},
            {L"Density", L"Weight of the material. Heavier strings need more tension for the same note."},
            {L"Stiffness", L"How stiff the material is. Stiffer strings sound more metallic, with stretched overtones."},
            {L"Internal loss", L"Energy the material swallows. More makes the sound duller and shorter."},
            {L"Magnetic", L"How strongly magnetic pickups hear the string."},
            {L"Scale, bass side", L"Vibrating length of the lowest open string. Longer means more tension and a tighter low end."},
            {L"Scale, treble side", L"Vibrating length of the highest open string. Different from the bass side = a multi-scale guitar."},
            {L"Action, bass side", L"Height of the lowest string over the 12th fret. Low plays easily but buzzes sooner."},
            {L"Action, treble side", L"Height of the highest string over the 12th fret. Low plays easily but buzzes sooner."},
            {L"Height at the nut", L"Height of the open strings at the nut. Too low and open strings buzz on the first frets."},
            {L"Fret height", L"How far the frets stand out of the fretboard."},
            {L"Fretboard radius", L"Curve of the fretboard, in inches. A small radius is strongly curved, and big bends choke sooner."},
            {L"Fretboard radius (flat)", L"This fretboard is flat. Set a radius in inches to curve it."},
            {L"Angle over saddle", L"How steeply the strings bend over the saddle. Steeper drives the body more when the string tension swings."},
            {L"Saddle height", L"Height of the strings above the top. Higher lets the strings rock the bridge more."},
            {L"Top wood", L"Wood of the top, the part that makes most of the sound."},
            {L"Back wood", L"Wood of the back and sides."},
            {L"Top thickness", L"Thinner tops are louder and boomier, thicker ones ring longer."},
            {L"Damping", L"How quickly the body's own ringing dies away. 100 % = as this guitar was built."},
            {L"Body size", L"Outline of the body. Larger bodies have a lower, fuller bass."},
            {L"Body depth", L"Depth of the air inside. Deeper lowers the bass resonance."},
            {L"Soundhole", L"Diameter of the soundhole. A larger hole raises the bass resonance."},
            {L"Body wood", L"Wood of the solid body. It changes how the bridge takes energy from the strings."},
            {L"Body damping", L"How much the body swallows. More makes notes die sooner. 100 % = as this guitar was built."},
            {L"Neck stiffness", L"A stiffer neck moves the dead spots to other frets."},
            {L"Neck weight", L"A lighter neck has deeper dead spots: frets where notes die quickly."},
            {L"Tremolo springs", L"Total strength of the springs. Softer springs let a bend detune the other strings more."},
            {L"Coil inductance", L"The main trait of a pickup's coil. More is darker, with the peak at a lower pitch."},
            {L"Coil resistance", L"Resistance of the wire in the coil. More softens the resonant peak."},
            {L"Coil capacitance", L"Capacitance inside the coil. More moves the resonant peak down."},
            {L"Volume pot", L"Value of the volume knob. Larger is brighter: 250 k\u03A9 is usual with single coils, 500 k\u03A9 with humbuckers."},
            {L"Tone pot", L"Value of the tone knob. Larger is a little brighter when the tone is fully up."},
            {L"Tone capacitor", L"What the tone knob cuts with. Larger takes away more when it is turned down."}};
        for (const auto& e : k) if (std::wcscmp(e[0], l) == 0) return e[1];
        return L"";
    }
    void numRow(int x, int& y, const wchar_t* l, const Num& n) {
        label(x, y, colW_ - kValW - 4, l);
        about({x, y, x + colW_, y + kRow}, l, rowTip(l));
        numCell({x + colW_ - kValW, y + 1, x + colW_, y + kRow - 1}, n);
        y += kRow;
    }
    template <class InfoFn> void enumRow(int x, int& y, const wchar_t* l, int* v, int count, int defIdx, InfoFn info) {
        label(x, y, 84, l);
        about({x, y, x + colW_, y + kRow}, l, rowTip(l));
        enumCell({x + 84, y + 1, x + colW_, y + kRow - 1}, v, count, defIdx, info);
        y += kRow;
    }
    template <class InfoFn> void enumCell(RECT r, int* v, int count, int defIdx, InfoFn info) {
        std::vector<std::wstring> items;
        for (int i = 0; i < count; ++i) items.push_back(wide(info(i)));
        const std::wstring shown = (*v == 0 && defIdx >= 0) ? wide(info(defIdx)) : items[static_cast<size_t>(std::clamp(*v, 0, count - 1))];
        menuCell(r, shown, *v != 0, std::move(items), *v, [v](int s) { *v = s; }, [v] { *v = 0; });
    }

    // ---------------------------------------------------------------- header
    void paintHeader(int x, int y, Page page) {
        auto next = [&](int w) { RECT r{x, y, x + w, y + 30}; x += w + 8; return r; };
        const int right = x + 1000;
        if (page == Page::All) {
            const RECT rInst = next(190);
            about(rInst, L"Guitar", L"The instrument that this setup starts from. Choosing another one loads its own values.");
            menuButton(rInst, wide(instrumentName(inst())), [this, rInst](HWND h) {
                std::vector<std::wstring> it;
                for (int i = 0; i < kNumInstruments; ++i) it.push_back(wide(instrumentName(static_cast<InstrumentType>(i))));
                const int s = popup(h, rInst, it, m_.instrument);
                if (s < 0 || s == m_.instrument) return SetupAction::None;
                chosenInstrument_ = s;
                dirty_ = false;
                return SetupAction::SelectInstrument;
            });
        }
        if (page != Page::Build) { // one after the other: the order of arguments is not fixed
            const RECT rSet = next(120), rTun = next(100), rDet = next(130);
            paintStringMenus(rSet, rTun, rDet);
        }
        const RECT rAll = next(90);
        about(rAll, L"Reset all", L"Puts everything about the strings, the neck, the body and the pickups back to the instrument's own.");
        button(rAll, L"Reset all", [this](HWND) {
            m_.build = BuildOverrides{};
            m_.fretboardRadiusM = 0.0;
            m_.tremolo = 0;
            m_.fretless = false;
            for (int c = 0; c < courses(); ++c) m_.notes[c] = defStr(c).midiNoteOpen;
            touch();
            return SetupAction::None;
        });
        x = right - (80 + 8 + 80 + 8 + 100);
        const RECT rOpen = next(80), rSave = next(80), rStrum = next(100);
        about(rOpen, L"Open", L"Opens a saved guitar with all its settings.");
        about(rSave, L"Save", L"Saves this guitar with all its settings. The plugin can open the file too.");
        about(rStrum, L"Strum", L"Strums the guitar as it is set up now.");
        button(rOpen, L"Open\u2026", [](HWND) { return SetupAction::LoadPreset; });
        button(rSave, L"Save\u2026", [](HWND) { return SetupAction::SavePreset; });
        button(rStrum, L"Strum", [](HWND) { return SetupAction::Strum; }, true);
    }

    void paintStringMenus(RECT rSet, RECT rTun, RECT rDet) {
        about(rSet, L"String set", L"Fills the table with the gauges and materials of a ready-made set.");
        menuButton(rSet, L"String set", [this, rSet](HWND h) {
            std::vector<std::wstring> it{L"Instrument's own strings"};
            std::vector<const StringSetPreset*> sets{nullptr};
            for (const auto& s : kStringSets) if (s.courses == courses()) { it.push_back(wide(s.name)); sets.push_back(&s); }
            const int s = popup(h, rSet, it, -1);
            if (s < 0) return SetupAction::None;
            if (sets[static_cast<size_t>(s)]) applyStringSet(m_.build, *sets[static_cast<size_t>(s)]);
            else { m_.build.gauge.fill(0.0); m_.build.gaugeInch.fill(0.0); m_.build.material.fill(0); m_.build.coreRatio.fill(0.0); }
            touch();
            return SetupAction::None;
        });
        about(rTun, L"Tuning", L"Tunes all strings at once: standard, lowered, drop and open tunings.");
        menuButton(rTun, L"Tuning", [this, rTun](HWND h) {
            const int nc = courses();
            std::vector<std::wstring> it{L"Standard", L"Half step down", L"Whole step down", L"Two steps down", L"Half step up"};
            static constexpr int kShift[5] = {0, -1, -2, -4, 1};
            std::vector<const TuningPreset*> tp(5, nullptr);
            for (const auto& t : kTuningPresets) if (t.courses == nc) { it.push_back(wide(t.name)); tp.push_back(&t); }
            const int s = popup(h, rTun, it, -1);
            if (s < 0) return SetupAction::None;
            for (int c = 0; c < nc; ++c) {
                const int open = defStr(c).midiNoteOpen;
                setNote(c, s < 5 ? open + kShift[s] : tp[static_cast<size_t>(s)]->notes[c]);
            }
            touch();
            return SetupAction::None;
        });
        about(rDet, L"Out of tune", L"Puts the strings slightly or badly out of tune, by chance each time, or changes the reference pitch.");
        menuButton(rDet, L"Out of tune", [this, rDet](HWND h) {
            const int s = popup(h, rDet, {L"In tune", L"", L"Slightly off (up to 6 cents)", L"Needs tuning (up to 18 cents)",
                                          L"Campfire guitar (up to 40 cents)", L"Awful (up to 90 cents)", L"",
                                          L"A = 440 Hz", L"A = 432 Hz", L"A = 415 Hz (baroque)", L"A = 446 Hz (sharp)"}, -1);
            static constexpr double kSpread[6] = {0.0, 0.0, 6.0, 18.0, 40.0, 90.0};
            static constexpr double kA[4] = {0.0, 432.0, 415.0, 446.0};
            if (s < 0) return SetupAction::None;
            if (s >= 7) m_.build.a4Hz = kA[s - 7];
            else if (s == 0) m_.build.cents.fill(0.0);
            else randomDetune(m_.build, courses(), kSpread[s], GetTickCount64() + ++detuneSeed_); // new dice every time
            touch();
            return SetupAction::None;
        });
    }

    void setNote(int c, int n) {
        const int open = defStr(c).midiNoteOpen;
        m_.notes[c] = std::clamp(n, open - build_range::kTuneDown, open + build_range::kTuneUp);
    }

    // ---------------------------------------------------------------- strings table
    int paintStrings(int x0, int y, int w) {
        const int nc = courses();
        const int rowH = 25;
        const int end = y + 28 + nc * rowH + 6;
        static constexpr int kX[10] = {0, 62, 136, 236, 366, 540, 626, 730, 860, 1000};
        static const wchar_t* const kHead[9] = {L"String", L"Note", L"Detune", L"Gauge", L"Material", L"Core", L"Saddle shift", L"Tension", L""};
        SelectObject(hdc_, fSmall_);
        for (int i = 0; i < 9; ++i) text({x0 + kX[i] + 4, y + 4, x0 + kX[i + 1] - 4, y + 26}, kHead[i], kDim, DT_LEFT);
        y += 28;
        BuildOverrides& b = m_.build;
        for (int row = 0; row < nc; ++row, y += rowH) {
            const int c = nc - 1 - row; // highest string on top, like the fretboard
            auto cell = [&](int i) { return RECT{x0 + kX[i] + 2, y + 1, x0 + kX[i + 1] - 4, y + rowH - 1}; };
            const StringParams& d = defStr(c);
            const StringParams& s = curStr(c);
            const auto mat = static_cast<StringMaterial>(b.material[c]);
            static constexpr const wchar_t* kColTip[9] = {
                L"", L"The note of the open string. The tension follows, so the string always lands on its note.",
                L"How far this string is out of tune, in cents (hundredths of a semitone).",
                L"Thickness. Type .046 or 46 for inches, 1.2mm for millimetres. Thicker strings are tighter and fuller.",
                L"What the string is made of.",
                L"Share of the core wire in a wound string. A thinner core is more flexible and rings brighter.",
                L"Moves this string's saddle back (+) or forward. It corrects notes that go sharp or flat up the neck.",
                L"How hard the string pulls at this pitch.", L""};
            for (int i = 1; i < 8; ++i) about(cell(i), L"String " + std::to_wstring(row + 1) + L": " + kHead[i], kColTip[i]);
            SelectObject(hdc_, fSmall_);
            text({x0 + 8, y, x0 + kX[1], y + rowH}, std::to_wstring(row + 1), kSoft, DT_LEFT);
            {   // open note
                Cell n;
                n.id = nextId_++; n.r = cell(1); n.label = noteName(m_.notes[c]);
                n.nudge = [this, c](int st, bool) { setNote(c, m_.notes[c] + (st > 0 ? 1 : -1)); };
                n.parse = [this, c](const std::wstring& t) { const int v = parseNote(t); if (v <= 0) return false; setNote(c, v); return true; };
                n.reset = [this, c] { m_.notes[c] = defStr(c).midiNoteOpen; };
                drawCell(n, m_.notes[c] != d.midiNoteOpen, false);
                cells_.push_back(std::move(n));
            }
            {   // detune
                Cell n;
                n.id = nextId_++; n.r = cell(2);
                wchar_t t[32];
                std::swprintf(t, 32, L"%+.1f cents", b.cents[c]);
                n.label = t;
                double* v = &b.cents[c];
                n.nudge = [v](int st, bool fine) { *v = inRange(std::round(10.0 * (*v + st * (fine ? 0.1 : 1.0))) / 10.0, build_range::kCents); };
                n.parse = [v](const std::wstring& x) { wchar_t* e = nullptr; const double q = std::wcstod(x.c_str(), &e); if (e == x.c_str() || !std::isfinite(q)) return false; *v = inRange(q, build_range::kCents); return true; };
                n.reset = [v] { *v = 0.0; };
                drawCell(n, *v != 0.0, false);
                cells_.push_back(std::move(n));
            }
            {   // gauge: inches (".046" or "46"), or "1.2mm"
                Cell n;
                n.id = nextId_++; n.r = cell(3);
                const double g = s.outerDiameter / 25.4e-3;
                wchar_t t[48];
                std::swprintf(t, 48, L".%03d in   %.2f mm", static_cast<int>(std::lround(1000.0 * g)), 1000.0 * s.outerDiameter);
                n.label = t;
                double* v = &b.gaugeInch[c];
                double* rel = &b.gauge[c];
                n.nudge = [v, g](int st, bool fine) { *v = inRange(fine ? g + 0.0005 * st : (std::round(1000.0 * g) + st) / 1000.0, build_range::kGaugeInch); };
                n.parse = [v](const std::wstring& x) {
                    wchar_t* e = nullptr;
                    double q = std::wcstod(x.c_str(), &e);
                    if (e == x.c_str() || !(q > 0.0) || !std::isfinite(q)) return false;
                    if (x.find(L"mm") != std::wstring::npos && x.find(L"in") == std::wstring::npos) q /= 25.4;
                    else if (q >= 1.0) q /= 1000.0; // "46"
                    *v = inRange(q, build_range::kGaugeInch);
                    return true;
                };
                n.reset = [v, rel] { *v = 0.0; *rel = 0.0; };
                drawCell(n, *v != 0.0 || *rel != 0.0, false);
                cells_.push_back(std::move(n));
            }
            enumCell(cell(4), &b.material[c], kNumStringMaterials, -1, [](int i) { return stringMaterialInfo(static_cast<StringMaterial>(i)).label; });
            if (stringMaterialInfo(mat).wound)
                numCell(cell(5), {&b.coreRatio[c], 100.0, typicalCoreRatio(mat, s.outerDiameter), build_range::kCoreRatio, 1.0, 0, L"%"});
            else { SelectObject(hdc_, fSmall_); text(cell(5), L"\u2013", kOff, DT_CENTER); }
            numCell(cell(6), {&b.saddleShift[c], 1000.0, 0.0, build_range::kSaddleShift, 0.1, 1, L"mm"});
            wchar_t t[48];
            std::swprintf(t, 48, L"%.0f N   %.1f lb", s.tension, s.tension / 4.4482216);
            SelectObject(hdc_, fSmall_);
            text({x0 + kX[7] + 6, y, x0 + kX[8], y + rowH}, t, kSoft, DT_LEFT);
            const double stress = stringStressRatio(s, mat);
            std::wstring rem;
            COLORREF col = kDim;
            if (stress > 1.0) { rem = L"would snap for real"; col = kRed; }
            else if (stress > 0.85) { rem = L"close to breaking"; col = kAmber; }
            else if (s.tension < 0.45 * d.tension) { rem = L"floppy"; col = kAmber; }
            if (electric() && s.magneticWeight() < 1e-3) { rem = L"silent on pickups"; col = kRed; }
            text({x0 + kX[8] + 4, y, x0 + kX[9], y + rowH}, rem, col, DT_LEFT);
        }
        box({x0, end, x0 + w, end + 2}, look::ref(look::line()));
        return end;
    }

    // ---------------------------------------------------------------- everything else
    int paintPitch(int x, int y) {
        using namespace build_range;
        BuildOverrides& b = m_.build;
        const StringParams& lo = defStr(0);
        static constexpr double kUnit[2] = {0.0, 1.0};
        title(x, y, L"Pitch and string wear"); y += kRow;
        numRow(x, y, L"Reference A4", {&b.a4Hz, 1.0, 440.0, kA4, 1.0, 1, L"Hz"});
        numRow(x, y, L"String age", {&b.stringAge, 100.0, 0.0, kUnit, 5.0, 0, L"%"});
        if (def_.courseSize[0] > 1) numRow(x, y, L"Pair detune", {&b.pairDetuneCents, 1.0, 1.5, kPairCents, 0.5, 1, L"cents", -1.0});
        numRow(x, y, L"String behind nut", {&b.nutToPost, 1000.0, lo.nutToPostLength, kNutToPost, 5.0, 0, L"mm"});
        numRow(x, y, L"String behind saddle", {&b.tailLength, 1000.0, lo.tailLength, kTail, 5.0, 0, L"mm"});
        return y;
    }

    // Only while a string is made of it
    void paintCustomMaterial(int x, int y) {
        BuildOverrides& b = m_.build;
        bool used = false;
        for (int c = 0; c < courses(); ++c) used |= b.material[c] == static_cast<int>(StringMaterial::Custom);
        if (!used) return;
        static constexpr double kDens[2] = {500.0, 20000.0}, kE[2] = {0.5, 450.0}, kLoss[2] = {1.0e-4, 0.2}, kMag[2] = {0.0, 2.0};
        const CustomStringMaterial dm{};
        title(x, y, L"Custom string material"); y += kRow;
        numRow(x, y, L"Density", {&b.customMat.density, 1.0, dm.density, kDens, 50.0, 0, L"kg/m\u00B3", dm.density});
        numRow(x, y, L"Stiffness", {&b.customMat.youngsGPa, 1.0, dm.youngsGPa, kE, 1.0, 1, L"GPa", dm.youngsGPa});
        numRow(x, y, L"Internal loss", {&b.customMat.loss, 1000.0, dm.loss, kLoss, 0.5, 1, L"\u2030", dm.loss});
        numRow(x, y, L"Magnetic", {&b.customMat.magnetic, 100.0, dm.magnetic, kMag, 5.0, 0, L"%", dm.magnetic});
    }

    void radiusRow(int x, int& y, double own) {
        static constexpr double kRadius[2] = {0.10, 2.0};
        const wchar_t* name = own > 0.0 ? L"Fretboard radius" : L"Fretboard radius (flat)";
        if (radii_.empty()) { numRow(x, y, name, {&m_.fretboardRadiusM, 1.0 / 25.4e-3, own, kRadius, 0.5, 1, L"in"}); return; }
        const auto inches = [](double r) { wchar_t t[32]; std::swprintf(t, 32, L"%.4g in", r / 25.4e-3); return std::wstring(t); };
        std::vector<std::wstring> items{L"As instrument"};
        int at = 0;
        for (size_t i = 0; i < radii_.size(); ++i) {
            items.push_back(inches(std::round(radii_[i] / 25.4e-3 * 100.0) / 100.0 * 25.4e-3));
            if (std::abs(radii_[i] - m_.fretboardRadiusM) < 1e-6) at = static_cast<int>(i) + 1;
        }
        label(x, y, colW_ - kValW - 4, name);
        about({x, y, x + colW_, y + kRow}, name, rowTip(name));
        const std::wstring shown = at ? items[static_cast<size_t>(at)] : own > 0.0 ? inches(own) : std::wstring(L"Flat");
        menuCell({x + colW_ - kValW, y + 1, x + colW_, y + kRow - 1}, shown, at != 0, std::move(items), at,
                 [this](int s) { m_.fretboardRadiusM = s > 0 ? radii_[static_cast<size_t>(s) - 1] : 0.0; }, [this] { m_.fretboardRadiusM = 0.0; });
        y += kRow;
    }

    // Neck, body and pickups in three columns
    void paintBuild(int x1, int x2, int x3, int y0) {
        using namespace build_range;
        BuildOverrides& b = m_.build;
        const StringParams &lo = defStr(0), &hi = defStr(courses() - 1);
        const double scaleOwn = lo.length - lo.saddleSetback;

        int y = y0;
        title(x1, y, L"Neck and action"); y += kRow;
        numRow(x1, y, L"Scale, bass side", {&b.scaleLength, 1000.0, scaleOwn, kScale, 1.0, 1, L"mm"});
        numRow(x1, y, L"Scale, treble side", {&b.scaleTreble, 1000.0, b.scaleLength > 0.0 ? b.scaleLength : scaleOwn, kScale, 1.0, 1, L"mm"});
        // the average action of older presets shows up as the per-side defaults
        numRow(x1, y, L"Action, bass side", {&b.actionBass, 1000.0, curStr(0).actionAt12th, kAction12, 0.1, 2, L"mm"});
        numRow(x1, y, L"Action, treble side", {&b.actionTreble, 1000.0, curStr(courses() - 1).actionAt12th, kAction12, 0.1, 2, L"mm"});
        numRow(x1, y, L"Height at the nut", {&b.nutAction, 1000.0, lo.nutAction, kNutAction, 0.05, 2, L"mm"});
        numRow(x1, y, L"Fret height", {&b.fretCrownHeight, 1000.0, lo.fretCrownHeight, kFretHeight, 0.05, 2, L"mm"});
        radiusRow(x1, y, hi.fretboardRadius);
        numRow(x1, y, L"Angle over saddle", {&b.breakAngleDeg, 1.0, lo.breakAngleRad * 180.0 / kPi, kBreakAngle, 1.0, 0, L"\u00B0"});
        if (!electric()) numRow(x1, y, L"Saddle height", {&b.saddleHeight, 1000.0, lo.saddleHeightM, kSaddleHeight, 0.5, 1, L"mm"});
        label(x1, y, 130, L"Frets");
        about({x1, y, x1 + colW_, y + kRow}, L"Frets", tips::kFretless);
        {
            Cell c;
            c.id = nextId_++; c.r = {x1 + colW_ - kValW, y + 1, x1 + colW_, y + kRow - 1};
            c.label = m_.fretless ? L"Fretless" : L"Fretted";
            c.action = [this](HWND) { m_.fretless = !m_.fretless; touch(); return SetupAction::None; };
            c.reset = [this] { m_.fretless = false; };
            drawCell(c, m_.fretless, false);
            cells_.push_back(std::move(c));
        }

        const auto wood = [](int i) { return woodInfo(static_cast<Wood>(i)).label; };
        if (!electric()) {
            const BodyDefaults d = bodyDefaults(inst());
            y = y0;
            title(x2, y, L"Body"); y += kRow;
            enumRow(x2, y, L"Top wood", &b.topWood, kNumWoods, static_cast<int>(d.top), wood);
            enumRow(x2, y, L"Back wood", &b.backWood, kNumWoods, static_cast<int>(d.back), wood);
            numRow(x2, y, L"Top thickness", {&b.topThickness, 1000.0, d.topThickness, kTopThickness, 0.1, 2, L"mm"});
            numRow(x2, y, L"Damping", {&b.bodyDamping, 100.0, 1.0, kBodyDamping, 5.0, 0, L"%"});
            y = y0;
            title(x3, y, L"Air cavity"); y += kRow;
            numRow(x3, y, L"Body size", {&b.bodySize, 100.0, 1.0, kBodySize, 1.0, 0, L"%"});
            numRow(x3, y, L"Body depth", {&b.bodyDepth, 1000.0, d.depth, kBodyDepth, 1.0, 0, L"mm"});
            numRow(x3, y, L"Soundhole", {&b.soundhole, 1000.0, d.soundhole, kSoundhole, 1.0, 0, L"mm"});
            return;
        }

        // Pickups: a small table over the two right columns
        y = y0;
        title(x2, y, L"Pickups");
        static const wchar_t* const kPu[3] = {L"Bridge", L"Middle", L"Neck"};
        const int px = x2 + 104, pw = (x3 + colW_ - px) / 3;
        SelectObject(hdc_, fSmall_);
        for (int i = 0; i < 3; ++i) text({px + i * pw, y, px + (i + 1) * pw - 6, y + 22}, kPu[i], kDim, DT_CENTER);
        y += kRow;
        const bool hum = defPu_[0].humbuckerSpacing > 0.0;
        static const wchar_t* const kRowL[4] = {L"Type", L"Position", L"Distance", L"Output"};
        for (int r = 0; r < 4; ++r, y += kRow) {
            label(x2, y, 100, kRowL[r]);
            for (int i = 0; i < 3; ++i) {
                const RECT rc{px + i * pw, y + 1, px + (i + 1) * pw - 6, y + kRow - 1};
                static constexpr const wchar_t* kPuTip[4] = {
                    L"Single coils are bright and clear, humbuckers thicker, a P90 lies between them.",
                    L"Distance from the saddle. Nearer to it is brighter, farther away rounder.",
                    L"Gap between the string and the pickup. Closer is louder and picks up more of the string's distortion.",
                    L"Strength of the pickup compared with this guitar's own."};
                about(rc, std::wstring(kPu[i]) + L" pickup: " + kRowL[r], kPuTip[r]);
                if (r == 0) enumCell(rc, &b.pickupType[i], kNumPickupTypes, static_cast<int>(hum ? PickupType::Humbucker : PickupType::SingleCoil),
                                     [](int k) { return pickupTypeInfo(static_cast<PickupType>(k)).label; });
                else if (r == 1) { // shown as the distance from the saddle
                    const double L = curStr(0).length;
                    Cell c;
                    c.id = nextId_++; c.r = rc;
                    double* v = &b.pickupPos[i];
                    const double cur = *v > 0.0 ? *v : defPu_[i].posNorm;
                    wchar_t t[48];
                    std::swprintf(t, 48, L"%.0f mm", 1000.0 * L * (1.0 - cur));
                    c.label = t;
                    c.nudge = [=](int st, bool fine) { *v = inRange(cur - st * (fine ? 0.5e-3 : 2.0e-3) / L, kPickupPos); };
                    c.parse = [=](const std::wstring& x) { wchar_t* e = nullptr; const double q = std::wcstod(x.c_str(), &e); if (e == x.c_str() || !std::isfinite(q)) return false; *v = inRange(1.0 - 1.0e-3 * q / L, kPickupPos); return true; };
                    c.reset = [v] { *v = 0.0; };
                    drawCell(c, *v > 0.0, false);
                    cells_.push_back(std::move(c));
                } else if (r == 2) numCell(rc, {&b.pickupHeight[i], 1000.0, defPu_[i].poleHeightZ0, kPickupHeight, 0.1, 1, L"mm"});
                else numCell(rc, {&b.pickupOutput[i], 100.0, 1.0, kPickupOutput, 5.0, 0, L"%"});
            }
        }
        y += 10;
        const int y1 = y;
        title(x2, y, L"Body and neck"); y += kRow;
        enumRow(x2, y, L"Body wood", &b.bodyWood, kNumWoods, static_cast<int>(solidBodyDefault(inst())), wood);
        numRow(x2, y, L"Body damping", {&b.bodyDamping, 100.0, 1.0, kBodyDamping, 5.0, 0, L"%"});
        numRow(x2, y, L"Neck stiffness", {&b.neckStiffness, 100.0, 1.0, kNeck, 5.0, 0, L"%"});
        numRow(x2, y, L"Neck weight", {&b.neckMass, 100.0, 1.0, kNeck, 5.0, 0, L"%"});
        label(x2, y, 84, L"Bridge");
        about({x2, y, x2 + colW_, y + kRow}, L"Bridge", tips::bridge(m_.tremolo));
        menuCell({x2 + 84, y + 1, x2 + colW_, y + kRow - 1},
                 m_.tremolo == 2 ? L"Floating tremolo" : m_.tremolo == 1 ? L"Decked tremolo" : L"Hardtail", m_.tremolo != 0,
                 {L"Hardtail", L"Decked tremolo", L"Floating tremolo"}, m_.tremolo, [this](int s) { m_.tremolo = s; }, [this] { m_.tremolo = 0; });
        y += kRow;
        if (m_.tremolo != 0) numRow(x2, y, L"Tremolo springs", {&b.tremSpring, 1.0e-3, 4900.0, kTremSpring, 0.1, 1, L"N/mm"});
        y = y1;
        static constexpr double kL[2] = {0.5, 15.0}, kR[2] = {500.0, 25.0e3}, kC[2] = {10.0e-12, 1.0e-9}, kPot[2] = {10.0e3, 2.0e6}, kCap[2] = {1.0e-9, 220.0e-9};
        title(x3, y, L"Circuit"); y += kRow;
        numRow(x3, y, L"Coil inductance", {&b.coilL, 1.0, defCkt_.Lp, kL, 0.1, 1, L"H"});
        numRow(x3, y, L"Coil resistance", {&b.coilR, 1.0e-3, defCkt_.Rp, kR, 0.1, 1, L"k\u03A9"});
        numRow(x3, y, L"Coil capacitance", {&b.coilC, 1.0e12, defCkt_.Cp, kC, 5.0, 0, L"pF"});
        numRow(x3, y, L"Volume pot", {&b.volPot, 1.0e-3, defCkt_.Rvol, kPot, 10.0, 0, L"k\u03A9"});
        numRow(x3, y, L"Tone pot", {&b.tonePot, 1.0e-3, defCkt_.Rtone, kPot, 10.0, 0, L"k\u03A9"});
        numRow(x3, y, L"Tone capacitor", {&b.toneCap, 1.0e9, defCkt_.Ct, kCap, 1.0, 0, L"nF"});
    }
};

} // namespace pg::ui
