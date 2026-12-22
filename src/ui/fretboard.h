#pragma once

// The strings over the fretboard, for the app and the plugin window: nut at the left, saddle at the
// right, to scale, low string at the bottom, with frets, soundhole or pickups, the place the pick
// strikes, and the strings moving as the model moves them.
//
// It is also a control: hit() finds the fret, the string beyond the frets, or the pick marker under
// the mouse. UI thread only.

#include "core/guitar_types.h"
#include "core/string_vis.h"
#include "ui/look.h"

#include <array>
#include <string>

namespace pg::look {

// Full display names (the core's instrumentName() is the preset-file name)
inline const wchar_t* guitarTitle(int i) {
    static constexpr const wchar_t* k[kNumInstruments] = {
        L"Classical, spruce top", L"Classical, cedar top", L"Dreadnought", L"Strat", L"Les Paul",
        L"4-string bass", L"5-string bass", L"7-string electric", L"8-string electric", L"12-string acoustic"};
    return k[std::clamp(i, 0, kNumInstruments - 1)];
}
inline const wchar_t* guitarShort(int i) {
    static constexpr const wchar_t* k[kNumInstruments] = {
        L"Classical", L"Cedar", L"Dreadnought", L"Strat", L"Les Paul", L"Bass 4", L"Bass 5", L"7-string", L"8-string", L"12-string"};
    return k[std::clamp(i, 0, kNumInstruments - 1)];
}
// Menu order: acoustic | electric | bass
inline constexpr int kGuitarOrder[kNumInstruments] = {0, 1, 2, 9, 3, 4, 7, 8, 5, 6};

class Fretboard {
public:
    enum class Part { None, Fret, Strings, Pick };
    struct Hit {
        Part part = Part::None;
        int course = 0, fret = 0;
        double pos = 0.82; // 0 nut .. 1 saddle
    };
    struct Live {
        const StringVisSnapshot* vis = nullptr;
        const double* energy = nullptr;             // per course
        std::array<int, kMaxStrings> frets{};       // per course: fret to mark, 0 = open, -1 = muted
        std::array<std::wstring, kMaxStrings> openNotes{};
        double pickPos = 0.82, palmMute = 0.0;
        int selector = 4;                           // pickups: 0 bridge .. 4 neck
        bool fretless = false;
        std::wstring hint;                          // over the strings beyond the frets
    };

    void setView(const RectF& area, int instrument) {
        area_ = area;
        inst_ = static_cast<InstrumentType>(std::clamp(instrument, 0, kNumInstruments - 1));
        electric_ = isElectricInstrument(inst_);
        bass_ = isBassInstrument(inst_);
        courses_ = std::clamp(instrumentNumCoursesHint(inst_), 1, kMaxStrings);
        frets_ = fretCount(inst_);
        nut_ = area.X + 50.0f;
        saddle_ = area.X + area.Width - 26.0f;
        end_ = fretX(frets_) + 8.0f;
    }

    int courses() const { return courses_; }
    double posAt(float x) const { return std::clamp(static_cast<double>((x - nut_) / (saddle_ - nut_)), 0.0, 1.0); }

    Hit hit(float mx, float my, double pickPos) const {
        Hit h;
        if (!in(area_, mx, my)) return h;
        if (std::abs(mx - posX(pickPos)) <= 11.0f && my <= area_.Y + 18.0f) { h.part = Part::Pick; h.pos = pickPos; return h; }
        const int row = std::clamp(static_cast<int>(std::lround((my - rowY(courses_ - 1)) / std::max(1.0f, rowGap()))), 0, courses_ - 1);
        h.course = courses_ - 1 - row;
        if (mx > end_) {
            h.part = Part::Strings;
            h.pos = std::clamp(posAt(mx), 0.70, 0.95);
        } else {
            h.part = Part::Fret;
            for (int f = 1; f <= frets_ && mx > nut_; ++f) { h.fret = f; if (mx <= fretX(f)) break; }
        }
        return h;
    }

