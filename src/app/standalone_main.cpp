#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <dwmapi.h>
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
#include "core/guitar_preset.h"
#include "core/performance_layer.h"
#include "core/string_vis.h"
#include "core/triple_buffer.h"
#include "tab/gp_reader.h"
#include "tab/tab_compiler.h"
#include "tab/tab_player.h"
#include "app/tab_view.h"
#include "app/audio_output.h"
#include "app/audio_settings_view.h"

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
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "avrt.lib")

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
    SetMicPreset,  // a = VirtualMicPreset index (0..4)
    SetHorizontalBridge, // a = 0/1
    SetTrebleBleed,// x = pF
    SetAmpInput,   // x = ohms
    SetCableCap,   // x = pF
    SetPoleOffset, // x = meters
    SetNeckDeadSpots, // a = 0/1
    SetAction,     // x = action scale (x preset)
    SetPitchBend,
    SetSustain,
    SetPlayMode,
    RawMidi,   // a = status byte (with channel), b = data1, y = data2
    ResetAll,
    TabLoad,   // ptr = const CompiledTab* (or nullptr), a = autoplay, x = start time, b = instrument (-1 keep)
    TabPlay,
    TabPause,
    TabStop,
    TabSeek,   // x = song seconds
    TabSpeed,  // x = playback speed factor
    TabLoop,   // loop = LoopSettings, a = resetProgress
    TabResetTrainer,
    ApplyPreset,   // ptr = const pg::GuitarPreset* (kept alive by gApp)
    SetFretless,   // a = 0/1
    SetStrum,      // x = strum speed (ms), a = alternate down/up
    SetBodyOutput  // a = pg::BodyOutputMode (acoustic: modal radiation or piezo through the user IR)
};

struct AudioCmd {
    CmdType type = CmdType::ResetAll;
    int a = 0;
    int b = 0;
    double x = 0.0;
    double y = 0.0;
    std::array<int, 6> chordFrets{};
    pg::tab::LoopSettings loop{};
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
    std::atomic<double> stringEnergyVis[pg::kMaxStrings]{};
    // The engine outlives the audio thread (created before it starts, freed after it joins) so
    // the UI thread can load a body IR into its lock-free IR slot
    std::unique_ptr<pg::GuitarEngine> engine;
    std::atomic<double> audioRate{0.0}; // host rate the engine runs at (0 = not started)
    // Live string shapes (roadmap 2.5): written by the audio thread at ~60 Hz, read by WM_PAINT
    pg::TripleBuffer<pg::StringVisSnapshot> vis;
    bool sideProfile = false; // scope area shows the side profile of the most active string
    // JSON presets (roadmap 2.4). `preset` mirrors the last loaded / saved one so fields the UI
    // does not show (build overrides, technique details) survive a save. Presets handed to the
    // audio thread stay alive here (a handful of small structs per session).
    pg::GuitarPreset preset{};
    std::vector<std::unique_ptr<pg::GuitarPreset>> sentPresets;

    // Scope ring buffer (mono visualization)
    static constexpr int kScopeN = 512;
    float scopeBuf[kScopeN]{};
    std::atomic<int> scopeWrite{0};

    // UI state (main thread only)
    int instrumentIdx = 0; // 0..kNumInstruments-1
    int lastSixIdx = 0;    // last 6-course instrument picked (restored after a bass / 7 / 8-string tab)
    int numCourses = 6;    // courses drawn on the fretboard
    bool fretless = false;
    int strumSpeedIdx = 1; // kStrumSpeeds
    bool strumAlt = true;
    bool bodyIrMode = false;
    double irPreparedRate = 0.0;
    int pickupIdx = 4;     // 0..4
    int micPresetIdx = 0;  // 0..4 (VirtualMicPreset)
    int pluckStyleIdx = 1; // 0..5 (Stiff, Medium, Nail, Flesh, Slap, Pop)
    int activeChord = 0;
    bool hBridgeOn = false;
    int trebleBleedIdx = 0; // 0=Off, 1=470pF, 2=680pF, 3=1000pF
    bool ampLoInput = false; // false=1MOhm, true=68kOhm
    int cableCapIdx = 1;    // 0=250pF, 1=450pF, 2=750pF, 3=1000pF
    int poleOffsetIdx = 0;  // 0=0.0mm, 1=0.5mm, 2=1.0mm, 3=1.5mm
    bool neckDeadSpotsOn = true;
    double elecVol = 1.0;
    double elecTone = 0.88;
    double pickPos = 0.82;
    double palmMute = 0.0;
    double actionScale = 1.0;
    double pitchBend = 0.0;
    std::array<int, pg::kMaxStrings> displayFrets{};

    bool draggingStrum = false;
    int lastStrumString = -1;
    int draggingSlider = -1; // 0=Vol, 1=Tone, 2=PickPos, 3=PalmMute, 4=Action

    std::string midiDeviceName = "No MIDI device";
    std::wstring midiDeviceNameW;
    HMIDIIN hMidiIn = nullptr;

    // ---- Audio Output & Settings ----
    pg::audio::AudioController audioCtrl;
    pg::ui::AudioSettingsView audioView;

    // ---- Guitar Pro tab player ----
    // published by the audio thread
    std::atomic<double> tabTime{0.0};
    std::atomic<bool> tabPlaying{false};
    std::atomic<double> tabLiveSpeed{1.0};
    std::atomic<int> tabLoopPass{0};
    std::atomic<const void*> tabActive{nullptr};
    std::atomic<int> tabFrets[pg::kMaxStrings]{};
    // lock-free seqlock snapshot for smooth VSync UI playhead PLL
    std::atomic<uint32_t> tabClockSeq{0};
    double tabClockTime = 0.0;
    double tabClockSpeed = 1.0;
    int64_t tabClockNs = 0;
    bool tabClockPlaying = false;
    uint32_t tabClockGen = 0;
    bool tabClockLoopOn = false;
    double tabClockLoopStart = 0.0;
    double tabClockLoopEnd = 0.0;
    // UI thread only
    double smoothTabTime = 0.0;
    int64_t smoothLastFrameNs = 0;
    uint32_t smoothTabGen = 0;
    bool smoothTabValid = false;
    std::unique_ptr<pg::tab::Song> song;
    std::vector<int> playable;            // song track indices offered in the selector
    int trackSel = 0;                     // index into playable
    std::unique_ptr<pg::tab::CompiledTab> tab;
    std::vector<std::unique_ptr<pg::tab::CompiledTab>> retiredTabs;
    std::wstring fileName, titleW, artistW, trackW;
    std::array<int, pg::kMaxStrings> engineTuning{40, 45, 50, 55, 59, 64}; // open note per course (labels)
    double tabSpeed = 1.0;

