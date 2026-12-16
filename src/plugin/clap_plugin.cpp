#include "clap_abi.h"
#include "core/guitar_engine.h"
#include "core/performance_layer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

namespace {

enum ParamId : clap_id {
    kParamInstrument = 0,
    kParamPluckStyle = 1,
    kParamPickPos    = 2,
    kParamPickupSel  = 3,
    kParamElecVol    = 4,
    kParamElecTone   = 5,
    kParamPalmMute   = 6,
    kParamGainDb     = 7,
    kNumParams       = 8
};

struct PluginInstance {
    clap_plugin_t plugin{};
    const clap_host_t* host = nullptr;

    double sampleRate = 48000.0;
    bool active = false;

    // Atomic parameter state (lock-free between main thread & audio thread)
    std::atomic<double> params[kNumParams];
    int appliedInstrument = -1;
    int appliedPickupSel = -1;
    double appliedElecVol = -1.0;
    double appliedElecTone = -1.0;
    double appliedPalmMute = -1.0;

    // Vibrato LFO (CC1 mod wheel)
    double modWheel = 0.0;
    double pitchWheelSemi = 0.0;
    double vibPhase = 0.0;

    pg::GuitarEngine engine;
    pg::PerformanceLayer perf;

    PluginInstance() {
        params[kParamInstrument].store(0.0); // Classical Spruce
        params[kParamPluckStyle].store(1.0); // Medium Pick
        params[kParamPickPos].store(0.82);
        params[kParamPickupSel].store(4.0);  // Neck
        params[kParamElecVol].store(1.0);
        params[kParamElecTone].store(0.88);
        params[kParamPalmMute].store(0.0);
        params[kParamGainDb].store(0.0);
    }

    void syncParamsToEngine() {
        int instIdx = std::clamp(static_cast<int>(std::llround(params[kParamInstrument].load())), 0, 4);
        if (instIdx != appliedInstrument) {
            appliedInstrument = instIdx;
            engine.init(static_cast<pg::InstrumentType>(instIdx), sampleRate, pg::StringSolverType::ModalSav);
            perf.init(sampleRate);
            appliedPickupSel = -1;
            appliedElecVol = -1.0;
            appliedElecTone = -1.0;
            appliedPalmMute = -1.0;
        }

        int styleIdx = std::clamp(static_cast<int>(std::llround(params[kParamPluckStyle].load())), 0, 3);
        perf.setPluckStyle(static_cast<pg::PluckStyle>(styleIdx));
        perf.setPickPosition(params[kParamPickPos].load());

        int puSel = std::clamp(static_cast<int>(std::llround(params[kParamPickupSel].load())), 0, 4);
        if (puSel != appliedPickupSel) {
            appliedPickupSel = puSel;
            engine.setPickupSelector(static_cast<pg::ElectricPath::PickupSelector>(puSel));
        }

        double ev = params[kParamElecVol].load();
        double et = params[kParamElecTone].load();
        if (std::abs(ev - appliedElecVol) > 1e-4 || std::abs(et - appliedElecTone) > 1e-4) {
            appliedElecVol = ev;
            appliedElecTone = et;
            engine.setElectricKnobs(ev, et);
        }

        double pm = params[kParamPalmMute].load();
        if (std::abs(pm - appliedPalmMute) > 1e-4) {
            appliedPalmMute = pm;
            engine.setAllPalmMute(pm);
        }
    }

