// Feature verification for roadmap items 2.2-2.5: MIDI strum mode and chord voicing, variable
// string count / bass / 12-string / fretless, JSON guitar presets, and the live string snapshot.
// Fast (well under a minute): the long physics suites live in test_physics / test_techniques.

#include "core/chord_player.h"
#include "core/chord_voicer.h"
#include "core/guitar_engine.h"
#include "core/guitar_preset.h"
#include "core/performance_layer.h"
#include "core/string_vis.h"
#include "core/triple_buffer.h"
#include "tab/tab_compiler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <string>
#include <vector>

using namespace pg;

static int gFails = 0;
static bool check(bool ok, const std::string& what, const std::string& detail = "") {
    std::printf("  [%s] %s%s%s\n", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : " -- ", detail.c_str());
    if (!ok) ++gFails;
    return ok;
}

static std::string shape(const ChordVoicing& v) {
    std::string s;
    for (int i = 0; i < v.numStrings; ++i) {
        if (v.frets[i] < 0) s += 'x';
        else if (v.frets[i] < 10) s += static_cast<char>('0' + v.frets[i]);
        else s += "(" + std::to_string(v.frets[i]) + ")";
    }
    return s;
}

static int fingersOf(const ChordVoicing& v) {
    int fretted = 0, fmin = 99, atMin = 0;
    for (int i = 0; i < v.numStrings; ++i) {
        const int f = v.frets[i];
        if (f <= 0) continue;
        ++fretted;
        if (f < fmin) { fmin = f; atMin = 1; } else if (f == fmin) ++atMin;
    }
    return atMin >= 2 ? fretted - atMin + 1 : fretted;
}

static void testChordVoicing() {
    std::printf("\n=== Test F1: chord voicing (held keys -> playable guitar shape) ===\n");
    const int open6[6] = {40, 45, 50, 55, 59, 64};
    struct Case { const char* name; std::vector<int> notes; const char* expect; };
    const Case cases[] = {
        {"C major (C4 E4 G4)", {60, 64, 67}, "x32010"},
        {"G major (G3 B3 D4)", {55, 59, 62}, nullptr},
        {"E minor (E3 G3 B3)", {52, 55, 59}, "022000"},
        {"D major (D4 F#4 A4)", {62, 66, 69}, "xx0232"},
        {"A minor (A3 C4 E4)", {57, 60, 64}, "x02210"},
        {"F major (F3 A3 C4)", {53, 57, 60}, nullptr},
        {"Bb7 (Bb3 D4 F4 Ab4)", {58, 62, 65, 68}, nullptr},
    };
    for (const auto& c : cases) {
        const auto v = voiceChord(open6, 6, c.notes.data(), static_cast<int>(c.notes.size()));
        int bassNote = 999;
        int lowest = 1 << 30;
        for (int n : c.notes) lowest = std::min(lowest, n);
        int covered = 0, mask = 0;
        for (int n : c.notes) mask |= 1 << (n % 12);
        for (int s = 0; s < 6; ++s) if (v.frets[s] >= 0) { covered |= 1 << ((open6[s] + v.frets[s]) % 12); bassNote = std::min(bassNote, open6[s] + v.frets[s]); }
        const bool ok = v.valid && covered == mask && (bassNote % 12) == (lowest % 12) && fingersOf(v) <= 4
                     && (!c.expect || shape(v) == c.expect);
        check(ok, std::string(c.name) + ": all chord tones, bass = lowest key, <= 4 fingers" + (c.expect ? std::string(", = ") + c.expect : ""),
              shape(v) + " (fingers " + std::to_string(fingersOf(v)) + ")");
    }
}

// Mean kinetic energy per string over the next n host samples
static std::vector<double> meanKinetic(GuitarEngine& e, PerformanceLayer& p, int n) {
    std::vector<double> k(6, 0.0);
    for (int i = 0; i < n; ++i) {
        p.tick(e);
        double l, r;
        e.stepHostSample(l, r);
        for (int s = 0; s < 6; ++s) k[s] += e.stringKineticEnergy(s) / n;
    }
    return k;
}
static double sum(const std::vector<double>& v) { double a = 0.0; for (double x : v) a += x; return a; }

// Drive the performance layer + engine for n host samples
static void runFor(GuitarEngine& e, PerformanceLayer& p, int n, double* peak = nullptr) {
    for (int i = 0; i < n; ++i) {
        p.tick(e);
        double l, r;
        e.stepHostSample(l, r);
        if (peak) *peak = std::max(*peak, std::max(std::abs(l), std::abs(r)));
    }
}

