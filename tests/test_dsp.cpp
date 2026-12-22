// DSP verification for the acoustic user-IR path (roadmap 2.1a): zero-latency partitioned
// convolver vs brute force, allocation-free processing, lock-free IR swap, WAV I/O, resampling,
// regularized mic/piezo filter design and the engine's modal <-> IR output switch.

#include "core/guitar_engine.h"
#include "core/ir_design.h"
#include "core/output_stage.h"
#include "core/performance_layer.h"
#include "core/partitioned_convolver.h"
#include "core/wav_reader.h"
#include "core/wav_writer.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <new>
#include <random>
#include <string>
#include <vector>

// ---- allocation counter (global operator new) ------------------------------------------------
static std::atomic<long long> gAllocs{0};
void* operator new(std::size_t n) {
    ++gAllocs;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

using namespace pg;

static int gFails = 0;
static void check(bool ok, const char* what, const std::string& detail = "") {
    std::printf("  [%s] %s%s%s\n", ok ? "PASS" : "FAIL", what, detail.empty() ? "" : " -- ", detail.c_str());
    if (!ok) ++gFails;
}
static std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), f, a, b, c);
    return buf;
}

static std::vector<double> noise(size_t n, unsigned seed, double decayPerSample = 0.0) {
    std::mt19937 rng(seed);
    std::normal_distribution<double> nd(0.0, 1.0);
    std::vector<double> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = nd(rng) * std::exp(-decayPerSample * i);
    return v;
}

static std::vector<double> bruteConv(const std::vector<double>& x, const std::vector<double>& h) {
    std::vector<double> y(x.size(), 0.0);
    for (size_t n = 0; n < x.size(); ++n) {
        double acc = 0.0;
        for (size_t k = 0; k < h.size() && k <= n; ++k) acc += h[k] * x[n - k];
        y[n] = acc;
    }
    return y;
}

static void testConvolverExact() {
    std::printf("\n=== Test D1: partitioned convolver == brute-force convolution ===\n");
    const auto x = noise(12000, 1);
    double worst = 0.0;
    for (size_t len : {1u, 37u, 128u, 129u, 1000u, 5000u}) {
        for (int block : {32, 128}) {
            const auto hL = noise(len, 2 + static_cast<unsigned>(len), 3.0 / std::max<size_t>(len, 1));
            const auto hR = noise(len, 99 + static_cast<unsigned>(len), 3.0 / std::max<size_t>(len, 1));
            PartitionedConvolver c;
            c.prepare({hL, hR}, block);
            const auto yL = bruteConv(x, hL), yR = bruteConv(x, hR);
            double err = 0.0, ref = 1e-30;
            for (size_t n = 0; n < x.size(); ++n) {
                double o[2];
                c.process(x[n], o);
                err = std::max({err, std::abs(o[0] - yL[n]), std::abs(o[1] - yR[n])});
                ref = std::max({ref, std::abs(yL[n]), std::abs(yR[n])});
            }
            worst = std::max(worst, err / ref);
        }
    }
    check(worst < 1e-9, "Stereo IRs of 1..5000 taps, blocks 32/128: max |y - y_brute| / max|y| < 1e-9", fmt("relErr=%.3e", worst));
}

static void testZeroLatency() {
    std::printf("\n=== Test D2: zero latency (delta IR, delayed delta) ===\n");
    PartitionedConvolver c;
    c.prepare({{1.0}}, 128);
    const auto x = noise(1000, 5);
    double err = 0.0;
    for (size_t n = 0; n < x.size(); ++n) { double o[2]; c.process(x[n], o); err = std::max(err, std::abs(o[0] - x[n])); }
    // Delta at tap 300 (inside the FFT tail): output is the input delayed by exactly 300 samples
    std::vector<double> h(301, 0.0);
    h[300] = 1.0;
    PartitionedConvolver d;
    d.prepare({h}, 64);
    double errD = 0.0;
    for (size_t n = 0; n < x.size(); ++n) {
        double o[2];
        d.process(x[n], o);
        errD = std::max(errD, std::abs(o[0] - (n >= 300 ? x[n - 300] : 0.0)));
    }
    check(err == 0.0 && errD < 1e-12, "Delta IR passes the input through with 0 samples latency; tail delta lands on tap 300",
          fmt("headErr=%.1e, tailErr=%.1e", err, errD));
}

