#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objidl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <avrt.h>

#include <algorithm>
namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>

#include "core/guitar_engine.h"
#include "core/performance_layer.h"
#include "tab/gp_reader.h"
#include "tab/tab_compiler.h"
#include "tab/tab_player.h"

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
#pragma comment(lib, "gdiplus.lib")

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
    // lock-free seqlock snapshot for smooth 60fps UI playhead interpolation
    std::atomic<uint32_t> tabClockSeq{0};
    double tabClockTime = 0.0;
    double tabClockSpeed = 1.0;
    int64_t tabClockNs = 0;
    bool tabClockPlaying = false;
    // UI thread only
    double smoothTabTime = 0.0;
    bool smoothTabValid = false;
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
        {
            const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            gApp.tabClockSeq.fetch_add(1, std::memory_order_acq_rel);
            gApp.tabClockTime = tabPlayer.time();
            gApp.tabClockSpeed = tabPlayer.speed();
            gApp.tabClockNs = nowNs;
            gApp.tabClockPlaying = tabPlayer.playing();
            gApp.tabClockSeq.fetch_add(1, std::memory_order_release);
        }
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
constexpr double kTabClefW = 34.0;
constexpr double kTabPxPerTick = 0.115; // a quarter note ~ 110 px
constexpr double kSpeedMin = 0.25, kSpeedMax = 1.5;

inline double tabPlayX() {
    const double left = kTabViewRect.left + kTabClefW;
    return left + (kTabViewRect.right - left) * 0.23;
}

