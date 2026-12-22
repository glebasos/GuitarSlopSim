// Loads PhysicalGuitar.lv2 like an LV2 host and compares its sound, sample by sample, with
// PhysicalGuitar.clap.

#include "plugin_script.h"
#include "plugin/lv2_ports.h"

#include <lv2/atom/atom.h>
#include <lv2/atom/util.h>
#include <lv2/core/lv2.h>
#include <lv2/midi/midi.h>
#include <lv2/state/state.h>
#include <lv2/urid/urid.h>

#include <fstream>
#include <map>
#include <sstream>

using namespace pgtest;
using namespace pglv2;

namespace {

std::map<std::string, LV2_URID> gUrids;
LV2_URID mapUri(LV2_URID_Map_Handle, const char* uri) {
    return gUrids.try_emplace(uri, static_cast<LV2_URID>(gUrids.size() + 1)).first->second;
}
LV2_URID_Map gMap{nullptr, mapUri};
const LV2_Feature kMapFeature{LV2_URID__map, &gMap};
const LV2_Feature* const kFeatures[] = {&kMapFeature, nullptr};

struct Saved {
    std::vector<uint8_t> data;
    uint32_t key = 0, type = 0, flags = 0;
};
LV2_State_Status store(LV2_State_Handle h, uint32_t key, const void* v, size_t n, uint32_t type, uint32_t flags) {
    const auto* b = static_cast<const uint8_t*>(v);
    *static_cast<Saved*>(h) = {{b, b + n}, key, type, flags};
    return LV2_STATE_SUCCESS;
}
const void* retrieve(LV2_State_Handle h, uint32_t key, size_t* n, uint32_t* type, uint32_t* flags) {
    const auto* s = static_cast<const Saved*>(h);
    if (key != s->key) return nullptr;
    *n = s->data.size(); *type = s->type; *flags = s->flags;
    return s->data.data();
}

struct Lv2Instance {
    const LV2_Descriptor* d;
    LV2_Handle h;
    std::vector<float> ctl;
    alignas(8) uint8_t seqBuf[4096]{};

    Lv2Instance(const LV2_Descriptor* desc, const std::string& bundle, const std::vector<float>& defaults) : d(desc), ctl(defaults) {
        h = d->instantiate(d, kRate, bundle.c_str(), kFeatures);
    }
    ~Lv2Instance() { if (h) d->cleanup(h); }
    const LV2_State_Interface* state() const { return static_cast<const LV2_State_Interface*>(d->extension_data(LV2_STATE__interface)); }

    Render render(const Script& script, bool withDi = true) {
        Render r;
        r.l.resize(kBlocks * kBlock); r.r = r.l; r.di = r.l;
        for (size_t i = 0; i < ctl.size(); ++i) d->connect_port(h, static_cast<uint32_t>(kPortParam0 + i), &ctl[i]);
        d->connect_port(h, kPortEvents, seqBuf);
        d->activate(h);
        for (int b = 0; b < kBlocks; ++b) {
            auto* seq = reinterpret_cast<LV2_Atom_Sequence*>(seqBuf);
            seq->atom.type = mapUri(nullptr, LV2_ATOM__Sequence);
            lv2_atom_sequence_clear(seq);
            for (const Ev& e : script) {
                if (e.block != b) continue;
                if (e.kind == Ev::Param) { ctl[static_cast<size_t>(e.a)] = static_cast<float>(e.b); continue; }
                struct { LV2_Atom_Event ev; uint8_t msg[8]; } a{};
                a.ev.time.frames = e.time;
                a.ev.body.type = mapUri(nullptr, LV2_MIDI__MidiEvent);
                a.ev.body.size = 3;
                ClapRef::midiBytes(e, a.msg);
                lv2_atom_sequence_append_event(seq, sizeof(seqBuf) - sizeof(LV2_Atom), &a.ev);
            }
            d->connect_port(h, kPortOutL, &r.l[b * kBlock]);
            d->connect_port(h, kPortOutR, &r.r[b * kBlock]);
            d->connect_port(h, kPortDi, withDi ? &r.di[b * kBlock] : nullptr);
            d->run(h, kBlock);
        }
        d->deactivate(h);
        return r;
    }
};

std::string slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}
size_t countOf(const std::string& s, const std::string& what) {
    size_t n = 0;
    for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + what.size())) ++n;
    return n;
}

} // namespace

