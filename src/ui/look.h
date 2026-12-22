#pragma once

// The look shared by the plugin window and the standalone app: colours, type and controls.
//
// The guitar is the only large coloured thing on screen. Controls are printed on the panel below it
// like the face of an amp: names, ticks and values in off-white, no boxes around them. One accent,
// the amber of the pick, marks what is chosen or being changed, always together with a second cue
// (an underline, a position, brighter text).
//
// Everything is drawn in GDI+ floating-point units, so a window can scale itself with the
// Graphics transform. UI thread only.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <algorithm>
namespace Gdiplus { using std::max; using std::min; }
#include <gdiplus.h>

#include <cmath>
#include <cwchar>
#include <memory>
#include <string>
#include <vector>

namespace pg::look {

using Col = Gdiplus::Color;
using RectF = Gdiplus::RectF;
using PointF = Gdiplus::PointF;

inline Col rgb(int r, int g, int b, int a = 255) {
    return Col(static_cast<BYTE>(a), static_cast<BYTE>(r), static_cast<BYTE>(g), static_cast<BYTE>(b));
}
inline COLORREF ref(Col c) { return RGB(c.GetR(), c.GetG(), c.GetB()); } // for GDI
inline Col alpha(Col c, int a) { return Col(static_cast<BYTE>(std::clamp(a, 0, 255)), c.GetR(), c.GetG(), c.GetB()); }
inline Col mix(Col a, Col b, double t) {
    auto m = [t](int x, int y) { return static_cast<int>(std::lround(x + (y - x) * t)); };
    return rgb(m(a.GetR(), b.GetR()), m(a.GetG(), b.GetG()), m(a.GetB(), b.GetB()), m(a.GetA(), b.GetA()));
}

inline Col ground() { return rgb(24, 23, 21); }     // window
inline Col stage()  { return rgb(41, 38, 35); }     // behind the guitar
inline Col raised() { return rgb(47, 44, 40); }     // buttons, hovered rows
inline Col raised2(){ return rgb(62, 58, 53); }     // chosen option, pressed
inline Col line()   { return rgb(56, 53, 48); }     // dividers
inline Col ink()    { return rgb(238, 233, 224); }  // values, names of chosen things
inline Col soft()   { return rgb(196, 190, 180); }  // labels
inline Col dim()    { return rgb(150, 144, 134); }  // help, units, secondary
inline Col off()    { return rgb(98, 93, 86); }     // not available
inline Col amber()  { return rgb(236, 166, 62); }   // the accent: the pick
inline Col onAmber(){ return rgb(33, 23, 8); }
inline Col green()  { return rgb(124, 178, 112); }
inline Col red()    { return rgb(226, 92, 74); }

// Type roles. Bahnschrift (DIN, on every Windows 10 / 11) reads like the printing on a panel.
enum class Type { Title, Head, Body, Label, Small, Count };

class Fonts {
public:
    Fonts() = default;
    Fonts(const Fonts&) = delete;
    Fonts& operator=(const Fonts&) = delete;
    ~Fonts() { clear(); }

    // GDI font for a role at a window scale (device pixels per unit)
    HFONT get(Type t, float scale) const {
        const int px = std::max(6, static_cast<int>(std::lround(kFace[static_cast<int>(t)].px * scale)));
        for (const Entry& e : made_) if (e.type == t && e.px == px) return e.font;
        const wchar_t* face = kFace[static_cast<int>(t)].family;
        int weight = FW_NORMAL;
        if (!installed(face)) { // without Bahnschrift: Segoe UI
            face = L"Segoe UI";
            if (t == Type::Title || t == Type::Head) weight = FW_SEMIBOLD;
        }
        made_.push_back({t, px, CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face)});
        return made_.back().font;
    }
    void trim() const { if (made_.size() > 60) clear(); } // while a window is being resized
    void clear() const {
        for (const Entry& e : made_) DeleteObject(e.font);
        made_.clear();
    }

private:
    struct Entry { Type type; int px; HFONT font; };
    mutable std::vector<Entry> made_;
    static constexpr struct { const wchar_t* family; float px; } kFace[] = {
        {L"Bahnschrift SemiBold", 22.0f}, {L"Bahnschrift SemiBold", 15.0f}, {L"Bahnschrift", 15.0f}, {L"Bahnschrift", 13.0f}, {L"Bahnschrift", 12.0f}};
    static bool installed(const wchar_t* face) {
        LOGFONTW lf{};
        lf.lfCharSet = DEFAULT_CHARSET;
        wcsncpy_s(lf.lfFaceName, face, _TRUNCATE);
        bool found = false;
        HDC dc = GetDC(nullptr);
        EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) -> int { *reinterpret_cast<bool*>(p) = true; return 0; },
                            reinterpret_cast<LPARAM>(&found), 0);
        ReleaseDC(nullptr, dc);
        return found;
    }
};