double getSmoothTabTime() {
    double t = 0.0, spd = 1.0;
    int64_t ns = 0;
    bool playing = false;
    for (int tries = 0; tries < 8; ++tries) {
        const uint32_t s1 = gApp.tabClockSeq.load(std::memory_order_acquire);
        if (s1 & 1u) continue;
        t = gApp.tabClockTime;
        spd = gApp.tabClockSpeed;
        ns = gApp.tabClockNs;
        playing = gApp.tabClockPlaying;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (gApp.tabClockSeq.load(std::memory_order_relaxed) == s1) break;
    }
    double est = t;
    if (playing && ns > 0) {
        const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        const double dt = std::clamp((nowNs - ns) * 1e-9, 0.0, 0.045);
        est = t + dt * spd;
    }
    if (!playing || !gApp.smoothTabValid || std::abs(est - gApp.smoothTabTime) > 0.10) {
        gApp.smoothTabTime = est;
        gApp.smoothTabValid = true;
    } else if (est > gApp.smoothTabTime) {
        gApp.smoothTabTime = 0.30 * gApp.smoothTabTime + 0.70 * est;
    }
    return gApp.smoothTabTime;
}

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
    gApp.smoothTabTime = c.x;
    gApp.smoothTabValid = false;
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
    gApp.smoothTabTime = 0.0;
    gApp.smoothTabValid = false;
    pushCmd(c);
}
void tabSeek(double t) {
    if (!gApp.tab) return;
    AudioCmd c{};
    c.type = CmdType::TabSeek;
    c.x = std::clamp(t, 0.0, gApp.tab->duration);
    gApp.tabTime.store(c.x);
    gApp.smoothTabTime = c.x;
    gApp.smoothTabValid = false;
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

struct UiCache {
    HDC memDc = nullptr;
    HBITMAP memBmp = nullptr;
    HGDIOBJ oldBmp = nullptr;
    int bmpW = 0, bmpH = 0;

    HFONT fontTitle = nullptr;
    HFONT fontUi = nullptr;
    HFONT fontSmall = nullptr;
    HFONT fontTab = nullptr;
    HFONT fontTiny = nullptr;

    std::unique_ptr<Gdiplus::Font> gpFret;
    std::unique_ptr<Gdiplus::Font> gpFretGrace;
    std::unique_ptr<Gdiplus::Font> gpClef;
    std::unique_ptr<Gdiplus::Font> gpBarNum;
    std::unique_ptr<Gdiplus::Font> gpMarker;
    std::unique_ptr<Gdiplus::Font> gpTech;
    std::unique_ptr<Gdiplus::Font> gpTechItalic;
    std::unique_ptr<Gdiplus::Font> gpSmallTech;

    void ensureFonts() {
        if (!fontTitle) {
            fontTitle = CreateFontA(22, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
            fontUi    = CreateFontA(15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
            fontSmall = CreateFontA(13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
            fontTab   = CreateFontA(15, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");
            fontTiny  = CreateFontA(12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
        }
        if (!gpFret) {
            gpFret       = std::make_unique<Gdiplus::Font>(L"Segoe UI", 13.5f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            gpFretGrace  = std::make_unique<Gdiplus::Font>(L"Segoe UI", 10.5f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            gpClef       = std::make_unique<Gdiplus::Font>(L"Segoe UI", 15.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            gpBarNum     = std::make_unique<Gdiplus::Font>(L"Segoe UI", 11.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            gpMarker     = std::make_unique<Gdiplus::Font>(L"Segoe UI", 11.5f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            gpTech       = std::make_unique<Gdiplus::Font>(L"Georgia",  12.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            gpTechItalic = std::make_unique<Gdiplus::Font>(L"Georgia",  11.5f, Gdiplus::FontStyleItalic, Gdiplus::UnitPixel);
            gpSmallTech  = std::make_unique<Gdiplus::Font>(L"Segoe UI", 10.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        }
    }

    HDC ensureBackbuffer(HDC hdcWin, int w, int h) {
        if (w <= 0 || h <= 0) return nullptr;
        if (!memDc) memDc = CreateCompatibleDC(hdcWin);
        if (!memBmp || bmpW != w || bmpH != h) {
            if (memBmp) {
                SelectObject(memDc, oldBmp);
                DeleteObject(memBmp);
            }
            memBmp = CreateCompatibleBitmap(hdcWin, w, h);
            oldBmp = SelectObject(memDc, memBmp);
            bmpW = w;
            bmpH = h;
        }
        return memDc;
    }

    void destroy() {
        gpFret.reset();
        gpFretGrace.reset();
        gpClef.reset();
        gpBarNum.reset();
        gpMarker.reset();
        gpTech.reset();
        gpTechItalic.reset();
        gpSmallTech.reset();
        if (memBmp) {
            SelectObject(memDc, oldBmp);
            DeleteObject(memBmp);
            memBmp = nullptr;
        }
        if (memDc) { DeleteDC(memDc); memDc = nullptr; }
        if (fontTitle) { DeleteObject(fontTitle); fontTitle = nullptr; }
        if (fontUi)    { DeleteObject(fontUi);    fontUi = nullptr; }
        if (fontSmall) { DeleteObject(fontSmall); fontSmall = nullptr; }
        if (fontTab)   { DeleteObject(fontTab);   fontTab = nullptr; }
        if (fontTiny)  { DeleteObject(fontTiny);  fontTiny = nullptr; }
    }
};

static UiCache gUi;

void paintTabPanel(HDC hdc, HFONT fontUi, HFONT fontSmall) {
    using namespace pg::tab;
    const CompiledTab* tab = gApp.tab.get();
    const bool playing = gApp.tabPlaying.load(std::memory_order_relaxed);
    const double now = getSmoothTabTime();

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

    // Tab staff container
    const RECT v = kTabViewRect;
    const COLORREF bgCol = RGB(16, 18, 23);
    drawRoundedRect(hdc, v, bgCol, RGB(52, 58, 72), 6);
    if (!tab || tab->bars.empty()) return;

    // Anti-aliased, sub-pixel GDI+ tab staff renderer
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

    const float clefRight = static_cast<float>(v.left) + static_cast<float>(kTabClefW);
    const float playX = static_cast<float>(tabPlayX());
    const int rows = std::clamp(tab->stringRows, 1, 10);
    const float topY = static_cast<float>(v.top) + 56.0f;
    const float rowH = std::min(22.0f, static_cast<float>(v.bottom - 24 - (v.top + 56)) / std::max(1, rows - 1));
    const float yTop = topY;
    const float yBot = topY + static_cast<float>(rows - 1) * rowH;

    const double cur = tab->tickAt(now);
    auto xOf = [&](double tick) -> float {
        return static_cast<float>(playX + (tick - cur) * kTabPxPerTick);
    };
    const double tickMin = cur - (playX - clefRight) / kTabPxPerTick;
    const double tickMax = cur + (static_cast<double>(v.right) - playX) / kTabPxPerTick;

    // GDI+ string formats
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

    // Drawing helpers
    auto drawSlurArc = [&](float x1, float x2, float y, bool above, float arcH, float thick, const Gdiplus::Color& col) {
        const float dx = x2 - x1;
        if (dx < 3.0f) return;
        const float dir = above ? -1.0f : 1.0f;
        const float h = dir * arcH;
        const float hi = dir * std::max(1.2f, arcH - thick);
        Gdiplus::GraphicsPath path;
        path.AddBezier(x1, y, x1 + dx * 0.25f, y + h, x2 - dx * 0.25f, y + h, x2, y);
        path.AddBezier(x2, y, x2 - dx * 0.25f, y + hi, x1 + dx * 0.25f, y + hi, x1, y);
        path.CloseFigure();
        Gdiplus::SolidBrush br(col);
        g.FillPath(&br, &path);
    };

    auto drawVibratoWave = [&](float x1, float x2, float y, bool wide, const Gdiplus::Color& col) {
        const float span = x2 - x1;
        if (span < 6.0f) return;
        const float step = wide ? 4.4f : 3.4f;
        const float amp = wide ? 3.1f : 2.1f;
        const int n = std::clamp(static_cast<int>(span / step) + 1, 3, 256);
        std::vector<Gdiplus::PointF> pts;
        pts.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            const float px = x1 + static_cast<float>(i) * (span / static_cast<float>(n - 1));
            const float py = y + ((i & 1) ? -amp : amp);
            pts.push_back(Gdiplus::PointF(px, py));
        }
        Gdiplus::Pen pen(col, wide ? 1.8f : 1.4f);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        g.DrawLines(&pen, pts.data(), n);
    };

    auto drawBendArrow = [&](float x0, float y0, float bendSemis, const Gdiplus::Color& col) {
        const float x1 = x0 + 15.0f;
        const float y1 = y0 - 15.0f;
        Gdiplus::Pen pen(col, 1.45f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        g.DrawBezier(&pen, x0, y0, x0 + 11.5f, y0, x1, y0 - 4.0f, x1, y1 + 1.5f);
        Gdiplus::PointF tri[3] = {
            Gdiplus::PointF(x1, y1 - 3.0f),
            Gdiplus::PointF(x1 - 3.2f, y1 + 2.6f),
            Gdiplus::PointF(x1 + 3.2f, y1 + 2.6f)
        };
        Gdiplus::SolidBrush br(col);
        g.FillPolygon(&br, tri, 3);
        std::wstring lbl;
        if (bendSemis >= 3.5f) lbl = L"2";
        else if (bendSemis >= 2.75f) lbl = L"1\u00BD";
        else if (bendSemis >= 1.75f) lbl = L"full";
        else if (bendSemis >= 0.75f) lbl = L"\u00BD";
        else if (bendSemis > 0.1f) lbl = L"\u00BC";
        else lbl = L"b";
        g.DrawString(lbl.c_str(), -1, gUi.gpSmallTech.get(), Gdiplus::PointF(x1, y1 - 14.5f), &fmtTopCenter, &br);
    };

    // Clip scrolling content to staff interior (right of the pinned TAB clef)
    g.SetClip(Gdiplus::RectF(clefRight, static_cast<float>(v.top + 2),
                             static_cast<float>(v.right - 2) - clefRight,
                             static_cast<float>(v.bottom - v.top - 4)));

    // String lines across the scrolling area
    {
        Gdiplus::Pen strPen(Gdiplus::Color(255, 68, 75, 90), 1.0f);
        for (int r = 0; r < rows; ++r) {
            const float y = topY + static_cast<float>(r) * rowH;
            g.DrawLine(&strPen, clefRight, y, static_cast<float>(v.right - 4), y);
        }
    }

    const int firstBar = std::max(0, tab->barAtTick(tickMin) - 1);
    int lastBar = firstBar;
    for (int bi = firstBar; bi < static_cast<int>(tab->bars.size()); ++bi) {
        if (tab->bars[static_cast<size_t>(bi)].tick0 > tickMax + 960.0) break;
        lastBar = bi;
    }

    // Collect contiguous Palm Mute and Let Ring spans across visible bars
    struct Span { double tick0 = 0, tick1 = 0; };
    std::vector<Span> pmSpans, lrSpans;
    auto pushSpan = [](std::vector<Span>& vec, double t0, double t1) {
        if (!vec.empty() && t0 <= vec.back().tick1 + 240.0) {
            vec.back().tick1 = std::max(vec.back().tick1, t1);
        } else {
            vec.push_back({t0, t1});
        }
    };
    for (int bi = firstBar; bi <= lastBar; ++bi) {
        const DispBar& b = tab->bars[static_cast<size_t>(bi)];
        for (int k = 0; k < b.nBeats; ++k) {
            const DispBeat& beat = tab->beats[static_cast<size_t>(b.firstBeat + k)];
            bool hasPm = false, hasLr = false;
            for (int n = 0; n < beat.nNotes; ++n) {
                const uint32_t fl = tab->notes[static_cast<size_t>(beat.firstNote + n)].flags;
                if (fl & DF_Palm) hasPm = true;
                if (fl & DF_LetRing) hasLr = true;
            }
            if (hasPm) pushSpan(pmSpans, beat.tick, beat.endTick);
            if (hasLr) pushSpan(lrSpans, beat.tick, beat.endTick);
        }
    }

    // Draw Palm Mute ("P.M. - - - -|") and Let Ring ("let ring - - -|") spans in top margin
    {
        const float pmY = static_cast<float>(v.top) + 18.0f;
        const float lrY = static_cast<float>(v.top) + 18.0f;
        Gdiplus::SolidBrush pmBr(Gdiplus::Color(255, 182, 162, 232));
        Gdiplus::Pen pmDash(Gdiplus::Color(200, 182, 162, 232), 1.1f);
        pmDash.SetDashStyle(Gdiplus::DashStyleDash);
        for (const auto& sp : pmSpans) {
            const float x0 = xOf(sp.tick0) - 8.0f;
            const float x1 = xOf(sp.tick1) - 6.0f;
            if (x1 < clefRight - 20.0f || x0 > static_cast<float>(v.right) + 20.0f) continue;
            g.DrawString(L"P.M.", -1, gUi.gpTech.get(), Gdiplus::PointF(x0, pmY), &fmtLeft, &pmBr);
            if (x1 > x0 + 34.0f) {
                const float ly = pmY + 7.5f;
                g.DrawLine(&pmDash, x0 + 30.0f, ly, x1, ly);
                Gdiplus::Pen tickPen(Gdiplus::Color(200, 182, 162, 232), 1.1f);
                g.DrawLine(&tickPen, x1, ly, x1, ly + 4.5f);
            }
        }
        Gdiplus::SolidBrush lrBr(Gdiplus::Color(255, 145, 205, 245));
        Gdiplus::Pen lrDash(Gdiplus::Color(175, 145, 205, 245), 1.0f);
        lrDash.SetDashStyle(Gdiplus::DashStyleDot);
        for (const auto& sp : lrSpans) {
            const float x0 = xOf(sp.tick0) - 8.0f;
            const float x1 = xOf(sp.tick1) - 6.0f;
            if (x1 < clefRight - 20.0f || x0 > static_cast<float>(v.right) + 20.0f) continue;
            // Offset slightly down if a PM span overlaps the same start x
            float y = lrY;
            for (const auto& pm : pmSpans) {
                if (sp.tick0 < pm.tick1 && sp.tick1 > pm.tick0) { y = pmY + 12.0f; break; }
            }
            g.DrawString(L"let ring", -1, gUi.gpTechItalic.get(), Gdiplus::PointF(x0, y), &fmtLeft, &lrBr);
            if (x1 > x0 + 48.0f) {
                const float ly = y + 7.0f;
                g.DrawLine(&lrDash, x0 + 44.0f, ly, x1, ly);
                Gdiplus::Pen tickPen(Gdiplus::Color(175, 145, 205, 245), 1.0f);
                g.DrawLine(&tickPen, x1, ly, x1, ly + 4.0f);
            }
        }
    }

    // Bar lines, repeat signs, bar numbers, time signatures, markers
    Gdiplus::Pen barPen(Gdiplus::Color(255, 138, 146, 164), 1.15f);
    Gdiplus::Pen thickBarPen(Gdiplus::Color(255, 168, 176, 194), 3.0f);
    Gdiplus::SolidBrush barDotBr(Gdiplus::Color(255, 175, 182, 200));
    Gdiplus::SolidBrush barNumBr(Gdiplus::Color(255, 132, 140, 158));
    Gdiplus::SolidBrush markerBr(Gdiplus::Color(255, 255, 205, 120));

    for (int bi = firstBar; bi <= lastBar; ++bi) {
        const DispBar& b = tab->bars[static_cast<size_t>(bi)];
        const float bx = xOf(b.tick0) - 14.0f;
        if (bx >= clefRight - 20.0f && bx <= static_cast<float>(v.right) + 20.0f) {
            if (b.repeatStart) {
                g.DrawLine(&thickBarPen, bx, yTop, bx, yBot);
                g.DrawLine(&barPen, bx + 4.0f, yTop, bx + 4.0f, yBot);
                const float dy1 = yTop + (yBot - yTop) * 0.34f;
                const float dy2 = yTop + (yBot - yTop) * 0.66f;
                g.FillEllipse(&barDotBr, bx + 6.5f, dy1 - 2.0f, 4.0f, 4.0f);
                g.FillEllipse(&barDotBr, bx + 6.5f, dy2 - 2.0f, 4.0f, 4.0f);
            } else {
                g.DrawLine(&barPen, bx, yTop, bx, yBot);
            }
            std::wstring head = std::to_wstring(b.master + 1);
            if (b.showSig) head += L"  " + std::to_wstring(b.num) + L"/" + std::to_wstring(b.den);
            g.DrawString(head.c_str(), -1, gUi.gpBarNum.get(),
                         Gdiplus::PointF(bx + 3.0f, static_cast<float>(v.top) + 3.5f), &fmtLeft, &barNumBr);
            if (!b.marker.empty()) {
                std::wstring mk = widen(b.marker, tab->legacyEncoding);
                Gdiplus::RectF hb;
                g.MeasureString(head.c_str(), -1, gUi.gpBarNum.get(), Gdiplus::PointF(0, 0), &fmtLeft, &hb);
                g.DrawString(mk.c_str(), -1, gUi.gpMarker.get(),
                             Gdiplus::PointF(bx + 10.0f + hb.Width, static_cast<float>(v.top) + 3.0f), &fmtLeft, &markerBr);
            }
        }
        if (b.repeatCount > 0) {
            const float ex = xOf(b.tick1) - 14.0f;
            if (ex >= clefRight - 20.0f && ex <= static_cast<float>(v.right) + 20.0f) {
                g.DrawLine(&barPen, ex - 4.0f, yTop, ex - 4.0f, yBot);
                g.DrawLine(&thickBarPen, ex, yTop, ex, yBot);
                const float dy1 = yTop + (yBot - yTop) * 0.34f;
                const float dy2 = yTop + (yBot - yTop) * 0.66f;
                g.FillEllipse(&barDotBr, ex - 10.5f, dy1 - 2.0f, 4.0f, 4.0f);
                g.FillEllipse(&barDotBr, ex - 10.5f, dy2 - 2.0f, 4.0f, 4.0f);
                if (b.repeatCount > 2) {
                    std::wstring rc = L"x" + std::to_wstring(b.repeatCount);
                    g.DrawString(rc.c_str(), -1, gUi.gpBarNum.get(),
                                 Gdiplus::PointF(ex - 16.0f, static_cast<float>(v.top) + 3.5f), &fmtLeft, &barNumBr);
                }
            }
        }
    }

    // Closing double bar line of the last bar
    {
        const DispBar& last = tab->bars.back();
        const float ex = xOf(last.tick1) - 14.0f;
        if (ex >= clefRight - 10.0f && ex <= static_cast<float>(v.right) + 10.0f) {
            g.DrawLine(&barPen, ex - 4.0f, yTop, ex - 4.0f, yBot);
            g.DrawLine(&thickBarPen, ex, yTop, ex, yBot);
        }
    }

    // Colors
    const Gdiplus::Color colBg(255, 16, 18, 23);
    const Gdiplus::Color colActiveBand(64, 65, 118, 195);
    const Gdiplus::Color colActivePill(255, 28, 42, 64);
    const Gdiplus::Color colNote(255, 232, 236, 244);
    const Gdiplus::Color colNoteActive(255, 255, 218, 112);
    const Gdiplus::Color colNoteSoft(255, 152, 160, 178);
    const Gdiplus::Color colNoteSoftActive(255, 224, 195, 122);
    const Gdiplus::Color colHarmonic(255, 145, 225, 255);
    const Gdiplus::Color colUnplayable(255, 235, 92, 92);
    const Gdiplus::Color colSlur(255, 130, 206, 255);
    const Gdiplus::Color colTie(205, 155, 170, 196);
    const Gdiplus::Color colSlide(255, 145, 212, 255);
    const Gdiplus::Color colBend(255, 255, 172, 92);
    const Gdiplus::Color colVib(255, 255, 185, 95);
    const Gdiplus::Color colAccent(255, 215, 220, 232);

    Gdiplus::SolidBrush bgBr(colBg);
    Gdiplus::SolidBrush activeBandBr(colActiveBand);
    Gdiplus::SolidBrush activePillBr(colActivePill);

    // ---- Pass 1: Active beat highlight, connecting slide lines, fret pills & fret numbers ----
    for (int bi = firstBar; bi <= lastBar; ++bi) {
        const DispBar& b = tab->bars[static_cast<size_t>(bi)];
        for (int k = 0; k < b.nBeats; ++k) {
            const DispBeat& beat = tab->beats[static_cast<size_t>(b.firstBeat + k)];
            const float x = xOf(beat.tick);
            const bool active = now >= beat.t0 && now < std::max(beat.t1, beat.t0 + 0.08);

            // Check if beat or any of its incoming links touches the visible viewport
            bool beatVisible = (x >= clefRight - 40.0f && x <= static_cast<float>(v.right) + 40.0f);
            bool anyLinkVisible = beatVisible;
            if (!anyLinkVisible) {
                for (int n = 0; n < beat.nNotes; ++n) {
                    const DispNote& dn = tab->notes[static_cast<size_t>(beat.firstNote + n)];
                    if (dn.linkFrom != DispLinkKind::None) {
                        const float px = xOf(dn.prevTick);
                        if (px <= static_cast<float>(v.right) + 20.0f && x >= clefRight - 20.0f) {
                            anyLinkVisible = true;
                            break;
                        }
                    }
                }
            }
            if (!anyLinkVisible) continue;

            if (active && beatVisible) {
                g.FillRectangle(&activeBandBr, x - 13.0f, yTop - 10.0f, 26.0f, (yBot - yTop) + 20.0f);
            }

            // Strum / brush arrow next to chords
            if (beat.stroke != 0 && beat.nNotes >= 2 && beatVisible) {
                int minR = rows, maxR = -1;
                for (int n = 0; n < beat.nNotes; ++n) {
                    const int r = tab->notes[static_cast<size_t>(beat.firstNote + n)].row;
                    if (r >= 0 && r < rows) { minR = std::min(minR, r); maxR = std::max(maxR, r); }
                }
                if (maxR > minR) {
                    const float ax = x - 13.0f;
                    const float ay1 = topY + static_cast<float>(minR) * rowH;
                    const float ay2 = topY + static_cast<float>(maxR) * rowH;
                    Gdiplus::Pen sPen(Gdiplus::Color(180, 165, 178, 200), 1.2f);
                    g.DrawLine(&sPen, ax, ay1, ax, ay2);
                    const float tipY = (beat.stroke > 0) ? ay1 : ay2;
                    const float dir = (beat.stroke > 0) ? 1.0f : -1.0f;
                    Gdiplus::PointF tri[3] = {
                        Gdiplus::PointF(ax, tipY - dir * 2.0f),
                        Gdiplus::PointF(ax - 2.6f, tipY + dir * 3.5f),
                        Gdiplus::PointF(ax + 2.6f, tipY + dir * 3.5f)
                    };
                    Gdiplus::SolidBrush sBr(Gdiplus::Color(180, 165, 178, 200));
                    g.FillPolygon(&sBr, tri, 3);
                }
            }

            // Connecting diagonal slide lines (drawn before fret pills so they tuck neatly under digits)
            for (int n = 0; n < beat.nNotes; ++n) {
                const DispNote& dn = tab->notes[static_cast<size_t>(beat.firstNote + n)];
                if (dn.row < 0 || dn.row >= rows) continue;
                const float y = topY + static_cast<float>(dn.row) * rowH;

                if (dn.linkFrom == DispLinkKind::SlideLegato || dn.linkFrom == DispLinkKind::SlideShift) {
                    const float px = xOf(dn.prevTick);
                    if (x - px > 12.0f) {
                        const bool up = (dn.prevFret < 0) || (dn.fret >= dn.prevFret);
                        const float y1 = up ? (y + 4.2f) : (y - 4.2f);
                        const float y2 = up ? (y - 4.2f) : (y + 4.2f);
                        Gdiplus::Pen slPen(colSlide, 1.55f);
                        slPen.SetStartCap(Gdiplus::LineCapRound);
                        slPen.SetEndCap(Gdiplus::LineCapRound);
                        g.DrawLine(&slPen, px + 8.0f, y1, x - 8.0f, y2);
                    }
                }
            }

            if (!beatVisible) continue;

            // Fret pills, fret text, and standalone slide-in / slide-out strokes
            for (int n = 0; n < beat.nNotes; ++n) {
                const DispNote& dn = tab->notes[static_cast<size_t>(beat.firstNote + n)];
                if (dn.row < 0 || dn.row >= rows) continue;
                const float y = topY + static_cast<float>(dn.row) * rowH;
                const bool isGrace = (dn.flags & DF_Grace) != 0;
                const Gdiplus::Font* fnt = isGrace ? gUi.gpFretGrace.get() : gUi.gpFret.get();

                std::wstring lbl = (dn.flags & DF_Dead) ? L"X" : std::to_wstring(dn.fret);
                if (dn.flags & DF_Harmonic) lbl = L"<" + lbl + L">";
                else if (dn.flags & (DF_Ghost | DF_Tie)) lbl = L"(" + lbl + L")";

                Gdiplus::RectF bounds;
                g.MeasureString(lbl.c_str(), -1, fnt, Gdiplus::PointF(0, 0), &fmtCenter, &bounds);
                const float halfW = std::max(5.5f, bounds.Width * 0.5f + 2.5f);
                const float halfH = isGrace ? 6.0f : 7.5f;

                // Clean cutout behind fret number so string line doesn't strike through it
                g.FillRectangle(active ? &activePillBr : &bgBr, x - halfW, y - halfH, halfW * 2.0f, halfH * 2.0f);

                Gdiplus::Color col = active ? colNoteActive : colNote;
                if (dn.flags & DF_Harmonic) col = active ? colNoteActive : colHarmonic;
                else if (dn.flags & (DF_Ghost | DF_Tie)) col = active ? colNoteSoftActive : colNoteSoft;
                else if (isGrace) col = active ? colNoteActive : Gdiplus::Color(255, 185, 192, 208);
                if (dn.flags & DF_Unplayable) col = colUnplayable;

                Gdiplus::SolidBrush txtBr(col);
                g.DrawString(lbl.c_str(), -1, fnt, Gdiplus::PointF(x, y + 0.5f), &fmtCenter, &txtBr);

                // Standalone Slide-In stroke (/ from below, \ from above)
                if (dn.flags & DF_SlideIn) {
                    const bool fromAbove = (dn.flags & DF_SlideInAbove) != 0;
                    Gdiplus::Pen slPen(colSlide, 1.5f);
                    slPen.SetStartCap(Gdiplus::LineCapRound);
                    slPen.SetEndCap(Gdiplus::LineCapRound);
                    g.DrawLine(&slPen, x - halfW - 11.0f, fromAbove ? (y - 4.5f) : (y + 4.5f),
                               x - halfW - 1.5f, fromAbove ? (y + 3.5f) : (y - 3.5f));
                }
                // Standalone Slide-Out stroke (only if not already linked to next note)
                if ((dn.flags & DF_SlideOut) && !(dn.flags & DF_SlideLinkedOut)) {
                    const bool outUp = (dn.flags & DF_SlideOutUp) != 0;
                    Gdiplus::Pen slPen(colSlide, 1.5f);
                    slPen.SetStartCap(Gdiplus::LineCapRound);
                    slPen.SetEndCap(Gdiplus::LineCapRound);
                    g.DrawLine(&slPen, x + halfW + 1.5f, outUp ? (y + 3.5f) : (y - 3.5f),
                               x + halfW + 11.0f, outUp ? (y - 4.5f) : (y + 4.5f));
                }

                // Bend curved upward arrow + fraction
                if (dn.flags & DF_Bend) {
                    drawBendArrow(x + halfW + 2.0f, y + 1.0f, dn.bendSemis, colBend);
                }

                // Tap "T" / Staccato dot / Accent ">"
                if (dn.flags & DF_Tap) {
                    Gdiplus::SolidBrush tBr(colSlur);
                    g.DrawString(L"T", -1, gUi.gpSmallTech.get(), Gdiplus::PointF(x, y - 16.0f), &fmtTopCenter, &tBr);
                }
                if (dn.flags & DF_Staccato) {
                    Gdiplus::SolidBrush dBr(colAccent);
                    g.FillEllipse(&dBr, x - 1.8f, y + halfH + 2.0f, 3.6f, 3.6f);
                }
                if (dn.flags & DF_Accent) {
                    Gdiplus::Pen aPen(colAccent, 1.3f);
                    const float ay = y + halfH + ((dn.flags & DF_Staccato) ? 9.5f : 5.5f);
                    g.DrawLine(&aPen, x - 4.0f, ay - 2.2f, x + 4.0f, ay);
                    g.DrawLine(&aPen, x - 4.0f, ay + 2.2f, x + 4.0f, ay);
                }
            }
        }
    }

    // ---- Pass 2: Guitar Pro Slurs (H/p/Legato Slide), Tie Arcs, Vibrato Waves, Harmonics, Trills ----
    const float slurLabelY = static_cast<float>(v.top) + 33.5f;
    const float vibLaneY   = static_cast<float>(v.top) + 41.5f;
    float lastVibEndX = -1e9f;

    for (int bi = firstBar; bi <= lastBar; ++bi) {
        const DispBar& b = tab->bars[static_cast<size_t>(bi)];
        for (int k = 0; k < b.nBeats; ++k) {
            const DispBeat& beat = tab->beats[static_cast<size_t>(b.firstBeat + k)];
            const float x = xOf(beat.tick);

            bool drewSlideLabel = false;
            bool drewHarmLabel = false;
            float beatVibEndX = -1e9f;
            bool beatVibWide = false;
            float beatTrillEndX = -1e9f;

            // Track top-most legato slide row so chords draw one clean slur arc above the top note
            int topSlideLegatoRow = 99;
            float topSlidePrevX = 0.0f;
            for (int n = 0; n < beat.nNotes; ++n) {
                const DispNote& dn = tab->notes[static_cast<size_t>(beat.firstNote + n)];
                if (dn.linkFrom == DispLinkKind::SlideLegato && dn.row < topSlideLegatoRow) {
                    topSlideLegatoRow = dn.row;
                    topSlidePrevX = xOf(dn.prevTick);
                }
            }

            for (int n = 0; n < beat.nNotes; ++n) {
                const DispNote& dn = tab->notes[static_cast<size_t>(beat.firstNote + n)];
                if (dn.row < 0 || dn.row >= rows) continue;
                const float y = topY + static_cast<float>(dn.row) * rowH;

                // Linked Hammer-On / Pull-Off / Tie / Slide
                if (dn.linkFrom != DispLinkKind::None) {
                    const float px = xOf(dn.prevTick);
                    const float span = x - px;
                    if (span > 4.0f && px <= static_cast<float>(v.right) + 20.0f && x >= clefRight - 20.0f) {
                        const float midX = 0.5f * (px + x);
                        if (dn.linkFrom == DispLinkKind::Hammer || dn.linkFrom == DispLinkKind::PullOff) {
                            const float arcH = std::clamp(span * 0.24f, 7.5f, 14.0f);
                            drawSlurArc(px + 2.0f, x - 2.0f, y - 7.5f, true, arcH, 2.2f, colSlur);
                            Gdiplus::SolidBrush hpBr(colSlur);
                            const wchar_t* sym = (dn.linkFrom == DispLinkKind::Hammer) ? L"H" : L"p";
                            g.DrawString(sym, -1, gUi.gpTech.get(), Gdiplus::PointF(midX, slurLabelY), &fmtTopCenter, &hpBr);
                        } else if (dn.linkFrom == DispLinkKind::Tie) {
                            const float arcH = std::clamp(span * 0.18f, 6.0f, 11.0f);
                            drawSlurArc(px + 4.0f, x - 5.0f, y + 6.5f, false, arcH, 1.7f, colTie);
                        } else if (dn.linkFrom == DispLinkKind::SlideLegato || dn.linkFrom == DispLinkKind::SlideShift) {
                            if (dn.linkFrom == DispLinkKind::SlideLegato && dn.row == topSlideLegatoRow) {
                                const float arcH = std::clamp(span * 0.22f, 7.0f, 13.0f);
                                drawSlurArc(topSlidePrevX + 2.0f, x - 2.0f, y - 7.5f, true, arcH, 2.0f, colSlide);
                            }
                            if (!drewSlideLabel) {
                                drewSlideLabel = true;
                                Gdiplus::SolidBrush slBr(colSlide);
                                g.DrawString(L"sl.", -1, gUi.gpTechItalic.get(), Gdiplus::PointF(midX, slurLabelY), &fmtTopCenter, &slBr);
                            }
                        }
                    }
                }

                // Vibrato & Trill span collection (deduplicated per beat)
                if (dn.flags & DF_Vibrato) {
                    beatVibEndX = std::max(beatVibEndX, std::max(x + 18.0f, xOf(dn.endTick) - 6.0f));
                    if (dn.flags & DF_WideVibrato) beatVibWide = true;
                }
                if (dn.flags & DF_Trill) {
                    beatTrillEndX = std::max(beatTrillEndX, std::max(x + 22.0f, xOf(dn.endTick) - 6.0f));
                }

                // Harmonic kind label (N.H. / A.H. / P.H. / T.H.) above staff
                if ((dn.flags & DF_Harmonic) && !drewHarmLabel && x >= clefRight - 20.0f && x <= static_cast<float>(v.right) + 20.0f) {
                    drewHarmLabel = true;
                    const wchar_t* hLbl = L"N.H.";
                    if (dn.harmonicKind == HarmonicKind::Artificial) hLbl = L"A.H.";
                    else if (dn.harmonicKind == HarmonicKind::Pinch) hLbl = L"P.H.";
                    else if (dn.harmonicKind == HarmonicKind::Tapped) hLbl = L"T.H.";
                    Gdiplus::SolidBrush hBr(colHarmonic);
                    g.DrawString(hLbl, -1, gUi.gpSmallTech.get(), Gdiplus::PointF(x, slurLabelY), &fmtTopCenter, &hBr);
                }
            }

            if (beatTrillEndX > x && beatTrillEndX >= clefRight - 10.0f && x <= static_cast<float>(v.right) + 20.0f) {
                Gdiplus::SolidBrush trBr(colVib);
                g.DrawString(L"tr", -1, gUi.gpTechItalic.get(), Gdiplus::PointF(x - 6.0f, vibLaneY - 7.5f), &fmtLeft, &trBr);
                if (beatTrillEndX > x + 14.0f) {
                    drawVibratoWave(x + 11.0f, beatTrillEndX, vibLaneY, false, colVib);
                }
                lastVibEndX = std::max(lastVibEndX, beatTrillEndX);
            } else if (beatVibEndX > x && beatVibEndX >= clefRight - 10.0f && x <= static_cast<float>(v.right) + 20.0f) {
                const float vx0 = std::max(x - 2.0f, lastVibEndX + 4.0f);
                if (beatVibEndX > vx0 + 6.0f) {
                    drawVibratoWave(vx0, beatVibEndX, vibLaneY, beatVibWide, colVib);
                    lastVibEndX = beatVibEndX;
                }
            }
        }
    }

    // Playhead line + top chevron indicator
    {
        const Gdiplus::Color headCol = playing ? Gdiplus::Color(255, 255, 118, 88) : Gdiplus::Color(220, 200, 110, 90);
        Gdiplus::Pen headPen(headCol, 1.8f);
        g.DrawLine(&headPen, playX, static_cast<float>(v.top + 6), playX, static_cast<float>(v.bottom - 5));
        Gdiplus::PointF chev[3] = {
            Gdiplus::PointF(playX - 4.5f, static_cast<float>(v.top + 3)),
            Gdiplus::PointF(playX + 4.5f, static_cast<float>(v.top + 3)),
            Gdiplus::PointF(playX,        static_cast<float>(v.top + 9.5f))
        };
        Gdiplus::SolidBrush headBr(headCol);
        g.FillPolygon(&headBr, chev, 3);
    }

    // ---- Fixed Left "TAB" Clef Header ----
    g.SetClip(Gdiplus::RectF(static_cast<float>(v.left + 2), static_cast<float>(v.top + 2),
                             static_cast<float>(v.right - v.left - 4),
                             static_cast<float>(v.bottom - v.top - 4)));
    {
        Gdiplus::SolidBrush clefBg(Gdiplus::Color(255, 19, 22, 28));
        g.FillRectangle(&clefBg, static_cast<float>(v.left + 2), static_cast<float>(v.top + 2),
                        static_cast<float>(kTabClefW - 2.0), static_cast<float>(v.bottom - v.top - 4));

        // Extend string lines across the clef area
        Gdiplus::Pen strPen(Gdiplus::Color(255, 68, 75, 90), 1.0f);
        for (int r = 0; r < rows; ++r) {
            const float y = topY + static_cast<float>(r) * rowH;
            g.DrawLine(&strPen, static_cast<float>(v.left + 6), y, clefRight, y);
        }

        // Vertical staff start line & subtle divider at clefRight
        g.DrawLine(&barPen, static_cast<float>(v.left + 6), yTop, static_cast<float>(v.left + 6), yBot);
        Gdiplus::Pen divPen(Gdiplus::Color(255, 48, 54, 68), 1.0f);
        g.DrawLine(&divPen, clefRight, static_cast<float>(v.top + 2), clefRight, static_cast<float>(v.bottom - 2));

        // Stacked "T A B" clef letters with clean backing behind them
        const float midStaffY = 0.5f * (yTop + yBot);
        const float letterGap = std::clamp((yBot - yTop) * 0.27f, 16.0f, 30.0f);
        const float cx = static_cast<float>(v.left) + static_cast<float>(kTabClefW) * 0.54f;
        const wchar_t* letters[3] = {L"T", L"A", L"B"};
        Gdiplus::SolidBrush clefTxt(Gdiplus::Color(255, 178, 186, 204));
        for (int i = 0; i < 3; ++i) {
            const float ly = midStaffY + static_cast<float>(i - 1) * letterGap;
            g.FillRectangle(&clefBg, cx - 7.0f, ly - 8.0f, 14.0f, 16.0f);
            g.DrawString(letters[i], -1, gUi.gpClef.get(), Gdiplus::PointF(cx, ly), &fmtCenter, &clefTxt);
        }
    }
}

void paintUI(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdcWin = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    gUi.ensureFonts();
    HDC hdc = gUi.ensureBackbuffer(hdcWin, rc.right, rc.bottom);
    if (!hdc) { EndPaint(hwnd, &ps); return; }

    HFONT fontTitle = gUi.fontTitle;
    HFONT fontUi    = gUi.fontUi;
    HFONT fontSmall = gUi.fontSmall;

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

    paintTabPanel(hdc, fontUi, fontSmall);

    BitBlt(hdcWin, 0, 0, rc.right, rc.bottom, hdc, 0, 0, SRCCOPY);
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
    case WM_ERASEBKGND:
        return 1;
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
            const double playX = tabPlayX();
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
    timeBeginPeriod(1);
    ULONG_PTR gdiplusToken = 0;
    Gdiplus::GdiplusStartupInput gdiplusStartupInput;
    Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusStartupInput, nullptr);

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
    SetTimer(hwnd, 1, 16, nullptr); // ~60 fps smooth tab scrolling & scope refresh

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
    gUi.destroy();
    Gdiplus::GdiplusShutdown(gdiplusToken);
    timeEndPeriod(1);
    return 0;
}
