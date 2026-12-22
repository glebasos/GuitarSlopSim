#include "clap_abi.h"
#include "core/guitar_engine.h"
#include "core/guitar_preset.h"
#include "core/performance_layer.h"
#include "core/triple_buffer.h"
#include "plugin_gui.h"
#include "plugin_params.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace pg::plugin;

constexpr uint32_t kStateMagic = 0x31534750; // "PGS1"
constexpr uint32_t kStateVersion = 5; // v3 = v2 + IR path; v4 = v3 + build/tuning JSON; v5 = output stage params
constexpr size_t kMaxBuildJson = 16384;
constexpr size_t kMaxIrPath = 4096;

int roundIdx(double v, int lo, int hi) { return std::clamp(static_cast<int>(std::llround(v)), lo, hi); }

// Wait-free queue between one producer and one consumer thread; push() fails when it is full
template <class T, uint32_t N>
class SpscQueue {
public:
    bool push(const T& v) {
        const uint32_t h = head_.load(std::memory_order_relaxed);
        if (h - tail_.load(std::memory_order_acquire) >= N) return false;
        q_[h % N] = v;
        head_.store(h + 1, std::memory_order_release);
        return true;
    }
    const T* peek() const {
        const uint32_t t = tail_.load(std::memory_order_relaxed);
        return t == head_.load(std::memory_order_acquire) ? nullptr : &q_[t % N];
    }
    void pop() { tail_.store(tail_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

private:
    T q_[N]{};
    std::atomic<uint32_t> head_{0}, tail_{0};
};

struct PluginInstance final : GuiLink {
    clap_plugin_t plugin{};
    const clap_host_t* host = nullptr;

    double sampleRate = 48000.0;
    bool active = false;

    // Atomic parameter state (lock-free between main thread & audio thread)
    std::atomic<double> params[kNumParams];
    // Last values pushed to the engine (-1 = re-apply). Everything engine.init resets is here.
    int appliedInstrument = -1;
    double applied[kNumParams];

    // MIDI state
    double bendRange[16];    // semitones per channel once set by RPN 0
    bool bendRangeSet[16];   // otherwise: 2 st, or 48 st on MPE member channels (MPE spec)
    int rpnMsb[16], rpnLsb[16];
    bool notifyPlayMode = false; // a keyswitch changed the mode: tell the host
    // Body IR path from the state (main thread). Kept even when the file is missing, so saving
    // the project again does not lose the reference.
    std::string irPath;
    // Deep build + per-course tuning from a JSON preset (roadmap 2.4). Written on the main thread
    // (preset / state load), handed to the audio thread through a triple buffer; a new one
    // re-inits the engine at the next parameter sync.
    struct Build {
        pg::BuildOverrides b{};
        std::array<int, pg::kMaxStrings> tuning{}; // 0 = the standard note
        bool operator==(const Build&) const = default;
    };
    Build buildMain{};                    // main thread copy (saved in the state)
    pg::TripleBuffer<Build> buildTb;
    void publishBuild(const Build& bd) {
        buildMain = bd;
        buildTb.back() = bd;
        buildTb.publish();
    }

    pg::GuitarEngine engine;
    pg::PerformanceLayer perf;
    pg::OutputStage output;

    // ---- the window (main thread) and what it exchanges with the audio thread
    std::unique_ptr<PluginGui> gui;
    std::string setup;                        // name of the loaded setup file, empty = none
    struct HostEdit { uint16_t type; clap_id id; double value; }; // gesture begin / value / end, for the host
    struct Pluck { int course, fret; double vel; };               // vel < 0 = release, course < 0 = strum the open strings
    SpscQueue<HostEdit, 1024> hostEdits;
    SpscQueue<Pluck, 64> plucks;
    std::atomic<bool> guiOpen{false};
    pg::TripleBuffer<GuiVis> visTb;
    uint32_t visCountdown = 0;                // audio thread
    std::atomic<float> pkL{0.0f}, pkR{0.0f}, pkDi{0.0f};

    template <class T> const T* hostExt(const char* id) const {
        return host && host->get_extension ? static_cast<const T*>(host->get_extension(host, id)) : nullptr;
    }
    void hostEdit(uint16_t type, int id, double v) {
        hostEdits.push({type, static_cast<clap_id>(id), v});
        if (const auto* hp = hostExt<clap_host_params_t>(CLAP_EXT_PARAMS); hp && hp->request_flush) hp->request_flush(host);
    }
    // Everything changed at once (a setup file): the host re-reads all values
    void tellHostAll() {
        if (const auto* hp = hostExt<clap_host_params_t>(CLAP_EXT_PARAMS); hp && hp->rescan) hp->rescan(host, CLAP_PARAM_RESCAN_VALUES);
        markDirty();
    }
    // Something changed that is saved with the project but is not a parameter
    void markDirty() {
        if (const auto* hs = hostExt<clap_host_state_t>(CLAP_EXT_STATE); hs && hs->mark_dirty) hs->mark_dirty(host);
    }
    pg::InstrumentType instrument() const { return static_cast<pg::InstrumentType>(roundIdx(p(kParamInstrument), 0, pg::kNumInstruments - 1)); }

    double param(int id) const override { return p(id); }
    void beginEdit(int id) override { hostEdit(CLAP_EVENT_PARAM_GESTURE_BEGIN, id, 0.0); }
    void endEdit(int id) override { hostEdit(CLAP_EVENT_PARAM_GESTURE_END, id, 0.0); }
    void setParam(int id, double v) override {
        // a setup file describes one guitar: choosing another starts from that one's own strings
        if (id == kParamInstrument && roundIdx(v, 0, pg::kNumInstruments - 1) != static_cast<int>(instrument())) {
            setup.clear();
            publishBuild({});
        }
        params[id].store(v);
        hostEdit(CLAP_EVENT_PARAM_VALUE, id, v);
    }
    std::string paramText(int id, double v) const override;
    void pluck(int course, int fret, double vel) override { plucks.push({course, fret, vel}); }
    void releaseString(int course) override { plucks.push({course, 0, -1.0}); }
    void strumOpen(double vel) override { plucks.push({-1, 0, vel}); }
    const pg::BuildOverrides& build() const override { return buildMain.b; }
    bool ownBuild() const override { return !(buildMain == Build{}); }
    void setBuild(const pg::BuildOverrides& b, const std::array<int, pg::kMaxStrings>& notes) override {
        const pg::StringLayout own = pg::makeStringLayout(instrument());
        Build bd{};
        bd.b = b;
        for (int c = 0; c < own.numCourses; ++c)
            if (notes[c] != own.strings[own.course[c][0]].midiNoteOpen) bd.tuning[c] = notes[c];
        if (bd == buildMain) return; // no reason to interrupt the strings
        publishBuild(bd);
        if (!ownBuild()) setup.clear();
        else if (!setup.empty() && !setup.ends_with(kEdited)) setup += kEdited;
        markDirty();
    }
    int openNote(int course) const override {
        const pg::InstrumentType t = instrument();
        if (openNotesFor != static_cast<int>(t) || openNotesTuning != buildMain.tuning) {
            const pg::StringLayout lay = pg::buildStringLayout(t, buildMain.b, &buildMain.tuning);
            for (int c = 0; c < pg::kMaxStrings; ++c) openNotes[c] = c < lay.numCourses ? lay.strings[lay.course[c][0]].midiNoteOpen : 0;
            openNotesFor = static_cast<int>(t);
            openNotesTuning = buildMain.tuning;
        }
        return openNotes[std::clamp(course, 0, pg::kMaxStrings - 1)];
    }
    mutable int openNotesFor = -1;
    mutable std::array<int, pg::kMaxStrings> openNotesTuning{}, openNotes{};
    bool loadSetup(const std::string& path, std::string& err) override;
    bool saveSetup(const std::string& path, std::string& err) override;
    std::string setupName() const override { return setup; }
    bool loadIr(const std::string& path, std::string& err) override;
    void clearIr() override {
        irPath.clear();
        engine.bodyIrSlot().clear();
        tellHostAll();
    }
    std::string irName() const override {
        auto& slot = const_cast<PluginInstance*>(this)->engine.bodyIrSlot();
        return slot.hasIr() ? slot.name() : std::string();
    }
    const GuiVis& vis(bool& fresh) override { fresh = visTb.acquire(); return visTb.front(); }
    void takePeaks(double& l, double& r, double& di) override {
        l = pkL.exchange(0.0f, std::memory_order_relaxed);
        r = pkR.exchange(0.0f, std::memory_order_relaxed);
        di = pkDi.exchange(0.0f, std::memory_order_relaxed);
    }

    // Audio thread, start of a block: strings clicked in the window
    void playPlucks() {
        while (const Pluck* k = plucks.peek()) {
            const Pluck q = *k;
            plucks.pop();
            if (q.course < 0) {
                std::array<int, pg::kMaxStrings> open{};
                for (int c = engine.numCourses(); c < pg::kMaxStrings; ++c) open[c] = -1;
                perf.strumCourses(engine, open, true, p(kParamStrumMs), q.vel, static_cast<pg::PluckStyle>(roundIdx(p(kParamPluckStyle), 0, 5)));
            } else if (q.vel >= 0.0) perf.playAt(engine, q.course, q.fret, q.vel);
            else if (const int key = perf.stringNote(q.course); key >= 0) perf.noteOff(engine, key, std::max(0, perf.stringChannel(q.course)));
        }
    }
    // Audio thread, end of a block, only while the window is open. No allocation.
    void publishVis(uint32_t frames) {
        if (visCountdown > frames) { visCountdown -= frames; return; }
        visCountdown = static_cast<uint32_t>(sampleRate / 60.0);
        GuiVis& v = visTb.back();
        const uint64_t frame = ++visFrame;
        engine.captureVis(v.strings);
        vibration.update(engine, 1.0 / 60.0);
        v.strings.frame = frame; // the three slots count separately
        for (int c = 0; c < pg::kMaxStrings; ++c) {
            v.energy[c] = vibration.course(engine, c);
        }
        visTb.publish();
    }
    uint64_t visFrame = 0;
    pg::VibrationMeter vibration;

    // Edits made in the window, as the host expects to hear of them
    void pushEdits(const clap_output_events_t* out) {
        if (!out) return;
        while (const HostEdit* e = hostEdits.peek()) {
            bool ok;
            if (e->type == CLAP_EVENT_PARAM_VALUE) {
                const clap_event_param_value_t ev = valueEvent(e->id, e->value);
                ok = out->try_push(out, &ev.header);
            } else {
                clap_event_param_gesture_t ev{};
                ev.header = {sizeof(ev), 0, CLAP_CORE_EVENT_SPACE_ID, e->type, 0};
                ev.param_id = e->id;
                ok = out->try_push(out, &ev.header);
            }
            if (!ok) return; // the host's queue is full: the rest goes next time
            hostEdits.pop();
        }
    }
    static clap_event_param_value_t valueEvent(clap_id id, double v) {
        clap_event_param_value_t ev{};
        ev.header = {sizeof(ev), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
        ev.param_id = id;
        ev.note_id = -1;
        ev.port_index = ev.channel = ev.key = -1;
        ev.value = v;
        return ev;
    }

    PluginInstance() {
        for (int i = 0; i < kNumParams; ++i) { params[i].store(kParamDefs[i].defV); applied[i] = -1e9; }
        resetMidiState();
    }

    void resetMidiState() {
        for (int c = 0; c < 16; ++c) { bendRange[c] = 2.0; bendRangeSet[c] = false; rpnMsb[c] = rpnLsb[c] = 127; }
    }

    double p(int id) const { return params[id].load(std::memory_order_relaxed); }
    bool changed(int id, double v, double tol = 1e-6) {
        if (std::abs(v - applied[id]) <= tol) return false;
        applied[id] = v;
        return true;
    }

    void syncParamsToEngine() {
        const int instIdx = roundIdx(p(kParamInstrument), 0, pg::kNumInstruments - 1);
        if (buildTb.acquire()) appliedInstrument = -1; // a new build / tuning: re-init
        if (instIdx != appliedInstrument) {
            appliedInstrument = instIdx;
            // The plugin always runs the real-time modal solver (FDTD is an offline reference)
            const Build& bd = buildTb.front();
            engine.setBuildOverrides(bd.b);
            engine.init(static_cast<pg::InstrumentType>(instIdx), sampleRate, pg::StringSolverType::ModalSav, &bd.tuning);
            perf.init(sampleRate);
            perf.syncEngine(engine); // keyswitch range follows the instrument
            for (int i = 0; i < kNumParams; ++i) applied[i] = -1e9; // engine.init reset all of these
        }
        if (changed(kParamPluckStyle, p(kParamPluckStyle)))
            perf.setPluckStyle(static_cast<pg::PluckStyle>(roundIdx(p(kParamPluckStyle), 0, 5)));
        if (changed(kParamPickPos, p(kParamPickPos))) perf.setPickPosition(p(kParamPickPos));
        if (changed(kParamPickupSel, p(kParamPickupSel)))
            engine.setPickupSelector(static_cast<pg::ElectricPath::PickupSelector>(roundIdx(p(kParamPickupSel), 0, 4)));
        const bool volCh = changed(kParamElecVol, p(kParamElecVol), 1e-4);
        const bool toneCh = changed(kParamElecTone, p(kParamElecTone), 1e-4);
        if (volCh || toneCh) engine.setElectricKnobs(p(kParamElecVol), p(kParamElecTone));
        if (changed(kParamPalmMute, p(kParamPalmMute), 1e-4)) perf.setPalmMute(engine, p(kParamPalmMute));
        if (changed(kParamPlayMode, p(kParamPlayMode)))
            perf.setPlayMode(static_cast<pg::PlayMode>(roundIdx(p(kParamPlayMode), 0, pg::kNumPlayModes - 1)));
        if (changed(kParamPalmDistMm, p(kParamPalmDistMm), 1e-3)) perf.setPalmDistance(engine, 1.0e-3 * p(kParamPalmDistMm));
        if (changed(kParamHarmonicQ, p(kParamHarmonicQ))) perf.setHarmonicNumber(roundIdx(p(kParamHarmonicQ), 2, 7));
        if (changed(kParamHarmOffMm, p(kParamHarmOffMm), 1e-3)) perf.setHarmonicOffset(1.0e-3 * p(kParamHarmOffMm));
        if (changed(kParamSlideMs, p(kParamSlideMs), 1e-3)) perf.setSlideTime(1.0e-3 * p(kParamSlideMs));
        if (changed(kParamSqueak, p(kParamSqueak), 1e-4)) engine.setSqueakLevel(p(kParamSqueak));
        if (changed(kParamTremolo, p(kParamTremolo)))
            engine.setTremoloType(static_cast<pg::TremoloType>(roundIdx(p(kParamTremolo), 0, 2)));
        if (changed(kParamFbRadius, p(kParamFbRadius))) {
            const int r = roundIdx(p(kParamFbRadius), 0, 4);
            engine.setFretboardRadius(r == 0 ? engine.instrumentFretboardRadius() : kRadiusM[r]);
        }
        if (changed(kParamWheelMode, p(kParamWheelMode)))
            perf.setPitchWheelMode(static_cast<pg::PitchWheelMode>(roundIdx(p(kParamWheelMode), 0, 2)));
        if (changed(kParamVibRateHz, p(kParamVibRateHz), 1e-4)) perf.setVibratoRate(p(kParamVibRateHz));
        const bool hBridgeFresh = applied[kParamHBridge] < -1e8; // right after engine.init: snap, don't glide
        if (changed(kParamHBridge, p(kParamHBridge)))
            engine.setHorizontalBridgeCoupling(roundIdx(p(kParamHBridge), 0, 1) != 0, hBridgeFresh);
        if (changed(kParamMicPreset, p(kParamMicPreset)))
            engine.setVirtualMicPreset(static_cast<pg::VirtualMicPreset>(roundIdx(p(kParamMicPreset), 0, pg::kNumVirtualMicPresets - 1)));
        if (changed(kParamTrebleBleed, p(kParamTrebleBleed), 1e-2))
            engine.setElectricTrebleBleedPf(p(kParamTrebleBleed));
        if (changed(kParamAmpLoad, p(kParamAmpLoad)))
            engine.setElectricAmpInputOhms(roundIdx(p(kParamAmpLoad), 0, 1) != 0 ? 68.0e3 : 1.0e6);
        if (changed(kParamCableCapPf, p(kParamCableCapPf), 1e-2))
            engine.setElectricCableCapPf(p(kParamCableCapPf));
        if (changed(kParamPoleOffsetMm, p(kParamPoleOffsetMm), 1e-4))
            engine.setElectricPoleOffsetY(1.0e-3 * p(kParamPoleOffsetMm));
        if (changed(kParamNeckDeadSpots, p(kParamNeckDeadSpots)))
            engine.setNeckDeadSpotsEnabled(roundIdx(p(kParamNeckDeadSpots), 0, 1) != 0);
        const bool actionFresh = applied[kParamAction] < -1e8; // right after engine.init: snap, don't glide
        if (changed(kParamAction, p(kParamAction), 1e-4)) engine.setActionScale(p(kParamAction), actionFresh);
        if (changed(kParamFretless, p(kParamFretless))) engine.setFretless(roundIdx(p(kParamFretless), 0, 1) != 0);
        if (changed(kParamBodyOutput, p(kParamBodyOutput)))
            engine.setBodyOutputMode(static_cast<pg::BodyOutputMode>(roundIdx(p(kParamBodyOutput), 0, 1)));
        if (changed(kParamStrumMs, p(kParamStrumMs), 1e-3)) perf.setStrumSpeedMs(p(kParamStrumMs));
        if (changed(kParamStrumAlt, p(kParamStrumAlt))) perf.setStrumAlternate(roundIdx(p(kParamStrumAlt), 0, 1) != 0);
        if (changed(kParamElecOutput, p(kParamElecOutput)))
            output.setElectricOutput(static_cast<pg::ElectricOutput>(roundIdx(p(kParamElecOutput), 0, 1)));
        if (changed(kParamLineTrim, p(kParamLineTrim), 1e-4)) output.setLineTrimDb(p(kParamLineTrim));
        if (changed(kParamGainDb, p(kParamGainDb), 1e-4)) output.setMasterDb(p(kParamGainDb));
        const bool ampG = changed(kParamAmpGain, p(kParamAmpGain), 1e-4), ampB = changed(kParamAmpBass, p(kParamAmpBass), 1e-4);
        const bool ampM = changed(kParamAmpMid, p(kParamAmpMid), 1e-4), ampT = changed(kParamAmpTreble, p(kParamAmpTreble), 1e-4);
        if (ampG || ampB || ampM || ampT) output.setAmp(p(kParamAmpGain), p(kParamAmpBass), p(kParamAmpMid), p(kParamAmpTreble));
        if (changed(kParamRoom, p(kParamRoom), 1e-4)) output.setRoom(p(kParamRoom));
        if (changed(kParamHumanize, p(kParamHumanize), 1e-4)) engine.setHumanize(p(kParamHumanize));
        if (changed(kParamTouch, p(kParamTouch), 1e-4)) engine.setTouch(p(kParamTouch));
        if (changed(kParamStrumKey, p(kParamStrumKey))) perf.setStrumTriggerKey(roundIdx(p(kParamStrumKey), 36, 108));
    }

    bool mpe() const { return perf.pitchWheelMode() == pg::PitchWheelMode::Mpe; }

    void noteOn(int key, double vel, int channel, int32_t noteId) {
        if (perf.isKeyswitch(key)) {
            perf.handleKeyswitch(key);
            const double m = static_cast<double>(perf.playMode());
            params[kParamPlayMode].store(m);
            applied[kParamPlayMode] = m;
            notifyPlayMode = true;
            return;
        }
        perf.noteOn(engine, key, vel, channel, noteId);
    }

    void handleMidi(const uint8_t* data) {
        const uint8_t status = data[0] & 0xF0;
        const int ch = data[0] & 0x0F;
        const uint8_t d1 = data[1] & 0x7F, d2 = data[2] & 0x7F;
        switch (status) {
        case 0x90:
            if (d2 > 0) { noteOn(d1, d2 / 127.0, ch, -1); break; }
            [[fallthrough]];
        case 0x80: perf.noteOff(engine, d1, ch); break;
        case 0xE0: {
            const double norm = (((static_cast<int>(d2) << 7) | d1) - 8192) / 8192.0;
            const bool member = mpe() && ch != 0;
            const double range = bendRangeSet[ch] ? bendRange[ch] : (member ? 48.0 : 2.0);
            if (member) perf.setChannelBend(engine, ch, norm * range);
            else perf.setPitchWheel(engine, norm * range);
            break;
        }
        case 0xD0: perf.setChannelPressure(engine, ch, d1 / 127.0); break;
        case 0xA0: perf.setPolyPressure(engine, d1, d2 / 127.0); break;
        case 0xB0:
            switch (d1) {
            case 1: perf.setVibratoAmount(engine, d2 / 127.0); break;               // mod wheel: vibrato
            case 2: params[kParamPalmMute].store(d2 / 127.0); break;                // breath: palm mute
            case 11: params[kParamPalmDistMm].store(10.0 + 35.0 * d2 / 127.0); break; // expression: palm position
            case 64: perf.setSustainPedal(engine, d2 >= 64); break;
            case 74: if (!mpe()) params[kParamElecTone].store(d2 / 127.0); break;
            case 101: rpnMsb[ch] = d2; break;
            case 100: rpnLsb[ch] = d2; break;
            case 6: if (rpnMsb[ch] == 0 && rpnLsb[ch] == 0) { bendRange[ch] = d2; bendRangeSet[ch] = true; } break; // RPN 0 coarse
            case 38: if (rpnMsb[ch] == 0 && rpnLsb[ch] == 0) bendRange[ch] = std::floor(bendRange[ch]) + d2 / 100.0; break;
            case 120: case 123: perf.allNotesOff(engine); break;
            default: break;
            }
            break;
        default: break;
        }
    }

    void handleEvent(const clap_event_header_t* hdr) {
        if (hdr->space_id != CLAP_CORE_EVENT_SPACE_ID) return;
        switch (hdr->type) {
        case CLAP_EVENT_NOTE_ON: {
            auto* ev = reinterpret_cast<const clap_event_note_t*>(hdr);
            noteOn(ev->key, std::clamp(ev->velocity, 0.05, 1.0), std::max<int>(0, ev->channel), ev->note_id);
            break;
        }
        case CLAP_EVENT_NOTE_OFF:
        case CLAP_EVENT_NOTE_CHOKE: {
            auto* ev = reinterpret_cast<const clap_event_note_t*>(hdr);
            perf.noteOff(engine, ev->key, std::max<int>(0, ev->channel), ev->note_id);
            break;
        }
        case CLAP_EVENT_NOTE_EXPRESSION: {
            auto* ev = reinterpret_cast<const clap_event_note_expression_t*>(hdr);
            pg::NoteExpression t;
            if (ev->expression_id == CLAP_NOTE_EXPRESSION_TUNING) t = pg::NoteExpression::Tuning;
            else if (ev->expression_id == CLAP_NOTE_EXPRESSION_VIBRATO) t = pg::NoteExpression::Vibrato;
            else if (ev->expression_id == CLAP_NOTE_EXPRESSION_PRESSURE) t = pg::NoteExpression::Pressure;
            else break;
            perf.noteExpression(engine, t, ev->note_id, ev->channel, ev->key, ev->value);
            break;
        }
        case CLAP_EVENT_PARAM_VALUE: {
            auto* ev = reinterpret_cast<const clap_event_param_value_t*>(hdr);
            if (ev->param_id < kNumParams) params[ev->param_id].store(ev->value);
            break;
        }
        case CLAP_EVENT_MIDI: {
            auto* ev = reinterpret_cast<const clap_event_midi_t*>(hdr);
            handleMidi(ev->data);
            break;
        }
        default: break;
        }
    }

    void pushModeNotify(const clap_output_events_t* out) {
        if (!notifyPlayMode || !out) return;
        notifyPlayMode = false;
        const clap_event_param_value_t ev = valueEvent(kParamPlayMode, p(kParamPlayMode));
        out->try_push(out, &ev.header);
    }
};

static const char* const kFeatures[] = {
    "instrument", "synthesizer", "plucked", "stereo", nullptr
};

static const clap_plugin_descriptor_t kDescriptor = {
    CLAP_VERSION_INIT,
    "com.physicalguitar.synth",
    "PhysicalGuitar",
    "PhysicalGuitar",
    "https://github.com/physicalguitar",
    "",
    "",
    "0.6.0",
    "First-principles physical guitar simulator (acoustic, classical, electric and bass; dry line out for amp sims)",
    kFeatures
};

// ---- Audio Ports Extension ----
static uint32_t CLAP_ABI audioPortsCount(const clap_plugin_t*, bool isInput) {
    return isInput ? 0 : 2;
}
static bool CLAP_ABI audioPortsGet(const clap_plugin_t*, uint32_t index, bool isInput, clap_audio_port_info_t* info) {
    if (isInput || index > 1) return false;
    std::memset(info, 0, sizeof(*info));
    if (index == 1) { // always dry, whatever the main output plays
        info->id = 1;
        std::snprintf(info->name, sizeof(info->name), "Line Out (DI)");
        info->channel_count = 1;
        info->port_type = CLAP_PORT_MONO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }
    info->id = 0;
    std::snprintf(info->name, sizeof(info->name), "Main Stereo Out");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
static const clap_plugin_audio_ports_t kAudioPortsExt = {audioPortsCount, audioPortsGet};

// ---- Note Ports Extension ----
static uint32_t CLAP_ABI notePortsCount(const clap_plugin_t*, bool isInput) {
    return isInput ? 1 : 0;
}
static bool CLAP_ABI notePortsGet(const clap_plugin_t*, uint32_t index, bool isInput, clap_note_port_info_t* info) {
    if (!isInput || index != 0) return false;
    std::memset(info, 0, sizeof(*info));
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI_MPE;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    std::snprintf(info->name, sizeof(info->name), "MIDI / Notes In");
    return true;
}
static const clap_plugin_note_ports_t kNotePortsExt = {notePortsCount, notePortsGet};

// ---- Params Extension ----
static uint32_t CLAP_ABI paramsCount(const clap_plugin_t*) { return kNumParams; }

static bool CLAP_ABI paramsGetInfo(const clap_plugin_t*, uint32_t idx, clap_param_info_t* info) {
    if (idx >= kNumParams) return false;
    std::memset(info, 0, sizeof(*info));
    const ParamDef& d = kParamDefs[idx];
    info->id = idx;
    info->flags = CLAP_PARAM_IS_AUTOMATABLE | (d.stepped ? CLAP_PARAM_IS_STEPPED : 0u);
    std::snprintf(info->name, sizeof(info->name), "%s", d.name);
    std::snprintf(info->module, sizeof(info->module), "%s",
                  idx == kParamHumanize || idx == kParamTouch ? "Techniques"
                  : idx >= kParamElecOutput ? "Output"
                  : idx >= kParamStrumMs ? "Techniques"
                  : (idx == kParamAction || idx == kParamFretless || idx == kParamBodyOutput) ? "Instrument"
                  : idx >= kParamMicPreset ? "Physics" : (idx >= kParamPlayMode ? "Techniques" : "Instrument"));
    info->min_value = d.minV;
    info->max_value = d.maxV;
    info->default_value = d.defV;
    return true;
}

static bool CLAP_ABI paramsGetValue(const clap_plugin_t* p, clap_id id, double* out) {
    if (id >= kNumParams || !out) return false;
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    *out = inst->params[id].load();
    return true;
}

static bool CLAP_ABI paramsValueToText(const clap_plugin_t*, clap_id id, double val, char* buf, uint32_t cap) {
    if (id >= kNumParams || !buf) return false;
    switch (id) {
    case kParamInstrument: {
        std::snprintf(buf, cap, "%s", pg::instrumentName(static_cast<pg::InstrumentType>(roundIdx(val, 0, pg::kNumInstruments - 1))));
        return true;
    }
    case kParamPluckStyle: {
        static const char* kStyles[6] = {"Stiff Pick", "Medium Pick", "Finger Nail", "Finger Flesh", "Thumb Slap", "Pop"};
        std::snprintf(buf, cap, "%s", kStyles[roundIdx(val, 0, 5)]);
        return true;
    }
    case kParamPickupSel: {
        static const char* kPu[5] = {"Bridge", "Bridge + Mid", "Middle", "Mid + Neck", "Neck"};
        std::snprintf(buf, cap, "%s", kPu[roundIdx(val, 0, 4)]);
        return true;
    }
    case kParamPlayMode:
        std::snprintf(buf, cap, "%s", pg::playModeName(static_cast<pg::PlayMode>(roundIdx(val, 0, pg::kNumPlayModes - 1))));
        return true;
    case kParamTremolo: {
        static const char* kT[3] = {"Hardtail", "Decked", "Floating"};
        std::snprintf(buf, cap, "%s", kT[roundIdx(val, 0, 2)]);
        return true;
    }
    case kParamFbRadius: {
        static const char* kR[5] = {"Instrument", "7.25\"", "9.5\"", "12\"", "16\""};
        std::snprintf(buf, cap, "%s", kR[roundIdx(val, 0, 4)]);
        return true;
    }
    case kParamWheelMode: {
        static const char* kW[3] = {"Lead Bend", "Whammy", "MPE"};
        std::snprintf(buf, cap, "%s", kW[roundIdx(val, 0, 2)]);
        return true;
    }
    case kParamHarmonicQ: std::snprintf(buf, cap, "q = %d", roundIdx(val, 2, 7)); return true;
    case kParamElecOutput: std::snprintf(buf, cap, "%s", roundIdx(val, 0, 1) ? "Amp" : "Line Out (DI)"); return true;
    case kParamLineTrim:
    case kParamGainDb: std::snprintf(buf, cap, "%+.1f dB", val); return true;
    case kParamPalmDistMm: std::snprintf(buf, cap, "%.1f mm", val); return true;
    case kParamHarmOffMm: std::snprintf(buf, cap, "%+.2f mm", val); return true;
    case kParamSlideMs: std::snprintf(buf, cap, "%.0f ms", val); return true;
    case kParamVibRateHz: std::snprintf(buf, cap, "%.2f Hz", val); return true;
    case kParamMicPreset:
        std::snprintf(buf, cap, "%s", pg::virtualMicPresetName(static_cast<pg::VirtualMicPreset>(roundIdx(val, 0, pg::kNumVirtualMicPresets - 1))));
        return true;
    case kParamHBridge: std::snprintf(buf, cap, "%s", roundIdx(val, 0, 1) ? "On (12x12)" : "Off (6x6)"); return true;
    case kParamTrebleBleed: std::snprintf(buf, cap, "%.0f pF", val); return true;
    case kParamAmpLoad: std::snprintf(buf, cap, "%s", roundIdx(val, 0, 1) ? "Lo 68 kOhm" : "Hi 1 MOhm"); return true;
    case kParamCableCapPf: std::snprintf(buf, cap, "%.0f pF", val); return true;
    case kParamPoleOffsetMm: std::snprintf(buf, cap, "%+.2f mm", val); return true;
    case kParamNeckDeadSpots: std::snprintf(buf, cap, "%s", roundIdx(val, 0, 1) ? "On" : "Off"); return true;
    case kParamAction: std::snprintf(buf, cap, "x%.2f", val); return true;
    case kParamFretless: std::snprintf(buf, cap, "%s", roundIdx(val, 0, 1) ? "On" : "Off"); return true;
    case kParamBodyOutput: std::snprintf(buf, cap, "%s", roundIdx(val, 0, 1) ? "Piezo + IR" : "Modal"); return true;
    case kParamStrumMs: std::snprintf(buf, cap, "%.0f ms", val); return true;
    case kParamStrumAlt: std::snprintf(buf, cap, "%s", roundIdx(val, 0, 1) ? "Down/Up" : "Down"); return true;
    case kParamStrumKey: {
        static const char* kN[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        const int k = roundIdx(val, 36, 108);
        std::snprintf(buf, cap, "%s%d", kN[k % 12], k / 12 - 1);
        return true;
    }
    default: std::snprintf(buf, cap, "%.0f%%", val * 100.0); return true;
    }
}

static bool CLAP_ABI paramsTextToValue(const clap_plugin_t*, clap_id id, const char* txt, double* out) {
    if (!txt || !out || id >= kNumParams) return false;
    *out = std::clamp(std::atof(txt), kParamDefs[id].minV, kParamDefs[id].maxV);
    return true;
}

static void CLAP_ABI paramsFlush(const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    if (in) {
        const uint32_t n = in->size(in);
        for (uint32_t i = 0; i < n; ++i) inst->handleEvent(in->get(in, i));
    }
    inst->pushModeNotify(out);
    inst->pushEdits(out);
}

static const clap_plugin_params_t kParamsExt = {
    paramsCount, paramsGetInfo, paramsGetValue, paramsValueToText, paramsTextToValue, paramsFlush
};

// ---- State Extension ----
// v5 layout: v4 with the output-stage parameters. A project saved before them had a dry direct
//            electric output at about 12 dB above today's line level, no room and no stroke spread:
//            stateLoad restores that instead of the new defaults.
// v3 layout: uint32 magic "PGS1", uint32 version, uint32 count, count x double,
//            uint32 n, n bytes UTF-8 body IR path (the IR itself is not embedded: user-supplied).
// v2 layout: the same without the IR path. v1 (0.1.0) layout: 8 raw doubles.
// Missing parameters keep their defaults.
static bool CLAP_ABI stateSave(const clap_plugin_t* p, const clap_ostream_t* stream) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    const std::string& irPath = inst->irPath;
    const uint32_t nPath = static_cast<uint32_t>(std::min(irPath.size(), kMaxIrPath));
    pg::GuitarPreset bp;
    bp.instrument = static_cast<pg::InstrumentType>(roundIdx(inst->params[kParamInstrument].load(), 0, pg::kNumInstruments - 1));
    bp.build = inst->buildMain.b;
    bp.tuning = inst->buildMain.tuning;
    if (!inst->setup.empty()) bp.name = inst->setup;
    const std::string bj = pg::presetToJson(bp);
    const uint32_t nJson = static_cast<uint32_t>(std::min(bj.size(), kMaxBuildJson));
    std::vector<uint8_t> buf(12 + 8 * kNumParams + 4 + nPath + 4 + nJson);
    const uint32_t hdr[3] = {kStateMagic, kStateVersion, static_cast<uint32_t>(kNumParams)};
    std::memcpy(buf.data(), hdr, sizeof(hdr));
    for (int i = 0; i < kNumParams; ++i) {
        const double v = inst->params[i].load();
        std::memcpy(buf.data() + 12 + 8 * i, &v, 8);
    }
    std::memcpy(buf.data() + 12 + 8 * kNumParams, &nPath, 4);
    if (nPath) std::memcpy(buf.data() + 16 + 8 * kNumParams, irPath.data(), nPath);
    std::memcpy(buf.data() + 16 + 8 * kNumParams + nPath, &nJson, 4);
    if (nJson) std::memcpy(buf.data() + 20 + 8 * kNumParams + nPath, bj.data(), nJson);
    size_t done = 0;
    while (done < buf.size()) {
        const int64_t w = stream->write(stream, buf.data() + done, buf.size() - done);
        if (w <= 0) return false;
        done += static_cast<size_t>(w);
    }
    return true;
}

static bool CLAP_ABI stateLoad(const clap_plugin_t* p, const clap_istream_t* stream) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    static thread_local uint8_t buf[12 + 8 * 256 + 4 + kMaxIrPath + 4 + kMaxBuildJson]; // main thread; too big for comfort on a host stack
    size_t got = 0;
    while (got < sizeof(buf)) {  // streams may return partial reads
        const int64_t r = stream->read(stream, buf + got, sizeof(buf) - got);
        if (r < 0) return false;
        if (r == 0) break;
        got += static_cast<size_t>(r);
    }
    const uint8_t* vals = buf;
    size_t count = 0;
    uint32_t hdr[3] = {0, 0, 0};
    bool hasIrField = false, hasBuildField = false;
    std::string irPath, buildJson;
    if (got >= 12) std::memcpy(hdr, buf, 12);
    if (got >= 12 && hdr[0] == kStateMagic) {
        if (hdr[1] < 2 || hdr[2] > 256) return false;
        count = std::min<size_t>(hdr[2], (got - 12) / 8);
        vals = buf + 12;
        const size_t pathAt = 12 + 8 * static_cast<size_t>(hdr[2]);
        if (hdr[1] >= 3 && got >= pathAt + 4) {
            uint32_t n = 0;
            std::memcpy(&n, buf + pathAt, 4);
            if (n > kMaxIrPath || got < pathAt + 4 + n) return false;
            irPath.assign(reinterpret_cast<const char*>(buf + pathAt + 4), n);
            hasIrField = true;
            const size_t jsonAt = pathAt + 4 + n;
            if (hdr[1] >= 4 && got >= jsonAt + 4) {
                uint32_t nj = 0;
                std::memcpy(&nj, buf + jsonAt, 4);
                if (nj > kMaxBuildJson || got < jsonAt + 4 + nj) return false;
                buildJson.assign(reinterpret_cast<const char*>(buf + jsonAt + 4), nj);
                hasBuildField = true;
            }
        }
    } else if (got == 8 * kNumLegacyParams) {
        count = kNumLegacyParams;
    } else {
        return false;
    }
    for (int i = 0; i < kNumParams; ++i) {
        double v = kParamDefs[i].defV;
        if (static_cast<size_t>(i) < count) {
            std::memcpy(&v, vals + 8 * i, 8);
            if (!std::isfinite(v)) v = kParamDefs[i].defV;
            v = std::clamp(v, kParamDefs[i].minV, kParamDefs[i].maxV);
        }
        inst->params[i].store(v);
    }
    if (count <= kParamElecOutput) {
        inst->params[kParamElecOutput].store(0.0);
        inst->params[kParamLineTrim].store(12.0);
        inst->params[kParamRoom].store(0.0);
        inst->params[kParamHumanize].store(0.0);
    }
    // state load runs on the main thread: (re)load the user's IR here. A missing file just leaves
    // the slot empty (Body Output = Piezo + IR then falls back to modal radiation).
    PluginInstance::Build bd{};
    inst->setup.clear();
    if (hasBuildField) {
        pg::GuitarPreset bp;
        if (pg::presetFromJson(buildJson, bp)) {
            bd.b = bp.build;
            bd.tuning = bp.tuning;
            if (bp.name != pg::GuitarPreset{}.name) inst->setup = bp.name;
        }
    }
    inst->publishBuild(bd);
    if (hasIrField) {
        pg::BodyIrSlot& slot = inst->engine.bodyIrSlot();
        inst->irPath = irPath;
        if (irPath.empty()) slot.clear();
        else if ((irPath != slot.path() || !slot.hasIr()) && !slot.loadWav(irPath, inst->sampleRate)) slot.clear();
    } else {
        inst->irPath.clear();
        inst->engine.bodyIrSlot().clear();
    }
    return true;
}

static const clap_plugin_state_t kStateExt = {stateSave, stateLoad};

// ---- Preset-load Extension: JSON guitar presets (roadmap 2.4) ----
// Maps the preset onto the parameters (the host sees ordinary parameter values), hands the deep
// build + tuning to the audio thread and loads the user IR here on the main thread.
static bool applyPresetToPlugin(PluginInstance* inst, const pg::GuitarPreset& pr) {
    auto set = [&](int id, double v) { inst->params[id].store(std::clamp(v, kParamDefs[id].minV, kParamDefs[id].maxV)); };
    set(kParamInstrument, static_cast<int>(pr.instrument));
    set(kParamPluckStyle, pr.pluckStyle);
    set(kParamPickPos, pr.pickPosition);
    set(kParamPickupSel, pr.pickupSelector);
    set(kParamElecVol, pr.elecVolume);
    set(kParamElecTone, pr.elecTone);
    set(kParamPalmMute, pr.palmMute);
    set(kParamGainDb, pr.outputGainDb);
    set(kParamPlayMode, pr.playMode);
    set(kParamPalmDistMm, pr.palmDistanceMm);
    set(kParamHarmonicQ, pr.harmonicNumber);
    set(kParamHarmOffMm, pr.harmonicOffsetMm);
    set(kParamSlideMs, pr.slideMs);
    set(kParamSqueak, pr.squeak);
    set(kParamTremolo, pr.tremolo);
    {   // nearest radius step (0 = the instrument's own)
        int best = 0;
        if (pr.fretboardRadiusM > 0.0) {
            double bestD = 1e9;
            for (int r = 1; r < 5; ++r) {
                const double d = std::abs(kRadiusM[r] - pr.fretboardRadiusM);
                if (d < bestD) { bestD = d; best = r; }
            }
        }
        set(kParamFbRadius, best);
    }
    set(kParamWheelMode, pr.pitchWheel);
    set(kParamVibRateHz, pr.vibratoRateHz);
    set(kParamMicPreset, pr.micPreset);
    set(kParamHBridge, pr.hBridge ? 1.0 : 0.0);
    set(kParamTrebleBleed, pr.trebleBleedPf);
    set(kParamAmpLoad, pr.ampInputOhms < 200.0e3 ? 1.0 : 0.0);
    set(kParamCableCapPf, pr.cableCapPf);
    set(kParamPoleOffsetMm, pr.poleOffsetMm);
    set(kParamNeckDeadSpots, pr.neckDeadSpots ? 1.0 : 0.0);
    set(kParamAction, pr.actionScale);
    set(kParamFretless, pr.fretless ? 1.0 : 0.0);
    set(kParamBodyOutput, pr.bodyOutput);
    set(kParamStrumMs, pr.strumMs);
    set(kParamStrumAlt, pr.strumAlternate ? 1.0 : 0.0);
    set(kParamStrumKey, pr.strumTriggerKey);
    if (pr.hasOutput) {
        set(kParamElecOutput, pr.electricOutput);
        set(kParamLineTrim, pr.lineTrimDb);
        set(kParamAmpGain, pr.ampGain);
        set(kParamAmpBass, pr.ampBass);
        set(kParamAmpMid, pr.ampMid);
        set(kParamAmpTreble, pr.ampTreble);
        set(kParamRoom, pr.room);
    }
    set(kParamHumanize, pr.humanize);
    set(kParamTouch, pr.touch);
    PluginInstance::Build bd{};
    bd.b = pr.build;
    bd.tuning = pr.tuning;
    inst->publishBuild(bd);
    inst->setup = pr.name;
    inst->irPath = pr.irPath;
    pg::BodyIrSlot& slot = inst->engine.bodyIrSlot();
    if (pr.irPath.empty()) slot.clear();
    else if (!slot.loadWav(pr.irPath, inst->sampleRate)) slot.clear();
    return true;
}

// The other way round: everything the plugin knows, as a preset file the app can open
static pg::GuitarPreset presetFromPlugin(const PluginInstance* inst) {
    auto v = [&](int id) { return inst->p(id); };
    auto n = [&](int id) { return static_cast<int>(std::llround(inst->p(id))); };
    pg::GuitarPreset pr;
    pr.instrument = inst->instrument();
    pr.tuning = inst->buildMain.tuning;
    pr.build = inst->buildMain.b;
    pr.irPath = inst->irPath;
    pr.pluckStyle = n(kParamPluckStyle);
    pr.pickPosition = v(kParamPickPos);
    pr.pickupSelector = n(kParamPickupSel);
    pr.elecVolume = v(kParamElecVol);
    pr.elecTone = v(kParamElecTone);
    pr.palmMute = v(kParamPalmMute);
    pr.outputGainDb = v(kParamGainDb);
    pr.playMode = n(kParamPlayMode);
    pr.palmDistanceMm = v(kParamPalmDistMm);
    pr.harmonicNumber = n(kParamHarmonicQ);
    pr.harmonicOffsetMm = v(kParamHarmOffMm);
    pr.slideMs = v(kParamSlideMs);
    pr.squeak = v(kParamSqueak);
    pr.tremolo = n(kParamTremolo);
    pr.fretboardRadiusM = kRadiusM[roundIdx(v(kParamFbRadius), 0, 4)];
    pr.pitchWheel = n(kParamWheelMode);
    pr.vibratoRateHz = v(kParamVibRateHz);
    pr.micPreset = n(kParamMicPreset);
    pr.hBridge = n(kParamHBridge) != 0;
    pr.trebleBleedPf = v(kParamTrebleBleed);
    pr.ampInputOhms = n(kParamAmpLoad) ? 68.0e3 : 1.0e6;
    pr.cableCapPf = v(kParamCableCapPf);
    pr.poleOffsetMm = v(kParamPoleOffsetMm);
    pr.neckDeadSpots = n(kParamNeckDeadSpots) != 0;
    pr.actionScale = v(kParamAction);
    pr.fretless = n(kParamFretless) != 0;
    pr.bodyOutput = n(kParamBodyOutput);
    pr.strumMs = v(kParamStrumMs);
    pr.strumAlternate = n(kParamStrumAlt) != 0;
    pr.strumTriggerKey = n(kParamStrumKey);
    pr.hasOutput = true;
    pr.electricOutput = n(kParamElecOutput);
    pr.lineTrimDb = v(kParamLineTrim);
    pr.ampGain = v(kParamAmpGain);
    pr.ampBass = v(kParamAmpBass);
    pr.ampMid = v(kParamAmpMid);
    pr.ampTreble = v(kParamAmpTreble);
    pr.room = v(kParamRoom);
    pr.humanize = v(kParamHumanize);
    pr.touch = v(kParamTouch);
    return pr;
}

static bool CLAP_ABI presetFromLocation(const clap_plugin_t* p, uint32_t kind, const char* location, const char*) {
    if (kind != CLAP_PRESET_DISCOVERY_LOCATION_FILE || !location) return false;
    pg::GuitarPreset pr;
    if (!pg::loadPresetFile(location, pr)) return false;
    return applyPresetToPlugin(static_cast<PluginInstance*>(p->plugin_data), pr);
}

static const clap_plugin_preset_load_t kPresetLoadExt = {presetFromLocation};

// ---- What the window asks for ----
std::string PluginInstance::paramText(int id, double v) const {
    char t[128] = "";
    paramsValueToText(&plugin, static_cast<clap_id>(id), v, t, sizeof(t));
    return t;
}
bool PluginInstance::loadSetup(const std::string& path, std::string& err) {
    pg::GuitarPreset pr;
    if (!pg::loadPresetFile(path, pr, &err)) return false;
    applyPresetToPlugin(this, pr);
    tellHostAll();
    return true;
}
bool PluginInstance::saveSetup(const std::string& path, std::string& err) {
    pg::GuitarPreset pr = presetFromPlugin(this);
    const size_t a = path.find_last_of("\\/"), b = path.find_last_of('.');
    const size_t from = a == std::string::npos ? 0 : a + 1;
    pr.name = path.substr(from, b != std::string::npos && b > from ? b - from : std::string::npos);
    if (!pg::savePresetFile(path, pr, &err)) return false;
    setup = pr.name;
    return true;
}
bool PluginInstance::loadIr(const std::string& path, std::string& err) {
    if (!engine.bodyIrSlot().loadWav(path, sampleRate, {}, &err)) return false;
    irPath = path;
    tellHostAll();
    return true;
}

// ---- GUI Extension: the plugin's window, embedded in the host's (Windows) ----
static PluginInstance* instOf(const clap_plugin_t* p) { return static_cast<PluginInstance*>(p->plugin_data); }

static bool CLAP_ABI guiIsApiSupported(const clap_plugin_t*, const char* api, bool floating) {
    return !floating && api && std::strcmp(api, CLAP_WINDOW_API_WIN32) == 0;
}
static bool CLAP_ABI guiPreferredApi(const clap_plugin_t*, const char** api, bool* floating) {
    *api = CLAP_WINDOW_API_WIN32;
    *floating = false;
    return true;
}
static bool CLAP_ABI guiCreate(const clap_plugin_t* p, const char* api, bool floating) {
    if (!guiIsApiSupported(p, api, floating)) return false;
    if (!instOf(p)->gui) instOf(p)->gui = std::make_unique<PluginGui>(*instOf(p));
    return true;
}
static void CLAP_ABI guiDestroy(const clap_plugin_t* p) {
    instOf(p)->guiOpen.store(false);
    instOf(p)->gui.reset();
}
static bool CLAP_ABI guiSetScale(const clap_plugin_t* p, double scale) {
    if (!instOf(p)->gui || !(scale > 0.0)) return false;
    instOf(p)->gui->setScale(scale);
    return true;
}
static bool CLAP_ABI guiGetSize(const clap_plugin_t* p, uint32_t* w, uint32_t* h) {
    if (!instOf(p)->gui) return false;
    instOf(p)->gui->size(*w, *h);
    return true;
}
static bool CLAP_ABI guiCanResize(const clap_plugin_t*) { return true; }
static bool CLAP_ABI guiResizeHints(const clap_plugin_t*, clap_gui_resize_hints_t* h) {
    *h = {true, true, true, PluginGui::kBaseW, PluginGui::kBaseH};
    return true;
}
static bool CLAP_ABI guiAdjustSize(const clap_plugin_t*, uint32_t* w, uint32_t* h) {
    PluginGui::adjustSize(*w, *h);
    return true;
}
static bool CLAP_ABI guiSetSize(const clap_plugin_t* p, uint32_t w, uint32_t h) {
    if (!instOf(p)->gui) return false;
    instOf(p)->gui->setSize(w, h);
    return true;
}
static bool CLAP_ABI guiSetParent(const clap_plugin_t* p, const clap_window_t* win) {
    if (!instOf(p)->gui || !win || !guiIsApiSupported(p, win->api, false) || !instOf(p)->gui->setParent(win->win32)) return false;
    instOf(p)->guiOpen.store(true);
    return true;
}
static bool CLAP_ABI guiSetTransient(const clap_plugin_t*, const clap_window_t*) { return false; }
static void CLAP_ABI guiSuggestTitle(const clap_plugin_t*, const char*) {}
static bool CLAP_ABI guiShow(const clap_plugin_t* p) {
    if (!instOf(p)->gui) return false;
    instOf(p)->gui->show(true);
    return true;
}
static bool CLAP_ABI guiHide(const clap_plugin_t* p) {
    if (!instOf(p)->gui) return false;
    instOf(p)->gui->show(false);
    return true;
}
static const clap_plugin_gui_t kGuiExt = {
    guiIsApiSupported, guiPreferredApi, guiCreate, guiDestroy, guiSetScale, guiGetSize, guiCanResize, guiResizeHints,
    guiAdjustSize, guiSetSize, guiSetParent, guiSetTransient, guiSuggestTitle, guiShow, guiHide};

// ---- VST3 hints (read by clap-wrapper only) ----
static uint32_t CLAP_ABI vst3MidiChannels(const clap_plugin_t*, uint32_t) { return 16; } // MPE uses all of them
static uint32_t CLAP_ABI vst3NoteExpressions(const clap_plugin_t*) {
    return AS_VST3_NOTE_EXPRESSION_TUNING | AS_VST3_NOTE_EXPRESSION_VIBRATO | AS_VST3_NOTE_EXPRESSION_PRESSURE;
}
static const clap_plugin_as_vst3_t kAsVst3Ext = {vst3MidiChannels, vst3NoteExpressions};

// ---- Core Plugin Lifecycle ----
static bool CLAP_ABI pluginInit(const clap_plugin_t*) { return true; }
static void CLAP_ABI pluginDestroy(const clap_plugin_t* p) {
    guiDestroy(p); // a host may forget to
    delete static_cast<PluginInstance*>(p->plugin_data);
}
static bool CLAP_ABI pluginActivate(const clap_plugin_t* p, double sampleRate, uint32_t, uint32_t) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    inst->sampleRate = std::clamp(sampleRate, 22050.0, 192000.0);
    inst->appliedInstrument = -1;
    inst->resetMidiState();
    inst->syncParamsToEngine();
    inst->output.init(inst->sampleRate); // after the sync: starts at the saved settings, no glide
    inst->engine.prepareBodyIrForRate(); // main thread: re-prepare a loaded IR for the new rate
    inst->engine.bodyIrSlot().collect();
    inst->active = true;
    return true;
}
static void CLAP_ABI pluginDeactivate(const clap_plugin_t* p) {
    static_cast<PluginInstance*>(p->plugin_data)->active = false;
}
static bool CLAP_ABI pluginStartProcessing(const clap_plugin_t*) { return true; }
static void CLAP_ABI pluginStopProcessing(const clap_plugin_t*) {}
static void CLAP_ABI pluginReset(const clap_plugin_t* p) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    inst->engine.reset();
    inst->perf.reset();
    inst->output.reset();
    // perf.reset() also puts these two back to its defaults: re-apply them at the next sync
    inst->applied[kParamPluckStyle] = inst->applied[kParamPickPos] = -1e9;
}

static clap_process_status CLAP_ABI pluginProcess(const clap_plugin_t* p, const clap_process_t* proc) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    if (!proc || proc->audio_outputs_count == 0 || !proc->audio_outputs[0].data32) {
        return CLAP_PROCESS_CONTINUE;
    }