inline std::wstring wide(const char* s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    w.resize(static_cast<size_t>(n - 1));
    return w;
}
inline std::wstring wide(const std::string& s) { return wide(s.c_str()); }
inline std::string narrow(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    s.resize(static_cast<size_t>(n - 1));
    return s;
}
template <class... A>
std::wstring fmt(const wchar_t* f, A... a) {
    wchar_t w[320];
    const int n = std::swprintf(w, 320, f, a...);
    return n > 0 ? std::wstring(w, static_cast<size_t>(n)) : std::wstring();
}

inline bool in(const RectF& r, float x, float y) { return x >= r.X && x < r.X + r.Width && y >= r.Y && y < r.Y + r.Height; }
inline RectF toF(const RECT& r) {
    return RectF(static_cast<float>(r.left), static_cast<float>(r.top), static_cast<float>(r.right - r.left), static_cast<float>(r.bottom - r.top));
}
inline RectF inset(const RectF& r, float dx, float dy) { return RectF(r.X + dx, r.Y + dy, r.Width - 2 * dx, r.Height - 2 * dy); }

inline void roundPath(Gdiplus::GraphicsPath& p, const RectF& r, float rad) {
    const float d = std::max(0.5f, std::min({2.0f * rad, r.Width, r.Height}));
    p.AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
    p.AddArc(r.X + r.Width - d, r.Y, d, d, 270.0f, 90.0f);
    p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0.0f, 90.0f);
    p.AddArc(r.X, r.Y + r.Height - d, d, d, 90.0f, 90.0f);
    p.CloseFigure();
}

enum class Align { Left, Centre, Right };

// State of one control while it is painted
struct St {
    bool hover = false, active = false, enabled = true;
};

// Shapes are drawn at once with GDI+; text is collected and written by GDI on top of them when the
// Painter goes away (or at flush()): GDI spaces and aligns small text evenly, GDI+ does not.
class Painter {
public:
    Painter(Gdiplus::Graphics& gr, const Fonts& f) : g(gr), fonts(f) {
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        fonts.trim();
    }
    ~Painter() { flush(); }
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;
    Gdiplus::Graphics& g;
    const Fonts& fonts;

    void fill(const RectF& r, Col c) { Gdiplus::SolidBrush b(c); g.FillRectangle(&b, r); }
    void round(const RectF& r, float rad, Col c) {
        Gdiplus::GraphicsPath p;
        roundPath(p, r, rad);
        Gdiplus::SolidBrush b(c);
        g.FillPath(&b, &p);
    }
    void roundLine(const RectF& r, float rad, Col c, float w = 1.0f) {
        Gdiplus::GraphicsPath p;
        roundPath(p, inset(r, 0.5f * w, 0.5f * w), rad);
        Gdiplus::Pen pen(c, w);
        g.DrawPath(&pen, &p);
    }
    void disc(float x, float y, float r, Col c) { Gdiplus::SolidBrush b(c); g.FillEllipse(&b, x - r, y - r, 2 * r, 2 * r); }
    void stroke(float x0, float y0, float x1, float y1, Col c, float w = 1.0f) { Gdiplus::Pen p(c, w); g.DrawLine(&p, x0, y0, x1, y1); }
    void vline(float x, float y0, float y1) { fill(RectF(x, y0, 1.0f, y1 - y0), look::line()); }
    void hline(float x0, float x1, float y) { fill(RectF(x0, y, x1 - x0, 1.0f), look::line()); }