    // ---- Top-level navigation & TabView ----
    int activeTab = 0;        // 0 = Guitar Simulator, 1 = Tab Player, 2 = Audio
    int simOffsetX = 0;       // Horizontal centering offset for Guitar Simulator tab
    pg::ui::TabView tabView;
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

// ---- Dedicated Real-Time WASAPI Audio Thread (hot-switchable output device, channel routing & buffer size) ----
void audioThreadMain() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    DWORD mmcssTaskIdx = 0;
    HANDLE hMmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTaskIdx);

    IMMDeviceEnumerator* pEnum = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&pEnum));
    if (FAILED(hr) || !pEnum) {
        pg::audio::AudioRuntimeStatus st{};
        st.active = false;
        st.message = L"Failed to create Windows MMDeviceEnumerator.";
        gApp.audioCtrl.publishStatus(st);
        if (hMmcss) AvRevertMmThreadCharacteristics(hMmcss);
        CoUninitialize();
        return;
    }

    pg::GuitarEngine& engine = *gApp.engine; // ~0.45 MB: owned by gApp, not on this stack
    pg::PerformanceLayer perf;
    MidiRouter midi;
    pg::tab::TabPlayer tabPlayer;
    pg::audio::TestChime testChime;

    pg::PluckStyle curStyle = pg::PluckStyle::MediumPick;
    double curPickPos = 0.82;
    double curPalmMute = 0.0;
    double curAction = 1.0;
    double curElecVol = 1.0;
    double curElecTone = 0.88;
    int curPickup = 4;
    int curMicPreset = 0;
    bool curHBridge = false;
    double curTrebleBleedPf = 0.0;
    double curAmpOhms = 1.0e6;
    double curCableCapPf = 450.0;
    double curPoleOffsetM = 0.0;
    bool curNeckDeadSpots = true;
    int curInstrument = 0;
    std::array<int, pg::kMaxStrings> tuning{}; // per course; 0 = the instrument's standard note
    bool curFretless = false;
    int curBodyOut = 0;
    double curStrumMs = 22.0;
    bool curStrumAlt = true;
    const pg::tab::CompiledTab* curTab = nullptr;
    double engineSampleRate = 0.0;
    uint32_t seenCheckTone = 0;

    auto reinitEngine = [&](double sr) {
        engineSampleRate = sr;
        engine.init(static_cast<pg::InstrumentType>(curInstrument), sr, pg::StringSolverType::ModalSav, &tuning);
        engine.setHorizontalBridgeCoupling(curHBridge, true);
        engine.setVirtualMicPreset(static_cast<pg::VirtualMicPreset>(curMicPreset));
        engine.setPickupSelector(static_cast<pg::ElectricPath::PickupSelector>(curPickup));
        engine.setElectricKnobs(curElecVol, curElecTone);
        engine.setElectricTrebleBleedPf(curTrebleBleedPf);
        engine.setElectricAmpInputOhms(curAmpOhms);
        engine.setElectricCableCapPf(curCableCapPf);
        engine.setElectricPoleOffsetY(curPoleOffsetM);
        engine.setNeckDeadSpotsEnabled(curNeckDeadSpots);
        engine.setActionScale(curAction, true);
        engine.setFretless(curFretless);
        engine.setBodyOutputMode(static_cast<pg::BodyOutputMode>(curBodyOut));
        gApp.audioRate.store(sr);
        const pg::PlayMode keepMode = perf.playMode();
        perf.init(sr);
        perf.syncEngine(engine);
        perf.setStrumSpeedMs(curStrumMs);
        perf.setStrumAlternate(curStrumAlt);
        perf.setPlayMode(keepMode);
        perf.setPluckStyle(curStyle);
        perf.setPickPosition(curPickPos);
        perf.setPalmMute(engine, curPalmMute);
    };

    auto reinitTabPlayerForSampleRate = [&](double sr) {
        const bool wasPlaying = tabPlayer.playing();
        const double curTime = tabPlayer.time();
        const double curSpeed = tabPlayer.speed();
        const pg::tab::LoopSettings keepLoop = tabPlayer.loopSettings();
        tabPlayer.init(sr);
        tabPlayer.setPluckStyle(curStyle);
        tabPlayer.setPickPosition(curPickPos);
        tabPlayer.setUserPalm(curPalmMute);
        if (curTab) {
            tabPlayer.setTab(engine, curTab);
            if (keepLoop.enabled || keepLoop.progressive) {
                tabPlayer.setLoop(engine, keepLoop, false);
            }
            tabPlayer.setSpeed(curSpeed);
            if (curTime > 0.0) tabPlayer.seek(engine, curTime);
            if (wasPlaying) tabPlayer.play();
        } else {
            tabPlayer.setSpeed(curSpeed);
        }
    };

    auto processCommands = [&]() {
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
                if (engine.numCourses() == pg::kStdStrings) {
                    perf.strumChord(engine, cmd.chordFrets, cmd.a != 0, 26.0, std::clamp(cmd.x, 0.2, 1.0), curStyle);
                } else {
                    // Chord pads hold 6-string shapes: re-voice their notes for this instrument
                    static constexpr int kStd[pg::kStdStrings] = {40, 45, 50, 55, 59, 64};
                    int notes[pg::kStdStrings];
                    int nn = 0;
                    for (int s = 0; s < pg::kStdStrings; ++s) if (cmd.chordFrets[s] >= 0) notes[nn++] = kStd[s] + cmd.chordFrets[s];
                    int open[pg::kMaxStrings];
                    const int nc = engine.numCourses();
                    for (int c = 0; c < nc; ++c) open[c] = engine.courseParams(c).midiNoteOpen;
                    const pg::ChordVoicing v = pg::voiceChord(open, nc, notes, nn, 2.0);
                    std::array<int, pg::kMaxStrings> fr;
                    fr.fill(-1);
                    for (int c = 0; c < nc; ++c) fr[c] = v.valid ? v.frets[c] : 0;
                    perf.strumCourses(engine, fr, cmd.a != 0, 26.0, std::clamp(cmd.x, 0.2, 1.0), curStyle);
                }
                break;
            case CmdType::SetInstrument:
                curInstrument = std::clamp(cmd.a, 0, pg::kNumInstruments - 1);
                engine.setBuildOverrides(pg::BuildOverrides{}); // a preset's build belongs to its instrument
                // keep a loaded tab's tuning only on an instrument with its course count
                if (curTab && pg::instrumentNumCoursesHint(static_cast<pg::InstrumentType>(curInstrument)) == curTab->engineCourses)
                    tuning = curTab->engineTuning;
                else
                    tuning.fill(0);
                reinitEngine(engineSampleRate > 0.0 ? engineSampleRate : 48000.0);
                break;
            case CmdType::ApplyPreset: {
                const auto* pr = static_cast<const pg::GuitarPreset*>(cmd.ptr);
                if (!pr) break;
                curInstrument = static_cast<int>(pr->instrument);
                tuning = pr->tuning;
                curFretless = pr->fretless;
                curBodyOut = pr->bodyOutput;
                curStrumMs = pr->strumMs;
                curStrumAlt = pr->strumAlternate;
                curStyle = static_cast<pg::PluckStyle>(pr->pluckStyle);
                tabPlayer.setPluckStyle(curStyle);
                curPickPos = pr->pickPosition;
                curPalmMute = pr->palmMute;
                curAction = pr->actionScale;
                curElecVol = pr->elecVolume;
                curElecTone = pr->elecTone;
                curPickup = pr->pickupSelector;
                curMicPreset = pr->micPreset;
                curHBridge = pr->hBridge;
                curTrebleBleedPf = pr->trebleBleedPf;
                curAmpOhms = pr->ampInputOhms;
                curCableCapPf = pr->cableCapPf;
                curPoleOffsetM = 1.0e-3 * pr->poleOffsetMm;
                curNeckDeadSpots = pr->neckDeadSpots;
                engine.setBuildOverrides(pr->build); // POD copy: no allocation
                reinitEngine(engineSampleRate > 0.0 ? engineSampleRate : 48000.0);
                // the real-time app always runs the modal solver; the rest has no app control yet
                engine.setFretboardRadius(pr->fretboardRadiusM > 0.0 ? pr->fretboardRadiusM : engine.instrumentFretboardRadius());
                engine.setTremoloType(static_cast<pg::TremoloType>(pr->tremolo));
                engine.setSqueakLevel(pr->squeak);
                perf.setPlayMode(static_cast<pg::PlayMode>(pr->playMode));
                perf.setPalmDistance(engine, 1.0e-3 * pr->palmDistanceMm);
                perf.setHarmonicNumber(pr->harmonicNumber);
                perf.setHarmonicOffset(1.0e-3 * pr->harmonicOffsetMm);
                perf.setSlideTime(1.0e-3 * pr->slideMs);
                perf.setPitchWheelMode(static_cast<pg::PitchWheelMode>(pr->pitchWheel));
                perf.setVibratoRate(pr->vibratoRateHz);
                perf.setStrumTriggerKey(pr->strumTriggerKey);
                gApp.playModeVis.store(pr->playMode);
                break;
            }
            case CmdType::SetFretless:
                curFretless = cmd.a != 0;
                engine.setFretless(curFretless);
                break;
            case CmdType::SetStrum:
                curStrumMs = cmd.x;
                curStrumAlt = cmd.a != 0;
                perf.setStrumSpeedMs(curStrumMs);
                perf.setStrumAlternate(curStrumAlt);
                break;
            case CmdType::SetBodyOutput:
                curBodyOut = std::clamp(cmd.a, 0, 1);
                engine.setBodyOutputMode(static_cast<pg::BodyOutputMode>(curBodyOut));
                break;
            case CmdType::SetPickup:
                curPickup = std::clamp(cmd.a, 0, 4);
                engine.setPickupSelector(static_cast<pg::ElectricPath::PickupSelector>(curPickup));
                break;
            case CmdType::SetKnobs:
                curElecVol = cmd.x;
                curElecTone = cmd.y;
                engine.setElectricKnobs(curElecVol, curElecTone);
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
                curPalmMute = std::clamp(cmd.x, 0.0, 1.0);
                perf.setPalmMute(engine, curPalmMute);
                tabPlayer.setUserPalm(curPalmMute);
                break;
            case CmdType::SetMicPreset:
                curMicPreset = std::clamp(cmd.a, 0, pg::kNumVirtualMicPresets - 1);
                engine.setVirtualMicPreset(static_cast<pg::VirtualMicPreset>(curMicPreset));
                break;
            case CmdType::SetHorizontalBridge:
                curHBridge = (cmd.a != 0);
                engine.setHorizontalBridgeCoupling(curHBridge);
                break;
            case CmdType::SetTrebleBleed:
                curTrebleBleedPf = cmd.x;
                engine.setElectricTrebleBleedPf(curTrebleBleedPf);
                break;
            case CmdType::SetAmpInput:
                curAmpOhms = cmd.x;
                engine.setElectricAmpInputOhms(curAmpOhms);
                break;
            case CmdType::SetCableCap:
                curCableCapPf = cmd.x;
                engine.setElectricCableCapPf(curCableCapPf);
                break;
            case CmdType::SetPoleOffset:
                curPoleOffsetM = cmd.x;
                engine.setElectricPoleOffsetY(curPoleOffsetM);
                break;
            case CmdType::SetNeckDeadSpots:
                curNeckDeadSpots = (cmd.a != 0);
                engine.setNeckDeadSpotsEnabled(curNeckDeadSpots);
                break;
            case CmdType::SetAction:
                curAction = cmd.x;
                engine.setActionScale(curAction);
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
                curTab = tab;
                tabPlayer.setTab(engine, nullptr);
                const std::array<int, pg::kMaxStrings> want = tab ? tab->engineTuning : std::array<int, pg::kMaxStrings>{};
                // a bass / 7 / 8-string track brings its native instrument (b), a 6-string track
                // the user's 6-string instrument
                const bool instChange = cmd.b >= 0 && cmd.b != curInstrument;
                if (instChange) curInstrument = std::clamp(cmd.b, 0, pg::kNumInstruments - 1);
                if (want != tuning || instChange) { tuning = want; reinitEngine(engineSampleRate > 0.0 ? engineSampleRate : 48000.0); }
                else perf.allNotesOff(engine);
                tabPlayer.setTab(engine, tab);
                tabPlayer.setPluckStyle(curStyle);
                tabPlayer.setPickPosition(curPickPos);
                tabPlayer.setUserPalm(curPalmMute);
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
            case CmdType::TabLoop: tabPlayer.setLoop(engine, cmd.loop, cmd.a != 0); break;
            case CmdType::TabResetTrainer: tabPlayer.resetTrainerProgress(engine, true); break;
            }
        }
    };

    while (gApp.running.load(std::memory_order_relaxed)) {
        const uint32_t activeGen = gApp.audioCtrl.generation();
        const pg::audio::AudioSettings cfg = gApp.audioCtrl.getSettings();

        pg::audio::WasapiStream stream;
        pg::audio::AudioRuntimeStatus status{};
        if (!stream.open(pEnum, cfg, status)) {
            gApp.audioCtrl.publishStatus(status);
            // Wait briefly before retrying, waking early if user changes audio settings or exits
            for (int i = 0; i < 25 && gApp.running.load(std::memory_order_relaxed) &&
                            gApp.audioCtrl.generation() == activeGen; ++i) {
                Sleep(10);
            }
            continue;
        }

        gApp.audioCtrl.publishStatus(status);

        if (std::abs(stream.sampleRate - engineSampleRate) > 1.0) {
            reinitEngine(stream.sampleRate);
            reinitTabPlayerForSampleRate(stream.sampleRate);
        }

        const UINT32 maxChunk = static_cast<UINT32>(std::clamp(cfg.bufferSizeSamples / 2, 64, 512));
        const UINT32 minAvail = static_cast<UINT32>(std::min<UINT32>(64, std::max<UINT32>(16, stream.bufferFrames / 4)));
        const DWORD sleepMs = (cfg.bufferSizeSamples <= 256) ? 1u : 2u;

        while (gApp.running.load(std::memory_order_relaxed) &&
               gApp.audioCtrl.generation() == activeGen) {
            if (gApp.audioCtrl.consumeCheckTone(seenCheckTone)) {
                testChime.trigger(stream.sampleRate);
            }

            UINT32 padding = 0;
            if (FAILED(stream.pClient->GetCurrentPadding(&padding))) {
                // Device disconnected or invalidated; break to reopen / fallback
                break;
            }
            UINT32 avail = (stream.bufferFrames > padding) ? (stream.bufferFrames - padding) : 0;
            if (avail < minAvail) {
                Sleep(sleepMs);
                continue;
            }
            UINT32 toWrite = std::min<UINT32>(avail, maxChunk);

            processCommands();

            BYTE* pData = nullptr;
            if (FAILED(stream.pRender->GetBuffer(toWrite, &pData)) || !pData) continue;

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

                if (testChime.active()) {
                    float cL = 0.0f, cR = 0.0f;
                    testChime.nextSample(cL, cR);
                    sL = std::clamp(sL + cL, -1.0f, 1.0f);
                    sR = std::clamp(sR + cR, -1.0f, 1.0f);
                }

                blkPeak = std::max(blkPeak, static_cast<double>(std::max(std::abs(sL), std::abs(sR))));

                if ((f & 1) == 0) {
                    gApp.scopeBuf[sw] = 0.5f * (sL + sR);
                    sw = (sw + 1) % AppState::kScopeN;
                }

                pg::audio::writeRoutedFrame(pData, f, stream.channels, stream.sampleFmt,
                                            cfg.channelMode, cfg.channelStart, sL, sR);
            }
            auto t1 = std::chrono::steady_clock::now();
            stream.pRender->ReleaseBuffer(toWrite, 0);

            gApp.scopeWrite.store(sw, std::memory_order_relaxed);
            double elapsedUs = std::chrono::duration<double, std::micro>(t1 - t0).count();
            double budgetUs = (static_cast<double>(toWrite) / stream.sampleRate) * 1.0e6;
            double pct = 100.0 * elapsedUs / std::max(1.0, budgetUs);
            gApp.cpuPct.store(0.85 * gApp.cpuPct.load() + 0.15 * pct, std::memory_order_relaxed);
            gApp.masterPeak.store(std::max(blkPeak, 0.85 * gApp.masterPeak.load()), std::memory_order_relaxed);

            gApp.playModeVis.store(static_cast<int>(perf.playMode()), std::memory_order_relaxed);
            {
                static auto lastVis = std::chrono::steady_clock::time_point{};
                if (t1 - lastVis >= std::chrono::milliseconds(16)) {
                    lastVis = t1;
                    pg::StringVisSnapshot& vs = gApp.vis.back();
                    engine.captureVis(vs);
                    for (int s = 0; s < vs.numStrings; ++s) vs.str[s].energy = engine.stringEnergy(s);
                    gApp.vis.publish();
                }
            }
            gApp.tabTime.store(tabPlayer.time(), std::memory_order_relaxed);
            gApp.tabPlaying.store(tabPlayer.playing(), std::memory_order_relaxed);
            gApp.tabLiveSpeed.store(tabPlayer.speed(), std::memory_order_relaxed);
            gApp.tabLoopPass.store(tabPlayer.loopPass(), std::memory_order_relaxed);
            {
                // Compensate WASAPI render-ahead buffer padding so visual playhead matches heard audio
                // without buffer-burst sawtooth jitter
                UINT32 postPad = padding + toWrite;
                UINT32 queriedPad = 0;
                if (SUCCEEDED(stream.pClient->GetCurrentPadding(&queriedPad))) postPad = queriedPad;
                const double latencySec = static_cast<double>(postPad) / stream.sampleRate;
                const double spd = tabPlayer.speed();
                const bool playing = tabPlayer.playing();
                const bool loopOn = tabPlayer.loopActive();
                const double ls = tabPlayer.effectiveLoopStart();
                const double le = tabPlayer.effectiveLoopEnd();
                double audibleTime = tabPlayer.time();
                uint32_t effGen = tabPlayer.clockGen();
                if (playing) {
                    const double back = audibleTime - latencySec * spd;
                    if (loopOn && le > ls + 0.05) {
                        if (back < ls && tabPlayer.loopTotalPasses() > 0) {
                            audibleTime = std::clamp(le + (back - ls), ls, le);
                            effGen = effGen - 1u;
                        } else {
                            audibleTime = std::clamp(back, ls, le);
                        }
                    } else {
                        audibleTime = std::max(0.0, back);
                    }
                }

                const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                gApp.tabClockSeq.fetch_add(1, std::memory_order_acq_rel);
                gApp.tabClockTime = audibleTime;
                gApp.tabClockSpeed = spd;
                gApp.tabClockNs = nowNs;
                gApp.tabClockPlaying = playing;
                gApp.tabClockGen = effGen;
                gApp.tabClockLoopOn = loopOn;
                gApp.tabClockLoopStart = ls;
                gApp.tabClockLoopEnd = le;
                gApp.tabClockSeq.fetch_add(1, std::memory_order_release);
            }
            const int nVis = engine.numCourses();
            for (int s = 0; s < pg::kMaxStrings; ++s)
                gApp.tabFrets[s].store((s < nVis && tabPlayer.playing()) ? tabPlayer.stringFret(s) : -1, std::memory_order_relaxed);
            for (int s = 0; s < pg::kMaxStrings; ++s) {
                double e = 0.0;
                if (s < nVis)
                    for (int j = 0; j < engine.courseSize(s); ++j) e += engine.stringEnergy(engine.courseString(s, j));
                gApp.stringEnergyVis[s].store(std::max(0.0, e - 1.0e-4), std::memory_order_relaxed);
            }
        }
        stream.close();
    }

    pEnum->Release();
    if (hMmcss) AvRevertMmThreadCharacteristics(hMmcss);
    CoUninitialize();
}

