#pragma once

// Guitar Pro-style Tab Player view:
//   - Top transport & title bar (Open, Play/Pause, Stop, Follow, Song Title, Speed, 1-Page / 2-Page)
//   - Upper white-paper multi-page score canvas (Standard Notation + TAB dual staff, 2-up / 1-up)
//   - Bottom dark Global View (Track list + vibrant red measure-activity grid + playhead + markers)

#include "tab/tab_compiler.h"
#include "tab/tab_model.h"

#include <algorithm>
#include <array>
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
    SetSpeed
};

struct TabViewAction {
    TabViewActionKind kind = TabViewActionKind::None;
    double value = 0.0;
    int index = 0;
    int masterBar = 0;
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
    RECT rBtnZoomOut{};
    RECT rZoomLabel{};
    RECT rBtnZoomIn{};
    RECT rBtnLayout{};
    RECT rSliderSpeed{};

    bool twoPageMode = true;
    bool autoFollow = true;
    float zoom = 1.0f;
    float scrollY = 0.0f;
    float maxScrollY = 0.0f;
    float trackScrollY = 0.0f;
    float gridScrollX = 0.0f;

    void adjustZoom(float delta) {
        setZoom(zoom + delta);
    }

    void setZoom(float z) {
        const float clamped = std::clamp(std::round(z * 20.0f) / 20.0f, 0.65f, 2.00f);
        if (std::abs(clamped - zoom) > 0.001f) {
            zoom = clamped;
            cachedTab_ = nullptr;
        }
    }

    bool draggingSpeed = false;
    bool draggingScrollV = false;
    bool draggingGridH = false;
    float dragAnchorOffset = 0.0f;

    void destroy() { fonts_.destroy(); }