    void text(const RectF& r, const std::wstring& s, Type t, Col c, Align a = Align::Left) { queue(r, s, t, c, a, false); }
    void wrapped(const RectF& r, const std::wstring& s, Type t, Col c) { queue(r, s, t, c, Align::Left, true); }
    float width(const std::wstring& s, Type t) const {
        const float k = scale();
        HDC dc = GetDC(nullptr);
        HGDIOBJ old = SelectObject(dc, fonts.get(t, k));
        SIZE z{};
        GetTextExtentPoint32W(dc, s.c_str(), static_cast<int>(s.size()), &z);
        SelectObject(dc, old);
        ReleaseDC(nullptr, dc);
        return static_cast<float>(z.cx) / k;
    }
    // Height that wrapped() text takes in a box w wide
    float wrappedHeight(const std::wstring& s, Type t, float w) const {
        const float k = scale();
        HDC dc = GetDC(nullptr);
        HGDIOBJ old = SelectObject(dc, fonts.get(t, k));
        RECT r{0, 0, static_cast<LONG>(std::lround(w * k)), 0};
        DrawTextW(dc, s.c_str(), static_cast<int>(s.size()), &r, DT_NOPREFIX | DT_LEFT | DT_WORDBREAK | DT_CALCRECT);
        SelectObject(dc, old);
        ReleaseDC(nullptr, dc);
        return static_cast<float>(r.bottom) / k;
    }
    void flush() {
        if (words_.empty()) return;
        HDC dc = g.GetHDC();
        if (dc) {
            SetBkMode(dc, TRANSPARENT);
            HGDIOBJ old = nullptr;
            for (const Word& w : words_) {
                HGDIOBJ prev = SelectObject(dc, w.font);
                if (!old) old = prev;
                SetTextColor(dc, w.colour);
                RECT r = w.r;
                DrawTextW(dc, w.s.c_str(), static_cast<int>(w.s.size()), &r, w.flags);
            }
            if (old) SelectObject(dc, old);
            g.ReleaseHDC(dc);
        }
        words_.clear();
    }
    // Small triangle: 0 down, 1 left, 2 right
    void arrow(float x, float y, int dir, Col c, float s = 3.5f) {
        PointF p[3];
        if (dir == 0) { p[0] = {x - s, y - 0.5f * s}; p[1] = {x + s, y - 0.5f * s}; p[2] = {x, y + 0.65f * s}; }
        else { const float d = dir == 1 ? -1.0f : 1.0f; p[0] = {x - d * 0.6f * s, y - s}; p[1] = {x - d * 0.6f * s, y + s}; p[2] = {x + d * 0.7f * s, y}; }
        Gdiplus::SolidBrush b(c);
        g.FillPolygon(&b, p, 3);
    }

    // ---- controls ----

