#pragma once

// A short scripted performance and its reference rendering through PhysicalGuitar.clap. The VST3 and
// LV2 host tests play the same script and must get the same samples.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "plugin/clap_abi.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace pgtest {

constexpr double kRate = 48000.0;
constexpr uint32_t kBlock = 256;
constexpr int kBlocks = 120;

struct Ev {
    enum Kind { Param, NoteOn, NoteOff, Midi } kind;
    int block;
    uint32_t time;      // samples into the block (Param: always 0)
    int a;              // parameter id / key / status byte
    double b;           // plain value / velocity / data 1
    int c = 0;          // data 2
};
using Script = std::vector<Ev>;

struct Render {
    std::vector<float> l, r, di;
    float peak() const {
        float p = 0.0f;
        for (size_t i = 0; i < l.size(); ++i) p = std::max({p, std::abs(l[i]), std::abs(r[i])});
        return p;
    }
    float diPeak() const {
        float p = 0.0f;
        for (float v : di) p = std::max(p, std::abs(v));
        return p;
    }
};

inline double maxDiff(const Render& x, const Render& y) {
    if (x.l.size() != y.l.size() || x.di.size() != y.di.size()) return 1e9;
    double d = 0.0;
    for (size_t i = 0; i < x.l.size(); ++i)
        d = std::max({d, std::abs(double(x.l[i]) - y.l[i]), std::abs(double(x.r[i]) - y.r[i]), std::abs(double(x.di[i]) - y.di[i])});
    return d;
}

inline bool check(const std::string& label, bool cond, const std::string& detail = "") {
    std::cout << (cond ? "  [PASS] " : "  [FAIL] ") << label << (detail.empty() ? "" : " -- " + detail) << "\n";
    return cond;
}