static void testNoAllocation() {
    std::printf("\n=== Test D3: allocation-free processing and lock-free IR swap ===\n");
    PartitionedConvolver c;
    c.prepare({noise(20000, 7, 1e-4), noise(20000, 8, 1e-4)}, 128);
    const long long before = gAllocs.load();
    double sink = 0.0;
    for (int n = 0; n < 48000; ++n) { double o[2]; c.process(std::sin(0.01 * n), o); sink += o[0] + o[1]; }
    const long long convAllocs = gAllocs.load() - before;

    BodyIrSlot slot;
    slot.loadSamples({noise(4800, 11, 1e-3)}, 48000.0, 48000.0, IrPrepOptions{}, "A");
    double l, r;
    for (int n = 0; n < 4800; ++n) slot.process(std::sin(0.02 * n), 48000.0, l, r);
    const long long beforeSlot = gAllocs.load();
    bool finite = true;
    for (int n = 0; n < 9600; ++n) {
        const bool ok = slot.process(std::sin(0.02 * n), 48000.0, l, r);
        finite = finite && ok && std::isfinite(l) && std::isfinite(r);
    }
    const long long slotAllocs = gAllocs.load() - beforeSlot;
    // Publish B while "playing": the old kernel fades out, B fades in, A is reclaimed afterwards
    slot.loadSamples({noise(9000, 12, 5e-4)}, 44100.0, 48000.0, IrPrepOptions{}, "B");
    double minFade = 1.0;
    for (int n = 0; n < 9600; ++n) {
        slot.process(std::sin(0.02 * n), 48000.0, l, r);
        minFade = std::min(minFade, slot.fadeGain());
        finite = finite && std::isfinite(l) && std::isfinite(r);
    }
    slot.collect();
    const size_t owned = slot.ownedKernels();
    slot.clear();
    bool silentAfterClear = true;
    for (int n = 0; n < 4800; ++n) slot.process(1.0, 48000.0, l, r);
    silentAfterClear = !slot.process(1.0, 48000.0, l, r);
    slot.collect();
    check(convAllocs == 0 && slotAllocs == 0, "No heap allocation in PartitionedConvolver::process / BodyIrSlot::process",
          fmt("convAllocs=%.0f, slotAllocs=%.0f", static_cast<double>(convAllocs), static_cast<double>(slotAllocs)));
    check(finite && minFade == 0.0 && owned == 1 && silentAfterClear && slot.ownedKernels() == 0,
          "IR swap fades A out to 0 and B in, reclaims A, and clear() falls back to no output",
          fmt("minFade=%.2f, ownedAfterSwap=%.0f, ownedAfterClear=%.0f", minFade, static_cast<double>(owned), static_cast<double>(slot.ownedKernels())));
    (void)sink;
}

static void testWavAndResample() {
    std::printf("\n=== Test D4: WAV round trip and windowed-sinc resampling ===\n");
    const auto dir = std::filesystem::temp_directory_path() / "physguitar_dsp_test";
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "rt.wav").string();
    std::vector<double> L(4410), R(4410);
    for (size_t i = 0; i < L.size(); ++i) { L[i] = 0.5 * std::sin(kTwoPi * 1000.0 * i / 44100.0); R[i] = -0.25 * L[i]; }
    writeWav24(path, L, R, 44100, false);
    WavData w;
    std::string err;
    const bool ok = readWav(path, w, &err);
    double rtErr = 1.0;
    if (ok && w.channels.size() == 2 && w.frames() == L.size()) {
        rtErr = 0.0;
        for (size_t i = 0; i < L.size(); ++i) rtErr = std::max({rtErr, std::abs(w.channels[0][i] - L[i]), std::abs(w.channels[1][i] - R[i])});
    }
    // 1 kHz sine at 44.1 kHz -> 48 kHz: compare the middle against the analytic sine
    const auto y = resampleSinc(L, 44100.0, 48000.0);
    double rsErr = 0.0;
    for (size_t n = 400; n + 400 < y.size(); ++n) rsErr = std::max(rsErr, std::abs(y[n] - 0.5 * std::sin(kTwoPi * 1000.0 * n / 48000.0)));
    std::filesystem::remove_all(dir);
    check(ok && w.sampleRate == 44100 && rtErr < 1.0 / 8388608.0 + 1e-12, "24-bit stereo WAV reads back within 1 LSB", fmt("err=%.3e", rtErr));
    check(rsErr < 2e-3, "44.1 -> 48 kHz sinc resampling of a 1 kHz sine within -54 dB", fmt("maxErr=%.3e", rsErr));
}