    // Knob with a printed scale of 11 ticks. The scale is lit up to the value (from the middle for a
    // bipolar one); the tick at the default is longer. Label and value sit under it, so the whole
    // cell is kKnobH high.
    static constexpr float kKnobH = 88.0f, kKnobW = 80.0f;
    void knob(const RectF& cell, const std::wstring& label, const std::wstring& value, double norm, double defNorm, bool bipolar, St st) {
        const float cx = cell.X + 0.5f * cell.Width, cy = cell.Y + 28.0f;
        constexpr float R = 17.0f;
        const bool live = st.enabled && (st.hover || st.active);
        const Col lit = !st.enabled ? off() : live ? amber() : soft();
        constexpr double a0 = 0.75 * 3.14159265358979, sweep = 1.5 * 3.14159265358979;
        const double from = bipolar ? 0.5 : 0.0;
        for (int i = 0; i <= 20; ++i) {
            const double t = i / 20.0, a = a0 + sweep * t;
            const bool on = t >= std::min(from, norm) - 1e-6 && t <= std::max(from, norm) + 1e-6;
            const bool major = i % 2 == 0;
            if (!major && !on) continue;
            const bool isDef = std::abs(t - defNorm) <= 0.0251;
            const float r0 = R + 4.0f, r1 = R + (isDef ? 9.5f : major ? 7.5f : 6.5f);
            const float c = static_cast<float>(std::cos(a)), s = static_cast<float>(std::sin(a));
            stroke(cx + r0 * c, cy + r0 * s, cx + r1 * c, cy + r1 * s, on && st.enabled ? lit : rgb(88, 83, 76), 1.4f);
        }
        disc(cx, cy + 1.5f, R, rgb(0, 0, 0, 110));
        disc(cx, cy, R, st.enabled ? rgb(66, 62, 57) : rgb(44, 41, 38));
        disc(cx, cy, R - 2.5f, st.enabled ? (live ? rgb(52, 49, 45) : rgb(40, 38, 35)) : rgb(36, 34, 32));
        const double a = a0 + sweep * std::clamp(norm, 0.0, 1.0);
        const float c = static_cast<float>(std::cos(a)), s = static_cast<float>(std::sin(a));
        Gdiplus::Pen p(st.enabled ? (st.active ? amber() : ink()) : off(), 2.6f);
        p.SetStartCap(Gdiplus::LineCapRound); p.SetEndCap(Gdiplus::LineCapRound);
        g.DrawLine(&p, cx + 5.0f * c, cy + 5.0f * s, cx + (R - 3.5f) * c, cy + (R - 3.5f) * s);
        text(RectF(cell.X - 6, cell.Y + 53, cell.Width + 12, 16), label, Type::Label, st.enabled ? soft() : off(), Align::Centre);
        text(RectF(cell.X - 6, cell.Y + 69, cell.Width + 12, 16), value, Type::Label, st.enabled ? (st.active ? amber() : ink()) : off(), Align::Centre);
    }