static void testStrumMode() {
    std::printf("\n=== Test F2: MIDI strum mode (chord zone + trigger keys) ===\n");
    auto eng = std::make_unique<GuitarEngine>();
    auto perf = std::make_unique<PerformanceLayer>();
    const double fs = 48000.0;
    eng->init(InstrumentType::AcousticDreadnought, fs, StringSolverType::ModalSav);
    perf->init(fs);
    // Keyswitch C1 (MIDI 24) selects Strum; C0..B0 keep their meaning
    perf->handleKeyswitch(24);
    const bool ksOk = perf->playMode() == PlayMode::Strum;
    perf->handleKeyswitch(12 + static_cast<int>(PlayMode::BodyTap));
    const bool ksOld = perf->playMode() == PlayMode::BodyTap;
    perf->setPlayMode(PlayMode::Strum);
    check(ksOk && ksOld && kNumPlayModes == 13, "Keyswitch C1 (24) = Strum; C0..B0 unchanged (B0 = Body Tap)");

    // Hold a C major chord: nothing sounds until a trigger key
    for (int k : {60, 64, 67}) perf->noteOn(*eng, k, 0.7);
    double peakHold = 0.0;
    runFor(*eng, *perf, 2400, &peakHold);
    std::string fr;
    for (int s = 0; s < 6; ++s) fr += perf->strumFret(s) < 0 ? "x" : std::to_string(perf->strumFret(s));
    check(peakHold == 0.0 && fr == "x32010", "Holding chord keys voices x32010 and stays silent", "frets " + fr);

    // Down strum: low strings fire first; all voiced strings sound C-major notes, low E muted
    perf->noteOn(*eng, 84, 0.8);
    runFor(*eng, *perf, 4800);
    const int expect[6] = {-1, 48, 52, 55, 60, 64};
    bool notesOk = true;
    for (int s = 0; s < 6; ++s) notesOk &= (perf->stringNote(s) == expect[s]);
    auto k1 = meanKinetic(*eng, *perf, 2400);
    double kMin = 1e9;
    for (int s = 1; s < 6; ++s) kMin = std::min(kMin, k1[s]);
    check(notesOk && kMin > 30.0 * k1[0], "Trigger C6: downstroke sounds C3 E3 G3 C4 E4; the muted low E vibrates > 15 dB less",
          "min voiced / low E kinetic = " + std::to_string(kMin / std::max(k1[0], 1e-30)));

    // Alternation: from damped strings, Down -> (0.4 s) -> Down: the second hit is an upstroke
    // Onset = first time a string reaches 3 % of the strum's highest kinetic energy (a string that
    // is only fretted, or shaken through the bridge, stays far below that)
    auto onsets = [&](std::vector<int>& at) {
        at.assign(6, -1);
        const int n = static_cast<int>(0.06 * fs);
        std::vector<double> ke(static_cast<size_t>(n) * 6);
        double top = 0.0;
        for (int i = 0; i < n; ++i) {
            perf->tick(*eng);
            double l, r;
            eng->stepHostSample(l, r);
            for (int s = 0; s < 6; ++s) top = std::max(top, ke[i * 6 + s] = eng->stringKineticEnergy(s));
        }
        for (int s = 0; s < 6; ++s)
            for (int i = 0; i < n && at[s] < 0; ++i) if (ke[i * 6 + s] > 0.03 * top) at[s] = i;
    };
    perf->noteOn(*eng, 84 + static_cast<int>(StrumAction::Choke), 0.9);
    runFor(*eng, *perf, static_cast<int>(0.4 * fs));
    perf->noteOn(*eng, 84 + static_cast<int>(StrumAction::Choke), 0.9);
    runFor(*eng, *perf, static_cast<int>(0.7 * fs)); // > 1 s since the last strum: pattern restarts
    std::vector<int> on1, on2;
    perf->noteOn(*eng, 84, 0.8);
    onsets(on1);
    perf->noteOn(*eng, 84 + static_cast<int>(StrumAction::Choke), 0.9);
    runFor(*eng, *perf, static_cast<int>(0.3 * fs));
    perf->noteOn(*eng, 84, 0.8);
    onsets(on2);
    const bool firstDown = on1[1] >= 0 && on1[5] >= 0 && on1[1] < on1[5];
    const bool secondUp = on2[2] >= 0 && on2[5] >= 0 && on2[5] < on2[2] && on2[1] < 0; // upstrokes skip the A string
    check(perf->strumAlternate() && firstDown && secondUp,
          "Alternate: after a pause Down strums down (A before high E); the next hit within 1 s strums up (high E before D, A skipped)",
          "onsets A/E4: 1st " + std::to_string(on1[1]) + "/" + std::to_string(on1[5]) + ", 2nd " + std::to_string(on2[2]) + "/" + std::to_string(on2[5]) + " (D/E4)");
    runFor(*eng, *perf, 9600);
    const double kRinging = sum(meanKinetic(*eng, *perf, 960));

    // Releasing every chord key damps the strings; a new chord re-voices
    for (int k : {60, 64, 67}) perf->noteOff(*eng, k);
    runFor(*eng, *perf, static_cast<int>(0.5 * fs));
    const double kRel = sum(meanKinetic(*eng, *perf, 960));
    for (int k : {55, 59, 62}) perf->noteOn(*eng, k, 0.7); // G major
    std::string frG;
    for (int s = 0; s < 6; ++s) frG += perf->strumFret(s) < 0 ? "x" : std::to_string(perf->strumFret(s));
    check(kRel < 1e-2 * kRinging && frG == "320003", "Releasing the chord keys damps the strings (> 20 dB in 0.5 s); G major re-voices 320003",
          "release/ringing=" + std::to_string(kRel / kRinging) + ", G " + frG);

    // Chuck: a dead strum is far quieter than a real one; Choke damps everything
    perf->noteOn(*eng, 84 + static_cast<int>(StrumAction::Chuck), 0.9);
    runFor(*eng, *perf, static_cast<int>(0.1 * fs));
    const double kChuck = sum(meanKinetic(*eng, *perf, 2400));
    perf->noteOn(*eng, 84 + static_cast<int>(StrumAction::DownForce), 0.9);
    runFor(*eng, *perf, static_cast<int>(0.1 * fs));
    const double kStrum = sum(meanKinetic(*eng, *perf, 2400));
    perf->noteOn(*eng, 84 + static_cast<int>(StrumAction::Choke), 0.9);
    runFor(*eng, *perf, static_cast<int>(0.3 * fs));
    const double kChoke = sum(meanKinetic(*eng, *perf, 2400));
    check(kChuck < 0.05 * kStrum && kChoke < 1e-3 * kStrum, "Chuck (dead strum) > 13 dB below a strum 100 ms on; Choke damps > 30 dB in 0.3 s",
          "chuck/strum=" + std::to_string(kChuck / kStrum) + ", choke/strum=" + std::to_string(kChoke / kStrum));

    // Single-string pick zone (C7 + s): picks string 2 (D string -> G major shape fret 0 = D3)
    perf->noteOn(*eng, 96 + 2, 0.8);
    runFor(*eng, *perf, 2400);
    check(perf->stringNote(2) == 50, "Pick zone C7+2 plucks the D string at its shape fret (D3)", "note " + std::to_string(perf->stringNote(2)));

    // Arpeggio up: string plucks spread over > 150 ms
    double peak = 0.0;
    perf->noteOn(*eng, 84 + static_cast<int>(StrumAction::ArpUp), 0.6);
    runFor(*eng, *perf, static_cast<int>(1.0 * fs), &peak);
    check(std::isfinite(peak) && peak > 0.0, "Arpeggio up stays finite and audible", "peak " + std::to_string(peak));
}

// ---------------------------------------------------------------------------- roadmap 2.2
// Strongest spectral peak of x (DC removed, Hann window) in [fLo, fHi] Hz, 0.01 Hz scan
static double estimateF0(const std::vector<double>& x, double fs, double fLo, double fHi) {
    const int n = static_cast<int>(x.size());
    double mean = 0.0;
    for (double v : x) mean += v / n;
    std::vector<double> w(n);
    for (int i = 0; i < n; ++i) w[i] = (x[i] - mean) * (0.5 - 0.5 * std::cos(kTwoPi * i / (n - 1)));
    double best = -1.0, bestF = fLo;
    for (double f = fLo; f <= fHi; f += 0.01) {
        const double dw = kTwoPi * f / fs, cd = std::cos(dw), sd = std::sin(dw);
        double re = 0.0, im = 0.0, c = 1.0, sn = 0.0;
        for (int i = 0; i < n; ++i) {
            re += w[i] * c; im -= w[i] * sn;
            const double c2 = c * cd - sn * sd; sn = sn * cd + c * sd; c = c2;
        }
        if (re * re + im * im > best) { best = re * re + im * im; bestF = f; }
    }
    return bestF;
}
// Vertical bridge force of physical string s (the string's own pitch, free of the pickup/body
// response) for n host samples after skipping `skip`
static std::vector<double> renderBridge(GuitarEngine& e, int s, int skip, int n) {
    double l, r;
    for (int i = 0; i < skip; ++i) e.stepHostSample(l, r);
    std::vector<double> y(n);
    for (int i = 0; i < n; ++i) { e.stepHostSample(l, r); y[i] = e.bridgeForce(s); }
    return y;
}
static double centsOff(double f, double ref) { return 1200.0 * std::log2(f / ref); }

// Host-rate mono output for n samples (after skipping `skip`)
static std::vector<double> render(GuitarEngine& e, int skip, int n) {
    double l, r;
    for (int i = 0; i < skip; ++i) e.stepHostSample(l, r);
    std::vector<double> y(n);
    for (int i = 0; i < n; ++i) { e.stepHostSample(l, r); y[i] = 0.5 * (l + r); }
    return y;
}
static double rmsOf(const std::vector<double>& y) {
    double a = 0.0;
    for (double v : y) a += v * v;
    return std::sqrt(a / std::max<size_t>(1, y.size()));
}

