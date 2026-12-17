#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <avrt.h>

#include "core/guitar_engine.h"
#include "core/performance_layer.h"
#include "tab/gp_reader.h"
#include "tab/tab_compiler.h"
#include "tab/tab_player.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

namespace {

enum class CmdType : uint8_t {
    NoteOn,
    NoteOff,
    PluckStringFret,
    StrumChord,
    SetInstrument,
    SetPickup,
    SetKnobs,
    SetPluckStyle,
    SetPickPos,
    SetPalmMute,
    SetPitchBend,
    SetSustain,
    SetPlayMode,
    RawMidi,   // a = status byte (with channel), b = data1, y = data2
    ResetAll,
    TabLoad,   // ptr = const CompiledTab* (or nullptr), a = autoplay, x = start time
    TabPlay,
    TabPause,
    TabStop,
    TabSeek,   // x = song seconds
    TabSpeed   // x = playback speed factor
};

struct AudioCmd {
    CmdType type = CmdType::ResetAll;
    int a = 0;
    int b = 0;
    double x = 0.0;
    double y = 0.0;
    std::array<int, 6> chordFrets{};
    const void* ptr = nullptr;
};

// Lock-free Single-Producer Single-Consumer / Multi-Producer safe command queue (mutex-free atomic spin for UI/MIDI -> Audio)
class CmdQueue {
public:
    static constexpr size_t kCap = 256;
    bool push(const AudioCmd& c) {
        while (lock_.test_and_set(std::memory_order_acquire)) {}
        size_t next = (head_ + 1) % kCap;
        bool ok = false;
        if (next != tail_.load(std::memory_order_relaxed)) {
            buf_[head_] = c;
            head_ = next;
            ok = true;
        }
        lock_.clear(std::memory_order_release);
        return ok;
    }

    bool pop(AudioCmd& out) {
        size_t t = tail_.load(std::memory_order_relaxed);
        if (t == head_.load(std::memory_order_acquire)) return false;
        out = buf_[t];
        tail_.store((t + 1) % kCap, std::memory_order_release);
        return true;
    }

private:
    AudioCmd buf_[kCap]{};
    std::atomic<size_t> head_{0};
    std::atomic<size_t> tail_{0};
    std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
};

struct ChordDef {
    const char* name;
    std::array<int, 6> frets;
};

constexpr ChordDef kChords[8] = {
    {"Em",    { 0, 2, 2, 0, 0, 0}},
    {"Am",    {-1, 0, 2, 2, 1, 0}},
    {"C",     {-1, 3, 2, 0, 1, 0}},
    {"G",     { 3, 2, 0, 0, 0, 3}},
    {"D",     {-1,-1, 0, 2, 3, 2}},
    {"E",     { 0, 2, 2, 1, 0, 0}},
    {"Dm9",   {-1, 5, 3, 5, 5,-1}},
    {"Cmaj9", {-1, 3, 2, 4, 3,-1}},
};

struct AppState {
    CmdQueue queue;
    std::atomic<bool> running{true};
    std::atomic<double> cpuPct{0.0};
    std::atomic<double> masterPeak{0.0};
    std::atomic<int> playModeVis{0};   // performance-layer mode (also changed by MIDI keyswitches)
    std::atomic<double> stringEnergyVis[6]{};

    // Scope ring buffer (mono visualization)
    static constexpr int kScopeN = 512;
    float scopeBuf[kScopeN]{};
    std::atomic<int> scopeWrite{0};

    // UI state (main thread only)
    int instrumentIdx = 0; // 0..4
    int pickupIdx = 4;     // 0..4
    int pluckStyleIdx = 1; // 0..5 (Stiff, Medium, Nail, Flesh, Slap, Pop)
    int activeChord = 0;
    double elecVol = 1.0;
    double elecTone = 0.88;
    double pickPos = 0.82;
    double palmMute = 0.0;
    double pitchBend = 0.0;
    std::array<int, 6> displayFrets{0, 0, 0, 0, 0, 0};

    bool draggingStrum = false;
    int lastStrumString = -1;
    int draggingSlider = -1; // 0=Vol, 1=Tone, 2=PickPos, 3=PalmMute

    std::string midiDeviceName = "No MIDI device";
    HMIDIIN hMidiIn = nullptr;

    // ---- Guitar Pro tab player ----
    // published by the audio thread
    std::atomic<double> tabTime{0.0};
    std::atomic<bool> tabPlaying{false};
    std::atomic<const void*> tabActive{nullptr};
    std::atomic<int> tabFrets[6]{};
    // UI thread only
    std::unique_ptr<pg::tab::Song> song;
    std::vector<int> playable;            // song track indices offered in the selector
    int trackSel = 0;                     // index into playable
    std::unique_ptr<pg::tab::CompiledTab> tab;
    std::vector<std::unique_ptr<pg::tab::CompiledTab>> retiredTabs;
    std::wstring fileName, titleW, artistW, trackW;
    std::array<int, 6> engineTuning{40, 45, 50, 55, 59, 64};
    double tabSpeed = 1.0;
};

static AppState gApp;

// ---- MIDI Input Callback (WinMM) ----
void CALLBACK midiInProc(HMIDIIN, UINT wMsg, DWORD_PTR, DWORD_PTR dwParam1, DWORD_PTR) {
    if (wMsg != MIM_DATA) return;
    const uint8_t status = static_cast<uint8_t>(dwParam1 & 0xFF);
    if (status < 0x80 || status >= 0xF0) return; // channel-voice messages only
    AudioCmd cmd{};
    cmd.type = CmdType::RawMidi;
    cmd.a = status;
    cmd.b = static_cast<int>((dwParam1 >> 8) & 0x7F);
    cmd.y = static_cast<double>((dwParam1 >> 16) & 0x7F);
    gApp.queue.push(cmd);
}

// MIDI -> performance layer (channel, MPE bends with RPN 0 ranges, CC1/2/11/64, aftertouch)
struct MidiRouter {
    double bendRange[16]{};
    bool rangeSet[16]{};
    int rpnMsb[16]{}, rpnLsb[16]{};
    MidiRouter() { for (int c = 0; c < 16; ++c) { bendRange[c] = 2.0; rpnMsb[c] = rpnLsb[c] = 127; } }

