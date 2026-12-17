#pragma once

#include "app/audio_output.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace pg::ui {

enum class AudioSettingsActionKind {
    None,
    ApplyAudioSettings,
    TriggerCheckTone,
    SelectMidiDevice, // index into midiDevices (0 = None)
    RefreshDevices
};

struct AudioSettingsAction {
    AudioSettingsActionKind kind = AudioSettingsActionKind::None;
    pg::audio::AudioSettings settings{};
    int midiIndex = -1; // -1 = None, >=0 = WinMM device index
    std::wstring midiName;
};

class AudioSettingsView {
public:
    enum class OpenMenu {
        None,
        DriverMode,
        OutputDevice,
        ChannelRoute,
        BufferSize,
        MidiInput
    };

    void refreshDevices(const pg::audio::AudioSettings& current, const std::wstring& activeMidiName) {
        outputDevices_ = pg::audio::enumerateAudioOutputDevices();
        midiDevices_ = pg::audio::enumerateMidiInputDevices();
        settings_ = current;
        syncChannelOptions();
        selectedMidiIdx_ = 0;
        if (!activeMidiName.empty() && activeMidiName != L"__NONE__") {
            for (size_t i = 1; i < midiDevices_.size(); ++i) {
                if (midiDevices_[i].name == activeMidiName) {
                    selectedMidiIdx_ = static_cast<int>(i);
                    break;
                }
            }
        }
        openMenu_ = OpenMenu::None;
        menuScroll_ = 0;
    }

    void setSettings(const pg::audio::AudioSettings& s) {
        settings_ = s;
        syncChannelOptions();
    }

    const pg::audio::AudioSettings& settings() const { return settings_; }
    bool hasOpenDropdown() const { return openMenu_ != OpenMenu::None; }
    void closeDropdown() { openMenu_ = OpenMenu::None; menuScroll_ = 0; }