// ---- GUI Layout Constants ----
constexpr int kWinW = 1280;
constexpr int kWinH = 860;
constexpr int kMinWinW = 1060;
constexpr int kMinWinH = 700;
constexpr int kTopBarH = 44;

inline RECT getTopTabBtnRect(int idx) {
    static constexpr int kWidths[3] = {140, 120, 94};
    int x = 218;
    for (int i = 0; i < idx; ++i) x += kWidths[i] + 8;
    return {x, 8, x + kWidths[idx], 36};
}

inline RECT getTopStatusRect(RECT clientRc) {
    return {605, 8, clientRc.right - 12, 36};
}

inline RECT getFretRect() { return {gApp.simOffsetX + 40, kTopBarH + 158, gApp.simOffsetX + 1020, kTopBarH + 378}; }
inline RECT getInstBtnRect(int i) { return {gApp.simOffsetX + 40 + i * 99, kTopBarH + 20, gApp.simOffsetX + 40 + i * 99 + 93, kTopBarH + 54}; }
// Tool row under the scope: fretless, strum speed, strum alternate, body output, load IR
constexpr int kNumToolBtns = 5;
inline RECT getToolBtnRect(int i) { return {gApp.simOffsetX + 40 + i * 198, kTopBarH + 588, gApp.simOffsetX + 40 + i * 198 + 188, kTopBarH + 612}; }
inline RECT getPickupBtnRect(int i) { return {gApp.simOffsetX + 40 + i * 102, kTopBarH + 68, gApp.simOffsetX + 40 + i * 102 + 94, kTopBarH + 98}; }
inline RECT getPluckBtnRect(int i) { return {gApp.simOffsetX + 580 + i * 74, kTopBarH + 68, gApp.simOffsetX + 580 + i * 74 + 68, kTopBarH + 98}; }
constexpr int kNumSliders = 5;
inline RECT getSliderRect(int i) { return {gApp.simOffsetX + 40 + i * 198, kTopBarH + 114, gApp.simOffsetX + 40 + i * 198 + 186, kTopBarH + 142}; }
// Action slider: 0..1 <-> x0.5..x2.0 of the preset action, log-mapped so x1.0 sits in the middle
inline double actionToSlider(double scale) { return std::log2(scale / 0.5) / 2.0; }
inline double sliderToAction(double v) { return 0.5 * std::exp2(2.0 * v); }
inline RECT getChordBtnRect(int i) { return {gApp.simOffsetX + 40 + i * 124, kTopBarH + 392, gApp.simOffsetX + 40 + i * 124 + 114, kTopBarH + 432}; }
inline RECT getPhysBtnRect(int i) { return {gApp.simOffsetX + 40 + i * 198, kTopBarH + 442, gApp.simOffsetX + 40 + i * 198 + 188, kTopBarH + 470}; }
inline RECT getScopeRect() { return {gApp.simOffsetX + 40, kTopBarH + 480, gApp.simOffsetX + 1020, kTopBarH + 584}; }
inline RECT getSimTabBannerRect() { return {gApp.simOffsetX + 40, kTopBarH + 616, gApp.simOffsetX + 1020, kTopBarH + 648}; }

double getSmoothTabTime() {
    double t = 0.0, spd = 1.0, ls = 0.0, le = 0.0;
    int64_t ns = 0;
    bool playing = false, loopOn = false;
    uint32_t gen = 0;
    for (int tries = 0; tries < 8; ++tries) {
        const uint32_t s1 = gApp.tabClockSeq.load(std::memory_order_acquire);
        if (s1 & 1u) continue;
        t = gApp.tabClockTime;
        spd = gApp.tabClockSpeed;
        ns = gApp.tabClockNs;
        playing = gApp.tabClockPlaying;
        gen = gApp.tabClockGen;
        loopOn = gApp.tabClockLoopOn;
        ls = gApp.tabClockLoopStart;
        le = gApp.tabClockLoopEnd;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (gApp.tabClockSeq.load(std::memory_order_relaxed) == s1) break;
    }
    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    double target = t;
    if (playing && ns > 0) {
        const double dt = std::clamp((nowNs - ns) * 1e-9, 0.0, 0.045);
        target = t + dt * spd;
        if (loopOn && le > ls + 0.05) target = std::clamp(target, ls, le);
    }

    if (!playing || !gApp.smoothTabValid || gen != gApp.smoothTabGen || std::abs(target - gApp.smoothTabTime) > 0.09) {
        gApp.smoothTabTime = target;
        gApp.smoothTabGen = gen;
        gApp.smoothTabValid = true;
    } else {
        const double frameDt = (gApp.smoothLastFrameNs > 0)
            ? std::clamp((nowNs - gApp.smoothLastFrameNs) * 1e-9, 0.0, 0.05)
            : (1.0 / 60.0);
        const double step = frameDt * spd;
        const double pred = gApp.smoothTabTime + step;
        const double err = target - pred;
        const double corr = std::clamp(err * std::min(1.0, frameDt * 10.0), -0.35 * step, 0.50 * step);
        gApp.smoothTabTime = pred + corr;
        if (loopOn && le > ls + 0.05) gApp.smoothTabTime = std::clamp(gApp.smoothTabTime, ls, le);
    }
    gApp.smoothLastFrameNs = nowNs;
    return gApp.smoothTabTime;
}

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

inline bool isElecIdx(int i) { return pg::isElectricInstrument(static_cast<pg::InstrumentType>(i)); }
inline int coursesOfIdx(int i) { return pg::instrumentNumCoursesHint(static_cast<pg::InstrumentType>(i)); }
// Standard open notes per course of an instrument (fretboard labels)
std::array<int, pg::kMaxStrings> standardTuningOf(int i) {
    const pg::StringLayout lay = pg::makeStringLayout(static_cast<pg::InstrumentType>(i));
    std::array<int, pg::kMaxStrings> t{};
    for (int c = 0; c < lay.numCourses; ++c) t[c] = lay.strings[lay.course[c][0]].midiNoteOpen;
    return t;
}
// UI side of an instrument change (the engine follows via SetInstrument or TabLoad)
void setUiInstrument(int i) {
    gApp.instrumentIdx = i;
    if (coursesOfIdx(i) == 6) gApp.lastSixIdx = i;
    gApp.numCourses = coursesOfIdx(i);
    gApp.engineTuning = (gApp.tab && gApp.tab->engineCourses == gApp.numCourses) ? gApp.tab->engineTuning : standardTuningOf(i);
    gApp.displayFrets.fill(0);
}
void selectInstrument(int i) {
    setUiInstrument(std::clamp(i, 0, pg::kNumInstruments - 1));
    gApp.preset.build = pg::BuildOverrides{};
    gApp.preset.tuning.fill(0);
    AudioCmd c{CmdType::SetInstrument, gApp.instrumentIdx, 0, 0, 0, {}};
    gApp.queue.push(c);
}
// Chord-pad shape shown on the fretboard (6-course instruments only; others are re-voiced)
void showChordShape(const std::array<int, 6>& frets) {
    gApp.displayFrets.fill(0);
    if (gApp.numCourses == 6) for (int s = 0; s < 6; ++s) gApp.displayFrets[s] = frets[s];
}
constexpr double kStrumSpeeds[4] = {12.0, 22.0, 35.0, 60.0};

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
    // native bass / 7 / 8-string tracks need their instrument; 6-string tracks the user's guitar
    int inst = gApp.instrumentIdx;
    if (tab->nativeInstrument != pg::InstrumentType::Count) inst = static_cast<int>(tab->nativeInstrument);
    else if (coursesOfIdx(inst) != 6) inst = gApp.lastSixIdx;
    c.b = inst;
    if (gApp.tab) gApp.retiredTabs.push_back(std::move(gApp.tab));
    gApp.tab = std::move(tab);
    setUiInstrument(inst);
    gApp.engineTuning = gApp.tab->engineTuning;
    std::wstring name = widen(gApp.tab->trackName, gApp.tab->legacyEncoding);
    if (name.empty()) name = L"Track " + std::to_wstring(track + 1);
    gApp.trackW = std::to_wstring(gApp.trackSel + 1) + L"/" + std::to_wstring(gApp.playable.size()) + L"  " + name +
                  L"  (" + widen(gApp.tab->tuningText, false) +
                  (gApp.song->tracks[static_cast<size_t>(track)].capo ? L", capo " + std::to_wstring(gApp.song->tracks[static_cast<size_t>(track)].capo) : L"") + L")";
    gApp.tabTime.store(c.x);
    gApp.smoothTabTime = c.x;
    gApp.smoothTabValid = false;
    gApp.tabView.onTabChanged();
    pushCmd(c);
    if (gApp.tabView.loopCfg.enabled || gApp.tabView.hasSelection) {
        AudioCmd lc{};
        lc.type = CmdType::TabLoop;
        lc.loop = gApp.tabView.buildLoopSettings(gApp.tab.get());
        lc.a = 0;
        pushCmd(lc);
    }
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
    gApp.tabView.onSongChanged(gApp.song.get(), gApp.playable);
    sendSelectedTrack(false, 0.0);
    gApp.activeTab = 1; // Switch directly to Tab Player tab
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