    float* outL = proc->audio_outputs[0].data32[0];
    float* outR = (proc->audio_outputs[0].channel_count > 1) ? proc->audio_outputs[0].data32[1] : outL;
    const auto* diPort = (proc->audio_outputs_count > 1 && proc->audio_outputs[1].data32 && proc->audio_outputs[1].channel_count > 0)
                             ? &proc->audio_outputs[1] : nullptr;
    const uint32_t nFrames = proc->frames_count;
    const uint32_t nEv = proc->in_events ? proc->in_events->size(proc->in_events) : 0;
    uint32_t evIdx = 0;

    inst->syncParamsToEngine();
    inst->playPlucks();
    float pkL = 0.0f, pkR = 0.0f, pkDi = 0.0f;

    for (uint32_t f = 0; f < nFrames; ++f) {
        while (evIdx < nEv) {
            const auto* hdr = proc->in_events->get(proc->in_events, evIdx);
            if (hdr->time > f) break;
            inst->handleEvent(hdr);
            ++evIdx;
        }
        if ((f & 63) == 0) inst->syncParamsToEngine(); // parameter changes from events / CCs

        inst->perf.tick(inst->engine);
        double l = 0.0, r = 0.0;
        inst->engine.stepHostSample(l, r);
        if (!std::isfinite(l) || !std::isfinite(r) || std::abs(l) > 1e6 || std::abs(r) > 1e6) {
            inst->engine.reset();
            inst->output.reset();
            l = r = 0.0;
        }

        double sL = 0.0, sR = 0.0;
        inst->output.process(inst->engine, l, r, sL, sR);
        outL[f] = static_cast<float>(std::isfinite(sL) ? sL : 0.0);
        if (outR != outL) outR[f] = static_cast<float>(std::isfinite(sR) ? sR : 0.0);
        const float d = static_cast<float>(std::isfinite(inst->output.di()) ? inst->output.di() : 0.0);
        pkL = std::max(pkL, std::abs(outL[f]));
        pkR = std::max(pkR, std::abs(outR[f]));
        pkDi = std::max(pkDi, std::abs(d));
        if (diPort) {
            for (uint32_t c = 0; c < diPort->channel_count; ++c) diPort->data32[c][f] = d;
        }
    }
    inst->pushModeNotify(proc->out_events);
    inst->pushEdits(proc->out_events);
    if (inst->guiOpen.load(std::memory_order_relaxed)) {
        inst->publishVis(nFrames);
        auto raise = [](std::atomic<float>& a, float v) { if (v > a.load(std::memory_order_relaxed)) a.store(v, std::memory_order_relaxed); };
        raise(inst->pkL, pkL);
        raise(inst->pkR, pkR);
        raise(inst->pkDi, pkDi);
    }

