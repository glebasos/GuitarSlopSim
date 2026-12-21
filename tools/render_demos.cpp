#include "core/guitar_engine.h"
#include "core/output_stage.h"
#include "core/performance_layer.h"
#include "core/wav_writer.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <algorithm>
#include <string>
#include <vector>

using namespace pg;

namespace {

// Runs an engine through the output stage (electrics: built-in amp, plus the dry line-out signal)
struct Take {
    std::unique_ptr<OutputStage> out = std::make_unique<OutputStage>();
    std::vector<double> di;
    explicit Take(int hostFs) { out->init(hostFs); }
    void step(GuitarEngine& eng, double& l, double& r) {
        double a = 0.0, b = 0.0;
        eng.stepHostSample(a, b);
        out->process(eng, a, b, l, r);
        di.push_back(out->di());
    }
};
// The six reference demos of the electrics also get their line out, at its true level
void writeLineOut(const std::string& path, const Take& take, int hostFs) {
    const std::string p = path.substr(0, path.size() - 4) + "_line_out.wav";
    writeWav24Mono(p, take.di, hostFs, false);
    std::cout << "  Wrote " << p << "\n";
}

void renderClassicalArpeggio(InstrumentType type, const std::string& path, int hostFs) {
    GuitarEngine eng;
    eng.init(type, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    PerformanceLayer perf;
    perf.init(hostFs);

    // Classic Spanish-style arpeggio: Em -> Am -> B7 -> Em (6.5 seconds)
    struct NoteEv { double timeSec; int str; int fret; double vel; };
    const std::vector<NoteEv> events = {
        // Bar 1: Em (0 2 2 0 0 0)
        {0.05, 0, 0, 0.80}, {0.25, 3, 0, 0.62}, {0.45, 4, 0, 0.68}, {0.65, 5, 0, 0.78},
        {0.85, 4, 0, 0.60}, {1.05, 3, 0, 0.58},
        // Bar 2: Am (x 0 2 2 1 0)
        {1.30, 1, 0, 0.82}, {1.50, 3, 2, 0.65}, {1.70, 4, 1, 0.70}, {1.90, 5, 0, 0.80},
        {2.10, 4, 1, 0.62}, {2.30, 3, 2, 0.60},
        // Bar 3: C (x 3 2 0 1 0)
        {2.55, 1, 3, 0.84}, {2.75, 3, 0, 0.64}, {2.95, 4, 1, 0.72}, {3.15, 5, 0, 0.82},
        {3.35, 4, 1, 0.62}, {3.55, 3, 0, 0.58},
        // Bar 4: Em final gentle roll
        {3.85, 0, 0, 0.82}, {3.90, 1, 2, 0.70}, {3.95, 2, 2, 0.72},
        {4.00, 3, 0, 0.74}, {4.05, 4, 0, 0.76}, {4.10, 5, 0, 0.82},
    };

    const int totalSamples = static_cast<int>(hostFs * 6.5);
    Take take(hostFs);
    std::vector<double> L(totalSamples), R(totalSamples);
    size_t evIdx = 0;

    for (int i = 0; i < totalSamples; ++i) {
        double t = static_cast<double>(i) / hostFs;
        while (evIdx < events.size() && t >= events[evIdx].timeSec) {
            const auto& e = events[evIdx++];
            eng.setPalmMute(e.str, 0.0);
            eng.setFret(e.str, e.fret, 1.0);
            eng.pluckString(e.str, makePluckPreset(PluckStyle::FingerNail, e.vel, 0.80, true));
        }
        take.step(eng, L[i], R[i]);
    }
    writeWav24(path, L, R, hostFs, true, -1.5);
    std::cout << "  Wrote " << path << "\n";
}

void renderAcousticStrum(const std::string& path, int hostFs) {
    GuitarEngine eng;
    eng.init(InstrumentType::AcousticDreadnought, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    PerformanceLayer perf;
    perf.init(hostFs);
    perf.setPickPosition(0.83);

    // Classic G -> D -> Em -> C -> G acoustic strumming pattern (7.0 s)
    struct StrumEv { double timeSec; std::array<int, 6> frets; bool down; double ms; double vel; };
    const std::vector<StrumEv> strums = {
        {0.05, { 3, 2, 0, 0, 0, 3}, true,  28.0, 0.85}, // G down
        {0.60, { 3, 2, 0, 0, 0, 3}, false, 20.0, 0.65}, // G up
        {0.95, { 3, 2, 0, 0, 0, 3}, true,  22.0, 0.78}, // G down
        {1.45, {-1,-1, 0, 2, 3, 2}, true,  24.0, 0.84}, // D down
        {2.00, {-1,-1, 0, 2, 3, 2}, false, 18.0, 0.65}, // D up
        {2.35, {-1,-1, 0, 2, 3, 2}, true,  20.0, 0.76}, // D down
        {2.85, { 0, 2, 2, 0, 0, 0}, true,  30.0, 0.88}, // Em down
        {3.40, { 0, 2, 2, 0, 0, 0}, false, 20.0, 0.65}, // Em up
        {3.80, {-1, 3, 2, 0, 1, 0}, true,  26.0, 0.85}, // C down
        {4.45, { 3, 2, 0, 0, 0, 3}, true,  36.0, 0.90}, // G final ring
    };

    const int totalSamples = static_cast<int>(hostFs * 7.2);
    Take take(hostFs);
    std::vector<double> L(totalSamples), R(totalSamples);
    size_t idx = 0;

    for (int i = 0; i < totalSamples; ++i) {
        double t = static_cast<double>(i) / hostFs;
        while (idx < strums.size() && t >= strums[idx].timeSec) {
            const auto& s = strums[idx++];
            perf.strumChord(eng, s.frets, s.down, s.ms, s.vel, PluckStyle::MediumPick);
        }
        perf.tick(eng);
        take.step(eng, L[i], R[i]);
    }
    writeWav24(path, L, R, hostFs, true, -1.5);
    std::cout << "  Wrote " << path << "\n";
}

void renderElectricStratLeadAndChords(const std::string& path,
                                      ElectricPath::PickupSelector sel,
                                      double tone01,
                                      int hostFs) {
    GuitarEngine eng;
    eng.init(InstrumentType::ElectricStrat, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    eng.setPickupSelector(sel);
    eng.setElectricKnobs(1.0, tone01);

    PerformanceLayer perf;
    perf.init(hostFs);
    perf.setPickPosition(0.84);

    // Clean Strat glassy chord + soulful blues bend (+2 semitones on B string fret 8 -> 10) + vibrato
    const int totalSamples = static_cast<int>(hostFs * 6.0);
    Take take(hostFs);
    std::vector<double> L(totalSamples), R(totalSamples);

    bool s0 = false, s1 = false, s2 = false, s3 = false, s4 = false;
    for (int i = 0; i < totalSamples; ++i) {
        double t = static_cast<double>(i) / hostFs;
        if (!s0 && t >= 0.05) {
            s0 = true;
            // Em9 glassy chord roll
            perf.strumChord(eng, {0, 2, 4, 0, 3, 2}, true, 32.0, 0.78, PluckStyle::MediumPick);
        }
        if (!s1 && t >= 1.65) {
            s1 = true;
            eng.setAllPalmMute(0.75); // Damp chord cleanly before lead phrase
        }
        if (!s2 && t >= 1.85) {
            s2 = true;
            eng.setPalmMute(3, 0.0);
            eng.setFret(3, 7, 1.0); // G string 7th fret (D4)
            eng.pluckString(3, makePluckPreset(PluckStyle::StiffPick, 0.85, 0.86, true));
        }
        if (!s3 && t >= 2.20) {
            s3 = true;
            // Physical hammer-on to 9th fret (E4) on G string without re-plucking!
            eng.setFret(3, 9, 1.0);
        }
        if (!s4 && t >= 2.70) {
            s4 = true;
            eng.setPalmMute(4, 0.0);
            eng.setFret(4, 8, 1.0); // B string 8th fret (G4), will bend +2 semitones to A4!
            eng.pluckString(4, makePluckPreset(PluckStyle::StiffPick, 0.90, 0.84, true));
        }
        // Smooth +2 semitone bend + finger vibrato on string 4 (t in [2.95, 5.5])
        if (t >= 2.95 && t <= 5.5) {
            double u = std::min(1.0, (t - 2.95) / 0.35);
            double bend = 2.0 * (0.5 * (1.0 - std::cos(kPi * u)));
            double vib = (t > 3.35) ? (0.18 * std::sin(kTwoPi * 5.2 * (t - 3.35))) : 0.0;
            eng.setBendSemitones(4, bend + vib);
        }

        perf.tick(eng);
        take.step(eng, L[i], R[i]);
    }
    writeWav24(path, L, R, hostFs, true, -1.5);
    writeLineOut(path, take, hostFs);
    std::cout << "  Wrote " << path << "\n";
}

void renderElectricLesPaulJazz(const std::string& path, int hostFs) {
    GuitarEngine eng;
    eng.init(InstrumentType::ElectricLesPaulPAF, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    eng.setPickupSelector(ElectricPath::PickupSelector::Neck);
    eng.setElectricKnobs(0.95, 0.58); // Warm rolled-off PAF neck jazz tone

    PerformanceLayer perf;
    perf.init(hostFs);
    perf.setPickPosition(0.76); // Pick closer to neck for warm jazz roundness

    // ii-V-I in C major: Dm9 -> G13 -> Cmaj9
    struct ChordEv { double t; std::array<int, 6> frets; double ms; double vel; };
    const std::vector<ChordEv> chords = {
        {0.05, {-1, 5, 3, 5, 5, -1}, 35.0, 0.72}, // Dm9
        {1.75, { 3,-1, 3, 4, 5, -1}, 32.0, 0.74}, // G13
        {3.45, {-1, 3, 2, 4, 3, -1}, 42.0, 0.78}, // Cmaj9
    };

    const int totalSamples = static_cast<int>(hostFs * 6.0);
    Take take(hostFs);
    std::vector<double> L(totalSamples), R(totalSamples);
    size_t idx = 0;

    for (int i = 0; i < totalSamples; ++i) {
        double t = static_cast<double>(i) / hostFs;
        while (idx < chords.size() && t >= chords[idx].t) {
            const auto& c = chords[idx++];
            perf.strumChord(eng, c.frets, true, c.ms, c.vel, PluckStyle::FingerFlesh);
        }
        perf.tick(eng);
        take.step(eng, L[i], R[i]);
    }
    writeWav24(path, L, R, hostFs, true, -1.5);
    writeLineOut(path, take, hostFs);
    std::cout << "  Wrote " << path << "\n";
}


// ---------------------------------------------------------------------------
// Expressive-technique demos (--expressive). Written to renders/expressive/ so
// the six reference renders above are never overwritten.
// ---------------------------------------------------------------------------
struct Cue { double t; std::function<void()> fn; };

template <class Engine>
void runTimeline(Engine& eng, PerformanceLayer& perf, std::vector<Cue> cues, double seconds,
                 const std::string& path, int hostFs) {
    std::sort(cues.begin(), cues.end(), [](const Cue& a, const Cue& b) { return a.t < b.t; });
    const int totalSamples = static_cast<int>(hostFs * seconds);
    Take take(hostFs);
    std::vector<double> L(totalSamples), R(totalSamples);
    size_t idx = 0;
    for (int i = 0; i < totalSamples; ++i) {
        const double t = static_cast<double>(i) / hostFs;
        while (idx < cues.size() && t >= cues[idx].t) cues[idx++].fn();
        perf.tick(eng);
        take.step(eng, L[i], R[i]);
    }
    writeWav24(path, L, R, hostFs, true, -1.5);
    std::cout << "  Wrote " << path << "\n";
}

// Strat lead: legato hammer/pull, fretted slide, bend + vibrato, pinch harmonic, floating-trem dive
void renderStratLegatoBendTrem(const std::string& path, int hostFs) {
    auto engHolder = std::make_unique<GuitarEngine>();
    GuitarEngine& eng = *engHolder;
    eng.init(InstrumentType::ElectricStrat, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    eng.setPickupSelector(ElectricPath::PickupSelector::Neck);
    eng.setElectricKnobs(1.0, 0.85);
    eng.setTremoloType(TremoloType::Floating);
    PerformanceLayer perf;
    perf.init(hostFs);
    auto pick = [&](int s, int fret, double vel, PluckStyle st = PluckStyle::StiffPick) {
        eng.setLeftHandMute(s, 0.0);
        eng.setFret(s, fret, 1.0);
        eng.pluckString(s, makePluckPreset(st, vel, 0.86, true));
    };
    std::vector<Cue> c = {
        // G string: 7 -> hammer 9 -> pull 7 -> hammer 9 -> slide up to 12
        {0.05, [&] { pick(3, 7, 0.85); }},
        {0.35, [&] { eng.hammerOn(3, 9, 0.8); }},
        {0.65, [&] { eng.pullOff(3, 7, 0.8); }},
        {0.95, [&] { eng.hammerOn(3, 9, 0.8); }},
        {1.25, [&] { eng.slideTo(3, 12, 0.18); }},
        // B string fret 10, +2 semitone bend, then finger vibrato, release
        {2.10, [&] { eng.setLeftHandMute(3, 0.6); pick(4, 10, 0.9); }},
        {4.40, [&] { eng.setVibrato(4, 0.0, 5.5); }},
        {4.60, [&] { eng.setLeftHandMute(4, 0.6); }},
        // Pinch harmonic on the D string 5th fret, q = 4 (q = 3 would sit on the neck pickup: its
        // 2/3 node falls at 0.663 of the fret-5 speaking length, right over the neck pole pieces)
        {4.80, [&] { eng.setLeftHandMute(4, 0.0); eng.setFret(2, 5, 1.0); }},
        {4.82, [&] { eng.playHarmonic(2, HarmonicType::Pinch, 4, 0.95, PluckStyle::StiffPick); }},
        // Open low E + floating-tremolo dive and return
        {6.20, [&] { pick(0, 0, 0.9, PluckStyle::MediumPick); }},
        {6.60, [&] { eng.setWhammy(3.0); }},
        {7.60, [&] { eng.setWhammy(0.0); }},
        {8.40, [&] { eng.flickTremolo(0.8); }},
    };
    // Smooth bend 0 -> +2 st over 0.3 s, held, then vibrato on top (2.4 .. 4.4 s), release by 4.55 s
    for (int k = 0; k <= 60; ++k) {
        const double t = 2.40 + k * 0.005;
        const double u = k / 60.0;
        c.push_back({t, [&eng, u] { eng.setBendSemitones(4, 2.0 * 0.5 * (1.0 - std::cos(kPi * u))); }});
    }
    c.push_back({3.20, [&] { eng.setVibrato(4, 0.25, 5.5); }});
    for (int k = 0; k <= 30; ++k) {
        const double u = k / 30.0;
        c.push_back({4.40 + k * 0.005, [&eng, u] { eng.setBendSemitones(4, 2.0 * (1.0 - u)); }});
    }
    runTimeline(eng, perf, std::move(c), 10.0, path, hostFs);
}

// Acoustic harmonics: natural (q = 2, 3, 4), artificial, tapped
void renderAcousticHarmonics(const std::string& path, int hostFs) {
    auto engHolder = std::make_unique<GuitarEngine>();
    GuitarEngine& eng = *engHolder;
    eng.init(InstrumentType::AcousticDreadnought, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    PerformanceLayer perf;
    perf.init(hostFs);
    auto nat = [&](int s, int q, double v) { eng.setFret(s, 0, 0.0); eng.playHarmonic(s, HarmonicType::Natural, q, v, PluckStyle::FingerFlesh); };
    std::vector<Cue> c = {
        {0.05, [&] { nat(5, 2, 0.8); }}, {0.45, [&] { nat(4, 2, 0.8); }}, {0.85, [&] { nat(3, 2, 0.8); }},
        {1.60, [&] { nat(3, 3, 0.85); }}, {2.00, [&] { nat(2, 3, 0.85); }},
        {2.80, [&] { nat(4, 4, 0.9); }}, {3.10, [&] { nat(3, 4, 0.9); }}, {3.40, [&] { nat(2, 4, 0.9); }},
        // Artificial harmonic: fret 5 on the G string, octave node touched by the right hand
        {4.40, [&] { eng.setFret(3, 5, 1.0); }},
        {4.42, [&] { eng.playHarmonic(3, HarmonicType::Artificial, 2, 0.9, PluckStyle::FingerNail); }},
        // Tapped harmonic over a fretted note (B string, fret 2 -> tap 12 frets higher)
        {5.40, [&] { eng.setFret(4, 2, 1.0); eng.pluckString(4, makePluckPreset(PluckStyle::FingerFlesh, 0.6, 0.82, true)); }},
        {5.70, [&] { eng.playHarmonic(4, HarmonicType::Tapped, 2, 0.9, PluckStyle::FingerFlesh); }},
    };
    runTimeline(eng, perf, std::move(c), 8.0, path, hostFs);
}

// Bottleneck slide on a Strat bridge pickup: glides between fret positions on the B and G strings
void renderBottleneck(const std::string& path, int hostFs) {
    auto engHolder = std::make_unique<GuitarEngine>();
    GuitarEngine& eng = *engHolder;
    eng.init(InstrumentType::ElectricStrat, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    eng.setPickupSelector(ElectricPath::PickupSelector::MiddleNeck);
    PerformanceLayer perf;
    perf.init(hostFs);
    auto pick = [&](int s, double v) { eng.pluckString(s, makePluckPreset(PluckStyle::MediumPick, v, 0.85, true)); };
    std::vector<Cue> c = {
        {0.05, [&] { eng.setBottleneck(4, true, 10.0); eng.setBottleneck(3, true, 10.0); }},
        {0.10, [&] { pick(3, 0.8); pick(4, 0.8); }},
        {0.40, [&] { eng.glideBottleneck(4, 12.0, 0.35); eng.glideBottleneck(3, 12.0, 0.35); }},
        {1.30, [&] { eng.setVibrato(3, 0.2, 5.0); eng.setVibrato(4, 0.2, 5.0); }},
        {2.40, [&] { eng.setVibrato(3, 0.0, 5.0); eng.setVibrato(4, 0.0, 5.0); }},
        {2.50, [&] { pick(4, 0.85); eng.glideBottleneck(4, 15.0, 0.25); }},
        {3.30, [&] { eng.glideBottleneck(4, 12.0, 0.30); }},
        {4.10, [&] { pick(3, 0.85); pick(4, 0.85); eng.glideBottleneck(3, 7.0, 0.6); eng.glideBottleneck(4, 7.0, 0.6); }},
        {6.00, [&] { eng.setBottleneck(3, false, 7.0); eng.setBottleneck(4, false, 7.0); }},
    };
    runTimeline(eng, perf, std::move(c), 7.0, path, hostFs);
}

// Percussive acoustic: slap/pop bass line with dead notes and body taps (golpe)
void renderPercussive(const std::string& path, int hostFs) {
    auto engHolder = std::make_unique<GuitarEngine>();
    GuitarEngine& eng = *engHolder;
    eng.init(InstrumentType::AcousticDreadnought, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    PerformanceLayer perf;
    perf.init(hostFs);
    auto slap = [&](int s, int fret, PluckStyle st, double v) {
        eng.setLeftHandMute(s, 0.0); eng.setFret(s, fret, 1.0); eng.pluckString(s, makePluckPreset(st, v, 0.90, true));
    };
    auto dead = [&](int s, double v) { eng.setLeftHandMute(s, 1.0); eng.pluckString(s, makePluckPreset(PluckStyle::MediumPick, v, 0.85, true)); };
    std::vector<Cue> c;
    const double beat = 60.0 / 100.0 / 2.0; // eighth notes at 100 bpm
    for (int bar = 0; bar < 3; ++bar) {
        const double b0 = 0.05 + bar * 8 * beat;
        c.push_back({b0 + 0 * beat, [&] { slap(0, 0, PluckStyle::Slap, 0.85); }});
        c.push_back({b0 + 1 * beat, [&] { dead(0, 0.6); }});
        c.push_back({b0 + 2 * beat, [&] { eng.bodyTap(BodyTapLocation::Golpe, 0.9); }});
        c.push_back({b0 + 3 * beat, [&] { slap(3, 2, PluckStyle::Pop, 0.85); }});
        c.push_back({b0 + 4 * beat, [&] { slap(1, 2, PluckStyle::Slap, 0.85); }});
        c.push_back({b0 + 5 * beat, [&] { dead(1, 0.6); }});
        c.push_back({b0 + 6 * beat, [&] { eng.bodyTap(BodyTapLocation::LowerBout, 0.8); }});
        c.push_back({b0 + 7 * beat, [&] { slap(3, 4, PluckStyle::Pop, 0.8); }});
    }
    runTimeline(eng, perf, std::move(c), 0.05 + 24 * beat + 1.5, path, hostFs);
}

// Performance layer in Legato mode: a MIDI-style line is realised as hammer-ons/pull-offs
void renderLegatoMidiLine(const std::string& path, int hostFs) {
    auto engHolder = std::make_unique<GuitarEngine>();
    GuitarEngine& eng = *engHolder;
    eng.init(InstrumentType::ElectricLesPaulPAF, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    eng.setPickupSelector(ElectricPath::PickupSelector::Bridge);
    PerformanceLayer perf;
    perf.init(hostFs);
    perf.setPluckStyle(PluckStyle::StiffPick);
    perf.setPlayMode(PlayMode::Legato);
    const int line[] = {57, 60, 62, 60, 62, 64, 67, 64, 62, 60, 57};
    std::vector<Cue> c;
    double t = 0.05;
    for (size_t i = 0; i < std::size(line); ++i) {
        const int n = line[i];
        c.push_back({t, [&perf, &eng, n] { perf.noteOn(eng, n, 0.85); }});
        // overlap by 20 ms so the layer sees a legato transition
        const int prev = (i > 0) ? line[i - 1] : -1;
        if (prev >= 0) c.push_back({t + 0.02, [&perf, &eng, prev] { perf.noteOff(eng, prev); }});
        t += 0.22;
    }
    const int last = line[std::size(line) - 1];
    c.push_back({t + 0.6, [&perf, &eng] { perf.setVibratoAmount(eng, 0.8); }});
    c.push_back({t + 1.8, [&perf, &eng, last] { perf.setVibratoAmount(eng, 0.0); perf.noteOff(eng, last); }});
    runTimeline(eng, perf, std::move(c), t + 2.6, path, hostFs);
}

// Electric hammer-ons and pull-offs: trill, pull-off cascade to an open string, a hammer-on
// "from nowhere" (no pick), and a legato pentatonic run that is picked only once per string
void renderStratHammerPull(const std::string& path, int hostFs) {
    auto engHolder = std::make_unique<GuitarEngine>();
    GuitarEngine& eng = *engHolder;
    eng.init(InstrumentType::ElectricStrat, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    eng.setPickupSelector(ElectricPath::PickupSelector::MiddleNeck);
    eng.setElectricKnobs(1.0, 0.9);
    PerformanceLayer perf;
    perf.init(hostFs);
    auto pick = [&](int s, int fret, double vel) {
        eng.setLeftHandMute(s, 0.0);
        eng.setFret(s, fret, 1.0);
        eng.pluckString(s, makePluckPreset(PluckStyle::StiffPick, vel, 0.86, true));
    };
    std::vector<Cue> c;
    // 1. Trill on the B string, fret 5 <-> 7, picked once (16 slurs at ~11 per second)
    c.push_back({0.05, [&] { pick(4, 5, 0.85); }});
    for (int k = 0; k < 16; ++k) {
        const double t = 0.20 + k * 0.09;
        if (k % 2 == 0) c.push_back({t, [&] { eng.hammerOn(4, 7, 0.8); }});
        else            c.push_back({t, [&] { eng.pullOff(4, 5, 0.8); }});
    }
    c.push_back({1.75, [&] { eng.setLeftHandMute(4, 0.6); }});
    // 2. Pull-off cascade on the high E: 12 -> 8 -> 5 -> open, one pick (pullOff places the
    //    anchor finger at the lower fret itself; setFret would move the sounding finger instead)
    c.push_back({1.90, [&] { pick(5, 12, 0.85); }});
    c.push_back({2.15, [&] { eng.pullOff(5, 8, 0.85); }});
    c.push_back({2.45, [&] { eng.pullOff(5, 5, 0.85); }});
    c.push_back({2.75, [&] { eng.pullOff(5, 0, 0.85); }});
    c.push_back({3.60, [&] { eng.setLeftHandMute(5, 0.6); }});
    // 3. Hammer-on from nowhere: silent G string, fretting hand alone (5 -> 7 -> 9)
    c.push_back({3.80, [&] { eng.setLeftHandMute(3, 0.0); eng.hammerOn(3, 5, 1.0); }});
    c.push_back({4.05, [&] { eng.hammerOn(3, 7, 0.9); }});
    c.push_back({4.30, [&] { eng.hammerOn(3, 9, 0.9); }});
    c.push_back({4.80, [&] { eng.pullOff(3, 7, 0.85); }});
    c.push_back({5.05, [&] { eng.pullOff(3, 5, 0.85); }});
    c.push_back({5.60, [&] { eng.setLeftHandMute(3, 0.6); }});
    // 4. A minor pentatonic run, one pick per string, the rest hammered: 5-8 / 5-7 / 5-7 / 5-8
    const int strs[4] = {0, 1, 2, 3};
    const int hi[4] = {8, 7, 7, 7};
    double t = 5.80;
    for (int k = 0; k < 4; ++k) {
        const int s = strs[k], h = hi[k];
        c.push_back({t, [&, s] { pick(s, 5, 0.8); }});
        c.push_back({t + 0.14, [&, s, h] { eng.hammerOn(s, h, 0.85); }});
        if (k > 0) { const int p = strs[k - 1]; c.push_back({t + 0.02, [&, p] { eng.setLeftHandMute(p, 0.5); }}); }
        t += 0.28;
    }
    // ... and back down with pull-offs: 7-5 on G, D and A, 8-5 on low E, ending on the open E
    for (int k = 3; k >= 0; --k) {
        const int s = strs[k], h = hi[k];
        c.push_back({t, [&, s, h] { pick(s, h, 0.8); }});
        c.push_back({t + 0.16, [&, s] { eng.pullOff(s, 5, 0.85); }});
        if (k < 3) { const int p = strs[k + 1]; c.push_back({t + 0.02, [&, p] { eng.setLeftHandMute(p, 0.5); }}); }
        t += 0.30;
    }
    c.push_back({t + 0.10, [&] { eng.pullOff(0, 0, 0.9); }});
    runTimeline(eng, perf, std::move(c), t + 2.0, path, hostFs);
}

// Classical slurs (ligados): ascending hammer-ons in an A minor arpeggio and descending
// pull-offs on the treble strings, nylon strings and fingernail plucks
void renderClassicalSlurs(const std::string& path, int hostFs) {
    auto engHolder = std::make_unique<GuitarEngine>();
    GuitarEngine& eng = *engHolder;
    eng.init(InstrumentType::ClassicalSpruce, hostFs, StringSolverType::ModalSav);
    eng.setHumanize(0.4);
    PerformanceLayer perf;
    perf.init(hostFs);
    auto pluck = [&](int s, int fret, double vel) {
        eng.setFret(s, fret, 1.0);
        eng.pluckString(s, makePluckPreset(PluckStyle::FingerNail, vel, 0.80, true));
    };
    std::vector<Cue> c;
    // Ascending ligados: open -> 2 on A, D and G (Am shape), each plucked open and hammered
    const int up[3] = {1, 2, 3};
    double t = 0.05;
    for (int s : up) {
        c.push_back({t, [&, s] { pluck(s, 0, 0.75); }});
        c.push_back({t + 0.18, [&, s] { eng.hammerOn(s, 2, 0.8); }});
        t += 0.45;
    }
    // Descending ligados on the B string: 3 -> 1 -> open (a two-pull-off figure)
    c.push_back({t, [&] { pluck(4, 3, 0.8); }});
    c.push_back({t + 0.20, [&] { eng.pullOff(4, 1, 0.8); }});
    c.push_back({t + 0.45, [&] { eng.pullOff(4, 0, 0.8); }});
    t += 0.90;
    // High E: 5 -> 3 -> 1 -> open in triplets
    c.push_back({t, [&] { pluck(5, 5, 0.8); }});
    c.push_back({t + 0.16, [&] { eng.pullOff(5, 3, 0.8); }});
    c.push_back({t + 0.32, [&] { eng.pullOff(5, 1, 0.8); }});
    c.push_back({t + 0.48, [&] { eng.pullOff(5, 0, 0.8); }});
    t += 1.0;
    // Mordent figure on the G string: 2 -> 4 -> 2, twice
    for (int k = 0; k < 2; ++k) {
        c.push_back({t, [&] { pluck(3, 2, 0.8); }});
        c.push_back({t + 0.10, [&] { eng.hammerOn(3, 4, 0.8); }});
        c.push_back({t + 0.20, [&] { eng.pullOff(3, 2, 0.8); }});
        t += 0.6;
    }
    runTimeline(eng, perf, std::move(c), t + 1.8, path, hostFs);
}

void renderExpressiveDemos(int hostFs) {
    std::filesystem::create_directories("renders/expressive");
    renderStratLegatoBendTrem("renders/expressive/01_strat_legato_bend_trem.wav", hostFs);
    renderAcousticHarmonics("renders/expressive/02_acoustic_harmonics.wav", hostFs);
    renderBottleneck("renders/expressive/03_strat_bottleneck.wav", hostFs);
    renderPercussive("renders/expressive/04_acoustic_slap_pop_golpe.wav", hostFs);
    renderLegatoMidiLine("renders/expressive/05_lespaul_legato_midi_line.wav", hostFs);
    renderStratHammerPull("renders/expressive/06_strat_hammer_pull.wav", hostFs);
    renderClassicalSlurs("renders/expressive/07_classical_slurs.wav", hostFs);
}

} // namespace

int main(int argc, char** argv) {
    const int hostFs = 48000;
    if (argc > 1 && std::strcmp(argv[1], "--expressive") == 0) {
        std::cout << "=== PhysicalGuitar expressive-technique renders -> renders/expressive/ ===\n";
        auto t0 = std::chrono::steady_clock::now();
        renderExpressiveDemos(hostFs);
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << std::fixed << std::setprecision(2) << "Done in " << sec << " s.\n";
        return 0;
    }
    std::filesystem::create_directories("renders");
    std::cout << "=== PhysicalGuitar Audio Showcase Renderer (48 kHz host / 96 kHz physics) ===\n";

    auto t0 = std::chrono::steady_clock::now();
    renderClassicalArpeggio(InstrumentType::ClassicalSpruce, "renders/01_classical_spruce_arpeggio.wav", hostFs);
    renderClassicalArpeggio(InstrumentType::ClassicalCedar,  "renders/02_classical_cedar_warm.wav", hostFs);
    renderAcousticStrum("renders/03_acoustic_dreadnought_strum.wav", hostFs);
    renderElectricStratLeadAndChords("renders/04_electric_strat_neck_clean.wav",
                                     ElectricPath::PickupSelector::Neck, 0.90, hostFs);
    renderElectricStratLeadAndChords("renders/05_electric_strat_pos4_quack.wav",
                                     ElectricPath::PickupSelector::MiddleNeck, 0.95, hostFs);
    renderElectricLesPaulJazz("renders/06_electric_lespaul_paf_jazz.wav", hostFs);

    auto t1 = std::chrono::steady_clock::now();
    double sec = std::chrono::duration<double>(t1 - t0).count();
    std::cout << std::fixed << std::setprecision(2)
              << "Done! Rendered 38.2 s of stereo physical guitar audio in " << sec << " s.\n";
    return 0;
}
