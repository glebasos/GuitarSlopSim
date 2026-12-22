#pragma once

#include "app/audio_output.h"
#include "ui/look.h"
#include "ui/tooltip.h"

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
               const look::Fonts& fonts,
               const pg::audio::AudioRuntimeStatus& status,
               double masterPeak) {
        lastArea_ = area;
        computeLayout(area);

        using namespace look;
        Gdiplus::Graphics g(hdc);
        Painter p(g, fonts);
        auto label = [&](const RECT& r, const wchar_t* t) { p.text(toF(r), t, Type::Label, soft()); };
        auto drop = [&](const RECT& r, const std::wstring& t, OpenMenu m) {
            St st;
            st.hover = PtInRect(&r, hoverPt_) != 0 || openMenu_ == m;
            p.round(toF(r), 4, st.hover ? raised2() : raised());
            p.text(RectF(static_cast<float>(r.left + 12), static_cast<float>(r.top), static_cast<float>(r.right - r.left - 36), static_cast<float>(r.bottom - r.top)), t, Type::Label, ink());
            p.arrow(static_cast<float>(r.right - 14), 0.5f * static_cast<float>(r.top + r.bottom), 0, st.hover ? amber() : dim(), 4.0f);
        };
        auto button = [&](const RECT& r, const wchar_t* t) { St st; st.hover = PtInRect(&r, hoverPt_) != 0; p.button(toF(r), t, st); };

        p.text(toF(rAudioHdr_), L"Audio output", Type::Title, ink());
        label(rLblDriver_, L"Driver");
        label(rLblOutput_, L"Device");
        label(rLblChannel_, L"Channels");
        label(rLblBuffer_, L"Buffer");
        label(rLblLevel_, L"Level");
        drop(rDropDriver_, pg::audio::fromUtf8(pg::audio::driverModeName(settings_.driverMode)), OpenMenu::DriverMode);
        const int devIdx = findSelectedDeviceIdx();
        drop(rDropOutput_, devIdx >= 0 && devIdx < static_cast<int>(outputDevices_.size()) ? outputDevices_[static_cast<size_t>(devIdx)].name
                                                                                            : std::wstring(L"Default output"), OpenMenu::OutputDevice);
        const int chIdx = pg::audio::findChannelOptionIndex(channelOptions_, settings_.channelMode, settings_.channelStart);
        drop(rDropChannel_, channelOptions_.empty() ? std::wstring(L"1/2 (stereo)") : pg::audio::fromUtf8(channelOptions_[static_cast<size_t>(chIdx)].label), OpenMenu::ChannelRoute);
        drop(rDropBuffer_, std::to_wstring(settings_.bufferSizeSamples) + L" samples", OpenMenu::BufferSize);
        const int sr = std::max(8000, status.sampleRate);
        p.text(toF(rBufferNote_), fmt(L"%.1f ms at %.4g kHz. Smaller responds faster, larger is safer against dropouts.", 1000.0 * settings_.bufferSizeSamples / sr, sr / 1000.0),
               Type::Label, dim());
        button(rBtnCheck_, L"Play a test tone");

        p.meterBar(RectF(static_cast<float>(rMeter_.left), static_cast<float>(rMeter_.top), static_cast<float>(rMeter_.right - rMeter_.left), 6), masterPeak);
        const double dB = 20.0 * std::log10(std::max(1e-6, masterPeak));
        p.text(toF(rMeterText_), dB < -59.0 ? std::wstring(L"Silent") : fmt(L"%.0f dBFS", dB), Type::Label, dB > -0.1 ? red() : dim(), Align::Right);

        // What is really running: a disc and words, not a coloured box
        std::wstring now;
        if (status.active) {
            now = L"Playing through " + status.activeDeviceName + fmt(L", %d Hz, %d channels, %d frames", status.sampleRate, status.channels, static_cast<int>(status.bufferFrames));
            if (status.usedFallback && !status.message.empty()) now += L". " + status.message;
        } else {
            now = L"No sound: " + (status.message.empty() ? std::wstring(L"no output device") : status.message);
        }
        const Col state = !status.active ? red() : status.usedFallback ? amber() : green();
        p.disc(static_cast<float>(rStatusBox_.left + 5), static_cast<float>(rStatusBox_.top + 9), 4.0f, state);
        p.wrapped(RectF(static_cast<float>(rStatusBox_.left + 18), static_cast<float>(rStatusBox_.top), static_cast<float>(rStatusBox_.right - rStatusBox_.left - 18), 36), now,
                  Type::Label, status.active && !status.usedFallback ? soft() : ink());
        p.wrapped(toF(rTipBox_), L"To play into an amp sim or a DAW, choose a virtual cable (for example \u201CCABLE Input\u201D) as the device here and its other end (\u201CCABLE Output\u201D) as the input there.",
                  Type::Label, dim());

        p.hline(static_cast<float>(rMidiHdr_.left), static_cast<float>(rMidiHdr_.right), static_cast<float>(rMidiHdr_.top - 18));
        p.text(toF(rMidiHdr_), L"MIDI input", Type::Title, ink());
        label(rLblMidi_, L"Device");
        drop(rDropMidi_, selectedMidiIdx_ > 0 && selectedMidiIdx_ < static_cast<int>(midiDevices_.size()) ? midiDevices_[static_cast<size_t>(selectedMidiIdx_)].name
                                                                                                         : std::wstring(L"None"), OpenMenu::MidiInput);
        button(rBtnRefresh_, L"Look for devices again");
        button(rBtnDefault_, L"Reset audio settings");

        if (openMenu_ != OpenMenu::None) {
            p.flush(); // the open menu covers the text under it
            paintOpenDropdown(p);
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

    // What the control under the mouse does
    look::Tip tip() const {
        if (openMenu_ != OpenMenu::None) return {};
        const struct { const RECT& r; const wchar_t *title, *text; } k[] = {
            {rDropDriver_, L"Driver", L"Standard shares the device with other programs. Exclusive takes it over, for less delay."},
            {rDropOutput_, L"Output device", L"The sound card, headphones or virtual cable that the guitar plays through."},
            {rDropChannel_, L"Channels", L"Which outputs of the device are used."},
            {rBtnCheck_, L"Test tone", L"Plays a short tone, to check the device and the channels."},
            {rDropBuffer_, L"Buffer", L"Sound prepared in advance. Smaller answers your playing faster, larger avoids crackles and dropouts."},
            {rDropMidi_, L"MIDI input", L"The keyboard or controller that plays the guitar."},
            {rBtnRefresh_, L"Look for devices again", L"Finds sound and MIDI devices that were plugged in after the start."},
            {rBtnDefault_, L"Reset audio settings", L"Standard driver, default device, channels 1/2 and a buffer of 1024 samples."}};
        for (const auto& e : k) if (PtInRect(&e.r, hoverPt_)) return {look::toF(e.r), e.title, e.text, {}};
        return {};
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
    POINT hoverPt_{-1, -1};

    RECT lastArea_{};
    RECT rAudioHdr_{};
    RECT rLblDriver_{}, rDropDriver_{};
    RECT rLblOutput_{}, rDropOutput_{}, rLblChannel_{}, rDropChannel_{}, rBtnCheck_{};
    RECT rLblBuffer_{}, rDropBuffer_{}, rBufferNote_{};
    RECT rLblLevel_{}, rMeter_{}, rMeterText_{};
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
        const int w = std::min<int>(760, area.right - area.left - 56), x = area.left + (area.right - area.left - w) / 2, right = x + w;
        const int ctrlX = x + 110, rowH = 32, step = 42;
        int y = area.top + 36;
        rAudioHdr_ = {x, y, right, y + 28};
        y += 44;
        rLblDriver_  = {x, y, ctrlX, y + rowH};
        rDropDriver_ = {ctrlX, y, right, y + rowH};
        y += step;
        rLblOutput_  = {x, y, ctrlX, y + rowH};
        rDropOutput_ = {ctrlX, y, right, y + rowH};
        y += step;
        rLblChannel_  = {x, y, ctrlX, y + rowH};
        rDropChannel_ = {ctrlX, y, ctrlX + 200, y + rowH};
        rBtnCheck_    = {right - 150, y, right, y + rowH};
        y += step;
        rLblBuffer_  = {x, y, ctrlX, y + rowH};
        rDropBuffer_ = {ctrlX, y, ctrlX + 140, y + rowH};
        rBufferNote_ = {rDropBuffer_.right + 14, y, right, y + rowH};
        y += step;
        rLblLevel_  = {x, y, ctrlX, y + 20};
        rMeter_     = {ctrlX, y + 7, right - 84, y + 13};
        rMeterText_ = {right - 76, y, right, y + 20};
        y += 36;
        rStatusBox_ = {ctrlX, y, right, y + 36};
        y += 44;
        rTipBox_ = {ctrlX, y, right, y + 40};
        y += 88;
        rMidiHdr_ = {x, y, right, y + 28};
        y += 44;
        rLblMidi_  = {x, y, ctrlX, y + rowH};
        rDropMidi_ = {ctrlX, y, right, y + rowH};
        y += 56;
        rBtnRefresh_ = {ctrlX, y, ctrlX + 180, y + rowH};
        rBtnDefault_ = {ctrlX + 188, y, ctrlX + 358, y + rowH};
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

    void paintOpenDropdown(look::Painter& p) const {
        using namespace look;
        const auto items = currentMenuItems();
        if (items.empty()) return;
        const RECT pop = currentMenuRect(static_cast<int>(items.size()));
        const int selIdx = currentMenuSelectedIdx();
        const RectF box = toF(pop);
        p.round(RectF(box.X + 3, box.Y + 4, box.Width, box.Height), 5, rgb(0, 0, 0, 120));
        p.round(box, 5, raised());
        for (int i = 0; i < std::min(static_cast<int>(items.size()), kMaxMenuVisible); ++i) {
            const int idx = menuScroll_ + i;
            if (idx >= static_cast<int>(items.size())) break;
            const RECT ir = {pop.left + 4, pop.top + 4 + i * kMenuItemH, pop.right - 4, pop.top + 4 + (i + 1) * kMenuItemH};
            const bool hovered = PtInRect(&ir, hoverPt_) != 0, selected = idx == selIdx;
            const RectF q = toF(ir);
            if (hovered) p.round(q, 3, raised2());
            if (selected) p.disc(q.X + 11, q.Y + 0.5f * q.Height, 3.5f, amber());
            p.text(RectF(q.X + 24, q.Y, q.Width - 32, q.Height), items[static_cast<size_t>(idx)], Type::Label, hovered || selected ? ink() : soft());
        }
    }
};

} // namespace pg::ui