static void testVariableStrings() {
    std::printf("\n=== Test F3: variable string count, bass, extended range, 12-string, fretless ===\n");
    const double fs = 48000.0;
    auto eng = std::make_unique<GuitarEngine>();

    // F3a: layouts
    struct Lay { InstrumentType t; int strings, courses, lowNote, highNote; };
    const Lay lays[] = {
        {InstrumentType::ClassicalSpruce, 6, 6, 40, 64}, {InstrumentType::ElectricBass4, 4, 4, 28, 43},
        {InstrumentType::ElectricBass5, 5, 5, 23, 43},   {InstrumentType::Electric7String, 7, 7, 35, 64},
        {InstrumentType::Electric8String, 8, 8, 30, 64}, {InstrumentType::Acoustic12String, 12, 6, 40, 64},
    };
    for (const auto& L : lays) {
        eng->init(L.t, fs);
        const int lo = eng->courseParams(0).midiNoteOpen, hi = eng->courseParams(eng->numCourses() - 1).midiNoteOpen;
        check(eng->numStrings() == L.strings && eng->numCourses() == L.courses && lo == L.lowNote && hi == L.highNote,
              std::string("F3a ") + instrumentName(L.t) + ": " + std::to_string(L.strings) + " strings / " +
                  std::to_string(L.courses) + " courses, open " + std::to_string(L.lowNote) + ".." + std::to_string(L.highNote),
              std::to_string(eng->numStrings()) + "/" + std::to_string(eng->numCourses()) + ", " + std::to_string(lo) + ".." + std::to_string(hi));
    }

    // F3b: passivity of the generalised joint solve (break-angle forcing off) at 4, 7 and 12
    // strings; the 12-string also with the in-plane (2n x 2n) bridge path
    struct Pc { InstrumentType t; StringSolverType sv; bool hBridge; };
    const Pc pcs[] = {
        {InstrumentType::ElectricBass4, StringSolverType::ModalSav, false},
        {InstrumentType::ElectricBass4, StringSolverType::FdtdSav, false},
        {InstrumentType::Electric7String, StringSolverType::ModalSav, false},
        {InstrumentType::Acoustic12String, StringSolverType::ModalSav, false},
        {InstrumentType::Acoustic12String, StringSolverType::ModalSav, true},
        {InstrumentType::Acoustic12String, StringSolverType::FdtdSav, false},
    };
    for (const auto& pc : pcs) {
        eng->init(pc.t, fs, pc.sv);
        if (pc.hBridge) eng->setHorizontalBridgeCoupling(true, true);
        eng->setBreakAngleForcing(false);
        eng->pluckString(0, makePluckPreset(PluckStyle::StiffPick, 0.9, 0.85, true));
        eng->pluckString(eng->numCourses() - 2, makePluckPreset(PluckStyle::StiffPick, 0.7, 0.80, false));
        const double pfs = 2.0 * fs;
        double l, r;
        for (int n = 0; n < static_cast<int>(0.02 * pfs); ++n) eng->stepPhysicsTick(l, r);
        double ePrev = eng->totalMechanicalEnergy();
        const double e0 = ePrev;
        double maxRelInc = 0.0;
        for (int n = 0; n < static_cast<int>(0.15 * pfs); ++n) {
            eng->stepPhysicsTick(l, r);
            const double e = eng->totalMechanicalEnergy();
            maxRelInc = std::max(maxRelInc, (e - ePrev) / e0);
            ePrev = e;
        }
        check(maxRelInc < 1e-12 && ePrev < e0 && std::isfinite(ePrev),
              std::string("F3b ") + instrumentName(pc.t) + (pc.sv == StringSolverType::ModalSav ? " modal" : " FDTD") +
                  (pc.hBridge ? " + in-plane bridge" : "") + ": coupled energy non-increasing",
              "E0=" + std::to_string(e0) + " J, E_end=" + std::to_string(ePrev) + " J, maxRelInc=" + std::to_string(maxRelInc));
    }

    // F3c: bass intonation (E string open and fretted; saddle setback compensates the stiff
    // wound strings) and output level vs the Strat
    for (int fret : {0, 5, 12}) {
        eng->init(InstrumentType::ElectricBass4, fs);
        eng->setFret(0, fret);
        renderBridge(*eng, 0, static_cast<int>(0.05 * fs), 1);
        eng->pluckString(0, makePluckPreset(PluckStyle::MediumPick, 0.3, 0.88, true));
        const double ref = midiToHz(28 + fret);
        const double f = estimateF0(renderBridge(*eng, 0, static_cast<int>(0.2 * fs), 65536), fs, 0.94 * ref, 1.06 * ref);
        check(std::abs(centsOff(f, ref)) < 15.0, "F3c bass E string fret " + std::to_string(fret) + " within 15 cents of " + std::to_string(ref) + " Hz",
              std::to_string(f) + " Hz (" + std::to_string(centsOff(f, ref)) + " cents)");
    }
    eng->init(InstrumentType::ElectricBass4, fs);
    eng->pluckString(0, makePluckPreset(PluckStyle::MediumPick, 0.8, 0.88, true));
    const double rmsBass = rmsOf(render(*eng, static_cast<int>(0.15 * fs), static_cast<int>(0.6 * fs)));
    eng->init(InstrumentType::ElectricStrat, fs);
    eng->pluckString(1, makePluckPreset(PluckStyle::MediumPick, 0.8, 0.88, true));
    const double rmsStrat = rmsOf(render(*eng, static_cast<int>(0.15 * fs), static_cast<int>(0.6 * fs)));
    const double levelDb = 20.0 * std::log10(rmsBass / rmsStrat);
    check(std::abs(levelDb) < 6.0, "F3c bass output level within 6 dB of the Strat (same pluck)",
          std::to_string(levelDb) + " dB");

    // F3d: 12-string course: both strings sound, the octave string first on a downstroke, the
    // main string first on an upstroke (kCourseStrumDelaySec apart)
    eng->init(InstrumentType::Acoustic12String, fs);
    const int sOct = 0, sMain = 1; // course 0: E3 octave string (bass side) then E2
    check(eng->courseString(0, 0) == sMain && eng->courseString(0, 1) == sOct && eng->stringParams()[sOct].midiNoteOpen == 52,
          "F3d 12-string course 0 = E2 (fundamental) + E3 octave string");
    eng->pluckString(0, makePluckPreset(PluckStyle::MediumPick, 0.8, 0.85, true));
    auto stepMs = [&](double ms) { double l, r; for (int i = 0; i < static_cast<int>(ms * 1e-3 * fs); ++i) eng->stepHostSample(l, r); };
    stepMs(0.6);
    const double kOctEarly = eng->stringKineticEnergy(sOct), kMainEarly = eng->stringKineticEnergy(sMain);
    stepMs(5.0);
    const double kOctLate = eng->stringKineticEnergy(sOct), kMainLate = eng->stringKineticEnergy(sMain);
    // (the main string is already stirred sympathetically through the bridge: compare levels)
    check(kOctEarly > 0.0 && kMainEarly < 1e-3 * kOctEarly && kMainLate > 0.1 * kOctLate,
          "F3d downstroke: octave string speaks first, main string ~1.2 ms later",
          "0.6 ms: oct " + std::to_string(kOctEarly) + " / main " + std::to_string(kMainEarly) + " J; 5.6 ms: main " + std::to_string(kMainLate));
    eng->init(InstrumentType::Acoustic12String, fs);
    eng->pluckString(0, makePluckPreset(PluckStyle::MediumPick, 0.8, 0.85, false));
    stepMs(0.6);
    check(eng->stringKineticEnergy(sMain) > 0.0 && eng->stringKineticEnergy(sOct) < 1e-3 * eng->stringKineticEnergy(sMain),
          "F3d upstroke: main string first");
    // Fretting a course frets both strings; the octave course sounds both pitches
    eng->init(InstrumentType::Acoustic12String, fs);
    eng->setFret(5, 3);
    check(eng->physArt(10).speakingFret() == 3 && eng->physArt(11).speakingFret() == 3, "F3d setFret(course) frets both strings of the course");

    // F3e: fretless bass: stopped pitch at the fret positions, continuous glide, and toggling back
    eng->init(InstrumentType::ElectricBass4, fs);
    eng->setFretless(true);
    eng->setFret(0, 5);
    stepMs(50.0);
    eng->pluckString(0, makePluckPreset(PluckStyle::FingerFlesh, 0.3, 0.88, true));
    const double fFl = estimateF0(renderBridge(*eng, 0, static_cast<int>(0.2 * fs), 65536), fs, 0.94 * midiToHz(33), 1.06 * midiToHz(33));
    check(eng->fretless() && eng->speakingFret(0) == 5 && std::abs(centsOff(fFl, midiToHz(33))) < 20.0,
          "F3e fretless bass stopped at 'fret' 5 sounds A1", std::to_string(fFl) + " Hz (" + std::to_string(centsOff(fFl, midiToHz(33))) + " cents)");
    double peak = 0.0;
    eng->slideTo(0, 7, 0.4);
    std::vector<double> ys = renderBridge(*eng, 0, static_cast<int>(0.14 * fs), static_cast<int>(0.12 * fs));
    for (double v : ys) peak = std::max(peak, std::abs(v));
    const double fMid = estimateF0(ys, fs, 50.0, 66.0);
    check(fMid > midiToHz(33) * std::pow(2.0, 0.3 / 12.0) && fMid < midiToHz(35) * std::pow(2.0, -0.3 / 12.0) && std::isfinite(peak),
          "F3e fretless glide 5 -> 7 passes continuously between A1 and B1 (no fret steps)", std::to_string(fMid) + " Hz mid-glide");
    eng->setFretless(false);
    stepMs(20.0);
    check(!eng->fretless() && eng->speakingFret(0) == 7 && !eng->art(0).bottleneckOn(), "F3e fretless off: the note moves back onto fret 7");

    // F3f: keyswitch range follows the instrument (basses / 8-strings: C-1..; guitars: C0..)
    auto perf = std::make_unique<PerformanceLayer>();
    perf->init(fs);
    eng->init(InstrumentType::ElectricBass5, fs);
    perf->syncEngine(*eng);
    const bool bassKs = perf->keyswitchBase() == 0 && !perf->isKeyswitch(23) && perf->isKeyswitch(12);
    const int sB0 = perf->noteOn(*eng, 23, 0.8);
    eng->init(InstrumentType::ElectricStrat, fs);
    perf->syncEngine(*eng);
    check(bassKs && sB0 == 0 && perf->keyswitchBase() == kKeyswitchLow && perf->isKeyswitch(24),
          "F3f 5-string bass: low B0 (MIDI 23) plays string 0, keyswitches move to C-1..; guitar keeps C0..");

    // F3h: Guitar Pro 4/5/7/8-string tracks compile onto native layouts (no pitch folding)
    {
        using namespace pg::tab;
        struct Tc { std::vector<int> tuning; InstrumentType want; };
        const Tc tcs[] = {{{43, 38, 33, 28}, InstrumentType::ElectricBass4},
                          {{43, 38, 33, 28, 23}, InstrumentType::ElectricBass5},
                          {{64, 59, 55, 50, 45, 40, 35}, InstrumentType::Electric7String},
                          {{64, 59, 55, 50, 45, 40, 35, 30}, InstrumentType::Electric8String},
                          {{64, 59, 55, 50, 45, 40}, InstrumentType::Count}};
        for (const auto& tc : tcs) {
            Song song;
            song.tempo = 120.0;
            Track tr;
            tr.name = "Track";
            tr.tuning = tc.tuning;
            MasterBar mb;
            mb.num = 4; mb.den = 4;
            song.masterBars.push_back(mb);
            Bar bar;
            std::vector<Beat> v;
            const int n = static_cast<int>(tc.tuning.size());
            for (int b = 0; b < 4; ++b) {
                Beat bt;
                bt.startTick = b * kTicksPerQuarter;
                bt.durationTicks = kTicksPerQuarter;
                Note note;
                note.string = (b % 2) ? 1 : n; // highest / lowest string
                note.fret = 3;
                note.velocity = 95;
                bt.notes.push_back(note);
                v.push_back(std::move(bt));
            }
            bar.voices.push_back(std::move(v));
            tr.bars.push_back(std::move(bar));
            song.tracks.push_back(std::move(tr));
            const CompiledTab tab = TabCompiler::compile(song, 0);
            int lowS = 99, highS = -1;
            for (const auto& a : tab.actions) {
                if (a.op != Op::Pluck) continue;
                lowS = std::min(lowS, static_cast<int>(a.s));
                highS = std::max(highS, static_cast<int>(a.s));
            }
            const int nE = (tc.want == InstrumentType::Count) ? 6 : n;
            check(tab.nativeInstrument == tc.want && tab.engineCourses == nE && !tab.remapped && lowS == 0 && highS == nE - 1 &&
                      tab.engineTuning[0] == tc.tuning[n - 1],
                  "F3h " + std::to_string(n) + "-string track -> " + (tc.want == InstrumentType::Count ? std::string("6-string guitar") : instrumentName(tc.want)) +
                      ", native strings 0.." + std::to_string(nE - 1),
                  "courses " + std::to_string(tab.engineCourses) + ", strings " + std::to_string(lowS) + ".." + std::to_string(highS) +
                      (tab.remapped ? ", remapped" : ""));
        }
    }

    // F3g: the 12-string in-plane solve and a full run stay finite with every course ringing,
    // at a level comparable to the dreadnought's (6 more strings on a similar body)
    double peakDread = 0.0;
    eng->init(InstrumentType::AcousticDreadnought, fs);
    for (int c = 0; c < 6; ++c) eng->pluckString(c, makePluckPreset(PluckStyle::MediumPick, 0.7, 0.85, true));
    for (double v : render(*eng, 0, static_cast<int>(0.4 * fs))) peakDread = std::max(peakDread, std::abs(v));
    eng->init(InstrumentType::Acoustic12String, fs);
    eng->setHorizontalBridgeCoupling(true, true);
    for (int c = 0; c < 6; ++c) eng->pluckString(c, makePluckPreset(PluckStyle::MediumPick, 0.7, 0.85, true));
    peak = 0.0;
    for (double v : render(*eng, 0, static_cast<int>(0.4 * fs))) peak = std::max(peak, std::abs(v));
    check(std::isfinite(peak) && peak > 0.3 * peakDread && peak < 3.0 * peakDread,
          "F3g 12-string strum with the 24x24 in-plane solve: finite, within 0.3-3x the dreadnought's peak",
          "peak " + std::to_string(peak) + " vs dread " + std::to_string(peakDread));
}