    void route(pg::GuitarEngine& engine, pg::PerformanceLayer& perf, int statusByte, int d1, int d2) {
        const int status = statusByte & 0xF0, ch = statusByte & 0x0F;
        const bool mpe = perf.pitchWheelMode() == pg::PitchWheelMode::Mpe;
        switch (status) {
        case 0x90:
            if (d2 > 0) { perf.noteOn(engine, d1, d2 / 127.0, ch); break; }
            [[fallthrough]];
        case 0x80: perf.noteOff(engine, d1, ch); break;
        case 0xE0: {
            const double norm = (((d2 << 7) | d1) - 8192) / 8192.0;
            const bool member = mpe && ch != 0;
            const double range = rangeSet[ch] ? bendRange[ch] : (member ? 48.0 : 2.0);
            if (member) perf.setChannelBend(engine, ch, norm * range);
            else perf.setPitchWheel(engine, norm * range);
            break;
        }
        case 0xD0: perf.setChannelPressure(engine, ch, d1 / 127.0); break;
        case 0xA0: perf.setPolyPressure(engine, d1, d2 / 127.0); break;
        case 0xB0:
            switch (d1) {
            case 1: perf.setVibratoAmount(engine, d2 / 127.0); break;
            case 2: perf.setPalmMute(engine, d2 / 127.0); break;
            case 11: perf.setPalmDistance(engine, 1.0e-3 * (10.0 + 35.0 * d2 / 127.0)); break;
            case 64: perf.setSustainPedal(engine, d2 >= 64); break;
            case 101: rpnMsb[ch] = d2; break;
            case 100: rpnLsb[ch] = d2; break;
            case 6: if (rpnMsb[ch] == 0 && rpnLsb[ch] == 0) { bendRange[ch] = d2; rangeSet[ch] = true; } break;
            case 120: case 123: perf.allNotesOff(engine); break;
            default: break;
            }
            break;
        default: break;
        }
    }
};

// ---- Dedicated Real-Time WASAPI Audio Thread ----
void audioThreadMain() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    IMMDeviceEnumerator* pEnum = nullptr;
    IMMDevice* pDevice = nullptr;
    IAudioClient* pClient = nullptr;
    IAudioRenderClient* pRender = nullptr;
    WAVEFORMATEX* pwfx = nullptr;

    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&pEnum));
    if (FAILED(hr) || !pEnum) { CoUninitialize(); return; }

    hr = pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDevice);
    if (FAILED(hr) || !pDevice) { pEnum->Release(); CoUninitialize(); return; }

    hr = pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&pClient));
    if (FAILED(hr) || !pClient) { pDevice->Release(); pEnum->Release(); CoUninitialize(); return; }

    hr = pClient->GetMixFormat(&pwfx);
    if (FAILED(hr) || !pwfx) { pClient->Release(); pDevice->Release(); pEnum->Release(); CoUninitialize(); return; }

    // 20 ms shared-mode buffer (low latency, glitch-free)
    const REFERENCE_TIME hnsBufDur = 200000;
    hr = pClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, hnsBufDur, 0, pwfx, nullptr);
    if (FAILED(hr)) {
        CoTaskMemFree(pwfx); pClient->Release(); pDevice->Release(); pEnum->Release(); CoUninitialize(); return;
    }

    UINT32 bufferFrames = 0;
    pClient->GetBufferSize(&bufferFrames);
    pClient->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&pRender));

    const double sampleRate = static_cast<double>(pwfx->nSamplesPerSec);
    const int nChannels = pwfx->nChannels;
    const bool isFloat = (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
        (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
         reinterpret_cast<WAVEFORMATEXTENSIBLE*>(pwfx)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);

    pg::GuitarEngine engine;
    pg::PerformanceLayer perf;
    engine.init(pg::InstrumentType::ClassicalSpruce, sampleRate, pg::StringSolverType::ModalSav);
    perf.init(sampleRate);
    pg::PluckStyle curStyle = pg::PluckStyle::MediumPick;
    double curPickPos = 0.82;
    int curInstrument = 0;
    std::array<int, pg::kNumStrings> tuning{40, 45, 50, 55, 59, 64};
    MidiRouter midi;
    pg::tab::TabPlayer tabPlayer;
    tabPlayer.init(sampleRate);
    auto reinitEngine = [&]() {
        engine.init(static_cast<pg::InstrumentType>(curInstrument), sampleRate, pg::StringSolverType::ModalSav, &tuning);
        const pg::PlayMode keep = perf.playMode();
        perf.init(sampleRate);
        perf.setPlayMode(keep);
        perf.setPluckStyle(curStyle);
        perf.setPickPosition(curPickPos);
    };

    pClient->Start();

    while (gApp.running.load(std::memory_order_relaxed)) {
        UINT32 padding = 0;
        if (FAILED(pClient->GetCurrentPadding(&padding))) break;
        UINT32 avail = (bufferFrames > padding) ? (bufferFrames - padding) : 0;
        if (avail < 64) {
            Sleep(2);
            continue;
        }
        UINT32 toWrite = std::min<UINT32>(avail, 256);

        // Drain lock-free command queue
        AudioCmd cmd{};
        while (gApp.queue.pop(cmd)) {
            switch (cmd.type) {
            case CmdType::NoteOn:
                perf.noteOn(engine, cmd.a, std::clamp(cmd.x, 0.1, 1.0));
                break;
            case CmdType::NoteOff:
                perf.noteOff(engine, cmd.a);
                break;
            case CmdType::PluckStringFret: // fretboard click: realised with the current technique
                perf.playAt(engine, cmd.a, cmd.b, std::clamp(cmd.x, 0.15, 1.0));
                break;
            case CmdType::StrumChord:
                perf.strumChord(engine, cmd.chordFrets, cmd.a != 0, 26.0, std::clamp(cmd.x, 0.2, 1.0), curStyle);
                break;
            case CmdType::SetInstrument:
                curInstrument = std::clamp(cmd.a, 0, 4);
                reinitEngine();
                break;
            case CmdType::SetPickup:
                engine.setPickupSelector(static_cast<pg::ElectricPath::PickupSelector>(std::clamp(cmd.a, 0, 4)));
                break;
            case CmdType::SetKnobs:
                engine.setElectricKnobs(cmd.x, cmd.y);
                break;
            case CmdType::SetPluckStyle:
                curStyle = static_cast<pg::PluckStyle>(std::clamp(cmd.a, 0, 5));
                perf.setPluckStyle(curStyle);
                tabPlayer.setPluckStyle(curStyle);
                break;
            case CmdType::SetPickPos:
                curPickPos = std::clamp(cmd.x, 0.15, 0.95);
                perf.setPickPosition(curPickPos);
                tabPlayer.setPickPosition(curPickPos);
                break;
            case CmdType::SetPalmMute:
                perf.setPalmMute(engine, std::clamp(cmd.x, 0.0, 1.0));
                tabPlayer.setUserPalm(std::clamp(cmd.x, 0.0, 1.0));
                break;
            case CmdType::SetPitchBend:
                perf.setPitchWheel(engine, std::clamp(cmd.x, -2.0, 4.0));
                break;
            case CmdType::SetSustain:
                perf.setSustainPedal(engine, cmd.a != 0);
                break;
            case CmdType::SetPlayMode:
                perf.setPlayMode(static_cast<pg::PlayMode>(std::clamp(cmd.a, 0, pg::kNumPlayModes - 1)));
                break;
            case CmdType::RawMidi:
                midi.route(engine, perf, cmd.a, cmd.b, static_cast<int>(cmd.y));
                break;
            case CmdType::ResetAll:
                engine.reset();
                perf.reset();
                break;
            case CmdType::TabLoad: {
                const auto* tab = static_cast<const pg::tab::CompiledTab*>(cmd.ptr);
                tabPlayer.setTab(engine, nullptr);
                const std::array<int, pg::kNumStrings> want = tab ? tab->engineTuning : std::array<int, pg::kNumStrings>{40, 45, 50, 55, 59, 64};
                if (want != tuning) { tuning = want; reinitEngine(); }
                else perf.allNotesOff(engine);
                tabPlayer.setTab(engine, tab);
                tabPlayer.setPluckStyle(curStyle);
                tabPlayer.setPickPosition(curPickPos);
                gApp.tabActive.store(tab, std::memory_order_release);
                if (tab && cmd.x > 0.0) tabPlayer.seek(engine, cmd.x);
                if (tab && cmd.a) tabPlayer.play();
                break;
            }
            case CmdType::TabPlay: perf.allNotesOff(engine); tabPlayer.play(); break;
            case CmdType::TabPause: tabPlayer.pause(engine); break;
            case CmdType::TabStop: tabPlayer.stop(engine); break;
            case CmdType::TabSeek: tabPlayer.seek(engine, cmd.x); break;
            case CmdType::TabSpeed: tabPlayer.setSpeed(cmd.x); break;
            }
        }

        BYTE* pData = nullptr;
        if (FAILED(pRender->GetBuffer(toWrite, &pData)) || !pData) continue;

        auto t0 = std::chrono::steady_clock::now();
        const double gain = engine.isElectric() ? 0.28 : 0.0022;
        double blkPeak = 0.0;
        int sw = gApp.scopeWrite.load(std::memory_order_relaxed);

        for (UINT32 f = 0; f < toWrite; ++f) {
            tabPlayer.tick(engine);
            perf.tick(engine);
            double l = 0.0, r = 0.0;
            engine.stepHostSample(l, r);
            if (!std::isfinite(l) || !std::isfinite(r) || std::abs(l) > 1e6 || std::abs(r) > 1e6) {
                engine.reset();
                l = r = 0.0;
            }

            float sL = static_cast<float>(std::tanh(l * gain));
            float sR = static_cast<float>(std::tanh(r * gain));
            if (!std::isfinite(sL)) sL = 0.0f;
            if (!std::isfinite(sR)) sR = 0.0f;
            blkPeak = std::max(blkPeak, static_cast<double>(std::max(std::abs(sL), std::abs(sR))));

            if ((f & 1) == 0) {
                gApp.scopeBuf[sw] = 0.5f * (sL + sR);
                sw = (sw + 1) % AppState::kScopeN;
            }

            if (isFloat) {
                float* out = reinterpret_cast<float*>(pData) + f * nChannels;
                out[0] = sL;
                if (nChannels > 1) out[1] = sR;
                for (int c = 2; c < nChannels; ++c) out[c] = 0.0f;
            } else {
                int16_t* out = reinterpret_cast<int16_t*>(pData) + f * nChannels;
                out[0] = static_cast<int16_t>(std::clamp(sL * 32767.0f, -32767.0f, 32767.0f));
                if (nChannels > 1) out[1] = static_cast<int16_t>(std::clamp(sR * 32767.0f, -32767.0f, 32767.0f));
                for (int c = 2; c < nChannels; ++c) out[c] = 0;
            }
        }
        auto t1 = std::chrono::steady_clock::now();
        pRender->ReleaseBuffer(toWrite, 0);

        gApp.scopeWrite.store(sw, std::memory_order_relaxed);
        double elapsedUs = std::chrono::duration<double, std::micro>(t1 - t0).count();
        double budgetUs = (static_cast<double>(toWrite) / sampleRate) * 1.0e6;
        double pct = 100.0 * elapsedUs / std::max(1.0, budgetUs);
        gApp.cpuPct.store(0.85 * gApp.cpuPct.load() + 0.15 * pct, std::memory_order_relaxed);
        gApp.masterPeak.store(std::max(blkPeak, 0.85 * gApp.masterPeak.load()), std::memory_order_relaxed);

        gApp.playModeVis.store(static_cast<int>(perf.playMode()), std::memory_order_relaxed);
        gApp.tabTime.store(tabPlayer.time(), std::memory_order_relaxed);
        gApp.tabPlaying.store(tabPlayer.playing(), std::memory_order_relaxed);
        for (int s = 0; s < 6; ++s) gApp.tabFrets[s].store(tabPlayer.playing() ? tabPlayer.stringFret(s) : -1, std::memory_order_relaxed);
        for (int s = 0; s < 6; ++s) {
            double e = std::max(0.0, engine.stringEnergy(s) - 1.0e-4);
            gApp.stringEnergyVis[s].store(e, std::memory_order_relaxed);
        }
    }

    pClient->Stop();
    pRender->Release();
    CoTaskMemFree(pwfx);
    pClient->Release();
    pDevice->Release();
    pEnum->Release();
    CoUninitialize();
}