static void testFilterDesign() {
    std::printf("\n=== Test D5: regularized mic/piezo transfer filter recovers a known response ===\n");
    // Known "mic/piezo" response: three decaying resonances + 0.7 ms acoustic delay
    const double fs = 48000.0;
    std::vector<double> h(4800, 0.0);
    for (size_t n = 34; n < h.size(); ++n) {
        const double t = (n - 34) / fs;
        h[n] = std::exp(-60.0 * t) * std::sin(kTwoPi * 210.0 * t) + 0.6 * std::exp(-90.0 * t) * std::sin(kTwoPi * 430.0 * t)
             + 0.3 * std::exp(-300.0 * t) * std::sin(kTwoPi * 1900.0 * t);
    }
    auto piezo = noise(24000, 21);
    piezo.resize(piezo.size() + h.size(), 0.0); // the burst, then the response rings out
    const auto mic = bruteConv(piezo, h);
    const auto hEst = designMicPiezoFilter(mic, piezo, h.size(), 1e-6);
    double err = 0.0, ref = 0.0;
    for (size_t n = 0; n < h.size(); ++n) { err += (hEst[n] - h[n]) * (hEst[n] - h[n]); ref += h[n] * h[n]; }
    const double relDb = 10.0 * std::log10(err / ref);
    // A spectral null in the piezo signal: plain division explodes, regularization stays bounded
    std::vector<double> piezoNull(piezo.size());
    for (size_t n = 0; n < piezo.size(); ++n) piezoNull[n] = piezo[n] + (n ? piezo[n - 1] : 0.0); // zero at Nyquist
    const auto micNull = bruteConv(piezoNull, h);
    auto noisy = micNull;
    const auto nz = noise(noisy.size(), 33);
    for (size_t n = 0; n < noisy.size(); ++n) noisy[n] += 1e-3 * nz[n];
    const auto hReg = designMicPiezoFilter(noisy, piezoNull, h.size(), 1e-3);
    double peakReg = 0.0, peakTrue = 0.0;
    for (size_t n = 0; n < h.size(); ++n) { peakReg = std::max(peakReg, std::abs(hReg[n])); peakTrue = std::max(peakTrue, std::abs(h[n])); }
    check(relDb < -60.0, "Noise-excited mic/piezo pair: designed filter matches the true response (< -60 dB error)", fmt("err=%.1f dB", relDb));
    check(peakReg < 3.0 * peakTrue, "Piezo spectral null + noise: regularized filter stays bounded (peak < 3x true)",
          fmt("peak=%.3f (true %.3f)", peakReg, peakTrue));
}

static void testEngineOutputSwitch() {
    std::printf("\n=== Test D6: engine piezo-IR output replaces (never sums with) the modal radiation ===\n");
    auto run = [](BodyOutputMode mode, bool withIr, std::vector<double>& out, std::vector<double>& piezo, InstrumentType inst) {
        auto eng = std::make_unique<GuitarEngine>();
        eng->init(inst, 48000.0, StringSolverType::ModalSav);
        IrPrepOptions raw;
        raw.highpassHz = 0.0;
        raw.fadeOutSec = 0.0;
        if (withIr) eng->bodyIrSlot().loadSamples({{1.0}}, 48000.0, 48000.0, raw, "delta");
        eng->setBodyOutputMode(mode);
        out.assign(24000, 0.0);
        piezo.assign(24000, 0.0);
        for (int s = 0; s < 6; ++s) eng->pluckString(s, makePluckPreset(PluckStyle::MediumPick, 0.8, 0.82, true));
        for (int n = 0; n < 24000; ++n) {
            double l, r;
            eng->stepHostSample(l, r);
            out[n] = l;
            piezo[n] = eng->lastPiezoForce();
        }
    };
    double worstIrErr = 0.0, worstModalDiff = 0.0;
    std::string ratios;
    for (auto inst : {InstrumentType::ClassicalSpruce, InstrumentType::AcousticDreadnought}) {
        std::vector<double> modal, ir, modalWithIr, p0, p1, p2;
        run(BodyOutputMode::Modal, false, modal, p0, inst);
        run(BodyOutputMode::PiezoIr, true, ir, p1, inst);
        run(BodyOutputMode::Modal, true, modalWithIr, p2, inst);
        const double mg = 0.85;
        double rmsM = 0.0, rmsI = 0.0;
        for (size_t n = 3000; n < ir.size(); ++n) { // after the 30 ms modal -> IR crossfade
            worstIrErr = std::max(worstIrErr, std::abs(ir[n] - GuitarEngine::kPiezoToOutput * mg * p1[n]));
            worstModalDiff = std::max(worstModalDiff, std::abs(modalWithIr[n] - modal[n]));
            rmsM += modal[n] * modal[n];
            rmsI += ir[n] * ir[n];
        }
        ratios += std::string(inst == InstrumentType::ClassicalSpruce ? "classical" : "dreadnought")
                + fmt(" IR/modal RMS = %+.1f dB; ", 20.0 * std::log10(std::sqrt(rmsI / rmsM)));
    }
    check(worstIrErr < 1e-12, "IR mode with a delta IR outputs exactly k * piezo once faded in (no modal radiation mixed in)", fmt("maxErr=%.2e", worstIrErr));
    check(worstModalDiff == 0.0, "Modal mode is bit-identical whether or not an IR is loaded", fmt("maxDiff=%.1e", worstModalDiff));
    check(true, "Level of the delta-IR piezo path vs. modal radiation (informative)", ratios);
}

