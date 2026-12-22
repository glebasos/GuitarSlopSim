// LV2 version of the plugin: a thin host around the CLAP plugin linked into the same binary.
// Control ports drive the CLAP parameters, MIDI goes in as raw MIDI events, and the CLAP state is
// saved as one chunk. The metadata (.ttl) comes from tools/lv2_ttl.cpp.

#include "plugin/clap_abi.h"
#include "plugin/lv2_ports.h"

#include <lv2/atom/atom.h>
#include <lv2/atom/util.h>
#include <lv2/core/lv2.h>
#include <lv2/midi/midi.h>
#include <lv2/state/state.h>
#include <lv2/urid/urid.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry;

namespace {

using namespace pglv2;

constexpr uint32_t kMaxParams = 256;
constexpr uint32_t kMaxMidi = 4096; // per run(); more than that in one block is dropped

struct Lv2Plugin {
    clap_host_t host{};
    const clap_plugin_t* plug = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;
    uint32_t numParams = 0;
    double sampleRate = 48000.0;

    LV2_URID midiEvent = 0, atomChunk = 0, stateKey = 0;

    const LV2_Atom_Sequence* events = nullptr;
    float* out[2] = {nullptr, nullptr};
    float* di = nullptr;
    std::array<const float*, kMaxParams> ctl{};
    // Port values already handed to the plugin. A keyswitch or CC can change a parameter behind its
    // port, so only a *moved* port is sent on. NaN = send at the next run().
    std::array<float, kMaxParams> sent{};
    bool adoptPorts = false; // a restored state already holds the parameters: take the ports as they are

    std::array<clap_event_param_value_t, kMaxParams> paramEv{};
    uint32_t numParamEv = 0;
    std::array<clap_event_midi_t, kMaxMidi> midiEv{};
    uint32_t numMidiEv = 0;

