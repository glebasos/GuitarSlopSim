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
#include "app/guitar_view.h"
#include "app/recorder.h"
#include "app/setup_view.h"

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

using pg::ui::Ctl;

enum class CmdType : uint8_t {
    NoteOn,
    NoteOff,
    PluckStringFret,
    StrumChord,
    SetInstrument,
    SetCtl,        // a = pg::ui::Ctl, x = value
    SetPitchBend,
    SetSustain,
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
    ApplySetup, // Guitar Setup tab: newest gApp.setupTb slot (strings, tuning, body, pickups)
    StrumOpen,  // x = velocity: all open strings (Guitar Setup audition)
    ChordLoop, // a = 1 play, 0 stop (the steps come through gApp.loopSeq)
    ApplyPreset    // ptr = const pg::GuitarPreset* (kept alive by gApp)
};

struct AudioCmd {
    CmdType type = CmdType::ResetAll;
    int a = 0;
    int b = 0;
    double x = 0.0;
    double y = 0.0;
    pg::ChordFrets chordFrets{};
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

struct AppState {
    CmdQueue queue;
    std::atomic<bool> running{true};
    std::atomic<double> cpuPct{0.0};
    std::atomic<double> masterPeak{0.0};
    // Peaks since the UI last looked (it takes them with exchange(0))
    std::atomic<double> pkL{0.0}, pkR{0.0}, pkVolts{0.0}, pkDi{0.0};
    pg::audio::Recorder recorder;
    std::atomic<int> playModeVis{0};   // performance-layer mode (also changed by MIDI keyswitches)
    std::atomic<double> stringEnergyVis[pg::kMaxStrings]{};
    // The engine outlives the audio thread (created before it starts, freed after it joins) so
    // the UI thread can load a body IR into its lock-free IR slot
    std::unique_ptr<pg::GuitarEngine> engine;
    std::atomic<double> audioRate{0.0}; // host rate the engine runs at (0 = not started)
    // Live string shapes (roadmap 2.5): written by the audio thread at ~60 Hz, read by WM_PAINT
    pg::TripleBuffer<pg::StringVisSnapshot> vis;
    pg::ui::Strip strip = pg::ui::Strip::Waveform; // or the side view of a string, under the fretboard
    // JSON presets (roadmap 2.4). `preset` mirrors the last loaded / saved one so fields the UI
    // does not show (build overrides, technique details) survive a save. Presets handed to the
    // audio thread stay alive here (a handful of small structs per session).
    pg::GuitarPreset preset{};
    std::vector<std::unique_ptr<pg::GuitarPreset>> sentPresets;

    // Guitar Setup tab: the UI thread publishes whole setups, the audio thread takes the newest
    pg::ui::SetupView setupView;
    pg::TripleBuffer<pg::ui::GuitarSetup> setupTb;

    // Scope ring buffer (mono visualization)
    static constexpr int kScopeN = 4096, kScopeShown = 640; // the rest keeps the writer clear of the reader
    float scopeBuf[kScopeN]{};
    std::atomic<int> scopeWrite{0};

    HWND hwnd = nullptr; // null while a snapshot is painted

    // UI state (main thread only). `ui` holds the value of every control of the Guitar tab.
    pg::ui::GuitarModel ui;
    pg::ui::GuitarView view;
    pg::look::Tip tip;                 // for the control under the mouse, found while painting
    pg::look::Tooltip tooltip;
    POINT mouse{-1, -1};               // in the window, -1 = outside
    bool mouseTracked = false;
    int lastSixIdx = 0;    // last 6-course instrument picked (restored after a bass / 7 / 8-string tab)
    int numCourses = 6;    // courses drawn on the fretboard
    double irPreparedRate = 0.0;
    int activeChord = 0;                  // chord pad last played (Space repeats it, the builder edits it)
    pg::ChordBook chords;                 // pads and loop steps; its tempo etc. live in `ui`
    bool chordEdit = false;
    int selStep = -1;
    pg::TripleBuffer<pg::ChordSequence> loopSeq; // UI -> audio thread
    std::atomic<bool> loopPlaying{false};
    std::atomic<int> loopStep{0};
    std::atomic<double> loopPhase{0.0};
    // builder: the known shapes of the active pad's chord (kept until the chord changes)
    int shapesRoot = -1, shapesType = -1;
    pg::ChordShapes shapes;
    std::array<int, pg::kMaxStrings> displayFrets{};
    double holdL = 0.0, holdR = 0.0, holdVolts = 0.0, holdDi = 0.0; // falling peak readouts
    int64_t holdNs = 0;

    bool draggingStrum = false;
    int lastStrumString = -1;
    int64_t lastStrumNs = 0;
    Ctl draggingKnob = Ctl::Count;        // PickPos while draggingPick: follows the mouse along the string
    bool draggingPick = false;
    double dragNorm = 0.0;
    int dragY = 0;
    Ctl lastKnob = Ctl::Count;            // for a double click
    int64_t lastKnobNs = 0;
    std::array<int, 256> keyNote{};       // note sounding for each held key + 1 (0 = none)
    bool spaceDown = true;                // direction of the next Space strum
    int64_t lastSpaceNs = 0;
    bool recordDi = false;                // the take needs its own DI file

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
    int activeTab = 0;        // 0 = Guitar, 1 = Tab Player, 2 = Audio, 3 = Guitar Setup
    pg::ui::TabView tabView;
};

static AppState gApp;

// ---- Preset <-> controls (used by the UI and by the audio thread; no allocation) ----
void loopToModel(const pg::ChordBook& b, pg::ui::GuitarModel& m) {
    m[Ctl::LoopTempo] = b.bpm;
    m[Ctl::LoopPattern] = std::clamp(b.pattern, 0, pg::kNumStrumPatterns - 1);
    m[Ctl::LoopSwing] = b.swing;
    m[Ctl::LoopLevel] = b.level;
    m[Ctl::LoopRepeat] = b.repeat;
}
void loopFromModel(const pg::ui::GuitarModel& m, pg::ChordBook& b) {
    b.bpm = m[Ctl::LoopTempo];
    b.pattern = m.i(Ctl::LoopPattern);
    b.swing = m[Ctl::LoopSwing];
    b.level = m[Ctl::LoopLevel];
    b.repeat = m.i(Ctl::LoopRepeat) != 0;
}
void modelFromPreset(const pg::GuitarPreset& p, pg::ui::GuitarModel& m) {
    m[Ctl::Instrument] = static_cast<int>(p.instrument);
    m[Ctl::Technique] = p.playMode;
    m[Ctl::PluckStyle] = p.pluckStyle;
    m[Ctl::PickPos] = p.pickPosition;
    m[Ctl::PalmMute] = p.palmMute;
    m[Ctl::Touch] = p.touch;
    m[Ctl::Humanize] = p.humanize;
    m[Ctl::Action] = p.actionScale;
    m[Ctl::Fretless] = p.fretless;
    m[Ctl::StrumMs] = p.strumMs;
    m[Ctl::StrumAlt] = p.strumAlternate;
    m[Ctl::SlideMs] = p.slideMs;
    m[Ctl::Squeak] = p.squeak;
    m[Ctl::VibRate] = p.vibratoRateHz;
    m[Ctl::WheelMode] = p.pitchWheel;
    m[Ctl::Pickup] = p.pickupSelector;
    m[Ctl::Volume] = p.elecVolume;
    m[Ctl::Tone] = p.elecTone;
    m[Ctl::Cable] = p.cableCapPf;
    m[Ctl::Load] = p.ampInputOhms;
    m[Ctl::Bleed] = p.trebleBleedPf;
    m[Ctl::PoleOffset] = p.poleOffsetMm;
    m[Ctl::DeadSpots] = p.neckDeadSpots;
    m[Ctl::Tremolo] = p.tremolo;
    m[Ctl::Mics] = p.micPreset;
    m[Ctl::BodyOut] = p.bodyOutput;
    m[Ctl::HBridge] = p.hBridge;
    m[Ctl::Master] = p.outputGainDb;
    if (p.hasChords) loopToModel(p.chords, m);
    if (!p.hasOutput) return;
    m[Ctl::OutMode] = p.electricOutput;
    m[Ctl::Trim] = p.lineTrimDb;
    m[Ctl::AmpGain] = p.ampGain;
    m[Ctl::AmpBass] = p.ampBass;
    m[Ctl::AmpMid] = p.ampMid;
    m[Ctl::AmpTreble] = p.ampTreble;
    m[Ctl::Room] = p.room;
}
void presetFromModel(const pg::ui::GuitarModel& m, pg::GuitarPreset& p) {
    p.instrument = static_cast<pg::InstrumentType>(m.i(Ctl::Instrument));
    p.playMode = m.i(Ctl::Technique);
    p.pluckStyle = m.i(Ctl::PluckStyle);
    p.pickPosition = m[Ctl::PickPos];
    p.palmMute = m[Ctl::PalmMute];
    p.touch = m[Ctl::Touch];
    p.humanize = m[Ctl::Humanize];
    p.actionScale = m[Ctl::Action];
    p.fretless = m.i(Ctl::Fretless) != 0;
    p.strumMs = m[Ctl::StrumMs];
    p.strumAlternate = m.i(Ctl::StrumAlt) != 0;
    p.slideMs = m[Ctl::SlideMs];
    p.squeak = m[Ctl::Squeak];
    p.vibratoRateHz = m[Ctl::VibRate];
    p.pitchWheel = m.i(Ctl::WheelMode);
    p.pickupSelector = m.i(Ctl::Pickup);
    p.elecVolume = m[Ctl::Volume];
    p.elecTone = m[Ctl::Tone];
    p.cableCapPf = m[Ctl::Cable];
    p.ampInputOhms = m[Ctl::Load];
    p.trebleBleedPf = m[Ctl::Bleed];
    p.poleOffsetMm = m[Ctl::PoleOffset];
    p.neckDeadSpots = m.i(Ctl::DeadSpots) != 0;
    p.tremolo = m.i(Ctl::Tremolo);
    p.micPreset = m.i(Ctl::Mics);
    p.bodyOutput = m.i(Ctl::BodyOut);
    p.hBridge = m.i(Ctl::HBridge) != 0;
    p.hasOutput = true;
    p.electricOutput = m.i(Ctl::OutMode);
    p.lineTrimDb = m[Ctl::Trim];
    p.ampGain = m[Ctl::AmpGain];
    p.ampBass = m[Ctl::AmpBass];
    p.ampMid = m[Ctl::AmpMid];
    p.ampTreble = m[Ctl::AmpTreble];
    p.room = m[Ctl::Room];
    p.outputGainDb = m[Ctl::Master];
}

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
    pg::ChordPlayer loop;
    pg::audio::TestChime testChime;