// Side profile of the most active string (vertical polarization, nut to saddle): the string
// against the fret crowns / board, the stopping position and the saddle. Vertical scale is
// exaggerated (stated in the panel) so a few mm of action stay visible over 65 cm of string.
void drawSideProfile(HDC hdc, const RECT& r, const pg::StringVisSnapshot& vis) {
    int best = 0;
    for (int s = 1; s < vis.numStrings; ++s) if (vis.str[s].energy > vis.str[best].energy) best = s;
    const pg::StringVisSnapshot::Str& st = vis.str[best];
    const double L = st.L;
    const pg::StringParams geo = st.geometry();
    const int x0 = r.left + 12, x1 = r.right - 12;
    const int yTop = r.top + 26, yBot = r.bottom - 22;
    constexpr int kN = 360;
    double yS[kN + 1], yB[kN + 1];
    double lo = 0.0, hi = 0.0;
    for (int i = 0; i <= kN; ++i) {
        const double x = L * i / kN;
        yS[i] = st.displacement(0, x);
        yB[i] = geo.barrierHeight(x);
        lo = std::min({lo, yS[i], yB[i]});
        hi = std::max(hi, yS[i]);
    }
    lo = std::min(lo, -1.0e-3);
    hi = std::max(hi, 0.5e-3);
    const double span = (hi - lo) * 1.1;
    const double pxPerM = (yBot - yTop) / span;
    auto toY = [&](double v) { return yTop + static_cast<int>(std::lround((hi + 0.05 * span - v) * pxPerM)); };
    auto toX = [&](int i) { return x0 + (x1 - x0) * i / kN; };

    // board + crowns
    HPEN bPen = CreatePen(PS_SOLID, 2, geo.fretless ? RGB(150, 120, 90) : RGB(185, 188, 196));
    SelectObject(hdc, bPen);
    for (int i = 0; i <= kN; ++i) {
        if (i == 0) MoveToEx(hdc, toX(i), toY(yB[i]), nullptr);
        else LineTo(hdc, toX(i), toY(yB[i]));
    }
    DeleteObject(bPen);
    // rest line of the open string
    HPEN rPen = CreatePen(PS_DOT, 1, RGB(70, 78, 92));
    SelectObject(hdc, rPen);
    MoveToEx(hdc, x0, toY(0.0), nullptr);
    LineTo(hdc, x1, toY(0.0));
    DeleteObject(rPen);
    // stopping position
    if (st.speakingFret > 0) {
        const int fx = x0 + static_cast<int>((x1 - x0) * geo.padPosition(st.speakingFret) / L);
        HBRUSH fBr = CreateSolidBrush(RGB(65, 185, 255));
        SelectObject(hdc, fBr);
        Ellipse(hdc, fx - 5, toY(0.0) - 14, fx + 5, toY(0.0) - 4);
        DeleteObject(fBr);
    }
    // the string
    HPEN sPen = CreatePen(PS_SOLID, 2, RGB(255, 210, 110));
    SelectObject(hdc, sPen);
    for (int i = 0; i <= kN; ++i) {
        if (i == 0) MoveToEx(hdc, toX(i), toY(yS[i]), nullptr);
        else LineTo(hdc, toX(i), toY(yS[i]));
    }
    DeleteObject(sPen);

    char lbl[160];
    const double exag = pxPerM / ((x1 - x0) / L);
    std::snprintf(lbl, sizeof(lbl), "Side profile: string %d, vertical polarization, nut -> saddle  (vertical x%.0f)%s",
                  best + 1, exag, st.modal ? "  [first 24 modes]" : "");
    SetTextColor(hdc, RGB(200, 206, 220));
    TextOutA(hdc, r.right - 520, r.top + 6, lbl, static_cast<int>(std::strlen(lbl)));
}

// ---- JSON presets (roadmap 2.4) ----------------------------------------------------------
std::string narrowUtf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(std::max(0, n)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

template <size_t N>
int nearestIdx(const double (&vals)[N], double v) {
    int best = 0;
    for (size_t i = 1; i < N; ++i) if (std::abs(vals[i] - v) < std::abs(vals[best] - v)) best = static_cast<int>(i);
    return best;
}

// Current app settings as a preset (fields the app has no control for keep the last preset's)
pg::GuitarPreset currentPreset() {
    pg::GuitarPreset p = gApp.preset;
    p.instrument = static_cast<pg::InstrumentType>(gApp.instrumentIdx);
    p.solver = pg::StringSolverType::ModalSav;
    p.fretless = gApp.fretless;
    p.bodyOutput = gApp.bodyIrMode ? 1 : 0;
    p.irPath = gApp.engine->bodyIrSlot().path();
    p.actionScale = gApp.actionScale;
    p.hBridge = gApp.hBridgeOn;
    p.micPreset = gApp.micPresetIdx;
    p.neckDeadSpots = gApp.neckDeadSpotsOn;
    p.pickupSelector = gApp.pickupIdx;
    p.elecVolume = gApp.elecVol;
    p.elecTone = gApp.elecTone;
    static constexpr double kBleed[4] = {0.0, 470.0, 680.0, 1000.0};
    static constexpr double kCab[4] = {250.0, 450.0, 750.0, 1000.0};
    static constexpr double kOff[4] = {0.0, 0.5, 1.0, 1.5};
    p.trebleBleedPf = kBleed[gApp.trebleBleedIdx];
    p.ampInputOhms = gApp.ampLoInput ? 68.0e3 : 1.0e6;
    p.cableCapPf = kCab[gApp.cableCapIdx];
    p.poleOffsetMm = kOff[gApp.poleOffsetIdx];
    p.pluckStyle = gApp.pluckStyleIdx;
    p.pickPosition = gApp.pickPos;
    p.palmMute = gApp.palmMute;
    p.playMode = gApp.playModeVis.load();
    p.strumMs = kStrumSpeeds[gApp.strumSpeedIdx];
    p.strumAlternate = gApp.strumAlt;
    return p;
}

void applyPresetUi(HWND hwnd, const pg::GuitarPreset& pr) {
    gApp.preset = pr;
    setUiInstrument(static_cast<int>(pr.instrument));
    gApp.engineTuning = standardTuningOf(gApp.instrumentIdx);
    for (int c = 0; c < gApp.numCourses; ++c) if (pr.tuning[c] > 0) gApp.engineTuning[c] = pr.tuning[c];
    gApp.fretless = pr.fretless;
    gApp.bodyIrMode = pr.bodyOutput != 0;
    gApp.actionScale = pr.actionScale;
    gApp.hBridgeOn = pr.hBridge;
    gApp.micPresetIdx = pr.micPreset;
    gApp.neckDeadSpotsOn = pr.neckDeadSpots;
    gApp.pickupIdx = pr.pickupSelector;
    gApp.elecVol = pr.elecVolume;
    gApp.elecTone = pr.elecTone;
    static constexpr double kBleed[4] = {0.0, 470.0, 680.0, 1000.0};
    static constexpr double kCab[4] = {250.0, 450.0, 750.0, 1000.0};
    static constexpr double kOff[4] = {0.0, 0.5, 1.0, 1.5};
    gApp.trebleBleedIdx = nearestIdx(kBleed, pr.trebleBleedPf);
    gApp.ampLoInput = pr.ampInputOhms < 200.0e3;
    gApp.cableCapIdx = nearestIdx(kCab, pr.cableCapPf);
    gApp.poleOffsetIdx = nearestIdx(kOff, std::abs(pr.poleOffsetMm));
    gApp.pluckStyleIdx = pr.pluckStyle;
    gApp.pickPos = pr.pickPosition;
    gApp.palmMute = pr.palmMute;
    gApp.strumSpeedIdx = nearestIdx(kStrumSpeeds, pr.strumMs);
    gApp.strumAlt = pr.strumAlternate;
    // the IR is decoded here on the UI thread (the audio thread only swaps a pointer)
    pg::BodyIrSlot& slot = gApp.engine->bodyIrSlot();
    if (pr.irPath.empty()) slot.clear();
    else {
        double rate = gApp.audioRate.load();
        if (rate <= 0.0) rate = 48000.0;
        std::string err;
        if (slot.loadWav(pr.irPath, rate, {}, &err)) gApp.irPreparedRate = rate;
        else {
            slot.clear();
            MessageBoxA(hwnd, ("The preset's body IR could not be loaded:\n" + err).c_str(), "Preset", MB_OK | MB_ICONWARNING);
        }
    }
    gApp.sentPresets.push_back(std::make_unique<pg::GuitarPreset>(pr));
    AudioCmd c{};
    c.type = CmdType::ApplyPreset;
    c.ptr = gApp.sentPresets.back().get();
    pushCmd(c);
    InvalidateRect(hwnd, nullptr, FALSE);
}

bool loadPresetPath(HWND hwnd, const wchar_t* path) {
    pg::GuitarPreset pr;
    std::string err;
    if (!pg::loadPresetFile(narrowUtf8(path), pr, &err)) {
        MessageBoxA(hwnd, ("Could not load the preset:\n" + err).c_str(), "Preset", MB_OK | MB_ICONWARNING);
        return false;
    }
    applyPresetUi(hwnd, pr);
    return true;
}

void openPresetDialog(HWND hwnd, bool save) {
    wchar_t file[MAX_PATH * 4] = L"";
    if (save) wcscpy_s(file, L"MyGuitar.json");
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"PhysicalGuitar presets (*.json)\0*.json\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file));
    ofn.lpstrDefExt = L"json";
    if (save) {
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER;
        if (!GetSaveFileNameW(&ofn)) return;
        pg::GuitarPreset p = currentPreset();
        std::string err;
        if (!pg::savePresetFile(narrowUtf8(file), p, &err))
            MessageBoxA(hwnd, ("Could not save the preset:\n" + err).c_str(), "Preset", MB_OK | MB_ICONWARNING);
        else gApp.preset = p;
    } else {
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
        if (GetOpenFileNameW(&ofn)) loadPresetPath(hwnd, file);
    }
}

// Load a mic/piezo transfer-filter IR (designed with physguitar_irtool) into the engine's
// lock-free IR slot: decoded and prepared here on the UI thread, picked up by the audio thread
void openBodyIrDialog(HWND hwnd) {
    wchar_t file[MAX_PATH * 4] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Impulse responses (*.wav)\0*.wav\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) return;
    const int n = WideCharToMultiByte(CP_UTF8, 0, file, -1, nullptr, 0, nullptr, nullptr);
    std::string path(static_cast<size_t>(std::max(0, n)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, file, -1, path.data(), n, nullptr, nullptr);
    if (!path.empty() && path.back() == '\0') path.pop_back();
    double rate = gApp.audioRate.load();
    if (rate <= 0.0) rate = 48000.0;
    std::string err;
    if (!gApp.engine->bodyIrSlot().loadWav(path, rate, {}, &err)) {
        MessageBoxA(hwnd, ("Could not load the IR:\n" + err).c_str(), "Body IR", MB_OK | MB_ICONWARNING);
        return;
    }
    gApp.irPreparedRate = rate;
    gApp.bodyIrMode = true;
    AudioCmd c{CmdType::SetBodyOutput, 1, 0, 0, 0, {}};
    gApp.queue.push(c);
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
    const double target = (gApp.tabView.loopCfg.enabled && gApp.tabView.loopCfg.endSec > gApp.tabView.loopCfg.startSec + 0.05)
                          ? gApp.tabView.loopCfg.startSec : 0.0;
    gApp.tabTime.store(target);
    gApp.smoothTabTime = target;
    gApp.smoothTabValid = false;
    if (gApp.tabView.loopCfg.progressive) {
        gApp.tabLiveSpeed.store(gApp.tabView.loopCfg.startSpeed);
        gApp.tabLoopPass.store(0);
    }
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
void tabSetSpeed(double speed) {
    gApp.tabSpeed = std::clamp(speed, 0.25, 1.50);
    gApp.tabView.fixedSpeed = gApp.tabSpeed;
    gApp.tabView.loopCfg.progressive = false;
    gApp.tabLiveSpeed.store(gApp.tabSpeed);
    {
        AudioCmd lc{};
        lc.type = CmdType::TabLoop;
        lc.loop = gApp.tabView.buildLoopSettings(gApp.tab.get());
        lc.a = 0;
        pushCmd(lc);
    }
    AudioCmd c{};
    c.type = CmdType::TabSpeed;
    c.x = gApp.tabSpeed;
    pushCmd(c);
}
void tabSetLoop(const pg::tab::LoopSettings& loop, bool resetProgress) {
    AudioCmd c{};
    c.type = CmdType::TabLoop;
    c.loop = loop;
    c.a = resetProgress ? 1 : 0;
    if (loop.progressive && resetProgress) {
        gApp.tabLiveSpeed.store(loop.startSpeed);
        gApp.tabLoopPass.store(0);
    }
    if (loop.enabled && loop.endSec > loop.startSec + 0.05 && resetProgress) {
        gApp.tabTime.store(loop.startSec);
        gApp.smoothTabTime = loop.startSec;
        gApp.smoothTabValid = false;
    }
    pushCmd(c);
}
void tabResetTrainer() {
    AudioCmd c{};
    c.type = CmdType::TabResetTrainer;
    if (gApp.tabView.loopCfg.progressive) {
        gApp.tabLiveSpeed.store(gApp.tabView.loopCfg.startSpeed);
        gApp.tabLoopPass.store(0);
    }
    if (gApp.tabView.loopCfg.enabled && gApp.tabView.loopCfg.endSec > gApp.tabView.loopCfg.startSec + 0.05) {
        gApp.tabTime.store(gApp.tabView.loopCfg.startSec);
        gApp.smoothTabTime = gApp.tabView.loopCfg.startSec;
        gApp.smoothTabValid = false;
    }
    pushCmd(c);
}

void tabSelectPlayable(int idx, int seekMasterBar = -1) {
    if (!gApp.song || gApp.playable.empty()) return;
    gApp.trackSel = std::clamp(idx, 0, static_cast<int>(gApp.playable.size()) - 1);
    const bool wasPlaying = gApp.tabPlaying.load();
    double startT = gApp.tabTime.load();
    sendSelectedTrack(false, startT);
    if (seekMasterBar >= 0 && gApp.tab) {
        startT = pg::ui::TabView::timeForMasterBar(gApp.tab.get(), seekMasterBar);
        tabSeek(startT);
    }
    if (wasPlaying) tabTogglePlay();
}

void closeMidiInput() {
    if (gApp.hMidiIn) {
        midiInStop(gApp.hMidiIn);
        midiInClose(gApp.hMidiIn);
        gApp.hMidiIn = nullptr;
    }
    gApp.midiDeviceName = "No MIDI device";
    gApp.midiDeviceNameW.clear();
}

void initMidiFromSavedSetting(const std::wstring& savedMidiName) {
    closeMidiInput();
    if (savedMidiName == L"__NONE__") return;
    const UINT n = midiInGetNumDevs();
    if (n == 0) return;
    int pickIdx = -1;
    if (!savedMidiName.empty()) {
        for (UINT i = 0; i < n; ++i) {
            MIDIINCAPSW caps{};
            if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR && savedMidiName == caps.szPname) {
                pickIdx = static_cast<int>(i);
                break;
            }
        }
    } else {
        pickIdx = 0; // default behavior: auto-open first MIDI device
    }
    if (pickIdx >= 0) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(static_cast<UINT>(pickIdx), &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            if (midiInOpen(&gApp.hMidiIn, static_cast<UINT>(pickIdx),
                           reinterpret_cast<DWORD_PTR>(midiInProc), 0, CALLBACK_FUNCTION) == MMSYSERR_NOERROR) {
                midiInStart(gApp.hMidiIn);
                gApp.midiDeviceNameW = caps.szPname;
                gApp.midiDeviceName = pg::audio::toUtf8(gApp.midiDeviceNameW);
            }
        }
    }
}