    ~Lv2Plugin() {
        if (plug) plug->destroy(plug);
    }
};

const void* CLAP_ABI hostGetExtension(const clap_host_t*, const char*) { return nullptr; }
void CLAP_ABI hostNoop(const clap_host_t*) {}

uint32_t CLAP_ABI paramEvCount(const clap_input_events_t* l) { return static_cast<const Lv2Plugin*>(l->ctx)->numParamEv; }
const clap_event_header_t* CLAP_ABI paramEvGet(const clap_input_events_t* l, uint32_t i) {
    return &static_cast<const Lv2Plugin*>(l->ctx)->paramEv[i].header;
}
uint32_t CLAP_ABI midiEvCount(const clap_input_events_t* l) { return static_cast<const Lv2Plugin*>(l->ctx)->numMidiEv; }
const clap_event_header_t* CLAP_ABI midiEvGet(const clap_input_events_t* l, uint32_t i) {
    return &static_cast<const Lv2Plugin*>(l->ctx)->midiEv[i].header;
}
// The plugin reports keyswitched play modes here; an LV2 plugin cannot move its own input ports
bool CLAP_ABI dropEvent(const clap_output_events_t*, const clap_event_header_t*) { return true; }

LV2_Handle instantiate(const LV2_Descriptor*, double rate, const char* bundlePath, const LV2_Feature* const* features) {
    const LV2_URID_Map* map = nullptr;
    for (int i = 0; features && features[i]; ++i)
        if (std::strcmp(features[i]->URI, LV2_URID__map) == 0) map = static_cast<const LV2_URID_Map*>(features[i]->data);
    if (!map) return nullptr;

    if (!clap_entry.init(bundlePath)) return nullptr;
    const auto* factory = static_cast<const clap_plugin_factory_t*>(clap_entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
    auto self = std::make_unique<Lv2Plugin>();
    self->host.clap_version = CLAP_VERSION_INIT;
    self->host.name = "LV2";
    self->host.vendor = "";
    self->host.url = "";
    self->host.version = "";
    self->host.get_extension = hostGetExtension;
    self->host.request_restart = self->host.request_process = self->host.request_callback = hostNoop;
    self->plug = factory->create_plugin(factory, &self->host, factory->get_plugin_descriptor(factory, 0)->id);
    if (!self->plug || !self->plug->init(self->plug)) return nullptr;
    self->params = static_cast<const clap_plugin_params_t*>(self->plug->get_extension(self->plug, CLAP_EXT_PARAMS));
    self->state = static_cast<const clap_plugin_state_t*>(self->plug->get_extension(self->plug, CLAP_EXT_STATE));
    self->numParams = std::min(self->params->count(self->plug), kMaxParams);
    self->sampleRate = rate;
    self->midiEvent = map->map(map->handle, LV2_MIDI__MidiEvent);
    self->atomChunk = map->map(map->handle, LV2_ATOM__Chunk);
    self->stateKey = map->map(map->handle, kStateUri);
    self->sent.fill(std::numeric_limits<float>::quiet_NaN());
    return self.release();
}

void connectPort(LV2_Handle h, uint32_t port, void* data) {
    auto* self = static_cast<Lv2Plugin*>(h);
    switch (port) {
    case kPortEvents: self->events = static_cast<const LV2_Atom_Sequence*>(data); break;
    case kPortOutL: self->out[0] = static_cast<float*>(data); break;
    case kPortOutR: self->out[1] = static_cast<float*>(data); break;
    case kPortDi: self->di = static_cast<float*>(data); break;
    default:
        if (port - kPortParam0 < self->numParams) self->ctl[port - kPortParam0] = static_cast<const float*>(data);
        break;
    }
}

void activate(LV2_Handle h) { // re-initialises the engine, so nothing rings on from before
    auto* self = static_cast<Lv2Plugin*>(h);
    self->plug->activate(self->plug, self->sampleRate, 1, 8192);
    self->plug->start_processing(self->plug);
}

void deactivate(LV2_Handle h) {
    auto* self = static_cast<Lv2Plugin*>(h);
    self->plug->stop_processing(self->plug);
    self->plug->deactivate(self->plug);
}

void collectParams(Lv2Plugin* self) {
    self->numParamEv = 0;
    for (uint32_t i = 0; i < self->numParams; ++i) {
        if (!self->ctl[i]) continue;
        const float v = *self->ctl[i];
        if (!std::isfinite(v) || v == self->sent[i]) continue;
        self->sent[i] = v;
        if (self->adoptPorts) continue;
        clap_event_param_value_t& ev = self->paramEv[self->numParamEv++];
        ev = {};
        ev.header.size = sizeof(ev);
        ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.header.type = CLAP_EVENT_PARAM_VALUE;
        ev.param_id = i;
        ev.note_id = ev.port_index = ev.channel = ev.key = -1;
        ev.value = v;
    }
    self->adoptPorts = false;
}

void collectMidi(Lv2Plugin* self, uint32_t nFrames) {
    self->numMidiEv = 0;
    if (!self->events) return;
    LV2_ATOM_SEQUENCE_FOREACH (self->events, ev) {
        if (ev->body.type != self->midiEvent || ev->body.size < 1 || ev->body.size > 3) continue; // no sysex
        if (self->numMidiEv == kMaxMidi) break;
        const auto* msg = reinterpret_cast<const uint8_t*>(ev + 1);
        clap_event_midi_t& m = self->midiEv[self->numMidiEv++];
        m = {};
        m.header.size = sizeof(m);
        m.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        m.header.type = CLAP_EVENT_MIDI;
        m.header.time = static_cast<uint32_t>(std::clamp<int64_t>(ev->time.frames, 0, nFrames ? nFrames - 1 : 0));
        std::memcpy(m.data, msg, ev->body.size);
    }
}

void run(LV2_Handle h, uint32_t nFrames) {
    auto* self = static_cast<Lv2Plugin*>(h);
    const clap_output_events_t outEv{self, dropEvent};
    collectParams(self);
    if (self->numParamEv) { // flush before process(), so that a new instrument is set up only once
        const clap_input_events_t in{self, paramEvCount, paramEvGet};
        self->params->flush(self->plug, &in, &outEv);
    }
    if (nFrames == 0 || !self->out[0] || !self->out[1]) return;
    collectMidi(self, nFrames);

    clap_audio_buffer_t bufs[2]{};
    bufs[0].data32 = self->out;
    bufs[0].channel_count = 2;
    bufs[1].data32 = &self->di;
    bufs[1].channel_count = 1;
    const clap_input_events_t in{self, midiEvCount, midiEvGet};
    clap_process_t proc{};
    proc.steady_time = -1;
    proc.frames_count = nFrames;
    proc.audio_outputs = bufs;
    proc.audio_outputs_count = self->di ? 2 : 1;
    proc.in_events = &in;
    proc.out_events = &outEv;
    self->plug->process(self->plug, &proc);
}

void cleanup(LV2_Handle h) {
    delete static_cast<Lv2Plugin*>(h);
    clap_entry.deinit();
}

// ---- state ----
int64_t CLAP_ABI writeBytes(const clap_ostream_t* s, const void* data, uint64_t n) {
    auto* v = static_cast<std::vector<uint8_t>*>(s->ctx);
    const auto* b = static_cast<const uint8_t*>(data);
    v->insert(v->end(), b, b + n);
    return static_cast<int64_t>(n);
}

struct ReadCursor {
    const uint8_t* data;
    size_t left;
};
int64_t CLAP_ABI readBytes(const clap_istream_t* s, void* dst, uint64_t n) {
    auto* c = static_cast<ReadCursor*>(s->ctx);
    const size_t take = std::min(static_cast<size_t>(n), c->left);
    std::memcpy(dst, c->data, take);
    c->data += take;
    c->left -= take;
    return static_cast<int64_t>(take);
}

LV2_State_Status saveState(LV2_Handle h, LV2_State_Store_Function store, LV2_State_Handle sh, uint32_t,
                           const LV2_Feature* const*) {
    auto* self = static_cast<Lv2Plugin*>(h);
    std::vector<uint8_t> blob;
    const clap_ostream_t os{&blob, writeBytes};
    if (!self->state->save(self->plug, &os)) return LV2_STATE_ERR_UNKNOWN;
    return store(sh, self->stateKey, blob.data(), blob.size(), self->atomChunk, LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE);
}

LV2_State_Status restoreState(LV2_Handle h, LV2_State_Retrieve_Function retrieve, LV2_State_Handle sh, uint32_t,
                              const LV2_Feature* const*) {
    auto* self = static_cast<Lv2Plugin*>(h);
    size_t size = 0;
    uint32_t type = 0, flags = 0;
    const void* data = retrieve(sh, self->stateKey, &size, &type, &flags);
    if (!data) return LV2_STATE_ERR_NO_PROPERTY;
    if (type != self->atomChunk) return LV2_STATE_ERR_BAD_TYPE;
    ReadCursor cur{static_cast<const uint8_t*>(data), size};
    const clap_istream_t is{&cur, readBytes};
    if (!self->state->load(self->plug, &is)) return LV2_STATE_ERR_UNKNOWN;
    self->sent.fill(std::numeric_limits<float>::quiet_NaN());
    self->adoptPorts = true;
    return LV2_STATE_SUCCESS;
}

const LV2_State_Interface kStateInterface = {saveState, restoreState};

const void* extensionData(const char* uri) {
    return std::strcmp(uri, LV2_STATE__interface) == 0 ? &kStateInterface : nullptr;
}

const LV2_Descriptor kDescriptor = {kPluginUri, instantiate, connectPort, activate, run, deactivate, cleanup, extensionData};

} // namespace

LV2_SYMBOL_EXPORT const LV2_Descriptor* lv2_descriptor(uint32_t index) { return index == 0 ? &kDescriptor : nullptr; }
