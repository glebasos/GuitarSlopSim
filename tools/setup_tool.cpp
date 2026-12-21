// physguitar_setup: inspect and audition parametric guitars without the app.
//
//   physguitar_setup new <instrument 0-9> <out.json>   write a preset template with every parameter
//   physguitar_setup info <preset.json>                gauges, materials, tensions, pitch, warnings
//   physguitar_setup render <preset.json> <out.wav>    open strings one by one, then a strum
//   physguitar_setup list                              instruments, materials, woods, sets, tunings

#include "core/guitar_build.h"
#include "core/guitar_engine.h"
#include "core/guitar_preset.h"
#include "core/output_stage.h"
#include "core/performance_layer.h"
#include "core/wav_writer.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace pg;

namespace {

std::string noteName(int midi) {
    static const char* const k[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return std::string(k[((midi % 12) + 12) % 12]) + std::to_string(midi / 12 - 1);
}

int usage() {
    std::printf("usage:\n  physguitar_setup new <instrument 0-%d> <out.json>\n  physguitar_setup info <preset.json>\n"
                "  physguitar_setup render <preset.json> <out.wav>\n  physguitar_setup list\n", kNumInstruments - 1);
    return 2;
}

void printInfo(const GuitarPreset& p) {
    const StringLayout lay = buildStringLayout(p.instrument, p.build, &p.tuning);
    std::printf("%s (%s)\n", p.name.c_str(), instrumentName(p.instrument));
    std::printf("%-3s %-5s %8s %9s %-20s %7s %8s %15s %9s  %s\n", "str", "note", "cents", "Hz", "material", "gauge",
                "scale", "tension", "B x1e4", "remarks");
    double total = 0.0;
    for (int c = lay.numCourses - 1; c >= 0; --c)
        for (int j = 0; j < lay.courseSize[c]; ++j) {
            const StringParams& s = lay.strings[lay.course[c][j]];
            const auto m = static_cast<StringMaterial>(p.build.material[c]);
            const double stress = stringStressRatio(s, m);
            total += s.tension;
            std::string rem;
            if (stress > 1.0) rem = "a real string would snap";
            else if (stress > 0.85) rem = "close to breaking";
            else if (s.tension < 25.0) rem = "very slack";
            if (isElectricInstrument(p.instrument) && s.magneticWeight() < 1e-3) rem += rem.empty() ? "silent on magnetic pickups" : ", silent on magnetic pickups";
            std::printf("%-3d %-5s %+8.1f %9.2f %-20s %7.4f %6.1fmm %6.1fN %5.1flb %9.2f  %s\n", lay.numCourses - c,
                        noteName(s.midiNoteOpen).c_str(), 1200.0 * std::log2(s.f0 / midiToHz(s.midiNoteOpen)), s.f0,
                        stringMaterialInfo(m).label, s.outerDiameter / 25.4e-3, 1000.0 * (s.length - s.saddleSetback),
                        s.tension, s.tension / 4.4482216, 1.0e4 * s.inharmonicityB(), rem.c_str());
        }
    std::printf("total string pull %.0f N (%.0f lb)\n", total, total / 4.4482216);
}

int cmdRender(const GuitarPreset& p, const char* out) {
    const double fs = 48000.0;
    auto eng = std::make_unique<GuitarEngine>();
    PerformanceLayer perf;
    std::string err;
    applyPreset(p, *eng, perf, fs, &err);
    if (!err.empty()) std::printf("body IR: %s\n", err.c_str());
    OutputStage stage; // the preset's own amp / line out and room
    stage.init(fs);
    applyPresetOutput(p, stage);
    stage.reset();
    std::vector<double> L, R;
    auto run = [&](double sec) {
        for (int n = static_cast<int>(sec * fs); n > 0; --n) {
            double l = 0.0, r = 0.0, outL = 0.0, outR = 0.0;
            eng->stepHostSample(l, r);
            stage.process(*eng, l, r, outL, outR);
            L.push_back(outL); R.push_back(outR);
        }
    };
    const auto style = static_cast<PluckStyle>(p.pluckStyle);
    for (int c = 0; c < eng->numCourses(); ++c) { eng->pluckString(c, makePluckPreset(style, 0.6, p.pickPosition)); run(0.7); }
    run(0.8);
    for (int c = 0; c < eng->numCourses(); ++c) { eng->pluckString(c, makePluckPreset(style, 0.65, p.pickPosition)); run(0.012); }
    run(4.0);
    double pk = 0.0;
    for (size_t i = 0; i < L.size(); ++i) {
        if (!std::isfinite(L[i]) || !std::isfinite(R[i])) { std::printf("error: non-finite output\n"); return 1; }
        pk = std::max({pk, std::abs(L[i]), std::abs(R[i])});
    }
    const double g = pk > 1e-9 ? 0.7 / pk : 0.0; // peak at -3 dBFS
    for (size_t i = 0; i < L.size(); ++i) { L[i] *= g; R[i] *= g; }
    writeWav24(out, L, R, static_cast<int>(fs), false, 0.0);
    std::printf("wrote %s (%.1f s%s)\n", out, L.size() / fs, pk > 1e-9 ? "" : ", silent: no string is magnetic");
    return 0;
}

int cmdList() {
    std::printf("instruments:\n");
    for (int i = 0; i < kNumInstruments; ++i) std::printf("  %d %s\n", i, instrumentName(static_cast<InstrumentType>(i)));
    std::printf("string materials:\n");
    for (int i = 0; i < kNumStringMaterials; ++i) std::printf("  %-16s %s\n", stringMaterialInfo(static_cast<StringMaterial>(i)).key, stringMaterialInfo(static_cast<StringMaterial>(i)).label);
    std::printf("woods:\n");
    for (int i = 0; i < kNumWoods; ++i) std::printf("  %-16s %s\n", woodInfo(static_cast<Wood>(i)).key, woodInfo(static_cast<Wood>(i)).label);
    std::printf("pickup types:\n");
    for (int i = 0; i < kNumPickupTypes; ++i) std::printf("  %s\n", pickupTypeInfo(static_cast<PickupType>(i)).key);
    std::printf("string sets:\n");
    for (const auto& s : kStringSets) std::printf("  %d strings: %s\n", s.courses, s.name);
    std::printf("tunings:\n");
    for (const auto& t : kTuningPresets) {
        std::printf("  %d strings: %-24s", t.courses, t.name);
        for (int c = 0; c < t.courses; ++c) std::printf(" %s", noteName(t.notes[c]).c_str());
        std::printf("\n");
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string cmd = argv[1];
    if (cmd == "list") return cmdList();
    if (cmd == "new" && argc >= 4) {
        GuitarPreset p;
        p.instrument = static_cast<InstrumentType>(std::clamp(std::atoi(argv[2]), 0, kNumInstruments - 1));
        p.name = std::string("My ") + instrumentName(p.instrument);
        std::string err;
        if (!savePresetFile(argv[3], p, &err)) { std::printf("error: %s\n", err.c_str()); return 1; }
        std::printf("wrote %s\n", argv[3]);
        return 0;
    }
    if (argc < 3) return usage();
    GuitarPreset p;
    std::string err;
    if (!loadPresetFile(argv[2], p, &err)) { std::printf("error: %s\n", err.c_str()); return 1; }
    if (cmd == "info") { printInfo(p); return 0; }
    if (cmd == "render" && argc >= 4) { printInfo(p); return cmdRender(p, argv[3]); }
    return usage();
}