    void paint(Painter& p, const Live& live) const {
        auto& g = p.g;
        const float left = area_.X, top = area_.Y, H = area_.Height, bot = top + H, cy = top + 0.5f * H;
        // body: spruce / cedar top or a dark electric finish
        Col body = rgb(196, 160, 104), edge = rgb(150, 118, 74);
        if (inst_ == InstrumentType::ClassicalCedar) { body = rgb(158, 104, 62); edge = rgb(118, 76, 44); }
        if (electric_) { body = rgb(44, 58, 74); edge = rgb(70, 88, 108); }
        if (inst_ == InstrumentType::ElectricLesPaulPAF) { body = rgb(110, 44, 26); edge = rgb(150, 80, 48); }
        if (bass_) { body = rgb(58, 48, 44); edge = rgb(92, 78, 70); }

        const auto saved = g.Save();
        Gdiplus::GraphicsPath clip;
        roundPath(clip, area_, 10.0f);
        g.SetClip(&clip, Gdiplus::CombineModeIntersect);
        p.fill(area_, body);
        if (!electric_) { // soundhole with its rosette
            const float cx = posX(0.795), rad = std::min((saddle_ - nut_) * 0.075f, 0.5f * H - 14.0f);
            p.disc(cx, cy, rad + 10.5f, rgb(92, 60, 36));
            p.disc(cx, cy, rad + 3.5f, body);
            p.disc(cx, cy, rad, rgb(26, 20, 16));
        }
        // fretboard and headstock end
        const bool maple = inst_ == InstrumentType::ElectricStrat || bass_;
        p.fill(RectF(left, top, end_ - left, H), maple ? rgb(178, 138, 88) : rgb(56, 37, 27));
        p.fill(RectF(left, top, nut_ - left - 3, H), maple ? rgb(150, 114, 70) : rgb(40, 27, 20));
        const Col dot = maple ? rgb(40, 32, 26) : rgb(214, 208, 192);
        for (int f = 1; f <= frets_; ++f) {
            const float x = fretX(f), xp = fretX(f - 1), cx = 0.5f * (xp + x);
            p.fill(RectF(x - 1, top, live.fretless ? 1.0f : 2.0f, H), live.fretless ? rgb(150, 130, 105, 110) : rgb(196, 199, 206));
            const int k = f % 12;
            if (k == 3 || k == 5 || k == 7 || k == 9 || k == 0) {
                const float rad = std::clamp(0.5f * (x - xp - 5), 2.0f, 4.0f);
                if (k == 0) { p.disc(cx, cy - 0.2f * H, rad, dot); p.disc(cx, cy + 0.2f * H, rad, dot); }
                else p.disc(cx, cy, rad, dot);
                p.text(RectF(cx - 14, bot - 17, 28, 15), std::to_wstring(f), Type::Small, maple ? rgb(60, 44, 30) : rgb(170, 150, 128), Align::Centre);
            }
        }
        p.fill(RectF(nut_ - 5, top, 5, H), rgb(236, 230, 212));

        const StringVisSnapshot* vis = (live.vis && live.vis->frame > 0 && live.vis->numCourses == courses_) ? live.vis : nullptr;
        if (electric_) { // pickups, the selected ones lit; at their usual places until the engine has told
            static constexpr double kUsual[3] = {0.94, 0.85, 0.75};
            const int sel = live.selector, n = vis && vis->numPickups > 0 ? vis->numPickups : 3;
            const bool act[3] = {sel <= 1, sel >= 1 && sel <= 3, sel >= 3};
            const bool hum = inst_ != InstrumentType::ElectricStrat && !bass_;
            for (int i = 0; i < std::min(n, 3); ++i) {
                if (hum && i == 1 && !act[1]) continue; // these guitars have no middle pickup; the selector still offers one
                const float x = posX(vis && vis->numPickups > 0 ? vis->pickupPos[i] : kUsual[i]), hw = hum ? 17.0f : 9.0f;
                const RectF r(x - hw, top + 14, 2 * hw, H - 34);
                p.round(r, 7, act[i] ? rgb(232, 230, 222) : rgb(28, 30, 35));
                p.roundLine(r, 7, act[i] ? rgb(255, 214, 130) : rgb(84, 90, 102));
            }
        }
        p.fill(RectF(saddle_ - 3, top + 12, 14, H - 24), electric_ ? rgb(176, 182, 192) : rgb(48, 32, 24));
        if (live.palmMute > 0.02) p.fill(RectF(saddle_ - 34, top, 34, H), rgb(222, 170, 140, static_cast<int>(40 + 130 * live.palmMute)));

        // where the pick strikes
        const float px = posX(live.pickPos);
        Gdiplus::Pen pk(electric_ ? rgb(110, 190, 255, 200) : rgb(20, 80, 150, 210), 1.5f);
        pk.SetDashStyle(Gdiplus::DashStyleDash);
        g.DrawLine(&pk, px, top + 14, px, bot - 3);
        const Gdiplus::PointF tri[3] = {{px - 7, top + 3}, {px + 7, top + 3}, {px, top + 15}};
        Gdiplus::SolidBrush pb(rgb(70, 150, 240));
        g.FillPolygon(&pb, tri, 3);

        // strings with their live shape (in-plane motion, as seen from the front)
        const float gap = courses_ > 1 ? rowGap() : 40.0f;
        for (int s = 0; s < courses_; ++s) {
            const float y = rowY(s);
            double e = live.energy ? live.energy[s] : 0.0;
            if (!std::isfinite(e) || e < 0.0) e = 0.0;
            const int glow = static_cast<int>(std::clamp(std::sqrt(e * 1200.0) * 180.0, 0.0, 180.0));
            const float thick = 1.2f + 2.4f * static_cast<float>(courses_ - 1 - s) / static_cast<float>(std::max(1, courses_ - 1)) + (bass_ ? 1.3f : 0.0f);
            p.stroke(left + 34, y + 3, saddle_, y + 3, rgb(0, 0, 0, 70), thick);
            Gdiplus::Pen sp(rgb(std::min(255, 200 + glow), std::min(255, 200 + glow / 3), std::max(110, 196 - glow / 2)), thick);
            int phys = -1;
            if (vis) for (int k = 0; k < vis->numStrings; ++k) if (vis->courseOf[k] == s) { phys = k; break; }
            constexpr int kSeg = 110;
            Gdiplus::PointF pts[kSeg + 1];
            double disp[kSeg + 1]{}, peak = 0.0;
            for (int i = 0; i <= kSeg; ++i) {
                if (phys >= 0) disp[i] = vis->str[phys].displacement(1, vis->str[phys].L * i / kSeg);
                if (!std::isfinite(disp[i])) disp[i] = 0.0;
                peak = std::max(peak, std::abs(disp[i]));
            }
            const double k = std::min(7000.0, peak > 1e-12 ? 0.45 * gap / peak : 7000.0); // at most 1 mm = 7 units
            for (int i = 0; i <= kSeg; ++i)
                pts[i] = Gdiplus::PointF(nut_ + (saddle_ - nut_) * static_cast<float>(i) / kSeg, static_cast<float>(y - disp[i] * k));
            g.DrawLine(&sp, left + 34, y, nut_, y);
            g.DrawLines(&sp, pts, kSeg + 1);
            const int f = live.frets[static_cast<size_t>(s)];
            p.text(RectF(left + 3, y - 9, 32, 18), f < 0 ? std::wstring(L"\u00D7") : live.openNotes[static_cast<size_t>(s)], Type::Small,
                   maple ? rgb(40, 28, 18) : rgb(226, 220, 208), Align::Centre);
            if (f > 0 && f <= frets_) {
                const float cx = 0.5f * (fretX(f - 1) + fretX(f)), rad = std::min(9.0f, 0.5f * (fretX(f) - fretX(f - 1)));
                p.disc(cx, y, rad + 1, rgb(225, 240, 255));
                p.disc(cx, y, rad, rgb(60, 150, 245));
            }
        }
        g.Restore(saved);
        p.roundLine(area_, 10, edge);
        if (!live.hint.empty()) {
            const float hx = 0.5f * (end_ + saddle_), w = p.width(live.hint, Type::Small) + 20.0f;
            const RectF r(hx - 0.5f * w, bot - 20, w, 17);
            p.round(r, 8, rgb(16, 18, 23, 170));
            p.text(r, live.hint, Type::Small, rgb(214, 220, 230), Align::Centre);
        }
    }

private:
    static int fretCount(InstrumentType t) {
        switch (t) {
        case InstrumentType::ClassicalSpruce: case InstrumentType::ClassicalCedar: return 19;
        case InstrumentType::AcousticDreadnought: case InstrumentType::Acoustic12String: return 20;
        case InstrumentType::ElectricBass4: case InstrumentType::ElectricBass5: return 21;
        case InstrumentType::Electric7String: case InstrumentType::Electric8String: return 24;
        default: return 22;
        }
    }
    float posX(double pos) const { return nut_ + (saddle_ - nut_) * static_cast<float>(pos); }
    float fretX(int f) const { return posX(1.0 - std::exp2(-f / 12.0)); }
    float rowGap() const { return courses_ > 1 ? (area_.Height - 56.0f) / static_cast<float>(courses_ - 1) : 0.0f; }
    float rowY(int course) const { return area_.Y + 28.0f + static_cast<float>(courses_ - 1 - course) * rowGap(); }

    RectF area_{};
    InstrumentType inst_ = InstrumentType::ElectricStrat;
    bool electric_ = true, bass_ = false;
    int courses_ = 6, frets_ = 22;
    float nut_ = 0.0f, saddle_ = 1.0f, end_ = 1.0f;
};

} // namespace pg::look