    void paint(HDC hdc,
               RECT area,
               HFONT fontTitle,
               HFONT fontUi,
               HFONT fontSmall,
               const pg::audio::AudioRuntimeStatus& status,
               double masterPeak) {
        lastArea_ = area;
        computeLayout(area);

        // Background
        HBRUSH bg = CreateSolidBrush(RGB(20, 22, 27));
        FillRect(hdc, &area, bg);
        DeleteObject(bg);

        // Main centered panel card
        drawRoundedRect(hdc, rCard_, RGB(28, 31, 38), RGB(52, 58, 70), 8);

        // ---- AUDIO Section Header ----
        SelectObject(hdc, fontTitle);
        drawTextW(hdc, rAudioHdr_, L"AUDIO", RGB(120, 185, 255), DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        // Labels
        SelectObject(hdc, fontUi);
        drawTextW(hdc, rLblDriver_, L"Device:", RGB(195, 202, 214), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        drawTextW(hdc, rLblOutput_, L"Audio output:", RGB(195, 202, 214), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        drawTextW(hdc, rLblBuffer_, L"Buffer size:", RGB(195, 202, 214), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        drawTextW(hdc, rLblLevel_,  L"Output level:", RGB(195, 202, 214), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

        // Driver dropdown
        drawDropdownBox(hdc, rDropDriver_, pg::audio::fromUtf8(pg::audio::driverModeName(settings_.driverMode)),
                        openMenu_ == OpenMenu::DriverMode, fontUi);

        // Output device dropdown
        const int devIdx = findSelectedDeviceIdx();
        const std::wstring devLabel = (devIdx >= 0 && devIdx < static_cast<int>(outputDevices_.size()))
                                          ? outputDevices_[static_cast<size_t>(devIdx)].name
                                          : L"Default Output";
        drawDropdownBox(hdc, rDropOutput_, devLabel, openMenu_ == OpenMenu::OutputDevice, fontUi);

        // Channel route dropdown
        const int chIdx = pg::audio::findChannelOptionIndex(channelOptions_, settings_.channelMode, settings_.channelStart);
        const std::wstring chLabel = (!channelOptions_.empty())
                                         ? pg::audio::fromUtf8(channelOptions_[static_cast<size_t>(chIdx)].label)
                                         : L"1/2 (stereo)";
        drawDropdownBox(hdc, rDropChannel_, chLabel, openMenu_ == OpenMenu::ChannelRoute, fontUi);

        // Check button
        drawButton(hdc, rBtnCheck_, L"Check", RGB(45, 118, 210), RGB(100, 175, 255), RGB(255, 255, 255), fontUi);

        // Buffer size dropdown + samples/latency note
        drawDropdownBox(hdc, rDropBuffer_, std::to_wstring(settings_.bufferSizeSamples),
                        openMenu_ == OpenMenu::BufferSize, fontUi);
        {
            const int sr = std::max(8000, status.sampleRate);
            const double ms = 1000.0 * static_cast<double>(settings_.bufferSizeSamples) / static_cast<double>(sr);
            wchar_t bufNote[128];
            std::swprintf(bufNote, 128, L"samples   (~%.1f ms @ %d Hz)", ms, sr);
            SelectObject(hdc, fontSmall);
            drawTextW(hdc, rBufferNote_, bufNote, RGB(155, 165, 182), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }

        // Live output level meter
        drawRoundedRect(hdc, rMeter_, RGB(16, 18, 23), RGB(54, 60, 74), 4);
        const double clampedPeak = std::clamp(masterPeak, 0.0, 1.0);
        const int fillW = static_cast<int>((rMeter_.right - rMeter_.left - 4) * clampedPeak);
        if (fillW > 2) {
            RECT rf = {rMeter_.left + 2, rMeter_.top + 2, rMeter_.left + 2 + fillW, rMeter_.bottom - 2};
            const COLORREF col = (clampedPeak > 0.90) ? RGB(235, 85, 85)
                                 : (clampedPeak > 0.65) ? RGB(235, 185, 65)
                                                        : RGB(72, 212, 142);
            drawRoundedRect(hdc, rf, col, col, 3);
        }

        // Live status strip
        const COLORREF stBg = status.active
                                  ? (status.usedFallback ? RGB(48, 40, 24) : RGB(22, 42, 34))
                                  : RGB(54, 26, 28);
        const COLORREF stBorder = status.active
                                      ? (status.usedFallback ? RGB(175, 135, 55) : RGB(58, 140, 98))
                                      : RGB(185, 72, 72);
        const COLORREF stText = status.active
                                    ? (status.usedFallback ? RGB(248, 212, 128) : RGB(155, 235, 190))
                                    : RGB(255, 165, 165);
        drawRoundedRect(hdc, rStatusBox_, stBg, stBorder, 6);
        SelectObject(hdc, fontSmall);
        std::wstring stLine;
        if (status.active) {
            stLine = L"Active: " + status.activeDeviceName +
                     L"   |   " + std::to_wstring(status.sampleRate) + L" Hz, " +
                     std::to_wstring(status.channels) + L" ch, buffer " +
                     std::to_wstring(status.bufferFrames) + L" frames";
            if (status.usedFallback && !status.message.empty()) {
                stLine += L"   (" + status.message + L")";
            }
        } else {
            stLine = L"Audio inactive: " + (status.message.empty() ? L"No output device" : status.message);
        }
        RECT rStPad = {rStatusBox_.left + 12, rStatusBox_.top, rStatusBox_.right - 12, rStatusBox_.bottom};
        drawTextW(hdc, rStPad, stLine, stText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // Routing Tip (NAM / Virtual Cable / DAW)
        drawRoundedRect(hdc, rTipBox_, RGB(24, 28, 36), RGB(48, 56, 72), 6);
        SelectObject(hdc, fontSmall);
        RECT rTipPad = {rTipBox_.left + 12, rTipBox_.top + 6, rTipBox_.right - 12, rTipBox_.bottom - 6};
        drawTextW(hdc, rTipPad,
                  L"Routing to NAM / Amp Sim / DAW: Select a virtual cable (e.g. \"CABLE Input (VB-Audio Virtual Cable)\") "
                  L"or audio interface loopback as Audio output above, then choose the matching input (e.g. \"CABLE Output\") in NAM. "
                  L"Use \"Check\" to verify signal flow.",
                  RGB(150, 168, 196), DT_LEFT | DT_WORDBREAK);

        // Divider
        HPEN divPen = CreatePen(PS_SOLID, 1, RGB(48, 54, 66));
        HGDIOBJ oldP = SelectObject(hdc, divPen);
        MoveToEx(hdc, rCard_.left + 24, rMidiHdr_.top - 14, nullptr);
        LineTo(hdc, rCard_.right - 24, rMidiHdr_.top - 14);
        SelectObject(hdc, oldP);
        DeleteObject(divPen);

        // ---- MIDI INPUT Section ----
        SelectObject(hdc, fontTitle);
        drawTextW(hdc, rMidiHdr_, L"MIDI INPUT", RGB(120, 185, 255), DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        SelectObject(hdc, fontUi);
        drawTextW(hdc, rLblMidi_, L"Device:", RGB(195, 202, 214), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        const std::wstring midiLabel = (selectedMidiIdx_ >= 0 && selectedMidiIdx_ < static_cast<int>(midiDevices_.size()))
                                           ? midiDevices_[static_cast<size_t>(selectedMidiIdx_)].name
                                           : L"- None -";
        drawDropdownBox(hdc, rDropMidi_, midiLabel, openMenu_ == OpenMenu::MidiInput, fontUi);

        // Bottom buttons: Default & Refresh
        drawButton(hdc, rBtnDefault_, L"Default", RGB(44, 49, 60), RGB(76, 84, 100), RGB(230, 234, 242), fontUi);
        drawButton(hdc, rBtnRefresh_, L"Refresh", RGB(44, 49, 60), RGB(76, 84, 100), RGB(230, 234, 242), fontUi);

        // Active popup dropdown overlay (drawn last so it sits on top)
        if (openMenu_ != OpenMenu::None) {
            paintOpenDropdown(hdc, fontUi);
        }
    }

    AudioSettingsAction onMouseDown(int mx, int my) {
        AudioSettingsAction act{};
        POINT pt{mx, my};
        auto inRect = [&](RECT r) { return PtInRect(&r, pt) != 0; };

        // 1. If a dropdown menu is open, handle selection or dismiss
        if (openMenu_ != OpenMenu::None) {
            const auto items = currentMenuItems();
            const RECT pop = currentMenuRect(static_cast<int>(items.size()));
            if (inRect(pop)) {
                const int relY = my - pop.top - 4;
                const int idx = menuScroll_ + relY / kMenuItemH;
                if (idx >= 0 && idx < static_cast<int>(items.size())) {
                    act = applyMenuSelection(openMenu_, idx);
                }
                openMenu_ = OpenMenu::None;
                menuScroll_ = 0;
                return act;
            }
            // Clicked outside popup: close it (and if clicking the same trigger, just close)
            const OpenMenu prev = openMenu_;
            openMenu_ = OpenMenu::None;
            menuScroll_ = 0;
            if ((prev == OpenMenu::DriverMode && inRect(rDropDriver_)) ||
                (prev == OpenMenu::OutputDevice && inRect(rDropOutput_)) ||
                (prev == OpenMenu::ChannelRoute && inRect(rDropChannel_)) ||
                (prev == OpenMenu::BufferSize && inRect(rDropBuffer_)) ||
                (prev == OpenMenu::MidiInput && inRect(rDropMidi_))) {
                return act;
            }
        }

        // 2. Dropdown triggers
        if (inRect(rDropDriver_))  { openMenu_ = OpenMenu::DriverMode;   menuScroll_ = 0; return act; }
        if (inRect(rDropOutput_))  { openMenu_ = OpenMenu::OutputDevice; menuScroll_ = 0; return act; }
        if (inRect(rDropChannel_)) { openMenu_ = OpenMenu::ChannelRoute; menuScroll_ = 0; return act; }
        if (inRect(rDropBuffer_))  { openMenu_ = OpenMenu::BufferSize;   menuScroll_ = 0; return act; }
        if (inRect(rDropMidi_))    { openMenu_ = OpenMenu::MidiInput;    menuScroll_ = 0; return act; }

        // 3. Action buttons
        if (inRect(rBtnCheck_)) {
            act.kind = AudioSettingsActionKind::TriggerCheckTone;
            return act;
        }
        if (inRect(rBtnDefault_)) {
            settings_.driverMode = pg::audio::DriverMode::Standard;
            settings_.deviceId.clear();
            settings_.deviceName.clear();
            settings_.channelMode = pg::audio::ChannelMode::StereoPair;
            settings_.channelStart = 0;
            settings_.bufferSizeSamples = 1024;
            syncChannelOptions();
            act.kind = AudioSettingsActionKind::ApplyAudioSettings;
            act.settings = settings_;
            return act;
        }
        if (inRect(rBtnRefresh_)) {
            act.kind = AudioSettingsActionKind::RefreshDevices;
            return act;
        }

        return act;
    }

    void onMouseMove(int mx, int my) {
        hoverPt_ = {mx, my};
    }

    void onMouseWheel(int delta) {
        if (openMenu_ == OpenMenu::None) return;
        const int total = static_cast<int>(currentMenuItems().size());
        const int maxVis = kMaxMenuVisible;
        if (total <= maxVis) return;
        menuScroll_ = std::clamp(menuScroll_ + (delta < 0 ? 1 : -1), 0, total - maxVis);
    }

private:
    static constexpr int kMenuItemH = 30;
    static constexpr int kMaxMenuVisible = 9;

    pg::audio::AudioSettings settings_{};
    std::vector<pg::audio::AudioDeviceInfo> outputDevices_;
    std::vector<pg::audio::ChannelRouteOption> channelOptions_;
    std::vector<pg::audio::MidiDeviceInfo> midiDevices_;
    int selectedMidiIdx_ = 0;

    OpenMenu openMenu_ = OpenMenu::None;
    int menuScroll_ = 0;
    POINT hoverPt_{0, 0};

    RECT lastArea_{};
    RECT rCard_{};
    RECT rAudioHdr_{};
    RECT rLblDriver_{}, rDropDriver_{};
    RECT rLblOutput_{}, rDropOutput_{}, rDropChannel_{}, rBtnCheck_{};
    RECT rLblBuffer_{}, rDropBuffer_{}, rBufferNote_{};
    RECT rLblLevel_{}, rMeter_{};
    RECT rStatusBox_{}, rTipBox_{};
    RECT rMidiHdr_{}, rLblMidi_{}, rDropMidi_{};
    RECT rBtnDefault_{}, rBtnRefresh_{};

    int findSelectedDeviceIdx() const {
        if (outputDevices_.empty()) return -1;
        if (settings_.deviceId.empty()) return 0;
        for (size_t i = 1; i < outputDevices_.size(); ++i) {
            if (outputDevices_[i].id == settings_.deviceId) return static_cast<int>(i);
        }
        if (!settings_.deviceName.empty()) {
            for (size_t i = 1; i < outputDevices_.size(); ++i) {
                if (outputDevices_[i].name == settings_.deviceName) return static_cast<int>(i);
            }
        }
        return 0;
    }

    void syncChannelOptions() {
        const int idx = findSelectedDeviceIdx();
        const int ch = (idx >= 0 && idx < static_cast<int>(outputDevices_.size()))
                           ? outputDevices_[static_cast<size_t>(idx)].mixChannels
                           : 2;
        channelOptions_ = pg::audio::buildChannelOptions(ch);
        if (pg::audio::findChannelOptionIndex(channelOptions_, settings_.channelMode, settings_.channelStart) == 0 &&
            !channelOptions_.empty()) {
            // Clamp if the saved channel is out of range for the newly selected device
            if (settings_.channelStart >= ch ||
                (settings_.channelMode == pg::audio::ChannelMode::StereoPair && settings_.channelStart + 1 >= ch)) {
                settings_.channelMode = channelOptions_[0].mode;
                settings_.channelStart = channelOptions_[0].startChannel;
            }
        }
    }

    void computeLayout(RECT area) {
        const int availW = area.right - area.left;
        const int cardW = std::min(880, std::max(720, availW - 80));
        const int cardX = area.left + (availW - cardW) / 2;
        const int cardY = area.top + 26;
        const int cardH = 540;
        rCard_ = {cardX, cardY, cardX + cardW, cardY + cardH};

        const int padL = cardX + 28;
        const int lblW = 128;
        const int ctrlX = padL + lblW + 14;
        const int rightEdge = rCard_.right - 28;
        const int rowH = 34;

        int y = cardY + 22;
        rAudioHdr_ = {padL, y, rightEdge, y + 26};
        y += 38;

        // Device (Driver mode)
        rLblDriver_  = {padL, y, padL + lblW, y + rowH};
        rDropDriver_ = {ctrlX, y, ctrlX + 390, y + rowH};
        y += 46;

        // Audio output + Channel + Check
        const int checkW = 86;
        const int chW = 160;
        const int gap = 10;
        const int outW = std::max(260, (rightEdge - ctrlX) - chW - checkW - 2 * gap);
        rLblOutput_   = {padL, y, padL + lblW, y + rowH};
        rDropOutput_  = {ctrlX, y, ctrlX + outW, y + rowH};
        rDropChannel_ = {rDropOutput_.right + gap, y, rDropOutput_.right + gap + chW, y + rowH};
        rBtnCheck_    = {rDropChannel_.right + gap, y, rightEdge, y + rowH};
        y += 46;

        // Buffer size
        rLblBuffer_  = {padL, y, padL + lblW, y + rowH};
        rDropBuffer_ = {ctrlX, y, ctrlX + 124, y + rowH};
        rBufferNote_ = {rDropBuffer_.right + 12, y, rightEdge, y + rowH};
        y += 46;

        // Output level meter
        rLblLevel_ = {padL, y, padL + lblW, y + 22};
        rMeter_    = {ctrlX, y + 4, rightEdge, y + 18};
        y += 34;

        // Live status box
        rStatusBox_ = {padL, y, rightEdge, y + 36};
        y += 46;

        // Tip box
        rTipBox_ = {padL, y, rightEdge, y + 54};
        y += 82;

        // MIDI INPUT section
        rMidiHdr_ = {padL, y, rightEdge, y + 26};
        y += 38;
        rLblMidi_  = {padL, y, padL + lblW, y + rowH};
        rDropMidi_ = {ctrlX, y, rightEdge, y + rowH};
        y += 54;

        // Bottom buttons
        rBtnDefault_ = {padL, y, padL + 104, y + 34};
        rBtnRefresh_ = {rBtnDefault_.right + 12, y, rBtnDefault_.right + 116, y + 34};
    }

    std::vector<std::wstring> currentMenuItems() const {
        std::vector<std::wstring> items;
        switch (openMenu_) {
        case OpenMenu::DriverMode:
            items.push_back(pg::audio::fromUtf8(pg::audio::driverModeName(pg::audio::DriverMode::Standard)));
            items.push_back(pg::audio::fromUtf8(pg::audio::driverModeName(pg::audio::DriverMode::WasapiExclusive)));
            break;
        case OpenMenu::OutputDevice:
            for (const auto& d : outputDevices_) items.push_back(d.name);
            break;
        case OpenMenu::ChannelRoute:
            for (const auto& c : channelOptions_) items.push_back(pg::audio::fromUtf8(c.label));
            break;
        case OpenMenu::BufferSize:
            for (int v : pg::audio::kBufferSizes) items.push_back(std::to_wstring(v) + L" samples");
            break;
        case OpenMenu::MidiInput:
            for (const auto& m : midiDevices_) items.push_back(m.name);
            break;
        case OpenMenu::None:
            break;
        }
        return items;
    }

    int currentMenuSelectedIdx() const {
        switch (openMenu_) {
        case OpenMenu::DriverMode:
            return (settings_.driverMode == pg::audio::DriverMode::WasapiExclusive) ? 1 : 0;
        case OpenMenu::OutputDevice:
            return findSelectedDeviceIdx();
        case OpenMenu::ChannelRoute:
            return pg::audio::findChannelOptionIndex(channelOptions_, settings_.channelMode, settings_.channelStart);
        case OpenMenu::BufferSize:
            for (size_t i = 0; i < pg::audio::kBufferSizes.size(); ++i) {
                if (pg::audio::kBufferSizes[i] == settings_.bufferSizeSamples) return static_cast<int>(i);
            }
            return 3;
        case OpenMenu::MidiInput:
            return selectedMidiIdx_;
        case OpenMenu::None:
            return -1;
        }
        return -1;
    }

    RECT currentMenuAnchor() const {
        switch (openMenu_) {
        case OpenMenu::DriverMode:   return rDropDriver_;
        case OpenMenu::OutputDevice: return rDropOutput_;
        case OpenMenu::ChannelRoute: return rDropChannel_;
        case OpenMenu::BufferSize:   return rDropBuffer_;
        case OpenMenu::MidiInput:    return rDropMidi_;
        case OpenMenu::None:         return {0, 0, 0, 0};
        }
        return {0, 0, 0, 0};
    }

    RECT currentMenuRect(int itemCount) const {
        const RECT anc = currentMenuAnchor();
        const int vis = std::min(std::max(1, itemCount), kMaxMenuVisible);
        const int h = vis * kMenuItemH + 8;
        const int w = std::max<int>(anc.right - anc.left, 180);
        int top = anc.bottom + 2;
        if (top + h > lastArea_.bottom - 10 && anc.top - h - 2 >= lastArea_.top) {
            top = anc.top - h - 2;
        }
        return {anc.left, top, anc.left + w, top + h};
    }

    AudioSettingsAction applyMenuSelection(OpenMenu menu, int idx) {
        AudioSettingsAction act{};
        switch (menu) {
        case OpenMenu::DriverMode:
            settings_.driverMode = (idx == 1) ? pg::audio::DriverMode::WasapiExclusive
                                              : pg::audio::DriverMode::Standard;
            act.kind = AudioSettingsActionKind::ApplyAudioSettings;
            act.settings = settings_;
            break;
        case OpenMenu::OutputDevice:
            if (idx >= 0 && idx < static_cast<int>(outputDevices_.size())) {
                settings_.deviceId = outputDevices_[static_cast<size_t>(idx)].id;
                settings_.deviceName = (idx == 0) ? L"" : outputDevices_[static_cast<size_t>(idx)].name;
                syncChannelOptions();
                act.kind = AudioSettingsActionKind::ApplyAudioSettings;
                act.settings = settings_;
            }
            break;
        case OpenMenu::ChannelRoute:
            if (idx >= 0 && idx < static_cast<int>(channelOptions_.size())) {
                settings_.channelMode = channelOptions_[static_cast<size_t>(idx)].mode;
                settings_.channelStart = channelOptions_[static_cast<size_t>(idx)].startChannel;
                act.kind = AudioSettingsActionKind::ApplyAudioSettings;
                act.settings = settings_;
            }
            break;
        case OpenMenu::BufferSize:
            if (idx >= 0 && idx < static_cast<int>(pg::audio::kBufferSizes.size())) {
                settings_.bufferSizeSamples = pg::audio::kBufferSizes[static_cast<size_t>(idx)];
                act.kind = AudioSettingsActionKind::ApplyAudioSettings;
                act.settings = settings_;
            }
            break;
        case OpenMenu::MidiInput:
            if (idx >= 0 && idx < static_cast<int>(midiDevices_.size())) {
                selectedMidiIdx_ = idx;
                act.kind = AudioSettingsActionKind::SelectMidiDevice;
                act.midiIndex = midiDevices_[static_cast<size_t>(idx)].deviceIndex;
                act.midiName = (idx == 0) ? L"__NONE__" : midiDevices_[static_cast<size_t>(idx)].name;
                settings_.midiDeviceName = act.midiName;
            }
            break;
        case OpenMenu::None:
            break;
        }
        return act;
    }

    void paintOpenDropdown(HDC hdc, HFONT fontUi) {
        const auto items = currentMenuItems();
        if (items.empty()) return;
        const RECT pop = currentMenuRect(static_cast<int>(items.size()));
        const int selIdx = currentMenuSelectedIdx();
        const int vis = std::min(static_cast<int>(items.size()), kMaxMenuVisible);

        drawRoundedRect(hdc, pop, RGB(24, 27, 34), RGB(95, 145, 220), 6);
        SelectObject(hdc, fontUi);

        for (int i = 0; i < vis; ++i) {
            const int idx = menuScroll_ + i;
            if (idx >= static_cast<int>(items.size())) break;
            RECT ir = {pop.left + 4, pop.top + 4 + i * kMenuItemH, pop.right - 4, pop.top + 4 + (i + 1) * kMenuItemH};
            const bool hovered = PtInRect(&ir, hoverPt_) != 0;
            const bool selected = (idx == selIdx);
            if (hovered || selected) {
                const COLORREF fill = hovered ? RGB(48, 114, 198) : RGB(38, 52, 74);
                drawRoundedRect(hdc, ir, fill, fill, 4);
            }
            RECT tr = {ir.left + 10, ir.top, ir.right - 10, ir.bottom};
            drawTextW(hdc, tr, items[static_cast<size_t>(idx)],
                      (hovered || selected) ? RGB(255, 255, 255) : RGB(210, 216, 228),
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    }

    static void drawRoundedRect(HDC hdc, RECT r, COLORREF fill, COLORREF border, int rad = 6) {
        HBRUSH br = CreateSolidBrush(fill);
        HPEN pen = CreatePen(PS_SOLID, 1, border);
        HGDIOBJ oldB = SelectObject(hdc, br);
        HGDIOBJ oldP = SelectObject(hdc, pen);
        RoundRect(hdc, r.left, r.top, r.right, r.bottom, rad, rad);
        SelectObject(hdc, oldB);
        SelectObject(hdc, oldP);
        DeleteObject(br);
        DeleteObject(pen);
    }

    static void drawTextW(HDC hdc, RECT r, const std::wstring& txt, COLORREF col, UINT fmt) {
        SetTextColor(hdc, col);
        SetBkMode(hdc, TRANSPARENT);
        DrawTextW(hdc, txt.c_str(), static_cast<int>(txt.size()), &r, fmt);
    }

    static void drawDropdownBox(HDC hdc, RECT r, const std::wstring& label, bool active, HFONT font) {
        drawRoundedRect(hdc, r,
                        active ? RGB(42, 49, 62) : RGB(36, 41, 51),
                        active ? RGB(100, 175, 255) : RGB(68, 76, 92), 5);
        SelectObject(hdc, font);
        RECT tr = {r.left + 12, r.top, r.right - 28, r.bottom};
        drawTextW(hdc, tr, label, RGB(236, 240, 248), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        RECT ar = {r.right - 24, r.top, r.right - 6, r.bottom};
        drawTextW(hdc, ar, active ? L"\u25B4" : L"\u25BE", RGB(165, 176, 196), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    static void drawButton(HDC hdc, RECT r, const std::wstring& label,
                           COLORREF fill, COLORREF border, COLORREF textCol, HFONT font) {
        drawRoundedRect(hdc, r, fill, border, 5);
        SelectObject(hdc, font);
        drawTextW(hdc, r, label, textCol, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
};

} // namespace pg::ui
