#pragma once

// Guitar Pro-style Tab Player view:
//   - Top transport & title bar (Open, Play/Pause, Stop, Follow, Song Title, Loop, Speed/Trainer, Zoom, 1/2-Page)
//   - Upper white-paper multi-page score canvas with offscreen bitmap page caching + 60-240fps dynamic overlays
//   - Click-drag / Shift-click / double-click bar selection for practice looping + progressive speed trainer
//   - Bottom dark Global View (Track list + vibrant red measure-activity grid + loop selection + playhead + markers)

#include "tab/tab_compiler.h"
#include "tab/tab_model.h"
#include "tab/tab_player.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>

namespace pg::ui {

struct TabViewFonts {
    std::unique_ptr<Gdiplus::Font> pageTitle;
    std::unique_ptr<Gdiplus::Font> pageSub;
    std::unique_ptr<Gdiplus::Font> pageNum;
    std::unique_ptr<Gdiplus::Font> marker;
    std::unique_ptr<Gdiplus::Font> barNum;
    std::unique_ptr<Gdiplus::Font> timeSig;
    std::unique_ptr<Gdiplus::Font> clef;
    std::unique_ptr<Gdiplus::Font> fret;
    std::unique_ptr<Gdiplus::Font> fretGrace;
    std::unique_ptr<Gdiplus::Font> tech;
    std::unique_ptr<Gdiplus::Font> techItalic;
    std::unique_ptr<Gdiplus::Font> smallTech;
    std::unique_ptr<Gdiplus::Font> uiBold;
    std::unique_ptr<Gdiplus::Font> uiReg;
    std::unique_ptr<Gdiplus::Font> uiTiny;

    float builtZoom = 0.0f;