int main() {
    std::cout << "=== LV2 Plugin Host Verification (PhysicalGuitar.lv2) ===\n";
    const std::string dir = exeDir(), bundle = dir + "\\PhysicalGuitar.lv2\\";
    HMODULE mod = LoadLibraryA((bundle + "PhysicalGuitar.dll").c_str());
    auto entry = mod ? reinterpret_cast<LV2_Descriptor_Function>(GetProcAddress(mod, "lv2_descriptor")) : nullptr;
    const LV2_Descriptor* desc = entry ? entry(0) : nullptr;
    ClapRef clap(dir + "\\PhysicalGuitar.clap");
    if (!desc || !clap.ok()) {
        std::cerr << "[FAIL] Could not load PhysicalGuitar.lv2 or PhysicalGuitar.clap\n";
        return 1;
    }
    bool ok = check("Descriptor: one plugin with the expected URI", std::string(desc->URI) == kPluginUri && !entry(1), desc->URI);

    const clap_plugin_t* ref = clap.create();
    const auto* params = ClapRef::ext<clap_plugin_params_t>(ref, CLAP_EXT_PARAMS);
    const std::string man = slurp(bundle + "manifest.ttl"), ttl = slurp(bundle + "PhysicalGuitar.ttl");
    std::vector<float> defaults;
    bool named = true;
    for (uint32_t i = 0; i < params->count(ref); ++i) {
        clap_param_info_t info{};
        params->get_info(ref, i, &info);
        defaults.push_back(static_cast<float>(info.default_value));
        const std::string port = "lv2:index " + std::to_string(kPortParam0 + i) + " ;\n\t\tlv2:symbol \"param_" + std::to_string(i) + "\"";
        named &= countOf(ttl, port) == 1;
    }
    ref->destroy(ref);
    ok &= check("Metadata: the manifest names the plugin and binary, one port per parameter",
                countOf(man, std::string("<") + kPluginUri + ">") == 1 && countOf(man, "<PhysicalGuitar.dll>") == 1 && named &&
                    countOf(ttl, "lv2:index ") == kPortParam0 + defaults.size(),
                std::to_string(countOf(ttl, "lv2:index ")) + " ports");
    {
        const LV2_Feature* const none[] = {nullptr};
        ok &= check("A host without urid:map is refused", desc->instantiate(desc, kRate, bundle.c_str(), none) == nullptr);
    }

    for (const Guitar& g : kGuitars) {
        const Script s = paramScript(g.instrument, g.amp) + phraseScript(g.root);
        Lv2Instance inst(desc, bundle, defaults);
        const Render v = inst.render(s), c = clap.render(s, true);
        const double d = maxDiff(v, c);
        ok &= check(std::string(g.label) + ": same samples as the CLAP (main and DI)", d < 1e-6 && v.peak() > 0.005f && v.diPeak() > 0.0f,
                    "max difference " + std::to_string(d) + ", peak " + std::to_string(v.peak()));
    }
    {
        Lv2Instance inst(desc, bundle, defaults);
        ok &= check("The Line Out port may stay unconnected", inst.render(phraseScript(45), false).peak() > 0.005f);
    }
    {   // State: a keyswitch puts the plugin in Legato behind the back of its port (still "Normal").
        // The saved state wins over that port, and a port moved afterwards still works.
        Script before = paramScript(4, 1);
        before.push_back({Ev::NoteOn, 2, 0, 13, 0.8});
        const Script phrase = phraseScript(40);
        Lv2Instance src(desc, bundle, defaults), dst(desc, bundle, defaults);
        src.render(before);
        Saved st;
        const bool saved = src.state()->save(src.h, store, &st, 0, kFeatures) == LV2_STATE_SUCCESS;
        const bool loaded = dst.state()->restore(dst.h, retrieve, &st, 0, kFeatures) == LV2_STATE_SUCCESS;
        dst.ctl = src.ctl;
        Script clapBefore = paramScript(4, 1);
        clapBefore.push_back({Ev::Param, 0, 0, 8, 1.0});
        const Render v = dst.render(phrase), c = clap.render(phrase, true, &clapBefore);
        const double d = maxDiff(v, c);
        ok &= check("State: a saved session restores the guitar, including a keyswitched play mode", saved && loaded && d < 1e-6 && v.peak() > 0.005f,
                    std::to_string(st.data.size()) + " bytes, max difference " + std::to_string(d));
        Saved again;
        dst.ctl[8] = 3.0f;
        dst.render({});
        dst.state()->save(dst.h, store, &again, 0, kFeatures);
        double mode = -1.0;
        if (again.data.size() > 12 + 8 * 9) std::memcpy(&mode, again.data.data() + 12 + 8 * 8, 8);
        ok &= check("A port moved after the restore reaches the plugin", mode == 3.0);
    }
    FreeLibrary(mod);
    std::cout << (ok ? "ALL LV2 HOST CHECKS PASSED\n" : "SOME LV2 HOST CHECKS FAILED\n");
    return ok ? 0 : 1;
}