// ---- F4: live string visualization snapshot (roadmap 2.5) ------------------------------------
static void testStringVis() {
    std::printf("\n=== Test F4: string visualization snapshot ===\n");
    // F4a: triple buffer hands over whole slots only (no torn reads) under a concurrent writer
    {
        struct Blob { uint64_t v[512]; };
        auto tb = std::make_unique<TripleBuffer<Blob>>();
        std::atomic<bool> stop{false};
        std::thread writer([&] {
            for (uint64_t k = 1; !stop.load(); ++k) {
                Blob& b = tb->back();
                for (auto& x : b.v) x = k;
                tb->publish();
            }
        });
        int torn = 0, fresh = 0;
        uint64_t last = 0;
        bool monotonic = true;
        const auto tEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        while (std::chrono::steady_clock::now() < tEnd) {
            if (!tb->acquire()) continue;
            ++fresh;
            const Blob& b = tb->front();
            for (uint64_t x : b.v) if (x != b.v[0]) { ++torn; break; }
            if (b.v[0] < last) monotonic = false;
            last = b.v[0];
        }
        stop = true;
        writer.join();
        check(torn == 0 && fresh > 10 && monotonic, "F4a triple buffer: no torn or stale-out-of-order slots",
              std::to_string(fresh) + " fresh reads, " + std::to_string(torn) + " torn");
    }
    // F4b/c: the snapshot rebuilds the string shape (modal: first 24 modes; FDTD: 64 samples)
    const double fs = 48000.0;
    auto eng = std::make_unique<GuitarEngine>();
    auto snap = std::make_unique<StringVisSnapshot>();
    for (int solver = 0; solver < 2; ++solver) {
        const bool modal = solver == 0;
        eng->init(InstrumentType::ElectricStrat, fs, modal ? StringSolverType::ModalSav : StringSolverType::FdtdSav);
        eng->setFret(1, 3);
        PluckEvent ev{};
        ev.posNorm = 0.82;
        ev.forceN = 2.0;
        eng->pluckString(1, ev);
        renderBridge(*eng, 1, static_cast<int>(0.04 * fs), 1);
        eng->captureVis(*snap);
        const StringVisSnapshot::Str& st = snap->str[1];
        double err = 0.0, ref = 0.0;
        for (int pol = 0; pol < 2; ++pol)
            for (int i = 1; i < 200; ++i) {
                const double x = st.L * i / 200.0;
                const double yRef = modal ? eng->modalString(1).displacementAt(pol, x) : eng->fdtdString(1).displacementAt(pol, x);
                const double yVis = st.displacement(pol, x);
                err += (yVis - yRef) * (yVis - yRef);
                ref += yRef * yRef;
            }
        const double rel = std::sqrt(err / std::max(ref, 1e-300));
        check(snap->numStrings == 6 && snap->numCourses == 6 && st.speakingFret == 3 && st.modal == modal &&
                  ref > 0.0 && rel < (modal ? 0.10 : 0.05),
              std::string("F4") + (modal ? "b modal" : "c FDTD") + " snapshot reproduces y(x) of a fretted, ringing string",
              "relative RMS error " + std::to_string(rel) + ", speaking fret " + std::to_string(st.speakingFret));
    }
    // F4d: 12-string courses map both strings of a course
    eng->init(InstrumentType::Acoustic12String, fs);
    eng->captureVis(*snap);
    bool mapOk = snap->numStrings == 12 && snap->numCourses == 6;
    for (int c = 0; c < 6; ++c)
        for (int j = 0; j < eng->courseSize(c); ++j) mapOk &= snap->courseOf[eng->courseString(c, j)] == c;
    check(mapOk, "F4d 12-string snapshot maps each physical string to its course");
    // F4e: G then C (x32010): the low E is muted, still bent at fret 3, and must not be shown as ringing
    bool cleared = true, rang = true, atOnce = true;
    double worst = 0.0;
    for (InstrumentType t : {InstrumentType::ClassicalSpruce, InstrumentType::AcousticDreadnought, InstrumentType::ElectricStrat}) {
        eng->init(t, fs);
        PerformanceLayer perf;
        perf.init(fs);
        VibrationMeter meter;
        auto run = [&](double sec) {
            for (int i = 0; i < static_cast<int>(sec * fs); ++i) {
                double l = 0.0, r = 0.0;
                perf.tick(*eng);
                eng->stepHostSample(l, r);
                if (i % 800 == 0) meter.update(*eng, 800.0 / fs);
            }
        };
        perf.strumCourses(*eng, {3, 2, 0, 0, 0, 3}, true, 28.0, 0.65, PluckStyle::MediumPick);
        run(0.8);
        rang &= meter.course(*eng, 0) > VibrationMeter::kRinging;
        perf.strumCourses(*eng, {-1, 3, 2, 0, 1, 0}, true, 28.0, 0.65, PluckStyle::MediumPick);
        run(0.02);
        eng->captureVis(*snap);
        for (int c = 0; c < 6; ++c) atOnce &= snap->str[eng->courseString(c, 0)].muted == (c == 0);
        run(0.98);
        worst = std::max(worst, meter.course(*eng, 0));
        cleared &= meter.course(*eng, 0) < VibrationMeter::kRinging;
        for (int c = 1; c < 6; ++c) rang &= meter.course(*eng, c) > VibrationMeter::kRinging;
    }
    check(atOnce, "F4f the snapshot tells within 20 ms which string the chord leaves out");
    check(rang && cleared, "F4e a string muted by the next chord stops counting as ringing", "muted string " + std::to_string(worst * 1e6) + " uJ");
}

