// DSP verification for the acoustic user-IR path (roadmap 2.1a): zero-latency partitioned
// convolver vs brute force, allocation-free processing, lock-free IR swap, WAV I/O, resampling,
// regularized mic/piezo filter design and the engine's modal <-> IR output switch.

#include "core/guitar_engine.h"
#include "core/ir_design.h"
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

int main() {
    std::printf("PhysicalGuitar DSP tests (user IR slot, roadmap 2.1a)\n");
    testConvolverExact();
    testZeroLatency();
    testNoAllocation();
    testWavAndResample();
    testFilterDesign();
    testEngineOutputSwitch();
    if (gFails) { std::printf("\n%d DSP TEST(S) FAILED\n", gFails); return 1; }
    std::printf("\nALL DSP TESTS PASSED\n");
    return 0;
}