// ---- GUI Layout Constants ----
constexpr int kWinW = 1060;
constexpr int kWinH = 916;
constexpr RECT kFretRect = {40, 190, 1020, 410};

// ---- Tab player panel ----
constexpr RECT kTabOpenRect = {40, 648, 146, 676};
constexpr RECT kTabPlayRect = {152, 648, 236, 676};
constexpr RECT kTabStopRect = {242, 648, 306, 676};
constexpr RECT kTabPrevRect = {312, 648, 340, 676};
constexpr RECT kTabTrackRect = {342, 648, 708, 676};
constexpr RECT kTabNextRect = {710, 648, 738, 676};
constexpr RECT kTabSpeedRect = {746, 648, 1020, 676};
constexpr RECT kTabInfoRect = {40, 680, 1020, 700};
constexpr RECT kTabViewRect = {40, 704, 1020, 904};
constexpr double kTabPxPerTick = 0.115; // a quarter note ~ 110 px
constexpr double kSpeedMin = 0.25, kSpeedMax = 1.5;

struct UiButton {
    RECT r;
    const char* label;
};

void drawRoundedRect(HDC hdc, RECT r, COLORREF fill, COLORREF border, int rad = 6) {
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

void drawTextCentered(HDC hdc, RECT r, const char* txt, COLORREF col) {
    SetTextColor(hdc, col);
    SetBkMode(hdc, TRANSPARENT);
    DrawTextA(hdc, txt, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

RECT getInstBtnRect(int i) { return {40 + i * 198, 52, 40 + i * 198 + 188, 86}; }
RECT getPickupBtnRect(int i) { return {40 + i * 102, 100, 40 + i * 102 + 94, 130}; }
RECT getPluckBtnRect(int i) { return {580 + i * 74, 100, 580 + i * 74 + 68, 130}; }
RECT getSliderRect(int i) { return {40 + i * 248, 146, 40 + i * 248 + 230, 174}; }
RECT getChordBtnRect(int i) { return {40 + i * 124, 434, 40 + i * 124 + 114, 478}; }

std::wstring widen(const std::string& s, bool legacy) {
    if (s.empty()) return {};
    const UINT cp = legacy ? CP_ACP : CP_UTF8;
    const int n = MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(0, n)), L'\0');
    if (n > 0) MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

void pushCmd(const AudioCmd& c) {
    for (int i = 0; i < 200 && !gApp.queue.push(c); ++i) Sleep(1);
}

// Free retired compiled tabs once the audio thread has switched to the newest one (a retired
// tab may still sit in the command queue until then)
void purgeRetiredTabs() {
    if (gApp.retiredTabs.empty()) return;
    if (gApp.tabActive.load(std::memory_order_acquire) == gApp.tab.get()) gApp.retiredTabs.clear();
}

// Compile the selected track and hand it to the audio thread
void sendSelectedTrack(bool autoplay, double startTime) {
    if (!gApp.song || gApp.playable.empty()) return;
    const int track = gApp.playable[static_cast<size_t>(gApp.trackSel)];
    auto tab = std::make_unique<pg::tab::CompiledTab>(pg::tab::TabCompiler::compile(*gApp.song, track));
    AudioCmd c{};
    c.type = CmdType::TabLoad;
    c.ptr = tab.get();
    c.a = autoplay ? 1 : 0;
    c.x = std::clamp(startTime, 0.0, tab->duration);
    if (gApp.tab) gApp.retiredTabs.push_back(std::move(gApp.tab));
    gApp.tab = std::move(tab);
    gApp.engineTuning = gApp.tab->engineTuning;
    std::wstring name = widen(gApp.tab->trackName, gApp.tab->legacyEncoding);
    if (name.empty()) name = L"Track " + std::to_wstring(track + 1);
    gApp.trackW = std::to_wstring(gApp.trackSel + 1) + L"/" + std::to_wstring(gApp.playable.size()) + L"  " + name +
                  L"  (" + widen(gApp.tab->tuningText, false) +
                  (gApp.song->tracks[static_cast<size_t>(track)].capo ? L", capo " + std::to_wstring(gApp.song->tracks[static_cast<size_t>(track)].capo) : L"") + L")";
    gApp.tabTime.store(c.x);
    pushCmd(c);
    purgeRetiredTabs();
}

bool loadTabFile(HWND hwnd, const std::wstring& path) {
    std::vector<uint8_t> bytes;
    {
        std::ifstream f(std::filesystem::path(path), std::ios::binary);
        if (!f) { MessageBoxW(hwnd, (L"Cannot open file:\n" + path).c_str(), L"Tab Player", MB_ICONERROR); return false; }
        bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    std::unique_ptr<pg::tab::Song> song;
    try {
        song = std::make_unique<pg::tab::Song>(pg::tab::loadSong(bytes));
    } catch (const std::exception& e) {
        MessageBoxW(hwnd, (L"Could not read this tab:\n" + path + L"\n\n" + widen(e.what(), false)).c_str(), L"Tab Player", MB_ICONERROR);
        return false;
    }
    auto playable = pg::tab::playableTracks(*song);
    if (playable.empty()) {
        MessageBoxW(hwnd, L"This file has no fretted-instrument track with notes (only drums or empty tracks).", L"Tab Player", MB_ICONWARNING);
        return false;
    }
    const int def = pg::tab::defaultTrack(*song);
    const int sel = static_cast<int>(std::find(playable.begin(), playable.end(), def) - playable.begin()) % static_cast<int>(playable.size());
    gApp.song = std::move(song);
    gApp.playable = std::move(playable);
    gApp.trackSel = sel;
    gApp.fileName = std::filesystem::path(path).filename().wstring();
    gApp.titleW = widen(gApp.song->title, gApp.song->legacyEncoding);
    gApp.artistW = widen(gApp.song->artist, gApp.song->legacyEncoding);
    sendSelectedTrack(false, 0.0);
    return true;
}

void openTabDialog(HWND hwnd) {
    wchar_t file[MAX_PATH * 4] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Guitar Pro tabs (*.gp, *.gpx, *.gp5, *.gp4, *.gp3)\0*.gp;*.gpx;*.gp5;*.gp4;*.gp3\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (GetOpenFileNameW(&ofn)) loadTabFile(hwnd, file);
}

void tabTogglePlay() {
    if (!gApp.tab) return;
    AudioCmd c{};
    c.type = gApp.tabPlaying.load() ? CmdType::TabPause : CmdType::TabPlay;
    gApp.tabPlaying.store(c.type == CmdType::TabPlay);
    pushCmd(c);
}
void tabStop() {
    if (!gApp.tab) return;
    AudioCmd c{};
    c.type = CmdType::TabStop;
    gApp.tabPlaying.store(false);
    gApp.tabTime.store(0.0);
    pushCmd(c);
}
void tabSeek(double t) {
    if (!gApp.tab) return;
    AudioCmd c{};
    c.type = CmdType::TabSeek;
    c.x = std::clamp(t, 0.0, gApp.tab->duration);
    gApp.tabTime.store(c.x);
    pushCmd(c);
}
void tabChangeTrack(int delta) {
    if (!gApp.song || gApp.playable.size() < 2) return;
    const int n = static_cast<int>(gApp.playable.size());
    gApp.trackSel = ((gApp.trackSel + delta) % n + n) % n;
    sendSelectedTrack(gApp.tabPlaying.load(), gApp.tabTime.load());
}
void tabSetSpeedFromMouse(int mx) {
    const RECT r = kTabSpeedRect;
    const double v = std::clamp(static_cast<double>(mx - r.left) / std::max(1, static_cast<int>(r.right - r.left)), 0.0, 1.0);
    gApp.tabSpeed = std::round((kSpeedMin + v * (kSpeedMax - kSpeedMin)) * 20.0) / 20.0;
    AudioCmd c{};
    c.type = CmdType::TabSpeed;
    c.x = gApp.tabSpeed;
    pushCmd(c);
}

std::wstring fmtTime(double sec) {
    const int t = static_cast<int>(std::max(0.0, sec));
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%d:%02d", t / 60, t % 60);
    return buf;
}

void drawTextW(HDC hdc, RECT r, const std::wstring& txt, COLORREF col, UINT fmt) {
    SetTextColor(hdc, col);
    SetBkMode(hdc, TRANSPARENT);
    DrawTextW(hdc, txt.c_str(), static_cast<int>(txt.size()), &r, fmt);
}

void paintTabPanel(HDC hdc, HFONT fontUi, HFONT fontSmall, HFONT fontTab, HFONT fontTiny) {
    using namespace pg::tab;
    const CompiledTab* tab = gApp.tab.get();
    const bool playing = gApp.tabPlaying.load(std::memory_order_relaxed);
    const double now = gApp.tabTime.load(std::memory_order_relaxed);

    // Toolbar
    SelectObject(hdc, fontUi);
    drawRoundedRect(hdc, kTabOpenRect, RGB(34, 38, 46), RGB(62, 68, 80));
    drawTextCentered(hdc, kTabOpenRect, "Open Tab...", RGB(225, 230, 240));
    const COLORREF playFill = playing ? RGB(48, 145, 105) : RGB(34, 38, 46);
    drawRoundedRect(hdc, kTabPlayRect, tab ? playFill : RGB(28, 30, 36), playing ? RGB(95, 215, 160) : RGB(62, 68, 80));
    drawTextCentered(hdc, kTabPlayRect, playing ? "Pause" : "Play", tab ? RGB(240, 242, 248) : RGB(95, 100, 110));
    drawRoundedRect(hdc, kTabStopRect, RGB(34, 38, 46), RGB(62, 68, 80));
    drawTextCentered(hdc, kTabStopRect, "Stop", tab ? RGB(225, 230, 240) : RGB(95, 100, 110));
    const bool multi = gApp.playable.size() > 1;
    drawRoundedRect(hdc, kTabPrevRect, RGB(34, 38, 46), RGB(62, 68, 80));
    drawTextCentered(hdc, kTabPrevRect, "<", multi ? RGB(225, 230, 240) : RGB(95, 100, 110));
    drawRoundedRect(hdc, kTabNextRect, RGB(34, 38, 46), RGB(62, 68, 80));
    drawTextCentered(hdc, kTabNextRect, ">", multi ? RGB(225, 230, 240) : RGB(95, 100, 110));
    drawRoundedRect(hdc, kTabTrackRect, RGB(26, 29, 35), RGB(52, 56, 66));
    SelectObject(hdc, fontSmall);
    RECT tr = kTabTrackRect;
    tr.left += 8; tr.right -= 8;
    drawTextW(hdc, tr, tab ? gApp.trackW : std::wstring(L"No tab loaded"), tab ? RGB(225, 230, 240) : RGB(120, 126, 138),
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    {
        const RECT sr = kTabSpeedRect;
        drawRoundedRect(hdc, sr, RGB(28, 31, 38), RGB(58, 63, 74), 4);
        RECT fillR = sr;
        fillR.left += 2; fillR.top += 2; fillR.bottom -= 2;
        const double v = (gApp.tabSpeed - kSpeedMin) / (kSpeedMax - kSpeedMin);
        fillR.right = fillR.left + static_cast<int>((sr.right - sr.left - 4) * std::clamp(v, 0.0, 1.0));
        drawRoundedRect(hdc, fillR, RGB(120, 90, 170), RGB(160, 130, 215), 3);
        char lbl[48];
        std::snprintf(lbl, sizeof(lbl), "Tab Speed: %.0f%%", gApp.tabSpeed * 100.0);
        SelectObject(hdc, fontUi);
        drawTextCentered(hdc, sr, lbl, RGB(240, 242, 248));
    }

    // Info line
    SelectObject(hdc, fontSmall);
    if (tab) {
        std::wstring info = gApp.titleW.empty() ? gApp.fileName : gApp.titleW;
        if (!gApp.artistW.empty()) info += L"  \u2014  " + gApp.artistW;
        const int bar = tab->bars.empty() ? 0 : tab->barAtTime(now);
        info += L"   |   " + widen(tab->format, false) + L"   |   Bar " +
                std::to_wstring(tab->bars.empty() ? 0 : tab->bars[static_cast<size_t>(bar)].master + 1) + L"  (" +
                std::to_wstring(bar + 1) + L"/" + std::to_wstring(tab->bars.size()) + L" played)   |   " +
                fmtTime(now) + L" / " + fmtTime(tab->duration);
        if (tab->remapped) info += L"   |   notes re-placed onto 6 strings";
        if (tab->unplayableNotes) info += L"   |   " + std::to_wstring(tab->unplayableNotes) + L" notes out of range";
        drawTextW(hdc, kTabInfoRect, info, RGB(140, 195, 255), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
        drawTextW(hdc, kTabInfoRect,
                  L"Tab player: open a Guitar Pro file (.gp3 .gp4 .gp5 .gpx .gp) with Ctrl+O or drag it onto the window. "
                  L"Enter = play/pause, Home = stop, PgUp/PgDn = track, click the tab to jump to a bar.",
                  RGB(120, 126, 138), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // Tab staff
    const RECT v = kTabViewRect;
    const COLORREF bgCol = RGB(16, 18, 22);
    drawRoundedRect(hdc, v, bgCol, RGB(50, 56, 68), 6);
    if (!tab || tab->bars.empty()) return;

    const int rows = std::clamp(tab->stringRows, 1, 10);
    const int topY = v.top + 40;
    const int rowH = std::min<int>(24, (v.bottom - 16 - topY) / std::max(1, rows - 1));
    const int playX = v.left + (v.right - v.left) / 4;
    const double cur = tab->tickAt(now);
    auto xOf = [&](double tick) { return playX + static_cast<int>(std::lround((tick - cur) * kTabPxPerTick)); };
    const double tickMin = cur - (playX - v.left) / kTabPxPerTick;
    const double tickMax = cur + (v.right - playX) / kTabPxPerTick;

    const int saved = SaveDC(hdc);
    IntersectClipRect(hdc, v.left + 2, v.top + 2, v.right - 2, v.bottom - 2);

    HPEN linePen = CreatePen(PS_SOLID, 1, RGB(72, 78, 92));
    HGDIOBJ oldPen = SelectObject(hdc, linePen);
    for (int r = 0; r < rows; ++r) {
        const int y = topY + r * rowH;
        MoveToEx(hdc, v.left + 4, y, nullptr);
        LineTo(hdc, v.right - 4, y);
    }
    HPEN barPen = CreatePen(PS_SOLID, 1, RGB(140, 146, 160));
    HBRUSH bgBrush = CreateSolidBrush(bgCol);
    HBRUSH activeBrush = CreateSolidBrush(RGB(42, 52, 70));
    const int yTop = topY, yBot = topY + (rows - 1) * rowH;

    int prevFret[10];
    for (int& f : prevFret) f = -1;
    for (int bi = tab->barAtTick(tickMin); bi < static_cast<int>(tab->bars.size()); ++bi) {
        const DispBar& b = tab->bars[static_cast<size_t>(bi)];
        if (b.tick0 > tickMax) break;
        const int bx = xOf(b.tick0) - 14; // bar line sits just before the bar's first beat
        SelectObject(hdc, barPen);
        MoveToEx(hdc, bx, yTop, nullptr);
        LineTo(hdc, bx, yBot + 1);
        SelectObject(hdc, fontTiny);
        RECT nr = {bx + 3, v.top + 4, bx + 300, v.top + 18};
        std::wstring head = std::to_wstring(b.master + 1);
        if (b.showSig) head += L"   " + std::to_wstring(b.num) + L"/" + std::to_wstring(b.den);
        drawTextW(hdc, nr, head, RGB(130, 136, 150), DT_LEFT | DT_TOP | DT_SINGLELINE);
        if (!b.marker.empty()) {
            RECT mr = {bx + 3, v.top + 17, bx + 400, v.top + 31};
            drawTextW(hdc, mr, widen(b.marker, tab->legacyEncoding), RGB(255, 205, 120), DT_LEFT | DT_TOP | DT_SINGLELINE);
        }
        for (int k = 0; k < b.nBeats; ++k) {
            const DispBeat& beat = tab->beats[static_cast<size_t>(b.firstBeat + k)];
            const int x = xOf(beat.tick);
            const bool active = now >= beat.t0 && now < std::max(beat.t1, beat.t0 + 0.08);
            if (x < v.left - 40 || x > v.right + 40) {
                for (int n = 0; n < beat.nNotes; ++n) {
                    const DispNote& dn = tab->notes[static_cast<size_t>(beat.firstNote + n)];
                    if (dn.row >= 0 && dn.row < 10) prevFret[dn.row] = dn.fret;
                }
                continue;
            }
            if (active) {
                RECT ar = {x - 13, yTop - 12, x + 13, yBot + 12};
                FillRect(hdc, &ar, activeBrush);
            }
            bool palm = false;
            for (int n = 0; n < beat.nNotes; ++n) {
                const DispNote& dn = tab->notes[static_cast<size_t>(beat.firstNote + n)];
                if (dn.row < 0 || dn.row >= rows) continue;
                const int y = topY + dn.row * rowH;
                std::wstring lbl = (dn.flags & DF_Dead) ? L"x" : std::to_wstring(dn.fret);
                if (dn.flags & DF_Harmonic) lbl = L"<" + lbl + L">";
                else if (dn.flags & (DF_Ghost | DF_Tie)) lbl = L"(" + lbl + L")";
                SelectObject(hdc, fontTab);
                SIZE sz{};
                GetTextExtentPoint32W(hdc, lbl.c_str(), static_cast<int>(lbl.size()), &sz);
                RECT lr = {x - sz.cx / 2 - 2, y - 8, x + (sz.cx + 1) / 2 + 2, y + 9};
                FillRect(hdc, &lr, active ? activeBrush : bgBrush);
                COLORREF col = active ? RGB(255, 214, 110) : RGB(226, 229, 236);
                if (dn.flags & DF_Grace) col = active ? RGB(255, 214, 110) : RGB(170, 176, 190);
                if (dn.flags & (DF_Ghost | DF_Tie)) col = active ? RGB(220, 190, 120) : RGB(140, 146, 160);
                if (dn.flags & DF_Unplayable) col = RGB(235, 90, 90);
                drawTextW(hdc, lr, lbl, col, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);

                SelectObject(hdc, fontTiny);
                const COLORREF fx = RGB(110, 200, 255);
                if (dn.flags & DF_Legato) {
                    const bool up = prevFret[dn.row] < 0 || dn.fret >= prevFret[dn.row];
                    RECT hr = {x - 16, y - 20, x - 2, y - 8};
                    drawTextW(hdc, hr, up ? L"h" : L"p", fx, DT_CENTER | DT_SINGLELINE | DT_NOCLIP);
                }
                if (dn.flags & DF_SlideIn) {
                    RECT sr = {lr.left - 10, y - 8, lr.left, y + 8};
                    drawTextW(hdc, sr, L"/", fx, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
                }
                if (dn.flags & DF_SlideOut) {
                    RECT sr = {lr.right, y - 8, lr.right + 10, y + 8};
                    drawTextW(hdc, sr, L"\\", fx, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
                }
                int rx = lr.right + ((dn.flags & DF_SlideOut) ? 10 : 1);
                if (dn.flags & DF_Bend) {
                    std::wstring b2 = L"b";
                    const float st = dn.bendSemis;
                    if (st >= 1.75f) b2 += (st >= 3.5f) ? L"2" : (st >= 2.75f) ? L"1\u00BD" : L"full";
                    else if (st >= 0.75f) b2 += L"\u00BD";
                    else if (st > 0.1f) b2 += L"\u00BC";
                    RECT br = {rx, y - 18, rx + 60, y - 6};
                    drawTextW(hdc, br, b2, RGB(255, 160, 90), DT_LEFT | DT_SINGLELINE | DT_NOCLIP);
                }
                if (dn.flags & DF_Vibrato) {
                    RECT vr = {rx, y - 6, rx + 20, y + 8};
                    drawTextW(hdc, vr, L"~", RGB(255, 160, 90), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
                }
                if (dn.flags & DF_Tap) {
                    RECT tr2 = {x - 6, y + 7, x + 6, y + 19};
                    drawTextW(hdc, tr2, L"T", fx, DT_CENTER | DT_SINGLELINE | DT_NOCLIP);
                }
                if (dn.flags & DF_Palm) palm = true;
                prevFret[dn.row] = dn.fret;
            }
            if (palm) {
                SelectObject(hdc, fontTiny);
                RECT pr = {x - 12, yTop - 22, x + 12, yTop - 10};
                drawTextW(hdc, pr, L"PM", RGB(170, 150, 220), DT_CENTER | DT_SINGLELINE | DT_NOCLIP);
            }
        }
    }
    // closing bar line of the last bar
    const DispBar& last = tab->bars.back();
    if (last.tick1 <= tickMax) {
        SelectObject(hdc, barPen);
        const int ex = xOf(last.tick1) - 14;
        MoveToEx(hdc, ex, yTop, nullptr);
        LineTo(hdc, ex, yBot + 1);
        MoveToEx(hdc, ex + 3, yTop, nullptr);
        LineTo(hdc, ex + 3, yBot + 1);
    }
    // play head
    HPEN headPen = CreatePen(PS_SOLID, 2, playing ? RGB(255, 120, 90) : RGB(200, 110, 90));
    SelectObject(hdc, headPen);
    MoveToEx(hdc, playX, v.top + 4, nullptr);
    LineTo(hdc, playX, v.bottom - 4);

    SelectObject(hdc, oldPen);
    DeleteObject(headPen);
    DeleteObject(linePen);
    DeleteObject(barPen);
    DeleteObject(bgBrush);
    DeleteObject(activeBrush);
    RestoreDC(hdc, saved);
}

void paintUI(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdcWin = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    HDC hdc = CreateCompatibleDC(hdcWin);
    HBITMAP bmp = CreateCompatibleBitmap(hdcWin, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(hdc, bmp);

    HFONT fontTitle = CreateFontA(22, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HFONT fontUi = CreateFontA(15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HFONT fontSmall = CreateFontA(13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HFONT fontTab = CreateFontA(15, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");
    HFONT fontTiny = CreateFontA(12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");

    // Dark studio background
    HBRUSH bg = CreateSolidBrush(RGB(20, 22, 27));
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);

    // Header
    SelectObject(hdc, fontTitle);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(238, 240, 245));
    TextOutA(hdc, 40, 14, "PhysicalGuitar  |  First-Principles Real-Time Guitar Simulator", 62);

    SelectObject(hdc, fontSmall);
    char statusBuf[256];
    std::snprintf(statusBuf, sizeof(statusBuf), "96 kHz Physics Core  |  CPU: %.1f%%  |  MIDI: %s",
                  gApp.cpuPct.load(), gApp.midiDeviceName.c_str());
    SetTextColor(hdc, RGB(140, 195, 255));
    RECT rStat = {540, 16, 1020, 42};
    DrawTextA(hdc, statusBuf, -1, &rStat, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // 1. Instrument Preset Buttons
    static const char* kInstNames[5] = {
        "[1] Classical Spruce", "[2] Classical Cedar", "[3] Steel Dreadnought",
        "[4] Clean Strat", "[5] Les Paul PAF"
    };
    SelectObject(hdc, fontUi);
    for (int i = 0; i < 5; ++i) {
        bool sel = (gApp.instrumentIdx == i);
        drawRoundedRect(hdc, getInstBtnRect(i),
                        sel ? RGB(45, 118, 210) : RGB(34, 38, 46),
                        sel ? RGB(100, 175, 255) : RGB(62, 68, 80));
        drawTextCentered(hdc, getInstBtnRect(i), kInstNames[i], sel ? RGB(255, 255, 255) : RGB(195, 202, 214));
    }

    // 2. Pickup Selector (Electric) & Pluck Style
    static const char* kPuNames[5] = {"Bridge", "Br+Mid", "Middle", "Mid+Nk", "Neck"};
    SelectObject(hdc, fontSmall);
    for (int i = 0; i < 5; ++i) {
        bool sel = (gApp.pickupIdx == i);
        bool elec = (gApp.instrumentIdx >= 3);
        drawRoundedRect(hdc, getPickupBtnRect(i),
                        (sel && elec) ? RGB(200, 120, 35) : RGB(30, 33, 40),
                        (sel && elec) ? RGB(250, 180, 90) : RGB(52, 56, 66));
        drawTextCentered(hdc, getPickupBtnRect(i), kPuNames[i],
                         elec ? (sel ? RGB(255, 255, 255) : RGB(190, 195, 205)) : RGB(95, 100, 110));
    }

    static const char* kPluckNames[6] = {"Stiff", "Medium", "Nail", "Flesh", "Slap", "Pop"};
    for (int i = 0; i < 6; ++i) {
        bool sel = (gApp.pluckStyleIdx == i);
        drawRoundedRect(hdc, getPluckBtnRect(i),
                        sel ? RGB(48, 145, 105) : RGB(30, 33, 40),
                        sel ? RGB(95, 215, 160) : RGB(52, 56, 66));
        drawTextCentered(hdc, getPluckBtnRect(i), kPluckNames[i], sel ? RGB(255, 255, 255) : RGB(190, 195, 205));
    }

    // 3. Continuous Sliders (Electric Vol, Electric Tone, Pick Position, Palm Mute)
    const char* sNames[4] = {"Electric Vol", "Electric Tone", "Pick Position", "Palm Mute"};
    double sVals[4] = {gApp.elecVol, gApp.elecTone, (gApp.pickPos - 0.15) / 0.80, gApp.palmMute};
    for (int i = 0; i < 4; ++i) {
        RECT sr = getSliderRect(i);
        drawRoundedRect(hdc, sr, RGB(28, 31, 38), RGB(58, 63, 74), 4);
        RECT fillR = sr;
        fillR.left += 2; fillR.top += 2; fillR.bottom -= 2;
        fillR.right = fillR.left + static_cast<int>((sr.right - sr.left - 4) * std::clamp(sVals[i], 0.0, 1.0));
        drawRoundedRect(hdc, fillR, (i < 2) ? RGB(175, 105, 35) : RGB(50, 125, 195), RGB(80, 140, 210), 3);
        char lbl[64];
        std::snprintf(lbl, sizeof(lbl), "%s: %.0f%%", sNames[i], sVals[i] * 100.0);
        drawTextCentered(hdc, sr, lbl, RGB(240, 242, 248));
    }

    // 4. Interactive 6-String x 15-Fret Visual Fretboard
    COLORREF woodCol = (gApp.instrumentIdx == 3) ? RGB(175, 140, 95) : RGB(52, 34, 24);
    drawRoundedRect(hdc, kFretRect, woodCol, RGB(120, 95, 70), 8);

    const int numFretsVis = 15;
    const int nutX = kFretRect.left + 44;
    const int boardW = kFretRect.right - nutX - 18;
    auto fretX = [&](int f) {
        if (f <= 0) return nutX;
        double frac = (1.0 - std::pow(2.0, -static_cast<double>(f) / 12.0)) /
                      (1.0 - std::pow(2.0, -static_cast<double>(numFretsVis) / 12.0));
        return nutX + static_cast<int>(frac * boardW);
    };

    // Nut & Fret wires + inlays
    HPEN nutPen = CreatePen(PS_SOLID, 5, RGB(235, 228, 210));
    SelectObject(hdc, nutPen);
    MoveToEx(hdc, nutX, kFretRect.top + 4, nullptr);
    LineTo(hdc, nutX, kFretRect.bottom - 4);
    DeleteObject(nutPen);

    HPEN fretPen = CreatePen(PS_SOLID, 2, RGB(195, 198, 205));
    SelectObject(hdc, fretPen);
    for (int f = 1; f <= numFretsVis; ++f) {
        int x = fretX(f);
        MoveToEx(hdc, x, kFretRect.top + 4, nullptr);
        LineTo(hdc, x, kFretRect.bottom - 4);
        // Fret inlay dots at 3, 5, 7, 9, 12, 15
        if (f == 3 || f == 5 || f == 7 || f == 9 || f == 12 || f == 15) {
            int cx = (fretX(f - 1) + x) / 2;
            int cy = (kFretRect.top + kFretRect.bottom) / 2;
            HBRUSH dotB = CreateSolidBrush(RGB(220, 215, 200));
            SelectObject(hdc, dotB);
            if (f == 12) {
                Ellipse(hdc, cx - 5, cy - 36, cx + 5, cy - 26);
                Ellipse(hdc, cx - 5, cy + 26, cx + 5, cy + 36);
            } else {
                Ellipse(hdc, cx - 5, cy - 5, cx + 5, cy + 5);
            }
            DeleteObject(dotB);
        }
    }
    DeleteObject(fretPen);

    // Draw 6 strings (high E4 at top, low E2 at bottom like guitar tab!)
    const bool tabFrets = gApp.tabPlaying.load(std::memory_order_relaxed);
    for (int s = 0; s < 6; ++s) {
        int visualRow = 5 - s; // high E4 at top
        int y = kFretRect.top + 22 + visualRow * 35;
        double e = gApp.stringEnergyVis[s].load(std::memory_order_relaxed);
        if (!std::isfinite(e) || e < 0.0) e = 0.0;
        int glow = static_cast<int>(std::clamp(std::sqrt(e * 4000.0) * 180.0, 0.0, 180.0));
        COLORREF strCol = RGB(std::min(255, 180 + glow), std::min(255, 175 + glow / 2), std::max(70, 150 - glow / 2));
        int thick = std::max(1, 4 - s / 2);
        HPEN sPen = CreatePen(PS_SOLID, thick, strCol);
        SelectObject(hdc, sPen);
        MoveToEx(hdc, kFretRect.left + 8, y, nullptr);
        LineTo(hdc, kFretRect.right - 8, y);
        DeleteObject(sPen);

        RECT lblR = {kFretRect.left + 6, y - 10, nutX - 6, y + 10};
        const std::string strLabel = pg::tab::midiNoteName(gApp.engineTuning[s]);
        drawTextCentered(hdc, lblR, strLabel.c_str(), RGB(230, 232, 238));

        // Draw fretted finger dot if fretted
        int f = tabFrets ? gApp.tabFrets[s].load(std::memory_order_relaxed) : gApp.displayFrets[s];
        if (f > 0 && f <= numFretsVis) {
            int cx = (fretX(f - 1) + fretX(f)) / 2;
            HBRUSH fBr = CreateSolidBrush(RGB(65, 185, 255));
            SelectObject(hdc, fBr);
            Ellipse(hdc, cx - 10, y - 10, cx + 10, y + 10);
            DeleteObject(fBr);
        }
    }

    // 5. Chord Strum Pads
    SelectObject(hdc, fontUi);
    for (int i = 0; i < 8; ++i) {
        bool sel = (gApp.activeChord == i);
        drawRoundedRect(hdc, getChordBtnRect(i),
                        sel ? RGB(65, 95, 155) : RGB(34, 38, 46),
                        sel ? RGB(130, 180, 255) : RGB(62, 68, 80));
        drawTextCentered(hdc, getChordBtnRect(i), kChords[i].name, RGB(240, 242, 248));
    }

    // 6. Real-Time Stereo Oscilloscope & Keybinding Legend
    RECT rScope = {40, 496, 1020, 608};
    drawRoundedRect(hdc, rScope, RGB(14, 16, 20), RGB(50, 56, 68), 6);
    HPEN wavePen = CreatePen(PS_SOLID, 2, RGB(80, 225, 165));
    SelectObject(hdc, wavePen);
    int sw = gApp.scopeWrite.load(std::memory_order_relaxed);
    int midY = (rScope.top + rScope.bottom) / 2;
    int ampY = (rScope.bottom - rScope.top) / 2 - 8;
    for (int i = 0; i < AppState::kScopeN; ++i) {
        int idx = (sw + i) % AppState::kScopeN;
        int x = rScope.left + 8 + (i * (rScope.right - rScope.left - 16)) / AppState::kScopeN;
        int y = midY - static_cast<int>(std::clamp(gApp.scopeBuf[idx], -1.0f, 1.0f) * ampY);
        if (i == 0) MoveToEx(hdc, x, y, nullptr);
        else LineTo(hdc, x, y);
    }
    DeleteObject(wavePen);

    SelectObject(hdc, fontUi);
    SetTextColor(hdc, RGB(255, 205, 120));
    char modeBuf[96];
    const int pm = gApp.playModeVis.load(std::memory_order_relaxed);
    std::snprintf(modeBuf, sizeof(modeBuf), "Technique: F%d  %s", pm + 1, pg::playModeName(static_cast<pg::PlayMode>(pm)));
    TextOutA(hdc, rScope.left + 12, rScope.top + 6, modeBuf, static_cast<int>(std::strlen(modeBuf)));

    SelectObject(hdc, fontSmall);
    SetTextColor(hdc, RGB(145, 152, 168));
    const char* legend =
        "Click fretboard to play | Drag to STRUM | L/R-click chord pads | Z-M & Q-I notes, Space=Strum, 1-5=Guitar, Up/Down=Bend, F1-F12=Technique | Ctrl+O tab";
    TextOutA(hdc, 40, 622, legend, static_cast<int>(std::strlen(legend)));

    paintTabPanel(hdc, fontUi, fontSmall, fontTab, fontTiny);

    BitBlt(hdcWin, 0, 0, rc.right, rc.bottom, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(hdc);
    DeleteObject(fontTitle);
    DeleteObject(fontUi);
    DeleteObject(fontSmall);
    DeleteObject(fontTab);
    DeleteObject(fontTiny);
    EndPaint(hwnd, &ps);
}

bool hitTestFretboard(int mx, int my, int& outStr, int& outFret) {
    if (mx < kFretRect.left || mx > kFretRect.right || my < kFretRect.top || my > kFretRect.bottom) return false;
    int row = std::clamp<int>(static_cast<int>(my - kFretRect.top - 5) / 35, 0, 5);
    outStr = 5 - row;
    const int nutX = kFretRect.left + 44;
    const int boardW = kFretRect.right - nutX - 18;
    if (mx <= nutX) { outFret = 0; return true; }
    const int numFretsVis = 15;
    double normX = static_cast<double>(mx - nutX) / std::max(1, boardW);
    double maxFrac = 1.0 - std::pow(2.0, -static_cast<double>(numFretsVis) / 12.0);
    double fEst = -12.0 * std::log2(std::max(0.05, 1.0 - normX * maxFrac));
    outFret = std::clamp(static_cast<int>(std::ceil(fEst)), 1, numFretsVis);
    return true;
}

void updateSliderFromMouse(int sliderIdx, int mx) {
    RECT sr = getSliderRect(sliderIdx);
    double val = std::clamp(static_cast<double>(mx - sr.left) / std::max(1, static_cast<int>(sr.right - sr.left)), 0.0, 1.0);
    AudioCmd c{};
    if (sliderIdx == 0) {
        gApp.elecVol = val;
        c.type = CmdType::SetKnobs; c.x = gApp.elecVol; c.y = gApp.elecTone;
        gApp.queue.push(c);
    } else if (sliderIdx == 1) {
        gApp.elecTone = val;
        c.type = CmdType::SetKnobs; c.x = gApp.elecVol; c.y = gApp.elecTone;
        gApp.queue.push(c);
    } else if (sliderIdx == 2) {
        gApp.pickPos = 0.15 + 0.80 * val;
        c.type = CmdType::SetPickPos; c.x = gApp.pickPos;
        gApp.queue.push(c);
    } else if (sliderIdx == 3) {
        gApp.palmMute = val;
        c.type = CmdType::SetPalmMute; c.x = gApp.palmMute;
        gApp.queue.push(c);
    }
}

int vkToMidi(WPARAM vk) {
    switch (vk) {
    case 'Z': return 48; case 'S': return 49; case 'X': return 50; case 'D': return 51;
    case 'C': return 52; case 'V': return 53; case 'G': return 54; case 'B': return 55;
    case 'H': return 56; case 'N': return 57; case 'J': return 58; case 'M': return 59;
    case 'Q': return 60; case '2': return 61; case 'W': return 62; case '3': return 63;
    case 'E': return 64; case 'R': return 65; case 'T': return 67; case 'Y': return 69;
    case 'U': return 71; case 'I': return 72;
    default: return -1;
    }
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        purgeRetiredTabs();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_PAINT:
        paintUI(hwnd);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        int mx = LOWORD(lp), my = HIWORD(lp);
        POINT pt{mx, my};
        bool rightBtn = (msg == WM_RBUTTONDOWN);

        auto inRect = [&](RECT r) { return PtInRect(&r, pt) != 0; };
        if (inRect(kTabOpenRect)) { openTabDialog(hwnd); return 0; }
        if (inRect(kTabPlayRect)) { tabTogglePlay(); return 0; }
        if (inRect(kTabStopRect)) { tabStop(); return 0; }
        if (inRect(kTabPrevRect)) { tabChangeTrack(-1); return 0; }
        if (inRect(kTabNextRect) || inRect(kTabTrackRect)) { tabChangeTrack(rightBtn ? -1 : 1); return 0; }
        if (inRect(kTabSpeedRect)) {
            gApp.draggingSlider = 4;
            SetCapture(hwnd);
            tabSetSpeedFromMouse(mx);
            return 0;
        }
        if (inRect(kTabViewRect) && gApp.tab && !gApp.tab->bars.empty()) {
            const RECT v = kTabViewRect;
            const int playX = v.left + (v.right - v.left) / 4;
            const double tick = gApp.tab->tickAt(gApp.tabTime.load()) + (mx - playX) / kTabPxPerTick;
            tabSeek(gApp.tab->bars[static_cast<size_t>(gApp.tab->barAtTick(tick))].t0);
            return 0;
        }
        for (int i = 0; i < 5; ++i) {
            if (inRect(getInstBtnRect(i))) {
                gApp.instrumentIdx = i;
                AudioCmd c{CmdType::SetInstrument, i, 0, 0, 0, {}};
                gApp.queue.push(c);
                return 0;
            }
            if (inRect(getPickupBtnRect(i))) {
                gApp.pickupIdx = i;
                AudioCmd c{CmdType::SetPickup, i, 0, 0, 0, {}};
                gApp.queue.push(c);
                return 0;
            }
        }
        for (int i = 0; i < 6; ++i) {
            if (inRect(getPluckBtnRect(i))) {
                gApp.pluckStyleIdx = i;
                AudioCmd c{CmdType::SetPluckStyle, i, 0, 0, 0, {}};
                gApp.queue.push(c);
                return 0;
            }
        }
        for (int i = 0; i < 4; ++i) {
            if (inRect(getSliderRect(i))) {
                gApp.draggingSlider = i;
                SetCapture(hwnd);
                updateSliderFromMouse(i, mx);
                return 0;
            }
        }
        for (int i = 0; i < 8; ++i) {
            if (inRect(getChordBtnRect(i))) {
                gApp.activeChord = i;
                gApp.displayFrets = kChords[i].frets;
                AudioCmd c{};
                c.type = CmdType::StrumChord;
                c.a = rightBtn ? 0 : 1; // Left=Down, Right=Up
                c.x = 0.82;
                c.chordFrets = kChords[i].frets;
                gApp.queue.push(c);
                return 0;
            }
        }
        int s = 0, f = 0;
        if (hitTestFretboard(mx, my, s, f)) {
            gApp.draggingStrum = true;
            gApp.lastStrumString = s;
            gApp.displayFrets[s] = f;
            SetCapture(hwnd);
            AudioCmd c{CmdType::PluckStringFret, s, f, 0.85, 0, {}};
            gApp.queue.push(c);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        int mx = static_cast<short>(LOWORD(lp));
        int my = static_cast<short>(HIWORD(lp));
        if (gApp.draggingSlider == 4) {
            tabSetSpeedFromMouse(mx);
            return 0;
        }
        if (gApp.draggingSlider >= 0) {
            updateSliderFromMouse(gApp.draggingSlider, mx);
            return 0;
        }
        if (gApp.draggingStrum) {
            int s = 0, f = 0;
            if (hitTestFretboard(mx, my, s, f) && s != gApp.lastStrumString) {
                gApp.lastStrumString = s;
                gApp.displayFrets[s] = f;
                AudioCmd c{CmdType::PluckStringFret, s, f, 0.78, 0, {}};
                gApp.queue.push(c);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        gApp.draggingStrum = false;
        gApp.draggingSlider = -1;
        ReleaseCapture();
        return 0;
    case WM_SYSKEYDOWN:
        // F10 arrives as a system key (menu activation): route it to the technique keys (Dead Note)
        if (wp != VK_F10) break;
        [[fallthrough]];
    case WM_KEYDOWN: {
        if (lp & (1 << 30)) return 0; // Ignore key auto-repeat
        if (wp == 'O' && (GetKeyState(VK_CONTROL) & 0x8000)) { openTabDialog(hwnd); return 0; }
        if (wp == VK_RETURN) { tabTogglePlay(); return 0; }
        if (wp == VK_HOME) { tabStop(); return 0; }
        if (wp == VK_PRIOR) { tabChangeTrack(-1); return 0; }
        if (wp == VK_NEXT) { tabChangeTrack(1); return 0; }
        if (wp >= '1' && wp <= '5') {
            int idx = static_cast<int>(wp - '1');
            gApp.instrumentIdx = idx;
            AudioCmd c{CmdType::SetInstrument, idx, 0, 0, 0, {}};
            gApp.queue.push(c);
            return 0;
        }
        if (wp >= VK_F1 && wp < VK_F1 + pg::kNumPlayModes) {
            AudioCmd c{CmdType::SetPlayMode, static_cast<int>(wp - VK_F1), 0, 0, 0, {}};
            gApp.playModeVis.store(c.a);
            gApp.queue.push(c);
            return 0;
        }
        if (wp == VK_SPACE) {
            AudioCmd c{};
            c.type = CmdType::StrumChord; c.a = 1; c.x = 0.85;
            c.chordFrets = kChords[gApp.activeChord].frets;
            gApp.displayFrets = c.chordFrets;
            gApp.queue.push(c);
            return 0;
        }
        if (wp == VK_UP) {
            gApp.pitchBend = 2.0;
            AudioCmd c{CmdType::SetPitchBend, 0, 0, gApp.pitchBend, 0, {}};
            gApp.queue.push(c);
            return 0;
        }
        if (wp == VK_DOWN) {
            gApp.pitchBend = -1.0;
            AudioCmd c{CmdType::SetPitchBend, 0, 0, gApp.pitchBend, 0, {}};
            gApp.queue.push(c);
            return 0;
        }
        int midi = vkToMidi(wp);
        if (midi >= 0) {
            AudioCmd c{CmdType::NoteOn, midi, 0, 0.82, 0, {}};
            gApp.queue.push(c);
        }
        return 0;
    }
    case WM_KEYUP: {
        if (wp == VK_UP || wp == VK_DOWN) {
            gApp.pitchBend = 0.0;
            AudioCmd c{CmdType::SetPitchBend, 0, 0, 0.0, 0, {}};
            gApp.queue.push(c);
            return 0;
        }
        int midi = vkToMidi(wp);
        if (midi >= 0) {
            AudioCmd c{CmdType::NoteOff, midi, 0, 0, 0, {}};
            gApp.queue.push(c);
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT pt{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ScreenToClient(hwnd, &pt);
        const RECT v = kTabViewRect;
        if (gApp.tab && !gApp.tab->bars.empty() && PtInRect(&v, pt)) {
            const int delta = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -1 : 1;
            const int bar = std::clamp(gApp.tab->barAtTime(gApp.tabTime.load() + 1e-6) + delta, 0,
                                       static_cast<int>(gApp.tab->bars.size()) - 1);
            tabSeek(gApp.tab->bars[static_cast<size_t>(bar)].t0);
        }
        return 0;
    }
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wp);
        wchar_t path[MAX_PATH * 4];
        if (DragQueryFileW(drop, 0, path, static_cast<UINT>(std::size(path)))) loadTabFile(hwnd, path);
        DragFinish(drop);
        return 0;
    }
    case WM_DESTROY:
        gApp.running.store(false);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
    // Open first available MIDI input device if connected
    if (midiInGetNumDevs() > 0) {
        MIDIINCAPSA caps{};
        if (midiInGetDevCapsA(0, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            if (midiInOpen(&gApp.hMidiIn, 0, reinterpret_cast<DWORD_PTR>(midiInProc), 0, CALLBACK_FUNCTION) == MMSYSERR_NOERROR) {
                midiInStart(gApp.hMidiIn);
                gApp.midiDeviceName = caps.szPname;
            }
        }
    }

    // Launch real-time WASAPI audio engine thread
    std::thread audioThread(audioThreadMain);

    WNDCLASSA wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = "PhysicalGuitarStandaloneWnd";
    RegisterClassA(&wc);

    RECT wr = {0, 0, kWinW, kWinH};
    AdjustWindowRect(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    HWND hwnd = CreateWindowA(wc.lpszClassName, "PhysicalGuitar - Real-Time Physical Guitar Simulator",
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                              CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left, wr.bottom - wr.top,
                              nullptr, nullptr, hInst, nullptr);

    DragAcceptFiles(hwnd, TRUE);
    ShowWindow(hwnd, nCmdShow);
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            if (argc > 1) loadTabFile(hwnd, argv[1]);
            LocalFree(argv);
        }
    }
    SetTimer(hwnd, 1, 33, nullptr); // ~30 fps scope & string glow refresh

    MSG msg{};
    while (GetMessageA(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    gApp.running.store(false);
    if (audioThread.joinable()) audioThread.join();
    if (gApp.hMidiIn) {
        midiInStop(gApp.hMidiIn);
        midiInClose(gApp.hMidiIn);
    }
    return 0;
}