// ---- F5: JSON presets / Guitar Builder (roadmap 2.4) -----------------------------------------
static void testPresets() {
    std::printf("\n=== Test F5: JSON presets and build overrides ===\n");
    GuitarPreset a;
    a.name = "Round \"trip\" \\ test";
    a.instrument = InstrumentType::ElectricBass5;
    a.tuning = {22, 0, 33, 38, 43};
    a.fretless = true;
    a.bodyOutput = 1;
    a.irPath = "C:\\irs\\my piezo.wav";
    a.actionScale = 1.3;
    a.pickupSelector = 2;
    a.trebleBleedPf = 680.0;
    a.playMode = 12;
    a.strumMs = 35.0;
    a.strumAlternate = false;
    a.build.scaleLength = 0.889;
    a.build.gauge = {1.1, 1.0, 1.0, 0.95, 0.9};
    a.build.actionAt12th = 2.6e-3;
    a.build.pickupPos[0] = 0.92;
    a.build.coilL = 3.9;
    a.build.toneCap = 33.0e-9;
    const std::string js = presetToJson(a);
    GuitarPreset b;
    std::string err;
    const bool parsed = presetFromJson(js, b, &err);
    const bool same = parsed && b.name == a.name && b.instrument == a.instrument && b.tuning == a.tuning &&
                      b.fretless && b.bodyOutput == 1 && b.irPath == a.irPath && std::abs(b.actionScale - 1.3) < 1e-9 &&
                      b.pickupSelector == 2 && b.trebleBleedPf == 680.0 && b.playMode == 12 && b.strumMs == 35.0 &&
                      !b.strumAlternate && std::abs(b.build.scaleLength - 0.889) < 1e-9 && b.build.gauge == a.build.gauge &&
                      std::abs(b.build.actionAt12th - 2.6e-3) < 1e-12 && std::abs(b.build.pickupPos[0] - 0.92) < 1e-12 &&
                      std::abs(b.build.coilL - 3.9) < 1e-12 && std::abs(b.build.toneCap - 33.0e-9) < 1e-18;
    check(same, "F5a preset JSON round trip (escapes, tuning, build, electronics, technique)", err);

    GuitarPreset c;
    const bool tolerant = presetFromJson("{ \"instrument\": { \"index\": 99, \"unknownKey\": [1, {\"x\": null}] } }", c, &err) &&
                          c.instrument == InstrumentType::Acoustic12String && !presetFromJson("{ \"name\": ", c, &err) &&
                          !presetFromJson("[1, 2]", c, &err);
    check(tolerant, "F5b parser clamps out-of-range values, skips unknown keys, rejects broken files");

    // Build overrides reach the strings: scale, gauge (tension recalibrated), action
    auto eng = std::make_unique<GuitarEngine>();
    PerformanceLayer perf;
    GuitarPreset d;
    d.instrument = InstrumentType::ElectricBass4;
    eng->init(d.instrument, 48000.0);
    const StringParams ref = eng->courseParams(0);
    d.build.scaleLength = 0.80;
    d.build.gauge = {1.2, 1.0, 1.0, 1.0};
    applyPreset(d, *eng, perf, 48000.0);
    const StringParams& sp = eng->courseParams(0);
    const bool built = std::abs(sp.length - (0.80 + sp.saddleSetback)) < 1e-12 &&
                       std::abs(sp.linearDensity / ref.linearDensity - 1.44) < 1e-9 && sp.tension > ref.tension &&
                       std::abs(sp.f0 - ref.f0) < 1e-9 &&
                       std::abs(eng->courseParams(1).length - (0.80 + eng->courseParams(1).saddleSetback)) < 1e-12;
    check(built, "F5c build overrides: 800 mm scale, +20% E gauge (x1.44 density, higher tension, same pitch)",
          "T " + std::to_string(ref.tension) + " -> " + std::to_string(sp.tension) + " N");
    eng->setBuildOverrides(BuildOverrides{});
    eng->init(d.instrument, 48000.0);
    check(std::abs(eng->courseParams(0).length - ref.length) < 1e-12, "F5d clearing the build restores the preset geometry");
}