    void ensure(float zoom = 1.0f) {
        if (pageTitle && std::abs(zoom - builtZoom) < 0.005f) return;
        builtZoom = zoom;
        const float z = std::clamp(zoom, 0.55f, 2.2f);
        pageTitle  = std::make_unique<Gdiplus::Font>(L"Georgia",  18.0f * z, Gdiplus::FontStyleBold,    Gdiplus::UnitPixel);
        pageSub    = std::make_unique<Gdiplus::Font>(L"Georgia",  12.0f * z, Gdiplus::FontStyleItalic,  Gdiplus::UnitPixel);
        pageNum    = std::make_unique<Gdiplus::Font>(L"Georgia",  10.5f * z, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        marker     = std::make_unique<Gdiplus::Font>(L"Georgia",  11.5f * z, Gdiplus::FontStyleBold,    Gdiplus::UnitPixel);
        barNum     = std::make_unique<Gdiplus::Font>(L"Segoe UI",  9.5f * z, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        timeSig    = std::make_unique<Gdiplus::Font>(L"Georgia",  13.0f * z, Gdiplus::FontStyleBold,    Gdiplus::UnitPixel);
        clef       = std::make_unique<Gdiplus::Font>(L"Georgia",  11.5f * z, Gdiplus::FontStyleBold,    Gdiplus::UnitPixel);
        fret       = std::make_unique<Gdiplus::Font>(L"Segoe UI",  9.4f * z, Gdiplus::FontStyleBold,    Gdiplus::UnitPixel);
        fretGrace  = std::make_unique<Gdiplus::Font>(L"Segoe UI",  7.8f * z, Gdiplus::FontStyleBold,    Gdiplus::UnitPixel);
        tech       = std::make_unique<Gdiplus::Font>(L"Georgia",   9.5f * z, Gdiplus::FontStyleBold,    Gdiplus::UnitPixel);
        techItalic = std::make_unique<Gdiplus::Font>(L"Georgia",   9.5f * z, Gdiplus::FontStyleItalic,  Gdiplus::UnitPixel);
        smallTech  = std::make_unique<Gdiplus::Font>(L"Segoe UI",  8.5f * z, Gdiplus::FontStyleBold,    Gdiplus::UnitPixel);
        if (!uiBold) {
            uiBold = std::make_unique<Gdiplus::Font>(L"Segoe UI", 12.0f, Gdiplus::FontStyleBold,    Gdiplus::UnitPixel);
            uiReg  = std::make_unique<Gdiplus::Font>(L"Segoe UI", 11.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            uiTiny = std::make_unique<Gdiplus::Font>(L"Segoe UI", 10.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        }
    }

    void destroy() {
        pageTitle.reset(); pageSub.reset(); pageNum.reset(); marker.reset();
        barNum.reset(); timeSig.reset(); clef.reset(); fret.reset();
        fretGrace.reset(); tech.reset(); techItalic.reset(); smallTech.reset();
        uiBold.reset(); uiReg.reset(); uiTiny.reset();
    }
};

struct LayoutBar {
    int barIdx = 0;      // index in CompiledTab::bars
    int pageIdx = 0;
    int sysIdx = 0;
    float x0 = 0.0f;     // page-local X
    float x1 = 0.0f;
    float innerX0 = 0.0f;
    float innerX1 = 0.0f;
    bool firstInSys = false;
    std::vector<float> beatX; // page-local X for each beat in bar
};

struct LayoutSystem {
    int pageIdx = 0;
    float yTop = 0.0f;   // page-local Y
    float height = 0.0f;
    int firstBar = 0;    // index into layoutBars
    int nBars = 0;
};

struct LayoutPage {
    int pageIdx = 0;
    float x = 0.0f;      // canvas-space X
    float y = 0.0f;      // canvas-space Y (before vertical scroll)
    float w = 0.0f;
    float h = 0.0f;
    int firstSys = 0;
    int nSys = 0;
};

struct TrackRowInfo {
    int songTrackIdx = 0;
    int playableIdx = -1; // -1 if percussion/unplayable
    std::wstring nameW;
    std::wstring kindTag; // "GTR", "BAS", "DRM", "KEY", "VOX", "STR"
    std::vector<uint8_t> barHasNotes; // indexed by masterBar
};

enum class TabViewActionKind : uint8_t {
    None,
    OpenDialog,
    TogglePlay,
    Stop,
    SeekTime,
    SelectPlayableTrack,
    SelectTrackAndSeekMaster,
    SetSpeed,
    SetLoop,
    ResetTrainer
};

struct TabViewAction {
    TabViewActionKind kind = TabViewActionKind::None;
    double value = 0.0;
    int index = 0;
    int masterBar = 0;
    pg::tab::LoopSettings loop{};
    bool resetProgress = false;
};

class TabView {
public:
    // Layout regions computed per frame from client rect
    RECT rRoot{};
    RECT rToolbar{};
    RECT rCanvas{};
    RECT rScrollV{};
    RECT rGlobal{};
    RECT rTrackHdr{};
    RECT rTrackList{};
    RECT rMasterRow{};
    RECT rGridHdr{};
    RECT rGridBody{};
    RECT rMarkerRow{};
    RECT rGridScrollH{};

    // Toolbar buttons
    RECT rBtnOpen{};
    RECT rBtnPlay{};
    RECT rBtnStop{};
    RECT rBtnFollow{};
    RECT rBtnLoop{};
    RECT rBtnSpeed{};
    RECT rBtnSpeedDrop{};
    RECT rBtnZoomOut{};
    RECT rZoomLabel{};
    RECT rBtnZoomIn{};
    RECT rBtnLayout{};

    bool twoPageMode = true;
    bool autoFollow = true;
    float zoom = 1.0f;
    float scrollY = 0.0f;
    float maxScrollY = 0.0f;
    float trackScrollY = 0.0f;
    float gridScrollX = 0.0f;

    // Loop & selection state (indices in CompiledTab::bars, inclusive)
    bool hasSelection = false;
    int selBarA = -1;
    int selBarB = -1;
    pg::tab::LoopSettings loopCfg{};

    // Popups (Speed dropdown & Custom speed/trainer panel)
    bool speedMenuOpen = false;
    bool customSpeedOpen = false;
    bool customProgressiveTab = true;
    int hoverMenuIdx = -1;
    double fixedSpeed = 1.0;

    // Drag states
    bool draggingScrollV = false;
    bool draggingGridH = false;
    bool draggingSheetSel = false;
    bool draggingGridSel = false;
    bool draggingCustomSpeed = false;
    float dragAnchorOffset = 0.0f;

    bool isDragging() const {
        return draggingScrollV || draggingGridH || draggingSheetSel || draggingGridSel || draggingCustomSpeed;
    }

    int selMinBar() const { return std::min(selBarA, selBarB); }
    int selMaxBar() const { return std::max(selBarA, selBarB); }

    void adjustZoom(float delta) {
        setZoom(zoom + delta);
    }

    void setZoom(float z) {
        const float clamped = std::clamp(std::round(z * 20.0f) / 20.0f, 0.65f, 2.00f);
        if (std::abs(clamped - zoom) > 0.001f) {
            zoom = clamped;
            cachedTab_ = nullptr;
            clearPageCache();
        }
    }

    void destroy() {
        clearPageCache();
        fonts_.destroy();
    }

    void onSongChanged(const pg::tab::Song* song, const std::vector<int>& playable) {
        tracks_.clear();
        scrollY = 0.0f;
        targetScrollY_ = 0.0f;
        smoothScrollActive_ = false;
        trackScrollY = 0.0f;
        gridScrollX = 0.0f;
        cachedTab_ = nullptr;
        clearPageCache();
        lastFollowedBar_ = -1;
        hasSelection = false;
        selBarA = selBarB = -1;
        loopCfg.enabled = false;
        loopCfg.startSec = 0.0;
        loopCfg.endSec = 0.0;
        speedMenuOpen = false;
        customSpeedOpen = false;
        if (!song) return;

        const size_t nBars = song->masterBars.size();
        for (int ti = 0; ti < static_cast<int>(song->tracks.size()); ++ti) {
            const auto& tr = song->tracks[static_cast<size_t>(ti)];
            TrackRowInfo info;
            info.songTrackIdx = ti;
            auto it = std::find(playable.begin(), playable.end(), ti);
            info.playableIdx = (it != playable.end()) ? static_cast<int>(it - playable.begin()) : -1;
            info.nameW = widenStr(tr.name, song->legacyEncoding);
            if (info.nameW.empty()) info.nameW = L"Track " + std::to_wstring(ti + 1);
            info.kindTag = inferKindTag(tr);
            info.barHasNotes.assign(nBars, 0);
            const size_t nb = std::min(nBars, tr.bars.size());
            for (size_t bi = 0; bi < nb; ++bi) {
                bool any = false;
                for (const auto& v : tr.bars[bi].voices) {
                    for (const auto& b : v) {
                        if (!b.notes.empty()) { any = true; break; }
                    }
                    if (any) break;
                }
                info.barHasNotes[bi] = any ? 1 : 0;
            }
            tracks_.push_back(std::move(info));
        }
    }

    void onTabChanged() {
        cachedTab_ = nullptr;
        clearPageCache();
        lastFollowedBar_ = -1;
        smoothScrollActive_ = false;
    }

    // Clamp existing bar selection if switching tracks in the same song
    pg::tab::LoopSettings buildLoopSettings(const pg::tab::CompiledTab* tab) {
        pg::tab::LoopSettings out = loopCfg;
        if (tab && hasSelection && !tab->bars.empty()) {
            const int n = static_cast<int>(tab->bars.size());
            const int a = std::clamp(selMinBar(), 0, n - 1);
            const int b = std::clamp(selMaxBar(), 0, n - 1);
            selBarA = a;
            selBarB = b;
            out.startSec = tab->bars[static_cast<size_t>(a)].t0;
            out.endSec = tab->bars[static_cast<size_t>(b)].t1;
        } else {
            out.startSec = 0.0;
            out.endSec = 0.0;
        }
        loopCfg = out;
        return out;
    }

    TabViewAction toggleLoop(const pg::tab::CompiledTab* tab) {
        loopCfg.enabled = !loopCfg.enabled;
        TabViewAction act;
        act.kind = TabViewActionKind::SetLoop;
        act.loop = buildLoopSettings(tab);
        act.resetProgress = loopCfg.enabled && loopCfg.progressive;
        return act;
    }

    TabViewAction onKeyEscape(const pg::tab::CompiledTab* tab) {
        if (speedMenuOpen || customSpeedOpen) {
            speedMenuOpen = false;
            customSpeedOpen = false;
            return {};
        }
        if (hasSelection || loopCfg.enabled) {
            hasSelection = false;
            selBarA = selBarB = -1;
            loopCfg.enabled = false;
            TabViewAction act;
            act.kind = TabViewActionKind::SetLoop;
            act.loop = buildLoopSettings(tab);
            act.resetProgress = false;
            return act;
        }
        return {};
    }

    void updateLayoutRects(RECT area) {
        rRoot = area;
        const int W = area.right - area.left;
        const int H = area.bottom - area.top;

        const int tbH = 38;
        const int globalH = std::clamp(H / 4 + 34, 185, 265);
        const int scrollVW = 14;

        rToolbar = {area.left, area.top, area.right, area.top + tbH};
        rGlobal  = {area.left, area.bottom - globalH, area.right, area.bottom};
        rCanvas  = {area.left, rToolbar.bottom, area.right - scrollVW, rGlobal.top};
        rScrollV = {rCanvas.right, rCanvas.top, area.right, rCanvas.bottom};

        // Toolbar controls
        const int by0 = rToolbar.top + 6;
        const int by1 = rToolbar.bottom - 6;
        int x = rToolbar.left + 12;
        rBtnOpen   = {x, by0, x + 88, by1}; x += 94;
        rBtnPlay   = {x, by0, x + 68, by1}; x += 74;
        rBtnStop   = {x, by0, x + 52, by1}; x += 58;
        rBtnFollow = {x, by0, x + 64, by1};

        int rx = rToolbar.right - 12;
        rBtnLayout    = {rx - 62, by0, rx, by1}; rx -= 68;
        rBtnZoomIn    = {rx - 24, by0, rx, by1}; rx -= 26;
        rZoomLabel    = {rx - 42, by0, rx, by1}; rx -= 44;
        rBtnZoomOut   = {rx - 24, by0, rx, by1}; rx -= 32;
        rBtnSpeedDrop = {rx - 20, by0, rx, by1}; rx -= 21;
        rBtnSpeed     = {rx - 108, by0, rx, by1}; rx -= 112;
        rBtnLoop      = {rx - 36, by0, rx, by1};

        // Global view sub-regions
        const int trackColW = std::clamp(W / 4, 240, 310);
        const int hdrH = 22;
        const int footerH = 22;
        const int hScrollH = 12;

        rTrackHdr  = {rGlobal.left, rGlobal.top, rGlobal.left + trackColW, rGlobal.top + hdrH};
        rMasterRow = {rGlobal.left, rGlobal.bottom - footerH, rGlobal.left + trackColW, rGlobal.bottom};
        rTrackList = {rGlobal.left, rTrackHdr.bottom, rGlobal.left + trackColW, rMasterRow.top};

        rGridHdr     = {rTrackHdr.right, rGlobal.top, rGlobal.right, rGlobal.top + hdrH};
        rMarkerRow   = {rTrackHdr.right, rGlobal.bottom - footerH, rGlobal.right, rGlobal.bottom};
        rGridScrollH = {rTrackHdr.right, rMarkerRow.top - hScrollH, rGlobal.right, rMarkerRow.top};
        rGridBody    = {rTrackHdr.right, rGridHdr.bottom, rGlobal.right, rGridScrollH.top};
    }

    // Main paint entry point
    void paint(HDC hdc,
               RECT area,
               const pg::tab::Song* song,
               const pg::tab::CompiledTab* tab,
               const std::wstring& titleW,
               const std::wstring& artistW,
               const std::wstring& fileNameW,
               double nowSec,
               bool playing,
               double liveSpeed,
               int liveLoopPass,
               double masterPeak) {
        const auto frameNow = std::chrono::steady_clock::now();
        float frameDt = 1.0f / 60.0f;
        if (hasLastPaintTime_) {
            frameDt = std::clamp(std::chrono::duration<float>(frameNow - lastPaintTime_).count(), 0.001f, 0.05f);
        }
        lastPaintTime_ = frameNow;
        hasLastPaintTime_ = true;
        ++frameCounter_;

        fonts_.ensure(zoom);
        updateLayoutRects(area);
        ensurePageLayout(tab, song);

        // Auto-follow active bar on sheet & global grid
        int curBarIdx = -1;
        int curMasterBar = -1;
        if (tab && !tab->bars.empty()) {
            curBarIdx = tab->barAtTime(nowSec);
            curMasterBar = tab->bars[static_cast<size_t>(curBarIdx)].master;
            if (autoFollow && (playing || curBarIdx != lastFollowedBar_)) {
                if (playing) {
                    followBarOnSheet(curBarIdx);
                    followMasterOnGrid(curMasterBar);
                }
                lastFollowedBar_ = curBarIdx;
            }
        }

        // Smooth frame-rate-independent auto-follow scroll easing
        if (smoothScrollActive_) {
            const float diff = targetScrollY_ - scrollY;
            if (std::abs(diff) < 0.6f) {
                scrollY = targetScrollY_;
                smoothScrollActive_ = false;
            } else {
                const float alpha = 1.0f - std::exp(-12.0f * frameDt);
                scrollY = std::clamp(scrollY + diff * alpha, 0.0f, maxScrollY);
            }
        }

        // Pass 1 (GDI): Fast desk fill + cached static page BitBlts (avoids re-rasterizing score every frame)
        paintSheetBackgroundAndCachedPages(hdc, song, tab, titleW, artistW, fileNameW);

        // Pass 2 (GDI+): Toolbar, scrollbar, dynamic sheet overlays (selection + active beat + smooth red playhead),
        //                Global View, and any open speed popups
        {
            Gdiplus::Graphics g(hdc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

            paintToolbar(g, tab, titleW, artistW, fileNameW, nowSec, playing, liveSpeed, liveLoopPass, curBarIdx);
            paintSheetDynamicOverlays(g, song, tab, nowSec, playing, curBarIdx);
            paintGlobalView(g, song, tab, curMasterBar, masterPeak);

            if (speedMenuOpen) {
                paintSpeedDropdown(g, liveSpeed);
            } else if (customSpeedOpen) {
                paintCustomSpeedPanel(g, liveSpeed, liveLoopPass);
            }
        }
    }

    TabViewAction onMouseDown(int mx, int my, bool rightBtn, bool shiftDown,
                              const pg::tab::Song* song,
                              const pg::tab::CompiledTab* tab,
                              double /*tabSpeed*/) {
        POINT pt{mx, my};
        auto inR = [&](RECT r) { return PtInRect(&r, pt) != 0; };

        // 1. Handle open Speed Dropdown or Custom Speed Panel first
        if (speedMenuOpen) {
            return handleSpeedMenuClick(mx, my, tab);
        }
        if (customSpeedOpen) {
            return handleCustomPanelMouseDown(mx, my, tab);
        }

        // 2. Toolbar controls
        if (inR(rBtnOpen))   return {TabViewActionKind::OpenDialog};
        if (inR(rBtnPlay))   return {TabViewActionKind::TogglePlay};
        if (inR(rBtnStop))   return {TabViewActionKind::Stop};
        if (inR(rBtnFollow)) { autoFollow = !autoFollow; smoothScrollActive_ = false; return {}; }
        if (inR(rBtnLoop))   return toggleLoop(tab);
        if (inR(rBtnSpeed) || inR(rBtnSpeedDrop)) {
            speedMenuOpen = true;
            customSpeedOpen = false;
            hoverMenuIdx = -1;
            return {};
        }
        if (inR(rBtnZoomOut)) { adjustZoom(-0.10f); return {}; }
        if (inR(rBtnZoomIn))  { adjustZoom(+0.10f); return {}; }
        if (inR(rZoomLabel))  { setZoom(1.0f); return {}; }
        if (inR(rBtnLayout)) {
            twoPageMode = !twoPageMode;
            cachedTab_ = nullptr;
            clearPageCache();
            return {};
        }

        // 3. Vertical scrollbar for sheet canvas
        if (inR(rScrollV) && maxScrollY > 1.0f) {
            smoothScrollActive_ = false;
            const float trackH = static_cast<float>(rScrollV.bottom - rScrollV.top);
            const float viewH = static_cast<float>(rCanvas.bottom - rCanvas.top);
            const float totalH = viewH + maxScrollY;
            const float thumbH = std::max(28.0f, trackH * (viewH / std::max(1.0f, totalH)));
            const float thumbY = static_cast<float>(rScrollV.top) + (scrollY / maxScrollY) * (trackH - thumbH);
            if (my >= thumbY && my <= thumbY + thumbH) {
                draggingScrollV = true;
                dragAnchorOffset = static_cast<float>(my) - thumbY;
            } else {
                const float ratio = std::clamp((static_cast<float>(my - rScrollV.top) - thumbH * 0.5f) / std::max(1.0f, trackH - thumbH), 0.0f, 1.0f);
                scrollY = ratio * maxScrollY;
            }
            return {};
        }

        // 4. Horizontal scrollbar for global grid
        if (inR(rGridScrollH) && song && !song->masterBars.empty()) {
            const float maxGX = maxGridScrollX(song);
            if (maxGX > 1.0f) {
                const float trackW = static_cast<float>(rGridScrollH.right - rGridScrollH.left);
                const float viewW = static_cast<float>(rGridBody.right - rGridBody.left);
                const float totalW = viewW + maxGX;
                const float thumbW = std::max(28.0f, trackW * (viewW / std::max(1.0f, totalW)));
                const float thumbX = static_cast<float>(rGridScrollH.left) + (gridScrollX / maxGX) * (trackW - thumbW);
                if (mx >= thumbX && mx <= thumbX + thumbW) {
                    draggingGridH = true;
                    dragAnchorOffset = static_cast<float>(mx) - thumbX;
                } else {
                    const float ratio = std::clamp((static_cast<float>(mx - rGridScrollH.left) - thumbW * 0.5f) / std::max(1.0f, trackW - thumbW), 0.0f, 1.0f);
                    gridScrollX = ratio * maxGX;
                }
            }
            return {};
        }

        // 5. Click / Drag on sheet canvas -> select range to loop OR seek to beat
        if (inR(rCanvas) && tab && !tab->bars.empty()) {
            if (rightBtn) {
                // Right-click clears selection & disables loop
                return onKeyEscape(tab);
            }
            int hitBar = -1;
            double hitSeekT = 0.0;
            if (hitTestSheetBar(mx, my, tab, hitBar, hitSeekT)) {
                const uint64_t nowMs = GetTickCount64();
                const bool isDoubleClick = (hitBar == lastClickBar_ && (nowMs - lastClickMs_) <= 380);
                lastClickMs_ = nowMs;
                lastClickBar_ = hitBar;

                // Shift+Click extends loop selection from anchor bar
                if (shiftDown && lastAnchorBar_ >= 0 && lastAnchorBar_ < static_cast<int>(tab->bars.size())) {
                    hasSelection = true;
                    selBarA = lastAnchorBar_;
                    selBarB = hitBar;
                    loopCfg.enabled = true;
                    TabViewAction act;
                    act.kind = TabViewActionKind::SetLoop;
                    act.loop = buildLoopSettings(tab);
                    act.resetProgress = loopCfg.progressive;
                    return act;
                }

                // Double-click selects this single bar to loop!
                if (isDoubleClick) {
                    hasSelection = true;
                    selBarA = hitBar;
                    selBarB = hitBar;
                    lastAnchorBar_ = hitBar;
                    loopCfg.enabled = true;
                    TabViewAction act;
                    act.kind = TabViewActionKind::SetLoop;
                    act.loop = buildLoopSettings(tab);
                    act.resetProgress = true;
                    return act;
                }

                // Begin potential click-drag bar selection
                draggingSheetSel = true;
                sheetDragMoved_ = false;
                dragAnchorBar_ = hitBar;
                lastAnchorBar_ = hitBar;
                dragDownX_ = mx;
                dragDownY_ = my;
                pendingClickSeekT_ = hitSeekT;
                return {};
            }
            return {};
        }

        // 6. Click on track list -> switch active playable track
        if (inR(rTrackList) && !tracks_.empty()) {
            const int row = static_cast<int>((static_cast<float>(my - rTrackList.top) + trackScrollY) / kTrackRowH);
            if (row >= 0 && row < static_cast<int>(tracks_.size())) {
                if (tracks_[static_cast<size_t>(row)].playableIdx >= 0) {
                    return {TabViewActionKind::SelectPlayableTrack, 0.0, tracks_[static_cast<size_t>(row)].playableIdx};
                }
            }
            return {};
        }

        // 7. Click / Drag on global measure grid -> seek or drag-select measure range to loop
        if ((inR(rGridBody) || inR(rGridHdr)) && song && !song->masterBars.empty()) {
            if (rightBtn) return onKeyEscape(tab);
            const int col = static_cast<int>((static_cast<float>(mx - rGridBody.left) + gridScrollX) / kGridCellW);
            const int mBar = std::clamp(col, 0, static_cast<int>(song->masterBars.size()) - 1);
            draggingGridSel = true;
            gridDragMoved_ = false;
            dragAnchorMaster_ = mBar;
            dragDownX_ = mx;
            dragDownY_ = my;
            gridClickRow_ = inR(rGridBody) ? static_cast<int>((static_cast<float>(my - rGridBody.top) + trackScrollY) / kTrackRowH) : -1;
            return {};
        }

        return {};
    }

    TabViewAction onMouseMove(int mx, int my, const pg::tab::Song* song, const pg::tab::CompiledTab* tab) {
        if (speedMenuOpen) {
            hoverMenuIdx = hitTestSpeedMenuRow(mx, my);
            return {};
        }
        if (customSpeedOpen && draggingCustomSpeed) {
            fixedSpeed = fixedSpeedFromCustomSlider(mx);
            loopCfg.progressive = false;
            return {TabViewActionKind::SetSpeed, fixedSpeed};
        }
        if (draggingScrollV && maxScrollY > 1.0f) {
            smoothScrollActive_ = false;
            const float trackH = static_cast<float>(rScrollV.bottom - rScrollV.top);
            const float viewH = static_cast<float>(rCanvas.bottom - rCanvas.top);
            const float totalH = viewH + maxScrollY;
            const float thumbH = std::max(28.0f, trackH * (viewH / std::max(1.0f, totalH)));
            const float thumbY = static_cast<float>(my) - dragAnchorOffset;
            const float ratio = std::clamp((thumbY - static_cast<float>(rScrollV.top)) / std::max(1.0f, trackH - thumbH), 0.0f, 1.0f);
            scrollY = ratio * maxScrollY;
            return {};
        }
        if (draggingGridH && song && !song->masterBars.empty()) {
            const float maxGX = maxGridScrollX(song);
            if (maxGX > 1.0f) {
                const float trackW = static_cast<float>(rGridScrollH.right - rGridScrollH.left);
                const float viewW = static_cast<float>(rGridBody.right - rGridBody.left);
                const float totalW = viewW + maxGX;
                const float thumbW = std::max(28.0f, trackW * (viewW / std::max(1.0f, totalW)));
                const float thumbX = static_cast<float>(mx) - dragAnchorOffset;
                const float ratio = std::clamp((thumbX - static_cast<float>(rGridScrollH.left)) / std::max(1.0f, trackW - thumbW), 0.0f, 1.0f);
                gridScrollX = ratio * maxGX;
            }
            return {};
        }
        if (draggingSheetSel && tab && !tab->bars.empty()) {
            // Auto-scroll smoothly if dragging near top/bottom of canvas
            if (my < rCanvas.top + 24) {
                smoothScrollActive_ = false;
                scrollY = std::clamp(scrollY - 12.0f, 0.0f, maxScrollY);
            } else if (my > rCanvas.bottom - 24) {
                smoothScrollActive_ = false;
                scrollY = std::clamp(scrollY + 12.0f, 0.0f, maxScrollY);
            }
            const int hitBar = nearestSheetBar(mx, my);
            if (hitBar >= 0) {
                const int dx = mx - dragDownX_;
                const int dy = my - dragDownY_;
                if (!sheetDragMoved_ && (dx * dx + dy * dy >= 36 || hitBar != dragAnchorBar_)) {
                    sheetDragMoved_ = true;
                }
                if (sheetDragMoved_) {
                    hasSelection = true;
                    selBarA = dragAnchorBar_;
                    selBarB = hitBar;
                }
            }
            return {};
        }
        if (draggingGridSel && song && !song->masterBars.empty() && tab && !tab->bars.empty()) {
            const int col = static_cast<int>((static_cast<float>(mx - rGridBody.left) + gridScrollX) / kGridCellW);
            const int mBar = std::clamp(col, 0, static_cast<int>(song->masterBars.size()) - 1);
            const int dx = mx - dragDownX_;
            if (!gridDragMoved_ && (std::abs(dx) >= 6 || mBar != dragAnchorMaster_)) {
                gridDragMoved_ = true;
            }
            if (gridDragMoved_) {
                const int mMin = std::min(dragAnchorMaster_, mBar);
                const int mMax = std::max(dragAnchorMaster_, mBar);
                const int bA = firstBarIdxForMaster(tab, mMin);
                const int bB = lastBarIdxForMaster(tab, mMax, bA);
                if (bA >= 0 && bB >= bA) {
                    hasSelection = true;
                    selBarA = bA;
                    selBarB = bB;
                }
            }
            return {};
        }
        return {};
    }

    TabViewAction onMouseUp(const pg::tab::Song* song, const pg::tab::CompiledTab* tab) {
        TabViewAction act{};
        if (draggingSheetSel) {
            draggingSheetSel = false;
            if (sheetDragMoved_ && hasSelection && tab && !tab->bars.empty()) {
                loopCfg.enabled = true;
                act.kind = TabViewActionKind::SetLoop;
                act.loop = buildLoopSettings(tab);
                act.resetProgress = true;
            } else if (tab && !tab->bars.empty()) {
                // Plain click -> seek to beat
                act.kind = TabViewActionKind::SeekTime;
                act.value = pendingClickSeekT_;
            }
            sheetDragMoved_ = false;
        }
        if (draggingGridSel) {
            draggingGridSel = false;
            if (gridDragMoved_ && hasSelection && tab && !tab->bars.empty()) {
                loopCfg.enabled = true;
                act.kind = TabViewActionKind::SetLoop;
                act.loop = buildLoopSettings(tab);
                act.resetProgress = true;
            } else if (song && !song->masterBars.empty()) {
                const int mBar = dragAnchorMaster_;
                if (gridClickRow_ >= 0 && gridClickRow_ < static_cast<int>(tracks_.size())) {
                    const auto& trInfo = tracks_[static_cast<size_t>(gridClickRow_)];
                    if (trInfo.playableIdx >= 0 && tab && trInfo.songTrackIdx != tab->trackIndex) {
                        act.kind = TabViewActionKind::SelectTrackAndSeekMaster;
                        act.index = trInfo.playableIdx;
                        act.masterBar = mBar;
                        gridDragMoved_ = false;
                        return act;
                    }
                }
                if (tab) {
                    act.kind = TabViewActionKind::SeekTime;
                    act.value = timeForMasterBar(tab, mBar);
                }
            }
            gridDragMoved_ = false;
        }
        draggingScrollV = false;
        draggingGridH = false;
        draggingCustomSpeed = false;
        return act;
    }

    void onMouseWheel(int mx, int my, int wheelDelta, bool shiftDown, bool ctrlDown, const pg::tab::Song* song) {
        if (speedMenuOpen || customSpeedOpen) return;
        POINT pt{mx, my};
        const float steps = static_cast<float>(wheelDelta) / 120.0f;
        if (ctrlDown && (PtInRect(&rCanvas, pt) || PtInRect(&rScrollV, pt))) {
            adjustZoom(steps * 0.10f);
            return;
        }
        if (PtInRect(&rCanvas, pt) || PtInRect(&rScrollV, pt)) {
            smoothScrollActive_ = false;
            scrollY = std::clamp(scrollY - steps * 88.0f, 0.0f, maxScrollY);
        } else if (PtInRect(&rTrackList, pt)) {
            const float maxTY = maxTrackScrollY();
            trackScrollY = std::clamp(trackScrollY - steps * kTrackRowH * 2.0f, 0.0f, maxTY);
        } else if (PtInRect(&rGridBody, pt) || PtInRect(&rGridHdr, pt) || PtInRect(&rMarkerRow, pt)) {
            if (shiftDown) {
                const float maxGX = maxGridScrollX(song);
                gridScrollX = std::clamp(gridScrollX - steps * kGridCellW * 4.0f, 0.0f, maxGX);
            } else {
                const float maxTY = maxTrackScrollY();
                if (maxTY > 1.0f) {
                    trackScrollY = std::clamp(trackScrollY - steps * kTrackRowH * 2.0f, 0.0f, maxTY);
                } else {
                    const float maxGX = maxGridScrollX(song);
                    gridScrollX = std::clamp(gridScrollX - steps * kGridCellW * 4.0f, 0.0f, maxGX);
                }
            }
        }
    }

    static double timeForMasterBar(const pg::tab::CompiledTab* tab, int masterBar) {
        if (!tab || tab->bars.empty()) return 0.0;
        for (const auto& b : tab->bars) {
            if (b.master == masterBar) return b.t0;
        }
        for (const auto& b : tab->bars) {
            if (b.master >= masterBar) return b.t0;
        }
        return tab->bars.back().t0;
    }

private:
    static constexpr float kTrackRowH = 22.0f;
    static constexpr float kGridCellW = 16.0f;
    static constexpr double kSpeedMin = 0.25;
    static constexpr double kSpeedMax = 1.50;
    static constexpr int kNumSpeedPresets = 9;
    static constexpr double kSpeedPresets[kNumSpeedPresets] = {0.25, 0.50, 0.60, 0.70, 0.80, 0.90, 1.00, 1.10, 1.25};
    static constexpr int kNumStepChoices = 8;
    static constexpr double kStepChoices[kNumStepChoices] = {0.01, 0.02, 0.03, 0.05, 0.10, 0.15, 0.20, 0.25};

    struct CachedPageBitmap {
        int pageIdx = -1;
        int w = 0, h = 0;
        HDC dc = nullptr;
        HBITMAP bmp = nullptr;
        HGDIOBJ oldBmp = nullptr;
        uint64_t usedFrame = 0;
    };

    TabViewFonts fonts_;
    std::vector<TrackRowInfo> tracks_;

    // Cached page layout & offscreen bitmaps
    const pg::tab::CompiledTab* cachedTab_ = nullptr;
    int cachedCanvasW_ = 0;
    bool cachedTwoPage_ = true;
    float cachedZoom_ = 1.0f;
    std::vector<LayoutPage> pages_;
    std::vector<LayoutSystem> systems_;
    std::vector<LayoutBar> layoutBars_;
    std::vector<int> barToLayoutIdx_;
    std::vector<CachedPageBitmap> pageCache_;
    uint64_t frameCounter_ = 0;

    // Smooth auto-follow scroll
    int lastFollowedBar_ = -1;
    float targetScrollY_ = 0.0f;
    bool smoothScrollActive_ = false;
    std::chrono::steady_clock::time_point lastPaintTime_{};
    bool hasLastPaintTime_ = false;

    // Sheet & Grid drag-selection internals
    bool sheetDragMoved_ = false;
    int dragAnchorBar_ = -1;
    int lastAnchorBar_ = -1;
    int dragDownX_ = 0, dragDownY_ = 0;
    double pendingClickSeekT_ = 0.0;
    uint64_t lastClickMs_ = 0;
    int lastClickBar_ = -1;

    bool gridDragMoved_ = false;
    int dragAnchorMaster_ = 0;
    int gridClickRow_ = -1;

    // Cached popup rects for hit-testing
    RECT rSpeedMenu_{};
    RECT rCustomPanel_{};
    RECT rCustomSlider_{};

    void clearPageCache() {
        for (auto& c : pageCache_) {
            if (c.bmp && c.dc) {
                SelectObject(c.dc, c.oldBmp);
                DeleteObject(c.bmp);
            }
            if (c.dc) DeleteDC(c.dc);
        }
        pageCache_.clear();
    }

    static std::wstring widenStr(const std::string& s, bool legacy) {
        if (s.empty()) return {};
        const UINT cp = legacy ? CP_ACP : CP_UTF8;
        const int n = MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring w(static_cast<size_t>(std::max(0, n)), L'\0');
        if (n > 0) MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }

    static std::wstring fmtTimeW(double sec) {
        const int t = static_cast<int>(std::max(0.0, sec));
        wchar_t buf[32];
        std::swprintf(buf, 32, L"%d:%02d", t / 60, t % 60);
        return buf;
    }

    static std::wstring inferKindTag(const pg::tab::Track& tr) {
        if (tr.percussion) return L"DRM";
        std::string lo = tr.name;
        for (auto& c : lo) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (lo.find("bass") != std::string::npos || tr.stringCount() == 4 || tr.stringCount() == 5) {
            if (lo.find("guit") == std::string::npos && tr.stringCount() <= 5) return L"BAS";
        }
        if (lo.find("vocal") != std::string::npos || lo.find("voice") != std::string::npos || lo.find("vox") != std::string::npos) return L"VOX";
        if (lo.find("piano") != std::string::npos || lo.find("organ") != std::string::npos ||
            lo.find("synth") != std::string::npos || lo.find("key") != std::string::npos ||
            lo.find("hammond") != std::string::npos || lo.find("roland") != std::string::npos) return L"KEY";
        if (lo.find("drum") != std::string::npos || lo.find("perc") != std::string::npos || lo.find("tambour") != std::string::npos) return L"DRM";
        return L"GTR";
    }

    static int firstBarIdxForMaster(const pg::tab::CompiledTab* tab, int masterBar) {
        if (!tab || tab->bars.empty()) return -1;
        for (int i = 0; i < static_cast<int>(tab->bars.size()); ++i) {
            if (tab->bars[static_cast<size_t>(i)].master == masterBar) return i;
        }
        for (int i = 0; i < static_cast<int>(tab->bars.size()); ++i) {
            if (tab->bars[static_cast<size_t>(i)].master >= masterBar) return i;
        }
        return static_cast<int>(tab->bars.size()) - 1;
    }

    static int lastBarIdxForMaster(const pg::tab::CompiledTab* tab, int masterBar, int minIdx) {
        if (!tab || tab->bars.empty()) return -1;
        const int start = std::max(0, minIdx);
        for (int i = start; i < static_cast<int>(tab->bars.size()); ++i) {
            if (tab->bars[static_cast<size_t>(i)].master == masterBar) return i;
        }
        for (int i = start; i < static_cast<int>(tab->bars.size()); ++i) {
            if (tab->bars[static_cast<size_t>(i)].master >= masterBar) return i;
        }
        return static_cast<int>(tab->bars.size()) - 1;
    }

    float maxTrackScrollY() const {
        const float total = static_cast<float>(tracks_.size()) * kTrackRowH;
        const float view = static_cast<float>(rTrackList.bottom - rTrackList.top);
        return std::max(0.0f, total - view);
    }

    float maxGridScrollX(const pg::tab::Song* song) const {
        if (!song) return 0.0f;
        const float total = static_cast<float>(song->masterBars.size()) * kGridCellW + 24.0f;
        const float view = static_cast<float>(rGridBody.right - rGridBody.left);
        return std::max(0.0f, total - view);
    }

    void followBarOnSheet(int barIdx) {
        if (barIdx < 0 || barIdx >= static_cast<int>(barToLayoutIdx_.size())) return;
        const int li = barToLayoutIdx_[static_cast<size_t>(barIdx)];
        if (li < 0 || li >= static_cast<int>(layoutBars_.size())) return;
        const auto& lb = layoutBars_[static_cast<size_t>(li)];
        const auto& pg = pages_[static_cast<size_t>(lb.pageIdx)];
        const auto& sys = systems_[static_cast<size_t>(lb.sysIdx)];
        const float absY0 = pg.y + sys.yTop;
        const float absY1 = absY0 + sys.height;
        const float viewH = static_cast<float>(rCanvas.bottom - rCanvas.top);
        if (absY0 < scrollY + 24.0f || absY1 > scrollY + viewH - 24.0f) {
            targetScrollY_ = std::clamp(absY0 - viewH * 0.22f, 0.0f, maxScrollY);
            smoothScrollActive_ = true;
        }
    }

    void followMasterOnGrid(int masterBar) {
        if (masterBar < 0) return;
        const float x0 = static_cast<float>(masterBar) * kGridCellW;
        const float viewW = static_cast<float>(rGridBody.right - rGridBody.left);
        if (x0 < gridScrollX + 32.0f || x0 + kGridCellW > gridScrollX + viewW - 48.0f) {
            gridScrollX = std::max(0.0f, x0 - viewW * 0.35f);
        }
    }

    // Hit-test exact bar + closest beat on sheet canvas
    bool hitTestSheetBar(int mx, int my, const pg::tab::CompiledTab* tab, int& outBarIdx, double& outSeekT) const {
        const float cx = static_cast<float>(mx - rCanvas.left);
        const float cy = static_cast<float>(my - rCanvas.top) + scrollY;
        for (const auto& pg : pages_) {
            if (cx < pg.x || cx > pg.x + pg.w || cy < pg.y || cy > pg.y + pg.h) continue;
            const float px = cx - pg.x;
            const float py = cy - pg.y;
            for (int si = 0; si < pg.nSys; ++si) {
                const auto& sys = systems_[static_cast<size_t>(pg.firstSys + si)];
                if (py < sys.yTop - 8.0f || py > sys.yTop + sys.height + 8.0f) continue;
                for (int bi = 0; bi < sys.nBars; ++bi) {
                    const auto& lb = layoutBars_[static_cast<size_t>(sys.firstBar + bi)];
                    if (px >= lb.x0 && px <= lb.x1) {
                        outBarIdx = lb.barIdx;
                        const auto& db = tab->bars[static_cast<size_t>(lb.barIdx)];
                        outSeekT = db.t0;
                        if (db.nBeats > 0 && static_cast<int>(lb.beatX.size()) == db.nBeats) {
                            int bestK = 0;
                            float bestDist = 1e9f;
                            for (int k = 0; k < db.nBeats; ++k) {
                                const float d = std::abs(lb.beatX[static_cast<size_t>(k)] - px);
                                if (d < bestDist) { bestDist = d; bestK = k; }
                            }
                            outSeekT = tab->beats[static_cast<size_t>(db.firstBeat + bestK)].t0;
                        }
                        return true;
                    }
                }
            }
        }
        return false;
    }

    // Nearest bar during click-drag (works smoothly even when cursor strays slightly into margins/gaps)
    int nearestSheetBar(int mx, int my) const {
        const float cx = static_cast<float>(mx - rCanvas.left);
        const float cy = static_cast<float>(my - rCanvas.top) + scrollY;
        int bestBar = -1;
        float bestScore = 1e18f;
        for (const auto& pg : pages_) {
            for (int si = 0; si < pg.nSys; ++si) {
                const auto& sys = systems_[static_cast<size_t>(pg.firstSys + si)];
                const float sy0 = pg.y + sys.yTop;
                const float sy1 = sy0 + sys.height;
                const float dy = (cy < sy0) ? (sy0 - cy) : ((cy > sy1) ? (cy - sy1) : 0.0f);
                for (int bi = 0; bi < sys.nBars; ++bi) {
                    const auto& lb = layoutBars_[static_cast<size_t>(sys.firstBar + bi)];
                    const float bx0 = pg.x + lb.x0;
                    const float bx1 = pg.x + lb.x1;
                    const float dx = (cx < bx0) ? (bx0 - cx) : ((cx > bx1) ? (cx - bx1) : 0.0f);
                    const float score = dy * dy * 4.0f + dx * dx;
                    if (score < bestScore) {
                        bestScore = score;
                        bestBar = lb.barIdx;
                    }
                }
            }
        }
        return bestBar;
    }

    // Piecewise-linear playhead X (page-local) through every beat's exact X position
    float playheadXInBar(const LayoutBar& lb, const pg::tab::CompiledTab* tab, double curTick) const {
        const float z = std::clamp(zoom, 0.65f, 2.00f);
        const auto& db = tab->bars[static_cast<size_t>(lb.barIdx)];
        const double barTicks = std::max(1.0, db.tick1 - db.tick0);
        const float endX = std::max(lb.innerX1, lb.x1 - 4.0f * z);
        const int nb = db.nBeats;
        if (nb <= 0 || static_cast<int>(lb.beatX.size()) != nb) {
            const double u = std::clamp((curTick - db.tick0) / barTicks, 0.0, 1.0);
            return lb.innerX0 + static_cast<float>(u) * std::max(4.0f, endX - lb.innerX0);
        }

        const auto& firstBt = tab->beats[static_cast<size_t>(db.firstBeat)];
        if (curTick <= firstBt.tick) {
            const double lead = firstBt.tick - db.tick0;
            if (lead > 1.0) {
                const double u = std::clamp((curTick - db.tick0) / lead, 0.0, 1.0);
                return lb.innerX0 + static_cast<float>(u) * (lb.beatX[0] - lb.innerX0);
            }
            return lb.beatX[0];
        }

        for (int k = 0; k < nb - 1; ++k) {
            const auto& bt0 = tab->beats[static_cast<size_t>(db.firstBeat + k)];
            const auto& bt1 = tab->beats[static_cast<size_t>(db.firstBeat + k + 1)];
            if (curTick < bt1.tick) {
                const double span = bt1.tick - bt0.tick;
                const double u = (span > 1e-6) ? std::clamp((curTick - bt0.tick) / span, 0.0, 1.0) : 0.0;
                return lb.beatX[static_cast<size_t>(k)] +
                       static_cast<float>(u) * (lb.beatX[static_cast<size_t>(k + 1)] - lb.beatX[static_cast<size_t>(k)]);
            }
        }

        const auto& lastBt = tab->beats[static_cast<size_t>(db.firstBeat + nb - 1)];
        const double tail = std::max(1.0, db.tick1 - lastBt.tick);
        const double u = std::clamp((curTick - lastBt.tick) / tail, 0.0, 1.0);
        return lb.beatX[static_cast<size_t>(nb - 1)] +
               static_cast<float>(u) * (endX - lb.beatX[static_cast<size_t>(nb - 1)]);
    }

    // ---- Page & System Layout Engine ----
    void ensurePageLayout(const pg::tab::CompiledTab* tab, const pg::tab::Song* /*song*/) {
        const int cw = rCanvas.right - rCanvas.left;
        const bool wantTwo = twoPageMode && (cw >= 920);
        if (tab == cachedTab_ && cw == cachedCanvasW_ && wantTwo == cachedTwoPage_ &&
            std::abs(zoom - cachedZoom_) < 0.001f) return;

        cachedTab_ = tab;
        cachedCanvasW_ = cw;
        cachedTwoPage_ = wantTwo;
        cachedZoom_ = zoom;
        clearPageCache();
        pages_.clear();
        systems_.clear();
        layoutBars_.clear();
        barToLayoutIdx_.clear();
        maxScrollY = 0.0f;

        if (!tab || tab->bars.empty() || cw < 200) return;

        const float z = std::clamp(zoom, 0.65f, 2.00f);
        const int cols = wantTwo ? 2 : 1;
        const float outerPad = 18.0f;
        const float pageGap = 16.0f;
        const float pageW = wantTwo
            ? std::min(760.0f, (static_cast<float>(cw) - outerPad * 2.0f - pageGap) * 0.5f)
            : std::min(1040.0f, static_cast<float>(cw) - outerPad * 2.0f);
        const float pageH = std::max(560.0f, pageW * 1.28f);
        const float totalRowW = cols * pageW + (cols - 1) * pageGap;
        const float startX = std::max(outerPad, (static_cast<float>(cw) - totalRowW) * 0.5f);

        const float marginX = 24.0f * std::min(1.25f, z);
        const float marginTop = 24.0f;
        const float marginBot = 28.0f;
        const float innerW = std::max(140.0f, pageW - marginX * 2.0f);

        const int rows = std::clamp(tab->stringRows, 4, 8);
        const float stdLineGap = 6.0f * z;
        const float tabLineGap = 10.6f * z;
        const float topMarkerPad = 36.0f * z;
        const float staffToTabGap = 34.0f * z;
        const float sysBotPad = 14.0f * z;
        const float sysH = topMarkerPad + 4.0f * stdLineGap + staffToTabGap + static_cast<float>(rows - 1) * tabLineGap + sysBotPad;
        const float sysGap = 16.0f * z;

        // 1. Pack bars into systems
        struct TempSys { int firstBar = 0; int nBars = 0; std::vector<float> widths; };
        std::vector<TempSys> tempSystems;

        const int nTotalBars = static_cast<int>(tab->bars.size());
        int bi = 0;
        const float clefReserve = 30.0f * z;
        const float avail = std::max(110.0f, innerW - clefReserve);
        while (bi < nTotalBars) {
            TempSys ts;
            ts.firstBar = bi;
            float used = 0.0f;
            while (bi < nTotalBars) {
                const auto& b = tab->bars[static_cast<size_t>(bi)];
                float est = (64.0f + static_cast<float>(b.nBeats) * 16.5f) * z;
                if (b.showSig) est += 16.0f * z;
                if (b.repeatStart || b.repeatCount > 0) est += 12.0f * z;
                est = std::clamp(est, 92.0f * z, avail);
                if (ts.nBars > 0 && used + est > avail) break;
                if (ts.nBars >= 5) break;
                ts.widths.push_back(est);
                used += est;
                ++ts.nBars;
                ++bi;
            }
            const bool isLast = (bi >= nTotalBars);
            if (!isLast || used > avail * 0.52f) {
                const float scale = avail / std::max(1.0f, used);
                for (float& w : ts.widths) w *= scale;
            }
            tempSystems.push_back(std::move(ts));
        }

        // 2. Paginate systems into pages + precompute beatX per bar
        barToLayoutIdx_.assign(static_cast<size_t>(nTotalBars), -1);
        int sysCursor = 0;
        int pageIdx = 0;
        while (sysCursor < static_cast<int>(tempSystems.size())) {
            LayoutPage lp;
            lp.pageIdx = pageIdx;
            const int col = pageIdx % cols;
            const int row = pageIdx / cols;
            lp.x = std::floor(startX + col * (pageW + pageGap));
            lp.y = std::floor(outerPad + row * (pageH + pageGap));
            lp.w = std::ceil(pageW);
            lp.h = std::ceil(pageH);
            lp.firstSys = static_cast<int>(systems_.size());

            float y = (pageIdx == 0) ? (marginTop + 46.0f * z) : marginTop;
            while (sysCursor < static_cast<int>(tempSystems.size())) {
                if (lp.nSys > 0 && y + sysH > pageH - marginBot) break;
                const auto& ts = tempSystems[static_cast<size_t>(sysCursor)];
                LayoutSystem ls;
                ls.pageIdx = pageIdx;
                ls.yTop = y;
                ls.height = sysH;
                ls.firstBar = static_cast<int>(layoutBars_.size());
                ls.nBars = ts.nBars;

                float bx = marginX;
                const float clefW = clefReserve;
                for (int k = 0; k < ts.nBars; ++k) {
                    const int bIdx = ts.firstBar + k;
                    LayoutBar lb;
                    lb.barIdx = bIdx;
                    lb.pageIdx = pageIdx;
                    lb.sysIdx = static_cast<int>(systems_.size());
                    lb.firstInSys = (k == 0);
                    lb.x0 = bx;
                    const float segW = ts.widths[static_cast<size_t>(k)] + (k == 0 ? clefW : 0.0f);
                    lb.x1 = bx + segW;
                    const auto& db = tab->bars[static_cast<size_t>(bIdx)];
                    float padL = (k == 0 ? clefW + 10.0f * z : 12.0f * z);
                    if (db.showSig) padL += 15.0f * z;
                    if (db.repeatStart) padL += 9.0f * z;
                    float padR = (db.repeatCount > 0 ? 15.0f : 12.0f) * z;
                    lb.innerX0 = lb.x0 + padL;
                    lb.innerX1 = std::max(lb.innerX0 + 8.0f, lb.x1 - padR);

                    // Precompute beat X positions once (page-local)
                    const int nb = db.nBeats;
                    if (nb > 0) {
                        lb.beatX.resize(static_cast<size_t>(nb), lb.innerX0);
                        const double barTicks = std::max(1.0, db.tick1 - db.tick0);
                        const float spanW = std::max(8.0f, lb.innerX1 - lb.innerX0);
                        for (int bk = 0; bk < nb; ++bk) {
                            const auto& bt = tab->beats[static_cast<size_t>(db.firstBeat + bk)];
                            const double u = std::clamp((bt.tick - db.tick0) / barTicks, 0.0, 0.96);
                            lb.beatX[static_cast<size_t>(bk)] = lb.innerX0 + static_cast<float>(u) * spanW;
                        }
                        const float minGap = std::min(16.5f * z, spanW / std::max(1, nb));
                        for (int bk = 1; bk < nb; ++bk) {
                            if (lb.beatX[static_cast<size_t>(bk)] < lb.beatX[static_cast<size_t>(bk - 1)] + minGap) {
                                lb.beatX[static_cast<size_t>(bk)] = lb.beatX[static_cast<size_t>(bk - 1)] + minGap;
                            }
                        }
                        if (lb.beatX.back() > lb.innerX1) {
                            const float s = spanW / std::max(1.0f, lb.beatX.back() - lb.innerX0);
                            for (float& x : lb.beatX) x = lb.innerX0 + (x - lb.innerX0) * s;
                        }
                    }

                    barToLayoutIdx_[static_cast<size_t>(bIdx)] = static_cast<int>(layoutBars_.size());
                    layoutBars_.push_back(std::move(lb));
                    bx += segW;
                }
                systems_.push_back(ls);
                ++lp.nSys;
                ++sysCursor;
                y += sysH + sysGap;
            }
            pages_.push_back(lp);
            ++pageIdx;
        }

        if (!pages_.empty()) {
            const float totalH = pages_.back().y + pages_.back().h + outerPad;
            const float viewH = static_cast<float>(rCanvas.bottom - rCanvas.top);
            maxScrollY = std::max(0.0f, totalH - viewH);
            scrollY = std::clamp(scrollY, 0.0f, maxScrollY);
        }
    }

    // ---- Drawing Helpers ----
    static void fillRect(Gdiplus::Graphics& g, const Gdiplus::Brush& br, RECT r) {
        g.FillRectangle(&br, Gdiplus::Rect(r.left, r.top, r.right - r.left, r.bottom - r.top));
    }

    static void fillRoundRect(Gdiplus::Graphics& g, RECT r, float rad,
                              const Gdiplus::Color& fill, const Gdiplus::Color& border) {
        const float x = static_cast<float>(r.left);
        const float y = static_cast<float>(r.top);
        const float w = static_cast<float>(r.right - r.left);
        const float h = static_cast<float>(r.bottom - r.top);
        const float d = std::min(rad * 2.0f, std::min(w, h));
        Gdiplus::GraphicsPath path;
        path.AddArc(x, y, d, d, 180, 90);
        path.AddArc(x + w - d, y, d, d, 270, 90);
        path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
        path.AddArc(x, y + h - d, d, d, 90, 90);
        path.CloseFigure();
        Gdiplus::SolidBrush br(fill);
        Gdiplus::Pen pen(border, 1.0f);
        g.FillPath(&br, &path);
        g.DrawPath(&pen, &path);
    }

    static void drawCenteredText(Gdiplus::Graphics& g, RECT r, const std::wstring& txt,
                                 Gdiplus::Font* font, const Gdiplus::Color& col) {
        Gdiplus::StringFormat fmt;
        fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
        fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        Gdiplus::SolidBrush br(col);
        Gdiplus::RectF rf(static_cast<float>(r.left), static_cast<float>(r.top),
                          static_cast<float>(r.right - r.left), static_cast<float>(r.bottom - r.top));
        g.DrawString(txt.c_str(), -1, font, rf, &fmt, &br);
    }

    static void drawLeftText(Gdiplus::Graphics& g, RECT r, const std::wstring& txt,
                             Gdiplus::Font* font, const Gdiplus::Color& col) {
        Gdiplus::StringFormat fmt;
        fmt.SetAlignment(Gdiplus::StringAlignmentNear);
        fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        Gdiplus::SolidBrush br(col);
        Gdiplus::RectF rf(static_cast<float>(r.left), static_cast<float>(r.top),
                          static_cast<float>(r.right - r.left), static_cast<float>(r.bottom - r.top));
        g.DrawString(txt.c_str(), -1, font, rf, &fmt, &br);
    }

    static void drawLoopIcon(Gdiplus::Graphics& g, RECT r, const Gdiplus::Color& col) {
        const float cx = 0.5f * static_cast<float>(r.left + r.right);
        const float cy = 0.5f * static_cast<float>(r.top + r.bottom);
        const float w = 14.0f, h = 9.0f;
        Gdiplus::Pen pen(col, 1.7f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        // Rounded loop body
        Gdiplus::GraphicsPath p;
        p.AddArc(cx + w * 0.5f - h, cy - h * 0.5f, h, h, 270, 180);
        p.AddLine(cx + w * 0.5f - h * 0.5f, cy + h * 0.5f, cx - w * 0.5f + h * 0.5f, cy + h * 0.5f);
        p.AddArc(cx - w * 0.5f, cy - h * 0.5f, h, h, 90, 180);
        p.AddLine(cx - w * 0.5f + h * 0.5f, cy - h * 0.5f, cx + 1.0f, cy - h * 0.5f);
        g.DrawPath(&pen, &p);
        // Arrowhead pointing right on top
        Gdiplus::PointF tri[3] = {
            {cx + 3.5f, cy - h * 0.5f},
            {cx - 0.5f, cy - h * 0.5f - 3.2f},
            {cx - 0.5f, cy - h * 0.5f + 3.2f}
        };
        Gdiplus::SolidBrush br(col);
        g.FillPolygon(&br, tri, 3);
    }

    static void drawNoteIcon(Gdiplus::Graphics& g, float x, float cy, const Gdiplus::Color& col) {
        Gdiplus::SolidBrush br(col);
        Gdiplus::Pen pen(col, 1.5f);
        g.FillEllipse(&br, x - 3.2f, cy + 1.0f, 6.4f, 4.6f);
        g.DrawLine(&pen, x + 2.6f, cy + 2.8f, x + 2.6f, cy - 6.5f);
        g.DrawLine(&pen, x + 2.6f, cy - 6.5f, x + 6.5f, cy - 4.2f);
    }

    static void drawUpDownChevron(Gdiplus::Graphics& g, RECT r, const Gdiplus::Color& col) {
        const float cx = 0.5f * static_cast<float>(r.left + r.right);
        const float cy = 0.5f * static_cast<float>(r.top + r.bottom);
        Gdiplus::Pen pen(col, 1.5f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        g.DrawLine(&pen, cx - 3.2f, cy - 1.5f, cx, cy - 4.5f);
        g.DrawLine(&pen, cx, cy - 4.5f, cx + 3.2f, cy - 1.5f);
        g.DrawLine(&pen, cx - 3.2f, cy + 1.5f, cx, cy + 4.5f);
        g.DrawLine(&pen, cx, cy + 4.5f, cx + 3.2f, cy + 1.5f);
    }

    static int diatonicStepFromMidi(int midi, bool& isSharp) {
        const int written = midi + 12;
        const int oct = (written / 12) - 1;
        const int pc = ((written % 12) + 12) % 12;
        static constexpr int kDia[12]   = {0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6};
        static constexpr bool kSharp[12] = {false, true, false, true, false, false, true, false, true, false, true, false};
        isSharp = kSharp[pc];
        return oct * 7 + kDia[pc];
    }

    static void drawTrebleClef(Gdiplus::Graphics& g, float cx, float staffTopY, float lineGap) {
        const float h = lineGap * 4.0f;
        const float gLineY = staffTopY + lineGap * 3.0f;
        Gdiplus::Pen pen(Gdiplus::Color(255, 28, 30, 35), 1.45f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        g.DrawLine(&pen, cx + 0.5f, staffTopY - lineGap * 1.0f, cx - 1.2f, staffTopY + h + lineGap * 1.15f);
        Gdiplus::SolidBrush dotBr(Gdiplus::Color(255, 28, 30, 35));
        g.FillEllipse(&dotBr, cx - 4.2f, staffTopY + h + lineGap * 0.7f, 3.4f, 3.4f);
        g.DrawBezier(&pen, cx + 0.5f, staffTopY - lineGap * 1.0f,
                     cx + 5.5f, staffTopY - lineGap * 0.6f,
                     cx + 4.5f, staffTopY + lineGap * 1.2f,
                     cx - 3.5f, staffTopY + lineGap * 2.2f);
        g.DrawBezier(&pen, cx - 3.5f, staffTopY + lineGap * 2.2f,
                     cx - 7.0f, staffTopY + lineGap * 3.6f,
                     cx + 5.0f, staffTopY + lineGap * 4.3f,
                     cx + 4.8f, gLineY - 0.5f);
        g.DrawBezier(&pen, cx + 4.8f, gLineY - 0.5f,
                     cx + 4.5f, gLineY - lineGap * 0.9f,
                     cx - 2.0f, gLineY - lineGap * 0.6f,
                     cx - 0.8f, gLineY + lineGap * 0.35f);
    }

    static void drawSlurArc(Gdiplus::Graphics& g, float x1, float x2, float y, bool above,
                            float arcH, float thick, const Gdiplus::Color& col) {
        const float dx = x2 - x1;
        if (dx < 3.0f) return;
        const float dir = above ? -1.0f : 1.0f;
        const float h = dir * arcH;
        const float hi = dir * std::max(1.0f, arcH - thick);
        Gdiplus::GraphicsPath path;
        path.AddBezier(x1, y, x1 + dx * 0.25f, y + h, x2 - dx * 0.25f, y + h, x2, y);
        path.AddBezier(x2, y, x2 - dx * 0.25f, y + hi, x1 + dx * 0.25f, y + hi, x1, y);
        path.CloseFigure();
        Gdiplus::SolidBrush br(col);
        g.FillPath(&br, &path);
    }

    static void drawVibratoWave(Gdiplus::Graphics& g, float x1, float x2, float y, bool wide, const Gdiplus::Color& col) {
        const float span = x2 - x1;
        if (span < 5.0f) return;
        const float step = wide ? 3.8f : 3.0f;
        const float amp = wide ? 2.2f : 1.5f;
        const int n = std::clamp(static_cast<int>(span / step) + 1, 3, 128);
        std::vector<Gdiplus::PointF> pts;
        pts.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            const float px = x1 + static_cast<float>(i) * (span / static_cast<float>(n - 1));
            const float py = y + ((i & 1) ? -amp : amp);
            pts.push_back(Gdiplus::PointF(px, py));
        }
        Gdiplus::Pen pen(col, wide ? 1.4f : 1.1f);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        g.DrawLines(&pen, pts.data(), n);
    }

    // ---- Static Page Bitmap Caching ----
    CachedPageBitmap& ensurePageBitmap(HDC refDc,
                                       const LayoutPage& pg,
                                       const pg::tab::Song* song,
                                       const pg::tab::CompiledTab* tab,
                                       const std::wstring& titleW,
                                       const std::wstring& artistW,
                                       const std::wstring& fileNameW) {
        const int pw = std::max(1, static_cast<int>(std::ceil(pg.w)));
        const int ph = std::max(1, static_cast<int>(std::ceil(pg.h)));
        for (auto& c : pageCache_) {
            if (c.pageIdx == pg.pageIdx && c.w == pw && c.h == ph) {
                c.usedFrame = frameCounter_;
                return c;
            }
        }

        // Evict least-recently-used page if cache exceeds 8 pages
        constexpr size_t kMaxCachedPages = 8;
        CachedPageBitmap* slot = nullptr;
        if (pageCache_.size() < kMaxCachedPages) {
            pageCache_.emplace_back();
            slot = &pageCache_.back();
        } else {
            slot = &pageCache_.front();
            for (auto& c : pageCache_) {
                if (c.usedFrame < slot->usedFrame) slot = &c;
            }
        }

        if (!slot->dc) slot->dc = CreateCompatibleDC(refDc);
        if (!slot->bmp || slot->w != pw || slot->h != ph) {
            if (slot->bmp) {
                SelectObject(slot->dc, slot->oldBmp);
                DeleteObject(slot->bmp);
            }
            slot->bmp = CreateCompatibleBitmap(refDc, pw, ph);
            slot->oldBmp = SelectObject(slot->dc, slot->bmp);
            slot->w = pw;
            slot->h = ph;
        }
        slot->pageIdx = pg.pageIdx;
        slot->usedFrame = frameCounter_;

        // Render static score sheet into offscreen bitmap at page-local origin (0, 0)
        Gdiplus::Graphics g(slot->dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        Gdiplus::SolidBrush paperBr(Gdiplus::Color(255, 252, 252, 252));
        Gdiplus::Pen paperBd(Gdiplus::Color(255, 185, 188, 196), 1.0f);
        g.FillRectangle(&paperBr, 0.0f, 0.0f, static_cast<float>(pw), static_cast<float>(ph));
        g.DrawRectangle(&paperBd, 0.5f, 0.5f, static_cast<float>(pw - 1), static_cast<float>(ph - 1));

        // Page 1 title header
        if (pg.pageIdx == 0) {
            const float z = std::clamp(zoom, 0.65f, 2.00f);
            RECT rTitle = {24, static_cast<int>(10.0f * z), pw - 24, static_cast<int>(34.0f * z)};
            drawCenteredText(g, rTitle, titleW.empty() ? fileNameW : titleW,
                             fonts_.pageTitle.get(), Gdiplus::Color(255, 22, 24, 28));
            std::wstring sub = artistW;
            if (!tab->trackName.empty()) {
                std::wstring tn = widenStr(tab->trackName, tab->legacyEncoding);
                if (!sub.empty()) sub += L"   \u2022   ";
                sub += tn;
            }
            if (!tab->tuningText.empty()) sub += L" (" + widenStr(tab->tuningText, false) + L")";
            RECT rSub = {24, static_cast<int>(35.0f * z), pw - 24, static_cast<int>(54.0f * z)};
            drawCenteredText(g, rSub, sub, fonts_.pageSub.get(), Gdiplus::Color(255, 82, 86, 96));
        }

        // Page number bottom-right
        {
            std::wstring pnum = std::to_wstring(pg.pageIdx + 1) + L"/" + std::to_wstring(pages_.size());
            Gdiplus::StringFormat fmtR;
            fmtR.SetAlignment(Gdiplus::StringAlignmentFar);
            Gdiplus::SolidBrush pnBr(Gdiplus::Color(255, 70, 74, 82));
            g.DrawString(pnum.c_str(), -1, fonts_.pageNum.get(),
                         Gdiplus::PointF(static_cast<float>(pw) - 22.0f, static_cast<float>(ph) - 20.0f), &fmtR, &pnBr);
        }

        const std::vector<int>* trackTuning = nullptr;
        int trackCapo = 0;
        if (song && tab->trackIndex >= 0 && tab->trackIndex < static_cast<int>(song->tracks.size())) {
            trackTuning = &song->tracks[static_cast<size_t>(tab->trackIndex)].tuning;
            trackCapo = song->tracks[static_cast<size_t>(tab->trackIndex)].capo;
        }

        for (int si = 0; si < pg.nSys; ++si) {
            const auto& sys = systems_[static_cast<size_t>(pg.firstSys + si)];
            paintSystemStatic(g, sys, tab, trackTuning, trackCapo);
        }

        return *slot;
    }

    void paintSheetBackgroundAndCachedPages(HDC hdc,
                                            const pg::tab::Song* song,
                                            const pg::tab::CompiledTab* tab,
                                            const std::wstring& titleW,
                                            const std::wstring& artistW,
                                            const std::wstring& fileNameW) {
        HBRUSH deskBr = CreateSolidBrush(RGB(74, 78, 86));
        FillRect(hdc, &rCanvas, deskBr);
        DeleteObject(deskBr);

        if (!tab || tab->bars.empty()) return;

        const int saved = SaveDC(hdc);
        IntersectClipRect(hdc, rCanvas.left, rCanvas.top, rCanvas.right, rCanvas.bottom);

        const float viewTop = scrollY;
        const float viewBot = scrollY + static_cast<float>(rCanvas.bottom - rCanvas.top);
        HBRUSH shadowBr = CreateSolidBrush(RGB(52, 55, 62));

        for (const auto& pg : pages_) {
            if (pg.y + pg.h < viewTop - 20.0f || pg.y > viewBot + 20.0f) continue;
            auto& bmp = ensurePageBitmap(hdc, pg, song, tab, titleW, artistW, fileNameW);
            const int ox = rCanvas.left + static_cast<int>(std::round(pg.x));
            const int oy = rCanvas.top + static_cast<int>(std::round(pg.y - scrollY));
            RECT rSh = {ox + 4, oy + 5, ox + bmp.w + 4, oy + bmp.h + 5};
            FillRect(hdc, &rSh, shadowBr);
            BitBlt(hdc, ox, oy, bmp.w, bmp.h, bmp.dc, 0, 0, SRCCOPY);
        }

        DeleteObject(shadowBr);
        RestoreDC(hdc, saved);
    }

    // ---- 1. Paint Top Transport & Title Toolbar ----
    void paintToolbar(Gdiplus::Graphics& g,
                      const pg::tab::CompiledTab* tab,
                      const std::wstring& titleW,
                      const std::wstring& artistW,
                      const std::wstring& fileNameW,
                      double nowSec,
                      bool playing,
                      double liveSpeed,
                      int liveLoopPass,
                      int curBarIdx) {
        Gdiplus::SolidBrush bg(Gdiplus::Color(255, 36, 39, 46));
        fillRect(g, bg, rToolbar);
        Gdiplus::Pen botLine(Gdiplus::Color(255, 24, 26, 31), 1.0f);
        g.DrawLine(&botLine, static_cast<float>(rToolbar.left), static_cast<float>(rToolbar.bottom - 1),
                   static_cast<float>(rToolbar.right), static_cast<float>(rToolbar.bottom - 1));

        const Gdiplus::Color btnBg(255, 50, 54, 64);
        const Gdiplus::Color btnBd(255, 76, 82, 96);
        const Gdiplus::Color blueBg(255, 56, 128, 214);
        const Gdiplus::Color blueBd(255, 108, 174, 248);
        const Gdiplus::Color txtOn(255, 238, 242, 250);
        const Gdiplus::Color txtDim(255, 115, 122, 136);

        fillRoundRect(g, rBtnOpen, 4.0f, btnBg, btnBd);
        drawCenteredText(g, rBtnOpen, L"Open Tab...", fonts_.uiBold.get(), txtOn);

        fillRoundRect(g, rBtnPlay, 4.0f,
                      playing ? Gdiplus::Color(255, 42, 140, 96) : (tab ? btnBg : Gdiplus::Color(255, 40, 43, 50)),
                      playing ? Gdiplus::Color(255, 86, 210, 152) : btnBd);
        drawCenteredText(g, rBtnPlay, playing ? L"Pause" : L"Play", fonts_.uiBold.get(), tab ? txtOn : txtDim);

        fillRoundRect(g, rBtnStop, 4.0f, tab ? btnBg : Gdiplus::Color(255, 40, 43, 50), btnBd);
        drawCenteredText(g, rBtnStop, L"Stop", fonts_.uiBold.get(), tab ? txtOn : txtDim);

        fillRoundRect(g, rBtnFollow, 4.0f,
                      autoFollow ? Gdiplus::Color(255, 46, 88, 148) : btnBg,
                      autoFollow ? Gdiplus::Color(255, 92, 154, 235) : btnBd);
        drawCenteredText(g, rBtnFollow, L"Follow", fonts_.uiReg.get(), txtOn);

        // Centered Song Title + Bar + Loop Range + Time
        RECT rCenter = {rBtnFollow.right + 10, rToolbar.top + 2, rBtnLoop.left - 10, rToolbar.bottom - 2};
        if (tab) {
            std::wstring hdr;
            if (!artistW.empty() && !titleW.empty()) hdr = artistW + L" - " + titleW;
            else if (!titleW.empty()) hdr = titleW;
            else hdr = fileNameW;
            const int mNum = (curBarIdx >= 0 && curBarIdx < static_cast<int>(tab->bars.size()))
                             ? (tab->bars[static_cast<size_t>(curBarIdx)].master + 1) : 1;
            hdr += L"  |  Bar " + std::to_wstring(mNum);
            if (hasSelection && !tab->bars.empty()) {
                const int a = std::clamp(selMinBar(), 0, static_cast<int>(tab->bars.size()) - 1);
                const int b = std::clamp(selMaxBar(), 0, static_cast<int>(tab->bars.size()) - 1);
                const int ma = tab->bars[static_cast<size_t>(a)].master + 1;
                const int mb = tab->bars[static_cast<size_t>(b)].master + 1;
                hdr += loopCfg.enabled ? L"  |  Loop " : L"  |  Sel ";
                hdr += (ma == mb) ? std::to_wstring(ma) : (std::to_wstring(ma) + L"-" + std::to_wstring(mb));
                if (loopCfg.enabled && loopCfg.progressive && loopCfg.repeatsPerStep > 1) {
                    hdr += L" (" + std::to_wstring(liveLoopPass + 1) + L"/" + std::to_wstring(loopCfg.repeatsPerStep) + L")";
                }
            }
            hdr += L"  |  " + fmtTimeW(nowSec) + L" / " + fmtTimeW(tab->duration);
            drawCenteredText(g, rCenter, hdr, fonts_.uiBold.get(), Gdiplus::Color(255, 224, 228, 238));
        } else {
            drawCenteredText(g, rCenter, L"Open a Guitar Pro file (.gp, .gpx, .gp5, .gp4, .gp3) or drag & drop anywhere",
                             fonts_.uiReg.get(), Gdiplus::Color(255, 150, 158, 174));
        }

        // Loop toggle button (Guitar Pro circular loop icon)
        fillRoundRect(g, rBtnLoop, 4.0f, loopCfg.enabled ? blueBg : btnBg, loopCfg.enabled ? blueBd : btnBd);
        drawLoopIcon(g, rBtnLoop, loopCfg.enabled ? Gdiplus::Color(255, 255, 255, 255) : Gdiplus::Color(255, 198, 205, 218));

        // Speed / Speed Trainer split button (matches Guitar Pro screenshot)
        const bool speedHighlighted = loopCfg.progressive || std::abs(liveSpeed - 1.0) > 0.005 || speedMenuOpen || customSpeedOpen;
        fillRoundRect(g, rBtnSpeed, 4.0f, speedHighlighted ? blueBg : btnBg, speedHighlighted ? blueBd : btnBd);
        drawNoteIcon(g, static_cast<float>(rBtnSpeed.left) + 13.0f,
                     0.5f * static_cast<float>(rBtnSpeed.top + rBtnSpeed.bottom),
                     txtOn);
        wchar_t spBuf[48];
        if (loopCfg.progressive) {
            std::swprintf(spBuf, 48, L"%.0f%% \u2192 %.0f%%", liveSpeed * 100.0, loopCfg.endSpeed * 100.0);
        } else {
            std::swprintf(spBuf, 48, L"%.0f%%", liveSpeed * 100.0);
        }
        RECT rSpTxt = {rBtnSpeed.left + 22, rBtnSpeed.top, rBtnSpeed.right - 4, rBtnSpeed.bottom};
        drawCenteredText(g, rSpTxt, spBuf, fonts_.uiBold.get(), txtOn);

        fillRoundRect(g, rBtnSpeedDrop, 4.0f, (speedMenuOpen || customSpeedOpen) ? blueBg : btnBg,
                      (speedMenuOpen || customSpeedOpen) ? blueBd : btnBd);
        drawUpDownChevron(g, rBtnSpeedDrop, txtOn);

        // Zoom controls (- 100% +)
        fillRoundRect(g, rBtnZoomOut, 4.0f, btnBg, btnBd);
        drawCenteredText(g, rBtnZoomOut, L"-", fonts_.uiBold.get(), txtOn);
        fillRoundRect(g, rZoomLabel, 4.0f, Gdiplus::Color(255, 28, 31, 38), btnBd);
        wchar_t zmBuf[16];
        std::swprintf(zmBuf, 16, L"%.0f%%", zoom * 100.0f);
        drawCenteredText(g, rZoomLabel, zmBuf, fonts_.uiTiny.get(), txtOn);
        fillRoundRect(g, rBtnZoomIn, 4.0f, btnBg, btnBd);
        drawCenteredText(g, rBtnZoomIn, L"+", fonts_.uiBold.get(), txtOn);

        // 2-Page / 1-Page toggle
        fillRoundRect(g, rBtnLayout, 4.0f, btnBg, btnBd);
        drawCenteredText(g, rBtnLayout, twoPageMode ? L"2-Page" : L"1-Page", fonts_.uiReg.get(), txtOn);
    }

    // ---- 2A. Static System Renderer (runs ONLY on page cache miss / zoom change) ----
    void paintSystemStatic(Gdiplus::Graphics& g,
                           const LayoutSystem& sys,
                           const pg::tab::CompiledTab* tab,
                           const std::vector<int>* trackTuning,
                           int trackCapo) {
        using namespace pg::tab;
        if (sys.nBars <= 0) return;

        const float z = std::clamp(zoom, 0.65f, 2.00f);
        const int rows = std::clamp(tab->stringRows, 4, 8);
        const float stdLineGap = 6.0f * z;
        const float tabLineGap = 10.6f * z;

        const float yTop = sys.yTop;
        const float stdTopY = yTop + 36.0f * z;
        const float stdBotY = stdTopY + 4.0f * stdLineGap;
        const float tabTopY = stdBotY + 34.0f * z;
        const float tabBotY = tabTopY + static_cast<float>(rows - 1) * tabLineGap;

        const auto& firstLB = layoutBars_[static_cast<size_t>(sys.firstBar)];
        const auto& lastLB  = layoutBars_[static_cast<size_t>(sys.firstBar + sys.nBars - 1)];
        const float sysX0 = firstLB.x0;
        const float sysX1 = lastLB.x1;

        Gdiplus::StringFormat fmtCenter(Gdiplus::StringFormat::GenericTypographic());
        fmtCenter.SetAlignment(Gdiplus::StringAlignmentCenter);
        fmtCenter.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        fmtCenter.SetFormatFlags(fmtCenter.GetFormatFlags() | Gdiplus::StringFormatFlagsNoWrap);

        Gdiplus::StringFormat fmtLeft(Gdiplus::StringFormat::GenericTypographic());
        fmtLeft.SetAlignment(Gdiplus::StringAlignmentNear);
        fmtLeft.SetLineAlignment(Gdiplus::StringAlignmentNear);
        fmtLeft.SetFormatFlags(fmtLeft.GetFormatFlags() | Gdiplus::StringFormatFlagsNoWrap);

        Gdiplus::StringFormat fmtTopCenter(Gdiplus::StringFormat::GenericTypographic());
        fmtTopCenter.SetAlignment(Gdiplus::StringAlignmentCenter);
        fmtTopCenter.SetLineAlignment(Gdiplus::StringAlignmentNear);
        fmtTopCenter.SetFormatFlags(fmtTopCenter.GetFormatFlags() | Gdiplus::StringFormatFlagsNoWrap);

        // Staff lines
        Gdiplus::Pen stdLinePen(Gdiplus::Color(255, 115, 118, 126), 0.85f);
        for (int i = 0; i < 5; ++i) {
            const float ly = stdTopY + static_cast<float>(i) * stdLineGap;
            g.DrawLine(&stdLinePen, sysX0, ly, sysX1, ly);
        }
        Gdiplus::Pen tabLinePen(Gdiplus::Color(255, 148, 152, 160), 0.85f);
        for (int r = 0; r < rows; ++r) {
            const float ly = tabTopY + static_cast<float>(r) * tabLineGap;
            g.DrawLine(&tabLinePen, sysX0, ly, sysX1, ly);
        }

        // Left connecting vertical barline
        Gdiplus::Pen barPen(Gdiplus::Color(255, 42, 45, 52), 1.0f);
        Gdiplus::Pen thickBarPen(Gdiplus::Color(255, 28, 30, 36), 2.6f);
        g.DrawLine(&barPen, sysX0, stdTopY, sysX0, tabBotY);

        // Treble clef & TAB clef
        drawTrebleClef(g, sysX0 + 11.0f * z, stdTopY, stdLineGap);
        {
            const float midTabY = 0.5f * (tabTopY + tabBotY);
            const float gap = std::clamp((tabBotY - tabTopY) * 0.28f, 10.0f * z, 18.0f * z);
            const wchar_t* tabL[3] = {L"T", L"A", L"B"};
            Gdiplus::SolidBrush paperBr(Gdiplus::Color(255, 252, 252, 252));
            Gdiplus::SolidBrush inkBr(Gdiplus::Color(255, 28, 30, 36));
            for (int i = 0; i < 3; ++i) {
                const float ly = midTabY + static_cast<float>(i - 1) * gap;
                g.FillRectangle(&paperBr, sysX0 + 5.0f * z, ly - 5.5f * z, 12.0f * z, 11.0f * z);
                g.DrawString(tabL[i], -1, fonts_.clef.get(), Gdiplus::PointF(sysX0 + 11.0f * z, ly), &fmtCenter, &inkBr);
            }
        }

        Gdiplus::SolidBrush inkBr(Gdiplus::Color(255, 22, 24, 28));
        Gdiplus::SolidBrush softInkBr(Gdiplus::Color(255, 105, 110, 120));
        Gdiplus::SolidBrush paperBr(Gdiplus::Color(255, 252, 252, 252));
        Gdiplus::SolidBrush markerBr(Gdiplus::Color(255, 25, 28, 34));
        Gdiplus::SolidBrush barNumBr(Gdiplus::Color(255, 108, 112, 122));
        Gdiplus::Pen stdNotePen(Gdiplus::Color(255, 22, 24, 28), 1.15f);

        for (int bi = 0; bi < sys.nBars; ++bi) {
            const auto& lb = layoutBars_[static_cast<size_t>(sys.firstBar + bi)];
            const auto& db = tab->bars[static_cast<size_t>(lb.barIdx)];
            const float bx0 = lb.x0;
            const float bx1 = lb.x1;
            const float ix0 = lb.innerX0;
            const float ix1 = lb.innerX1;

            if (!lb.firstInSys) {
                g.DrawLine(&barPen, bx0, stdTopY, bx0, stdBotY);
                g.DrawLine(&barPen, bx0, tabTopY, bx0, tabBotY);
            }

            if (db.repeatStart) {
                const float rx = lb.firstInSys ? (bx0 + 26.0f * z) : (bx0 + 2.0f);
                g.DrawLine(&thickBarPen, rx, stdTopY, rx, stdBotY);
                g.DrawLine(&barPen, rx + 3.5f, stdTopY, rx + 3.5f, stdBotY);
                g.DrawLine(&thickBarPen, rx, tabTopY, rx, tabBotY);
                g.DrawLine(&barPen, rx + 3.5f, tabTopY, rx + 3.5f, tabBotY);
                g.FillEllipse(&inkBr, rx + 5.5f, stdTopY + stdLineGap * 1.25f, 2.8f, 2.8f);
                g.FillEllipse(&inkBr, rx + 5.5f, stdTopY + stdLineGap * 2.25f, 2.8f, 2.8f);
                g.FillEllipse(&inkBr, rx + 5.5f, tabTopY + (tabBotY - tabTopY) * 0.34f - 1.4f, 2.8f, 2.8f);
                g.FillEllipse(&inkBr, rx + 5.5f, tabTopY + (tabBotY - tabTopY) * 0.66f - 1.4f, 2.8f, 2.8f);
            }

            const bool isLastBar = (lb.barIdx == static_cast<int>(tab->bars.size()) - 1);
            if (db.repeatCount > 0) {
                g.DrawLine(&barPen, bx1 - 3.5f, stdTopY, bx1 - 3.5f, stdBotY);
                g.DrawLine(&thickBarPen, bx1, stdTopY, bx1, stdBotY);
                g.DrawLine(&barPen, bx1 - 3.5f, tabTopY, bx1 - 3.5f, tabBotY);
                g.DrawLine(&thickBarPen, bx1, tabTopY, bx1, tabBotY);
                g.FillEllipse(&inkBr, bx1 - 8.5f, stdTopY + stdLineGap * 1.25f, 2.8f, 2.8f);
                g.FillEllipse(&inkBr, bx1 - 8.5f, stdTopY + stdLineGap * 2.25f, 2.8f, 2.8f);
                g.FillEllipse(&inkBr, bx1 - 8.5f, tabTopY + (tabBotY - tabTopY) * 0.34f - 1.4f, 2.8f, 2.8f);
                g.FillEllipse(&inkBr, bx1 - 8.5f, tabTopY + (tabBotY - tabTopY) * 0.66f - 1.4f, 2.8f, 2.8f);
                if (db.repeatCount > 2) {
                    std::wstring rc = L"x" + std::to_wstring(db.repeatCount);
                    g.DrawString(rc.c_str(), -1, fonts_.barNum.get(), Gdiplus::PointF(bx1 - 15.0f, stdTopY - 12.0f), &fmtLeft, &inkBr);
                }
            } else if (isLastBar) {
                g.DrawLine(&barPen, bx1 - 3.5f, stdTopY, bx1 - 3.5f, stdBotY);
                g.DrawLine(&thickBarPen, bx1, stdTopY, bx1, stdBotY);
                g.DrawLine(&barPen, bx1 - 3.5f, tabTopY, bx1 - 3.5f, tabBotY);
                g.DrawLine(&thickBarPen, bx1, tabTopY, bx1, tabBotY);
            } else if (bi == sys.nBars - 1) {
                g.DrawLine(&barPen, bx1, stdTopY, bx1, stdBotY);
                g.DrawLine(&barPen, bx1, tabTopY, bx1, tabBotY);
            }

            std::wstring bnStr = std::to_wstring(db.master + 1);
            g.DrawString(bnStr.c_str(), -1, fonts_.barNum.get(),
                         Gdiplus::PointF(bx0 + (lb.firstInSys ? 2.0f : 3.0f), stdTopY - 12.5f * z), &fmtLeft, &barNumBr);

            if (!db.marker.empty()) {
                std::wstring mk = widenStr(db.marker, tab->legacyEncoding);
                g.DrawString(mk.c_str(), -1, fonts_.marker.get(),
                             Gdiplus::PointF(ix0 - 4.0f, yTop + 1.0f * z), &fmtLeft, &markerBr);
            }

            if (db.showSig) {
                const float tsX = lb.firstInSys ? (bx0 + 26.0f * z) : (bx0 + 8.0f * z);
                std::wstring sNum = std::to_wstring(db.num);
                std::wstring sDen = std::to_wstring(db.den);
                g.DrawString(sNum.c_str(), -1, fonts_.timeSig.get(), Gdiplus::PointF(tsX, stdTopY + stdLineGap * 1.0f), &fmtCenter, &inkBr);
                g.DrawString(sDen.c_str(), -1, fonts_.timeSig.get(), Gdiplus::PointF(tsX, stdTopY + stdLineGap * 3.0f), &fmtCenter, &inkBr);
            }

            const int nb = db.nBeats;
            if (nb <= 0) {
                g.FillRectangle(&inkBr, 0.5f * (ix0 + ix1) - 4.0f * z, stdTopY + stdLineGap, 8.0f * z, 3.0f * z);
                continue;
            }

            bool inPm = false, inLr = false;
            float pmStart = 0.0f, lrStart = 0.0f;
            float pmEnd = 0.0f, lrEnd = 0.0f;
            Gdiplus::Pen dashPen(Gdiplus::Color(255, 65, 70, 82), 0.9f);
            dashPen.SetDashStyle(Gdiplus::DashStyleDash);

            auto flushTechSpan = [&](bool& activeFlag, float sX, float eX, const wchar_t* label, Gdiplus::Font* fnt, float yPos) {
                if (!activeFlag) return;
                activeFlag = false;
                g.DrawString(label, -1, fnt, Gdiplus::PointF(sX - 4.0f * z, yPos), &fmtLeft, &inkBr);
                const float labelW = ((label[0] == L'P') ? 22.0f : 32.0f) * z;
                if (eX > sX + labelW + 5.0f * z) {
                    const float ly = yPos + 5.5f * z;
                    g.DrawLine(&dashPen, sX + labelW, ly, eX, ly);
                    g.DrawLine(&barPen, eX, ly, eX, ly + 3.5f * z);
                }
            };

            struct StemInfo { float x = 0; float noteY = 0; float stemTopY = 0; int beams = 0; bool valid = false; };
            std::vector<StemInfo> stems(static_cast<size_t>(nb));

            for (int k = 0; k < nb; ++k) {
                const auto& bt = tab->beats[static_cast<size_t>(db.firstBeat + k)];
                const float x = lb.beatX[static_cast<size_t>(k)];
                const double durTicks = std::max(60.0, bt.endTick - bt.tick);

                bool hasPm = false, hasLr = false, hasVib = false, wideVib = false;
                bool hasAccent = false, hasStacc = false;
                for (int n = 0; n < bt.nNotes; ++n) {
                    const uint32_t fl = tab->notes[static_cast<size_t>(bt.firstNote + n)].flags;
                    if (fl & DF_Palm) hasPm = true;
                    if (fl & DF_LetRing) hasLr = true;
                    if (fl & DF_Vibrato) { hasVib = true; if (fl & DF_WideVibrato) wideVib = true; }
                    if (fl & DF_Accent) hasAccent = true;
                    if (fl & DF_Staccato) hasStacc = true;
                }
                if (hasPm) { if (!inPm) { inPm = true; pmStart = x; } pmEnd = x + 6.0f * z; }
                else flushTechSpan(inPm, pmStart, pmEnd, L"P.M.", fonts_.tech.get(), tabTopY - 14.5f * z);

                if (hasLr) { if (!inLr) { inLr = true; lrStart = x; } lrEnd = x + 6.0f * z; }
                else flushTechSpan(inLr, lrStart, lrEnd, L"let ring", fonts_.techItalic.get(), tabTopY - 14.5f * z);

                const bool isWhole = (durTicks >= 3400.0);
                const bool isHalf  = (!isWhole && durTicks >= 1650.0);
                const int nBeams = (durTicks <= 300.0) ? 2 : (durTicks <= 620.0 ? 1 : 0);

                float minNoteY = 1e9f, maxNoteY = -1e9f;
                bool anyStdNote = false;

                for (int n = 0; n < bt.nNotes; ++n) {
                    const auto& dn = tab->notes[static_cast<size_t>(bt.firstNote + n)];
                    if (dn.row < 0 || dn.row >= rows) continue;

                    int openMidi = 64 - dn.row * 5;
                    if (trackTuning && dn.row < static_cast<int>(trackTuning->size())) {
                        openMidi = (*trackTuning)[static_cast<size_t>(dn.row)] + trackCapo;
                    } else if (dn.row < 6) {
                        openMidi = tab->engineTuning[static_cast<size_t>(std::clamp(tab->engineCourses - 1 - dn.row, 0, pg::kMaxStrings - 1))];
                    }
                    const int midi = openMidi + dn.fret;
                    bool isSharp = false;
                    const int step = diatonicStepFromMidi(midi, isSharp);
                    const float ny = stdBotY - static_cast<float>(step - 30) * (stdLineGap * 0.5f);
                    const float clampedNy = std::clamp(ny, stdTopY - 12.0f * z, stdBotY + 13.0f * z);
                    minNoteY = std::min(minNoteY, clampedNy);
                    maxNoteY = std::max(maxNoteY, clampedNy);
                    anyStdNote = true;

                    if (step < 30) {
                        for (int ls = 28; ls >= std::max(step, 22); ls -= 2) {
                            const float ly = stdBotY - static_cast<float>(ls - 30) * (stdLineGap * 0.5f);
                            if (ly <= stdBotY + 14.0f * z) g.DrawLine(&stdLinePen, x - 5.0f * z, ly, x + 5.0f * z, ly);
                        }
                    } else if (step > 38) {
                        for (int ls = 40; ls <= std::min(step, 46); ls += 2) {
                            const float ly = stdBotY - static_cast<float>(ls - 30) * (stdLineGap * 0.5f);
                            if (ly >= stdTopY - 13.0f * z) g.DrawLine(&stdLinePen, x - 5.0f * z, ly, x + 5.0f * z, ly);
                        }
                    }

                    if (isSharp && !(dn.flags & DF_Dead)) {
                        g.DrawString(L"#", -1, fonts_.smallTech.get(), Gdiplus::PointF(x - 7.5f * z, clampedNy), &fmtCenter, &inkBr);
                    }

                    const float rx = 3.3f * z;
                    const float ry = 2.4f * z;
                    if (dn.flags & DF_Dead) {
                        g.DrawLine(&stdNotePen, x - 2.6f * z, clampedNy - 2.2f * z, x + 2.6f * z, clampedNy + 2.2f * z);
                        g.DrawLine(&stdNotePen, x - 2.6f * z, clampedNy + 2.2f * z, x + 2.6f * z, clampedNy - 2.2f * z);
                    } else if (isWhole || isHalf) {
                        g.FillEllipse(&paperBr, x - rx, clampedNy - ry, rx * 2.0f, ry * 2.0f);
                        g.DrawEllipse(&stdNotePen, x - rx, clampedNy - ry, rx * 2.0f, ry * 2.0f);
                    } else {
                        g.FillEllipse(&inkBr, x - rx, clampedNy - ry, rx * 2.0f, ry * 2.0f);
                    }

                    const float ty = tabTopY + static_cast<float>(dn.row) * tabLineGap;
                    const bool isGrace = (dn.flags & DF_Grace) != 0;
                    Gdiplus::Font* fnt = isGrace ? fonts_.fretGrace.get() : fonts_.fret.get();
                    std::wstring lbl = (dn.flags & DF_Dead) ? L"X" : std::to_wstring(dn.fret);
                    if (dn.flags & DF_Harmonic) lbl = L"<" + lbl + L">";
                    else if (dn.flags & (DF_Ghost | DF_Tie)) lbl = L"(" + lbl + L")";

                    Gdiplus::RectF tb;
                    g.MeasureString(lbl.c_str(), -1, fnt, Gdiplus::PointF(0, 0), &fmtCenter, &tb);
                    const float hw = std::max(3.8f * z, tb.Width * 0.5f + 1.4f * z);
                    const float hh = std::min(tabLineGap * 0.43f, (isGrace ? 3.8f : 4.5f) * z);
                    g.FillRectangle(&paperBr, x - hw, ty - hh, hw * 2.0f, hh * 2.0f);

                    Gdiplus::SolidBrush* fretBr = (dn.flags & (DF_Ghost | DF_Tie)) ? &softInkBr : &inkBr;
                    g.DrawString(lbl.c_str(), -1, fnt, Gdiplus::PointF(x, ty + 0.3f * z), &fmtCenter, fretBr);

                    if (dn.linkFrom == DispLinkKind::SlideLegato || dn.linkFrom == DispLinkKind::SlideShift) {
                        if (k > 0) {
                            const float px = lb.beatX[static_cast<size_t>(k - 1)];
                            const bool up = (dn.prevFret < 0) || (dn.fret >= dn.prevFret);
                            g.DrawLine(&stdNotePen, px + 5.0f, up ? ty + 2.5f : ty - 2.5f,
                                       x - 5.0f, up ? ty - 2.5f : ty + 2.5f);
                        }
                    } else if (dn.linkFrom == DispLinkKind::Hammer || dn.linkFrom == DispLinkKind::PullOff) {
                        if (k > 0) {
                            const float px = lb.beatX[static_cast<size_t>(k - 1)];
                            drawSlurArc(g, px + 1.5f * z, x - 1.5f * z, ty - 4.8f * z, true, 5.5f * z, 1.3f, Gdiplus::Color(255, 38, 42, 50));
                            const wchar_t* sym = (dn.linkFrom == DispLinkKind::Hammer) ? L"H" : L"p";
                            g.DrawString(sym, -1, fonts_.smallTech.get(), Gdiplus::PointF(0.5f * (px + x), tabTopY - 14.5f * z), &fmtTopCenter, &inkBr);
                        }
                    } else if (dn.linkFrom == DispLinkKind::Tie && k > 0) {
                        const float px = lb.beatX[static_cast<size_t>(k - 1)];
                        drawSlurArc(g, px + 2.0f, x - 2.0f, ty + 4.5f, false, 4.5f, 1.1f, Gdiplus::Color(255, 85, 90, 102));
                    }

                    if (dn.flags & DF_Bend) {
                        Gdiplus::Pen bPen(Gdiplus::Color(255, 35, 38, 46), 1.0f);
                        g.DrawBezier(&bPen, x + hw + 1.0f, ty, x + hw + 6.0f, ty, x + hw + 7.5f, ty - 3.0f, x + hw + 7.5f, ty - 8.0f);
                    }
                }

                if (anyStdNote && !isWhole) {
                    const float stemX = x + 3.0f * z;
                    const float stemTop = std::max(yTop + 16.5f * z, std::min(minNoteY - 14.0f * z, stdTopY + 2.0f * z));
                    stems[static_cast<size_t>(k)] = {stemX, maxNoteY, stemTop, nBeams, true};
                }

                if (anyStdNote) {
                    if (hasStacc) {
                        g.FillEllipse(&inkBr, x - 1.3f * z, maxNoteY + 4.5f * z, 2.6f * z, 2.6f * z);
                    }
                    if (hasAccent) {
                        const float ay = maxNoteY + (hasStacc ? 10.0f : 6.5f) * z;
                        g.DrawLine(&stdNotePen, x - 3.5f * z, ay - 1.8f * z, x + 3.5f * z, ay);
                        g.DrawLine(&stdNotePen, x - 3.5f * z, ay + 1.8f * z, x + 3.5f * z, ay);
                    }
                }

                if (hasVib) {
                    const float vx1 = (k + 1 < nb) ? (lb.beatX[static_cast<size_t>(k + 1)] - 3.0f * z) : (ix1 - 2.0f * z);
                    drawVibratoWave(g, x - 2.0f * z, std::max(x + 10.0f * z, vx1), stdTopY - 7.5f * z, wideVib, Gdiplus::Color(255, 42, 46, 54));
                }
            }
            flushTechSpan(inPm, pmStart, pmEnd, L"P.M.", fonts_.tech.get(), tabTopY - 14.5f * z);
            flushTechSpan(inLr, lrStart, lrEnd, L"let ring", fonts_.techItalic.get(), tabTopY - 14.5f * z);

            Gdiplus::Pen stemPen(Gdiplus::Color(255, 28, 30, 36), 1.0f);
            Gdiplus::Pen beamPen(Gdiplus::Color(255, 22, 24, 28), 2.4f);
            int k = 0;
            while (k < nb) {
                if (!stems[static_cast<size_t>(k)].valid) { ++k; continue; }
                if (stems[static_cast<size_t>(k)].beams == 0) {
                    const auto& st = stems[static_cast<size_t>(k)];
                    g.DrawLine(&stemPen, st.x, st.noteY, st.x, st.stemTopY);
                    ++k;
                    continue;
                }
                int j = k;
                float grpTop = stems[static_cast<size_t>(k)].stemTopY;
                while (j + 1 < nb && stems[static_cast<size_t>(j + 1)].valid &&
                       stems[static_cast<size_t>(j + 1)].beams > 0 && (j - k + 1) < 4) {
                    ++j;
                    grpTop = std::min(grpTop, stems[static_cast<size_t>(j)].stemTopY);
                }
                for (int m = k; m <= j; ++m) {
                    const auto& st = stems[static_cast<size_t>(m)];
                    g.DrawLine(&stemPen, st.x, st.noteY, st.x, grpTop);
                }
                if (j > k) {
                    g.DrawLine(&beamPen, stems[static_cast<size_t>(k)].x, grpTop,
                               stems[static_cast<size_t>(j)].x, grpTop);
                    for (int m = k; m < j; ++m) {
                        if (stems[static_cast<size_t>(m)].beams >= 2 && stems[static_cast<size_t>(m + 1)].beams >= 2) {
                            g.DrawLine(&beamPen, stems[static_cast<size_t>(m)].x, grpTop + 3.6f,
                                       stems[static_cast<size_t>(m + 1)].x, grpTop + 3.6f);
                        }
                    }
                } else {
                    const auto& st = stems[static_cast<size_t>(k)];
                    g.DrawLine(&beamPen, st.x, grpTop, st.x + 5.0f, grpTop + 3.5f);
                    if (st.beams >= 2) g.DrawLine(&beamPen, st.x, grpTop + 3.5f, st.x + 5.0f, grpTop + 7.0f);
                }
                k = j + 1;
            }
        }
    }

    // ---- 2B. Ultra-Fast Per-Frame Dynamic Overlays (Selection + Active Beat + Smooth Red Playhead) ----
    void paintSheetDynamicOverlays(Gdiplus::Graphics& g,
                                   const pg::tab::Song* song,
                                   const pg::tab::CompiledTab* tab,
                                   double nowSec,
                                   bool playing,
                                   int curBarIdx) {
        // Scrollbar trough & thumb
        Gdiplus::SolidBrush sbBg(Gdiplus::Color(255, 52, 56, 64));
        fillRect(g, sbBg, rScrollV);
        if (maxScrollY > 1.0f) {
            const float trackH = static_cast<float>(rScrollV.bottom - rScrollV.top);
            const float viewH = static_cast<float>(rCanvas.bottom - rCanvas.top);
            const float totalH = viewH + maxScrollY;
            const float thumbH = std::max(28.0f, trackH * (viewH / std::max(1.0f, totalH)));
            const float thumbY = static_cast<float>(rScrollV.top) + (scrollY / maxScrollY) * (trackH - thumbH);
            RECT rThumb = {rScrollV.left + 2, static_cast<int>(thumbY) + 1, rScrollV.right - 2, static_cast<int>(thumbY + thumbH) - 1};
            fillRoundRect(g, rThumb, 4.0f,
                          draggingScrollV ? Gdiplus::Color(255, 138, 146, 162) : Gdiplus::Color(255, 102, 108, 122),
                          Gdiplus::Color(255, 120, 128, 142));
        }

        if (!tab || tab->bars.empty()) {
            drawCenteredText(g, rCanvas,
                             L"No Tab Loaded\n\nClick \"Open Tab...\", press Ctrl+O, or drag a Guitar Pro file here",
                             fonts_.uiBold.get(), Gdiplus::Color(255, 192, 198, 210));
            return;
        }

        g.SetClip(Gdiplus::RectF(static_cast<float>(rCanvas.left), static_cast<float>(rCanvas.top),
                                 static_cast<float>(rCanvas.right - rCanvas.left),
                                 static_cast<float>(rCanvas.bottom - rCanvas.top)));

        const float z = std::clamp(zoom, 0.65f, 2.00f);
        const int rows = std::clamp(tab->stringRows, 4, 8);
        const float stdLineGap = 6.0f * z;
        const float tabLineGap = 10.6f * z;
        const float viewTop = scrollY;
        const float viewBot = scrollY + static_cast<float>(rCanvas.bottom - rCanvas.top);
        const double curTick = tab->tickAt(nowSec);

        const std::vector<int>* trackTuning = nullptr;
        int trackCapo = 0;
        if (song && tab->trackIndex >= 0 && tab->trackIndex < static_cast<int>(song->tracks.size())) {
            trackTuning = &song->tracks[static_cast<size_t>(tab->trackIndex)].tuning;
            trackCapo = song->tracks[static_cast<size_t>(tab->trackIndex)].capo;
        }

        const int sMin = hasSelection ? selMinBar() : -1;
        const int sMax = hasSelection ? selMaxBar() : -1;
        Gdiplus::SolidBrush selFill(loopCfg.enabled ? Gdiplus::Color(78, 56, 152, 255) : Gdiplus::Color(40, 80, 150, 230));
        Gdiplus::Pen selEdgePen(loopCfg.enabled ? Gdiplus::Color(220, 28, 112, 224) : Gdiplus::Color(140, 80, 140, 210), 2.2f);
        Gdiplus::SolidBrush activeBarTint(Gdiplus::Color(22, 52, 130, 235));
        Gdiplus::SolidBrush activeBeatTint(Gdiplus::Color(58, 52, 130, 235));
        Gdiplus::SolidBrush activePillBr(Gdiplus::Color(255, 222, 236, 255));
        Gdiplus::SolidBrush activeInkBr(Gdiplus::Color(255, 16, 70, 178));
        Gdiplus::SolidBrush paperBr(Gdiplus::Color(255, 252, 252, 252));
        Gdiplus::Pen activeNotePen(Gdiplus::Color(255, 16, 70, 178), 1.25f);
        Gdiplus::Pen headPen(playing ? Gdiplus::Color(240, 226, 52, 42) : Gdiplus::Color(185, 190, 78, 64), 1.65f);

        Gdiplus::StringFormat fmtCenter(Gdiplus::StringFormat::GenericTypographic());
        fmtCenter.SetAlignment(Gdiplus::StringAlignmentCenter);
        fmtCenter.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        fmtCenter.SetFormatFlags(fmtCenter.GetFormatFlags() | Gdiplus::StringFormatFlagsNoWrap);

        for (const auto& pg : pages_) {
            if (pg.y + pg.h < viewTop - 20.0f || pg.y > viewBot + 20.0f) continue;

            // Match exact integer BitBlt origin so overlays never jitter relative to cached bitmap
            const float ox = static_cast<float>(rCanvas.left + static_cast<int>(std::round(pg.x)));
            const float oy = static_cast<float>(rCanvas.top + static_cast<int>(std::round(pg.y - scrollY)));

            for (int si = 0; si < pg.nSys; ++si) {
                const auto& sys = systems_[static_cast<size_t>(pg.firstSys + si)];
                const float yTop = oy + sys.yTop;
                const float stdTopY = yTop + 36.0f * z;
                const float stdBotY = stdTopY + 4.0f * stdLineGap;
                const float tabTopY = stdBotY + 34.0f * z;
                const float tabBotY = tabTopY + static_cast<float>(rows - 1) * tabLineGap;
                const float hiY0 = stdTopY - 8.0f * z;
                const float hiH  = (tabBotY - stdTopY) + 16.0f * z;

                for (int bi = 0; bi < sys.nBars; ++bi) {
                    const auto& lb = layoutBars_[static_cast<size_t>(sys.firstBar + bi)];
                    const float bx0 = ox + lb.x0;
                    const float bx1 = ox + lb.x1;

                    // 1. Loop / Selection blue highlight (matches Guitar Pro selection screenshot)
                    const bool inSel = hasSelection && (lb.barIdx >= sMin && lb.barIdx <= sMax);
                    if (inSel) {
                        g.FillRectangle(&selFill, bx0, hiY0, bx1 - bx0, hiH);
                        if (lb.barIdx == sMin) {
                            g.DrawLine(&selEdgePen, bx0 + 1.0f, hiY0, bx0 + 1.0f, hiY0 + hiH);
                            g.DrawLine(&selEdgePen, bx0 + 1.0f, hiY0 + 1.0f, bx0 + 6.5f * z, hiY0 + 1.0f);
                            g.DrawLine(&selEdgePen, bx0 + 1.0f, hiY0 + hiH - 1.0f, bx0 + 6.5f * z, hiY0 + hiH - 1.0f);
                        }
                        if (lb.barIdx == sMax) {
                            g.DrawLine(&selEdgePen, bx1 - 1.0f, hiY0, bx1 - 1.0f, hiY0 + hiH);
                            g.DrawLine(&selEdgePen, bx1 - 6.5f * z, hiY0 + 1.0f, bx1 - 1.0f, hiY0 + 1.0f);
                            g.DrawLine(&selEdgePen, bx1 - 6.5f * z, hiY0 + hiH - 1.0f, bx1 - 1.0f, hiY0 + hiH - 1.0f);
                        }
                    }

                    // 2. Active bar tint, active beat highlight & smooth red playhead line
                    if (lb.barIdx == curBarIdx) {
                        if (!inSel) {
                            g.FillRectangle(&activeBarTint, bx0 + 1.0f, stdTopY - 6.0f * z,
                                            bx1 - bx0 - 2.0f, (tabBotY - stdTopY) + 12.0f * z);
                        }

                        const auto& db = tab->bars[static_cast<size_t>(lb.barIdx)];
                        // Highlight active beat column + blue notehead/fret (only 1 beat = ultra fast)
                        for (int k = 0; k < db.nBeats && k < static_cast<int>(lb.beatX.size()); ++k) {
                            const auto& bt = tab->beats[static_cast<size_t>(db.firstBeat + k)];
                            if (nowSec >= bt.t0 && nowSec < std::max(bt.t1, bt.t0 + 0.065)) {
                                const float x = ox + lb.beatX[static_cast<size_t>(k)];
                                const float colW = 14.5f * z;
                                g.FillRectangle(&activeBeatTint, x - colW * 0.5f, stdTopY - 5.0f * z,
                                                colW, (tabBotY - stdTopY) + 10.0f * z);

                                const double durTicks = std::max(60.0, bt.endTick - bt.tick);
                                const bool isHollow = (durTicks >= 1650.0);
                                const float rx = 3.3f * z;
                                const float ry = 2.4f * z;

                                for (int n = 0; n < bt.nNotes; ++n) {
                                    const auto& dn = tab->notes[static_cast<size_t>(bt.firstNote + n)];
                                    if (dn.row < 0 || dn.row >= rows) continue;

                                    int openMidi = 64 - dn.row * 5;
                                    if (trackTuning && dn.row < static_cast<int>(trackTuning->size())) {
                                        openMidi = (*trackTuning)[static_cast<size_t>(dn.row)] + trackCapo;
                                    } else if (dn.row < 6) {
                                        openMidi = tab->engineTuning[static_cast<size_t>(std::clamp(tab->engineCourses - 1 - dn.row, 0, pg::kMaxStrings - 1))];
                                    }
                                    const int midi = openMidi + dn.fret;
                                    bool isSharp = false;
                                    const int step = diatonicStepFromMidi(midi, isSharp);
                                    const float ny = stdBotY - static_cast<float>(step - 30) * (stdLineGap * 0.5f);
                                    const float clampedNy = std::clamp(ny, stdTopY - 12.0f * z, stdBotY + 13.0f * z);

                                    if (dn.flags & pg::tab::DF_Dead) {
                                        g.DrawLine(&activeNotePen, x - 2.6f * z, clampedNy - 2.2f * z, x + 2.6f * z, clampedNy + 2.2f * z);
                                        g.DrawLine(&activeNotePen, x - 2.6f * z, clampedNy + 2.2f * z, x + 2.6f * z, clampedNy - 2.2f * z);
                                    } else if (isHollow) {
                                        g.FillEllipse(&paperBr, x - rx, clampedNy - ry, rx * 2.0f, ry * 2.0f);
                                        g.DrawEllipse(&activeNotePen, x - rx, clampedNy - ry, rx * 2.0f, ry * 2.0f);
                                    } else {
                                        g.FillEllipse(&activeInkBr, x - rx, clampedNy - ry, rx * 2.0f, ry * 2.0f);
                                    }

                                    const float ty = tabTopY + static_cast<float>(dn.row) * tabLineGap;
                                    const bool isGrace = (dn.flags & pg::tab::DF_Grace) != 0;
                                    Gdiplus::Font* fnt = isGrace ? fonts_.fretGrace.get() : fonts_.fret.get();
                                    std::wstring lbl = (dn.flags & pg::tab::DF_Dead) ? L"X" : std::to_wstring(dn.fret);
                                    if (dn.flags & pg::tab::DF_Harmonic) lbl = L"<" + lbl + L">";
                                    else if (dn.flags & (pg::tab::DF_Ghost | pg::tab::DF_Tie)) lbl = L"(" + lbl + L")";

                                    const float hw = std::max(4.0f * z, static_cast<float>(lbl.size()) * 3.1f * z + 1.6f * z);
                                    const float hh = std::min(tabLineGap * 0.43f, (isGrace ? 3.8f : 4.5f) * z);
                                    g.FillRectangle(&activePillBr, x - hw, ty - hh, hw * 2.0f, hh * 2.0f);
                                    g.DrawString(lbl.c_str(), -1, fnt, Gdiplus::PointF(x, ty + 0.3f * z), &fmtCenter, &activeInkBr);
                                }
                            }
                        }

                        // Smooth sub-pixel red playhead line (works on note bars AND rest bars!)
                        const float px = ox + playheadXInBar(lb, tab, curTick);
                        g.DrawLine(&headPen, px, stdTopY - 8.0f * z, px, tabBotY + 8.0f * z);
                    }
                }
            }
        }

        g.ResetClip();
    }

    // ---- 3. Paint Bottom Guitar Pro Global View (Tracks + Red Measure Matrix + Loop Highlight) ----
    void paintGlobalView(Gdiplus::Graphics& g,
                         const pg::tab::Song* song,
                         const pg::tab::CompiledTab* tab,
                         int curMasterBar,
                         double masterPeak) {
        Gdiplus::SolidBrush panelBg(Gdiplus::Color(255, 42, 45, 52));
        fillRect(g, panelBg, rGlobal);
        Gdiplus::Pen topSep(Gdiplus::Color(255, 22, 24, 28), 2.0f);
        g.DrawLine(&topSep, static_cast<float>(rGlobal.left), static_cast<float>(rGlobal.top),
                   static_cast<float>(rGlobal.right), static_cast<float>(rGlobal.top));

        Gdiplus::SolidBrush hdrBg(Gdiplus::Color(255, 50, 54, 62));
        fillRect(g, hdrBg, rTrackHdr);
        fillRect(g, hdrBg, rGridHdr);

        Gdiplus::StringFormat fmtLeft;
        fmtLeft.SetAlignment(Gdiplus::StringAlignmentNear);
        fmtLeft.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        fmtLeft.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        fmtLeft.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);

        Gdiplus::SolidBrush hdrTxt(Gdiplus::Color(255, 190, 196, 210));
        g.DrawString(L"Tracks", -1, fonts_.uiTiny.get(),
                     Gdiplus::RectF(static_cast<float>(rTrackHdr.left + 10), static_cast<float>(rTrackHdr.top),
                                    130.0f, static_cast<float>(rTrackHdr.bottom - rTrackHdr.top)),
                     &fmtLeft, &hdrTxt);
        g.DrawString(L"Vol.", -1, fonts_.uiTiny.get(),
                     Gdiplus::RectF(static_cast<float>(rTrackHdr.right - 74), static_cast<float>(rTrackHdr.top),
                                    60.0f, static_cast<float>(rTrackHdr.bottom - rTrackHdr.top)),
                     &fmtLeft, &hdrTxt);

        // Track list rows
        g.SetClip(Gdiplus::RectF(static_cast<float>(rTrackList.left), static_cast<float>(rTrackList.top),
                                 static_cast<float>(rTrackList.right - rTrackList.left),
                                 static_cast<float>(rTrackList.bottom - rTrackList.top)));

        const int activeSongTrack = tab ? tab->trackIndex : -1;
        Gdiplus::Pen rowSep(Gdiplus::Color(255, 54, 58, 66), 1.0f);

        for (int ti = 0; ti < static_cast<int>(tracks_.size()); ++ti) {
            const float y0 = static_cast<float>(rTrackList.top) + static_cast<float>(ti) * kTrackRowH - trackScrollY;
            if (y0 + kTrackRowH < static_cast<float>(rTrackList.top) || y0 > static_cast<float>(rTrackList.bottom)) continue;

            const auto& tr = tracks_[static_cast<size_t>(ti)];
            const bool isActive = (tr.songTrackIdx == activeSongTrack);
            const bool isPlayable = (tr.playableIdx >= 0);

            Gdiplus::SolidBrush rowBg(isActive ? Gdiplus::Color(255, 72, 80, 98)
                                               : ((ti & 1) ? Gdiplus::Color(255, 44, 47, 55) : Gdiplus::Color(255, 40, 43, 50)));
            g.FillRectangle(&rowBg, static_cast<float>(rTrackList.left), y0,
                            static_cast<float>(rTrackList.right - rTrackList.left), kTrackRowH);
            g.DrawLine(&rowSep, static_cast<float>(rTrackList.left), y0 + kTrackRowH - 0.5f,
                       static_cast<float>(rTrackList.right), y0 + kTrackRowH - 0.5f);

            Gdiplus::Color tagCol = isPlayable ? Gdiplus::Color(255, 118, 178, 245) : Gdiplus::Color(255, 118, 122, 134);
            if (tr.kindTag == L"DRM") tagCol = Gdiplus::Color(255, 180, 130, 100);
            Gdiplus::SolidBrush tagBr(tagCol);
            g.DrawString(tr.kindTag.c_str(), -1, fonts_.uiTiny.get(),
                         Gdiplus::RectF(static_cast<float>(rTrackList.left + 6), y0, 28.0f, kTrackRowH), &fmtLeft, &tagBr);

            std::wstring lbl = std::to_wstring(ti + 1) + L". " + tr.nameW;
            Gdiplus::SolidBrush nameBr(isActive ? Gdiplus::Color(255, 246, 248, 255)
                                                : (isPlayable ? Gdiplus::Color(255, 205, 210, 222)
                                                              : Gdiplus::Color(255, 125, 130, 144)));
            g.DrawString(lbl.c_str(), -1, isActive ? fonts_.uiBold.get() : fonts_.uiTiny.get(),
                         Gdiplus::RectF(static_cast<float>(rTrackList.left + 36), y0,
                                        static_cast<float>(rTrackList.right - rTrackList.left - 116), kTrackRowH),
                         &fmtLeft, &nameBr);

            if (isActive) {
                Gdiplus::SolidBrush eyeBr(Gdiplus::Color(255, 110, 210, 255));
                g.FillEllipse(&eyeBr, static_cast<float>(rTrackList.right - 78), y0 + 7.5f, 7.0f, 7.0f);
            }
            const float vx0 = static_cast<float>(rTrackList.right - 64);
            const float vy = y0 + kTrackRowH * 0.5f;
            Gdiplus::Pen volTrackPen(Gdiplus::Color(255, 28, 30, 36), 3.0f);
            g.DrawLine(&volTrackPen, vx0, vy, vx0 + 50.0f, vy);
            Gdiplus::SolidBrush knobBr(isActive ? Gdiplus::Color(255, 220, 226, 238) : Gdiplus::Color(255, 135, 142, 156));
            g.FillRectangle(&knobBr, vx0 + (isActive ? 34.0f : 26.0f), vy - 5.0f, 4.0f, 10.0f);
        }
        g.ResetClip();

        // Master row
        Gdiplus::SolidBrush masterBg(Gdiplus::Color(255, 34, 37, 44));
        fillRect(g, masterBg, rMasterRow);
        g.DrawLine(&rowSep, static_cast<float>(rMasterRow.left), static_cast<float>(rMasterRow.top),
                   static_cast<float>(rMasterRow.right), static_cast<float>(rMasterRow.top));
        g.DrawString(L"Master", -1, fonts_.uiTiny.get(),
                     Gdiplus::RectF(static_cast<float>(rMasterRow.left + 10), static_cast<float>(rMasterRow.top),
                                    80.0f, static_cast<float>(rMasterRow.bottom - rMasterRow.top)),
                     &fmtLeft, &hdrTxt);
        {
            const float mx0 = static_cast<float>(rMasterRow.right - 130);
            const float my0 = static_cast<float>(rMasterRow.top + 6);
            const float mw = 116.0f, mh = 10.0f;
            Gdiplus::SolidBrush mBg(Gdiplus::Color(255, 22, 24, 30));
            g.FillRectangle(&mBg, mx0, my0, mw, mh);
            const float lvl = static_cast<float>(std::clamp(masterPeak, 0.0, 1.0));
            Gdiplus::SolidBrush mFill(lvl > 0.85f ? Gdiplus::Color(255, 235, 80, 65) : Gdiplus::Color(255, 72, 198, 136));
            g.FillRectangle(&mFill, mx0 + 1.0f, my0 + 1.0f, (mw - 2.0f) * lvl, mh - 2.0f);
        }

        Gdiplus::Pen vDiv(Gdiplus::Color(255, 24, 26, 32), 1.5f);
        g.DrawLine(&vDiv, static_cast<float>(rTrackHdr.right), static_cast<float>(rGlobal.top),
                   static_cast<float>(rTrackHdr.right), static_cast<float>(rGlobal.bottom));

        if (!song || song->masterBars.empty()) return;

        const int nBars = static_cast<int>(song->masterBars.size());
        const int firstCol = std::max(0, static_cast<int>(gridScrollX / kGridCellW));
        const int lastCol  = std::min(nBars - 1, firstCol + static_cast<int>((rGridBody.right - rGridBody.left) / kGridCellW) + 2);

        // Compute selected master bar range for Global View loop highlight
        int selMasterMin = -1, selMasterMax = -1;
        if (hasSelection && tab && !tab->bars.empty()) {
            const int a = std::clamp(selMinBar(), 0, static_cast<int>(tab->bars.size()) - 1);
            const int b = std::clamp(selMaxBar(), 0, static_cast<int>(tab->bars.size()) - 1);
            selMasterMin = tab->bars[static_cast<size_t>(a)].master;
            selMasterMax = tab->bars[static_cast<size_t>(b)].master;
            for (int i = a; i <= b; ++i) {
                selMasterMin = std::min(selMasterMin, tab->bars[static_cast<size_t>(i)].master);
                selMasterMax = std::max(selMasterMax, tab->bars[static_cast<size_t>(i)].master);
            }
        }

        // Measure number ruler
        g.SetClip(Gdiplus::RectF(static_cast<float>(rGridHdr.left), static_cast<float>(rGridHdr.top),
                                 static_cast<float>(rGridHdr.right - rGridHdr.left),
                                 static_cast<float>(rGridHdr.bottom - rGridHdr.top)));
        if (selMasterMin >= 0 && selMasterMax >= selMasterMin) {
            const float sx0 = static_cast<float>(rGridHdr.left) + static_cast<float>(selMasterMin) * kGridCellW - gridScrollX;
            const float sw  = static_cast<float>(selMasterMax - selMasterMin + 1) * kGridCellW;
            Gdiplus::SolidBrush loopHdrBr(loopCfg.enabled ? Gdiplus::Color(150, 52, 132, 232) : Gdiplus::Color(80, 72, 128, 200));
            g.FillRectangle(&loopHdrBr, sx0, static_cast<float>(rGridHdr.top), sw, static_cast<float>(rGridHdr.bottom - rGridHdr.top));
        }
        for (int c = firstCol; c <= lastCol; ++c) {
            if (c == 0 || ((c + 1) % 4 == 0)) {
                const float cx = static_cast<float>(rGridHdr.left) + static_cast<float>(c) * kGridCellW - gridScrollX;
                std::wstring num = std::to_wstring(c + 1);
                g.DrawString(num.c_str(), -1, fonts_.uiTiny.get(),
                             Gdiplus::RectF(cx, static_cast<float>(rGridHdr.top), 36.0f, static_cast<float>(rGridHdr.bottom - rGridHdr.top)),
                             &fmtLeft, &hdrTxt);
            }
        }
        g.ResetClip();

        // Measure activity grid body
        g.SetClip(Gdiplus::RectF(static_cast<float>(rGridBody.left), static_cast<float>(rGridBody.top),
                                 static_cast<float>(rGridBody.right - rGridBody.left),
                                 static_cast<float>(rGridBody.bottom - rGridBody.top)));

        Gdiplus::SolidBrush gridBg(Gdiplus::Color(255, 48, 52, 60));
        fillRect(g, gridBg, rGridBody);

        for (int ti = 0; ti < static_cast<int>(tracks_.size()); ++ti) {
            if (tracks_[static_cast<size_t>(ti)].songTrackIdx == activeSongTrack) {
                const float y0 = static_cast<float>(rGridBody.top) + static_cast<float>(ti) * kTrackRowH - trackScrollY;
                Gdiplus::SolidBrush actRowBr(Gdiplus::Color(255, 64, 70, 84));
                g.FillRectangle(&actRowBr, static_cast<float>(rGridBody.left), y0,
                                static_cast<float>(rGridBody.right - rGridBody.left), kTrackRowH);
                break;
            }
        }
        if (selMasterMin >= 0 && selMasterMax >= selMasterMin) {
            const float sx0 = static_cast<float>(rGridBody.left) + static_cast<float>(selMasterMin) * kGridCellW - gridScrollX;
            const float sw  = static_cast<float>(selMasterMax - selMasterMin + 1) * kGridCellW;
            Gdiplus::SolidBrush loopBodyBr(loopCfg.enabled ? Gdiplus::Color(70, 56, 152, 255) : Gdiplus::Color(38, 72, 128, 200));
            g.FillRectangle(&loopBodyBr, sx0, static_cast<float>(rGridBody.top), sw, static_cast<float>(rGridBody.bottom - rGridBody.top));
        }
        if (curMasterBar >= firstCol && curMasterBar <= lastCol) {
            const float cx = static_cast<float>(rGridBody.left) + static_cast<float>(curMasterBar) * kGridCellW - gridScrollX;
            Gdiplus::SolidBrush colHi(Gdiplus::Color(48, 120, 180, 255));
            g.FillRectangle(&colHi, cx, static_cast<float>(rGridBody.top), kGridCellW,
                            static_cast<float>(rGridBody.bottom - rGridBody.top));
        }

        Gdiplus::Pen gridPen(Gdiplus::Color(255, 60, 64, 74), 1.0f);
        Gdiplus::Pen gridMajorPen(Gdiplus::Color(255, 76, 80, 92), 1.0f);
        for (int c = firstCol; c <= lastCol + 1; ++c) {
            const float cx = static_cast<float>(rGridBody.left) + static_cast<float>(c) * kGridCellW - gridScrollX;
            g.DrawLine((c % 4 == 0) ? &gridMajorPen : &gridPen, cx, static_cast<float>(rGridBody.top),
                       cx, static_cast<float>(rGridBody.bottom));
        }
        for (int ti = 0; ti <= static_cast<int>(tracks_.size()); ++ti) {
            const float y0 = static_cast<float>(rGridBody.top) + static_cast<float>(ti) * kTrackRowH - trackScrollY;
            if (y0 < static_cast<float>(rGridBody.top) - 1.0f || y0 > static_cast<float>(rGridBody.bottom) + 1.0f) continue;
            g.DrawLine(&gridPen, static_cast<float>(rGridBody.left), y0, static_cast<float>(rGridBody.right), y0);
        }

        Gdiplus::SolidBrush redBlock(Gdiplus::Color(255, 238, 34, 24));
        Gdiplus::SolidBrush cursorOuter(Gdiplus::Color(255, 255, 195, 70));
        Gdiplus::SolidBrush cursorInner(Gdiplus::Color(255, 14, 16, 20));

        for (int ti = 0; ti < static_cast<int>(tracks_.size()); ++ti) {
            const float y0 = static_cast<float>(rGridBody.top) + static_cast<float>(ti) * kTrackRowH - trackScrollY;
            if (y0 + kTrackRowH < static_cast<float>(rGridBody.top) || y0 > static_cast<float>(rGridBody.bottom)) continue;

            const auto& tr = tracks_[static_cast<size_t>(ti)];
            const bool isActive = (tr.songTrackIdx == activeSongTrack);
            for (int c = firstCol; c <= lastCol; ++c) {
                const float cx = static_cast<float>(rGridBody.left) + static_cast<float>(c) * kGridCellW - gridScrollX;
                if (c < static_cast<int>(tr.barHasNotes.size()) && tr.barHasNotes[static_cast<size_t>(c)]) {
                    g.FillRectangle(&redBlock, cx + 0.5f, y0 + 1.0f, kGridCellW - 1.0f, kTrackRowH - 2.0f);
                }
                if (isActive && c == curMasterBar) {
                    g.FillRectangle(&cursorOuter, cx + 1.0f, y0 + 1.5f, kGridCellW - 2.0f, kTrackRowH - 3.0f);
                    g.FillRectangle(&cursorInner, cx + 3.0f, y0 + 3.5f, kGridCellW - 6.0f, kTrackRowH - 7.0f);
                }
            }
        }
        g.ResetClip();

        // Horizontal scrollbar
        Gdiplus::SolidBrush hsbBg(Gdiplus::Color(255, 32, 35, 42));
        fillRect(g, hsbBg, rGridScrollH);
        const float maxGX = maxGridScrollX(song);
        if (maxGX > 1.0f) {
            const float trackW = static_cast<float>(rGridScrollH.right - rGridScrollH.left);
            const float viewW = static_cast<float>(rGridBody.right - rGridBody.left);
            const float totalW = viewW + maxGX;
            const float thumbW = std::max(28.0f, trackW * (viewW / std::max(1.0f, totalW)));
            const float thumbX = static_cast<float>(rGridScrollH.left) + (gridScrollX / maxGX) * (trackW - thumbW);
            RECT rThumb = {static_cast<int>(thumbX) + 1, rGridScrollH.top + 2,
                           static_cast<int>(thumbX + thumbW) - 1, rGridScrollH.bottom - 2};
            fillRoundRect(g, rThumb, 3.0f,
                          draggingGridH ? Gdiplus::Color(255, 140, 148, 164) : Gdiplus::Color(255, 92, 98, 112),
                          Gdiplus::Color(255, 112, 118, 134));
        }

        // Section markers strip
        fillRect(g, masterBg, rMarkerRow);
        g.SetClip(Gdiplus::RectF(static_cast<float>(rMarkerRow.left), static_cast<float>(rMarkerRow.top),
                                 static_cast<float>(rMarkerRow.right - rMarkerRow.left),
                                 static_cast<float>(rMarkerRow.bottom - rMarkerRow.top)));
        Gdiplus::SolidBrush mkTagBr(Gdiplus::Color(255, 188, 194, 208));
        Gdiplus::SolidBrush mkDotBr(Gdiplus::Color(255, 220, 224, 232));
        for (int c = firstCol; c <= lastCol; ++c) {
            const auto& mb = song->masterBars[static_cast<size_t>(c)];
            if (mb.marker.empty()) continue;
            const float cx = static_cast<float>(rMarkerRow.left) + static_cast<float>(c) * kGridCellW - gridScrollX;
            g.FillRectangle(&mkDotBr, cx + 2.0f, static_cast<float>(rMarkerRow.top + 7), 5.0f, 8.0f);
            std::wstring mk = widenStr(mb.marker, song->legacyEncoding);
            g.DrawString(mk.c_str(), -1, fonts_.uiTiny.get(),
                         Gdiplus::RectF(cx + 10.0f, static_cast<float>(rMarkerRow.top), 140.0f,
                                        static_cast<float>(rMarkerRow.bottom - rMarkerRow.top)),
                         &fmtLeft, &mkTagBr);
        }
        g.ResetClip();
    }

    // ---- 4. Guitar Pro-Style Speed Dropdown Menu & Custom Progressive Trainer Panel ----
    RECT computeSpeedMenuRect() const {
        const int w = 224;
        const int h = kNumSpeedPresets * 24 + 8 + 28 + 8 + 28 + 12;
        int left = rBtnSpeed.left;
        if (left + w > rRoot.right - 8) left = rRoot.right - 8 - w;
        left = std::max<int>(rRoot.left + 8, left);
        const int top = rToolbar.bottom + 2;
        return {left, top, left + w, top + h};
    }

    RECT speedMenuRowRect(int idx) const {
        const RECT m = computeSpeedMenuRect();
        int y = m.top + 6;
        if (idx < kNumSpeedPresets) {
            y += idx * 24;
            return {m.left + 4, y, m.right - 4, y + 24};
        }
        y += kNumSpeedPresets * 24 + 8;
        if (idx == kNumSpeedPresets) {
            return {m.left + 4, y, m.right - 4, y + 28};
        }
        y += 28 + 8;
        return {m.left + 4, y, m.right - 4, y + 28};
    }

    int hitTestSpeedMenuRow(int mx, int my) const {
        POINT pt{mx, my};
        for (int i = 0; i < kNumSpeedPresets + 2; ++i) {
            RECT r = speedMenuRowRect(i);
            if (PtInRect(&r, pt)) return i;
        }
        return -1;
    }

    std::wstring formatProgressiveLabel() const {
        wchar_t buf[64];
        const int s0 = static_cast<int>(std::round(loopCfg.startSpeed * 100.0));
        const int s1 = static_cast<int>(std::round(loopCfg.endSpeed * 100.0));
        const int st = static_cast<int>(std::round(loopCfg.stepSpeed * 100.0));
        std::swprintf(buf, 64, L"%d%% \u2192 %d%% (+%d%% %dx)", s0, s1, st, loopCfg.repeatsPerStep);
        return buf;
    }

    void paintSpeedDropdown(Gdiplus::Graphics& g, double liveSpeed) {
        rSpeedMenu_ = computeSpeedMenuRect();
        // Shadow
        Gdiplus::SolidBrush shBr(Gdiplus::Color(115, 0, 0, 0));
        g.FillRectangle(&shBr, static_cast<float>(rSpeedMenu_.left + 4), static_cast<float>(rSpeedMenu_.top + 5),
                        static_cast<float>(rSpeedMenu_.right - rSpeedMenu_.left),
                        static_cast<float>(rSpeedMenu_.bottom - rSpeedMenu_.top));
        fillRoundRect(g, rSpeedMenu_, 5.0f, Gdiplus::Color(255, 32, 36, 44), Gdiplus::Color(255, 76, 84, 100));

        const Gdiplus::Color txtCol(255, 232, 236, 246);
        const Gdiplus::Color checkCol(255, 110, 186, 255);
        Gdiplus::SolidBrush hoverBr(Gdiplus::Color(255, 52, 92, 152));
        Gdiplus::Pen sepPen(Gdiplus::Color(255, 58, 64, 78), 1.0f);

        for (int i = 0; i < kNumSpeedPresets; ++i) {
            RECT rr = speedMenuRowRect(i);
            if (hoverMenuIdx == i) {
                fillRoundRect(g, rr, 3.0f, Gdiplus::Color(255, 52, 92, 152), Gdiplus::Color(255, 74, 126, 198));
            }
            const bool isCur = !loopCfg.progressive && std::abs(liveSpeed - kSpeedPresets[i]) < 0.005;
            if (isCur) {
                RECT rc = {rr.left + 8, rr.top, rr.left + 26, rr.bottom};
                drawCenteredText(g, rc, L"\u2713", fonts_.uiBold.get(), checkCol);
            }
            wchar_t lbl[16];
            std::swprintf(lbl, 16, L"%.0f%%", kSpeedPresets[i] * 100.0);
            RECT rt = {rr.left + 32, rr.top, rr.right - 8, rr.bottom};
            drawLeftText(g, rt, lbl, fonts_.uiReg.get(), txtCol);
        }

        // Divider 1
        {
            const int ySep = speedMenuRowRect(kNumSpeedPresets).top - 4;
            g.DrawLine(&sepPen, static_cast<float>(rSpeedMenu_.left + 8), static_cast<float>(ySep),
                       static_cast<float>(rSpeedMenu_.right - 8), static_cast<float>(ySep));
        }

        // Progressive Speed Trainer row
        {
            const int idx = kNumSpeedPresets;
            RECT rr = speedMenuRowRect(idx);
            if (hoverMenuIdx == idx) {
                fillRoundRect(g, rr, 3.0f, Gdiplus::Color(255, 52, 92, 152), Gdiplus::Color(255, 74, 126, 198));
            }
            if (loopCfg.progressive) {
                RECT rc = {rr.left + 8, rr.top, rr.left + 26, rr.bottom};
                drawCenteredText(g, rc, L"\u2713", fonts_.uiBold.get(), checkCol);
            }
            RECT rt = {rr.left + 32, rr.top, rr.right - 8, rr.bottom};
            drawLeftText(g, rt, formatProgressiveLabel(), fonts_.uiBold.get(),
                         loopCfg.progressive ? Gdiplus::Color(255, 160, 215, 255) : txtCol);
        }

        // Divider 2
        {
            const int ySep = speedMenuRowRect(kNumSpeedPresets + 1).top - 4;
            g.DrawLine(&sepPen, static_cast<float>(rSpeedMenu_.left + 8), static_cast<float>(ySep),
                       static_cast<float>(rSpeedMenu_.right - 8), static_cast<float>(ySep));
        }

        // Custom values...
        {
            const int idx = kNumSpeedPresets + 1;
            RECT rr = speedMenuRowRect(idx);
            if (hoverMenuIdx == idx) {
                fillRoundRect(g, rr, 3.0f, Gdiplus::Color(255, 52, 92, 152), Gdiplus::Color(255, 74, 126, 198));
            }
            RECT rt = {rr.left + 32, rr.top, rr.right - 8, rr.bottom};
            drawLeftText(g, rt, L"Custom values...", fonts_.uiReg.get(), txtCol);
        }
    }

    TabViewAction handleSpeedMenuClick(int mx, int my, const pg::tab::CompiledTab* tab) {
        const int row = hitTestSpeedMenuRow(mx, my);
        speedMenuOpen = false;
        hoverMenuIdx = -1;
        if (row < 0) return {};

        if (row < kNumSpeedPresets) {
            fixedSpeed = kSpeedPresets[row];
            loopCfg.progressive = false;
            return {TabViewActionKind::SetSpeed, fixedSpeed};
        }
        if (row == kNumSpeedPresets) {
            // Toggle progressive speed trainer (auto-enables loop when turned on)
            loopCfg.progressive = !loopCfg.progressive;
            if (loopCfg.progressive) {
                loopCfg.enabled = true;
            }
            TabViewAction act;
            act.kind = TabViewActionKind::SetLoop;
            act.loop = buildLoopSettings(tab);
            act.resetProgress = loopCfg.progressive;
            return act;
        }
        // Custom values...
        customSpeedOpen = true;
        customProgressiveTab = true;
        return {};
    }

    RECT computeCustomPanelRect() const {
        const int w = 316;
        const int h = 286;
        int left = rBtnSpeed.right - w + 20;
        if (left + w > rRoot.right - 8) left = rRoot.right - 8 - w;
        left = std::max<int>(rRoot.left + 8, left);
        const int top = rToolbar.bottom + 4;
        return {left, top, left + w, top + h};
    }

    struct CustomPanelRects {
        RECT panel{}, btnClose{};
        RECT tabFixed{}, tabProg{};
        // Fixed tab
        RECT fixMinus{}, fixVal{}, fixPlus{}, fixSlider{}, fixReset100{};
        // Progressive tab (4 stepper rows: Start, Target, Step, Repeats)
        RECT rowMinus[4]{}, rowVal[4]{}, rowPlus[4]{};
        RECT btnReset{}, btnApply{};
    };

    CustomPanelRects layoutCustomPanel() const {
        CustomPanelRects r{};
        r.panel = computeCustomPanelRect();
        const int x0 = r.panel.left + 14;
        const int x1 = r.panel.right - 14;
        const int w = x1 - x0;
        r.btnClose = {r.panel.right - 30, r.panel.top + 8, r.panel.right - 8, r.panel.top + 28};

        const int tabY = r.panel.top + 36;
        const int halfW = (w - 6) / 2;
        r.tabFixed = {x0, tabY, x0 + halfW, tabY + 26};
        r.tabProg  = {x0 + halfW + 6, tabY, x1, tabY + 26};

        // Fixed speed controls
        const int fy = tabY + 46;
        r.fixMinus    = {x1 - 122, fy, x1 - 92, fy + 26};
        r.fixVal      = {x1 - 88,  fy, x1 - 34, fy + 26};
        r.fixPlus     = {x1 - 30,  fy, x1,      fy + 26};
        r.fixSlider   = {x0, fy + 44, x1, fy + 70};
        r.fixReset100 = {x0, r.panel.bottom - 40, x0 + 110, r.panel.bottom - 12};

        // Progressive trainer 4 rows
        int py = tabY + 38;
        for (int i = 0; i < 4; ++i) {
            r.rowMinus[i] = {x1 - 118, py, x1 - 90, py + 24};
            r.rowVal[i]   = {x1 - 86,  py, x1 - 32, py + 24};
            r.rowPlus[i]  = {x1 - 28,  py, x1,      py + 24};
            py += 32;
        }
        r.btnReset = {x0, r.panel.bottom - 40, x0 + 112, r.panel.bottom - 12};
        r.btnApply = {x1 - 152, r.panel.bottom - 40, x1, r.panel.bottom - 12};
        return r;
    }

    double fixedSpeedFromCustomSlider(int mx) const {
        const double u = std::clamp(static_cast<double>(mx - rCustomSlider_.left) /
                                    std::max(1, static_cast<int>(rCustomSlider_.right - rCustomSlider_.left)), 0.0, 1.0);
        return std::round((kSpeedMin + u * (kSpeedMax - kSpeedMin)) * 20.0) / 20.0;
    }

    void paintCustomSpeedPanel(Gdiplus::Graphics& g, double liveSpeed, int liveLoopPass) {
        const auto cr = layoutCustomPanel();
        rCustomPanel_ = cr.panel;
        rCustomSlider_ = cr.fixSlider;

        Gdiplus::SolidBrush shBr(Gdiplus::Color(135, 0, 0, 0));
        g.FillRectangle(&shBr, static_cast<float>(cr.panel.left + 5), static_cast<float>(cr.panel.top + 6),
                        static_cast<float>(cr.panel.right - cr.panel.left),
                        static_cast<float>(cr.panel.bottom - cr.panel.top));
        fillRoundRect(g, cr.panel, 6.0f, Gdiplus::Color(255, 34, 38, 46), Gdiplus::Color(255, 84, 92, 110));

        const Gdiplus::Color txtOn(255, 238, 242, 250);
        const Gdiplus::Color txtSub(255, 178, 186, 202);
        const Gdiplus::Color btnBg(255, 50, 56, 68);
        const Gdiplus::Color btnBd(255, 80, 88, 104);
        const Gdiplus::Color blueBg(255, 52, 122, 208);
        const Gdiplus::Color blueBd(255, 102, 170, 246);

        RECT rHdr = {cr.panel.left + 14, cr.panel.top + 6, cr.panel.right - 34, cr.panel.top + 30};
        drawLeftText(g, rHdr, L"Relative Speed & Loop Trainer", fonts_.uiBold.get(), txtOn);
        fillRoundRect(g, cr.btnClose, 3.0f, btnBg, btnBd);
        drawCenteredText(g, cr.btnClose, L"\u00D7", fonts_.uiBold.get(), txtOn);

        // Mode tabs
        fillRoundRect(g, cr.tabFixed, 4.0f, !customProgressiveTab ? blueBg : btnBg, !customProgressiveTab ? blueBd : btnBd);
        drawCenteredText(g, cr.tabFixed, L"Fixed Speed", fonts_.uiBold.get(), txtOn);
        fillRoundRect(g, cr.tabProg, 4.0f, customProgressiveTab ? blueBg : btnBg, customProgressiveTab ? blueBd : btnBd);
        drawCenteredText(g, cr.tabProg, L"Progressive Loop", fonts_.uiBold.get(), txtOn);

        if (!customProgressiveTab) {
            RECT rLbl = {cr.panel.left + 14, cr.fixMinus.top, cr.fixMinus.left - 8, cr.fixMinus.bottom};
            drawLeftText(g, rLbl, L"Playback Speed", fonts_.uiReg.get(), txtOn);

            fillRoundRect(g, cr.fixMinus, 4.0f, btnBg, btnBd);
            drawCenteredText(g, cr.fixMinus, L"-", fonts_.uiBold.get(), txtOn);
            fillRoundRect(g, cr.fixVal, 4.0f, Gdiplus::Color(255, 24, 27, 34), btnBd);
            wchar_t vBuf[24];
            std::swprintf(vBuf, 24, L"%.0f%%", fixedSpeed * 100.0);
            drawCenteredText(g, cr.fixVal, vBuf, fonts_.uiBold.get(), txtOn);
            fillRoundRect(g, cr.fixPlus, 4.0f, btnBg, btnBd);
            drawCenteredText(g, cr.fixPlus, L"+", fonts_.uiBold.get(), txtOn);

            // Slider
            fillRoundRect(g, cr.fixSlider, 4.0f, Gdiplus::Color(255, 24, 27, 34), btnBd);
            const double sv = std::clamp((fixedSpeed - kSpeedMin) / (kSpeedMax - kSpeedMin), 0.0, 1.0);
            RECT rFill = {cr.fixSlider.left + 2, cr.fixSlider.top + 2,
                          cr.fixSlider.left + 2 + static_cast<int>((cr.fixSlider.right - cr.fixSlider.left - 4) * sv),
                          cr.fixSlider.bottom - 2};
            if (rFill.right > rFill.left + 2) {
                fillRoundRect(g, rFill, 3.0f, blueBg, blueBd);
            }
            drawCenteredText(g, cr.fixSlider, L"25%  \u2014  Drag to adjust  \u2014  150%", fonts_.uiTiny.get(), txtOn);

            fillRoundRect(g, cr.fixReset100, 4.0f, btnBg, btnBd);
            drawCenteredText(g, cr.fixReset100, L"Reset 100%", fonts_.uiReg.get(), txtOn);

            fillRoundRect(g, cr.btnApply, 4.0f, blueBg, blueBd);
            drawCenteredText(g, cr.btnApply, L"Apply Speed", fonts_.uiBold.get(), txtOn);
        } else {
            const wchar_t* labels[4] = {L"Start speed", L"Target speed", L"Step increase", L"Repeat each step"};
            wchar_t vals[4][24];
            std::swprintf(vals[0], 24, L"%.0f%%", loopCfg.startSpeed * 100.0);
            std::swprintf(vals[1], 24, L"%.0f%%", loopCfg.endSpeed * 100.0);
            std::swprintf(vals[2], 24, L"+%.0f%%", loopCfg.stepSpeed * 100.0);
            std::swprintf(vals[3], 24, L"%dx", loopCfg.repeatsPerStep);

            for (int i = 0; i < 4; ++i) {
                RECT rLbl = {cr.panel.left + 14, cr.rowMinus[i].top, cr.rowMinus[i].left - 6, cr.rowMinus[i].bottom};
                drawLeftText(g, rLbl, labels[i], fonts_.uiReg.get(), txtOn);

                fillRoundRect(g, cr.rowMinus[i], 4.0f, btnBg, btnBd);
                drawCenteredText(g, cr.rowMinus[i], L"-", fonts_.uiBold.get(), txtOn);
                fillRoundRect(g, cr.rowVal[i], 4.0f, Gdiplus::Color(255, 24, 27, 34), btnBd);
                drawCenteredText(g, cr.rowVal[i], vals[i], fonts_.uiBold.get(), txtOn);
                fillRoundRect(g, cr.rowPlus[i], 4.0f, btnBg, btnBd);
                drawCenteredText(g, cr.rowPlus[i], L"+", fonts_.uiBold.get(), txtOn);
            }

            // Summary + live progress
            RECT rInfo = {cr.panel.left + 14, cr.rowMinus[3].bottom + 10, cr.panel.right - 14, cr.btnApply.top - 6};
            std::wstring summary = formatProgressiveLabel();
            if (loopCfg.progressive) {
                wchar_t liveBuf[48];
                std::swprintf(liveBuf, 48, L"\nActive: %.0f%%  (Pass %d/%d)", liveSpeed * 100.0, liveLoopPass + 1, loopCfg.repeatsPerStep);
                summary += liveBuf;
            } else {
                summary += hasSelection ? L"\nLoops selected bars & ramps speed" : L"\nTip: drag across bars to pick a loop";
            }
            Gdiplus::StringFormat fmtSum;
            fmtSum.SetAlignment(Gdiplus::StringAlignmentCenter);
            fmtSum.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            Gdiplus::SolidBrush sumBr(loopCfg.progressive ? Gdiplus::Color(255, 130, 212, 255) : txtSub);
            g.DrawString(summary.c_str(), -1, fonts_.uiTiny.get(),
                         Gdiplus::RectF(static_cast<float>(rInfo.left), static_cast<float>(rInfo.top),
                                        static_cast<float>(rInfo.right - rInfo.left),
                                        static_cast<float>(rInfo.bottom - rInfo.top)),
                         &fmtSum, &sumBr);

            fillRoundRect(g, cr.btnReset, 4.0f, btnBg, btnBd);
            drawCenteredText(g, cr.btnReset, L"Reset Speed", fonts_.uiReg.get(), txtOn);

            fillRoundRect(g, cr.btnApply, 4.0f,
                          loopCfg.progressive ? Gdiplus::Color(255, 42, 140, 96) : blueBg,
                          loopCfg.progressive ? Gdiplus::Color(255, 86, 210, 152) : blueBd);
            drawCenteredText(g, cr.btnApply, loopCfg.progressive ? L"Restart Trainer" : L"Enable Trainer", fonts_.uiBold.get(), txtOn);
        }
    }

    static double stepChoiceAdjust(double cur, int dir) {
        int best = 0;
        double bestErr = 1e9;
        for (int i = 0; i < kNumStepChoices; ++i) {
            const double e = std::abs(kStepChoices[i] - cur);
            if (e < bestErr) { bestErr = e; best = i; }
        }
        const int next = std::clamp(best + dir, 0, kNumStepChoices - 1);
        return kStepChoices[next];
    }

    TabViewAction handleCustomPanelMouseDown(int mx, int my, const pg::tab::CompiledTab* tab) {
        POINT pt{mx, my};
        const auto cr = layoutCustomPanel();
        auto inR = [&](RECT r) { return PtInRect(&r, pt) != 0; };

        if (!inR(cr.panel) || inR(cr.btnClose)) {
            customSpeedOpen = false;
            return {};
        }
        if (inR(cr.tabFixed)) { customProgressiveTab = false; return {}; }
        if (inR(cr.tabProg))  { customProgressiveTab = true;  return {}; }

        if (!customProgressiveTab) {
            if (inR(cr.fixMinus)) {
                fixedSpeed = std::clamp(std::round((fixedSpeed - 0.05) * 20.0) / 20.0, kSpeedMin, kSpeedMax);
                loopCfg.progressive = false;
                return {TabViewActionKind::SetSpeed, fixedSpeed};
            }
            if (inR(cr.fixPlus)) {
                fixedSpeed = std::clamp(std::round((fixedSpeed + 0.05) * 20.0) / 20.0, kSpeedMin, kSpeedMax);
                loopCfg.progressive = false;
                return {TabViewActionKind::SetSpeed, fixedSpeed};
            }
            if (inR(cr.fixSlider)) {
                rCustomSlider_ = cr.fixSlider;
                draggingCustomSpeed = true;
                fixedSpeed = fixedSpeedFromCustomSlider(mx);
                loopCfg.progressive = false;
                return {TabViewActionKind::SetSpeed, fixedSpeed};
            }
            if (inR(cr.fixReset100)) {
                fixedSpeed = 1.0;
                loopCfg.progressive = false;
                return {TabViewActionKind::SetSpeed, fixedSpeed};
            }
            if (inR(cr.btnApply)) {
                loopCfg.progressive = false;
                customSpeedOpen = false;
                return {TabViewActionKind::SetSpeed, fixedSpeed};
            }
            return {};
        }

        // Progressive tab steppers
        bool changed = false;
        if (inR(cr.rowMinus[0])) { loopCfg.startSpeed = std::clamp(std::round((loopCfg.startSpeed - 0.05) * 20.0) / 20.0, kSpeedMin, kSpeedMax); changed = true; }
        if (inR(cr.rowPlus[0]))  { loopCfg.startSpeed = std::clamp(std::round((loopCfg.startSpeed + 0.05) * 20.0) / 20.0, kSpeedMin, kSpeedMax); changed = true; }
        if (inR(cr.rowMinus[1])) { loopCfg.endSpeed   = std::clamp(std::round((loopCfg.endSpeed   - 0.05) * 20.0) / 20.0, kSpeedMin, kSpeedMax); changed = true; }
        if (inR(cr.rowPlus[1]))  { loopCfg.endSpeed   = std::clamp(std::round((loopCfg.endSpeed   + 0.05) * 20.0) / 20.0, kSpeedMin, kSpeedMax); changed = true; }
        if (inR(cr.rowMinus[2])) { loopCfg.stepSpeed  = stepChoiceAdjust(loopCfg.stepSpeed, -1); changed = true; }
        if (inR(cr.rowPlus[2]))  { loopCfg.stepSpeed  = stepChoiceAdjust(loopCfg.stepSpeed, +1); changed = true; }
        if (inR(cr.rowMinus[3])) { loopCfg.repeatsPerStep = std::clamp(loopCfg.repeatsPerStep - 1, 1, 16); changed = true; }
        if (inR(cr.rowPlus[3]))  { loopCfg.repeatsPerStep = std::clamp(loopCfg.repeatsPerStep + 1, 1, 16); changed = true; }

        if (changed) {
            if (loopCfg.progressive) {
                TabViewAction act;
                act.kind = TabViewActionKind::SetLoop;
                act.loop = buildLoopSettings(tab);
                act.resetProgress = false;
                return act;
            }
            return {};
        }

        if (inR(cr.btnReset)) {
            TabViewAction act;
            act.kind = TabViewActionKind::ResetTrainer;
            return act;
        }
        if (inR(cr.btnApply)) {
            loopCfg.progressive = true;
            loopCfg.enabled = true;
            customSpeedOpen = false;
            TabViewAction act;
            act.kind = TabViewActionKind::SetLoop;
            act.loop = buildLoopSettings(tab);
            act.resetProgress = true;
            return act;
        }
        return {};
    }
};

} // namespace pg::ui