    void handleEvent(const clap_event_header_t* hdr) {
        if (hdr->space_id != CLAP_CORE_EVENT_SPACE_ID) return;

        if (hdr->type == CLAP_EVENT_NOTE_ON) {
            auto* ev = reinterpret_cast<const clap_event_note_t*>(hdr);
            perf.noteOn(engine, ev->key, std::clamp(ev->velocity, 0.05, 1.0));
        } else if (hdr->type == CLAP_EVENT_NOTE_OFF || hdr->type == CLAP_EVENT_NOTE_CHOKE) {
            auto* ev = reinterpret_cast<const clap_event_note_t*>(hdr);
            perf.noteOff(engine, ev->key);
        } else if (hdr->type == CLAP_EVENT_PARAM_VALUE) {
            auto* ev = reinterpret_cast<const clap_event_param_value_t*>(hdr);
            if (ev->param_id < kNumParams) {
                params[ev->param_id].store(ev->value);
            }
        } else if (hdr->type == CLAP_EVENT_MIDI) {
            auto* ev = reinterpret_cast<const clap_event_midi_t*>(hdr);
            uint8_t status = ev->data[0] & 0xF0;
            uint8_t d1 = ev->data[1];
            uint8_t d2 = ev->data[2];
            if (status == 0x90 && d2 > 0) {
                perf.noteOn(engine, d1, d2 / 127.0);
            } else if (status == 0x80 || (status == 0x90 && d2 == 0)) {
                perf.noteOff(engine, d1);
            } else if (status == 0xE0) {
                int bend14 = (static_cast<int>(d2) << 7) | d1;
                pitchWheelSemi = ((bend14 - 8192) / 8192.0) * 2.0; // +/- 2 semitones
            } else if (status == 0xB0) {
                if (d1 == 1) modWheel = d2 / 127.0;
                else if (d1 == 64) perf.setSustainPedal(d2 >= 64);
                else if (d1 == 74) params[kParamElecTone].store(d2 / 127.0);
                else if (d1 == 120 || d1 == 123) engine.reset();
            }
        }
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
    "0.1.0",
    "First-principles physical guitar simulator (Acoustic/Classical + Clean Electric)",
    kFeatures
};

// ---- Audio Ports Extension ----
static uint32_t CLAP_ABI audioPortsCount(const clap_plugin_t*, bool isInput) {
    return isInput ? 0 : 1;
}
static bool CLAP_ABI audioPortsGet(const clap_plugin_t*, uint32_t index, bool isInput, clap_audio_port_info_t* info) {
    if (isInput || index != 0) return false;
    std::memset(info, 0, sizeof(*info));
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
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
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
    info->id = idx;
    info->flags = CLAP_PARAM_IS_AUTOMATABLE;
    switch (idx) {
    case kParamInstrument:
        info->flags |= CLAP_PARAM_IS_STEPPED;
        std::snprintf(info->name, sizeof(info->name), "Instrument");
        info->min_value = 0.0; info->max_value = 4.0; info->default_value = 0.0;
        break;
    case kParamPluckStyle:
        info->flags |= CLAP_PARAM_IS_STEPPED;
        std::snprintf(info->name, sizeof(info->name), "Pluck Style");
        info->min_value = 0.0; info->max_value = 3.0; info->default_value = 1.0;
        break;
    case kParamPickPos:
        std::snprintf(info->name, sizeof(info->name), "Pick Position");
        info->min_value = 0.15; info->max_value = 0.95; info->default_value = 0.82;
        break;
    case kParamPickupSel:
        info->flags |= CLAP_PARAM_IS_STEPPED;
        std::snprintf(info->name, sizeof(info->name), "Pickup Selector");
        info->min_value = 0.0; info->max_value = 4.0; info->default_value = 4.0;
        break;
    case kParamElecVol:
        std::snprintf(info->name, sizeof(info->name), "Electric Volume");
        info->min_value = 0.0; info->max_value = 1.0; info->default_value = 1.0;
        break;
    case kParamElecTone:
        std::snprintf(info->name, sizeof(info->name), "Electric Tone");
        info->min_value = 0.0; info->max_value = 1.0; info->default_value = 0.88;
        break;
    case kParamPalmMute:
        std::snprintf(info->name, sizeof(info->name), "Palm Mute");
        info->min_value = 0.0; info->max_value = 1.0; info->default_value = 0.0;
        break;
    case kParamGainDb:
        std::snprintf(info->name, sizeof(info->name), "Output Gain (dB)");
        info->min_value = -18.0; info->max_value = 18.0; info->default_value = 0.0;
        break;
    }
    return true;
}

static bool CLAP_ABI paramsGetValue(const clap_plugin_t* p, clap_id id, double* out) {
    if (id >= kNumParams || !out) return false;
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    *out = inst->params[id].load();
    return true;
}

static bool CLAP_ABI paramsValueToText(const clap_plugin_t*, clap_id id, double val, char* buf, uint32_t cap) {
    if (id == kParamInstrument) {
        static const char* kNames[5] = {"Classical Spruce", "Classical Cedar", "Acoustic Dreadnought", "Clean Strat", "Clean Les Paul PAF"};
        int i = std::clamp(static_cast<int>(std::llround(val)), 0, 4);
        std::snprintf(buf, cap, "%s", kNames[i]);
        return true;
    }
    if (id == kParamPluckStyle) {
        static const char* kStyles[4] = {"Stiff Pick", "Medium Pick", "Finger Nail", "Finger Flesh"};
        int i = std::clamp(static_cast<int>(std::llround(val)), 0, 3);
        std::snprintf(buf, cap, "%s", kStyles[i]);
        return true;
    }
    if (id == kParamPickupSel) {
        static const char* kPu[5] = {"Bridge", "Bridge + Mid", "Middle", "Mid + Neck", "Neck"};
        int i = std::clamp(static_cast<int>(std::llround(val)), 0, 4);
        std::snprintf(buf, cap, "%s", kPu[i]);
        return true;
    }
    if (id == kParamGainDb) {
        std::snprintf(buf, cap, "%+.1f dB", val);
        return true;
    }
    std::snprintf(buf, cap, "%.0f%%", val * 100.0);
    return true;
}

static bool CLAP_ABI paramsTextToValue(const clap_plugin_t*, clap_id, const char* txt, double* out) {
    if (!txt || !out) return false;
    *out = std::atof(txt);
    return true;
}

static void CLAP_ABI paramsFlush(const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    if (!in) return;
    uint32_t n = in->size(in);
    for (uint32_t i = 0; i < n; ++i) inst->handleEvent(in->get(in, i));
}

static const clap_plugin_params_t kParamsExt = {
    paramsCount, paramsGetInfo, paramsGetValue, paramsValueToText, paramsTextToValue, paramsFlush
};

// ---- State Extension ----
static bool CLAP_ABI stateSave(const clap_plugin_t* p, const clap_ostream_t* stream) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    double vals[kNumParams];
    for (int i = 0; i < kNumParams; ++i) vals[i] = inst->params[i].load();
    return stream->write(stream, vals, sizeof(vals)) == static_cast<int64_t>(sizeof(vals));
}

static bool CLAP_ABI stateLoad(const clap_plugin_t* p, const clap_istream_t* stream) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    double vals[kNumParams];
    if (stream->read(stream, vals, sizeof(vals)) != static_cast<int64_t>(sizeof(vals))) return false;
    for (int i = 0; i < kNumParams; ++i) inst->params[i].store(vals[i]);
    return true;
}