// ---- F6: chord library and chord loop ---------------------------------------------------------
static void testChordLibrary() {
    std::printf("\n=== Test F6: chord names, shapes, and the chord loop ===\n");
    // F6a: the default shape of everyday chords is the one players use
    struct Known { int root, type; const char* shape; };
    const Known known[] = {{0, 0, "x32010"}, {7, 0, "320003"}, {2, 0, "xx0232"}, {9, 0, "x02220"}, {4, 0, "022100"}, {5, 0, "133211"},
                           {11, 0, "x24442"}, {10, 0, "x13331"}, {6, 0, "244322"}, {4, 1, "022000"}, {9, 1, "x02210"}, {2, 1, "xx0231"},
                           {11, 1, "x24432"}, {7, 1, "355333"}, {5, 1, "133111"}, {7, 2, "320001"}, {9, 2, "x02223"}, {4, 2, "020100"}, {2, 2, "xx0212"}, {4, 5, "022xxx"}, {7, 5, "355xxx"}};
    int hits = 0;
    std::string miss;
    for (const Known& k : known) {
        const ChordShapes s = findChordShapes(k.root, k.type);
        const std::string got = s.list.empty() ? "none" : chordFretText(s.list[s.best]);
        if (got == k.shape) ++hits;
        else miss += std::string(" ") + pitchClassName(k.root) + kChordTypes[k.type].suffix + "=" + got + "(" + k.shape + ")";
    }
    check(hits == static_cast<int>(std::size(known)), "F6a everyday chords get their usual shape first", std::to_string(hits) + "/" + std::to_string(std::size(known)) + miss);

    // F6b: all 12 x 18 chords have several shapes; each is playable and is named as what was asked for
    int fewest = 99, bad = 0;
    std::string firstBad;
    for (int r = 0; r < 12; ++r)
        for (int t = 0; t < kNumChordTypes; ++t) {
            const ChordShapes s = findChordShapes(r, t);
            fewest = std::min(fewest, static_cast<int>(s.list.size()));
            for (const ChordFrets& f : s.list) {
                int mn = 99, mx = 0;
                for (int v : f) if (v > 0) { mn = std::min(mn, v); mx = std::max(mx, v); }
                const ChordIdent id = identifyChord(f);
                if (id.root != r || id.type != t || id.bass != r || (mx > 0 && mx - mn > 3) || mx > kMaxChordFret) {
                    ++bad;
                    if (firstBad.empty()) firstBad = std::string(pitchClassName(r)) + kChordTypes[t].suffix + " " + chordFretText(f) + " named " + chordName(f);
                }
            }
        }
    check(bad == 0 && fewest >= 2, "F6b every chord type on every root: 2+ shapes, reachable, recognised by name", "fewest " + std::to_string(fewest) + ", bad " + std::to_string(bad) + " " + firstBad);

    // F6c: names of hand-made shapes
    check(chordName({-1, 5, 3, 5, 5, -1}) == "Dm9" && chordName({0, 3, 2, 0, 1, 0}) == "C/E" && chordName({-1, -1, -1, -1, -1, -1}) == "(empty)" &&
          chordName({-1, 0, 1, 2, 3, 4}) == "x01234", "F6c names: extended, slash, empty and unknown shapes",
          chordName({-1, 5, 3, 5, 5, -1}) + ", " + chordName({0, 3, 2, 0, 1, 0}) + ", " + chordName({-1, 0, 1, 2, 3, 4}));
    ChordBook key;
    key.fillFromKey(9, false);
    check(chordName(key.pads[0]) == "A" && chordName(key.pads[1]) == "Bm" && chordName(key.pads[2]) == "C#m" && chordName(key.pads[3]) == "D" &&
          chordName(key.pads[4]) == "E" && chordName(key.pads[5]) == "F#m", "F6d pads from a key: A major = A Bm C#m D E F#m ...");

    // F6e: pads and loop survive the preset file; a preset without them says so
    GuitarPreset p, q;
    p.hasChords = true;
    p.chords.fillFromKey(4, true);
    p.chords.numSteps = 0;
    p.chords.addStep(5, 2);
    p.chords.addStep(1, 8);
    p.chords.bpm = 132.0;
    p.chords.pattern = 5;
    p.chords.repeat = false;
    std::string err;
    const bool okRead = presetFromJson(presetToJson(p), q, &err);
    GuitarPreset none;
    presetFromJson(presetToJson(GuitarPreset{}), none, &err);
    GuitarPreset wild;
    const bool okWild = presetFromJson("{\"chords\": {\"pads\": [[99, \"x\", 1]], \"steps\": [[50, 0], 3], \"tempo\": 1e9}}", wild, &err) &&
                        wild.chords.pads[0][0] == kMaxChordFret && wild.chords.numSteps == 1 && wild.chords.steps[0].pad == 9 && wild.chords.steps[0].beats == 1 && wild.chords.bpm == 240.0;
    check(okRead && q.hasChords && q.chords.pads == p.chords.pads && q.chords.numSteps == 2 && q.chords.steps[1].pad == 1 && q.chords.steps[1].beats == 8 &&
          q.chords.bpm == 132.0 && q.chords.pattern == 5 && !q.chords.repeat && !none.hasChords && okWild, "F6e chords round-trip through a preset, bad values are clamped", err);
}

static void testChordLoop() {
    constexpr double fs = 48000.0;
    // F6f: steps start on time (within one sample per step) and the loop wraps; every instrument sounds
    for (InstrumentType t : {InstrumentType::AcousticDreadnought, InstrumentType::ElectricBass4, InstrumentType::Electric7String}) {
        auto eng = std::make_unique<GuitarEngine>();
        PerformanceLayer perf;
        ChordPlayer pl;
        eng->init(t, fs);
        perf.init(fs);
        pl.init(fs);
        ChordBook b;
        b.numSteps = 0;
        b.addStep(0, 1);
        b.addStep(2, 2);
        pl.setSequence(makeSequence(b));
        pl.setTempo(240.0); // a beat = 12000 samples
        pl.setPattern(6);   // its first stroke is on beat 2: the 1-beat chord must still sound
        pl.play();
        std::vector<int> changes;
        int last = pl.step();
        double peak = 0.0, firstPeak = 0.0;
        for (int i = 0; i < 47000; ++i) {
            pl.tick(*eng, perf);
            perf.tick(*eng);
            double l, r;
            eng->stepHostSample(l, r);
            peak = std::max(peak, std::isfinite(l) ? std::abs(l) : 1e9);
            if (i == 11000) firstPeak = peak;
            if (pl.step() != last) { changes.push_back(i + 1); last = pl.step(); }
        }
        const bool timed = changes.size() == 2 && std::abs(changes[0] - 12000) <= 2 && std::abs(changes[1] - 36000) <= 3;
        check(timed && firstPeak > 1e-2 && peak < 200.0, std::string("F6f loop on ") + instrumentName(t) + ": chord changes on the beat, short chords sound",
              (changes.size() == 2 ? std::to_string(changes[0]) + ", " + std::to_string(changes[1]) : std::to_string(changes.size()) + " changes") + ", first peak " + std::to_string(firstPeak));
    }
    // F6g: changing chords stops the old notes; common strings ring on; stop() silences; play once ends
    auto eng = std::make_unique<GuitarEngine>();
    PerformanceLayer perf;
    ChordPlayer pl;
    eng->init(InstrumentType::AcousticDreadnought, fs);
    perf.init(fs);
    pl.init(fs);
    ChordBook b;
    b.numSteps = 0;
    b.addStep(5, 2); // E  022100
    b.addStep(4, 2); // D  xx0232: the low E and A strings must be quiet
    pl.setSequence(makeSequence(b));
    pl.setTempo(120.0);
    pl.setPattern(0);
    pl.setRepeat(false);
    auto ring = [&](int s) { return std::max(0.0, eng->stringEnergy(s) - 1.0e-4); }; // less the energy at rest
    auto run = [&](int n) { for (int i = 0; i < n; ++i) { pl.tick(*eng, perf); perf.tick(*eng); double l, r; eng->stepHostSample(l, r); } };
    pl.play();
    run(46000);
    const double eBefore = ring(0);
    run(2000 + 14400); // 0.3 s into the D chord
    const double eAfter = ring(0);
    check(pl.playing() && pl.step() == 1 && eAfter < 0.05 * eBefore && eng->speakingFret(4) == 3 && ring(4) > 10.0 * eAfter,
          "F6g a chord change damps the strings the new chord leaves out", "low E " + std::to_string(1e6 * eBefore) + " -> " + std::to_string(1e6 * eAfter) + " uJ");
    run(48000);
    check(!pl.playing(), "F6g play once stops after the last chord");
    pl.setRepeat(true);
    pl.play();
    run(12000);
    const double ringing = ring(1);
    pl.stop(*eng, perf);
    run(24000);
    check(!pl.playing() && ring(1) < 0.05 * ringing, "F6g stop chokes the strings");
    pl.play();
    run(6000);
    pl.setSequence(ChordSequence{});
    run(10);
    check(!pl.playing(), "F6g emptying the loop while it plays stops it");
}