    auto outPtr = std::make_unique<pg::OutputStage>(); // line out / amp / room
    pg::OutputStage& out = *outPtr;
    pg::ui::GuitarModel cur; // the controls as the audio thread has applied them
    std::array<int, pg::kMaxStrings> tuning{}; // per course; 0 = the instrument's standard note
    // preset fields without a control in the app
    struct { double radiusM = 0.0, palmMm = 18.0, harmonicOffsetMm = 0.0; int harmonicNumber = 3, triggerKey = 84; } extra;
    const pg::tab::CompiledTab* curTab = nullptr;
    double engineSampleRate = 0.0;
    uint32_t seenCheckTone = 0;

    auto style = [&] { return static_cast<pg::PluckStyle>(cur.i(Ctl::PluckStyle)); };
    auto applyCtl = [&](Ctl c, bool atInit) {
        const double v = cur[c];
        const int i = cur.i(c);
        switch (c) {
        case Ctl::Technique: perf.setPlayMode(static_cast<pg::PlayMode>(i)); break;
        case Ctl::PluckStyle: perf.setPluckStyle(style()); tabPlayer.setPluckStyle(style()); break;
        case Ctl::PickPos: perf.setPickPosition(v); tabPlayer.setPickPosition(v); break;
        case Ctl::PalmMute: perf.setPalmMute(engine, v); tabPlayer.setUserPalm(v); break;
        case Ctl::Touch: engine.setTouch(v); break;
        case Ctl::Humanize: engine.setHumanize(v); break;
        case Ctl::Action: engine.setActionScale(v, atInit); break;
        case Ctl::Fretless: engine.setFretless(i != 0); break;
        case Ctl::StrumMs: perf.setStrumSpeedMs(v); break;
        case Ctl::StrumAlt: perf.setStrumAlternate(i != 0); break;
        case Ctl::SlideMs: perf.setSlideTime(1.0e-3 * v); break;
        case Ctl::Squeak: engine.setSqueakLevel(v); break;
        case Ctl::VibRate: perf.setVibratoRate(v); break;
        case Ctl::WheelMode: perf.setPitchWheelMode(static_cast<pg::PitchWheelMode>(i)); break;
        case Ctl::Pickup: engine.setPickupSelector(static_cast<pg::ElectricPath::PickupSelector>(i)); break;
        case Ctl::Volume: case Ctl::Tone: engine.setElectricKnobs(cur[Ctl::Volume], cur[Ctl::Tone]); break;
        case Ctl::Cable: engine.setElectricCableCapPf(v); break;
        case Ctl::Load: engine.setElectricAmpInputOhms(v); break;
        case Ctl::Bleed: engine.setElectricTrebleBleedPf(v); break;
        case Ctl::PoleOffset: engine.setElectricPoleOffsetY(1.0e-3 * v); break;
        case Ctl::DeadSpots: engine.setNeckDeadSpotsEnabled(i != 0); break;
        case Ctl::Tremolo: engine.setTremoloType(static_cast<pg::TremoloType>(i)); break;
        case Ctl::Mics: engine.setVirtualMicPreset(static_cast<pg::VirtualMicPreset>(i)); break;
        case Ctl::BodyOut: engine.setBodyOutputMode(static_cast<pg::BodyOutputMode>(i)); break;
        case Ctl::HBridge: engine.setHorizontalBridgeCoupling(i != 0, atInit); break;
        case Ctl::Trim: out.setLineTrimDb(v); break;
        case Ctl::AmpGain: case Ctl::AmpBass: case Ctl::AmpMid: case Ctl::AmpTreble:
            out.setAmp(cur[Ctl::AmpGain], cur[Ctl::AmpBass], cur[Ctl::AmpMid], cur[Ctl::AmpTreble]);
            break;
        case Ctl::Room: out.setRoom(v); break;
        case Ctl::OutMode: case Ctl::Master: {
            // Line Out leaves at its calibrated level: only the trim changes it
            const bool line = engine.isElectric() && cur.i(Ctl::OutMode) == 0;
            out.setElectricOutput(static_cast<pg::ElectricOutput>(cur.i(Ctl::OutMode)));
            out.setMasterDb(line ? 0.0 : cur[Ctl::Master]);
            break;
        }
        case Ctl::LoopTempo: loop.setTempo(v); break;
        case Ctl::LoopPattern: loop.setPattern(i); break;
        case Ctl::LoopSwing: loop.setSwing(v); break;
        case Ctl::LoopLevel: loop.setLevel(v); break;
        case Ctl::LoopRepeat: loop.setRepeat(i != 0); break;
        default: break;
        }
    };

    auto reinitEngine = [&](double sr) {
        engineSampleRate = sr;
        cur[Ctl::Technique] = static_cast<int>(perf.playMode()); // keyswitches change it too
        engine.init(static_cast<pg::InstrumentType>(cur.i(Ctl::Instrument)), sr, pg::StringSolverType::ModalSav, &tuning);
        gApp.audioRate.store(sr);
        perf.init(sr);
        perf.syncEngine(engine);
        loop.init(sr);
        for (int c = 0; c < pg::ui::kNumCtlValues; ++c) applyCtl(static_cast<Ctl>(c), true);
        engine.setFretboardRadius(extra.radiusM > 0.0 ? extra.radiusM : engine.instrumentFretboardRadius());
        perf.setPalmDistance(engine, 1.0e-3 * extra.palmMm);
        perf.setHarmonicNumber(extra.harmonicNumber);
        perf.setHarmonicOffset(1.0e-3 * extra.harmonicOffsetMm);
        perf.setStrumTriggerKey(extra.triggerKey);
        out.init(sr);
    };

