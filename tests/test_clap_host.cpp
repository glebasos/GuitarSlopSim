#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "plugin/clap_abi.h"

#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

struct VecEvents {
    std::vector<clap_event_note_t> notes;
    static uint32_t CLAP_ABI sz(const clap_input_events_t* list) {
        return static_cast<uint32_t>(static_cast<const VecEvents*>(list->ctx)->notes.size());
    }
    static const clap_event_header_t* CLAP_ABI get(const clap_input_events_t* list, uint32_t idx) {
        return &static_cast<const VecEvents*>(list->ctx)->notes[idx].header;
    }
};

struct MemStream {
    std::vector<uint8_t> data;
    size_t pos = 0;
    static int64_t CLAP_ABI write(const clap_ostream_t* s, const void* buf, uint64_t n) {
        auto* ms = static_cast<MemStream*>(s->ctx);
        const auto* b = static_cast<const uint8_t*>(buf);
        ms->data.insert(ms->data.end(), b, b + n);
        return static_cast<int64_t>(n);
    }
    static int64_t CLAP_ABI read(const clap_istream_t* s, void* buf, uint64_t n) {
        auto* ms = static_cast<MemStream*>(s->ctx);
        size_t avail = ms->data.size() - ms->pos;
        size_t take = (n < avail) ? static_cast<size_t>(n) : avail;
        if (take > 0) {
            std::memcpy(buf, ms->data.data() + ms->pos, take);
            ms->pos += take;
        }
        return static_cast<int64_t>(take);
    }
};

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
    std::cout << "  [PASS] Extensions OK: params=" << params->count(plug)
              << ", audioOut=" << aPorts->count(plug, false)
              << ", noteIn=" << nPorts->count(plug, true) << "\n";

    // Test state save/load round-trip
    MemStream ms;
    clap_ostream_t os{&ms, MemStream::write};
    clap_istream_t is{&ms, MemStream::read};
    bool stateOk = state->save(plug, &os) && state->load(plug, &is) && !ms.data.empty();
    std::cout << (stateOk ? "  [PASS] " : "  [FAIL] ") << "State save/load (" << ms.data.size() << " bytes)\n";

    // Activate & process 20 blocks of 256 samples (note E2 + B3 + E4)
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
    for (int b = 0; b < 40; ++b) {
        VecEvents evs;
        if (b == 0) {
            for (int key : {40, 47, 52, 56, 59, 64}) {
                clap_event_note_t n{};
                n.header.size = sizeof(n);
                n.header.time = 0;
                n.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                n.header.type = CLAP_EVENT_NOTE_ON;
                n.key = static_cast<int16_t>(key);
                n.velocity = 0.85;
                evs.notes.push_back(n);
            }
        }
        clap_input_events_t inEv{&evs, VecEvents::sz, VecEvents::get};
        clap_process_t proc{};
        proc.frames_count = blk;
        proc.audio_outputs = &outBuf;
        proc.audio_outputs_count = 1;
        proc.in_events = &inEv;

        plug->process(plug, &proc);
        for (uint32_t i = 0; i < blk; ++i) {
            if (!std::isfinite(bufL[i]) || !std::isfinite(bufR[i])) allFinite = false;
            maxAbs = std::max(maxAbs, std::max(std::abs(bufL[i]), std::abs(bufR[i])));
        }
    }

    plug->stop_processing(plug);
    plug->deactivate(plug);
    plug->destroy(plug);
    entry->deinit();
    FreeLibrary(mod);

    bool audioOk = allFinite && maxAbs > 0.01f && maxAbs <= 1.0f;
    std::cout << (audioOk ? "  [PASS] " : "  [FAIL] ")
              << "Real-time CLAP process() produced stereo audio (peak=" << maxAbs << ")\n";
    return (stateOk && audioOk) ? 0 : 1;
}
