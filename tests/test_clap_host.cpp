#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "plugin/clap_abi.h"
#include "plugin_script.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

// Heterogeneous, time-sorted input event list (each event stored in its own byte block)
struct EventList {
    std::vector<std::vector<uint8_t>> blobs;
    template <class T> void add(const T& ev) {
        const auto* b = reinterpret_cast<const uint8_t*>(&ev);
        blobs.emplace_back(b, b + sizeof(T));
    }
    static uint32_t CLAP_ABI sz(const clap_input_events_t* list) {
        return static_cast<uint32_t>(static_cast<const EventList*>(list->ctx)->blobs.size());
    }
    static const clap_event_header_t* CLAP_ABI get(const clap_input_events_t* list, uint32_t idx) {
        return reinterpret_cast<const clap_event_header_t*>(static_cast<const EventList*>(list->ctx)->blobs[idx].data());
    }
};

struct OutEvents {
    std::vector<clap_event_param_value_t> params;
    static bool CLAP_ABI push(const clap_output_events_t* list, const clap_event_header_t* ev) {
        auto* self = static_cast<OutEvents*>(list->ctx);
        if (ev->type == CLAP_EVENT_PARAM_VALUE) self->params.push_back(*reinterpret_cast<const clap_event_param_value_t*>(ev));
        return true;
    }
};

clap_event_header_t header(uint16_t type, uint32_t size, uint32_t time = 0) {
    clap_event_header_t h{};
    h.size = size;
    h.time = time;
    h.space_id = CLAP_CORE_EVENT_SPACE_ID;
    h.type = type;
    return h;
}
clap_event_note_t note(uint16_t type, int key, double vel, int channel = 0, int32_t id = -1, uint32_t time = 0) {
    clap_event_note_t n{};
    n.header = header(type, sizeof(n), time);
    n.note_id = id;
    n.port_index = 0;
    n.channel = static_cast<int16_t>(channel);
    n.key = static_cast<int16_t>(key);
    n.velocity = vel;
    return n;
}
clap_event_midi_t midi(uint8_t s, uint8_t d1, uint8_t d2, uint32_t time = 0) {
    clap_event_midi_t m{};
    m.header = header(CLAP_EVENT_MIDI, sizeof(m), time);
    m.data[0] = s; m.data[1] = d1; m.data[2] = d2;
    return m;
}
clap_event_param_value_t paramEv(clap_id id, double v) {
    clap_event_param_value_t p{};
    p.header = header(CLAP_EVENT_PARAM_VALUE, sizeof(p));
    p.param_id = id;
    p.note_id = -1; p.port_index = -1; p.channel = -1; p.key = -1;
    p.value = v;
    return p;
}

struct MemStream {
    std::vector<uint8_t> data;
    size_t pos = 0;
    size_t maxRead = SIZE_MAX; // simulate a host that returns partial reads
    static int64_t CLAP_ABI write(const clap_ostream_t* s, const void* buf, uint64_t n) {
        auto* ms = static_cast<MemStream*>(s->ctx);
        const auto* b = static_cast<const uint8_t*>(buf);
        ms->data.insert(ms->data.end(), b, b + n);
        return static_cast<int64_t>(n);
    }
    static int64_t CLAP_ABI read(const clap_istream_t* s, void* buf, uint64_t n) {
        auto* ms = static_cast<MemStream*>(s->ctx);
        size_t avail = ms->data.size() - ms->pos;
        size_t take = std::min({static_cast<size_t>(n), avail, ms->maxRead});
        if (take > 0) {
            std::memcpy(buf, ms->data.data() + ms->pos, take);
            ms->pos += take;
        }
        return static_cast<int64_t>(take);
    }
};

bool check(const std::string& label, bool cond, const std::string& detail = "") {
    std::cout << (cond ? "  [PASS] " : "  [FAIL] ") << label << (detail.empty() ? "" : " -- " + detail) << "\n";
    return cond;
}

} // namespace

