// Expressive-technique verification suite (docs/expressive_techniques_research.md Sec. 8).
// Every check measures the simulated sound or energy; reference pitches are the model's own
// fretted pitches (setFret + pluck on the same solver), not 12-TET, because the stiff fret
// constraint makes the model's fretted notes 1-4 cents sharp of equal temperament.

#include "core/guitar_engine.h"
#include "core/modal_sav_string.h"
#include "core/performance_layer.h"
#include "test_util.h"

#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace pg;
using namespace pgtest;

namespace {

constexpr double kHostFs = 48000.0;
constexpr double kFs = 2.0 * kHostFs;

ModalSavString::Config pitchConfig() {
    ModalSavString::Config c;
    c.enableNonlinearity = false; // amplitude-dependent pitch glide would blur cent-level checks
    c.enableBarriers = true;      // hammer-ons seat on the fret crowns
    return c;
}

// Run a standalone (rigid bridge) string for n steps, recording the vertical bridge force
std::vector<double> run(ModalSavString& s, int n, const std::function<void(int)>& perStep = {}) {
    std::vector<double> out(n);
    for (int i = 0; i < n; ++i) {
        if (perStep) perStep(i);
        s.step();
        out[i] = s.rigidBridgeForce(0);
    }
    return out;
}

std::vector<double> slice(const std::vector<double>& x, double t0, double t1, double fs = kFs) {
    const size_t a = static_cast<size_t>(t0 * fs), b = std::min(x.size(), static_cast<size_t>(t1 * fs));
    return std::vector<double>(x.begin() + a, x.begin() + b);
}

bool allFinite(const std::vector<double>& x) {
    for (double v : x) if (!std::isfinite(v)) return false;
    return true;
}

// Model's own fretted pitch: setFret, let the finger settle, pluck softly, measure
double frettedPitch(const StringParams& sp, int fret, const ModalSavString::Config& cfg) {
    ModalSavString m;
    m.init(sp, kFs, cfg);
    m.setFret(fret, 1.0);
    run(m, 4000);
    m.triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.3, 0.85, true));
    const auto sig = run(m, 131072);
    const double guess = sp.f0 * std::exp2(fret / 12.0);
    return findPeakHz(sig, kFs, guess, 0.04 * guess);
}

} // namespace