void applyAudioSettingsAction(const pg::ui::AudioSettingsAction& act) {
    switch (act.kind) {
    case pg::ui::AudioSettingsActionKind::None:
        break;
    case pg::ui::AudioSettingsActionKind::ApplyAudioSettings:
        gApp.audioCtrl.applySettings(act.settings, true);
        break;
    case pg::ui::AudioSettingsActionKind::TriggerCheckTone:
        gApp.audioCtrl.triggerCheckTone();
        break;
    case pg::ui::AudioSettingsActionKind::SelectMidiDevice: {
        closeMidiInput();
        if (act.midiIndex >= 0 && static_cast<UINT>(act.midiIndex) < midiInGetNumDevs()) {
            MIDIINCAPSW caps{};
            if (midiInGetDevCapsW(static_cast<UINT>(act.midiIndex), &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
                if (midiInOpen(&gApp.hMidiIn, static_cast<UINT>(act.midiIndex),
                               reinterpret_cast<DWORD_PTR>(midiInProc), 0, CALLBACK_FUNCTION) == MMSYSERR_NOERROR) {
                    midiInStart(gApp.hMidiIn);
                    gApp.midiDeviceNameW = caps.szPname;
                    gApp.midiDeviceName = pg::audio::toUtf8(gApp.midiDeviceNameW);
                }
            }
        }
        auto s = gApp.audioView.settings();
        s.midiDeviceName = act.midiName;
        pg::audio::saveAudioSettings(s);
        break;
    }
    case pg::ui::AudioSettingsActionKind::RefreshDevices:
        gApp.audioView.refreshDevices(gApp.audioCtrl.getSettings(), gApp.midiDeviceNameW);
        break;
    }
}

void applyTabViewAction(HWND hwnd, const pg::ui::TabViewAction& act) {
    switch (act.kind) {
    case pg::ui::TabViewActionKind::None: break;
    case pg::ui::TabViewActionKind::OpenDialog: openTabDialog(hwnd); break;
    case pg::ui::TabViewActionKind::TogglePlay: tabTogglePlay(); break;
    case pg::ui::TabViewActionKind::Stop: tabStop(); break;
    case pg::ui::TabViewActionKind::SeekTime: tabSeek(act.value); break;
    case pg::ui::TabViewActionKind::SelectPlayableTrack: tabSelectPlayable(act.index); break;
    case pg::ui::TabViewActionKind::SelectTrackAndSeekMaster: tabSelectPlayable(act.index, act.masterBar); break;
    case pg::ui::TabViewActionKind::SetSpeed: tabSetSpeed(act.value); break;
    case pg::ui::TabViewActionKind::SetLoop: tabSetLoop(act.loop, act.resetProgress); break;
    case pg::ui::TabViewActionKind::ResetTrainer: tabResetTrainer(); break;
    }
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

    void ensureFonts() {
        if (!fontTitle) {
            fontTitle = CreateFontA(20, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
            fontUi    = CreateFontA(15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
            fontSmall = CreateFontA(13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
            fontTab   = CreateFontA(15, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");
            fontTiny  = CreateFontA(12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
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

void paintTopNavBar(HDC hdc, RECT rc, HFONT fontTitle, HFONT fontUi, HFONT fontSmall) {
    RECT rBar = {0, 0, rc.right, kTopBarH};
    HBRUSH barBg = CreateSolidBrush(RGB(26, 29, 36));
    FillRect(hdc, &rBar, barBg);
    DeleteObject(barBg);

    HPEN sep = CreatePen(PS_SOLID, 1, RGB(50, 55, 68));
    HGDIOBJ oldP = SelectObject(hdc, sep);
    MoveToEx(hdc, 0, kTopBarH - 1, nullptr);
    LineTo(hdc, rc.right, kTopBarH - 1);
    SelectObject(hdc, oldP);
    DeleteObject(sep);

    SelectObject(hdc, fontTitle);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(238, 240, 248));
    TextOutA(hdc, 18, 12, "PhysicalGuitar", 14);

    // Navigation Tabs
    static const char* kTabLabels[3] = {"Guitar Simulator", "Tab Player", "Audio"};
    SelectObject(hdc, fontUi);
    for (int i = 0; i < 3; ++i) {
        const bool sel = (gApp.activeTab == i);
        RECT tr = getTopTabBtnRect(i);
        drawRoundedRect(hdc, tr,
                        sel ? RGB(45, 118, 210) : RGB(34, 38, 46),
                        sel ? RGB(100, 175, 255) : RGB(58, 64, 78), 6);
        drawTextCentered(hdc, tr, kTabLabels[i], sel ? RGB(255, 255, 255) : RGB(178, 185, 200));
        // Live playing indicator dot on Tab Player tab
        if (i == 1 && gApp.tabPlaying.load(std::memory_order_relaxed)) {
            HBRUSH dot = CreateSolidBrush(RGB(86, 232, 152));
            HGDIOBJ oldB = SelectObject(hdc, dot);
            Ellipse(hdc, tr.right - 16, tr.top + 10, tr.right - 8, tr.top + 18);
            SelectObject(hdc, oldB);
            DeleteObject(dot);
        }
    }

    // Right status telemetry (click to open Audio settings)
    const auto audioSt = gApp.audioCtrl.getStatus();
    std::wstring devShort = audioSt.activeDeviceName.empty() ? L"No Audio" : audioSt.activeDeviceName;
    if (devShort.size() > 30) devShort = devShort.substr(0, 27) + L"...";
    wchar_t statusW[256];
    std::swprintf(statusW, 256, L"Out: %ls (%d kHz)  |  CPU: %.1f%%  |  MIDI: %ls",
                  devShort.c_str(),
                  audioSt.sampleRate / 1000,
                  gApp.cpuPct.load(),
                  pg::audio::fromUtf8(gApp.midiDeviceName).c_str());
    SelectObject(hdc, fontSmall);
    RECT rStat = getTopStatusRect(rc);
    drawTextW(hdc, rStat, statusW,
              audioSt.active ? RGB(140, 195, 255) : RGB(240, 130, 130),
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

void paintUI(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdcWin = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    gUi.ensureFonts();
    HDC hdc = gUi.ensureBackbuffer(hdcWin, rc.right, rc.bottom);
    if (!hdc) { EndPaint(hwnd, &ps); return; }

    gApp.simOffsetX = std::max(0, static_cast<int>(rc.right - 1060) / 2);

    HFONT fontTitle = gUi.fontTitle;
    HFONT fontUi    = gUi.fontUi;
    HFONT fontSmall = gUi.fontSmall;

    // Dark studio background
    HBRUSH bg = CreateSolidBrush(RGB(20, 22, 27));
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);

    paintTopNavBar(hdc, rc, fontTitle, fontUi, fontSmall);

    if (gApp.activeTab == 2) {
        RECT audioArea = {0, kTopBarH, rc.right, rc.bottom};
        gApp.audioView.paint(hdc, audioArea, fontTitle, fontUi, fontSmall,
                             gApp.audioCtrl.getStatus(),
                             gApp.masterPeak.load(std::memory_order_relaxed));
        BitBlt(hdcWin, 0, 0, rc.right, rc.bottom, hdc, 0, 0, SRCCOPY);
        EndPaint(hwnd, &ps);
        return;
    }

    if (gApp.activeTab == 1) {
        RECT tabArea = {0, kTopBarH, rc.right, rc.bottom};
        gApp.tabView.paint(hdc, tabArea,
                           gApp.song.get(),
                           gApp.tab.get(),
                           gApp.titleW,
                           gApp.artistW,
                           gApp.fileName,
                           getSmoothTabTime(),
                           gApp.tabPlaying.load(std::memory_order_relaxed),
                           gApp.tabLiveSpeed.load(std::memory_order_relaxed),
                           gApp.tabLoopPass.load(std::memory_order_relaxed),
                           gApp.masterPeak.load(std::memory_order_relaxed));
        BitBlt(hdcWin, 0, 0, rc.right, rc.bottom, hdc, 0, 0, SRCCOPY);
        EndPaint(hwnd, &ps);
        return;
    }

    // ---- Tab 0: Guitar Simulator ----
    // 1. Instrument Preset Buttons
    static const char* kInstNames[pg::kNumInstruments] = {
        "1 Spruce", "2 Cedar", "3 Dread", "4 Strat", "5 LP PAF",
        "6 Bass 4", "7 Bass 5", "8 7-String", "9 8-String", "0 12-String"
    };
    SelectObject(hdc, fontSmall);
    for (int i = 0; i < pg::kNumInstruments; ++i) {
        bool sel = (gApp.instrumentIdx == i);
        drawRoundedRect(hdc, getInstBtnRect(i),
                        sel ? RGB(45, 118, 210) : RGB(34, 38, 46),
                        sel ? RGB(100, 175, 255) : RGB(62, 68, 80));
        drawTextCentered(hdc, getInstBtnRect(i), kInstNames[i], sel ? RGB(255, 255, 255) : RGB(195, 202, 214));
    }

    // 2. Context-aware Left Selector: Pickup Selector (Electric) or 3D Virtual Mic Presets (Acoustic)
    static const char* kPuNames[5] = {"Bridge", "Br+Mid", "Middle", "Mid+Nk", "Neck"};
    SelectObject(hdc, fontSmall);
    const bool isElec = isElecIdx(gApp.instrumentIdx);
    for (int i = 0; i < 5; ++i) {
        if (isElec) {
            bool sel = (gApp.pickupIdx == i);
            drawRoundedRect(hdc, getPickupBtnRect(i),
                            sel ? RGB(200, 120, 35) : RGB(30, 33, 40),
                            sel ? RGB(250, 180, 90) : RGB(52, 56, 66));
            drawTextCentered(hdc, getPickupBtnRect(i), kPuNames[i],
                             sel ? RGB(255, 255, 255) : RGB(190, 195, 205));
        } else {
            bool sel = (gApp.micPresetIdx == i);
            drawRoundedRect(hdc, getPickupBtnRect(i),
                            sel ? RGB(36, 130, 165) : RGB(30, 33, 40),
                            sel ? RGB(105, 205, 240) : RGB(52, 56, 66));
            drawTextCentered(hdc, getPickupBtnRect(i),
                             pg::virtualMicPresetName(static_cast<pg::VirtualMicPreset>(i)),
                             sel ? RGB(255, 255, 255) : RGB(185, 198, 210));
        }
    }

    static const char* kPluckNames[6] = {"Stiff", "Medium", "Nail", "Flesh", "Slap", "Pop"};
    for (int i = 0; i < 6; ++i) {
        bool sel = (gApp.pluckStyleIdx == i);
        drawRoundedRect(hdc, getPluckBtnRect(i),
                        sel ? RGB(48, 145, 105) : RGB(30, 33, 40),
                        sel ? RGB(95, 215, 160) : RGB(52, 56, 66));
        drawTextCentered(hdc, getPluckBtnRect(i), kPluckNames[i], sel ? RGB(255, 255, 255) : RGB(190, 195, 205));
    }

    // 3. Continuous Sliders (Electric Vol, Electric Tone, Pick Position, Palm Mute, Action)
    const char* sNames[kNumSliders] = {"Electric Vol", "Electric Tone", "Pick Position", "Palm Mute", "Action"};
    double sVals[kNumSliders] = {gApp.elecVol, gApp.elecTone, (gApp.pickPos - 0.15) / 0.80, gApp.palmMute,
                                 actionToSlider(gApp.actionScale)};
    for (int i = 0; i < kNumSliders; ++i) {
        RECT sr = getSliderRect(i);
        drawRoundedRect(hdc, sr, RGB(28, 31, 38), RGB(58, 63, 74), 4);
        RECT fillR = sr;
        fillR.left += 2; fillR.top += 2; fillR.bottom -= 2;
        fillR.right = fillR.left + static_cast<int>((sr.right - sr.left - 4) * std::clamp(sVals[i], 0.0, 1.0));
        drawRoundedRect(hdc, fillR, (i < 2) ? RGB(175, 105, 35) : RGB(50, 125, 195), RGB(80, 140, 210), 3);
        char lbl[64];
        if (i == 4) std::snprintf(lbl, sizeof(lbl), "%s: x%.2f", sNames[i], gApp.actionScale);
        else std::snprintf(lbl, sizeof(lbl), "%s: %.0f%%", sNames[i], sVals[i] * 100.0);
        drawTextCentered(hdc, sr, lbl, RGB(240, 242, 248));
    }

    // 4. Interactive 6-String x 15-Fret Visual Fretboard
    const RECT fretRect = getFretRect();
    COLORREF woodCol = (gApp.instrumentIdx == 3 || gApp.instrumentIdx == 5 || gApp.instrumentIdx == 6) ? RGB(175, 140, 95) : RGB(52, 34, 24);
    drawRoundedRect(hdc, fretRect, woodCol, RGB(120, 95, 70), 8);

    const int numFretsVis = 15;
    const int nutX = fretRect.left + 44;
    const int boardW = fretRect.right - nutX - 18;
    auto fretX = [&](int f) {
        if (f <= 0) return nutX;
        double frac = (1.0 - std::pow(2.0, -static_cast<double>(f) / 12.0)) /
                      (1.0 - std::pow(2.0, -static_cast<double>(numFretsVis) / 12.0));
        return nutX + static_cast<int>(frac * boardW);
    };

    // Nut & Fret wires + inlays
    HPEN nutPen = CreatePen(PS_SOLID, 5, RGB(235, 228, 210));
    SelectObject(hdc, nutPen);
    MoveToEx(hdc, nutX, fretRect.top + 4, nullptr);
    LineTo(hdc, nutX, fretRect.bottom - 4);
    DeleteObject(nutPen);

    // fretless: only faint position lines on the board
    HPEN fretPen = gApp.fretless ? CreatePen(PS_DOT, 1, RGB(150, 130, 105)) : CreatePen(PS_SOLID, 2, RGB(195, 198, 205));
    SelectObject(hdc, fretPen);
    for (int f = 1; f <= numFretsVis; ++f) {
        int x = fretX(f);
        MoveToEx(hdc, x, fretRect.top + 4, nullptr);
        LineTo(hdc, x, fretRect.bottom - 4);
        // Fret inlay dots at 3, 5, 7, 9, 12, 15
        if (f == 3 || f == 5 || f == 7 || f == 9 || f == 12 || f == 15) {
            int cx = (fretX(f - 1) + x) / 2;
            int cy = (fretRect.top + fretRect.bottom) / 2;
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

    // Draw the courses (highest at top, lowest at bottom like tab)
    const bool tabFrets = gApp.tabPlaying.load(std::memory_order_relaxed);
    const int nC = std::clamp(gApp.numCourses, 1, pg::kMaxStrings);
    const double rowGap = (nC > 1) ? 175.0 / (nC - 1) : 0.0;
    gApp.vis.acquire();
    const pg::StringVisSnapshot& vis = gApp.vis.front();
    const bool visOk = vis.frame > 0 && vis.numCourses == nC;
    const double boardFrac = 1.0 - std::pow(2.0, -static_cast<double>(numFretsVis) / 12.0);
    for (int s = 0; s < nC; ++s) {
        int visualRow = nC - 1 - s;
        int y = fretRect.top + 22 + static_cast<int>(std::lround(visualRow * rowGap));
        double e = gApp.stringEnergyVis[s].load(std::memory_order_relaxed);
        if (!std::isfinite(e) || e < 0.0) e = 0.0;
        int glow = static_cast<int>(std::clamp(std::sqrt(e * 4000.0) * 180.0, 0.0, 180.0));
        COLORREF strCol = RGB(std::min(255, 180 + glow), std::min(255, 175 + glow / 2), std::max(70, 150 - glow / 2));
        int thick = std::max(1, 4 - (s * 6 / nC) / 2 + (coursesOfIdx(gApp.instrumentIdx) < 6 ? 1 : 0));
        HPEN sPen = CreatePen(PS_SOLID, thick, strCol);
        SelectObject(hdc, sPen);
        // Live shape of the course's first string, in-plane (H) polarization: what a view from
        // above the top sees. Screen x is linear in physical x (frets are drawn to scale).
        int phys = -1;
        if (visOk) for (int k = 0; k < vis.numStrings; ++k) if (vis.courseOf[k] == s) { phys = k; break; }
        if (phys < 0) {
            MoveToEx(hdc, fretRect.left + 8, y, nullptr);
            LineTo(hdc, fretRect.right - 8, y);
        } else {
            const pg::StringVisSnapshot::Str& vs = vis.str[phys];
            const double Ls = vs.L - vs.setback;
            constexpr int kSeg = 72;
            double disp[kSeg + 1];
            double peak = 0.0;
            const int x0 = fretRect.left + 8, x1 = fretRect.right - 8;
            for (int i = 0; i <= kSeg; ++i) {
                const int px = x0 + (x1 - x0) * i / kSeg;
                const double xPhys = static_cast<double>(px - nutX) / boardW * boardFrac * Ls;
                disp[i] = (xPhys > 0.0) ? vs.displacement(1, xPhys) : 0.0;
                peak = std::max(peak, std::abs(disp[i]));
            }
            // 1 mm -> 7 px, limited to just under half the row gap
            const double maxPx = std::max(3.0, 0.45 * (nC > 1 ? rowGap : 40.0));
            const double gain = std::min(7000.0, peak > 1e-12 ? maxPx / peak : 7000.0);
            for (int i = 0; i <= kSeg; ++i) {
                const int px = x0 + (x1 - x0) * i / kSeg;
                const int py = y - static_cast<int>(std::lround(disp[i] * gain));
                if (i == 0) MoveToEx(hdc, px, py, nullptr);
                else LineTo(hdc, px, py);
            }
        }
        DeleteObject(sPen);

        RECT lblR = {fretRect.left + 6, y - 10, nutX - 6, y + 10};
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

    // 5b. Context-Aware Physics & Electronics Strip (3D Mics + H-Bridge for Acoustic; Circuit + Neck Dead Spots for Electric)
    SelectObject(hdc, fontSmall);
    if (isElec) {
        static const char* kBleedLbl[4] = {"Treble Bleed: Off", "Treble Bleed: 470pF", "Treble Bleed: 680pF", "Treble Bleed: 1000pF"};
        static const char* kCabLbl[4]   = {"Cable: 250 pF", "Cable: 450 pF", "Cable: 750 pF", "Cable: 1000 pF"};
        static const char* kOffLbl[4]   = {"Pole Offset: 0.0mm", "Pole Offset: 0.5mm", "Pole Offset: 1.0mm", "Pole Offset: 1.5mm"};
        const char* eLbls[5] = {
            kBleedLbl[gApp.trebleBleedIdx],
            gApp.ampLoInput ? "Amp Input: Lo 68k" : "Amp Input: Hi 1M",
            kCabLbl[gApp.cableCapIdx],
            kOffLbl[gApp.poleOffsetIdx],
            gApp.neckDeadSpotsOn ? "Neck Dead Spots: On" : "Neck Dead Spots: Off"
        };
        const bool eLit[5] = {
            gApp.trebleBleedIdx > 0,
            gApp.ampLoInput,
            gApp.cableCapIdx != 1,
            gApp.poleOffsetIdx > 0,
            gApp.neckDeadSpotsOn
        };
        for (int i = 0; i < 5; ++i) {
            drawRoundedRect(hdc, getPhysBtnRect(i),
                            eLit[i] ? RGB(62, 48, 28) : RGB(28, 31, 38),
                            eLit[i] ? RGB(220, 150, 65) : RGB(56, 62, 74), 5);
            drawTextCentered(hdc, getPhysBtnRect(i), eLbls[i], eLit[i] ? RGB(255, 224, 175) : RGB(180, 186, 198));
        }
    } else {
        drawRoundedRect(hdc, getPhysBtnRect(0),
                        gApp.hBridgeOn ? RGB(32, 82, 108) : RGB(28, 31, 38),
                        gApp.hBridgeOn ? RGB(95, 195, 235) : RGB(56, 62, 74), 5);
        drawTextCentered(hdc, getPhysBtnRect(0),
                         gApp.hBridgeOn ? "H-Bridge: On (12x12)" : "H-Bridge: Off (6x6)",
                         gApp.hBridgeOn ? RGB(230, 248, 255) : RGB(180, 186, 198));
        RECT infoR = {getPhysBtnRect(1).left, getPhysBtnRect(1).top, getPhysBtnRect(4).right, getPhysBtnRect(4).bottom};
        drawRoundedRect(hdc, infoR, RGB(24, 28, 35), RGB(48, 56, 70), 5);
        pg::Vec3 mL{}, mR{};
        pg::virtualMicPresetPositions(static_cast<pg::VirtualMicPreset>(gApp.micPresetIdx), mL, mR);
        char micInfo[160];
        std::snprintf(micInfo, sizeof(micInfo),
                      "3D Multipole Mics [%s]  |  L (%.2f, %.2f, %.2f) m   R (%.2f, %.2f, %.2f) m   |   Saddle-Rocking Active",
                      pg::virtualMicPresetName(static_cast<pg::VirtualMicPreset>(gApp.micPresetIdx)),
                      mL.x, mL.y, mL.z, mR.x, mR.y, mR.z);
        drawTextCentered(hdc, infoR, micInfo, RGB(150, 195, 215));
    }

    // 6. Real-Time Stereo Oscilloscope & Keybinding Legend
    const RECT rScope = getScopeRect();
    drawRoundedRect(hdc, rScope, RGB(14, 16, 20), RGB(50, 56, 68), 6);
    if (gApp.sideProfile && vis.frame > 0 && vis.numStrings > 0) {
        drawSideProfile(hdc, rScope, vis);
    } else {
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
    }

    SelectObject(hdc, fontUi);
    SetTextColor(hdc, RGB(255, 205, 120));
    char modeBuf[96];
    const int pm = gApp.playModeVis.load(std::memory_order_relaxed);
    std::snprintf(modeBuf, sizeof(modeBuf), "Technique: F%d  %s", pm + 1, pg::playModeName(static_cast<pg::PlayMode>(pm)));
    TextOutA(hdc, rScope.left + 12, rScope.top + 6, modeBuf, static_cast<int>(std::strlen(modeBuf)));

    SelectObject(hdc, fontSmall);
    SetTextColor(hdc, RGB(145, 152, 168));
    const char* legend =
        "Click fretboard to play | Drag to STRUM | Z-M & Q-I notes, Space=Strum, 1-9,0=Instrument, F=Fretless, P=Side profile, Up/Down=Bend, F1-F12=Technique | Ctrl+O Tab";
    // keybinding legend inside the bottom of the scope (the tool row sits under it)
    SetTextColor(hdc, RGB(110, 118, 134));
    TextOutA(hdc, rScope.left + 10, rScope.bottom - 18, legend, static_cast<int>(std::strlen(legend)));

    // 6b. Tool row: fretless board, strum-mode speed / alternation, acoustic body output + IR
    {
        char lbl[kNumToolBtns][96];
        std::snprintf(lbl[0], 96, "Fretless [F]: %s", gApp.fretless ? "On" : "Off");
        std::snprintf(lbl[1], 96, "Strum Speed: %.0f ms", kStrumSpeeds[gApp.strumSpeedIdx]);
        std::snprintf(lbl[2], 96, "Strum Alternate: %s", gApp.strumAlt ? "On" : "Off");
        const pg::BodyIrSlot& slot = gApp.engine->bodyIrSlot();
        std::snprintf(lbl[3], 96, "Body: %s", gApp.bodyIrMode ? (slot.hasIr() ? "Piezo + IR" : "Piezo + IR (none)") : "Modal");
        std::snprintf(lbl[4], 96, "%s", slot.hasIr() ? ("IR: " + slot.name()).substr(0, 40).c_str() : "Load Body IR...");
        const bool lit[kNumToolBtns] = {gApp.fretless, gApp.strumSpeedIdx != 1, !gApp.strumAlt, gApp.bodyIrMode, slot.hasIr()};
        for (int i = 0; i < kNumToolBtns; ++i) {
            const bool acousticOnly = (i >= 3);
            if (acousticOnly && isElec) continue;
            drawRoundedRect(hdc, getToolBtnRect(i), lit[i] ? RGB(58, 46, 78) : RGB(28, 31, 38),
                            lit[i] ? RGB(175, 140, 235) : RGB(56, 62, 74), 5);
            drawTextCentered(hdc, getToolBtnRect(i), lbl[i], lit[i] ? RGB(240, 230, 255) : RGB(180, 186, 198));
        }
    }

    // Subtle clickable Tab Player quick-status strip at the bottom of Guitar Simulator
    const RECT rBanner = getSimTabBannerRect();
    drawRoundedRect(hdc, rBanner, RGB(28, 32, 40), RGB(54, 60, 74), 6);
    RECT rBannerTxt = {rBanner.left + 14, rBanner.top, rBanner.right - 14, rBanner.bottom};
    if (gApp.tab) {
        std::wstring status = (gApp.tabPlaying.load() ? L"\u25B6 Playing Tab: " : L"Loaded Tab: ") +
                              (gApp.titleW.empty() ? gApp.fileName : gApp.titleW) +
                              L"   (" + fmtTime(getSmoothTabTime()) + L" / " + fmtTime(gApp.tab->duration) +
                              L")   \u2014   Click here to open Tab Player";
        drawTextW(hdc, rBannerTxt, status, RGB(145, 200, 255), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
        drawTextW(hdc, rBannerTxt,
                  L"Tab Player is in the \"Tab Player\" tab above (or press Ctrl+O / drag a Guitar Pro file onto the window).",
                  RGB(140, 148, 166), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    BitBlt(hdcWin, 0, 0, rc.right, rc.bottom, hdc, 0, 0, SRCCOPY);
    EndPaint(hwnd, &ps);
}

bool hitTestFretboard(int mx, int my, int& outStr, int& outFret) {
    const RECT fretRect = getFretRect();
    if (mx < fretRect.left || mx > fretRect.right || my < fretRect.top || my > fretRect.bottom) return false;
    const int nC = std::clamp(gApp.numCourses, 1, pg::kMaxStrings);
    const double rowGap = (nC > 1) ? 175.0 / (nC - 1) : 175.0;
    const int row = std::clamp<int>(static_cast<int>(std::lround((my - fretRect.top - 22) / rowGap)), 0, nC - 1);
    outStr = nC - 1 - row;
    const int nutX = fretRect.left + 44;
    const int boardW = fretRect.right - nutX - 18;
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
    } else if (sliderIdx == 4) {
        gApp.actionScale = sliderToAction(val);
        c.type = CmdType::SetAction; c.x = gApp.actionScale;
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
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        mmi->ptMinTrackSize.x = kMinWinW;
        mmi->ptMinTrackSize.y = kMinWinH;
        return 0;
    }
    case WM_TIMER:
        purgeRetiredTabs();
        if (gApp.engine) {
            // keep the body IR prepared for the running host rate (allocates: UI thread only)
            pg::BodyIrSlot& slot = gApp.engine->bodyIrSlot();
            const double rate = gApp.audioRate.load();
            if (slot.hasIr() && rate > 0.0 && std::abs(rate - gApp.irPreparedRate) > 1.0) {
                slot.prepareForRate(rate);
                gApp.irPreparedRate = rate;
            }
            slot.collect();
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_PAINT:
        paintUI(hwnd);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        int mx = static_cast<short>(LOWORD(lp)), my = static_cast<short>(HIWORD(lp));
        POINT pt{mx, my};
        bool rightBtn = (msg == WM_RBUTTONDOWN);

        auto inRect = [&](RECT r) { return PtInRect(&r, pt) != 0; };

        // Top navigation tab buttons
        for (int i = 0; i < 3; ++i) {
            if (inRect(getTopTabBtnRect(i))) {
                gApp.activeTab = i;
                if (i == 2) gApp.audioView.refreshDevices(gApp.audioCtrl.getSettings(), gApp.midiDeviceNameW);
                else gApp.audioView.closeDropdown();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        {
            RECT clientRc{};
            GetClientRect(hwnd, &clientRc);
            if (inRect(getTopStatusRect(clientRc))) {
                gApp.activeTab = 2;
                gApp.audioView.refreshDevices(gApp.audioCtrl.getSettings(), gApp.midiDeviceNameW);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }

        if (gApp.activeTab == 2) {
            if (!rightBtn) {
                auto act = gApp.audioView.onMouseDown(mx, my);
                applyAudioSettingsAction(act);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        if (gApp.activeTab == 1) {
            const bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            auto act = gApp.tabView.onMouseDown(mx, my, rightBtn, shiftDown, gApp.song.get(), gApp.tab.get(), gApp.tabLiveSpeed.load());
            if (gApp.tabView.isDragging()) {
                SetCapture(hwnd);
            }
            applyTabViewAction(hwnd, act);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        // Guitar Simulator tab controls
        if (inRect(getSimTabBannerRect())) {
            gApp.activeTab = 1;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        for (int i = 0; i < pg::kNumInstruments; ++i) {
            if (inRect(getInstBtnRect(i))) {
                selectInstrument(i);
                return 0;
            }
        }
        for (int i = 0; i < kNumToolBtns; ++i) {
            if (!inRect(getToolBtnRect(i))) continue;
            if (i >= 3 && isElecIdx(gApp.instrumentIdx)) break;
            if (i == 0) {
                gApp.fretless = !gApp.fretless;
                AudioCmd c{CmdType::SetFretless, gApp.fretless ? 1 : 0, 0, 0, 0, {}};
                gApp.queue.push(c);
            } else if (i == 1 || i == 2) {
                if (i == 1) gApp.strumSpeedIdx = (gApp.strumSpeedIdx + 1) % 4;
                else gApp.strumAlt = !gApp.strumAlt;
                AudioCmd c{CmdType::SetStrum, gApp.strumAlt ? 1 : 0, 0, kStrumSpeeds[gApp.strumSpeedIdx], 0, {}};
                gApp.queue.push(c);
            } else if (i == 3) {
                gApp.bodyIrMode = !gApp.bodyIrMode;
                AudioCmd c{CmdType::SetBodyOutput, gApp.bodyIrMode ? 1 : 0, 0, 0, 0, {}};
                gApp.queue.push(c);
            } else if (rightBtn) {
                gApp.engine->bodyIrSlot().clear();
            } else {
                openBodyIrDialog(hwnd);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        for (int i = 0; i < 5; ++i) {
            if (inRect(getPickupBtnRect(i))) {
                if (isElecIdx(gApp.instrumentIdx)) {
                    gApp.pickupIdx = i;
                    AudioCmd c{CmdType::SetPickup, i, 0, 0, 0, {}};
                    gApp.queue.push(c);
                } else {
                    gApp.micPresetIdx = i;
                    AudioCmd c{CmdType::SetMicPreset, i, 0, 0, 0, {}};
                    gApp.queue.push(c);
                }
                return 0;
            }
        }
        // Context-aware Physics & Electronics Strip hits
        if (isElecIdx(gApp.instrumentIdx)) {
            static constexpr double kBleedVals[4] = {0.0, 470.0, 680.0, 1000.0};
            static constexpr double kCabVals[4]   = {250.0, 450.0, 750.0, 1000.0};
            static constexpr double kOffVals[4]   = {0.0, 0.5e-3, 1.0e-3, 1.5e-3};
            for (int i = 0; i < 5; ++i) {
                if (!inRect(getPhysBtnRect(i))) continue;
                AudioCmd c{};
                if (i == 0) {
                    gApp.trebleBleedIdx = (gApp.trebleBleedIdx + 1) % 4;
                    c.type = CmdType::SetTrebleBleed; c.x = kBleedVals[gApp.trebleBleedIdx];
                } else if (i == 1) {
                    gApp.ampLoInput = !gApp.ampLoInput;
                    c.type = CmdType::SetAmpInput; c.x = gApp.ampLoInput ? 68.0e3 : 1.0e6;
                } else if (i == 2) {
                    gApp.cableCapIdx = (gApp.cableCapIdx + 1) % 4;
                    c.type = CmdType::SetCableCap; c.x = kCabVals[gApp.cableCapIdx];
                } else if (i == 3) {
                    gApp.poleOffsetIdx = (gApp.poleOffsetIdx + 1) % 4;
                    c.type = CmdType::SetPoleOffset; c.x = kOffVals[gApp.poleOffsetIdx];
                } else if (i == 4) {
                    gApp.neckDeadSpotsOn = !gApp.neckDeadSpotsOn;
                    c.type = CmdType::SetNeckDeadSpots; c.a = gApp.neckDeadSpotsOn ? 1 : 0;
                }
                gApp.queue.push(c);
                return 0;
            }
        } else if (inRect(getPhysBtnRect(0))) {
            gApp.hBridgeOn = !gApp.hBridgeOn;
            AudioCmd c{CmdType::SetHorizontalBridge, gApp.hBridgeOn ? 1 : 0, 0, 0, 0, {}};
            gApp.queue.push(c);
            return 0;
        }
        for (int i = 0; i < 6; ++i) {
            if (inRect(getPluckBtnRect(i))) {
                gApp.pluckStyleIdx = i;
                AudioCmd c{CmdType::SetPluckStyle, i, 0, 0, 0, {}};
                gApp.queue.push(c);
                return 0;
            }
        }
        for (int i = 0; i < kNumSliders; ++i) {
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
                showChordShape(kChords[i].frets);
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
        if (gApp.activeTab == 2) {
            gApp.audioView.onMouseMove(mx, my);
            if (gApp.audioView.hasOpenDropdown()) InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        if (gApp.activeTab == 1) {
            const bool needRepaint = gApp.tabView.isDragging() || gApp.tabView.speedMenuOpen;
            auto act = gApp.tabView.onMouseMove(mx, my, gApp.song.get(), gApp.tab.get());
            applyTabViewAction(hwnd, act);
            if (needRepaint) InvalidateRect(hwnd, nullptr, FALSE);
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
    case WM_RBUTTONUP: {
        gApp.draggingStrum = false;
        gApp.draggingSlider = -1;
        if (gApp.activeTab == 1) {
            auto act = gApp.tabView.onMouseUp(gApp.song.get(), gApp.tab.get());
            applyTabViewAction(hwnd, act);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        ReleaseCapture();
        return 0;
    }
    case WM_SYSKEYDOWN:
        // F10 arrives as a system key (menu activation): route it to the technique keys (Dead Note)
        if (wp != VK_F10) break;
        [[fallthrough]];
    case WM_KEYDOWN: {
        if (lp & (1 << 30)) return 0; // Ignore key auto-repeat
        if (wp == 'O' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if (GetKeyState(VK_SHIFT) & 0x8000) openPresetDialog(hwnd, false); // Ctrl+Shift+O: preset
            else openTabDialog(hwnd);
            return 0;
        }
        if (wp == 'S' && (GetKeyState(VK_CONTROL) & 0x8000)) { openPresetDialog(hwnd, true); return 0; }
        if (wp == VK_TAB && (GetKeyState(VK_CONTROL) & 0x8000)) {
            gApp.activeTab = (gApp.activeTab + 1) % 3;
            if (gApp.activeTab == 2) gApp.audioView.refreshDevices(gApp.audioCtrl.getSettings(), gApp.midiDeviceNameW);
            else gApp.audioView.closeDropdown();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (gApp.activeTab == 2 && wp == VK_ESCAPE && gApp.audioView.hasOpenDropdown()) {
            gApp.audioView.closeDropdown();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (gApp.activeTab == 1) {
            if (wp == VK_ESCAPE) {
                auto act = gApp.tabView.onKeyEscape(gApp.tab.get());
                applyTabViewAction(hwnd, act);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == 'L' && !(GetKeyState(VK_CONTROL) & 0x8000)) {
                auto act = gApp.tabView.toggleLoop(gApp.tab.get());
                applyTabViewAction(hwnd, act);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_OEM_PLUS || wp == VK_ADD) {
                gApp.tabView.adjustZoom(+0.10f);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_OEM_MINUS || wp == VK_SUBTRACT) {
                gApp.tabView.adjustZoom(-0.10f);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if ((wp == '0' || wp == VK_NUMPAD0) && (GetKeyState(VK_CONTROL) & 0x8000)) {
                gApp.tabView.setZoom(1.0f);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        if (wp == VK_RETURN) { tabTogglePlay(); return 0; }
        if (wp == VK_HOME) { tabStop(); return 0; }
        if (wp == VK_PRIOR) { tabChangeTrack(-1); return 0; }
        if (wp == VK_NEXT) { tabChangeTrack(1); return 0; }
        if ((wp >= '1' && wp <= '9') || wp == '0') {
            selectInstrument(wp == '0' ? 9 : static_cast<int>(wp - '1'));
            return 0;
        }
        if (wp == 'P') {
            gApp.sideProfile = !gApp.sideProfile;
            return 0;
        }
        if (wp == 'F') {
            gApp.fretless = !gApp.fretless;
            AudioCmd c{CmdType::SetFretless, gApp.fretless ? 1 : 0, 0, 0, 0, {}};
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
            if (gApp.activeTab == 1 && gApp.tab) {
                tabTogglePlay();
                return 0;
            }
            AudioCmd c{};
            c.type = CmdType::StrumChord; c.a = 1; c.x = 0.85;
            c.chordFrets = kChords[gApp.activeChord].frets;
            showChordShape(c.chordFrets);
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
        if (gApp.activeTab == 2) {
            gApp.audioView.onMouseWheel(GET_WHEEL_DELTA_WPARAM(wp));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (gApp.activeTab == 1) {
            const bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool ctrlDown  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            gApp.tabView.onMouseWheel(pt.x, pt.y, GET_WHEEL_DELTA_WPARAM(wp), shiftDown, ctrlDown, gApp.song.get());
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wp);
        wchar_t path[MAX_PATH * 4];
        if (DragQueryFileW(drop, 0, path, static_cast<UINT>(std::size(path)))) {
            const size_t n = wcslen(path);
            if (n > 5 && _wcsicmp(path + n - 5, L".json") == 0) loadPresetPath(hwnd, path);
            else loadTabFile(hwnd, path);
        }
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

    // Load saved audio & MIDI preferences
    const pg::audio::AudioSettings savedAudio = pg::audio::loadAudioSettings();
    gApp.audioCtrl.init(savedAudio);
    initMidiFromSavedSetting(savedAudio.midiDeviceName);
    gApp.audioView.refreshDevices(savedAudio, gApp.midiDeviceNameW);

    // Launch real-time WASAPI audio engine thread
    gApp.engine = std::make_unique<pg::GuitarEngine>();
    std::thread audioThread(audioThreadMain);

    WNDCLASSA wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = "PhysicalGuitarStandaloneWnd";
    RegisterClassA(&wc);

    RECT wr = {0, 0, kWinW, kWinH};
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowA(wc.lpszClassName, "PhysicalGuitar - Real-Time Physical Guitar Simulator",
                              WS_OVERLAPPEDWINDOW,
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
    SetTimer(hwnd, 1, 50, nullptr); // Backup timer for idle telemetry & modal dialogs

    // VSync-locked animation loop when playing/animating; zero-spin GetMessage when idle
    MSG msg{};
    bool quit = false;
    while (!quit) {
        const bool animate = !IsIconic(hwnd) &&
            (gApp.tabPlaying.load(std::memory_order_relaxed) ||
             gApp.masterPeak.load(std::memory_order_relaxed) > 0.002 ||
             gApp.tabView.isDragging());
        if (animate) {
            while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) { quit = true; break; }
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
            if (quit) break;
            const auto tWait0 = std::chrono::steady_clock::now();
            const HRESULT hrDwm = DwmFlush();
            const auto waitUs = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - tWait0).count();
            if (FAILED(hrDwm) || waitUs < 400) {
                Sleep(8);
            }
            purgeRetiredTabs();
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);
        } else {
            const BOOL r = GetMessageA(&msg, nullptr, 0, 0);
            if (r <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }

    gApp.running.store(false);
    if (audioThread.joinable()) audioThread.join();
    if (gApp.hMidiIn) {
        midiInStop(gApp.hMidiIn);
        midiInClose(gApp.hMidiIn);
    }
    gApp.tabView.destroy();
    gUi.destroy();
    Gdiplus::GdiplusShutdown(gdiplusToken);
    timeEndPeriod(1);
    return 0;
}