int main() {
    std::cout << "=== CLAP 1.2.2 Plugin Host Verification (PhysicalGuitar.clap) ===\n";
    HMODULE mod = LoadLibraryA("build\\PhysicalGuitar.clap");
    if (!mod) mod = LoadLibraryA("PhysicalGuitar.clap");
    if (!mod) {
        std::cerr << "[FAIL] Could not load PhysicalGuitar.clap\n";
        return 1;
    }

    auto* entry = reinterpret_cast<const clap_plugin_entry_t*>(GetProcAddress(mod, "clap_entry"));
    if (!entry || !entry->init || !entry->get_factory) {
        std::cerr << "[FAIL] Missing clap_entry export\n";
        return 1;
    }
    entry->init("PhysicalGuitar.clap");

    auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!factory || factory->get_plugin_count(factory) != 1) {
        std::cerr << "[FAIL] Invalid plugin factory\n";
        return 1;
    }
    const auto* desc = factory->get_plugin_descriptor(factory, 0);
    std::cout << "  [PASS] Loaded CLAP plugin: " << desc->name << " (" << desc->id << ") v" << desc->version << "\n";

    clap_host_t host{};
    host.clap_version = CLAP_VERSION_INIT;
    host.name = "PhysicalGuitarTestHost";

    const clap_plugin_t* plug = factory->create_plugin(factory, &host, desc->id);
    if (!plug || !plug->init(plug)) {
        std::cerr << "[FAIL] Plugin init failed\n";
        return 1;
    }

    auto* params = static_cast<const clap_plugin_params_t*>(plug->get_extension(plug, CLAP_EXT_PARAMS));
    auto* state  = static_cast<const clap_plugin_state_t*>(plug->get_extension(plug, CLAP_EXT_STATE));
    auto* aPorts = static_cast<const clap_plugin_audio_ports_t*>(plug->get_extension(plug, CLAP_EXT_AUDIO_PORTS));
    auto* nPorts = static_cast<const clap_plugin_note_ports_t*>(plug->get_extension(plug, CLAP_EXT_NOTE_PORTS));

    if (!params || !state || !aPorts || !nPorts) {
        std::cerr << "[FAIL] Missing required CLAP extensions\n";
        return 1;
    }
    bool ok = true;
    const uint32_t nParams = params->count(plug);
    clap_note_port_info_t npi{};
    nPorts->get(plug, 0, true, &npi);
    ok &= check("Extensions: 40 params (31 up to v0.5 + 9 output stage / touch / humanize), stereo out + mono DI port, MPE note dialect",
                nParams == 40 && aPorts->count(plug, false) == 2 && (npi.supported_dialects & CLAP_NOTE_DIALECT_MIDI_MPE) != 0,
                "params=" + std::to_string(nParams) + ", audioOut=" + std::to_string(aPorts->count(plug, false)) +
                    ", noteIn=" + std::to_string(nPorts->count(plug, true)));
    bool infoOk = true;
    for (uint32_t i = 0; i < nParams; ++i) {
        clap_param_info_t info{};
        double v = 0.0;
        char txt[64];
        infoOk &= params->get_info(plug, i, &info) && info.id == i && info.min_value <= info.default_value &&
                  info.default_value <= info.max_value && params->get_value(plug, i, &v) && v == info.default_value &&
                  params->value_to_text(plug, i, v, txt, sizeof(txt));
    }
    ok &= check("Every parameter has info, its default value and a text form", infoOk);
    {
        clap_param_info_t info{};
        char txt[64] = "";
        params->get_info(plug, 0, &info);
        params->value_to_text(plug, 0, 9.0, txt, sizeof(txt));
        ok &= check("Instrument parameter covers all 10 instruments (incl. bass, 7/8-string, 12-string)",
                    info.max_value == 9.0 && std::string(txt).find("12") != std::string::npos, txt);
    }

    // State: v2 round trip (with a host that reads 5 bytes at a time)
    {
        MemStream ms;
        clap_ostream_t os{&ms, MemStream::write};
        ms.maxRead = 5;
        clap_istream_t is{&ms, MemStream::read};
        const bool rt = state->save(plug, &os) && state->load(plug, &is);
        uint32_t ver = 0;
        if (ms.data.size() >= 8) std::memcpy(&ver, ms.data.data() + 4, 4);
        ok &= check("State v5 save/load round trip with partial reads (params + IR path + build JSON)",
                    rt && ver == 5 && ms.data.size() > 12 + 8 * 40 + 8,
                    std::to_string(ms.data.size()) + " bytes");
    }
    // State: a v2 blob (26 params, no IR path) still loads; the 5 newer params keep their defaults
    {
        MemStream ms;
        const uint32_t hdr[3] = {0x31534750, 2, 26};
        ms.data.resize(12 + 8 * 26);
        std::memcpy(ms.data.data(), hdr, 12);
        for (int i = 0; i < 26; ++i) {
            clap_param_info_t info{};
            params->get_info(plug, static_cast<clap_id>(i), &info);
            const double v = (i == 0) ? 4.0 : info.default_value;
            std::memcpy(ms.data.data() + 12 + 8 * i, &v, 8);
        }
        clap_istream_t is{&ms, MemStream::read};
        const bool loaded = state->load(plug, &is);
        double inst = -1, strum = -1;
        params->get_value(plug, 0, &inst);
        params->get_value(plug, 28, &strum);
        ok &= check("A v2 (220-byte) state loads; strum speed falls back to its default", loaded && inst == 4.0 && strum == 22.0);
    }
    // Preset-load extension: a JSON guitar preset sets the parameters (bass, fretless, strum)
    {
        auto* pl = static_cast<const clap_plugin_preset_load_t*>(plug->get_extension(plug, CLAP_EXT_PRESET_LOAD));
        const char* path = "build\\test_host_preset.json";
        FILE* f = nullptr;
        if (fopen_s(&f, path, "wb") == 0 && f) {
            const char* js = "{ \"name\": \"Test bass\", \"instrument\": { \"index\": 5, \"fretless\": true, \"tuning\": [26, 33, 38, 43] },"
                             " \"technique\": { \"strumMs\": 40 }, \"build\": { \"scaleLengthMm\": 864, \"gauge\": [1.1, 1, 1, 0.9] } }";
            std::fwrite(js, 1, std::strlen(js), f);
            std::fclose(f);
        }
        const bool loaded = pl && pl->from_location(plug, CLAP_PRESET_DISCOVERY_LOCATION_FILE, path, nullptr);
        double inst = -1, fl = -1, st = -1;
        params->get_value(plug, 0, &inst);
        params->get_value(plug, 26, &fl);
        params->get_value(plug, 28, &st);
        double om = -1;
        params->get_value(plug, 31, &om); // no "output" section in this file
        ok &= check("A preset without output settings leaves the plugin on Line Out", om == 0.0);
        const bool bad = pl && pl->from_location(plug, CLAP_PRESET_DISCOVERY_LOCATION_FILE, "build\\no_such_preset.json", nullptr);
        ok &= check("Preset-load: a JSON preset sets instrument, fretless and strum speed; a missing file is refused",
                    loaded && inst == 5.0 && fl == 1.0 && st == 40.0 && !bad);
        // back to the defaults for the checks below
        MemStream ms;
        const uint32_t hdr[3] = {0x31534750, 3, 0};
        ms.data.resize(16);
        std::memcpy(ms.data.data(), hdr, 12);
        clap_istream_t is{&ms, MemStream::read};
        state->load(plug, &is);
    }

    // State: v3 carries the body IR path; the IR is reloaded from disk (a missing file is dropped)
    {
        const std::string wavPath = "build\\test_host_ir.wav";
        {
            const int n = 256;
            std::vector<int16_t> pcm(n, 0);
            for (int i = 0; i < n; ++i) pcm[i] = static_cast<int16_t>(20000.0 * std::exp(-i / 20.0) * (i % 2 ? -1 : 1));
            FILE* f = nullptr;
            if (fopen_s(&f, wavPath.c_str(), "wb") != 0) f = nullptr;
            if (f) {
                auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
                auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
                std::fwrite("RIFF", 1, 4, f); u32(36 + 2 * n); std::fwrite("WAVEfmt ", 1, 8, f);
                u32(16); u16(1); u16(1); u32(48000); u32(96000); u16(2); u16(16);
                std::fwrite("data", 1, 4, f); u32(2 * n); std::fwrite(pcm.data(), 2, n, f);
                std::fclose(f);
            }
        }
        auto stateWithPath = [&](const std::string& path) {
            MemStream ms;
            const uint32_t hdr[3] = {0x31534750, 3, 31};
            ms.data.resize(12 + 8 * 31 + 4 + path.size());
            std::memcpy(ms.data.data(), hdr, 12);
            for (int i = 0; i < 31; ++i) {
                clap_param_info_t info{};
                params->get_info(plug, static_cast<clap_id>(i), &info);
                double v = info.default_value;
                if (i == 0) v = 2.0;  // dreadnought
                if (i == 27) v = 1.0; // Body Output = Piezo + IR
                std::memcpy(ms.data.data() + 12 + 8 * i, &v, 8);
            }
            const uint32_t n = static_cast<uint32_t>(path.size());
            std::memcpy(ms.data.data() + 12 + 8 * 31, &n, 4);
            std::memcpy(ms.data.data() + 16 + 8 * 31, path.data(), path.size());
            return ms;
        };
        auto savedPath = [&]() {
            MemStream out;
            clap_ostream_t os{&out, MemStream::write};
            state->save(plug, &os);
            uint32_t n = 0;
            if (out.data.size() >= 16 + 8 * 40) std::memcpy(&n, out.data.data() + 12 + 8 * 40, 4);
            return std::string(reinterpret_cast<const char*>(out.data.data() + 16 + 8 * 40), n);
        };
        MemStream good = stateWithPath(wavPath);
        clap_istream_t isG{&good, MemStream::read};
        const bool l1 = state->load(plug, &isG);
        const std::string p1 = savedPath();
        MemStream missing = stateWithPath("build\\no_such_ir.wav");
        clap_istream_t isM{&missing, MemStream::read};
        const bool l2 = state->load(plug, &isM);
        const std::string p2 = savedPath();
        ok &= check("State v3 keeps the body IR path (reloaded from disk; a missing file loads as no IR)",
                    l1 && p1 == wavPath && l2 && p2 == "build\\no_such_ir.wav", "saved='" + p1 + "' then '" + p2 + "'");
        MemStream back = stateWithPath(wavPath); // keep the IR for the processing checks below
        clap_istream_t isB{&back, MemStream::read};
        state->load(plug, &isB);
    }
    // State: legacy v0.1 blob (8 raw doubles) loads; new parameters fall back to defaults
    {
        MemStream ms;
        const double legacy[8] = {3.0, 2.0, 0.70, 0.0, 0.9, 0.5, 0.25, -3.0};
        ms.data.resize(sizeof(legacy));
        std::memcpy(ms.data.data(), legacy, sizeof(legacy));
        clap_istream_t is{&ms, MemStream::read};
        const bool loaded = state->load(plug, &is);
        double inst = -1, palm = -1, mode = -1, slide = -1;
        params->get_value(plug, 0, &inst);
        params->get_value(plug, 6, &palm);
        params->get_value(plug, 8, &mode);
        params->get_value(plug, 12, &slide);
        ok &= check("Legacy 64-byte state loads (instrument, palm kept; new params at defaults)",
                    loaded && inst == 3.0 && palm == 0.25 && mode == 0.0 && slide == 120.0);
        MemStream bad;
        bad.data.assign(20, 0xAB);
        clap_istream_t isBad{&bad, MemStream::read};
        ok &= check("A malformed 20-byte blob is rejected", !state->load(plug, &isBad));
    }

    // Activate & process: chord, then legato via keyswitch, MPE bends, note expressions
    plug->activate(plug, 48000.0, 64, 512);
    plug->start_processing(plug);

    const uint32_t blk = 256;
    std::vector<float> bufL(blk, 0.0f), bufR(blk, 0.0f);
    float* chPtrs[2] = {bufL.data(), bufR.data()};
    clap_audio_buffer_t outBuf{};
    outBuf.data32 = chPtrs;
    outBuf.channel_count = 2;

    float maxAbs = 0.0f;
    bool allFinite = true;
    OutEvents outEv;
    auto process = [&](EventList& evs) {
        clap_input_events_t inEv{&evs, EventList::sz, EventList::get};
        clap_output_events_t out{&outEv, OutEvents::push};
        clap_process_t proc{};
        proc.frames_count = blk;
        proc.audio_outputs = &outBuf;
        proc.audio_outputs_count = 1;
        proc.in_events = &inEv;
        proc.out_events = &out;
        plug->process(plug, &proc);
        for (uint32_t i = 0; i < blk; ++i) {
            if (!std::isfinite(bufL[i]) || !std::isfinite(bufR[i])) allFinite = false;
            maxAbs = std::max(maxAbs, std::max(std::abs(bufL[i]), std::abs(bufR[i])));
        }
    };

    for (int b = 0; b < 40; ++b) {
        EventList evs;
        if (b == 0) evs.add(paramEv(32, 0.0)); // Line Out trim: the old states above loaded +12 dB
        if (b == 0) for (int key : {40, 47, 52, 56, 59, 64}) evs.add(note(CLAP_EVENT_NOTE_ON, key, 0.85));
        process(evs);
    }
    const bool chordOk = allFinite && maxAbs > 0.01f && maxAbs <= 1.0f;
    ok &= check("Chord: process() produces bounded stereo audio", chordOk, "peak=" + std::to_string(maxAbs));

    // Keyswitch C#0 (Legato) is consumed and reported back to the host as a Play Mode change
    {
        EventList evs;
        evs.add(note(CLAP_EVENT_NOTE_ON, 13, 0.8));
        evs.add(note(CLAP_EVENT_NOTE_OFF, 13, 0.0));
        process(evs);
        double mode = -1;
        params->get_value(plug, 8, &mode);
        const bool notified = !outEv.params.empty() && outEv.params.back().param_id == 8 && outEv.params.back().value == 1.0;
        ok &= check("Keyswitch C#0 selects Legato and notifies the host", mode == 1.0 && notified);
    }
    // Legato phrase + pitch wheel + mod wheel + aftertouch (MIDI dialect)
    {
        maxAbs = 0.0f;
        for (int b = 0; b < 30; ++b) {
            EventList evs;
            if (b == 0) evs.add(note(CLAP_EVENT_NOTE_ON, 62, 0.8, 0, 101));
            if (b == 6) evs.add(note(CLAP_EVENT_NOTE_ON, 64, 0.8, 0, 102));   // hammer-on
            if (b == 8) evs.add(midi(0xB0, 1, 90));                             // vibrato
            if (b == 10) evs.add(midi(0xE0, 0x00, 0x60));                       // wheel up
            if (b == 12) evs.add(midi(0xD0, 100, 0));                           // channel pressure
            if (b == 14) evs.add(note(CLAP_EVENT_NOTE_OFF, 64, 0.0, 0, 102));  // pull-off
            if (b == 20) evs.add(midi(0xE0, 0x00, 0x40));                       // wheel centre
            if (b == 24) evs.add(note(CLAP_EVENT_NOTE_OFF, 62, 0.0, 0, 101));
            process(evs);
        }
        ok &= check("Legato phrase with wheel, vibrato and pressure stays finite and bounded",
                    allFinite && maxAbs > 0.001f && maxAbs <= 1.0f, "peak=" + std::to_string(maxAbs));
    }
    // MPE pitch-wheel mode: per-channel bends (RPN 0 range) + CLAP tuning/vibrato/pressure expressions
    {
        maxAbs = 0.0f;
        for (int b = 0; b < 30; ++b) {
            EventList evs;
            if (b == 0) {
                evs.add(paramEv(16, 2.0));          // Pitch Wheel = MPE
                evs.add(paramEv(8, 0.0));           // Play Mode = Normal
                evs.add(midi(0xB2, 101, 0)); evs.add(midi(0xB2, 100, 0)); evs.add(midi(0xB2, 6, 12)); // ch3 range 12 st
                evs.add(midi(0x92, 60, 100));       // C4 on MIDI channel 3
                evs.add(note(CLAP_EVENT_NOTE_ON, 67, 0.8, 4, 201));
            }
            if (b == 4) evs.add(midi(0xE2, 0x00, 0x48)); // ch3 bend +12 * 0.125 = +1.5 st
            if (b == 6) {
                clap_event_note_expression_t ne{};
                ne.header = header(CLAP_EVENT_NOTE_EXPRESSION, sizeof(ne));
                ne.expression_id = CLAP_NOTE_EXPRESSION_TUNING;
                ne.note_id = 201; ne.port_index = 0; ne.channel = 4; ne.key = 67; ne.value = 1.0;
                evs.add(ne);
                ne.expression_id = CLAP_NOTE_EXPRESSION_VIBRATO; ne.value = 0.7; evs.add(ne);
                ne.expression_id = CLAP_NOTE_EXPRESSION_PRESSURE; ne.value = 0.5; evs.add(ne);
                ne.expression_id = CLAP_NOTE_EXPRESSION_TUNING; ne.value = 50.0; evs.add(ne); // out of range: clamped
            }
            if (b == 20) { evs.add(midi(0x82, 60, 0)); evs.add(note(CLAP_EVENT_NOTE_OFF, 67, 0.0, 4, 201)); }
            process(evs);
        }
        ok &= check("MPE per-channel bends + CLAP tuning/vibrato/pressure expressions stay finite and bounded",
                    allFinite && maxAbs > 0.001f && maxAbs <= 1.0f, "peak=" + std::to_string(maxAbs));
    }
    // Every play mode via its keyswitch, with a short phrase each
    {
        maxAbs = 0.0f;
        for (int m = 0; m < 12; ++m) {
            EventList evs;
            evs.add(note(CLAP_EVENT_NOTE_ON, 12 + m, 0.8));
            evs.add(note(CLAP_EVENT_NOTE_ON, 52, 0.8, 0, -1, 10));
            evs.add(note(CLAP_EVENT_NOTE_ON, 55, 0.8, 0, -1, 128));
            process(evs);
            EventList none;
            for (int b = 0; b < 6; ++b) process(none);
            EventList offs;
            offs.add(note(CLAP_EVENT_NOTE_OFF, 55, 0.0));
            offs.add(note(CLAP_EVENT_NOTE_OFF, 52, 0.0, 0, -1, 64));
            process(offs);
        }
        ok &= check("All 12 play modes via keyswitches stay finite and bounded",
                    allFinite && maxAbs <= 1.0f, "peak=" + std::to_string(maxAbs));
    }

    // Piezo + IR body output on the dreadnought (IR loaded from the v3 state above)
    {
        maxAbs = 0.0f;
        for (int b = 0; b < 30; ++b) {
            EventList evs;
            if (b == 0) {
                evs.add(paramEv(0, 2.0));
                evs.add(paramEv(27, 1.0));
                evs.add(paramEv(8, 0.0));
            }
            if (b == 2) evs.add(note(CLAP_EVENT_NOTE_ON, 52, 0.8));
            process(evs);
        }
        ok &= check("Dreadnought with Body Output = Piezo + IR stays finite and bounded",
                    allFinite && maxAbs > 0.001f && maxAbs <= 1.0f, "peak=" + std::to_string(maxAbs));
    }
    // Native bass, 12-string, fretless and strum mode via parameters
    {
        struct Case { double inst; double fretless; int key; const char* label; };
        const Case cases[] = {{5.0, 0.0, 36, "Bass 4 (E1 area)"}, {6.0, 1.0, 33, "Bass 5 fretless"},
                              {8.0, 0.0, 40, "8-string"}, {9.0, 0.0, 52, "12-string"}};
        for (const Case& c : cases) {
            maxAbs = 0.0f;
            for (int b = 0; b < 40; ++b) {
                EventList evs;
                if (b == 0) {
                    evs.add(paramEv(27, 0.0));
                    evs.add(paramEv(0, c.inst));
                    evs.add(paramEv(26, c.fretless));
                }
                if (b == 2) evs.add(note(CLAP_EVENT_NOTE_ON, c.key, 0.8));
                if (b == 8) evs.add(note(CLAP_EVENT_NOTE_ON, c.key + 2, 0.8)); // fretless: a gliding stop
                process(evs);
            }
            ok &= check(std::string(c.label) + " plays through the plugin, finite and bounded",
                        allFinite && maxAbs > 0.001f && maxAbs <= 1.0f, "peak=" + std::to_string(maxAbs));
        }
        maxAbs = 0.0f;
        for (int b = 0; b < 40; ++b) {
            EventList evs;
            if (b == 0) {
                evs.add(paramEv(0, 3.0));
                evs.add(paramEv(26, 0.0));
                evs.add(paramEv(8, 12.0)); // Play Mode = Strum
                evs.add(paramEv(28, 15.0));
                evs.add(note(CLAP_EVENT_NOTE_ON, 48, 0.8)); // chord root C (held)
                evs.add(note(CLAP_EVENT_NOTE_ON, 52, 0.8));
                evs.add(note(CLAP_EVENT_NOTE_ON, 55, 0.8));
            }
            if (b == 4) evs.add(note(CLAP_EVENT_NOTE_ON, 84, 0.9));   // strum trigger (default C6)
            if (b == 12) evs.add(note(CLAP_EVENT_NOTE_ON, 85, 0.9));
            process(evs);
        }
        ok &= check("Strum mode via parameters (held chord + trigger keys) is finite and bounded",
                    allFinite && maxAbs > 0.001f && maxAbs <= 1.0f, "peak=" + std::to_string(maxAbs));
    }

    // Line Out port: the same dry signal whatever the main output plays; in Line Out mode at 0 dB
    // the main output is that signal, untouched
    {
        std::vector<float> bufD(blk, 0.0f);
        float* dPtr[1] = {bufD.data()};
        clap_audio_buffer_t bufs[2] = {outBuf, {}};
        bufs[1].data32 = dPtr;
        bufs[1].channel_count = 1;
        float diff = 0.0f, diffAmp = 0.0f, diPeak = 0.0f;
        for (int b = 0; b < 120; ++b) {
            EventList evs;
            if (b == 0) { evs.add(paramEv(8, 0.0)); evs.add(paramEv(31, 0.0)); evs.add(paramEv(32, 0.0)); evs.add(paramEv(7, 0.0)); }
            if (b == 60) evs.add(note(CLAP_EVENT_NOTE_ON, 45, 0.8));
            if (b == 80) evs.add(paramEv(31, 1.0));
            clap_input_events_t inEv{&evs, EventList::sz, EventList::get};
            clap_output_events_t out{&outEv, OutEvents::push};
            clap_process_t proc{};
            proc.frames_count = blk;
            proc.audio_outputs = bufs;
            proc.audio_outputs_count = 2;
            proc.in_events = &inEv;
            proc.out_events = &out;
            plug->process(plug, &proc);
            for (uint32_t i = 0; i < blk; ++i) {
                if (b >= 60 && b < 80) {
                    diff = std::max({diff, std::abs(bufL[i] - bufD[i]), std::abs(bufR[i] - bufD[i])});
                    diPeak = std::max(diPeak, std::abs(bufD[i]));
                }
                if (b >= 100) diffAmp = std::max(diffAmp, std::abs(bufL[i] - bufD[i]));
            }
        }
        ok &= check("Line Out mode: main output equals the DI port exactly; Amp mode leaves the DI port dry",
                    diff < 1e-7f && diPeak > 0.01f && diffAmp > 0.01f,
                    "diff=" + std::to_string(diff) + ", DI peak=" + std::to_string(diPeak) + ", amp-DI=" + std::to_string(diffAmp));
    }

    // reset() (hosts call it on stop, seek or bounce) silences the plugin but keeps every parameter
    {
        pgtest::ClapRef ref(pgtest::exeDir() + "\\PhysicalGuitar.clap");
        std::string lost;
        for (double inst : {2.0, 3.0}) {
            for (uint32_t i = 1; i < nParams; ++i) {
                clap_param_info_t info{};
                params->get_info(plug, i, &info);
                const double v = (info.default_value - info.min_value > info.max_value - info.default_value) ? info.min_value : info.max_value;
                const pgtest::Script set = {{pgtest::Ev::Param, 0, 0, 0, inst}, {pgtest::Ev::Param, 0, 0, static_cast<int>(i), v}};
                const pgtest::Script notes = {{pgtest::Ev::NoteOn, 0, 5, 45, 0.8}, {pgtest::Ev::NoteOn, 6, 0, 52, 0.8}, {pgtest::Ev::NoteOn, 12, 0, 84, 0.8}};
                const double d = pgtest::maxDiff(ref.render(notes, false, &set, false, 30), ref.render(notes, false, &set, true, 30));
                if (d > 1e-7) lost += std::string(lost.empty() ? "" : ", ") + info.name;
            }
        }
        ok &= check("reset() keeps every parameter (acoustic and electric)", lost.empty(), lost.empty() ? "" : "lost: " + lost);
    }

    plug->stop_processing(plug);
    plug->deactivate(plug);
    plug->destroy(plug);
    entry->deinit();
    FreeLibrary(mod);

    std::cout << (ok ? "ALL CLAP HOST CHECKS PASSED\n" : "SOME CLAP HOST CHECKS FAILED\n");
    return ok ? 0 : 1;
}