// Line out: calibrated, strictly linear, dry; amp / room paths bounded; nothing allocates
static void testOutputStage() {
    std::printf("\n[O] Output stage: line out, amp, room\n");
    auto e = std::make_unique<pg::GuitarEngine>();
    auto run = [&](pg::InstrumentType t, pg::ElectricOutput mode, double vel, double trimDb, double ampGain, double& volts,
                   double& err, double& peak, long long& allocs) {
        e->init(t, 48000.0);
        pg::PerformanceLayer perf;
        perf.init(48000.0);
        pg::OutputStage out;
        out.setElectricOutput(mode);
        out.setLineTrimDb(trimDb);
        out.setAmp(ampGain, 0.5, 0.5, 0.5);
        out.init(48000.0);
        perf.strumChord(*e, {0, 2, 2, 1, 0, 0}, true, 25.0, vel, pg::PluckStyle::MediumPick);
        const double g = std::pow(10.0, trimDb / 20.0) / pg::OutputStage::kLineFullScaleVolts;
        volts = err = peak = 0.0;
        const long long a0 = gAllocs.load();
        for (int i = 0; i < 48000; ++i) {
            perf.tick(*e);
            double l, r, oL, oR;
            e->stepHostSample(l, r);
            out.process(*e, l, r, oL, oR);
            const double v = e->lastJackVolts();
            volts = std::max(volts, std::abs(v));
            err = std::max({err, std::abs(oL - g * v), std::abs(oR - g * v), std::abs(out.di() - (e->isElectric() ? g * v : out.di()))});
            peak = std::max({peak, std::abs(oL), std::abs(oR)});
        }
        allocs = gAllocs.load() - a0;
    };
    double v, err, pk;
    long long al;
    run(pg::InstrumentType::ElectricStrat, pg::ElectricOutput::LineOut, 0.95, 0.0, 0.3, v, err, pk, al);
    check(err < 1e-12, "O1 Line Out = jack volts / 4.46 V, sample exact (no saturation, EQ or room)", fmt("max error %.2e", err));
    check(v > 0.4 && v < 1.8, "O2 Strat hard strum gives a real single-coil level (0.4-1.8 V peak)", fmt("%.2f V", v));
    check(al == 0, "O3 process() does not allocate");
    run(pg::InstrumentType::ElectricLesPaulPAF, pg::ElectricOutput::LineOut, 1.0, 24.0, 0.3, v, err, pk, al);
    check(v > 0.7 && v < 3.0 && err < 1e-10 && pk > 1.0, "O4 PAF 0.7-3 V; +24 dB trim passes full scale without bending", fmt("%.2f V, peak %.2f FS", v, pk));
    bool bounded = true;
    std::string lv;
    for (double g : {0.0, 0.3, 0.6, 1.0}) {
        run(pg::InstrumentType::ElectricLesPaulPAF, pg::ElectricOutput::Amp, 0.9, 0.0, g, v, err, pk, al);
        bounded &= pk > 0.05 && pk < 1.0 && al == 0;
        lv += fmt("%.2f ", pk);
    }
    check(bounded, "O5 Amp: audible and below full scale at every gain", "peaks " + lv);
    run(pg::InstrumentType::AcousticDreadnought, pg::ElectricOutput::Amp, 0.9, 0.0, 0.3, v, err, pk, al);
    check(pk > 0.15 && pk < 1.0, "O6 Acoustic strum level", fmt("peak %.2f FS", pk));
}