    return CLAP_PROCESS_CONTINUE;
}

static const void* CLAP_ABI pluginGetExtension(const clap_plugin_t*, const char* id) {
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &kAudioPortsExt;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0)  return &kNotePortsExt;
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)      return &kParamsExt;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)       return &kStateExt;
    if (std::strcmp(id, CLAP_EXT_PRESET_LOAD) == 0) return &kPresetLoadExt;
    if (std::strcmp(id, CLAP_EXT_GUI) == 0)         return &kGuiExt;
    if (std::strcmp(id, CLAP_PLUGIN_AS_VST3) == 0)  return &kAsVst3Ext;
    return nullptr;
}
static void CLAP_ABI pluginOnMainThread(const clap_plugin_t*) {}

// ---- Factory & Entry Point ----
static uint32_t CLAP_ABI factoryGetCount(const clap_plugin_factory_t*) { return 1; }
static const clap_plugin_descriptor_t* CLAP_ABI factoryGetDesc(const clap_plugin_factory_t*, uint32_t idx) {
    return (idx == 0) ? &kDescriptor : nullptr;
}
static const clap_plugin_t* CLAP_ABI factoryCreate(const clap_plugin_factory_t*, const clap_host_t* host, const char* id) {
    if (!id || std::strcmp(id, kDescriptor.id) != 0) return nullptr;
    auto* inst = new PluginInstance();
    inst->host = host;
    inst->plugin.desc = &kDescriptor;
    inst->plugin.plugin_data = inst;
    inst->plugin.init = pluginInit;
    inst->plugin.destroy = pluginDestroy;
    inst->plugin.activate = pluginActivate;
    inst->plugin.deactivate = pluginDeactivate;
    inst->plugin.start_processing = pluginStartProcessing;
    inst->plugin.stop_processing = pluginStopProcessing;
    inst->plugin.reset = pluginReset;
    inst->plugin.process = pluginProcess;
    inst->plugin.get_extension = pluginGetExtension;
    inst->plugin.on_main_thread = pluginOnMainThread;
    return &inst->plugin;
}

static const clap_plugin_factory_t kFactory = {factoryGetCount, factoryGetDesc, factoryCreate};

static bool CLAP_ABI entryInit(const char*) { return true; }
static void CLAP_ABI entryDeinit(void) {}
static const void* CLAP_ABI entryGetFactory(const char* id) {
    if (id && std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0) return &kFactory;
    return nullptr;
}

} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION_INIT,
    entryInit,
    entryDeinit,
    entryGetFactory
};
