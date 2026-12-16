#include "core/guitar_engine.h"
#include "core/performance_layer.h"
#include "core/wav_writer.h"

#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

using namespace pg;

namespace {

void renderClassicalArpeggio(InstrumentType type, const std::string& path, int hostFs) {
    GuitarEngine eng;
    eng.init(type, hostFs, StringSolverType::ModalSav);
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
        eng.stepHostSample(L[i], R[i]);
    }
    writeWav24(path, L, R, hostFs, true, -1.5);
    std::cout << "  Wrote " << path << "\n";
}

void renderAcousticStrum(const std::string& path, int hostFs) {
    GuitarEngine eng;
    eng.init(InstrumentType::AcousticDreadnought, hostFs, StringSolverType::ModalSav);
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
    std::vector<double> L(totalSamples), R(totalSamples);
    size_t idx = 0;

    for (int i = 0; i < totalSamples; ++i) {
        double t = static_cast<double>(i) / hostFs;
        while (idx < strums.size() && t >= strums[idx].timeSec) {
            const auto& s = strums[idx++];
            perf.strumChord(eng, s.frets, s.down, s.ms, s.vel, PluckStyle::MediumPick);
        }
        perf.tick(eng);
        eng.stepHostSample(L[i], R[i]);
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
    eng.setPickupSelector(sel);
    eng.setElectricKnobs(1.0, tone01);

    PerformanceLayer perf;
    perf.init(hostFs);
    perf.setPickPosition(0.84);

    // Clean Strat glassy chord + soulful blues bend (+2 semitones on B string fret 8 -> 10) + vibrato
    const int totalSamples = static_cast<int>(hostFs * 6.0);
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
        eng.stepHostSample(L[i], R[i]);
    }
    writeWav24(path, L, R, hostFs, true, -1.5);
    std::cout << "  Wrote " << path << "\n";
}

void renderElectricLesPaulJazz(const std::string& path, int hostFs) {
    GuitarEngine eng;
    eng.init(InstrumentType::ElectricLesPaulPAF, hostFs, StringSolverType::ModalSav);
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
    std::vector<double> L(totalSamples), R(totalSamples);
    size_t idx = 0;

    for (int i = 0; i < totalSamples; ++i) {
        double t = static_cast<double>(i) / hostFs;
        while (idx < chords.size() && t >= chords[idx].t) {
            const auto& c = chords[idx++];
            perf.strumChord(eng, c.frets, true, c.ms, c.vel, PluckStyle::FingerFlesh);
        }
        perf.tick(eng);
        eng.stepHostSample(L[i], R[i]);
    }
    writeWav24(path, L, R, hostFs, true, -1.5);
    std::cout << "  Wrote " << path << "\n";
}

} // namespace

int main() {
    std::filesystem::create_directories("renders");
    const int hostFs = 48000;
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