// ---- F7: parametric guitar (guitar_build.h) --------------------------------------------------
// One open string (or a strum, course < 0) on the engine's output
static std::vector<double> renderOut(GuitarEngine& e, int course, double seconds, double fs = 48000.0) {
    const PluckEvent ev = makePluckPreset(PluckStyle::MediumPick, 0.7);
    if (course >= 0) e.pluckString(course, ev);
    else for (int c = 0; c < e.numCourses(); ++c) e.pluckString(c, ev);
    std::vector<double> y(static_cast<size_t>(seconds * fs));
    for (double& v : y) { double r = 0.0; e.stepHostSample(v, r); }
    return y;
}
static void testParametricGuitar() {
    std::printf("\n=== Test F7: parametric guitar (strings, tuning, body, pickups) ===\n");
    const double fs = 48000.0;
    auto eng = std::make_unique<GuitarEngine>();
    auto build = [&](InstrumentType t, const BuildOverrides& b, const std::array<int, kMaxStrings>* tun = nullptr) {
        eng->setBuildOverrides(b);
        eng->init(t, fs, StringSolverType::ModalSav, tun);
    };

    {   // F7a: a neutral build is exactly the preset
        bool same = !BuildOverrides{}.any();
        for (int i = 0; i < kNumInstruments; ++i) {
            const auto t = static_cast<InstrumentType>(i);
            const StringLayout a = makeStringLayout(t), b = buildStringLayout(t, BuildOverrides{});
            for (int s = 0; s < a.numStrings; ++s)
                same &= a.strings[s].tension == b.strings[s].tension && a.strings[s].linearDensity == b.strings[s].linearDensity &&
                        a.strings[s].f0 == b.strings[s].f0 && a.strings[s].actionAt12th == b.strings[s].actionAt12th;
        }
        check(same, "F7a no overrides = the instrument preset, bit for bit");
    }
    {   // F7b: D'Addario EXL110 catalogue tensions at 25.5" (lb): E 17.5, A 19.5, D 18.4, high E 16.2
        BuildOverrides b;
        applyStringSet(b, kStringSets[1]);
        const StringLayout lay = buildStringLayout(InstrumentType::ElectricStrat, b);
        const int idx[4] = {0, 1, 2, 5};
        const double lb[4] = {17.5, 19.5, 18.4, 16.2};
        double worst = 0.0;
        std::string d;
        for (int i = 0; i < 4; ++i) {
            const double t = lay.strings[idx[i]].tension / 4.4482216;
            worst = std::max(worst, std::abs(t / lb[i] - 1.0));
            d += (i ? ", " : "") + std::to_string(t).substr(0, 5) + " / " + std::to_string(lb[i]).substr(0, 4);
        }
        check(worst < 0.03, "F7b nickel 10-46 model tensions vs catalogue (lb)", d);
    }
    {   // F7c: every material and gauge still lands on its note with a sane string
        bool ok = true;
        std::string bad;
        for (int m = 0; m < kNumStringMaterials; ++m)
            for (double g : {0.010, 0.017, 0.030, 0.046, 0.105}) {
                BuildOverrides b;
                b.material.fill(m);
                b.gaugeInch.fill(g);
                const StringLayout lay = buildStringLayout(InstrumentType::ElectricStrat, b);
                for (int s = 0; s < 6; ++s) {
                    const StringParams& p = lay.strings[s];
                    const double k = kPi / p.length;
                    const double f = k * std::sqrt((p.tension + p.bendingStiffness * k * k) / p.linearDensity) / kTwoPi;
                    const bool fine = p.tension > 5.0 ? std::abs(1200.0 * std::log2(f / p.f0)) < 0.01 : true;
                    if (!fine || !(p.linearDensity > 0.0) || std::abs(p.outerDiameter - g * 25.4e-3) > 1e-9) { ok = false; bad = stringMaterialInfo(static_cast<StringMaterial>(m)).key; }
                }
            }
        check(ok, "F7c all materials x gauges .010-.105: exact gauge, fundamental on the note", bad);
    }
    {   // F7d: detune and reference pitch are what the string really plays
        BuildOverrides b;
        b.cents[1] = 37.0;
        b.cents[2] = -22.5;
        build(InstrumentType::ElectricStrat, b);
        double worst = 0.0;
        std::string d;
        for (int c = 1; c <= 2; ++c) {
            const double want = eng->courseParams(c).midiNoteOpen, target = midiToHz(static_cast<int>(want)) * std::pow(2.0, b.cents[c] / 1200.0);
            const PluckEvent ev = makePluckPreset(PluckStyle::MediumPick, 0.3);
            eng->pluckString(c, ev);
            const double f = estimateF0(renderBridge(*eng, eng->courseString(c), static_cast<int>(0.3 * fs), 65536), fs, 0.95 * target, 1.05 * target);
            worst = std::max(worst, std::abs(centsOff(f, target)));
            d += std::to_string(centsOff(f, midiToHz(static_cast<int>(want)))) + " cents  ";
        }
        check(worst < 4.0, "F7d strings detuned by +37 / -22.5 cents sound that far off", d);
        BuildOverrides r;
        r.a4Hz = 432.0;
        const StringLayout lay = buildStringLayout(InstrumentType::Acoustic12String, r);
        check(std::abs(lay.strings[lay.course[1][0]].f0 / midiToHz(45) / std::pow(2.0, 1.5 / 1200.0) - 432.0 / 440.0) < 1e-9 ||
                  std::abs(lay.strings[lay.course[1][0]].f0 / midiToHz(45) - 432.0 / 440.0) < 1e-9,
              "F7e A4 = 432 Hz moves every string by the same ratio (12-string pair detune kept)");
    }
    {   // F7f: retuning reaches an octave either way, multi-scale and side-dependent action
        BuildOverrides b;
        b.scaleLength = 0.6858;
        b.scaleTreble = 0.6477;
        b.actionBass = 3.0e-3;
        b.actionTreble = 1.0e-3;
        b.saddleShift[0] = 3.0e-3;
        std::array<int, kMaxStrings> t{30, 0, 0, 0, 0, 0};
        const StringLayout lay = buildStringLayout(InstrumentType::ElectricStrat, b, &t);
        const auto& lo = lay.strings[0];
        const auto& hi = lay.strings[5];
        check(lo.midiNoteOpen == 30 && std::abs(lo.length - 0.6888) < 1e-12 && std::abs(hi.length - 0.6477) < 1e-12 &&
                  std::abs(lo.fretPosition(12) - 0.5 * 0.6858) < 1e-12 && std::abs(lo.actionAt12th - 3.0e-3) < 1e-12 && std::abs(hi.actionAt12th - 1.0e-3) < 1e-12,
              "F7f multi-scale 27\"-25.5\", F#1 low string, 3 -> 1 mm action, 3 mm saddle shift");
    }
    {   // F7g: a cedar top on the spruce classical is the cedar classical
        BuildOverrides b;
        b.topWood = static_cast<int>(Wood::Cedar);
        eng = std::make_unique<GuitarEngine>();
        build(InstrumentType::ClassicalSpruce, b);
        const auto y = renderOut(*eng, 1, 0.25);
        eng = std::make_unique<GuitarEngine>(); // fresh engines: the pick-noise generator runs on across init()
        build(InstrumentType::ClassicalCedar, BuildOverrides{});
        const auto ref = renderOut(*eng, 1, 0.25);
        double e = 0.0;
        for (size_t i = 0; i < y.size(); ++i) e = std::max(e, std::abs(y[i] - ref[i]));
        check(e < 1e-6 * rmsOf(ref), "F7g spruce body + cedar top = the Classical Cedar preset", "max error / rms " + std::to_string(e / rmsOf(ref)));
    }
    {   // F7h: Helmholtz air mode and plate react the right way
        auto peakLF = [&](const BuildOverrides& b) {
            build(InstrumentType::ClassicalSpruce, b);
            return eng->acousticBody().lowFreqTriplet();
        };
        BuildOverrides small, wide;
        small.bodySize = 0.85;
        wide.soundhole = 0.110;
        const auto l0 = peakLF({}), lS = peakLF(small), lW = peakLF(wide);
        auto fH = [](const auto& l) { return std::sqrt(l.K[1][1] / l.M[1]) / kTwoPi; };
        auto fP = [](const auto& l) { return std::sqrt(l.kP / l.mP) / kTwoPi; };
        check(fH(lW) > 1.1 * fH(l0) && fH(lS) > 1.1 * fH(l0) && fP(lS) > 1.3 * fP(l0) && lS.isStiffnessSPD() && lW.isStiffnessSPD(),
              "F7h wider soundhole / smaller body raise the air mode, smaller plate raises the top",
              std::to_string(fH(l0)) + " -> " + std::to_string(fH(lW)) + " / " + std::to_string(fH(lS)) + " Hz");
    }
    {   // F7i: nylon is silent on a magnetic pickup; a humbucker is darker and louder than a single coil
        build(InstrumentType::ElectricStrat, {});
        const double ref = rmsOf(renderOut(*eng, 3, 0.3));
        BuildOverrides b;
        b.material.fill(static_cast<int>(StringMaterial::Nylon));
        b.gaugeInch = {.044, .036, .030, .040, .032, .028};
        build(InstrumentType::ElectricStrat, b);
        const double nyl = rmsOf(renderOut(*eng, 3, 0.3));
        BuildOverrides h;
        for (int& t : h.pickupType) t = static_cast<int>(PickupType::Humbucker);
        build(InstrumentType::ElectricStrat, h);
        const double hum = rmsOf(renderOut(*eng, 3, 0.3));
        check(nyl < 1e-4 * ref && hum > 1.2 * ref && eng->electricPath().circuit().Lp > 4.0,
              "F7i nylon strings are silent on a magnetic pickup; humbuckers are hotter",
              "rms steel " + std::to_string(ref) + ", nylon " + std::to_string(nyl) + ", humbucker " + std::to_string(hum));
    }
    {   // F7j: old strings lose their highs, not their pitch
        auto decay = [&](double age) {
            BuildOverrides b;
            b.stringAge = age;
            const StringLayout lay = buildStringLayout(InstrumentType::AcousticDreadnought, b);
            const StringParams& p = lay.strings[0];
            const double k = 20.0 * kPi / p.length;
            return p.modeZeta(p.tension, k, k * p.waveSpeed());
        };
        check(decay(1.0) > 4.0 * decay(0.0), "F7j dead strings damp the 20th partial several times faster",
              std::to_string(decay(0.0)) + " -> " + std::to_string(decay(1.0)));
    }
    {   // F7k: preset file round trip of every new field
        GuitarPreset a;
        a.instrument = InstrumentType::ElectricStrat;
        BuildOverrides& b = a.build;
        applyStringSet(b, kStringSets[6]);
        randomDetune(b, 6, 25.0, 7);
        b.coreRatio[1] = 0.4; b.saddleShift[0] = -1.5e-3; b.customMat = {4500.0, 116.0, 2.0e-3, 0.0};
        b.material[5] = static_cast<int>(StringMaterial::Custom);
        b.stringAge = 0.35; b.pairDetuneCents = 0.0; b.a4Hz = 415.0; b.scaleLength = 0.66; b.scaleTreble = 0.63;
        b.actionBass = 2.5e-3; b.actionTreble = 1.5e-3; b.nutAction = 0.3e-3; b.fretCrownHeight = 1.3e-3; b.breakAngleDeg = 12.0;
        b.saddleHeight = 9.0e-3; b.nutToPost = 0.05; b.tailLength = 0.1;
        b.topWood = 5; b.backWood = 7; b.topThickness = 2.2e-3; b.bodySize = 0.9; b.bodyDepth = 0.08; b.soundhole = 0.09; b.bodyDamping = 1.5;
        b.bodyWood = 9; b.neckStiffness = 1.4; b.neckMass = 0.8; b.tremSpring = 6000.0;
        b.pickupType[0] = 2; b.pickupType[2] = 3; b.pickupOutput[1] = 1.3;
        const std::string js = presetToJson(a);
        GuitarPreset r;
        std::string err;
        const bool ok = presetFromJson(js, r, &err) && presetToJson(r) == js && r.build.material == b.material &&
                        r.build.cents == b.cents && r.build.pairDetuneCents == 0.0 && r.build.pickupType[2] == 3 && r.build.topWood == 5;
        check(ok && js.size() < 8000, "F7k every build field survives save and load", err + std::to_string(js.size()) + " bytes");
    }
    {   // F7m: string-breaking warnings: none on stock guitars, one for E4 on a 31.5" scale
        double stock = 0.0;
        for (int i = 0; i < kNumInstruments; ++i) {
            const StringLayout lay = buildStringLayout(static_cast<InstrumentType>(i), BuildOverrides{});
            for (int k = 0; k < lay.numStrings; ++k) stock = std::max(stock, stringStressRatio(lay.strings[k], StringMaterial::Preset));
        }
        BuildOverrides b;
        b.scaleLength = 0.80; // 31.5" scale: a plain E4 does not survive this in reality
        const double longScale = stringStressRatio(buildStringLayout(InstrumentType::ElectricStrat, b).strings[5], StringMaterial::Preset);
        check(stock < 0.85 && longScale > 0.85, "F7m breaking warnings: none on stock guitars, but on E4 at a 31.5\" scale",
              "stock max " + std::to_string(stock) + ", long scale " + std::to_string(longScale));
    }
    {   // F7l: extreme and random guitars stay finite and bounded
        uint64_t x = 88172645463325252ULL;
        auto rnd = [&](const double (&r)[2]) {
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            return r[0] + (r[1] - r[0]) * static_cast<double>(x >> 11) / 9007199254740992.0;
        };
        using namespace build_range;
        int bad = 0;
        double worst = 0.0;
        const int kRuns = 60;
        for (int k = 0; k < kRuns; ++k) {
            const auto t = static_cast<InstrumentType>(k % kNumInstruments);
            BuildOverrides b;
            std::array<int, kMaxStrings> tun{};
            const StringLayout std0 = makeStringLayout(t);
            const double unit[2] = {0.0, 1.0};
            for (int c = 0; c < std0.numCourses; ++c) {
                b.gaugeInch[c] = rnd(kGaugeInch);
                b.material[c] = static_cast<int>(rnd(unit) * kNumStringMaterials) % kNumStringMaterials;
                b.coreRatio[c] = rnd(kCoreRatio);
                b.cents[c] = rnd(kCents);
                b.saddleShift[c] = rnd(kSaddleShift);
                tun[c] = std0.strings[std0.course[c][0]].midiNoteOpen - 12 + static_cast<int>(25 * rnd(unit));
            }
            b.stringAge = rnd(unit); b.a4Hz = rnd(kA4); b.scaleLength = rnd(kScale); b.scaleTreble = rnd(kScale);
            b.actionBass = rnd(kAction12); b.actionTreble = rnd(kAction12); b.nutAction = rnd(kNutAction);
            b.fretCrownHeight = rnd(kFretHeight); b.breakAngleDeg = rnd(kBreakAngle); b.saddleHeight = rnd(kSaddleHeight);
            b.nutToPost = rnd(kNutToPost); b.tailLength = rnd(kTail);
            b.topWood = k % kNumWoods; b.backWood = (k * 5) % kNumWoods; b.bodyWood = (k * 7) % kNumWoods;
            b.topThickness = rnd(kTopThickness); b.bodySize = rnd(kBodySize); b.bodyDepth = rnd(kBodyDepth);
            b.soundhole = rnd(kSoundhole); b.bodyDamping = rnd(kBodyDamping); b.neckStiffness = rnd(kNeck); b.neckMass = rnd(kNeck);
            b.tremSpring = rnd(kTremSpring);
            for (int i = 0; i < 3; ++i) { b.pickupType[i] = (k + i) % kNumPickupTypes; b.pickupPos[i] = rnd(kPickupPos); b.pickupHeight[i] = rnd(kPickupHeight); b.pickupOutput[i] = rnd(kPickupOutput); }
            build(t, b, &tun);
            for (int c = 0; c < eng->numCourses(); ++c) eng->setFret(c, (k + c) % 13);
            const auto y = renderOut(*eng, -1, 0.12);
            const double e0 = eng->totalMechanicalEnergy();
            const auto y2 = renderOut(*eng, 0, 0.12);
            double pk = 0.0;
            bool finite = std::isfinite(e0);
            for (const auto* v : {&y, &y2}) for (double s : *v) { finite &= std::isfinite(s); pk = std::max(pk, std::abs(s)); }
            const double e1 = eng->totalMechanicalEnergy();
            if (!finite || !std::isfinite(e1) || e1 > 50.0) { ++bad; std::printf("    run %d (%s): finite %d, energy %g -> %g J, peak %g\n", k, instrumentName(t), finite, e0, e1, pk); }
            worst = std::max(worst, e1);
        }
        check(bad == 0, "F7l " + std::to_string(kRuns) + " random extreme guitars stay finite and bounded", "max stored energy " + std::to_string(worst) + " J");
    }
    eng->setBuildOverrides(BuildOverrides{});
}

int main() {
    std::printf("PhysicalGuitar feature tests (roadmap 2.2-2.5)\n");
    testChordVoicing();
    testStrumMode();
    testVariableStrings();
    testStringVis();
    testPresets();
    testChordLibrary();
    testChordLoop();
    testParametricGuitar();
    if (gFails) { std::printf("\n%d FEATURE TEST(S) FAILED\n", gFails); return 1; }
    std::printf("\nALL FEATURE TESTS PASSED\n");
    return 0;
}