    void onSongChanged(const pg::tab::Song* song, const std::vector<int>& playable) {
        tracks_.clear();
        scrollY = 0.0f;
        trackScrollY = 0.0f;
        gridScrollX = 0.0f;
        cachedTab_ = nullptr;
        lastFollowedBar_ = -1;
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
        lastFollowedBar_ = -1;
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
        rBtnOpen   = {x, by0, x + 94, by1}; x += 100;
        rBtnPlay   = {x, by0, x + 76, by1}; x += 82;
        rBtnStop   = {x, by0, x + 58, by1}; x += 64;
        rBtnFollow = {x, by0, x + 76, by1};

        int rx = rToolbar.right - 12;
        rBtnLayout   = {rx - 68, by0, rx, by1}; rx -= 74;
        rBtnZoomIn   = {rx - 26, by0, rx, by1}; rx -= 28;
        rZoomLabel   = {rx - 44, by0, rx, by1}; rx -= 46;
        rBtnZoomOut  = {rx - 26, by0, rx, by1}; rx -= 34;
        rSliderSpeed = {rx - 144, by0, rx, by1};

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
               double tabSpeed,
               double masterPeak) {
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

        Gdiplus::Graphics g(hdc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        paintToolbar(g, tab, titleW, artistW, fileNameW, nowSec, playing, tabSpeed, curBarIdx);
        paintSheetCanvas(g, song, tab, titleW, artistW, fileNameW, nowSec, playing, curBarIdx);
        paintGlobalView(g, song, tab, curMasterBar, masterPeak);
    }

    TabViewAction onMouseDown(int mx, int my, bool /*rightBtn*/,
                              const pg::tab::Song* song,
                              const pg::tab::CompiledTab* tab,
                              double /*tabSpeed*/) {
        POINT pt{mx, my};
        auto inR = [&](RECT r) { return PtInRect(&r, pt) != 0; };

        if (inR(rBtnOpen))   return {TabViewActionKind::OpenDialog};
        if (inR(rBtnPlay))   return {TabViewActionKind::TogglePlay};
        if (inR(rBtnStop))   return {TabViewActionKind::Stop};
        if (inR(rBtnFollow)) { autoFollow = !autoFollow; return {}; }
        if (inR(rBtnZoomOut)) { adjustZoom(-0.10f); return {}; }
        if (inR(rBtnZoomIn))  { adjustZoom(+0.10f); return {}; }
        if (inR(rZoomLabel))  { setZoom(1.0f); return {}; }
        if (inR(rBtnLayout)) { twoPageMode = !twoPageMode; cachedTab_ = nullptr; return {}; }
        if (inR(rSliderSpeed)) {
            draggingSpeed = true;
            return {TabViewActionKind::SetSpeed, speedFromMouseX(mx)};
        }

        // Vertical scrollbar for sheet canvas
        if (inR(rScrollV) && maxScrollY > 1.0f) {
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

        // Horizontal scrollbar for global grid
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

        // Click on sheet canvas -> seek to clicked bar/beat
        if (inR(rCanvas) && tab && !tab->bars.empty()) {
            const float cx = static_cast<float>(mx - rCanvas.left);
            const float cy = static_cast<float>(my - rCanvas.top) + scrollY;
            for (const auto& pg : pages_) {
                if (cx < pg.x || cx > pg.x + pg.w || cy < pg.y || cy > pg.y + pg.h) continue;
                const float px = cx - pg.x;
                const float py = cy - pg.y;
                for (int si = 0; si < pg.nSys; ++si) {
                    const auto& sys = systems_[static_cast<size_t>(pg.firstSys + si)];
                    if (py < sys.yTop - 6.0f || py > sys.yTop + sys.height + 6.0f) continue;
                    for (int bi = 0; bi < sys.nBars; ++bi) {
                        const auto& lb = layoutBars_[static_cast<size_t>(sys.firstBar + bi)];
                        if (px >= lb.x0 && px <= lb.x1) {
                            const auto& db = tab->bars[static_cast<size_t>(lb.barIdx)];
                            // Find closest beat or bar start
                            double seekT = db.t0;
                            if (db.nBeats > 0 && lb.innerX1 > lb.innerX0 + 4.0f) {
                                const double frac = std::clamp(static_cast<double>(px - lb.innerX0) / (lb.innerX1 - lb.innerX0), 0.0, 1.0);
                                const double tick = db.tick0 + frac * (db.tick1 - db.tick0);
                                int bestK = 0;
                                double bestDist = 1e18;
                                for (int k = 0; k < db.nBeats; ++k) {
                                    const auto& bt = tab->beats[static_cast<size_t>(db.firstBeat + k)];
                                    const double d = std::abs(bt.tick - tick);
                                    if (d < bestDist) { bestDist = d; bestK = k; }
                                }
                                seekT = tab->beats[static_cast<size_t>(db.firstBeat + bestK)].t0;
                            }
                            return {TabViewActionKind::SeekTime, seekT};
                        }
                    }
                }
            }
            return {};
        }

        // Click on track list -> switch active playable track
        if (inR(rTrackList) && !tracks_.empty()) {
            const int row = static_cast<int>((static_cast<float>(my - rTrackList.top) + trackScrollY) / kTrackRowH);
            if (row >= 0 && row < static_cast<int>(tracks_.size())) {
                if (tracks_[static_cast<size_t>(row)].playableIdx >= 0) {
                    return {TabViewActionKind::SelectPlayableTrack, 0.0, tracks_[static_cast<size_t>(row)].playableIdx};
                }
            }
            return {};
        }

        // Click on global measure grid -> seek to master bar (and switch track if playable)
        if ((inR(rGridBody) || inR(rGridHdr)) && song && !song->masterBars.empty()) {
            const int col = static_cast<int>((static_cast<float>(mx - rGridBody.left) + gridScrollX) / kGridCellW);
            const int mBar = std::clamp(col, 0, static_cast<int>(song->masterBars.size()) - 1);
            if (inR(rGridBody) && !tracks_.empty()) {
                const int row = static_cast<int>((static_cast<float>(my - rGridBody.top) + trackScrollY) / kTrackRowH);
                if (row >= 0 && row < static_cast<int>(tracks_.size())) {
                    const auto& trInfo = tracks_[static_cast<size_t>(row)];
                    if (trInfo.playableIdx >= 0 && tab && trInfo.songTrackIdx != tab->trackIndex) {
                        TabViewAction act;
                        act.kind = TabViewActionKind::SelectTrackAndSeekMaster;
                        act.index = trInfo.playableIdx;
                        act.masterBar = mBar;
                        return act;
                    }
                }
            }
            if (tab) {
                double t = timeForMasterBar(tab, mBar);
                return {TabViewActionKind::SeekTime, t};
            }
        }

        return {};
    }

    TabViewAction onMouseMove(int mx, int my, const pg::tab::Song* song) {
        if (draggingSpeed) {
            return {TabViewActionKind::SetSpeed, speedFromMouseX(mx)};
        }
        if (draggingScrollV && maxScrollY > 1.0f) {
            const float trackH = static_cast<float>(rScrollV.bottom - rScrollV.top);
            const float viewH = static_cast<float>(rCanvas.bottom - rCanvas.top);
            const float totalH = viewH + maxScrollY;
            const float thumbH = std::max(28.0f, trackH * (viewH / std::max(1.0f, totalH)));
            const float thumbY = static_cast<float>(my) - dragAnchorOffset;
            const float ratio = std::clamp((thumbY - static_cast<float>(rScrollV.top)) / std::max(1.0f, trackH - thumbH), 0.0f, 1.0f);
            scrollY = ratio * maxScrollY;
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
        }
        return {};
    }

    void onMouseUp() {
        draggingSpeed = false;
        draggingScrollV = false;
        draggingGridH = false;
    }

    void onMouseWheel(int mx, int my, int wheelDelta, bool shiftDown, bool ctrlDown, const pg::tab::Song* song) {
        POINT pt{mx, my};
        const float steps = static_cast<float>(wheelDelta) / 120.0f;
        if (ctrlDown && (PtInRect(&rCanvas, pt) || PtInRect(&rScrollV, pt))) {
            adjustZoom(steps * 0.10f);
            return;
        }
        if (PtInRect(&rCanvas, pt) || PtInRect(&rScrollV, pt)) {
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

    TabViewFonts fonts_;
    std::vector<TrackRowInfo> tracks_;

    // Cached page layout
    const pg::tab::CompiledTab* cachedTab_ = nullptr;
    int cachedCanvasW_ = 0;
    bool cachedTwoPage_ = true;
    float cachedZoom_ = 1.0f;
    std::vector<LayoutPage> pages_;
    std::vector<LayoutSystem> systems_;
    std::vector<LayoutBar> layoutBars_;
    std::vector<int> barToLayoutIdx_;
    int lastFollowedBar_ = -1;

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

    double speedFromMouseX(int mx) const {
        const double v = std::clamp(static_cast<double>(mx - rSliderSpeed.left) /
                                    std::max(1, static_cast<int>(rSliderSpeed.right - rSliderSpeed.left)), 0.0, 1.0);
        return std::round((kSpeedMin + v * (kSpeedMax - kSpeedMin)) * 20.0) / 20.0;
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
            scrollY = std::clamp(absY0 - viewH * 0.25f, 0.0f, maxScrollY);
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
            // Scale widths to justify the system cleanly (unless last system is very short)
            const bool isLast = (bi >= nTotalBars);
            if (!isLast || used > avail * 0.52f) {
                const float scale = avail / std::max(1.0f, used);
                for (float& w : ts.widths) w *= scale;
            }
            tempSystems.push_back(std::move(ts));
        }

        // 2. Paginate systems into pages
        barToLayoutIdx_.assign(static_cast<size_t>(nTotalBars), -1);
        int sysCursor = 0;
        int pageIdx = 0;
        while (sysCursor < static_cast<int>(tempSystems.size())) {
            LayoutPage lp;
            lp.pageIdx = pageIdx;
            const int col = pageIdx % cols;
            const int row = pageIdx / cols;
            lp.x = startX + col * (pageW + pageGap);
            lp.y = outerPad + row * (pageH + pageGap);
            lp.w = pageW;
            lp.h = pageH;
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
                    barToLayoutIdx_[static_cast<size_t>(bIdx)] = static_cast<int>(layoutBars_.size());
                    layoutBars_.push_back(lb);
                    bx = lb.x1;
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
        const float d = rad * 2.0f;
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

    static int diatonicStepFromMidi(int midi, bool& isSharp) {
        // Guitar sounds 1 octave lower than written on treble clef
        const int written = midi + 12;
        const int oct = (written / 12) - 1;
        const int pc = ((written % 12) + 12) % 12;
        static constexpr int kDia[12]   = {0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6};
        static constexpr bool kSharp[12] = {false, true, false, true, false, false, true, false, true, false, true, false};
        isSharp = kSharp[pc];
        return oct * 7 + kDia[pc];
    }

    static void drawTrebleClef(Gdiplus::Graphics& g, float cx, float staffTopY, float lineGap) {
        // Clean stylized vector G-clef path scaled to staff height
        const float h = lineGap * 4.0f;
        const float gLineY = staffTopY + lineGap * 3.0f; // G4 line (2nd from bottom)
        Gdiplus::Pen pen(Gdiplus::Color(255, 28, 30, 35), 1.45f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        // Vertical stem through clef
        g.DrawLine(&pen, cx + 0.5f, staffTopY - lineGap * 1.0f, cx - 1.2f, staffTopY + h + lineGap * 1.15f);
        // Bottom curl
        Gdiplus::SolidBrush dotBr(Gdiplus::Color(255, 28, 30, 35));
        g.FillEllipse(&dotBr, cx - 4.2f, staffTopY + h + lineGap * 0.7f, 3.4f, 3.4f);
        // Upper loop
        g.DrawBezier(&pen, cx + 0.5f, staffTopY - lineGap * 1.0f,
                     cx + 5.5f, staffTopY - lineGap * 0.6f,
                     cx + 4.5f, staffTopY + lineGap * 1.2f,
                     cx - 3.5f, staffTopY + lineGap * 2.2f);
        // Belly around G4 line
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

    // ---- 1. Paint Top Transport & Title Toolbar ----
    void paintToolbar(Gdiplus::Graphics& g,
                      const pg::tab::CompiledTab* tab,
                      const std::wstring& titleW,
                      const std::wstring& artistW,
                      const std::wstring& fileNameW,
                      double nowSec,
                      bool playing,
                      double tabSpeed,
                      int curBarIdx) {
        Gdiplus::SolidBrush bg(Gdiplus::Color(255, 36, 39, 46));
        fillRect(g, bg, rToolbar);
        Gdiplus::Pen botLine(Gdiplus::Color(255, 24, 26, 31), 1.0f);
        g.DrawLine(&botLine, static_cast<float>(rToolbar.left), static_cast<float>(rToolbar.bottom - 1),
                   static_cast<float>(rToolbar.right), static_cast<float>(rToolbar.bottom - 1));

        const Gdiplus::Color btnBg(255, 50, 54, 64);
        const Gdiplus::Color btnBd(255, 76, 82, 96);
        const Gdiplus::Color txtOn(255, 236, 240, 248);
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

        // Centered Song Title + Time/Bar badge (like Guitar Pro's title strip)
        RECT rCenter = {rBtnFollow.right + 12, rToolbar.top + 2, rSliderSpeed.left - 12, rToolbar.bottom - 2};
        if (tab) {
            std::wstring hdr;
            if (!artistW.empty() && !titleW.empty()) hdr = artistW + L" - " + titleW;
            else if (!titleW.empty()) hdr = titleW;
            else hdr = fileNameW;
            const int mNum = (curBarIdx >= 0 && curBarIdx < static_cast<int>(tab->bars.size()))
                             ? (tab->bars[static_cast<size_t>(curBarIdx)].master + 1) : 1;
            hdr += L"   |   Bar " + std::to_wstring(mNum) + L"   |   " + fmtTimeW(nowSec) + L" / " + fmtTimeW(tab->duration);
            drawCenteredText(g, rCenter, hdr, fonts_.uiBold.get(), Gdiplus::Color(255, 224, 228, 238));
        } else {
            drawCenteredText(g, rCenter, L"Open a Guitar Pro file (.gp, .gpx, .gp5, .gp4, .gp3) or drag & drop anywhere",
                             fonts_.uiReg.get(), Gdiplus::Color(255, 150, 158, 174));
        }

        // Speed slider
        fillRoundRect(g, rSliderSpeed, 4.0f, Gdiplus::Color(255, 28, 31, 38), btnBd);
        const double sv = std::clamp((tabSpeed - kSpeedMin) / (kSpeedMax - kSpeedMin), 0.0, 1.0);
        RECT rFill = {rSliderSpeed.left + 2, rSliderSpeed.top + 2,
                      rSliderSpeed.left + 2 + static_cast<int>((rSliderSpeed.right - rSliderSpeed.left - 4) * sv),
                      rSliderSpeed.bottom - 2};
        if (rFill.right > rFill.left + 2) {
            fillRoundRect(g, rFill, 3.0f, Gdiplus::Color(255, 108, 84, 165), Gdiplus::Color(255, 148, 122, 206));
        }
        wchar_t spBuf[40];
        std::swprintf(spBuf, 40, L"Speed: %.0f%%", tabSpeed * 100.0);
        drawCenteredText(g, rSliderSpeed, spBuf, fonts_.uiReg.get(), txtOn);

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

    // ---- 2. Paint White-Paper Sheet Canvas ----
    void paintSheetCanvas(Gdiplus::Graphics& g,
                          const pg::tab::Song* song,
                          const pg::tab::CompiledTab* tab,
                          const std::wstring& titleW,
                          const std::wstring& artistW,
                          const std::wstring& fileNameW,
                          double nowSec,
                          bool playing,
                          int curBarIdx) {
        // Dark slate desk background (matches Guitar Pro screenshot)
        Gdiplus::SolidBrush deskBr(Gdiplus::Color(255, 74, 78, 86));
        fillRect(g, deskBr, rCanvas);

        // Scrollbar trough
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

        const float viewTop = scrollY;
        const float viewBot = scrollY + static_cast<float>(rCanvas.bottom - rCanvas.top);
        const double curTick = tab->tickAt(nowSec);

        // Fetch track tuning + capo for Standard Notation pitch placement
        const std::vector<int>* trackTuning = nullptr;
        int trackCapo = 0;
        if (song && tab->trackIndex >= 0 && tab->trackIndex < static_cast<int>(song->tracks.size())) {
            trackTuning = &song->tracks[static_cast<size_t>(tab->trackIndex)].tuning;
            trackCapo = song->tracks[static_cast<size_t>(tab->trackIndex)].capo;
        }

        for (const auto& pg : pages_) {
            if (pg.y + pg.h < viewTop - 20.0f || pg.y > viewBot + 20.0f) continue;

            const float ox = static_cast<float>(rCanvas.left) + pg.x;
            const float oy = static_cast<float>(rCanvas.top) + pg.y - scrollY;

            // Paper drop shadow + white page sheet
            Gdiplus::SolidBrush shadowBr(Gdiplus::Color(70, 0, 0, 0));
            g.FillRectangle(&shadowBr, ox + 4.0f, oy + 5.0f, pg.w, pg.h);
            Gdiplus::SolidBrush paperBr(Gdiplus::Color(255, 252, 252, 252));
            Gdiplus::Pen paperBd(Gdiplus::Color(255, 185, 188, 196), 1.0f);
            g.FillRectangle(&paperBr, ox, oy, pg.w, pg.h);
            g.DrawRectangle(&paperBd, ox, oy, pg.w, pg.h);

            // Page 1 title header
            if (pg.pageIdx == 0) {
                const float z = std::clamp(zoom, 0.65f, 2.00f);
                RECT rTitle = {static_cast<int>(ox + 24), static_cast<int>(oy + 10.0f * z),
                               static_cast<int>(ox + pg.w - 24), static_cast<int>(oy + 34.0f * z)};
                drawCenteredText(g, rTitle, titleW.empty() ? fileNameW : titleW,
                                 fonts_.pageTitle.get(), Gdiplus::Color(255, 22, 24, 28));
                std::wstring sub = artistW;
                if (!tab->trackName.empty()) {
                    std::wstring tn = widenStr(tab->trackName, tab->legacyEncoding);
                    if (!sub.empty()) sub += L"   \u2022   ";
                    sub += tn;
                }
                if (!tab->tuningText.empty()) sub += L" (" + widenStr(tab->tuningText, false) + L")";
                RECT rSub = {static_cast<int>(ox + 24), static_cast<int>(oy + 35.0f * z),
                             static_cast<int>(ox + pg.w - 24), static_cast<int>(oy + 54.0f * z)};
                drawCenteredText(g, rSub, sub, fonts_.pageSub.get(), Gdiplus::Color(255, 82, 86, 96));
            }

            // Page number bottom-right (e.g. "1/10", "2/10")
            {
                std::wstring pnum = std::to_wstring(pg.pageIdx + 1) + L"/" + std::to_wstring(pages_.size());
                Gdiplus::StringFormat fmtR;
                fmtR.SetAlignment(Gdiplus::StringAlignmentFar);
                Gdiplus::SolidBrush pnBr(Gdiplus::Color(255, 70, 74, 82));
                g.DrawString(pnum.c_str(), -1, fonts_.pageNum.get(),
                             Gdiplus::PointF(ox + pg.w - 22.0f, oy + pg.h - 20.0f), &fmtR, &pnBr);
            }

            // Render every system on this page
            for (int si = 0; si < pg.nSys; ++si) {
                const auto& sys = systems_[static_cast<size_t>(pg.firstSys + si)];
                paintSystem(g, ox, oy, sys, tab, trackTuning, trackCapo, nowSec, curTick, playing, curBarIdx);
            }
        }

        g.ResetClip();
    }

    void paintSystem(Gdiplus::Graphics& g,
                     float pageX, float pageY,
                     const LayoutSystem& sys,
                     const pg::tab::CompiledTab* tab,
                     const std::vector<int>* trackTuning,
                     int trackCapo,
                     double nowSec,
                     double curTick,
                     bool playing,
                     int curBarIdx) {
        using namespace pg::tab;
        if (sys.nBars <= 0) return;

        const float z = std::clamp(zoom, 0.65f, 2.00f);
        const int rows = std::clamp(tab->stringRows, 4, 8);
        const float stdLineGap = 6.0f * z;
        const float tabLineGap = 10.6f * z;

        const float yTop = pageY + sys.yTop;
        const float stdTopY = yTop + 36.0f * z;
        const float stdBotY = stdTopY + 4.0f * stdLineGap;
        const float tabTopY = stdBotY + 34.0f * z;
        const float tabBotY = tabTopY + static_cast<float>(rows - 1) * tabLineGap;

        const auto& firstLB = layoutBars_[static_cast<size_t>(sys.firstBar)];
        const auto& lastLB  = layoutBars_[static_cast<size_t>(sys.firstBar + sys.nBars - 1)];
        const float sysX0 = pageX + firstLB.x0;
        const float sysX1 = pageX + lastLB.x1;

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

        // Staff lines (5 standard + N TAB)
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

        // Left connecting vertical barline joining standard + TAB staves
        Gdiplus::Pen barPen(Gdiplus::Color(255, 42, 45, 52), 1.0f);
        Gdiplus::Pen thickBarPen(Gdiplus::Color(255, 28, 30, 36), 2.6f);
        g.DrawLine(&barPen, sysX0, stdTopY, sysX0, tabBotY);

        // Treble clef & stacked TAB clef at system start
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
        Gdiplus::SolidBrush activeBarTint(Gdiplus::Color(24, 52, 130, 235));
        Gdiplus::SolidBrush activeBeatTint(Gdiplus::Color(52, 52, 130, 235));
        Gdiplus::SolidBrush activePillBr(Gdiplus::Color(255, 228, 240, 255));
        Gdiplus::SolidBrush activeInkBr(Gdiplus::Color(255, 18, 72, 175));
        Gdiplus::SolidBrush markerBr(Gdiplus::Color(255, 25, 28, 34));
        Gdiplus::SolidBrush barNumBr(Gdiplus::Color(255, 108, 112, 122));

        // Render each bar in this system
        for (int bi = 0; bi < sys.nBars; ++bi) {
            const auto& lb = layoutBars_[static_cast<size_t>(sys.firstBar + bi)];
            const auto& db = tab->bars[static_cast<size_t>(lb.barIdx)];
            const float bx0 = pageX + lb.x0;
            const float bx1 = pageX + lb.x1;
            const float ix0 = pageX + lb.innerX0;
            const float ix1 = pageX + lb.innerX1;

            // Active bar subtle tint
            if (lb.barIdx == curBarIdx) {
                g.FillRectangle(&activeBarTint, bx0 + 1.0f, stdTopY - 6.0f, bx1 - bx0 - 2.0f, tabBotY - stdTopY + 12.0f);
            }

            // Left barline (skip first bar in system since system barline already drawn)
            if (!lb.firstInSys) {
                g.DrawLine(&barPen, bx0, stdTopY, bx0, stdBotY);
                g.DrawLine(&barPen, bx0, tabTopY, bx0, tabBotY);
            }

            // Repeat start
            if (db.repeatStart) {
                const float rx = lb.firstInSys ? (bx0 + 26.0f) : (bx0 + 2.0f);
                g.DrawLine(&thickBarPen, rx, stdTopY, rx, stdBotY);
                g.DrawLine(&barPen, rx + 3.5f, stdTopY, rx + 3.5f, stdBotY);
                g.DrawLine(&thickBarPen, rx, tabTopY, rx, tabBotY);
                g.DrawLine(&barPen, rx + 3.5f, tabTopY, rx + 3.5f, tabBotY);
                g.FillEllipse(&inkBr, rx + 5.5f, stdTopY + stdLineGap * 1.25f, 2.8f, 2.8f);
                g.FillEllipse(&inkBr, rx + 5.5f, stdTopY + stdLineGap * 2.25f, 2.8f, 2.8f);
                g.FillEllipse(&inkBr, rx + 5.5f, tabTopY + (tabBotY - tabTopY) * 0.34f - 1.4f, 2.8f, 2.8f);
                g.FillEllipse(&inkBr, rx + 5.5f, tabTopY + (tabBotY - tabTopY) * 0.66f - 1.4f, 2.8f, 2.8f);
            }

            // Right barline / repeat end / final double bar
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

            // Bar number at top-left of bar (just above standard staff)
            std::wstring bnStr = std::to_wstring(db.master + 1);
            g.DrawString(bnStr.c_str(), -1, fonts_.barNum.get(),
                         Gdiplus::PointF(bx0 + (lb.firstInSys ? 2.0f : 3.0f), stdTopY - 12.5f * z), &fmtLeft, &barNumBr);

            // Section marker ("Chorus", "Interlude", "Verse 2") cleanly in dedicated top lane above all beams
            if (!db.marker.empty()) {
                std::wstring mk = widenStr(db.marker, tab->legacyEncoding);
                g.DrawString(mk.c_str(), -1, fonts_.marker.get(),
                             Gdiplus::PointF(ix0 - 4.0f, yTop + 1.0f * z), &fmtLeft, &markerBr);
            }

            // Time signature if shown
            if (db.showSig) {
                const float tsX = lb.firstInSys ? (bx0 + 26.0f * z) : (bx0 + 8.0f * z);
                std::wstring sNum = std::to_wstring(db.num);
                std::wstring sDen = std::to_wstring(db.den);
                g.DrawString(sNum.c_str(), -1, fonts_.timeSig.get(), Gdiplus::PointF(tsX, stdTopY + stdLineGap * 1.0f), &fmtCenter, &inkBr);
                g.DrawString(sDen.c_str(), -1, fonts_.timeSig.get(), Gdiplus::PointF(tsX, stdTopY + stdLineGap * 3.0f), &fmtCenter, &inkBr);
            }

            // Compute beat X positions inside [ix0, ix1] with anti-overlap spacing
            const int nb = db.nBeats;
            if (nb <= 0) {
                // Draw whole-measure rest bar in standard staff
                g.FillRectangle(&inkBr, 0.5f * (ix0 + ix1) - 4.0f * z, stdTopY + stdLineGap, 8.0f * z, 3.0f * z);
                continue;
            }

            std::vector<float> beatX(static_cast<size_t>(nb), ix0);
            const double barTicks = std::max(1.0, db.tick1 - db.tick0);
            const float spanW = std::max(8.0f, ix1 - ix0);
            for (int k = 0; k < nb; ++k) {
                const auto& bt = tab->beats[static_cast<size_t>(db.firstBeat + k)];
                const double u = std::clamp((bt.tick - db.tick0) / barTicks, 0.0, 0.96);
                beatX[static_cast<size_t>(k)] = ix0 + static_cast<float>(u) * spanW;
            }
            // Enforce readable minimum gap between consecutive beats (prevents "(0)" / "10" touching next beat)
            const float minGap = std::min(16.5f * z, spanW / std::max(1, nb));
            for (int k = 1; k < nb; ++k) {
                if (beatX[static_cast<size_t>(k)] < beatX[static_cast<size_t>(k - 1)] + minGap) {
                    beatX[static_cast<size_t>(k)] = beatX[static_cast<size_t>(k - 1)] + minGap;
                }
            }
            if (beatX.back() > ix1) {
                const float s = spanW / std::max(1.0f, beatX.back() - ix0);
                for (float& x : beatX) x = ix0 + (x - ix0) * s;
            }

            // Collect P.M. and let ring spans within this bar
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

            // Track beam groups for 8th/16th notes in standard notation
            struct StemInfo { float x = 0; float noteY = 0; float stemTopY = 0; int beams = 0; bool valid = false; };
            std::vector<StemInfo> stems(static_cast<size_t>(nb));

            // Draw beats
            for (int k = 0; k < nb; ++k) {
                const auto& bt = tab->beats[static_cast<size_t>(db.firstBeat + k)];
                const float x = beatX[static_cast<size_t>(k)];
                const bool active = (nowSec >= bt.t0 && nowSec < std::max(bt.t1, bt.t0 + 0.07));
                const double durTicks = std::max(60.0, bt.endTick - bt.tick);

                if (active) {
                    g.FillRectangle(&activeBeatTint, x - 7.5f, stdTopY - 5.0f, 15.0f, tabBotY - stdTopY + 10.0f);
                }

                // Check PM / Let Ring flags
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

                // Standard Notation noteheads & stem geometry
                const bool isWhole = (durTicks >= 3400.0);
                const bool isHalf  = (!isWhole && durTicks >= 1650.0);
                const int nBeams = (durTicks <= 300.0) ? 2 : (durTicks <= 620.0 ? 1 : 0);

                float minNoteY = 1e9f, maxNoteY = -1e9f;
                bool anyStdNote = false;
                Gdiplus::Pen stdNotePen(active ? Gdiplus::Color(255, 18, 72, 175) : Gdiplus::Color(255, 22, 24, 28), 1.15f);
                Gdiplus::SolidBrush* curInk = active ? &activeInkBr : &inkBr;

                for (int n = 0; n < bt.nNotes; ++n) {
                    const auto& dn = tab->notes[static_cast<size_t>(bt.firstNote + n)];
                    if (dn.row < 0 || dn.row >= rows) continue;

                    // --- Standard notation pitch ---
                    int openMidi = 64 - dn.row * 5;
                    if (trackTuning && dn.row < static_cast<int>(trackTuning->size())) {
                        openMidi = (*trackTuning)[static_cast<size_t>(dn.row)] + trackCapo;
                    } else if (dn.row < 6) {
                        openMidi = tab->engineTuning[static_cast<size_t>(5 - dn.row)];
                    }
                    const int midi = openMidi + dn.fret;
                    bool isSharp = false;
                    const int step = diatonicStepFromMidi(midi, isSharp);
                    const float ny = stdBotY - static_cast<float>(step - 30) * (stdLineGap * 0.5f);
                    const float clampedNy = std::clamp(ny, stdTopY - 12.0f * z, stdBotY + 13.0f * z);
                    minNoteY = std::min(minNoteY, clampedNy);
                    maxNoteY = std::max(maxNoteY, clampedNy);
                    anyStdNote = true;

                    // Ledger lines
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

                    // Sharp accidental
                    if (isSharp && !(dn.flags & DF_Dead)) {
                        g.DrawString(L"#", -1, fonts_.smallTech.get(), Gdiplus::PointF(x - 7.5f * z, clampedNy), &fmtCenter, curInk);
                    }

                    // Notehead (filled oval, hollow oval for half/whole, X for dead note)
                    const float rx = 3.3f * z;
                    const float ry = 2.4f * z;
                    if (dn.flags & DF_Dead) {
                        g.DrawLine(&stdNotePen, x - 2.6f * z, clampedNy - 2.2f * z, x + 2.6f * z, clampedNy + 2.2f * z);
                        g.DrawLine(&stdNotePen, x - 2.6f * z, clampedNy + 2.2f * z, x + 2.6f * z, clampedNy - 2.2f * z);
                    } else if (isWhole || isHalf) {
                        g.FillEllipse(&paperBr, x - rx, clampedNy - ry, rx * 2.0f, ry * 2.0f);
                        g.DrawEllipse(&stdNotePen, x - rx, clampedNy - ry, rx * 2.0f, ry * 2.0f);
                    } else {
                        g.FillEllipse(curInk, x - rx, clampedNy - ry, rx * 2.0f, ry * 2.0f);
                    }

                    // --- TAB fret number ---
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
                    g.FillRectangle(active ? &activePillBr : &paperBr, x - hw, ty - hh, hw * 2.0f, hh * 2.0f);

                    Gdiplus::SolidBrush* fretBr = curInk;
                    if (!active && (dn.flags & (DF_Ghost | DF_Tie))) fretBr = &softInkBr;
                    g.DrawString(lbl.c_str(), -1, fnt, Gdiplus::PointF(x, ty + 0.3f * z), &fmtCenter, fretBr);

                    // Slides & Bends on TAB
                    if (dn.linkFrom == DispLinkKind::SlideLegato || dn.linkFrom == DispLinkKind::SlideShift) {
                        if (k > 0) {
                            const float px = beatX[static_cast<size_t>(k - 1)];
                            const bool up = (dn.prevFret < 0) || (dn.fret >= dn.prevFret);
                            g.DrawLine(&stdNotePen, px + 5.0f, up ? ty + 2.5f : ty - 2.5f,
                                       x - 5.0f, up ? ty - 2.5f : ty + 2.5f);
                        }
                    } else if (dn.linkFrom == DispLinkKind::Hammer || dn.linkFrom == DispLinkKind::PullOff) {
                        if (k > 0) {
                            const float px = beatX[static_cast<size_t>(k - 1)];
                            drawSlurArc(g, px + 1.5f * z, x - 1.5f * z, ty - 4.8f * z, true, 5.5f * z, 1.3f, Gdiplus::Color(255, 38, 42, 50));
                            const wchar_t* sym = (dn.linkFrom == DispLinkKind::Hammer) ? L"H" : L"p";
                            g.DrawString(sym, -1, fonts_.smallTech.get(), Gdiplus::PointF(0.5f * (px + x), tabTopY - 14.5f * z), &fmtTopCenter, &inkBr);
                        }
                    } else if (dn.linkFrom == DispLinkKind::Tie && k > 0) {
                        const float px = beatX[static_cast<size_t>(k - 1)];
                        drawSlurArc(g, px + 2.0f, x - 2.0f, ty + 4.5f, false, 4.5f, 1.1f, Gdiplus::Color(255, 85, 90, 102));
                    }

                    if (dn.flags & DF_Bend) {
                        Gdiplus::Pen bPen(Gdiplus::Color(255, 35, 38, 46), 1.0f);
                        g.DrawBezier(&bPen, x + hw + 1.0f, ty, x + hw + 6.0f, ty, x + hw + 7.5f, ty - 3.0f, x + hw + 7.5f, ty - 8.0f);
                    }
                }

                // Stem for standard notation (clamped below marker lane so beams never collide with section text)
                if (anyStdNote && !isWhole) {
                    const float stemX = x + 3.0f * z;
                    const float stemTop = std::max(yTop + 16.5f * z, std::min(minNoteY - 14.0f * z, stdTopY + 2.0f * z));
                    stems[static_cast<size_t>(k)] = {stemX, maxNoteY, stemTop, nBeams, true};
                }

                // Accent '>' / Staccato '.' below standard notehead
                if (anyStdNote) {
                    if (hasStacc) {
                        g.FillEllipse(curInk, x - 1.3f * z, maxNoteY + 4.5f * z, 2.6f * z, 2.6f * z);
                    }
                    if (hasAccent) {
                        const float ay = maxNoteY + (hasStacc ? 10.0f : 6.5f) * z;
                        g.DrawLine(&stdNotePen, x - 3.5f * z, ay - 1.8f * z, x + 3.5f * z, ay);
                        g.DrawLine(&stdNotePen, x - 3.5f * z, ay + 1.8f * z, x + 3.5f * z, ay);
                    }
                }

                // Vibrato wave above standard staff
                if (hasVib) {
                    const float vx1 = (k + 1 < nb) ? (beatX[static_cast<size_t>(k + 1)] - 3.0f * z) : (ix1 - 2.0f * z);
                    drawVibratoWave(g, x - 2.0f * z, std::max(x + 10.0f * z, vx1), stdTopY - 7.5f * z, wideVib, Gdiplus::Color(255, 42, 46, 54));
                }
            }
            flushTechSpan(inPm, pmStart, pmEnd, L"P.M.", fonts_.tech.get(), tabTopY - 14.5f * z);
            flushTechSpan(inLr, lrStart, lrEnd, L"let ring", fonts_.techItalic.get(), tabTopY - 14.5f * z);

            // Draw stems & horizontal beams across consecutive beamed beats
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
                // Group up to 4 consecutive beamed notes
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
                    // Secondary 16th beam segments
                    for (int m = k; m < j; ++m) {
                        if (stems[static_cast<size_t>(m)].beams >= 2 && stems[static_cast<size_t>(m + 1)].beams >= 2) {
                            g.DrawLine(&beamPen, stems[static_cast<size_t>(m)].x, grpTop + 3.6f,
                                       stems[static_cast<size_t>(m + 1)].x, grpTop + 3.6f);
                        }
                    }
                } else {
                    // Single flagged 8th/16th note
                    const auto& st = stems[static_cast<size_t>(k)];
                    g.DrawLine(&beamPen, st.x, grpTop, st.x + 5.0f, grpTop + 3.5f);
                    if (st.beams >= 2) g.DrawLine(&beamPen, st.x, grpTop + 3.5f, st.x + 5.0f, grpTop + 7.0f);
                }
                k = j + 1;
            }

            // Smooth vertical playhead line inside the currently playing bar
            if (lb.barIdx == curBarIdx) {
                const double u = std::clamp((curTick - db.tick0) / barTicks, 0.0, 1.0);
                const float px = ix0 + static_cast<float>(u) * spanW;
                Gdiplus::Pen headPen(playing ? Gdiplus::Color(235, 232, 62, 50) : Gdiplus::Color(180, 185, 82, 68), 1.6f);
                g.DrawLine(&headPen, px, stdTopY - 7.0f, px, tabBotY + 7.0f);
            }
        }
    }

    // ---- 3. Paint Bottom Guitar Pro Global View (Tracks + Red Measure Matrix) ----
    void paintGlobalView(Gdiplus::Graphics& g,
                         const pg::tab::Song* song,
                         const pg::tab::CompiledTab* tab,
                         int curMasterBar,
                         double masterPeak) {
        // Panel background
        Gdiplus::SolidBrush panelBg(Gdiplus::Color(255, 42, 45, 52));
        fillRect(g, panelBg, rGlobal);
        Gdiplus::Pen topSep(Gdiplus::Color(255, 22, 24, 28), 2.0f);
        g.DrawLine(&topSep, static_cast<float>(rGlobal.left), static_cast<float>(rGlobal.top),
                   static_cast<float>(rGlobal.right), static_cast<float>(rGlobal.top));

        // Headers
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

        // Track list rows (clipped)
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

            // Kind badge ("GTR", "BAS", "DRM", "KEY")
            Gdiplus::Color tagCol = isPlayable ? Gdiplus::Color(255, 118, 178, 245) : Gdiplus::Color(255, 118, 122, 134);
            if (tr.kindTag == L"DRM") tagCol = Gdiplus::Color(255, 180, 130, 100);
            Gdiplus::SolidBrush tagBr(tagCol);
            g.DrawString(tr.kindTag.c_str(), -1, fonts_.uiTiny.get(),
                         Gdiplus::RectF(static_cast<float>(rTrackList.left + 6), y0, 28.0f, kTrackRowH), &fmtLeft, &tagBr);

            // Track number + name
            std::wstring lbl = std::to_wstring(ti + 1) + L". " + tr.nameW;
            Gdiplus::SolidBrush nameBr(isActive ? Gdiplus::Color(255, 246, 248, 255)
                                                : (isPlayable ? Gdiplus::Color(255, 205, 210, 222)
                                                              : Gdiplus::Color(255, 125, 130, 144)));
            g.DrawString(lbl.c_str(), -1, isActive ? fonts_.uiBold.get() : fonts_.uiTiny.get(),
                         Gdiplus::RectF(static_cast<float>(rTrackList.left + 36), y0,
                                        static_cast<float>(rTrackList.right - rTrackList.left - 116), kTrackRowH),
                         &fmtLeft, &nameBr);

            // Active eye dot + mini volume bar (matches GP mixer column)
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

        // Master row pinned at bottom-left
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
            const float mw = 116.0f;
            const float mh = 10.0f;
            Gdiplus::SolidBrush mBg(Gdiplus::Color(255, 22, 24, 30));
            g.FillRectangle(&mBg, mx0, my0, mw, mh);
            const float lvl = static_cast<float>(std::clamp(masterPeak, 0.0, 1.0));
            Gdiplus::SolidBrush mFill(lvl > 0.85f ? Gdiplus::Color(255, 235, 80, 65) : Gdiplus::Color(255, 72, 198, 136));
            g.FillRectangle(&mFill, mx0 + 1.0f, my0 + 1.0f, (mw - 2.0f) * lvl, mh - 2.0f);
        }

        // Divider between track list and measure grid
        Gdiplus::Pen vDiv(Gdiplus::Color(255, 24, 26, 32), 1.5f);
        g.DrawLine(&vDiv, static_cast<float>(rTrackHdr.right), static_cast<float>(rGlobal.top),
                   static_cast<float>(rTrackHdr.right), static_cast<float>(rGlobal.bottom));

        // ---- Right Side: Measure Ruler, Red Activity Matrix, Section Markers ----
        if (!song || song->masterBars.empty()) return;

        const int nBars = static_cast<int>(song->masterBars.size());
        const int firstCol = std::max(0, static_cast<int>(gridScrollX / kGridCellW));
        const int lastCol  = std::min(nBars - 1, firstCol + static_cast<int>((rGridBody.right - rGridBody.left) / kGridCellW) + 2);

        // Measure number ruler
        g.SetClip(Gdiplus::RectF(static_cast<float>(rGridHdr.left), static_cast<float>(rGridHdr.top),
                                 static_cast<float>(rGridHdr.right - rGridHdr.left),
                                 static_cast<float>(rGridHdr.bottom - rGridHdr.top)));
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

        // Highlight active track row background & active measure column
        for (int ti = 0; ti < static_cast<int>(tracks_.size()); ++ti) {
            if (tracks_[static_cast<size_t>(ti)].songTrackIdx == activeSongTrack) {
                const float y0 = static_cast<float>(rGridBody.top) + static_cast<float>(ti) * kTrackRowH - trackScrollY;
                Gdiplus::SolidBrush actRowBr(Gdiplus::Color(255, 64, 70, 84));
                g.FillRectangle(&actRowBr, static_cast<float>(rGridBody.left), y0,
                                static_cast<float>(rGridBody.right - rGridBody.left), kTrackRowH);
                break;
            }
        }
        if (curMasterBar >= firstCol && curMasterBar <= lastCol) {
            const float cx = static_cast<float>(rGridBody.left) + static_cast<float>(curMasterBar) * kGridCellW - gridScrollX;
            Gdiplus::SolidBrush colHi(Gdiplus::Color(48, 120, 180, 255));
            g.FillRectangle(&colHi, cx, static_cast<float>(rGridBody.top), kGridCellW,
                            static_cast<float>(rGridBody.bottom - rGridBody.top));
        }

        // Grid lines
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

        // Vibrant Guitar Pro Red activity blocks + active black cursor square!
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
                    // Iconic Guitar Pro black square playhead cursor on active track/bar
                    g.FillRectangle(&cursorOuter, cx + 1.0f, y0 + 1.5f, kGridCellW - 2.0f, kTrackRowH - 3.0f);
                    g.FillRectangle(&cursorInner, cx + 3.0f, y0 + 3.5f, kGridCellW - 6.0f, kTrackRowH - 7.0f);
                }
            }
        }
        g.ResetClip();

        // Horizontal scrollbar for measure grid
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

        // Bottom section markers strip ("Intro", "Riff", "Verse 1", "Chorus")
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
};

} // namespace pg::ui