// Parameters in block 0, then notes with bend, vibrato, a mid-phrase parameter move and note-offs.
// Velocities are n/127 values, so 7-bit MIDI carries them.
inline Script paramScript(double instrument, double ampMode) {
    return {{Ev::Param, 0, 0, 0, instrument}, {Ev::Param, 0, 0, 31, ampMode}, {Ev::Param, 0, 0, 2, 0.75}, {Ev::Param, 0, 0, 37, 0.5}};
}
inline Script phraseScript(int root) {
    return {
        {Ev::NoteOn, 4, 17, root, 96 / 127.0},
        {Ev::NoteOn, 10, 200, root + 7, 80 / 127.0},
        {Ev::NoteOn, 16, 3, root + 12, 110 / 127.0},
        {Ev::Midi, 24, 0, 0xB0, 1, 90},      // mod wheel: vibrato
        {Ev::Midi, 30, 64, 0xE0, 0, 0x60},   // wheel up one semitone
        {Ev::Midi, 44, 0, 0xE0, 0, 0x40},    // wheel centre
        {Ev::Param, 50, 0, 6, 0.5},          // palm mute
        {Ev::NoteOn, 54, 100, root + 5, 100 / 127.0},
        {Ev::NoteOff, 70, 30, root, 0},
        {Ev::NoteOff, 72, 0, root + 7, 0},
        {Ev::NoteOff, 74, 0, root + 12, 0},
        {Ev::NoteOff, 90, 255, root + 5, 0},
    };
}
inline Script operator+(Script a, const Script& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

inline std::string exeDir() {
    char buf[MAX_PATH];
    const DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    const std::string s(buf, n);
    return s.substr(0, s.find_last_of("\\/"));
}

class ClapRef {
public:
    explicit ClapRef(const std::string& path) {
        mod_ = LoadLibraryA(path.c_str());
        if (!mod_) return;
        entry_ = reinterpret_cast<const clap_plugin_entry_t*>(GetProcAddress(mod_, "clap_entry"));
        if (entry_ && entry_->init(path.c_str()))
            factory_ = static_cast<const clap_plugin_factory_t*>(entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
        host_.clap_version = CLAP_VERSION_INIT;
    }
    bool ok() const { return factory_ != nullptr; }
    const clap_plugin_descriptor_t* desc() const { return factory_->get_plugin_descriptor(factory_, 0); }

    const clap_plugin_t* create() {
        const clap_plugin_t* p = factory_->create_plugin(factory_, &host_, desc()->id);
        p->init(p);
        return p;
    }

    // midiNotes: notes as raw MIDI (what LV2 gets) instead of CLAP notes (what VST3 gets).
    // before: applied and saved in another instance, then loaded here as a state.
    // resetFirst: the host calls reset() between activation and the first block.
    Render render(const Script& script, bool midiNotes, const Script* before = nullptr, bool resetFirst = false,
                  int blocks = kBlocks) {
        const clap_plugin_t* p = create();
        if (before) {
            std::vector<uint8_t> blob;
            const clap_plugin_t* q = create();
            Events evs;
            for (const Ev& e : *before) evs.add(e, midiNotes);
            const clap_input_events_t in{&evs, Events::count, Events::get};
            const clap_output_events_t out{nullptr, push};
            ext<clap_plugin_params_t>(q, CLAP_EXT_PARAMS)->flush(q, &in, &out);
            const clap_ostream_t os{&blob, write};
            ext<clap_plugin_state_t>(q, CLAP_EXT_STATE)->save(q, &os);
            q->destroy(q);
            const clap_istream_t is{&blob, read};
            ext<clap_plugin_state_t>(p, CLAP_EXT_STATE)->load(p, &is);
        }
        Render r;
        r.l.resize(blocks * kBlock); r.r = r.l; r.di = r.l;
        p->activate(p, kRate, 1, kBlock);
        if (resetFirst) p->reset(p);
        p->start_processing(p);
        for (int b = 0; b < blocks; ++b) {
            Events evs;
            for (const Ev& e : script) if (e.block == b) evs.add(e, midiNotes);
            float* main[2] = {&r.l[b * kBlock], &r.r[b * kBlock]};
            float* di[1] = {&r.di[b * kBlock]};
            clap_audio_buffer_t bufs[2]{};
            bufs[0].data32 = main; bufs[0].channel_count = 2;
            bufs[1].data32 = di;   bufs[1].channel_count = 1;
            const clap_input_events_t in{&evs, Events::count, Events::get};
            const clap_output_events_t out{nullptr, push};
            clap_process_t proc{};
            proc.frames_count = kBlock;
            proc.audio_outputs = bufs;
            proc.audio_outputs_count = 2;
            proc.in_events = &in;
            proc.out_events = &out;
            p->process(p, &proc);
        }
        p->stop_processing(p);
        p->deactivate(p);
        p->destroy(p);
        return r;
    }

    template <class T> static const T* ext(const clap_plugin_t* p, const char* id) {
        return static_cast<const T*>(p->get_extension(p, id));
    }

private:
    struct Events {
        std::vector<std::vector<uint8_t>> blobs;
        template <class T> void push(T ev, uint16_t type, uint32_t time) {
            ev.header.size = sizeof(T); ev.header.type = type; ev.header.time = time;
            const auto* b = reinterpret_cast<const uint8_t*>(&ev);
            blobs.emplace_back(b, b + sizeof(T));
        }
        void add(const Ev& e, bool midiNotes) {
            if (e.kind == Ev::Param) {
                clap_event_param_value_t p{};
                p.param_id = static_cast<clap_id>(e.a); p.value = e.b;
                p.note_id = -1; p.port_index = -1; p.channel = -1; p.key = -1;
                push(p, CLAP_EVENT_PARAM_VALUE, e.time);
            } else if (e.kind == Ev::Midi || midiNotes) {
                clap_event_midi_t m{};
                midiBytes(e, m.data);
                push(m, CLAP_EVENT_MIDI, e.time);
            } else {
                clap_event_note_t n{};
                n.note_id = e.a; n.key = static_cast<int16_t>(e.a);
                n.velocity = static_cast<float>(e.b); // VST3 velocities are floats
                push(n, static_cast<uint16_t>(e.kind == Ev::NoteOn ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), e.time);
            }
        }
        static uint32_t CLAP_ABI count(const clap_input_events_t* l) {
            return static_cast<uint32_t>(static_cast<const Events*>(l->ctx)->blobs.size());
        }
        static const clap_event_header_t* CLAP_ABI get(const clap_input_events_t* l, uint32_t i) {
            return reinterpret_cast<const clap_event_header_t*>(static_cast<const Events*>(l->ctx)->blobs[i].data());
        }
    };
    static bool CLAP_ABI push(const clap_output_events_t*, const clap_event_header_t*) { return true; }
    static int64_t CLAP_ABI write(const clap_ostream_t* s, const void* d, uint64_t n) {
        auto* v = static_cast<std::vector<uint8_t>*>(s->ctx);
        v->insert(v->end(), static_cast<const uint8_t*>(d), static_cast<const uint8_t*>(d) + n);
        return static_cast<int64_t>(n);
    }
    static int64_t CLAP_ABI read(const clap_istream_t* s, void* d, uint64_t n) { // consumes the vector
        auto* v = static_cast<std::vector<uint8_t>*>(s->ctx);
        const size_t k = std::min(static_cast<size_t>(n), v->size());
        std::memcpy(d, v->data(), k);
        v->erase(v->begin(), v->begin() + static_cast<std::ptrdiff_t>(k));
        return static_cast<int64_t>(k);
    }

public:
    static void midiBytes(const Ev& e, uint8_t* m) {
        if (e.kind == Ev::Midi) { m[0] = static_cast<uint8_t>(e.a); m[1] = static_cast<uint8_t>(e.b); m[2] = static_cast<uint8_t>(e.c); return; }
        m[0] = e.kind == Ev::NoteOn ? 0x90 : 0x80;
        m[1] = static_cast<uint8_t>(e.a);
        m[2] = static_cast<uint8_t>(std::lround(e.b * 127.0));
    }

private:
    HMODULE mod_ = nullptr;
    const clap_plugin_entry_t* entry_ = nullptr;
    const clap_plugin_factory_t* factory_ = nullptr;
    clap_host_t host_{};
};

struct Guitar { double instrument, amp; int root; const char* label; };
inline const Guitar kGuitars[] = {{0, 0, 45, "Classical"}, {3, 0, 45, "Electric, line out"}, {3, 1, 45, "Electric, amp"},
                                  {5, 0, 33, "Bass"}, {9, 0, 45, "12-string"}};

} // namespace pgtest
