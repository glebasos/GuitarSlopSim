#pragma once

#include "ui/look.h"

#include <algorithm>
#include <string>
#include <utility>

namespace pg::look {

// What the control under the mouse does
struct Tip {
    RectF at{};               // the control
    std::wstring title, text;
    std::wstring how;         // mouse actions one would not guess, in a dimmer line
    explicit operator bool() const { return !text.empty(); }
};

// The box with a Tip. It comes up when the mouse has rested on a control for a moment, and at once
// when the mouse goes on from a control whose box is up. A click puts it away.
class Tooltip {
public:
    static constexpr ULONGLONG kDelayMs = 450, kLingerMs = 350;

    // Once per frame with what is under the mouse now (an empty Tip = nothing). True = repaint.
    bool track(Tip t, ULONGLONG now) {
        const bool same = t.at.Equals(tip_.at) != FALSE; // by place: a click may rename the button (Play, Pause)
        if (!same) {
            if (shown_) lastShown_ = now;
            warm_ = shown_ || (lastShown_ && now - lastShown_ < kLingerMs);
            since_ = now;
            dismissed_ = clicked_; // clicked before the first frame with the mouse on it
        }
        clicked_ = false;
        const bool changed = !same || t.title != tip_.title || t.text != tip_.text || t.how != tip_.how;
        tip_ = std::move(t);
        const bool was = shown_;
        shown_ = tip_ && !dismissed_ && (warm_ || now - since_ >= kDelayMs);
        return shown_ != was || (shown_ && changed);
    }
    // The mouse button went down: the user knows what the control does
    void dismiss() { dismissed_ = clicked_ = true; shown_ = warm_ = false; lastShown_ = 0; }
    bool shown() const { return shown_; }

    // Last, on top of everything else. bounds = the window
    void paint(Painter& p, const RectF& bounds) const {
        if (!shown_) return;
        p.flush(); // the box covers the text under it
        constexpr float padX = 12, padY = 9, gap = 3, off = 8, maxText = 290;
        const float tw = std::min(maxText, std::max({p.width(tip_.title, Type::Head), p.width(tip_.text, Type::Label), p.width(tip_.how, Type::Small)}) + 2);
        const float h1 = tip_.title.empty() ? 0.0f : 20.0f;
        const float h2 = p.wrappedHeight(tip_.text, Type::Label, tw);
        const float h3 = tip_.how.empty() ? 0.0f : p.wrappedHeight(tip_.how, Type::Small, tw);
        const float w = tw + 2 * padX, h = 2 * padY + h1 + h2 + (h3 > 0 ? h3 + 2 * gap : 0.0f);
        const float left = bounds.X + 6, right = bounds.X + bounds.Width - 6, top = bounds.Y + 6, bottom = bounds.Y + bounds.Height - 6;
        const float x = std::max(left, std::min(tip_.at.X + 0.5f * (tip_.at.Width - w), right - w));
        float y = tip_.at.Y + tip_.at.Height + off;
        if (y + h > bottom) y = tip_.at.Y - off - h; // no room below: above the control
        y = std::max(top, y);
        p.round(RectF(x + 3, y + 4, w, h), 5, rgb(0, 0, 0, 110));
        p.round(RectF(x, y, w, h), 5, rgb(92, 86, 78));
        p.round(RectF(x + 1, y + 1, w - 2, h - 2), 4, rgb(30, 28, 26));
        float yy = y + padY;
        if (h1 > 0) p.text(RectF(x + padX, yy - 1, tw + 4, 18), tip_.title, Type::Head, ink());
        yy += h1;
        p.wrapped(RectF(x + padX, yy, tw, h2 + 2), tip_.text, Type::Label, soft());
        yy += h2 + 2 * gap;
        if (h3 > 0) p.wrapped(RectF(x + padX, yy, tw, h3 + 2), tip_.how, Type::Small, dim());
        p.flush();
    }

private:
    Tip tip_;
    ULONGLONG since_ = 0, lastShown_ = 0;
    bool shown_ = false, warm_ = false, dismissed_ = false, clicked_ = false;
};

} // namespace pg::look