// How it feels to play: silent fretting, no slap at normal force, hammer-ons softer than a pick
static void testPlayingFeel() {
    std::printf("\n[P] Playing feel\n");
    auto e = std::make_unique<pg::GuitarEngine>();
    auto peakOver = [&](int n) { double pk = 0.0, l, r; for (int i = 0; i < n; ++i) { e->stepHostSample(l, r); pk = std::max(pk, std::abs(l)); } return pk; };
    for (auto t : {pg::InstrumentType::ClassicalSpruce, pg::InstrumentType::AcousticDreadnought, pg::InstrumentType::ElectricStrat}) {
        const std::string nm = pg::instrumentName(t);
        const auto style = (t == pg::InstrumentType::ClassicalSpruce) ? pg::PluckStyle::FingerNail : pg::PluckStyle::MediumPick;
        // P1: putting a finger down and lifting it, against a normal pluck
        double press = 0.0, lift = 0.0, pluck = 0.0;
        for (int s : {0, 2, 4}) {
            e->init(t, 48000.0);
            e->setFret(s, 5, 1.0);
            press = std::max(press, peakOver(9600));
            e->setFret(s, 0, 1.0);
            lift = std::max(lift, peakOver(9600));
            e->pluckString(s, pg::makePluckPreset(style, 0.6, 0.82, true));
            pluck = std::max(pluck, peakOver(9600));
        }
        const double dB = 20.0 * std::log10(std::max(press, lift) / pluck);
        check(dB < -12.0, ("P1 " + nm + ": fretting is far below a pluck (was +10 dB and more)").c_str(), fmt("%.1f dB", dB));
        // P2: fretted chord level follows velocity, not the action
        auto strum = [&](double vel, double action) {
            e->init(t, 48000.0);
            e->setActionScale(action, true);
            pg::PerformanceLayer perf;
            perf.init(48000.0);
            perf.strumChord(*e, {0, 2, 2, 1, 0, 0}, true, 25.0, vel, style);
            double pk = 0.0, l, r, contact = 0.0; // contactEnergy() accumulates over re-inits
            for (int s = 0; s < e->numStrings(); ++s) contact -= e->modalString(s).contactEnergy();
            for (int i = 0; i < 24000; ++i) { perf.tick(*e); e->stepHostSample(l, r); pk = std::max(pk, std::abs(l)); }
            for (int s = 0; s < e->numStrings(); ++s) contact += e->modalString(s).contactEnergy();
            return std::pair<double, double>(pk, contact);
        };
        const auto soft = strum(0.35, 1.0), softHi = strum(0.35, 1.8), mid = strum(0.65, 1.0), hard = strum(1.0, 1.0);
        check(hard.first > 2.0 * soft.first && softHi.first < 1.5 * soft.first,
              ("P2 " + nm + ": chord level follows velocity, not string height").c_str(),
              fmt("soft %.2f, soft with high action %.2f, hard %.2f", soft.first, softHi.first, hard.first));
        check(mid.second < 1e-5 && mid.second < 0.02 * hard.second + 1e-12, ("P3 " + nm + ": normal playing does not slap the frets").c_str(), fmt("contact at 0.65: %.1e, at 1.0: %.1e", mid.second, hard.second));
        // P4: hammer-on against a clean pick of the same note on a quiet string. (Not against a
        // re-pick over the ringing note: that once carried a fretting slap of its own, see P5,
        // and flattered the hammer-on by 15 dB.) The original engine: -2.8/+18.0, -2.6/+9.8 and
        // +2.4/+5.6 dB (level/brightness; classical, dreadnought, Strat). What is left above the
        // pick is the string landing on the fret wire.
        auto second = [&](bool hammer) {
            double pk = 0.0, hf = 0.0;
            for (const auto& g : {std::array<int, 3>{2, 5, 7}, {3, 2, 4}}) {
                e->init(t, 48000.0);
                e->setFret(g[0], hammer ? g[1] : g[2], 1.0);
                if (hammer) e->pluckString(g[0], pg::makePluckPreset(style, 0.6, 0.82, true));
                peakOver(19200);
                if (hammer) e->hammerOn(g[0], g[2], 0.51);
                else { e->pluckString(g[0], pg::makePluckPreset(style, 0.6, 0.82, true)); }
                double l, r, p1 = 0.0, p2 = 0.0;
                for (int i = 0; i < 2400; ++i) { // second difference: +12 dB/oct towards the attack click
                    e->stepHostSample(l, r);
                    pk += l * l;
                    if (i > 1) { const double d = l - 2.0 * p1 + p2; hf += d * d; }
                    p2 = p1; p1 = l;
                }
            }
            return std::pair<double, double>(pk, hf);
        };
        const auto h = second(true), p = second(false);
        const double dLvl = 10.0 * std::log10(h.first / p.first), dHf = 10.0 * std::log10(h.second / p.second);
        check(dLvl < -1.5 && dLvl > -15.0 && dHf < 7.0, ("P4 " + nm + ": a hammer-on is quieter than a clean pick, its fret landing at most 7 dB brighter").c_str(),
              fmt("level %.1f dB, attack brightness %.1f dB", dLvl, dHf));
    }
}