static const clap_plugin_state_t kStateExt = {stateSave, stateLoad};

// ---- Core Plugin Lifecycle ----
static bool CLAP_ABI pluginInit(const clap_plugin_t*) { return true; }
static void CLAP_ABI pluginDestroy(const clap_plugin_t* p) {
    delete static_cast<PluginInstance*>(p->plugin_data);
}
static bool CLAP_ABI pluginActivate(const clap_plugin_t* p, double sampleRate, uint32_t, uint32_t) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    inst->sampleRate = std::clamp(sampleRate, 22050.0, 192000.0);
    inst->appliedInstrument = -1;
    inst->syncParamsToEngine();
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
}

static clap_process_status CLAP_ABI pluginProcess(const clap_plugin_t* p, const clap_process_t* proc) {
    auto* inst = static_cast<PluginInstance*>(p->plugin_data);
    if (!proc || proc->audio_outputs_count == 0 || !proc->audio_outputs[0].data32) {
        return CLAP_PROCESS_CONTINUE;
    }

    float* outL = proc->audio_outputs[0].data32[0];
    float* outR = (proc->audio_outputs[0].channel_count > 1) ? proc->audio_outputs[0].data32[1] : outL;
    const uint32_t nFrames = proc->frames_count;
    const uint32_t nEv = proc->in_events ? proc->in_events->size(proc->in_events) : 0;
    uint32_t evIdx = 0;

    inst->syncParamsToEngine();
    const double gainLin = std::pow(10.0, inst->params[kParamGainDb].load() / 20.0) *
                           (inst->engine.isElectric() ? 0.28 : 0.0022);

    for (uint32_t f = 0; f < nFrames; ++f) {
        while (evIdx < nEv) {
            const auto* hdr = proc->in_events->get(proc->in_events, evIdx);
            if (hdr->time > f) break;
            inst->handleEvent(hdr);
            ++evIdx;
        }
        // Subtle periodic parameter sync on block edges or param events
        if ((f & 63) == 0) {
            inst->syncParamsToEngine();
            double vib = 0.0;
            if (inst->modWheel > 0.01) {
                inst->vibPhase += pg::kTwoPi * 5.2 * (64.0 / inst->sampleRate);
                if (inst->vibPhase > pg::kTwoPi) inst->vibPhase -= pg::kTwoPi;
                vib = 0.35 * inst->modWheel * std::sin(inst->vibPhase);
            }
            inst->perf.setGlobalPitchBend(inst->engine, inst->pitchWheelSemi + vib);
        }

        inst->perf.tick(inst->engine);
        double l = 0.0, r = 0.0;
        inst->engine.stepHostSample(l, r);
        if (!std::isfinite(l) || !std::isfinite(r) || std::abs(l) > 1e6 || std::abs(r) > 1e6) {
            inst->engine.reset();
            l = r = 0.0;
        }

        // Soft studio safety ceiling (never hard-clips)
        double sL = std::tanh(l * gainLin);
        double sR = std::tanh(r * gainLin);
        outL[f] = static_cast<float>(std::isfinite(sL) ? sL : 0.0);
        if (outR != outL) outR[f] = static_cast<float>(std::isfinite(sR) ? sR : 0.0);
    }

    return CLAP_PROCESS_CONTINUE;
}

static const void* CLAP_ABI pluginGetExtension(const clap_plugin_t*, const char* id) {
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &kAudioPortsExt;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0)  return &kNotePortsExt;
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)      return &kParamsExt;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)       return &kStateExt;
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