    // One option of a row: text on the panel, chosen = raised with an amber underline
    void option(const RectF& r, const std::wstring& s, bool chosen, St st, Type t = Type::Label) {
        if (chosen) {
            round(r, 3.0f, raised2());
            fill(RectF(r.X + 3, r.Y + r.Height - 2.0f, r.Width - 6, 2.0f), st.enabled ? amber() : off());
        } else if (st.hover && st.enabled) {
            round(r, 3.0f, raised());
        }
        text(r, s, t, !st.enabled ? off() : chosen ? ink() : st.hover ? ink() : soft(), Align::Centre);
    }
    // Page tab: plain text, the open page is brighter and underlined
    void tab(const RectF& r, const std::wstring& s, bool open, St st, Type t = Type::Head) {
        text(r, s, t, open ? ink() : st.hover ? soft() : dim(), Align::Centre);
        if (open) fill(RectF(r.X + 6, r.Y + r.Height - 2.5f, r.Width - 12, 2.5f), amber());
    }
    // Drop-down: label left, value right, a rule under it
    void select(const RectF& r, const std::wstring& label, const std::wstring& value, St st) {
        if (st.hover && st.enabled) round(r, 3.0f, raised());
        else fill(RectF(r.X, r.Y + r.Height - 1.0f, r.Width, 1.0f), look::line());
        const float lw = label.empty() ? 0.0f : width(label, Type::Label) + 12.0f;
        if (!label.empty()) text(RectF(r.X + 4, r.Y, lw, r.Height), label, Type::Label, st.enabled ? soft() : off());
        text(RectF(r.X + 4 + lw, r.Y, r.Width - lw - 24, r.Height), value, Type::Label, st.enabled ? ink() : off(), label.empty() ? Align::Left : Align::Right);
        arrow(r.X + r.Width - 10, r.Y + 0.5f * r.Height, 0, st.enabled ? (st.hover ? amber() : dim()) : off());
    }
    // Lever switch at the right end of its label
    void toggle(const RectF& r, const std::wstring& label, bool on, St st) {
        text(RectF(r.X + 4, r.Y, r.Width - 44, r.Height), label, Type::Label, !st.enabled ? off() : st.hover ? ink() : soft());
        const RectF t(r.X + r.Width - 34, r.Y + 0.5f * r.Height - 7, 28, 14);
        round(t, 7.0f, !st.enabled ? rgb(40, 38, 35) : on ? amber() : rgb(72, 68, 62));
        disc(on ? t.X + t.Width - 7 : t.X + 7, t.Y + 7, 5.0f, !st.enabled ? off() : on ? onAmber() : rgb(186, 180, 170));
    }
    void button(const RectF& r, const std::wstring& s, St st, Type t = Type::Label) {
        round(r, 4.0f, !st.enabled ? rgb(33, 31, 29) : st.active ? amber() : st.hover ? raised2() : raised());
        text(r, s, t, !st.enabled ? off() : st.active ? onAmber() : ink(), Align::Centre);
    }
    // Thin horizontal slider with its label and value above it
    void slider(const RectF& r, const std::wstring& label, const std::wstring& value, double norm, double defNorm, St st) {
        const bool live = st.hover || st.active;
        text(RectF(r.X, r.Y, r.Width, r.Height - 9), label, Type::Label, soft());
        text(RectF(r.X, r.Y, r.Width, r.Height - 9), value, Type::Label, st.active ? amber() : ink(), Align::Right);
        const float y = r.Y + r.Height - 6;
        round(RectF(r.X, y - 1.5f, r.Width, 3), 1.5f, rgb(66, 62, 57));
        const float x = r.X + r.Width * static_cast<float>(std::clamp(norm, 0.0, 1.0));
        round(RectF(r.X, y - 1.5f, std::max(3.0f, x - r.X), 3), 1.5f, live ? amber() : soft());
        if (defNorm > 0.02 && defNorm < 0.98) fill(RectF(r.X + r.Width * static_cast<float>(defNorm), y - 5, 1, 10), rgb(110, 104, 95));
        disc(std::clamp(x, r.X + 5, r.X + r.Width - 5), y, live ? 5.5f : 5.0f, ink());
    }
    // Peak bar, -60..0 dBFS, with the last 12 dB and 3 dB in their own colours
    void meterBar(const RectF& r, double peak) {
        fill(r, rgb(14, 13, 12));
        const double dB = 20.0 * std::log10(std::max(1e-6, peak));
        auto x = [&](double d) { return static_cast<float>(r.Width * std::clamp((d + 60.0) / 60.0, 0.0, 1.0)); };
        const float v = x(dB), a = x(-12.0), b = x(-3.0);
        if (v > 0) fill(RectF(r.X, r.Y, std::min(v, a), r.Height), green());
        if (v > a) fill(RectF(r.X + a, r.Y, std::min(v, b) - a, r.Height), amber());
        if (v > b) fill(RectF(r.X + b, r.Y, v - b, r.Height), red());
    }

private:
    struct Word { RECT r; std::wstring s; HFONT font; COLORREF colour; UINT flags; };
    std::vector<Word> words_;

    float scale() const {
        Gdiplus::Matrix m;
        g.GetTransform(&m);
        float e[6];
        m.GetElements(e);
        return e[0];
    }
    void queue(const RectF& r, const std::wstring& s, Type t, Col c, Align a, bool wrap) {
        if (s.empty() || r.Width <= 0 || r.Height <= 0) return;
        Gdiplus::Matrix m;
        g.GetTransform(&m);
        float e[6];
        m.GetElements(e);
        auto X = [&](float x) { return static_cast<LONG>(std::lround(x * e[0] + e[4])); };
        auto Y = [&](float y) { return static_cast<LONG>(std::lround(y * e[3] + e[5])); };
        const UINT al = a == Align::Left ? DT_LEFT : a == Align::Centre ? DT_CENTER : DT_RIGHT;
        words_.push_back({RECT{X(r.X), Y(r.Y), X(r.X + r.Width), Y(r.Y + r.Height)}, s, fonts.get(t, e[0]), RGB(c.GetR(), c.GetG(), c.GetB()),
                          DT_NOPREFIX | al | (wrap ? DT_WORDBREAK | DT_EDITCONTROL : DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS)});
    }
};

} // namespace pg::look