// P5: fretting a string that still rings must not add an attack of its own (tab riffs under "let
// ring", chord changes): the finger used to yank the string onto the fret, a slap 4-7 times as
// sharp as the pick stroke. Low E, fret 9, then 11 while the 9 still sounds, same stroke.
static void testRefretRinging() {
    std::printf("\n=== P5: fretting a ringing string ===\n");
    for (InstrumentType t : {InstrumentType::ElectricStrat, InstrumentType::AcousticDreadnought, InstrumentType::ClassicalSpruce}) {
        auto eng = std::make_unique<GuitarEngine>();
        auto out = std::make_unique<OutputStage>();
        eng->init(t, 48000.0);
        out->init(48000.0);
        double step[2] = {0.0, 0.0}, last = 0.0;
        for (int i = 0; i < 48000; ++i) {
            const int k = i < 36000 ? 0 : 1;
            if (i == 0 || i == 36000) {
                eng->setFret(0, k ? 11 : 9, 1.0);
                eng->pluckString(0, makePluckPreset(PluckStyle::MediumPick, 0.49, 0.82, true));
            }
            double l, r, a, b;
            eng->stepHostSample(l, r);
            out->process(*eng, l, r, a, b);
            if (i % 36000 < 2400) step[k] = std::max(step[k], std::abs(a - last));
            last = a;
        }
        check(step[1] < 1.6 * step[0], (std::string("P5 ") + instrumentName(t) + ": re-fretting a ringing string adds no slap (sharpest edge < 1.6x the first stroke's)").c_str(),
              std::to_string(step[1] / step[0]) + "x");
    }
}

// P6: a pull-off is a soft left-hand pluck. The lifting finger used to pin the string again at
// full sideways speed (any pull-off), the anchor finger yanked it down and the frets in between
// appeared with the string already inside them (pull-offs to a fretted note): a fret-like buzz,
// +20 to +54 dB of energy in the high modes over a pick stroke. Measured 5-20 ms after the
// release against a medium pick of the same note.
static void testPullOffBuzz() {
    std::printf("\n=== P6: pull-offs do not buzz ===\n");
    for (InstrumentType t : {InstrumentType::ElectricStrat, InstrumentType::ElectricBass4, InstrumentType::Electric8String,
                             InstrumentType::AcousticDreadnought, InstrumentType::ClassicalSpruce}) {
        const StringLayout lay = makeStringLayout(t);
        auto m = std::make_unique<ModalSavString>();
        auto highModes = [&](const StringParams& p, int from, int to, double pullVel) {
            m->init(p, 96000.0);
            m->setFret(pullVel > 0.0 ? from : to);
            for (int i = 0; i < 2000; ++i) m->step();
            if (pullVel > 0.0) m->articulation().pullOff(to, pullVel);
            else m->triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.6, 0.832, true));
            double e = 0.0;
            for (int i = 0; i < 2900; ++i) {
                m->step();
                if (i < 1500) continue;
                for (int pol = 0; pol < 2; ++pol)
                    for (int k = 20; k < m->numModes(); ++k) e += m->modalVelocity(pol, k) * m->modalVelocity(pol, k);
            }
            return e;
        };
        double worst = -1e9, sum = 0.0;
        int n = 0;
        for (int s : {1, lay.numStrings - 2})
            for (const auto& g : {std::pair<int, int>{2, 0}, {5, 0}, {5, 3}, {7, 4}}) {
                const double pick = highModes(lay.strings[s], g.first, g.second, 0.0);
                for (double v : {0.3, 0.5, 0.8}) {
                    const double dB = 10.0 * std::log10(highModes(lay.strings[s], g.first, g.second, v) / pick);
                    worst = std::max(worst, dB);
                    sum += dB;
                    ++n;
                }
            }
        check(worst < 10.0 && sum / n < 0.0, (std::string("P6 ") + instrumentName(t) + ": a pull-off is on average duller than a pick, never > 10 dB brighter").c_str(),
              fmt("high modes vs pick: mean %.1f dB, worst %.1f dB", sum / n, worst));
    }
}