int main() {
    std::cout << "=== PhysicalGuitar Expressive-Technique Verification Suite ===\n";
    const auto elec = makeElectricSteelSet();
    const auto nylon = makeClassicalNylonSet();
    bool ok = true;
    auto t0 = std::chrono::steady_clock::now();

    // ======================================================================================
    // T1: Natural-harmonic selectivity (Sec. 4.2-4.3)
    //   Compared with a plain pluck at the same position, the touch must suppress the
    //   fundamental relative to partial q (measured after the finger has lifted), and partial q
    //   must sound at the open string's own q-th partial frequency.
    // ======================================================================================
    std::cout << "\n[T1] Natural harmonic selectivity (E2 .046w, q = 2, 3, 4)\n";
    {
        const auto& e2 = elec[0];
        ModalSavString::Config cfg = pitchConfig();
        for (int q : {2, 3, 4}) {
            const double xp = (1.0 - 0.5 / q);
            auto measure = [&](bool harmonic, double& fq, double& selDb) {
                ModalSavString m;
                m.init(e2, kFs, cfg);
                if (harmonic) m.articulation().playHarmonic(HarmonicType::Natural, q, 0.7, PluckStyle::MediumPick);
                else m.triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.7, xp, true));
                const auto sig = run(m, static_cast<int>(1.4 * kFs));
                const auto w = slice(sig, 0.25, 1.4); // the touch has lifted by 0.25 s
                const double f1 = findPeakHz(w, kFs, e2.f0, 3.0);
                fq = findPeakHz(w, kFs, q * e2.f0, 8.0);
                selDb = 20.0 * std::log10(magAtHz(w, kFs, fq) / std::max(1e-30, magAtHz(w, kFs, f1)));
                return allFinite(sig);
            };
            double fqH = 0, selH = 0, fqR = 0, selR = 0;
            const bool fin = measure(true, fqH, selH) && measure(false, fqR, selR);
            ok &= check("q=" + std::to_string(q) + ": partial q over f0 gains > 20 dB vs a plain pluck, pitch = open partial q (+-0.5 c)",
                        fin && (selH - selR) > 20.0 && std::abs(cents(fqH, fqR)) < 0.5,
                        "harmonic " + fmt(selH, 1) + " dB, plain " + fmt(selR, 1) + " dB (gain " + fmt(selH - selR, 1) +
                            " dB); partial q " + fmt(fqH, 3) + " Hz vs " + fmt(fqR, 3) + " Hz (" + fmt(cents(fqH, fqR), 3) + " c)");
        }

        // Rank-2 finger width: a wide pad damps the nodal partial 5 of a q=5 touch much more than
        // a narrow one, while the q=2 partial at the mid-string node barely notices the width.
        auto nodalLevel = [&](int q, double halfWidth) {
            ModalSavString m;
            m.init(e2, kFs, cfg);
            auto& a = m.articulation();
            a.touchHarmonic(e2.length / q, halfWidth, 2.0, 100.0, 0.0, 0.15, 0.02);
            a.triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.7, 1.0 - 0.5 / q, true));
            const auto sig = run(m, static_cast<int>(0.6 * kFs));
            const auto w = slice(sig, 0.2, 0.6);
            return magAtHz(w, kFs, findPeakHz(w, kFs, q * e2.f0, 8.0));
        };
        const double d5 = 20.0 * std::log10(nodalLevel(5, 12e-3) / nodalLevel(5, 2e-3));
        const double d2 = 20.0 * std::log10(nodalLevel(2, 12e-3) / nodalLevel(2, 2e-3));
        ok &= check("Finger width 2 -> 12 mm: q=5 nodal partial loses > 3 dB more than q=2",
                    (d2 - d5) > 3.0 && std::abs(d2) < 3.0,
                    "q=5 change " + fmt(d5, 2) + " dB, q=2 change " + fmt(d2, 2) + " dB");
    }

    // ======================================================================================
    // T2: Hammer-on from nowhere, hammer-on from a fretted note, pull-off (Sec. 2)
    // ======================================================================================
    std::cout << "\n[T2] Hammer-on / pull-off pitch and energy (G3 .017p)\n";
    {
        const auto& g3 = elec[3];
        const auto cfg = pitchConfig();
        const double ref7 = frettedPitch(g3, 7, cfg);
        const double ref4 = frettedPitch(g3, 4, cfg);

        // (a) from silence
        {
            ModalSavString m;
            m.init(g3, kFs, cfg);
            m.articulation().hammerOn(7, 0.8);
            std::vector<double> energy;
            const auto sig = run(m, static_cast<int>(1.5 * kFs), [&](int i) {
                if (i % 96 == 0) energy.push_back(m.computeDiscreteEnergy());
            });
            const auto w = slice(sig, 0.1, 1.5);
            double rms = 0.0;
            for (double v : w) rms += v * v;
            rms = std::sqrt(rms / w.size());
            const double f = findPeakHz(w, kFs, ref7, 0.03 * ref7);
            // After the finger seats (50 ms) the damped string must only decay. The string energy
            // excludes the fret/pad spring energy, so it exchanges a little with them every cycle:
            // compare 50 ms window averages, which must fall monotonically.
            double prevAvg = 1e300, maxRatio = 0.0;
            for (size_t k = 50; k + 50 <= energy.size(); k += 50) {
                double avg = 0.0;
                for (size_t j = k; j < k + 50; ++j) avg += energy[j];
                avg /= 50.0;
                if (prevAvg < 1e300) maxRatio = std::max(maxRatio, avg / prevAvg);
                prevAvg = avg;
            }
            ok &= check("Hammer-on to fret 7 from silence sounds at the model's fret-7 pitch (+-1 c), energy decays after seating",
                        allFinite(sig) && rms > 1e-3 && std::abs(cents(f, ref7)) < 1.0 && maxRatio < 1.0 &&
                            m.articulation().speakingFret() == 7,
                        "rms " + fmtSci(rms) + " N, " + fmt(f, 3) + " Hz vs " + fmt(ref7, 3) + " Hz (" +
                            fmt(cents(f, ref7), 3) + " c), max 50 ms window energy ratio " + fmt(maxRatio, 4));
        }
        // (b) pull-off 7 -> 4 from a decaying note
        {
            ModalSavString m;
            m.init(g3, kFs, cfg);
            m.setFret(7, 1.0);
            run(m, 4000);
            m.triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.6, 0.85, true));
            run(m, static_cast<int>(0.6 * kFs));
            const double eBefore = m.computeDiscreteEnergy();
            m.articulation().pullOff(4, 0.8);
            double ePeak = 0.0;
            const auto sig = run(m, static_cast<int>(1.4 * kFs), [&](int i) {
                if (i < static_cast<int>(0.05 * kFs)) ePeak = std::max(ePeak, m.computeDiscreteEnergy());
            });
            const auto w = slice(sig, 0.1, 1.4);
            const double f = findPeakHz(w, kFs, ref4, 0.03 * ref4);
            ok &= check("Pull-off 7 -> 4 re-excites the string (energy up) and lands on the fret-4 pitch (+-1 c)",
                        allFinite(sig) && ePeak > 1.5 * eBefore && std::abs(cents(f, ref4)) < 1.0 &&
                            m.articulation().speakingFret() == 4,
                        "E before " + fmtSci(eBefore) + " J, peak after " + fmtSci(ePeak) + " J; " + fmt(f, 3) +
                            " Hz vs " + fmt(ref4, 3) + " Hz (" + fmt(cents(f, ref4), 3) + " c)");
        }
        // (c) legato hammer-on 5 -> 7 on a ringing note
        {
            ModalSavString m;
            m.init(g3, kFs, cfg);
            m.setFret(5, 1.0);
            run(m, 4000);
            m.triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.6, 0.85, true));
            run(m, static_cast<int>(0.3 * kFs));
            m.articulation().hammerOn(7, 0.7);
            const auto sig = run(m, static_cast<int>(1.4 * kFs));
            const double f = findPeakHz(slice(sig, 0.1, 1.4), kFs, ref7, 0.03 * ref7);
            ok &= check("Hammer-on 5 -> 7 on a ringing note lands on the fret-7 pitch (+-1 c)",
                        allFinite(sig) && std::abs(cents(f, ref7)) < 1.0,
                        fmt(f, 3) + " Hz vs " + fmt(ref7, 3) + " Hz (" + fmt(cents(f, ref7), 3) + " c)");
        }
    }

    // ======================================================================================
    // T3: Bend + vibrato: no damping-cache refresh, bounded energy, exact return (Sec. 3.3)
    // ======================================================================================
    std::cout << "\n[T3] Bends with 6 Hz vibrato (B3 .013p, fret 7)\n";
    {
        // The stiffness follows the tension every control tick; the damping matrix (and with it
        // the cached Woodbury responses) is refreshed lazily, only once the tension has drifted
        // >= 1.5 semitones from the value it was computed at. So a +1 semitone bend with vibrato
        // never refreshes it, and a +2 semitone round trip refreshes it at most twice.
        const auto& b3 = elec[4];
        const auto cfg = pitchConfig();
        const double ref = frettedPitch(b3, 7, cfg);
        for (double depth : {1.0, 2.0}) {
            ModalSavString m;
            m.init(b3, kFs, cfg);
            m.setFret(7, 1.0);
            run(m, 4000);
            m.triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.6, 0.85, true));
            run(m, static_cast<int>(0.05 * kFs));
            const int dv0 = m.dampingVersion();
            const double e0 = m.computeDiscreteEnergy();
            double eMaxRatio = 0.0;
            int tensionUpdates = 0;
            double lastT = m.effectiveTension();
            auto& a = m.articulation();
            const double vib = (depth == 1.0) ? 0.4 : 0.5;
            // 0..0.3 s: bend up, 0.3..1.3 s: hold + vibrato, 1.3..1.6 s: release, then measure
            const auto gest = run(m, static_cast<int>(1.7 * kFs), [&](int i) {
                const double t = i / kFs;
                if (t < 0.3) a.setBendSemitones(depth * 0.5 * (1.0 - std::cos(kPi * t / 0.3)));
                else if (t < 1.3) { a.setBendSemitones(depth); if (i == static_cast<int>(0.3 * kFs)) a.setVibrato(vib, 6.0); }
                else if (t < 1.6) {
                    if (i == static_cast<int>(1.3 * kFs)) a.setVibrato(0.0, 6.0);
                    a.setBendSemitones(depth * 0.5 * (1.0 + std::cos(kPi * (t - 1.3) / 0.3)));
                } else a.setBendSemitones(0.0);
                if (m.effectiveTension() != lastT) { ++tensionUpdates; lastT = m.effectiveTension(); }
                if ((i & 63) == 0) eMaxRatio = std::max(eMaxRatio, m.computeDiscreteEnergy() / e0);
            });
            const auto tail = run(m, static_cast<int>(1.4 * kFs));
            const double f = findPeakHz(tail, kFs, ref, 0.03 * ref);
            const int refreshes = m.dampingVersion() - dv0;
            const int allowed = (depth == 1.0) ? 0 : 2;
            ok &= check("+" + fmt(depth, 0) + " st bend + vibrato: damping refreshes <= " + std::to_string(allowed) +
                            " over " + std::to_string(tensionUpdates) + " tension updates, E < 1.3 E0, released pitch = fret 7 (+-0.5 c)",
                        allFinite(gest) && allFinite(tail) && refreshes <= allowed && tensionUpdates > 1000 &&
                            eMaxRatio < 1.3 && std::abs(cents(f, ref)) < 0.5,
                        std::to_string(refreshes) + " refreshes, max E/E0 " + fmt(eMaxRatio, 3) + ", " + fmt(f, 3) +
                            " Hz vs " + fmt(ref, 3) + " Hz (" + fmt(cents(f, ref), 3) + " c)");
        }
    }

    // ======================================================================================
    // T4: Floating tremolo cross-string droop (Sec. 3.5): bend B3 +2 st, open E2 drops 25-45 c
    // ======================================================================================
    std::cout << "\n[T4] Floating tremolo: unison-bend droop of the open low E\n";
    {
        auto e2Pitch = [&](TremoloType tt, bool bend) {
            auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
            eng.init(InstrumentType::ElectricStrat, kHostFs, StringSolverType::ModalSav);
            eng.setTremoloType(tt);
            eng.setFret(4, 7, 1.0);
            eng.pluckString(0, makePluckPreset(PluckStyle::MediumPick, 0.4, 0.85, true));
            const int n = static_cast<int>(2.2 * kHostFs);
            std::vector<double> sig(n);
            double l, r;
            for (int i = 0; i < n; ++i) {
                if (bend && i == static_cast<int>(0.05 * kHostFs)) eng.setBendSemitones(4, 2.0);
                eng.stepHostSample(l, r);
                sig[i] = eng.bridgeForce(0);
            }
            const auto w = slice(sig, 0.9, 2.2, kHostFs); // bridge settled (decay time ~0.15 s)
            return findPeakHz(w, kHostFs, 82.4, 6.0);
        };
        const double fFlat = e2Pitch(TremoloType::Floating, false);
        const double fFloat = e2Pitch(TremoloType::Floating, true);
        const double fHardRef = e2Pitch(TremoloType::Hardtail, false);
        const double fHard = e2Pitch(TremoloType::Hardtail, true);
        const double droop = cents(fFloat, fFlat), droopHard = cents(fHard, fHardRef);
        ok &= check("Floating: open E2 drops 25-45 c when B3 bends +2 st; Hardtail: < 0.5 c",
                    droop < -25.0 && droop > -45.0 && std::abs(droopHard) < 0.5,
                    "floating " + fmt(droop, 2) + " c, hardtail " + fmt(droopHard, 3) + " c");

        // Whammy dive ratios follow EA/(T0 L_tot): plain G3 dives faster in cents than plain E4
        auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
        eng.init(InstrumentType::ElectricStrat, kHostFs, StringSolverType::ModalSav);
        eng.setTremoloType(TremoloType::Floating);
        eng.setWhammy(1.0);
        double l, r;
        for (int i = 0; i < static_cast<int>(0.8 * kHostFs); ++i) eng.stepHostSample(l, r);
        auto stCents = [&](int s) { return 600.0 * std::log2(eng.modalString(s).effectiveTension() / eng.stringParams()[s].tension); };
        const double cE2 = stCents(0), cG3 = stCents(3), cE4 = stCents(5);
        ok &= check("Whammy dive of 1 st on E2: G3 dives > 2x as many cents as E4 (gauge-dependent detune)",
                    std::abs(cE2 + 100.0) < 15.0 && cG3 / cE4 > 2.0,
                    "E2 " + fmt(cE2, 1) + " c, G3 " + fmt(cG3, 1) + " c, E4 " + fmt(cE4, 1) + " c");
    }

    // ======================================================================================
    // T5: Fretboard-radius choke-out (Sec. 3.2 A): 7.25" rattles more than 16"
    // ======================================================================================
    std::cout << "\n[T5] Choke-out: high E fret 15, pre-bent +2.5 st then picked, 7.25\" vs 16\" radius\n";
    {
        // The radius lifts the crowns under the bent string by lam (1 - lam) d^2 / (2R): about
        // 0.07 mm at fret 16 on 7.25" vs 0.03 mm on 16". That only matters where the clearance is
        // already small, i.e. on a low-action neck ("blues fret sizzle" on vintage setups).
        auto contact = [&](double radius, double action12) {
            auto sp = elec[5];
            sp.actionAt12th = action12;
            sp.calibrate();
            ModalSavString m;
            m.init(sp, kFs);
            m.articulation().setFretboardRadius(radius);
            m.setFret(15, 1.0);
            m.articulation().setBendSemitones(2.5);
            run(m, static_cast<int>(0.1 * kFs));
            const double c0 = m.contactEnergy();
            m.triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.7, 0.85, true));
            const auto sig = run(m, static_cast<int>(0.5 * kFs));
            return allFinite(sig) ? m.contactEnergy() - c0 : -1.0;
        };
        const double c725 = contact(0.1842, 1.4e-3), c16 = contact(0.4064, 1.4e-3);
        const double d725 = contact(0.1842, 2.0e-3), d16 = contact(0.4064, 2.0e-3);
        ok &= check("Low action (1.4 mm at 12th): fret contact on 7.25\" > 2x that on 16\"",
                    c725 > 0.0 && c16 >= 0.0 && c725 > 2.0 * c16,
                    "7.25\": " + fmtSci(c725) + ", 16\": " + fmtSci(c16) + " (J x steps); stock 1.6 mm action: " +
                        fmtSci(d725) + " vs " + fmtSci(d16));
    }

    // ======================================================================================
    // T6: Slide stability and wound-string squeak pitch (Sec. 5)
    // ======================================================================================
    std::cout << "\n[T6] Slides and finger squeak\n";
    {
        // (a) 40 ms bottleneck glide fret 2 -> 14 (Sec. 8 #6) and a 250 ms fretted slide 2 -> 14
        //     (about 1.1 m/s, a fast real slide), both solvers. Shortening the speaking length an
        //     octave raises the energy up to 2x (adiabatic invariant E/omega), plus fret bumps.
        for (auto solver : {StringSolverType::ModalSav, StringSolverType::FdtdSav}) {
            for (bool bottleneck : {true, false}) {
                const double dur = bottleneck ? 0.040 : 0.250;
                auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
                eng.init(InstrumentType::ElectricStrat, kHostFs, solver);
                if (bottleneck) eng.setBottleneck(1, true, 2.0);
                else eng.setFret(1, 2, 1.0);
                double l, r;
                for (int i = 0; i < 400; ++i) eng.stepHostSample(l, r);
                eng.pluckString(1, makePluckPreset(PluckStyle::MediumPick, 0.8, 0.85, true));
                for (int i = 0; i < static_cast<int>(0.15 * kHostFs); ++i) eng.stepHostSample(l, r);
                const double e0 = eng.stringEnergy(1);
                if (bottleneck) eng.glideBottleneck(1, 14.0, dur);
                else eng.slideTo(1, 14, dur);
                double eMax = 0.0;
                bool fin = true;
                for (int i = 0; i < static_cast<int>(0.4 * kHostFs); ++i) {
                    eng.stepHostSample(l, r);
                    fin &= std::isfinite(l) && std::isfinite(r);
                    eMax = std::max(eMax, eng.stringEnergy(1));
                }
                const double fEnd = eng.art(1).speakingFret();
                ok &= check(std::string(solver == StringSolverType::ModalSav ? "Modal " : "FDTD ") +
                                (bottleneck ? "bottleneck" : "fretted") + " " + fmt(1e3 * dur, 0) + " ms slide 2 -> 14: finite, energy < 3 E0",
                            fin && eMax < 3.0 * e0 && (bottleneck || fEnd == 14),
                            "E0 " + fmtSci(e0) + " J, max " + fmtSci(eMax) + " J (x" + fmt(eMax / e0, 2) + ")");
            }
        }

        // (b) squeak: fretted slide on wound E2, friction-force spectrum peaks at |v_x| / p_w
        {
            const auto& e2 = elec[0];
            ModalSavString m;
            m.init(e2, kFs);
            auto& a = m.articulation();
            a.setSqueakLevel(1.0);
            m.setFret(1, 1.0);
            run(m, 4000);
            const double dur = 0.8;
            a.slideTo(12, dur);
            std::vector<double> force;
            const int n = static_cast<int>(dur * kFs);
            for (int i = 0; i < n; ++i) { m.step(); force.push_back(a.lastFrictionForce()); }
            // middle 20 % of a minimum-jerk path: speed 1.73-1.875 x the mean (30 s^2 (1-s)^2)
            const auto w = slice(force, 0.4 * dur, 0.6 * dur);
            const double dx = e2.padPosition(12) - e2.padPosition(1);
            double vMean = 0.0;
            for (int k = 0; k <= 100; ++k) { const double s = 0.4 + 0.2 * k / 100.0; vMean += 30.0 * s * s * (1 - s) * (1 - s); }
            vMean = vMean / 101.0 * dx / dur;
            const double fExp = vMean / e2.windingPitch;
            // smoothed spectrum peak over 0.4 .. 2.5 x expected
            size_t N = 0;
            const auto mag = magSpectrum(w, N);
            const double df = kFs / N;
            double best = 0.0, fPk = 0.0;
            for (size_t k = static_cast<size_t>(0.4 * fExp / df); k < static_cast<size_t>(2.5 * fExp / df); ++k) {
                double sm = 0.0;
                for (int j = -6; j <= 6; ++j) sm += mag[k + j];
                if (sm > best) { best = sm; fPk = k * df; }
            }
            ok &= check("Squeak spectrum peaks at v_x / p_w (+-15%)",
                        allFinite(force) && std::abs(fPk / fExp - 1.0) < 0.15,
                        "v_x " + fmt(vMean, 3) + " m/s, expected " + fmt(fExp, 0) + " Hz, peak " + fmt(fPk, 0) + " Hz");
        }
    }

    // ======================================================================================
    // T7: Slap and pop drive the string into the frets (Sec. 6.3)
    // ======================================================================================
    std::cout << "\n[T7] Slap / pop fret contact (E2 .046w, open)\n";
    {
        auto contactFor = [&](PluckStyle st) {
            ModalSavString m;
            m.init(elec[0], kFs);
            m.triggerPluck(makePluckPreset(st, 0.8, 0.76, true));
            const auto sig = run(m, static_cast<int>(0.5 * kFs));
            return allFinite(sig) ? m.contactEnergy() : -1.0;
        };
        const double cPick = contactFor(PluckStyle::MediumPick);
        const double cSlap = contactFor(PluckStyle::Slap);
        const double cPop = contactFor(PluckStyle::Pop);
        ok &= check("Slap and pop rattle the frets > 5x more than a pick at the same velocity",
                    cSlap > 5.0 * cPick && cPop > 5.0 * cPick && cSlap > 0.0,
                    "pick " + fmtSci(cPick) + ", slap " + fmtSci(cSlap) + ", pop " + fmtSci(cPop) + " (J x steps)");
    }

    // ======================================================================================
    // T7b: Slap / pop multi-fret strike window (roadmap 2.6)
    // ======================================================================================
    std::cout << "\n[T7b] Slap / pop strike window: several frets take the impact\n";
    {
        auto popcount = [](uint32_t v) { int n = 0; while (v) { n += v & 1u; v >>= 1; } return n; };
        for (int fret : {0, 5}) {
            for (PluckStyle st : {PluckStyle::Slap, PluckStyle::Pop}) {
                ModalSavString m;
                m.init(elec[0], kFs);
                if (fret > 0) { m.setFret(fret, 1.0); run(m, 4000); }
                const uint32_t before = m.contactFretMask();
                m.triggerPluck(makePluckPreset(st, 0.9, 0.76, true));
                const auto sig = run(m, static_cast<int>(0.3 * kFs));
                const uint32_t hit = m.contactFretMask() & ~before;
                const int n = popcount(hit);
                char mask[16];
                std::snprintf(mask, sizeof(mask), "%x", hit);
                ok &= check(std::string(st == PluckStyle::Slap ? "Slap" : "Pop") + " (fret " + std::to_string(fret) +
                                "): >= 2 distinct frets newly touched, no dropped ops, finite",
                            allFinite(sig) && n >= 2 && m.droppedOps() == 0,
                            std::to_string(n) + " frets (mask 0x" + mask + "), dropped ops " + std::to_string(m.droppedOps()));
            }
        }
    }

    // ======================================================================================
    // T12: Action setup scale (roadmap 2.6)
    // ======================================================================================
    std::cout << "\n[T12] Action / fret-buzz setup scale\n";
    {
        // (a) scale -> back to 1.0 restores the preset barrier exactly (never compounds)
        {
            auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
            eng.init(InstrumentType::ElectricStrat, kHostFs, StringSolverType::ModalSav);
            const auto ref = makeElectricSteelSet();
            eng.setActionScale(0.6, true);
            eng.setActionScale(1.7, true);
            eng.setActionScale(1.0, true);
            bool exact = true;
            for (int s = 0; s < kStdStrings; ++s) {
                for (const StringParams* p : {&eng.modalString(s).params(), &eng.fdtdString(s).params(),
                                              &eng.art(s).params()}) {
                    exact &= p->nutAction == ref[s].nutAction && p->actionAt12th == ref[s].actionAt12th;
                    for (int f = 1; f <= kNumFrets; ++f)
                        exact &= p->barrierHeight(ref[s].fretPosition(f)) == ref[s].barrierHeight(ref[s].fretPosition(f));
                }
            }
            ok &= check("x0.6 -> x1.7 -> x1.0 restores preset action and barrier exactly (modal, FDTD, articulation)",
                        exact, exact ? "bit-exact" : "mismatch");
        }

        // (b) static clearance: on the lowest action a fretted string's rest line stays above
        //     every crown beyond the speaking fret (all presets, strings, frets)
        {
            double worst = 1.0;
            std::string where;
            for (int inst = 0; inst <= 4; ++inst) {
                auto engHolder = std::make_unique<GuitarEngine>();
                GuitarEngine& eng = *engHolder;
                eng.init(static_cast<InstrumentType>(inst), kHostFs, StringSolverType::ModalSav);
                eng.setActionScale(GuitarEngine::kMinActionScale, true);
                for (int s = 0; s < kStdStrings; ++s) {
                    const StringParams& p = eng.art(s).params();
                    for (int f = 1; f < kNumFrets; ++f) {
                        const double xf = p.fretPosition(f), yf = p.barrierHeight(xf);
                        for (int k = f + 1; k <= kNumFrets; ++k) {
                            const double xk = p.fretPosition(k);
                            const double clear = yf * (p.length - xk) / (p.length - xf) - p.barrierHeight(xk);
                            if (clear < worst) {
                                worst = clear;
                                where = "inst " + std::to_string(inst) + " string " + std::to_string(s) +
                                        " fret " + std::to_string(f) + " over " + std::to_string(k);
                            }
                        }
                    }
                }
            }
            ok &= check("x0.5 action: fretted rest line clears every higher crown (5 presets x 6 strings x 21 frets)",
                        worst > 0.0, "min clearance " + fmt(1e6 * worst, 1) + " um (" + where + ")");
        }

        auto contactOf = [](const GuitarEngine& e, int s, StringSolverType solver) {
            return solver == StringSolverType::ModalSav ? e.modalString(s).contactEnergy()
                                                        : e.fdtdString(s).contactEnergy();
        };
        for (auto solver : {StringSolverType::ModalSav, StringSolverType::FdtdSav}) {
            const std::string sn = solver == StringSolverType::ModalSav ? "Modal" : "FDTD";

            // (c) same picks, lower action buzzes more. A single note's fret contact is chaotic,
            //     so sum over strings E2/G3/E4 x frets 5/12, after the press transient settles.
            {
                auto buzz = [&](double scale) {
                    double total = 0.0;
                    bool fin = true;
                    for (int str : {0, 3, 5}) {
                        for (int fret : {5, 12}) {
                            auto engHolder = std::make_unique<GuitarEngine>();
                            GuitarEngine& eng = *engHolder;
                            eng.init(InstrumentType::ElectricStrat, kHostFs, solver);
                            eng.setActionScale(scale, true);
                            eng.setFret(str, fret, 1.0);
                            double l, r;
                            for (int i = 0; i < static_cast<int>(0.25 * kHostFs); ++i) eng.stepHostSample(l, r);
                            const double c0 = contactOf(eng, str, solver);
                            eng.pluckString(str, makePluckPreset(PluckStyle::MediumPick, 0.8, 0.85, true));
                            for (int i = 0; i < static_cast<int>(0.4 * kHostFs); ++i) {
                                eng.stepHostSample(l, r);
                                fin &= std::isfinite(l) && std::isfinite(r);
                            }
                            total += contactOf(eng, str, solver) - c0;
                        }
                    }
                    return fin ? total : -1.0;
                };
                const double lo = buzz(0.5), mid = buzz(1.0), hi = buzz(2.0);
                ok &= check(sn + ": summed pick buzz x0.5 > x1.0 > x2.0 action, x0.5 > 2x x2.0",
                            hi >= 0.0 && lo > mid && mid > hi && lo > 2.0 * hi,
                            "x0.5 " + fmtSci(lo) + ", x1.0 " + fmtSci(mid) + ", x2.0 " + fmtSci(hi) + " (J x steps)");
            }

            // (d) changing the action mid-note glides. Raising the action pushes a fretted string
            //     further down (static strain energy), so the checks are: no runaway on a
            //     rattling note, and little ringing from the glide on a silent fretted string.
            {
                auto engHolder = std::make_unique<GuitarEngine>();
                GuitarEngine& eng = *engHolder;
                eng.init(InstrumentType::ElectricStrat, kHostFs, solver);
                eng.setActionScale(0.5, true);
                eng.setFret(0, 3, 1.0);
                double l, r;
                for (int i = 0; i < static_cast<int>(0.25 * kHostFs); ++i) eng.stepHostSample(l, r);
                eng.pluckString(0, makePluckPreset(PluckStyle::Slap, 0.9, 0.76, true));
                for (int i = 0; i < static_cast<int>(0.05 * kHostFs); ++i) eng.stepHostSample(l, r);
                const double eSlap = eng.stringEnergy(0);
                bool fin = true, reached = true;
                double eMax = 0.0;
                for (double sc : {2.0, 0.5, 1.3}) {
                    eng.setActionScale(sc);
                    for (int i = 0; i < static_cast<int>(1.6 * kHostFs); ++i) {
                        eng.stepHostSample(l, r);
                        fin &= std::isfinite(l) && std::isfinite(r);
                        eMax = std::max(eMax, eng.stringEnergy(0));
                    }
                    reached &= eng.actionScale() == sc;
                }
                ok &= check(sn + ": action glides x0.5 -> x2.0 -> x0.5 -> x1.3 under a slapped fret-3 note: finite, "
                                 "reaches each target, energy never above the slap's",
                            fin && reached && eMax < eSlap, "max " + fmtSci(eMax) + " J vs slap " + fmtSci(eSlap) + " J");

                // Glide-induced output alone: run the same fretted (unplucked) string with and
                // without the change, deterministic and identical up to it, and take the peak of
                // the difference, after the press transient has rung out (it would otherwise be
                // phase-shifted by the change and dominate the difference). 0 = glide, 1 = step.
                auto addedPeak = [&](int mode) {
                    auto h0 = std::make_unique<GuitarEngine>(), h1 = std::make_unique<GuitarEngine>();
                    for (auto* e : {h0.get(), h1.get()}) {
                        e->init(InstrumentType::ElectricStrat, kHostFs, solver);
                        e->setActionScale(0.5, true);
                        e->setFret(0, 3, 1.0);
                        double a, b;
                        for (int i = 0; i < static_cast<int>(4.0 * kHostFs); ++i) e->stepHostSample(a, b);
                    }
                    h1->setActionScale(2.0, mode == 1);
                    double pk = 0.0;
                    for (int i = 0; i < static_cast<int>(2.0 * kHostFs); ++i) {
                        double a0, b0, a1, b1;
                        h0->stepHostSample(a0, b0);
                        h1->stepHostSample(a1, b1);
                        pk = std::max(pk, std::abs(a1 - a0));
                    }
                    return pk;
                };
                auto softPick = [&] {
                    auto hold = std::make_unique<GuitarEngine>();
                    GuitarEngine& e = *hold;
                    e.init(InstrumentType::ElectricStrat, kHostFs, solver);
                    e.setFret(0, 3, 1.0);
                    double a, b, pk = 0.0;
                    for (int i = 0; i < static_cast<int>(0.5 * kHostFs); ++i) e.stepHostSample(a, b);
                    e.pluckString(0, makePluckPreset(PluckStyle::MediumPick, 0.3, 0.85, true));
                    for (int i = 0; i < static_cast<int>(kHostFs); ++i) { e.stepHostSample(a, b); pk = std::max(pk, std::abs(a)); }
                    return pk;
                };
                const double pGlide = addedPeak(0), pStep = addedPeak(1), pPick = softPick();
                ok &= check(sn + ": fretted string, x0.5 -> x2.0: glide adds < 0.25x a soft pick's peak and < 0.1x a step's",
                            pGlide < 0.25 * pPick && pGlide < 0.1 * pStep,
                            "glide " + fmtSci(pGlide) + " (" + fmt(20.0 * std::log10(pGlide / pPick), 1) +
                                " dB re soft pick), step " + fmtSci(pStep) + ", soft pick " + fmtSci(pPick));
            }
        }
    }

    // ======================================================================================
    // T8: Body tap excites the open strings through the joint bridge solve (Sec. 6.3)
    // ======================================================================================
    std::cout << "\n[T8] Body tap (golpe) sympathetic excitation\n";
    {
        auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
        eng.init(InstrumentType::ClassicalSpruce, kHostFs, StringSolverType::ModalSav);
        eng.bodyTap(BodyTapLocation::Golpe, 0.9);
        double l, r, peak = 0.0;
        bool fin = true;
        for (int i = 0; i < static_cast<int>(0.3 * kHostFs); ++i) {
            eng.stepHostSample(l, r);
            fin &= std::isfinite(l) && std::isfinite(r);
            peak = std::max(peak, std::abs(l));
        }
        double eStr = 0.0;
        for (int s = 0; s < kStdStrings; ++s) eStr += eng.stringEnergy(s);
        ok &= check("Golpe produces sound and leaves energy in all six (unplucked) strings",
                    fin && peak > 0.0 && eStr > 0.0,
                    "peak " + fmtSci(peak) + ", string energy " + fmtSci(eStr) + " J");
    }

    // ======================================================================================
    // T9: Performance layer (play modes, legato stack, harmonic mapping, MPE, palm, keyswitches)
    // ======================================================================================
    std::cout << "\n[T9] Performance layer\n";
    {
        auto runFor = [](GuitarEngine& eng, PerformanceLayer& perf, double sec, double* peak = nullptr) {
            double l, r;
            bool fin = true;
            for (int i = 0; i < static_cast<int>(sec * kHostFs); ++i) {
                perf.tick(eng);
                eng.stepHostSample(l, r);
                fin &= std::isfinite(l) && std::isfinite(r);
                if (peak) *peak = std::max(*peak, std::max(std::abs(l), std::abs(r)));
            }
            return fin;
        };

        // (a) Legato: an overlapping note on the same string becomes a hammer-on (no pick),
        //     releasing it pulls off back to the still-held note
        {
            auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
            eng.init(InstrumentType::ElectricStrat, kHostFs);
            PerformanceLayer perf;
            perf.init(kHostFs);
            perf.setPlayMode(PlayMode::Legato);
            const int s1 = perf.noteOn(eng, 62, 0.8);
            runFor(eng, perf, 0.2);
            const int f1 = eng.speakingFret(s1);
            const int s2 = perf.noteOn(eng, 64, 0.8);
            const bool hammer = eng.art(s2).hammerActive();
            runFor(eng, perf, 0.2);
            const int f2 = eng.speakingFret(s2);
            const int held2 = perf.heldCount(s2);
            perf.noteOff(eng, 64);
            runFor(eng, perf, 0.2);
            const int f3 = eng.speakingFret(s1);
            const int note3 = perf.stringNote(s1);
            perf.noteOff(eng, 62);
            ok &= check("Legato: D4 -> E4 hammers on the same string (+2 frets), release pulls off back to D4",
                        s1 >= 0 && s2 == s1 && hammer && f2 == f1 + 2 && held2 == 2 && f3 == f1 && note3 == 62 &&
                            perf.stringNote(s1) == -1,
                        "string " + std::to_string(s1) + "/" + std::to_string(s2) + ", frets " + std::to_string(f1) +
                            " -> " + std::to_string(f2) + " -> " + std::to_string(f3));
        }

        // (b) Harmonic note mapping: the MIDI note is the sounding pitch
        {
            auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
            eng.init(InstrumentType::AcousticDreadnought, kHostFs);
            PerformanceLayer perf;
            perf.init(kHostFs);
            perf.setPlayMode(PlayMode::NaturalHarmonic);
            const int sA = perf.noteOn(eng, 59, 0.7); // B3 = E2 + 19 (q = 3 on the low E)
            runFor(eng, perf, 0.01);
            const bool harmA = eng.art(0).harmonicActive();
            perf.setPlayMode(PlayMode::ArtificialHarmonic);
            perf.setHarmonicNumber(2);
            const int sB = perf.noteOn(eng, 81, 0.7); // A5: fretted A4 + 12
            const int fB = eng.speakingFret(sB);
            const int openB = eng.stringParams()[sB >= 0 ? sB : 0].midiNoteOpen;
            runFor(eng, perf, 0.01);
            const bool harmB = sB >= 0 && eng.art(sB).harmonicActive();
            ok &= check("Harmonic mapping: B3 -> natural q=3 on open E2; A5 -> artificial (fret + 12)",
                        sA == 0 && harmA && sB >= 0 && fB > 0 && openB + fB + 12 == 81 && harmB,
                        "natural on string " + std::to_string(sA) + "; artificial on string " + std::to_string(sB) +
                            " fret " + std::to_string(fB));
        }

        // (c) MPE: per-channel pitch bend bends only that note's string
        {
            auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
            eng.init(InstrumentType::ElectricStrat, kHostFs);
            PerformanceLayer perf;
            perf.init(kHostFs);
            perf.setPitchWheelMode(PitchWheelMode::Mpe);
            const int sa = perf.noteOn(eng, 60, 0.7, 2);
            const int sb = perf.noteOn(eng, 67, 0.7, 3);
            runFor(eng, perf, 0.05);
            const double ta0 = eng.modalString(sa).effectiveTension(), tb0 = eng.modalString(sb).effectiveTension();
            perf.setChannelBend(eng, 2, 1.0);
            runFor(eng, perf, 0.05);
            const double ca = 600.0 * std::log2(eng.modalString(sa).effectiveTension() / ta0);
            const double cb = 600.0 * std::log2(eng.modalString(sb).effectiveTension() / tb0);
            ok &= check("MPE: channel-2 bend of +1 st raises only its own string (+100 c), the channel-3 note is untouched",
                        sa >= 0 && sb >= 0 && sa != sb && std::abs(ca - 100.0) < 2.0 && std::abs(cb) < 0.01,
                        "ch2 string " + fmt(ca, 2) + " c, ch3 string " + fmt(cb, 3) + " c");
        }

        // (d) Note on/off never overwrite the user's palm mute; release uses the left hand
        {
            auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
            eng.init(InstrumentType::ElectricStrat, kHostFs);
            PerformanceLayer perf;
            perf.init(kHostFs);
            perf.setPalmMute(eng, 0.6);
            const int s = perf.noteOn(eng, 52, 0.7);
            runFor(eng, perf, 0.05);
            const double palmOn = eng.art(s).palmMuteLevel(), lhOn = eng.art(s).leftHandMuteTarget();
            perf.noteOff(eng, 52);
            const double palmOff = eng.art(s).palmMuteLevel(), lhOff = eng.art(s).leftHandMuteTarget();
            ok &= check("Palm mute 0.6 survives note-on and note-off; release damps with the left hand",
                        palmOn == 0.6 && palmOff == 0.6 && lhOn == 0.0 && lhOff > 0.0,
                        "palm " + fmt(palmOn, 2) + " / " + fmt(palmOff, 2) + ", left hand " + fmt(lhOn, 2) + " / " + fmt(lhOff, 2));
        }

        // (e) Keyswitches C0..B0 select the mode and are consumed; tapping starts from silence
        {
            auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
            eng.init(InstrumentType::ElectricStrat, kHostFs);
            PerformanceLayer perf;
            perf.init(kHostFs);
            const int ks = perf.noteOn(eng, kKeyswitchLow + static_cast<int>(PlayMode::Tapping), 0.8);
            const PlayMode m = perf.playMode();
            const int s = perf.noteOn(eng, 76, 0.9);
            const bool tapped = s >= 0 && eng.art(s).hammerActive();
            ok &= check("Keyswitch D0 selects Tapping (note consumed); E5 is tapped from silence",
                        ks == -1 && m == PlayMode::Tapping && tapped,
                        std::string("mode ") + playModeName(m) + ", tapped string " + std::to_string(s));
        }

        // (f) Stress: every play mode in turn with chords, wheel and mod wheel, both body paths
        for (auto inst : {InstrumentType::ClassicalSpruce, InstrumentType::ElectricStrat}) {
            auto engHolder = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engHolder;
            eng.init(inst, kHostFs);
            eng.setTremoloType(TremoloType::Floating);
            PerformanceLayer perf;
            perf.init(kHostFs);
            perf.setPitchWheelMode(PitchWheelMode::Whammy);
            perf.setVibratoAmount(eng, 0.5);
            double peak = 0.0;
            bool fin = true;
            for (int m = 0; m < kNumPlayModes; ++m) {
                perf.setPlayMode(static_cast<PlayMode>(m));
                const int notes[4] = {52, 55, 59, 64};
                for (int k = 0; k < 4; ++k) {
                    perf.noteOn(eng, notes[k], 0.8, 0);
                    fin &= runFor(eng, perf, 0.06, &peak);
                }
                perf.setPitchWheel(eng, -1.0);
                fin &= runFor(eng, perf, 0.05, &peak);
                perf.setPitchWheel(eng, 0.0);
                for (int k = 3; k >= 0; --k) { perf.noteOff(eng, notes[k]); fin &= runFor(eng, perf, 0.02, &peak); }
            }
            ok &= check(std::string(eng.isElectric() ? "Electric" : "Classical") + ": all 12 play modes in sequence stay finite and bounded",
                        fin && peak > 0.0 && peak < 1e5, "peak " + fmtSci(peak));
        }
    }

    // ======================================================================================
    // T10: Electric output under a bend / transverse vibrato: slight pole-piece level dip only
    //      (research doc Sec. 3.4 B: "slight level dip" for a 4-6 mm offset at the neck pickup)
    // ======================================================================================
    std::cout << "\n[T10] Pickup level under bends and transverse vibrato (Strat, B3 fret 10)\n";
    {
        // 25 ms-window RMS envelope (dB) of the engine output for one plucked note.
        // The bend check runs with a rigid neck: A4 sits next to the measured ~415 Hz neck mode, so
        // unbent it dies up to ~2 dB/s faster than bent, which is decay (test_physics 20B), not pickup level.
        auto envelope = [](ElectricPath::PickupSelector sel, double bendSt, double vibSt, bool neck = true) {
            auto h = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *h;
            eng.init(InstrumentType::ElectricStrat, kHostFs, StringSolverType::ModalSav);
            eng.setNeckDeadSpotsEnabled(neck);
            eng.setPickupSelector(sel);
            eng.setFret(4, 10, 1.0);
            const int win = static_cast<int>(0.025 * kHostFs);
            std::vector<double> env;
            double acc = 0.0, l, r;
            for (int i = 0; i < static_cast<int>(1.6 * kHostFs); ++i) {
                const double t = i / kHostFs;
                if (i == 480) eng.pluckString(4, makePluckPreset(PluckStyle::StiffPick, 0.9, 0.86, true));
                if (bendSt > 0.0 && t >= 0.3) {
                    const double u = std::min(1.0, (t - 0.3) / 0.3);
                    eng.setBendSemitones(4, bendSt * 0.5 * (1.0 - std::cos(kPi * u)));
                }
                if (vibSt > 0.0 && i == static_cast<int>(0.3 * kHostFs)) eng.setVibrato(4, vibSt, 5.5, VibratoMode::Transverse);
                eng.stepHostSample(l, r);
                acc += l * l;
                if ((i + 1) % win == 0) { env.push_back(10.0 * std::log10(acc / win + 1e-30)); acc = 0.0; }
            }
            return env;
        };
        // mean level (dB) over 0.8..1.5 s, i.e. after the bend has settled
        auto meanDb = [](const std::vector<double>& e) {
            double m = 0.0; int n = 0;
            for (size_t k = 32; k < 60 && k < e.size(); ++k) { m += e[k]; ++n; }
            return m / std::max(1, n);
        };
        struct Pu { ElectricPath::PickupSelector sel; const char* name; };
        const Pu pus[3] = {{ElectricPath::PickupSelector::Neck, "neck"},
                           {ElectricPath::PickupSelector::Middle, "middle"},
                           {ElectricPath::PickupSelector::Bridge, "bridge"}};
        std::string detail;
        bool inBand = true;
        for (const auto& pu : pus) {
            const double ref = meanDb(envelope(pu.sel, 0.0, 0.0, false));
            for (double st : {1.0, 2.0}) {
                const double d = meanDb(envelope(pu.sel, st, 0.0, false)) - ref;
                inBand &= (d > -6.5 && d < 2.0);
                detail += std::string(pu.name) + " +" + fmt(st, 0) + " st " + fmt(d, 2) + " dB; ";
            }
        }
        ok &= check("Bent note level vs unbent within (-6.5, +2) dB at neck/middle/bridge", inBand, detail);

        // Full transverse vibrato (0.5 st, the CC1 maximum): level ripple relative to the
        // unmodulated note, peak-to-peak over 0.5..1.5 s
        double worst = 0.0;
        std::string vdetail;
        for (const auto& pu : pus) {
            const auto a = envelope(pu.sel, 0.0, 0.0), b = envelope(pu.sel, 0.0, 0.5);
            double lo = 1e9, hi = -1e9;
            for (size_t k = 20; k < 60 && k < a.size(); ++k) { lo = std::min(lo, b[k] - a[k]); hi = std::max(hi, b[k] - a[k]); }
            worst = std::max(worst, hi - lo);
            vdetail += std::string(pu.name) + " " + fmt(hi - lo, 2) + " dB pp; ";
        }
        ok &= check("Full transverse vibrato level ripple < 6 dB peak-to-peak", worst < 6.0, vdetail);
    }

    const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cout << "\n===============================================================\n"
              << (ok ? "ALL EXPRESSIVE-TECHNIQUE TESTS PASSED" : "SOME EXPRESSIVE-TECHNIQUE TESTS FAILED")
              << " (" << fmt(sec, 1) << " s)\n";
    return ok ? 0 : 1;
}