    auto reinitTabPlayerForSampleRate = [&](double sr) {
        const bool wasPlaying = tabPlayer.playing();
        const double curTime = tabPlayer.time();
        const double curSpeed = tabPlayer.speed();
        const pg::tab::LoopSettings keepLoop = tabPlayer.loopSettings();
        tabPlayer.init(sr);
        tabPlayer.setPluckStyle(style());
        tabPlayer.setPickPosition(cur[Ctl::PickPos]);
        tabPlayer.setUserPalm(cur[Ctl::PalmMute]);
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
        if (gApp.loopSeq.acquire()) loop.setSequence(gApp.loopSeq.front());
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
            case CmdType::StrumChord: { // playing a pad yourself takes over from the loop
                loop.stop(engine, perf);
                int open[pg::kMaxStrings];
                const int nc = engine.numCourses();
                for (int c = 0; c < nc; ++c) open[c] = engine.courseParams(c).midiNoteOpen;
                perf.strumCourses(engine, pg::shapeForInstrument(cmd.chordFrets, open, nc), cmd.a != 0, cur[Ctl::StrumMs], std::clamp(cmd.x, 0.2, 1.0), style());
                break;
            }
            case CmdType::SetInstrument:
                cur[Ctl::Instrument] = std::clamp(cmd.a, 0, pg::kNumInstruments - 1);
                engine.setBuildOverrides(pg::BuildOverrides{}); // a preset's build belongs to its instrument
                extra.radiusM = 0.0;
                // keep a loaded tab's tuning only on an instrument with its course count
                if (curTab && pg::instrumentNumCoursesHint(static_cast<pg::InstrumentType>(cmd.a)) == curTab->engineCourses)
                    tuning = curTab->engineTuning;
                else
                    tuning.fill(0);
                reinitEngine(engineSampleRate > 0.0 ? engineSampleRate : 48000.0);
                break;
            case CmdType::SetCtl:
                if (cmd.a >= 0 && cmd.a < pg::ui::kNumCtlValues) {
                    cur.v[static_cast<size_t>(cmd.a)] = cmd.x;
                    applyCtl(static_cast<Ctl>(cmd.a), false);
                }
                break;
            case CmdType::ApplyPreset: {
                const auto* pr = static_cast<const pg::GuitarPreset*>(cmd.ptr);
                if (!pr) break;
                modelFromPreset(*pr, cur); // the real-time app always runs the modal solver
                tuning = pr->tuning;
                extra = {pr->fretboardRadiusM, pr->palmDistanceMm, pr->harmonicOffsetMm, pr->harmonicNumber, pr->strumTriggerKey};
                perf.setPlayMode(static_cast<pg::PlayMode>(pr->playMode));
                engine.setBuildOverrides(pr->build); // POD copy: no allocation
                reinitEngine(engineSampleRate > 0.0 ? engineSampleRate : 48000.0);
                break;
            }
            case CmdType::SetPitchBend:
                perf.setPitchWheel(engine, std::clamp(cmd.x, -2.0, 4.0));
                break;
            case CmdType::SetSustain:
                perf.setSustainPedal(engine, cmd.a != 0);
                break;
            case CmdType::RawMidi:
                midi.route(engine, perf, cmd.a, cmd.b, static_cast<int>(cmd.y));
                break;
            case CmdType::ApplySetup: {
                if (!gApp.setupTb.acquire()) break; // an earlier command already took the newest one
                const pg::ui::GuitarSetup& su = gApp.setupTb.front();
                if (su.instrument != cur.i(Ctl::Instrument)) break; // edited for an instrument that is gone
                tuning = su.notes;
                cur[Ctl::Fretless] = su.fretless;
                cur[Ctl::Tremolo] = su.tremolo;
                extra.radiusM = su.fretboardRadiusM;
                engine.setBuildOverrides(su.build);
                reinitEngine(engineSampleRate > 0.0 ? engineSampleRate : 48000.0);
                break;
            }
            case CmdType::StrumOpen: {
                loop.stop(engine, perf);
                std::array<int, pg::kMaxStrings> open;
                open.fill(-1);
                for (int c = 0; c < engine.numCourses(); ++c) open[c] = 0;
                perf.strumCourses(engine, open, true, cur[Ctl::StrumMs], std::clamp(cmd.x, 0.2, 1.0), style());
                break;
            }
            case CmdType::ChordLoop:
                if (cmd.a == 0) { loop.stop(engine, perf); break; }
                if (tabPlayer.playing()) tabPlayer.pause(engine);
                loop.play();
                break;
            case CmdType::ResetAll:
                engine.reset();
                perf.reset();
                out.reset();
                break;
            case CmdType::TabLoad: {
                const auto* tab = static_cast<const pg::tab::CompiledTab*>(cmd.ptr);
                loop.stop(engine, perf);
                curTab = tab;
                tabPlayer.setTab(engine, nullptr);
                const std::array<int, pg::kMaxStrings> want = tab ? tab->engineTuning : std::array<int, pg::kMaxStrings>{};
                // a bass / 7 / 8-string track brings its native instrument (b), a 6-string track
                // the user's 6-string instrument
                const bool instChange = cmd.b >= 0 && cmd.b != cur.i(Ctl::Instrument);
                if (instChange) {
                    cur[Ctl::Instrument] = std::clamp(cmd.b, 0, pg::kNumInstruments - 1);
                    engine.setBuildOverrides(pg::BuildOverrides{}); // custom parts stay with their instrument
                    extra.radiusM = 0.0;
                }
                if (want != tuning || instChange) { tuning = want; reinitEngine(engineSampleRate > 0.0 ? engineSampleRate : 48000.0); }
                else perf.allNotesOff(engine);
                tabPlayer.setTab(engine, tab);
                tabPlayer.setPluckStyle(style());
                tabPlayer.setPickPosition(cur[Ctl::PickPos]);
                tabPlayer.setUserPalm(cur[Ctl::PalmMute]);
                gApp.tabActive.store(tab, std::memory_order_release);
                if (tab && cmd.x > 0.0) tabPlayer.seek(engine, cmd.x);
                if (tab && cmd.a) tabPlayer.play();
                break;
            }
            case CmdType::TabPlay: loop.stop(engine, perf); perf.allNotesOff(engine); tabPlayer.play(); break;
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
            const bool electric = engine.isElectric();
            double blkPeak = 0.0, blkL = 0.0, blkR = 0.0, blkV = 0.0, blkDi = 0.0;
            int sw = gApp.scopeWrite.load(std::memory_order_relaxed);

            for (UINT32 f = 0; f < toWrite; ++f) {
                tabPlayer.tick(engine);
                loop.tick(engine, perf);
                perf.tick(engine);
                double l = 0.0, r = 0.0;
                engine.stepHostSample(l, r);
                if (!std::isfinite(l) || !std::isfinite(r) || std::abs(l) > 1e6 || std::abs(r) > 1e6) {
                    engine.reset();
                    out.reset();
                    l = r = 0.0;
                }

                double oL = 0.0, oR = 0.0;
                out.process(engine, l, r, oL, oR);
                float sL = static_cast<float>(std::isfinite(oL) ? oL : 0.0);
                float sR = static_cast<float>(std::isfinite(oR) ? oR : 0.0);
                const double di = std::isfinite(out.di()) ? out.di() : 0.0;
                gApp.recorder.push(sL, sR, static_cast<float>(di));
                blkL = std::max(blkL, static_cast<double>(std::abs(sL)));
                blkR = std::max(blkR, static_cast<double>(std::abs(sR)));
                blkDi = std::max(blkDi, std::abs(di));
                if (electric) blkV = std::max(blkV, std::abs(engine.lastJackVolts()));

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

            auto keepMax = [](std::atomic<double>& a, double v) { if (v > a.load(std::memory_order_relaxed)) a.store(v, std::memory_order_relaxed); };
            keepMax(gApp.pkL, blkL);
            keepMax(gApp.pkR, blkR);
            keepMax(gApp.pkVolts, blkV);
            keepMax(gApp.pkDi, blkDi);
            gApp.playModeVis.store(static_cast<int>(perf.playMode()), std::memory_order_relaxed);
            {
                static auto lastVis = std::chrono::steady_clock::time_point{};
                if (t1 - lastVis >= std::chrono::milliseconds(16)) {
                    static pg::VibrationMeter meter;
                    meter.update(engine, std::min(1.0, std::chrono::duration<double>(t1 - lastVis).count()));
                    lastVis = t1;
                    pg::StringVisSnapshot& vs = gApp.vis.back();
                    engine.captureVis(vs);
                    for (int s = 0; s < vs.numStrings; ++s) vs.str[s].energy = meter.string(s);
                    gApp.vis.publish();
                    for (int c = 0; c < pg::kMaxStrings; ++c) gApp.stringEnergyVis[c].store(meter.course(engine, c), std::memory_order_relaxed);
                }
            }
            gApp.loopStep.store(loop.step(), std::memory_order_relaxed);
            gApp.loopPhase.store(loop.stepPhase(), std::memory_order_relaxed);
            gApp.loopPlaying.store(loop.playing(), std::memory_order_relaxed);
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
constexpr int kMinWinW = 1100;
constexpr int kMinWinH = 780;
constexpr int kTopBarH = 44;

inline RECT getTopTabBtnRect(int idx) {
    // Shown left to right: Guitar, Guitar Setup, Tab Player, Audio
    static constexpr int kWidths[4] = {72, 98, 70, 112};
    static constexpr int kPos[4] = {0, 2, 3, 1};
    int x = 196;
    for (int i = 0; i < 4; ++i) if (kPos[i] < kPos[idx]) x += kWidths[i] + 4;
    return {x, 6, x + kWidths[idx], kTopBarH};
}

inline RECT getTopStatusRect(RECT clientRc) {
    return {590, 8, clientRc.right - 28, 36};
}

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
    gApp.ui[Ctl::Instrument] = i;
    if (coursesOfIdx(i) == 6) gApp.lastSixIdx = i;
    gApp.numCourses = coursesOfIdx(i);
    gApp.engineTuning = (gApp.tab && gApp.tab->engineCourses == gApp.numCourses) ? gApp.tab->engineTuning : standardTuningOf(i);
    gApp.displayFrets.fill(0);
}
void selectInstrument(int i) {
    setUiInstrument(std::clamp(i, 0, pg::kNumInstruments - 1));
    gApp.preset.build = pg::BuildOverrides{};
    gApp.preset.tuning.fill(0);
    gApp.preset.fretboardRadiusM = 0.0;
    pushCmd(AudioCmd{CmdType::SetInstrument, gApp.ui.i(Ctl::Instrument), 0, 0, 0, {}});
}
// ---- Guitar Setup tab
pg::ui::GuitarSetup currentSetup() {
    pg::ui::GuitarSetup s;
    s.instrument = gApp.ui.i(Ctl::Instrument);
    s.notes = gApp.engineTuning;
    s.build = gApp.preset.build;
    s.fretboardRadiusM = gApp.preset.fretboardRadiusM;
    s.tremolo = gApp.ui.i(Ctl::Tremolo);
    s.fretless = gApp.ui.i(Ctl::Fretless) != 0;
    return s;
}
// Take the setup view's edits into the app state and hand them to the audio thread
void commitSetup() {
    const pg::ui::GuitarSetup& s = gApp.setupView.setup();
    if (s.instrument != gApp.ui.i(Ctl::Instrument)) return;
    const auto standard = standardTuningOf(s.instrument);
    gApp.engineTuning = s.notes;
    for (int c = 0; c < pg::kMaxStrings; ++c) gApp.preset.tuning[c] = (c < gApp.numCourses && s.notes[c] != standard[c]) ? s.notes[c] : 0;
    gApp.preset.build = s.build;
    gApp.preset.fretboardRadiusM = s.fretboardRadiusM;
    gApp.ui[Ctl::Tremolo] = s.tremolo;
    gApp.ui[Ctl::Fretless] = s.fretless;
    gApp.setupTb.back() = s;
    gApp.setupTb.publish();
    AudioCmd c{};
    c.type = CmdType::ApplySetup;
    pushCmd(c);
}
void setCtl(Ctl c, double v) {
    const pg::ui::CtlSpec s = pg::ui::ctlSpec(c);
    v = std::clamp(v, s.lo, s.hi);
    if (gApp.ui[c] == v) return;
    gApp.ui[c] = v;
    if (c == Ctl::Technique) gApp.playModeVis.store(static_cast<int>(std::lround(v)));
    pushCmd(AudioCmd{CmdType::SetCtl, pg::ui::idx(c), 0, v, 0, {}});
}
int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
// Chord shape shown on the fretboard, as this instrument plays it
void showChordShape(const pg::ChordFrets& frets) {
    gApp.displayFrets = pg::shapeForInstrument(frets, gApp.engineTuning.data(), gApp.numCourses);
    for (int s = gApp.numCourses; s < pg::kMaxStrings; ++s) gApp.displayFrets[s] = 0;
}
pg::ChordFrets& activePad() { return gApp.chords.pads[static_cast<size_t>(gApp.activeChord)]; }
void strumChordPad(int pad, bool down, double vel) {
    gApp.activeChord = std::clamp(pad, 0, pg::ChordBook::kPads - 1);
    AudioCmd c{};
    c.type = CmdType::StrumChord;
    c.a = down ? 1 : 0;
    c.x = vel;
    c.chordFrets = activePad();
    showChordShape(c.chordFrets);
    pushCmd(c);
}
// Hand the loop to the audio thread (it keeps its place when it is playing)
void sendLoop() {
    gApp.selStep = std::min(gApp.selStep, gApp.chords.numSteps - 1);
    gApp.loopSeq.back() = pg::makeSequence(gApp.chords);
    gApp.loopSeq.publish();
}
void toggleLoop() {
    const bool play = !gApp.loopPlaying.load() && gApp.chords.numSteps > 0;
    pushCmd(AudioCmd{CmdType::ChordLoop, play ? 1 : 0, 0, 0, 0, {}});
}
// A pad got a new shape: show it, let it be heard (unless the loop already plays), update the loop
void padChanged(bool strum) {
    sendLoop();
    if (strum && !gApp.loopPlaying.load()) strumChordPad(gApp.activeChord, true, 0.67);
    else showChordShape(activePad());
}
const pg::ChordShapes& shapesOf(int root, int type) {
    if (root != gApp.shapesRoot || type != gApp.shapesType) {
        gApp.shapesRoot = root;
        gApp.shapesType = type;
        gApp.shapes = (root >= 0 && type >= 0) ? pg::findChordShapes(root, type) : pg::ChordShapes{};
    }
    return gApp.shapes;
}
// The active pad among the known shapes of its chord, -1 = a hand-made one
int activeShapeIndex(const pg::ChordIdent& id) {
    const pg::ChordShapes& s = shapesOf(id.root, id.type);
    const auto it = std::find(s.list.begin(), s.list.end(), activePad());
    return it == s.list.end() ? -1 : static_cast<int>(it - s.list.begin());
}
void chordEditorCommand(HWND hwnd, Ctl c, int option, bool right) {
    pg::ChordBook& b = gApp.chords;
    const pg::ChordIdent id = pg::identifyChord(activePad());
    switch (c) {
    case Ctl::ChordRoot: case Ctl::ChordKind: {
        const int root = c == Ctl::ChordRoot ? option : id.root >= 0 ? id.root : std::max(0, id.bass);
        const int type = c == Ctl::ChordKind ? option : std::max(0, id.type);
        const pg::ChordShapes& s = shapesOf(root, type);
        if (s.list.empty()) return;
        activePad() = s.list[static_cast<size_t>(s.best)];
        padChanged(true);
        return;
    }
    case Ctl::ShapePrev: case Ctl::ShapeNext: {
        const pg::ChordShapes& s = shapesOf(id.root, id.type);
        const int n = static_cast<int>(s.list.size()), at = activeShapeIndex(id);
        if (n == 0) return;
        activePad() = s.list[static_cast<size_t>(at < 0 ? s.best : (at + (c == Ctl::ShapeNext ? 1 : n - 1)) % n)];
        padChanged(true);
        return;
    }
    case Ctl::ChordHear: strumChordPad(gApp.activeChord, !right, 0.67); return;
    case Ctl::KeyFill: {
        const int r = gApp.view.popupPads(hwnd);
        if (r <= 0) return;
        if (r == 1) b.pads = pg::ChordBook::openChords();
        else b.fillFromKey((r - 2) % 12, r >= 14);
        padChanged(false);
        return;
    }
    case Ctl::LoopStep:
        if (right) { b.removeStep(option); gApp.selStep = -1; sendLoop(); return; }
        gApp.selStep = gApp.selStep == option ? -1 : option;
        return;
    case Ctl::LoopAdd:
        if (b.addStep(gApp.activeChord, b.numSteps ? b.steps[b.numSteps - 1].beats : 4)) gApp.selStep = b.numSteps - 1;
        sendLoop();
        return;
    case Ctl::LoopBeats:
        if (gApp.selStep < 0 || gApp.selStep >= b.numSteps) return;
        b.steps[gApp.selStep].beats = pg::ui::kLoopBeats[option];
        sendLoop();
        return;
    case Ctl::LoopLeft: case Ctl::LoopRight:
        gApp.selStep = b.moveStep(gApp.selStep, c == Ctl::LoopLeft ? -1 : 1);
        sendLoop();
        return;
    case Ctl::LoopRemove: b.removeStep(gApp.selStep); sendLoop(); return;
    case Ctl::LoopClear: b.numSteps = 0; sendLoop(); return;
    default: return;
    }
}
// The user's pads and loop are kept between runs, next to the audio settings
std::filesystem::path chordsPath() { return pg::audio::defaultSettingsPath().replace_filename(L"chords.json"); }
void saveChords() {
    loopFromModel(gApp.ui, gApp.chords);
    std::error_code ec;
    std::filesystem::create_directories(chordsPath().parent_path(), ec);
    std::ofstream f(chordsPath(), std::ios::binary);
    f << "{\n  \"chords\": " << pg::chordBookToJson(gApp.chords) << "\n}\n";
}
void loadChords() {
    std::ifstream f(chordsPath(), std::ios::binary);
    if (!f) return;
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    pg::GuitarPreset p;
    if (text.size() < 65536 && pg::presetFromJson(text, p) && p.hasChords) gApp.chords = p.chords;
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
    // native bass / 7 / 8-string tracks need their instrument; 6-string tracks the user's guitar
    int inst = gApp.ui.i(Ctl::Instrument);
    if (tab->nativeInstrument != pg::InstrumentType::Count) inst = static_cast<int>(tab->nativeInstrument);
    else if (coursesOfIdx(inst) != 6) inst = gApp.lastSixIdx;
    c.b = inst;
    if (gApp.tab) gApp.retiredTabs.push_back(std::move(gApp.tab));
    gApp.tab = std::move(tab);
    if (inst != gApp.ui.i(Ctl::Instrument)) { // custom parts stay with their instrument
        gApp.preset.build = pg::BuildOverrides{};
        gApp.preset.tuning.fill(0);
        gApp.preset.fretboardRadiusM = 0.0;
    }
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

// ---- JSON presets (roadmap 2.4) ----------------------------------------------------------
std::string narrowUtf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(std::max(0, n)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

// Current app settings as a preset (fields the app has no control for keep the last preset's)
pg::GuitarPreset currentPreset() {
    pg::GuitarPreset p = gApp.preset;
    gApp.ui[Ctl::Technique] = gApp.playModeVis.load();
    presetFromModel(gApp.ui, p);
    p.hasChords = true;
    p.chords = gApp.chords;
    loopFromModel(gApp.ui, p.chords);
    p.solver = pg::StringSolverType::ModalSav;
    p.irPath = gApp.engine->bodyIrSlot().path();
    return p;
}

void applyPresetUi(HWND hwnd, const pg::GuitarPreset& pr) {
    gApp.preset = pr;
    setUiInstrument(static_cast<int>(pr.instrument));
    gApp.engineTuning = standardTuningOf(gApp.ui.i(Ctl::Instrument));
    for (int c = 0; c < gApp.numCourses; ++c) if (pr.tuning[c] > 0) gApp.engineTuning[c] = pr.tuning[c];
    modelFromPreset(pr, gApp.ui);
    if (pr.hasChords) { gApp.chords = pr.chords; sendLoop(); }
    gApp.playModeVis.store(pr.playMode);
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
    setCtl(Ctl::BodyOut, 1);
}

// ---- Recording ----
void stopRecording(HWND hwnd) {
    const bool usable = gApp.recorder.stop();
    if (!usable) { gApp.recorder.discard(); return; }
    wchar_t file[MAX_PATH * 4] = L"Guitar take.wav";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrTitle = gApp.recordDi ? L"Save the take (the dry DI goes next to it as \"... DI.wav\")" : L"Save the take";
    ofn.lpstrFilter = L"WAV, 24 bit (*.wav)\0*.wav\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file));
    ofn.lpstrDefExt = L"wav";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (GetSaveFileNameW(&ofn)) {
        const std::filesystem::path to(file);
        std::filesystem::path toDi = to;
        toDi.replace_filename(to.stem().wstring() + L" DI.wav");
        constexpr DWORD kFlags = MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING;
        bool ok = MoveFileExW(gApp.recorder.main.path.c_str(), to.c_str(), kFlags) != 0;
        if (gApp.recordDi) ok = MoveFileExW(gApp.recorder.di.path.c_str(), toDi.c_str(), kFlags) != 0 && ok;
        if (!ok) { // keep the take where it is
            MessageBoxW(hwnd, (L"Could not write there. The take is still in:\n" + gApp.recorder.main.path.wstring()).c_str(), L"Record", MB_ICONERROR);
            return;
        }
        if (gApp.recorder.lostFrames()) MessageBoxW(hwnd, L"Saved, but the disk was too slow at some point: the take has a gap.", L"Record", MB_ICONWARNING);
    }
    gApp.recorder.discard();
}
void toggleRecording(HWND hwnd) {
    if (gApp.recorder.active()) { stopRecording(hwnd); return; }
    const double rate = gApp.audioRate.load();
    if (rate <= 0.0 || !gApp.recorder.start(rate))
        MessageBoxW(hwnd, L"Recording needs a running audio device and a writable temp folder.", L"Record", MB_ICONWARNING);
    gApp.recordDi = false;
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

struct UiCache {
    HDC memDc = nullptr;
    HBITMAP memBmp = nullptr;
    HGDIOBJ oldBmp = nullptr;
    int bmpW = 0, bmpH = 0;

    pg::look::Fonts fonts;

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
        fonts.clear();
    }
};

static UiCache gUi;

void paintTopNavBar(HDC hdc, const RECT& rc) {
    using namespace pg::look;
    Gdiplus::Graphics g(hdc);
    Painter p(g, gUi.fonts);
    p.text(RectF(28, 0, 160, kTopBarH), L"PhysicalGuitar", Type::Title, ink());
    const POINT mouse = gApp.mouse;
    static constexpr const wchar_t* kTabs[4] = {L"Guitar", L"Tab Player", L"Audio", L"Guitar Setup"};
    p.hline(0, static_cast<float>(rc.right), kTopBarH - 1);
    for (int i = 0; i < 4; ++i) {
        const RECT tr = getTopTabBtnRect(i);
        St st;
        st.hover = PtInRect(&tr, mouse) != 0;
        p.tab(toF(tr), kTabs[i], gApp.activeTab == i, st);
        static constexpr const wchar_t* kTabTips[4] = {
            L"Play the guitar, choose how it is played and set its sound.", L"Open Guitar Pro tabs and let the guitar play them.",
            L"Choose the sound output and the MIDI keyboard.", L"Build your own guitar: strings, tuning, neck, body and pickups."};
        if (st.hover) gApp.tip = {toF(tr), kTabs[i], kTabTips[i], {}};
        if (i == 1 && gApp.tabPlaying.load(std::memory_order_relaxed)) // a tab is playing
            p.arrow(static_cast<float>(tr.left) + 3, 0.5f * static_cast<float>(tr.top + tr.bottom), 2, amber(), 3.5f);
    }

    // What the sound goes through; a click opens the Audio page
    const auto st = gApp.audioCtrl.getStatus();
    const RECT rs = getTopStatusRect(rc);
    const bool hover = PtInRect(&rs, mouse) != 0;
    if (hover) gApp.tip = {toF(rs), L"Sound output", L"Where the sound goes, how busy the processor is, and the MIDI input. Click to change them.", {}};
    std::wstring dev = st.activeDeviceName;
    if (dev.size() > 34) dev = dev.substr(0, 32) + L"\u2026";
    std::wstring s = st.active ? dev + fmt(L", %.4g kHz     CPU %.0f%%", st.sampleRate / 1000.0, gApp.cpuPct.load()) : std::wstring(L"No audio output");
    if (!gApp.midiDeviceNameW.empty()) s += L"     MIDI: " + gApp.midiDeviceNameW;
    p.text(toF(rs), s, Type::Label, !st.active ? red() : hover ? ink() : dim(), Align::Right);
}

// Displayed peaks: jump up at once, fall 20 dB/s
void updateMeters() {
    const int64_t now = steadyNs();
    const double fall = std::pow(10.0, -std::clamp((now - gApp.holdNs) * 1e-9, 0.0, 1.0));
    gApp.holdNs = now;
    auto step = [&](double& hold, std::atomic<double>& a) { hold = std::max(hold * fall, a.exchange(0.0, std::memory_order_relaxed)); };
    step(gApp.holdL, gApp.pkL);
    step(gApp.holdR, gApp.pkR);
    step(gApp.holdVolts, gApp.pkVolts);
    step(gApp.holdDi, gApp.pkDi);
}

void paintGuitarTab(HDC hdc, const RECT& area) {
    updateMeters();
    gApp.ui[Ctl::Technique] = gApp.playModeVis.load(std::memory_order_relaxed); // MIDI keyswitches change it too
    gApp.vis.acquire();
    pg::ui::GuitarLive live;
    live.vis = &gApp.vis.front();
    double energy[pg::kMaxStrings];
    const bool tab = gApp.tabPlaying.load(std::memory_order_relaxed);
    const bool looping = gApp.loopPlaying.load(std::memory_order_relaxed) && gApp.chords.numSteps > 0;
    if (gApp.chordEdit) showChordShape(activePad());
    else if (looping) { // the board follows the loop
        const int st = std::clamp(gApp.loopStep.load(std::memory_order_relaxed), 0, gApp.chords.numSteps - 1);
        showChordShape(gApp.chords.pads[static_cast<size_t>(gApp.chords.steps[st].pad)]);
    }
    const bool chuck = gApp.playModeVis.load(std::memory_order_relaxed) == static_cast<int>(pg::PlayMode::DeadNote);
    for (int s = 0; s < pg::kMaxStrings; ++s) {
        energy[s] = gApp.stringEnergyVis[s].load(std::memory_order_relaxed);
        live.frets[s] = tab ? std::max(0, gApp.tabFrets[s].load(std::memory_order_relaxed)) : gApp.displayFrets[s];
        // a ringing string shows where it is really stopped (keyboard, MIDI, slides, hammer-ons). One that
        // was let go or that the chord leaves out does not: the finger is gone while the string dies away
        if (!tab && !gApp.chordEdit && energy[s] > pg::VibrationMeter::kRinging && live.vis->numCourses == gApp.numCourses)
            for (int k = 0; k < live.vis->numStrings; ++k)
                if (live.vis->courseOf[k] == s) {
                    if (!live.vis->str[k].muted || (chuck && live.frets[s] >= 0)) live.frets[s] = live.vis->str[k].speakingFret;
                    break;
                }
        if (s < gApp.numCourses) live.openNotes[s] = pg::tab::midiNoteName(gApp.engineTuning[s]);
    }
    live.energy = energy;
    live.numCourses = gApp.numCourses;
    live.activeChord = gApp.activeChord;
    live.chords = &gApp.chords;
    live.selStep = gApp.selStep;
    if (gApp.chordEdit) {
        live.ident = pg::identifyChord(activePad());
        live.shapeIdx = activeShapeIndex(live.ident);
        live.numShapes = static_cast<int>(gApp.shapes.list.size());
    }
    if (looping) {
        live.playStep = std::clamp(gApp.loopStep.load(std::memory_order_relaxed), 0, gApp.chords.numSteps - 1);
        live.playPhase = gApp.loopPhase.load(std::memory_order_relaxed);
    }
    live.scope = gApp.scopeBuf;
    live.scopeRing = AppState::kScopeN;
    live.scopeN = AppState::kScopeShown;
    live.scopeStart = (gApp.scopeWrite.load(std::memory_order_relaxed) + AppState::kScopeN - AppState::kScopeShown) % AppState::kScopeN;
    live.peakL = gApp.holdL;
    live.peakR = gApp.holdR;
    live.lineVolts = gApp.holdVolts;
    live.linePeak = gApp.holdDi;
    live.recordSec = gApp.recorder.active() ? gApp.recorder.seconds() : -1.0;
    live.irName = gApp.engine->bodyIrSlot().hasIr() ? gApp.engine->bodyIrSlot().name() : std::string();
    if (gApp.tab)
        live.tabStatus = (gApp.titleW.empty() ? gApp.fileName : gApp.titleW) + L"  " +
                         fmtTime(getSmoothTabTime()) + L" / " + fmtTime(gApp.tab->duration);
    else
        live.tabStatus = L"Drop a Guitar Pro file here, or Ctrl+O";
    live.tabPlaying = tab;
    gApp.view.layout(area, gApp.ui, live, gApp.chordEdit, gApp.strip);
    gApp.view.paint(hdc, gUi.fonts, gApp.ui, live);
    if (!gApp.tip && !gApp.draggingStrum) gApp.tip = gApp.view.tip(gApp.ui, live);
}

void paintTo(HDC hdc, const RECT& rc) {
    HBRUSH bg = CreateSolidBrush(pg::look::ref(pg::look::ground()));
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);
    gApp.tip = {};
    paintTopNavBar(hdc, rc);

    const RECT area = {0, kTopBarH, rc.right, rc.bottom};
    if (gApp.activeTab == 2) {
        gApp.audioView.paint(hdc, area, gUi.fonts,
                             gApp.audioCtrl.getStatus(),
                             gApp.masterPeak.load(std::memory_order_relaxed));
        if (!gApp.tip) gApp.tip = gApp.audioView.tip();
    } else if (gApp.activeTab == 1) {
        gApp.tabView.paint(hdc, area, gUi.fonts,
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
        if (!gApp.tip) gApp.tip = gApp.tabView.tip(gApp.tabPlaying.load(std::memory_order_relaxed));
    } else if (gApp.activeTab == 3) {
        gApp.setupView.sync(currentSetup());
        gApp.setupView.paint(hdc, area, gUi.fonts);
        if (!gApp.tip) gApp.tip = gApp.setupView.tip();
    } else {
        paintGuitarTab(hdc, area);
    }
    gApp.tooltip.track(gApp.tip, GetTickCount64());
    if (gApp.tooltip.shown()) {
        Gdiplus::Graphics g(hdc);
        pg::look::Painter p(g, gUi.fonts);
        gApp.tooltip.paint(p, pg::look::toF(rc));
    }
}

void paintUI(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdcWin = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    if (HDC hdc = gUi.ensureBackbuffer(hdcWin, rc.right, rc.bottom)) {
        paintTo(hdc, rc);
        BitBlt(hdcWin, 0, 0, rc.right, rc.bottom, hdc, 0, 0, SRCCOPY);
    }
    EndPaint(hwnd, &ps);
}

// Two rows of piano keys: Z..M from C3, Q..P from C4; the digits are the upper row's black keys
int vkToMidi(WPARAM vk) {
    switch (vk) {
    case 'Z': return 48; case 'S': return 49; case 'X': return 50; case 'D': return 51;
    case 'C': return 52; case 'V': return 53; case 'G': return 54; case 'B': return 55;
    case 'H': return 56; case 'N': return 57; case 'J': return 58; case 'M': return 59;
    case 'Q': return 60; case '2': return 61; case 'W': return 62; case '3': return 63;
    case 'E': return 64; case 'R': return 65; case '5': return 66; case 'T': return 67;
    case '6': return 68; case 'Y': return 69; case '7': return 70; case 'U': return 71;
    case 'I': return 72; case '9': return 73; case 'O': return 74; case '0': return 75;
    case 'P': return 76;
    default: return -1;
    }
}
// Relaxed playing; the Touch slider and Shift do the rest
constexpr double kKeyVel = 0.62, kHardVel = 0.90;

void releaseHeldKeys() {
    for (int& n : gApp.keyNote) {
        if (n) pushCmd(AudioCmd{CmdType::NoteOff, n - 1, 0, 0, 0, {}});
        n = 0;
    }
    pushCmd(AudioCmd{CmdType::SetPitchBend, 0, 0, 0.0, 0, {}});
}

// Mouse on the Guitar tab
void guitarMouseDown(HWND hwnd, int mx, int my, bool right) {
    using Kind = pg::ui::GuitarHit::Kind;
    const pg::ui::GuitarHit h = gApp.view.hit(mx, my, gApp.displayFrets);
    if (h.kind == Kind::Fret && gApp.chordEdit) { // chord builder: fingers go where you click
        if (gApp.numCourses != 6) return;         // shapes are written for six strings
        int& f = activePad()[static_cast<size_t>(h.course)];
        if (h.fret == 0 || right) f = f < 0 ? 0 : -1;
        else f = f == h.fret ? 0 : std::min(h.fret, pg::kMaxChordFret);
        if (f >= 0 && !gApp.loopPlaying.load()) pushCmd(AudioCmd{CmdType::PluckStringFret, h.course, f, kKeyVel, 0, {}});
        padChanged(false);
        return;
    }
    if (h.kind == Kind::Fret || h.kind == Kind::Strum) {
        gApp.draggingStrum = true;
        gApp.lastStrumString = h.course;
        gApp.lastStrumNs = steadyNs();
        SetCapture(hwnd);
        if (h.kind == Kind::Fret) gApp.displayFrets[h.course] = h.fret;
        else setCtl(Ctl::PickPos, h.posNorm); // you hear the string where you touch it
        if (h.fret >= 0) pushCmd(AudioCmd{CmdType::PluckStringFret, h.course, h.fret, right ? kHardVel : kKeyVel, 0, {}});
        return;
    }
    if (h.kind == Kind::Pick) {
        if (right) { setCtl(Ctl::PickPos, pg::ui::ctlSpec(Ctl::PickPos).def); return; }
        gApp.draggingKnob = Ctl::PickPos;
        gApp.draggingPick = true;
        gApp.view.setActive(Ctl::PickPos);
        SetCapture(hwnd);
        return;
    }
    if (h.kind != Kind::Control) return;
    switch (h.ctl) {
    case Ctl::Instrument: selectInstrument(h.option); return;
    case Ctl::Chord:
        if (gApp.chordEdit && gApp.loopPlaying.load()) { gApp.activeChord = h.option; return; } // edit under the running loop
        strumChordPad(h.option, !right, kKeyVel + 0.05); return;
    case Ctl::LoopPlay: toggleLoop(); return;
    case Ctl::ChordEdit:
        gApp.chordEdit = !gApp.chordEdit;
        showChordShape(activePad());
        if (!gApp.chordEdit) saveChords();
        return;
    case Ctl::Scope: gApp.strip = static_cast<pg::ui::Strip>(h.option); return;
    case Ctl::TabStrip: gApp.activeTab = 1; return;
    case Ctl::Record: toggleRecording(hwnd); return;
    case Ctl::PresetOpen: openPresetDialog(hwnd, false); return;
    case Ctl::PresetSave: openPresetDialog(hwnd, true); return;
    case Ctl::LoadIr:
        if (right) gApp.engine->bodyIrSlot().clear();
        else openBodyIrDialog(hwnd);
        return;
    default: break;
    }
    if (h.ctl > Ctl::NumValues) { chordEditorCommand(hwnd, h.ctl, h.option, right); return; }
    const pg::ui::CtlSpec s = pg::ui::ctlSpec(h.ctl);
    if (right) { setCtl(h.ctl, s.def); return; } // right-click: back to the default
    switch (s.kind) {
    case pg::ui::CtlKind::Segments: setCtl(h.ctl, s.opts[h.option].val); break;
    case pg::ui::CtlKind::Toggle: setCtl(h.ctl, gApp.ui[h.ctl] > 0.5 ? 0.0 : 1.0); break;
    case pg::ui::CtlKind::Select: setCtl(h.ctl, gApp.view.popup(hwnd, h.ctl, gApp.ui[h.ctl])); break;
    case pg::ui::CtlKind::Slider: { // a knob: drag up or down; a double click = default
        const int64_t now = steadyNs();
        const bool twice = gApp.lastKnob == h.ctl && now - gApp.lastKnobNs < GetDoubleClickTime() * 1000000LL;
        gApp.lastKnob = twice ? Ctl::Count : h.ctl;
        gApp.lastKnobNs = now;
        if (twice) { setCtl(h.ctl, s.def); break; }
        gApp.draggingKnob = h.ctl;
        gApp.dragNorm = pg::ui::GuitarView::toNorm(s, gApp.ui[h.ctl]);
        gApp.dragY = my;
        gApp.view.setActive(h.ctl);
        SetCapture(hwnd);
        break;
    }
    default: break;
    }
}

void guitarMouseMove(int mx, int my) {
    using Kind = pg::ui::GuitarHit::Kind;
    gApp.view.setHover(mx, my);
    if (gApp.draggingPick) {
        const pg::ui::CtlSpec s = pg::ui::ctlSpec(Ctl::PickPos);
        setCtl(Ctl::PickPos, std::clamp(gApp.view.pickPosAt(mx), s.lo, s.hi));
        return;
    }
    if (gApp.draggingKnob != Ctl::Count) {
        const double px = (GetKeyState(VK_SHIFT) & 0x8000) ? 1000.0 : 190.0; // travel for the whole range
        gApp.dragNorm = std::clamp(gApp.dragNorm + (gApp.dragY - my) / px, 0.0, 1.0);
        if (my != gApp.dragY) {
            gApp.lastKnob = Ctl::Count; // turned, so the next click is not a double one
            setCtl(gApp.draggingKnob, pg::ui::GuitarView::fromNorm(pg::ui::ctlSpec(gApp.draggingKnob), gApp.dragNorm));
        }
        gApp.dragY = my;
        return;
    }
    if (!gApp.draggingStrum) return;
    const pg::ui::GuitarHit h = gApp.view.hit(mx, my, gApp.displayFrets);
    if ((h.kind != Kind::Fret && h.kind != Kind::Strum) || h.course == gApp.lastStrumString) return;
    // a quick mouse reports only some of the strings it crossed: play all of them; faster = harder
    const int64_t now = steadyNs();
    const int dir = h.course > gApp.lastStrumString ? 1 : -1, n = std::abs(h.course - gApp.lastStrumString);
    const double perString = (now - gApp.lastStrumNs) * 1e-9 / n;
    const double vel = std::clamp(0.80 - 2.5 * perString, 0.45, 0.80);
    gApp.lastStrumNs = now;
    for (int s = gApp.lastStrumString + dir;; s += dir) {
        int fret = gApp.displayFrets[s];
        if (h.kind == Kind::Fret) fret = gApp.displayFrets[s] = h.fret;
        if (fret >= 0) pushCmd(AudioCmd{CmdType::PluckStringFret, s, fret, vel, 0, {}});
        if (s == h.course) break;
    }
    gApp.lastStrumString = h.course;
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
        if (gApp.setupView.takeCommit()) commitSetup();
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
        if (gApp.recorder.active()) {
            gApp.recorder.drain();
            if (isElecIdx(gApp.ui.i(Ctl::Instrument)) && gApp.ui.i(Ctl::OutMode) == 1) gApp.recordDi = true;
            if (gApp.recorder.nearlyFull() || std::abs(gApp.audioRate.load() - gApp.recorder.rate()) > 1.0) stopRecording(hwnd);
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
        gApp.tooltip.dismiss();

        auto inRect = [&](RECT r) { return PtInRect(&r, pt) != 0; };

        // Top navigation tab buttons
        for (int i = 0; i < 4; ++i) {
            if (inRect(getTopTabBtnRect(i))) {
                if (gApp.activeTab == 3) gApp.setupView.leave();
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
                if (gApp.activeTab == 3) gApp.setupView.leave();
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

        if (gApp.activeTab == 3) {
            const auto act = gApp.setupView.onMouseDown(hwnd, mx, my, rightBtn);
            using SA = pg::ui::SetupAction;
            if (act == SA::SelectInstrument) selectInstrument(gApp.setupView.chosenInstrument());
            else if (act != SA::None && gApp.setupView.flush()) commitSetup();
            if (act == SA::LoadPreset || act == SA::SavePreset) openPresetDialog(hwnd, act == SA::SavePreset);
            if (act == SA::Strum) pushCmd(AudioCmd{CmdType::StrumOpen, 0, 0, kKeyVel + 0.05, 0, {}});
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        guitarMouseDown(hwnd, mx, my, rightBtn);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int mx = static_cast<short>(LOWORD(lp));
        int my = static_cast<short>(HIWORD(lp));
        gApp.mouse = {mx, my};
        if (!gApp.mouseTracked) {
            TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, hwnd, 0};
            gApp.mouseTracked = TrackMouseEvent(&t) != 0;
        }
        if (gApp.activeTab == 2) {
            gApp.audioView.onMouseMove(mx, my);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        if (gApp.activeTab == 1) {
            const bool needRepaint = gApp.tabView.isDragging() || gApp.tabView.speedMenuOpen;
            auto act = gApp.tabView.onMouseMove(mx, my, gApp.song.get(), gApp.tab.get());
            applyTabViewAction(hwnd, act);
            if (needRepaint) InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (gApp.activeTab == 3) {
            gApp.setupView.onMouseMove(mx, my);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        guitarMouseMove(mx, my);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE: // nothing is under the mouse any more
        gApp.mouseTracked = false;
        gApp.mouse = {-1, -1};
        gApp.view.setHover(-1, -1);
        gApp.audioView.onMouseMove(-1, -1);
        gApp.tabView.onMouseLeave();
        if (!gApp.setupView.isDragging()) gApp.setupView.onMouseMove(-1, -1);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP: {
        gApp.draggingStrum = false;
        gApp.draggingKnob = Ctl::Count;
        gApp.draggingPick = false;
        gApp.view.setActive(Ctl::Count);
        if (gApp.activeTab == 3) {
            gApp.setupView.onMouseUp();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (gApp.activeTab == 1) {
            auto act = gApp.tabView.onMouseUp(gApp.song.get(), gApp.tab.get());
            applyTabViewAction(hwnd, act);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        ReleaseCapture();
        return 0;
    }
    case WM_KILLFOCUS: // their key-up goes to another window
        releaseHeldKeys();
        return 0;
    case WM_SYSKEYDOWN:
        // F10 arrives as a system key (menu activation): route it to the technique keys (Dead Note)
        if (wp != VK_F10) break;
        [[fallthrough]];
    case WM_KEYDOWN: {
        if (gApp.activeTab == 3 && gApp.setupView.isEditing()) { // a value is being typed (WM_CHAR)
            gApp.setupView.onKeyDown(wp);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (lp & (1 << 30)) return 0; // Ignore key auto-repeat
        if (wp == 'O' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if (GetKeyState(VK_SHIFT) & 0x8000) openPresetDialog(hwnd, false); // Ctrl+Shift+O: preset
            else openTabDialog(hwnd);
            return 0;
        }
        if (wp == 'S' && (GetKeyState(VK_CONTROL) & 0x8000)) { openPresetDialog(hwnd, true); return 0; }
        if (wp == VK_TAB && (GetKeyState(VK_CONTROL) & 0x8000)) {
            static constexpr int kNextTab[4] = {3, 2, 0, 1}; // in the order shown
            if (gApp.activeTab == 3) gApp.setupView.leave();
            gApp.activeTab = kNextTab[gApp.activeTab];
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
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0, shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (ctrl) {
            if (wp >= '0' && wp <= '9') selectInstrument(wp == '0' ? 9 : static_cast<int>(wp - '1'));
            else if (wp == 'P') gApp.strip = gApp.strip == pg::ui::Strip::SideView ? pg::ui::Strip::Waveform : pg::ui::Strip::SideView;
            else if (wp == 'F') setCtl(Ctl::Fretless, gApp.ui[Ctl::Fretless] > 0.5 ? 0.0 : 1.0);
            else if (wp == 'L') setCtl(Ctl::OutMode, gApp.ui[Ctl::OutMode] > 0.5 ? 0.0 : 1.0);
            else if (wp == 'R') toggleRecording(hwnd);
            else if (wp == VK_SPACE) toggleLoop();
            return 0;
        }
        if (wp >= VK_F1 && wp <= VK_F12) {
            setCtl(Ctl::Technique, static_cast<double>(wp - VK_F1));
            return 0;
        }
        if (wp == VK_SPACE) {
            if (gApp.activeTab == 1 && gApp.tab) {
                tabTogglePlay();
                return 0;
            }
            // down, up, down... while you keep strumming; a pause starts over with a downstroke
            const int64_t now = steadyNs();
            if (gApp.ui.i(Ctl::StrumAlt) == 0 || now - gApp.lastSpaceNs > 1000000000) gApp.spaceDown = true;
            strumChordPad(gApp.activeChord, gApp.spaceDown, shift ? kHardVel : kKeyVel + 0.05);
            gApp.spaceDown = !gApp.spaceDown;
            gApp.lastSpaceNs = now;
            return 0;
        }
        if (wp == VK_UP || wp == VK_DOWN) {
            pushCmd(AudioCmd{CmdType::SetPitchBend, 0, 0, wp == VK_UP ? 2.0 : -1.0, 0, {}});
            return 0;
        }
        if ((wp == VK_LEFT || wp == VK_RIGHT) && gApp.activeTab == 0) { // next chord under the hand; Space plays it
            constexpr int n = pg::ChordBook::kPads;
            gApp.activeChord = (gApp.activeChord + (wp == VK_RIGHT ? 1 : n - 1)) % n;
            showChordShape(activePad());
            return 0;
        }
        const int midi = vkToMidi(wp);
        if (midi >= 0 && wp < gApp.keyNote.size()) {
            gApp.keyNote[wp] = midi + 1;
            pushCmd(AudioCmd{CmdType::NoteOn, midi, 0, shift ? kHardVel : kKeyVel, 0, {}});
        }
        return 0;
    }
    case WM_CHAR:
        if (gApp.activeTab == 3 && gApp.setupView.isEditing()) {
            gApp.setupView.onChar(static_cast<wchar_t>(wp));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_KEYUP: {
        if (wp == VK_UP || wp == VK_DOWN) {
            pushCmd(AudioCmd{CmdType::SetPitchBend, 0, 0, 0.0, 0, {}});
            return 0;
        }
        if (wp < gApp.keyNote.size() && gApp.keyNote[wp]) {
            pushCmd(AudioCmd{CmdType::NoteOff, gApp.keyNote[wp] - 1, 0, 0, 0, {}});
            gApp.keyNote[wp] = 0;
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
            return 0;
        }
        if (gApp.activeTab == 3) {
            gApp.setupView.onMouseWheel(pt.x, pt.y, GET_WHEEL_DELTA_WPARAM(wp), (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        const pg::ui::GuitarHit h = gApp.view.hit(pt.x, pt.y, gApp.displayFrets);
        if (h.kind == pg::ui::GuitarHit::Kind::Control && h.ctl < Ctl::NumValues) { // fine adjustment
            const pg::ui::CtlSpec s = pg::ui::ctlSpec(h.ctl);
            if (s.kind == pg::ui::CtlKind::Slider)
                setCtl(h.ctl, pg::ui::GuitarView::fromNorm(s, pg::ui::GuitarView::toNorm(s, gApp.ui[h.ctl]) + ((GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) ? 0.005 : 0.02) * GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA));
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && gApp.activeTab == 0) {
            POINT q{};
            GetCursorPos(&q);
            ScreenToClient(hwnd, &q);
            if (gApp.draggingPick || gApp.view.hit(q.x, q.y, gApp.displayFrets).kind == pg::ui::GuitarHit::Kind::Pick) {
                SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32644 /* size left-right */)));
                return TRUE;
            }
        }
        break;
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
        saveChords();
        gApp.running.store(false);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

// PhysicalGuitarApp --snapshot out.png [--size WxH] [--view 0|1|2|3] [--instrument N] [--line-out] [--chords] [--side-view] [--click X,Y] [--shift-click X,Y] [--hover X,Y] [--tab file.gp5]
// Paints one frame to a PNG with no window and no sound (documentation, layout checks).
int snapshot(int argc, LPWSTR* argv) {
    int w = kWinW, h = kWinH, inst = 3;
    struct Click { int x, y; bool shift; };
    std::vector<Click> clicks;
    POINT hover{-1, -1};
    for (int i = 3; i < argc; ++i) {
        const std::wstring k = argv[i];
        if (k == L"--line-out") { gApp.ui[Ctl::OutMode] = 0; continue; }
        if (k == L"--chords") { gApp.chordEdit = true; gApp.selStep = 1; continue; }
        if (k == L"--side-view") { gApp.strip = pg::ui::Strip::SideView; continue; }
        if (i + 1 >= argc) break;
        const wchar_t* v = argv[++i];
        if (k == L"--click" || k == L"--shift-click") { int x = 0, y = 0; if (swscanf_s(v, L"%d,%d", &x, &y) == 2) clicks.push_back({x, y, k == L"--shift-click"}); }
        else if (k == L"--hover") { int x = 0, y = 0; if (swscanf_s(v, L"%d,%d", &x, &y) == 2) hover = {x, y}; }
        else if (k == L"--size") swscanf_s(v, L"%dx%d", &w, &h);
        else if (k == L"--view") gApp.activeTab = std::clamp(_wtoi(v), 0, 3);
        else if (k == L"--instrument") inst = std::clamp(_wtoi(v), 0, pg::kNumInstruments - 1);
        else if (k == L"--tab") { const int keep = gApp.activeTab; loadTabFile(nullptr, v); gApp.activeTab = keep; }
    }
    w = std::clamp(w, 640, 4096);
    h = std::clamp(h, 480, 4096);
    setUiInstrument(inst);
    showChordShape(activePad());
    // a strummed chord, 120 ms in, through the real engine
    pg::GuitarEngine& e = *gApp.engine;
    pg::PerformanceLayer perf;
    auto out = std::make_unique<pg::OutputStage>();
    e.init(static_cast<pg::InstrumentType>(inst), 48000.0);
    perf.init(48000.0);
    out->setElectricOutput(static_cast<pg::ElectricOutput>(gApp.ui.i(Ctl::OutMode)));
    out->init(48000.0);
    perf.strumCourses(e, gApp.displayFrets, true, 28.0, 0.65, pg::PluckStyle::MediumPick);
    int sw = 0;
    pg::VibrationMeter meter;
    for (int i = 0; i < 5760; ++i) {
        if (i % 480 == 0) meter.update(e, 0.01);
        perf.tick(e);
        double l = 0.0, r = 0.0, oL = 0.0, oR = 0.0;
        e.stepHostSample(l, r);
        out->process(e, l, r, oL, oR);
        gApp.pkL.store(std::max(gApp.pkL.load(), std::abs(oL)));
        gApp.pkR.store(std::max(gApp.pkR.load(), std::abs(oR)));
        gApp.pkDi.store(std::max(gApp.pkDi.load(), std::abs(out->di())));
        gApp.pkVolts.store(std::max(gApp.pkVolts.load(), std::abs(e.lastJackVolts())));
        if ((i & 1) == 0) { gApp.scopeBuf[sw] = static_cast<float>(0.5 * (oL + oR)); sw = (sw + 1) % AppState::kScopeN; }
    }
    gApp.scopeWrite.store(sw);
    pg::StringVisSnapshot& vs = gApp.vis.back();
    e.captureVis(vs);
    for (int s = 0; s < vs.numStrings; ++s) vs.str[s].energy = meter.string(s);
    gApp.vis.publish();
    for (int c = 0; c < e.numCourses(); ++c) gApp.stringEnergyVis[c].store(meter.course(e, c));

    HDC screen = GetDC(nullptr);
    HDC hdc = gUi.ensureBackbuffer(screen, w, h);
    ReleaseDC(nullptr, screen);
    if (!hdc) return 1;
    paintTo(hdc, RECT{0, 0, w, h});
    for (const Click& c : clicks) { // Guitar tab: the mouse only rests there
        if (gApp.activeTab == 0) gApp.view.setHover(c.x, c.y);
        if (gApp.activeTab == 1) {
            applyTabViewAction(nullptr, gApp.tabView.onMouseDown(c.x, c.y, false, c.shift, gApp.song.get(), gApp.tab.get(), gApp.tabLiveSpeed.load()));
            applyTabViewAction(nullptr, gApp.tabView.onMouseUp(gApp.song.get(), gApp.tab.get()));
        }
        if (gApp.activeTab == 2) { gApp.audioView.onMouseDown(c.x, c.y); gApp.audioView.onMouseMove(c.x, c.y + 60); }
        paintTo(hdc, RECT{0, 0, w, h});
    }
    if (hover.x >= 0) { // the mouse rests there until the tooltip comes up
        gApp.mouse = hover;
        gApp.view.setHover(hover.x, hover.y);
        gApp.audioView.onMouseMove(hover.x, hover.y);
        gApp.tabView.onMouseMove(hover.x, hover.y, gApp.song.get(), gApp.tab.get());
        gApp.setupView.onMouseMove(hover.x, hover.y);
        paintTo(hdc, RECT{0, 0, w, h});
        Sleep(static_cast<DWORD>(pg::look::Tooltip::kDelayMs) + 50);
        paintTo(hdc, RECT{0, 0, w, h});
    }
    GdiFlush();
    // image/png encoder
    static constexpr CLSID kPng = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
    Gdiplus::Bitmap bmp(gUi.memBmp, nullptr);
    return bmp.Save(argv[2], &kPng, nullptr) == Gdiplus::Ok ? 0 : 1;
}

} // namespace

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
    timeBeginPeriod(1);
    ULONG_PTR gdiplusToken = 0;
    Gdiplus::GdiplusStartupInput gdiplusStartupInput;
    Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusStartupInput, nullptr);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 2 && std::wstring(argv[1]) == L"--snapshot") {
        gApp.engine = std::make_unique<pg::GuitarEngine>();
        const int rc = snapshot(argc, argv);
        gApp.tabView.destroy();
        gUi.destroy();
        Gdiplus::GdiplusShutdown(gdiplusToken);
        timeEndPeriod(1);
        LocalFree(argv);
        return rc;
    }

    // Load saved audio & MIDI preferences
    const pg::audio::AudioSettings savedAudio = pg::audio::loadAudioSettings();
    gApp.audioCtrl.init(savedAudio);
    initMidiFromSavedSetting(savedAudio.midiDeviceName);
    gApp.audioView.refreshDevices(savedAudio, gApp.midiDeviceNameW);

    loadChords();
    loopToModel(gApp.chords, gApp.ui);
    sendLoop();
    for (Ctl c : {Ctl::LoopTempo, Ctl::LoopPattern, Ctl::LoopSwing, Ctl::LoopLevel, Ctl::LoopRepeat})
        pushCmd(AudioCmd{CmdType::SetCtl, pg::ui::idx(c), 0, gApp.ui[c], 0, {}});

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

    gApp.hwnd = hwnd;
    DragAcceptFiles(hwnd, TRUE);
    ShowWindow(hwnd, nCmdShow);
    if (argv) {
        if (argc > 1) loadTabFile(hwnd, argv[1]);
        LocalFree(argv);
    }
    SetTimer(hwnd, 1, 50, nullptr); // Backup timer for idle telemetry & modal dialogs

    // VSync-locked animation loop when playing/animating; zero-spin GetMessage when idle
    MSG msg{};
    bool quit = false;
    while (!quit) {
        const bool animate = !IsIconic(hwnd) &&
            (gApp.tabPlaying.load(std::memory_order_relaxed) ||
             gApp.loopPlaying.load(std::memory_order_relaxed) ||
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
    if (gApp.recorder.active()) { gApp.recorder.stop(); } // closing mid-take leaves it in the temp folder
    gApp.tabView.destroy();
    gUi.destroy();
    Gdiplus::GdiplusShutdown(gdiplusToken);
    timeEndPeriod(1);
    return 0;
}