// P7: a hammer-on lands on a string that swings sideways too. The falling pad only pushes down, and
// the fret clamp used to snap the string back to the centre line: up to 4.5 (Strat) and 6.6 (bass)
// times the peak kinetic energy of the pick stroke before it, and over 1 J in legato runs.
static void testHammerLanding() {
    std::printf("\n=== P7: hammer-ons do not snap the string sideways ===\n");
    for (InstrumentType t : {InstrumentType::ElectricStrat, InstrumentType::ElectricBass4, InstrumentType::AcousticDreadnought}) {
        const StringLayout lay = makeStringLayout(t);
        auto m = std::make_unique<ModalSavString>();
        auto peakKinetic = [&](int n) {
            double pk = 0.0;
            for (int i = 0; i < n; ++i) { m->step(); pk = std::max(pk, m->kineticEnergy()); }
            return pk;
        };
        double worst = 0.0, run = 0.0;
        for (int s : {0, lay.numStrings - 2}) {
            for (const auto& g : {std::pair<int, int>{0, 2}, {2, 4}, {5, 8}})
                for (int k = 0; k < 6; ++k) { // the landing meets the swing at different phases
                    m->init(lay.strings[s], 96000.0);
                    m->setFret(g.first);
                    m->triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.6, 0.832, true));
                    const double pick = peakKinetic(8640 + 2218 * k);
                    m->articulation().hammerOn(g.second, 0.5);
                    worst = std::max(worst, peakKinetic(4000) / pick);
                }
            // a long legato run without a pick stroke must not pump itself up
            m->init(lay.strings[s], 96000.0);
            m->setFret(5);
            m->triggerPluck(makePluckPreset(PluckStyle::MediumPick, 0.6, 0.832, true));
            peakKinetic(9600);
            std::mt19937 rng(7);
            for (int e = 0; e < 150; ++e) {
                auto& a = m->articulation();
                const int f = static_cast<int>(rng() % 13), cur = a.speakingFret();
                const double v = 0.3 + 0.004 * static_cast<double>(rng() % 100);
                if (f > cur) a.hammerOn(f, v);
                else if (f < cur) a.pullOff(f, v);
                run = std::max(run, peakKinetic(4000 + static_cast<int>(rng() % 9000)));
            }
        }
        check(worst < 4.0 && run < 0.05, (std::string("P7 ") + instrumentName(t) + ": a hammer-on peaks below 4x the pick's kinetic energy, legato runs stay below 50 mJ").c_str(),
              fmt("worst %.2fx, run peak %.1f mJ", worst, 1e3 * run));
    }
}

int main() {
    std::printf("PhysicalGuitar DSP tests (user IR slot, roadmap 2.1a)\n");
    testConvolverExact();
    testZeroLatency();
    testNoAllocation();
    testWavAndResample();
    testFilterDesign();
    testEngineOutputSwitch();
    testOutputStage();
    testPlayingFeel();
    testRefretRinging();
    testPullOffBuzz();
    testHammerLanding();
    if (gFails) { std::printf("\n%d DSP TEST(S) FAILED\n", gFails); return 1; }
    std::printf("\nALL DSP TESTS PASSED\n");
    return 0;
}
