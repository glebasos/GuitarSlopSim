#include "core/acoustic_body.h"
#include "core/electric_path.h"
#include "core/fdtd_sav_string.h"
#include "core/guitar_engine.h"
#include "core/modal_sav_string.h"
#include "core/performance_layer.h"
#include "core/wav_writer.h"

#include <chrono>
#include <cmath>
#include <complex>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace pg;

namespace {

void fft(std::vector<std::complex<double>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        double ang = -kTwoPi / static_cast<double>(len);
        std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (size_t j = 0; j < len / 2; ++j) {
                auto u = a[i + j];
                auto v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

double findPeakHz(const std::vector<double>& x, double fs, double expectedHz, double windowHz) {
    size_t N = 1;
    while (N < x.size()) N <<= 1;
    std::vector<std::complex<double>> buf(N, {0.0, 0.0});
    for (size_t i = 0; i < x.size(); ++i) {
        double win = 0.5 * (1.0 - std::cos(kTwoPi * i / static_cast<double>(x.size() - 1)));
        buf[i] = {x[i] * win, 0.0};
    }
    fft(buf);

    double df = fs / static_cast<double>(N);
    size_t kMin = static_cast<size_t>(std::max(1.0, std::floor((expectedHz - windowHz) / df)));
    size_t kMax = static_cast<size_t>(std::min(static_cast<double>(N / 2 - 2), std::ceil((expectedHz + windowHz) / df)));

    size_t bestK = kMin;
    double bestMag = -1.0;
    for (size_t k = kMin; k <= kMax; ++k) {
        double mag = std::abs(buf[k]);
        if (mag > bestMag) {
            bestMag = mag;
            bestK = k;
        }
    }
    double y0 = std::log(std::max(1e-30, std::abs(buf[bestK - 1])));
    double y1 = std::log(std::max(1e-30, std::abs(buf[bestK])));
    double y2 = std::log(std::max(1e-30, std::abs(buf[bestK + 1])));
    double denom = (y0 - 2.0 * y1 + y2);
    double delta = (std::abs(denom) > 1e-18) ? 0.5 * (y0 - y2) / denom : 0.0;
    return (static_cast<double>(bestK) + std::clamp(delta, -0.5, 0.5)) * df;
}

double magAtHz(const std::vector<double>& x, double fs, double targetHz) {
    size_t N = 1;
    while (N < x.size()) N <<= 1;
    std::vector<std::complex<double>> buf(N, {0.0, 0.0});
    for (size_t i = 0; i < x.size(); ++i) {
        double win = 0.5 * (1.0 - std::cos(kTwoPi * i / static_cast<double>(x.size() - 1)));
        buf[i] = {x[i] * win, 0.0};
    }
    fft(buf);
    size_t k = static_cast<size_t>(std::llround(targetHz * N / fs));
    double best = 0.0;
    for (size_t j = (k > 2 ? k - 2 : 0); j <= std::min(N / 2 - 1, k + 2); ++j) {
        best = std::max(best, std::abs(buf[j]));
    }
    return best;
}

std::string fmtSci(double v) {
    std::ostringstream os;
    os << std::scientific << std::setprecision(3) << v;
    return os.str();
}

bool assertNear(const std::string& label, bool cond, const std::string& detail) {
    std::cout << (cond ? "  [PASS] " : "  [FAIL] ") << label << " -- " << detail << "\n";
    return cond;
}

bool runPaperCalibrationTests(double hostFs, double fs) {
    bool allPass = true;

    // =========================================================================
    // TEST 13: 4-Component Multipole Directivity & Perry (2015) / Wright (1996) Calibration
    // =========================================================================
    std::cout << "\n[Test 13] 3D Multipole Radiation Efficiency (Perry 2015) & Signed Residual (Wright 1996)\n";
    {
        auto body = std::make_unique<AcousticBody>();
        body->init(InstrumentType::ClassicalSpruce, fs);

        // 13A: Analytical Perry efficiency curve across frequency bands
        double etaT21 = 0.0, etaT12 = 0.0;
        double sum600_2000 = 0.0, sum1500_2000 = 0.0;
        int n600_2000 = 0, n1500_2000 = 0;
        for (size_t i = 0; i < body->numModes(); ++i) {
            const auto& m = body->mode(i);
            const double eta = body->modeRadiationEfficiency(i);
            if (std::abs(m.freqHz - 229.9) < 2.0) etaT21 = eta;
            if (std::abs(m.freqHz - 403.5) < 2.0) etaT12 = eta;
            if (m.freqHz >= 600.0 && m.freqHz <= 2000.0) { sum600_2000 += eta; ++n600_2000; }
            if (m.freqHz >= 1500.0 && m.freqHz <= 2000.0) { sum1500_2000 += eta; ++n1500_2000; }
        }
        const double mean600 = sum600_2000 / std::max(1, n600_2000);
        const double mean1500 = sum1500_2000 / std::max(1, n1500_2000);
        const double resSum = body->monopoleResidualSum();
        allPass &= assertNear(
            "Perry eta(f) curve & Wright residual sum match measured classical guitar bounds",
            etaT21 <= 0.12 && etaT12 >= 0.80 && etaT12 <= 0.96 &&
            mean600 >= 0.03 && mean600 <= 0.12 &&
            mean1500 >= 0.015 && mean1500 <= 0.05 &&
            resSum >= 0.24 && resSum <= 1.08,
            "etaT21=" + std::to_string(etaT21) + ", etaT12=" + std::to_string(etaT12) +
            ", mean600_2000=" + std::to_string(mean600) + ", mean1500_2000=" + std::to_string(mean1500) +
            ", sum(G00/m)=" + std::to_string(resSum));

        // 13B: 3D directivity — T(2,1) sideways (+y) vs on-axis front (+x) & LF front (+x) vs rear (-x)
        body->setVirtualMics({1.0, 0.0, 0.0}, {0.0, 1.0, 0.0});
        body->reset();
        const int nDir = 32768;
        std::vector<double> pFront(nDir), pSide(nDir);
        std::array<double, AcousticBody::kNumBridgeCh> fAntisym{};
        fAntisym[0] = -10.0; fAntisym[5] = 10.0; // excite T(2,1) cross-dipole strongly
        std::array<double, AcousticBody::kNumBridgeCh> fZero{};
        for (int n = 0; n < nDir; ++n) {
            body->prepareFreeVelocities();
            body->finishStep((n == 0) ? fAntisym : fZero, pFront[n], pSide[n]);
        }
        const double t21Front = magAtHz(pFront, fs, 229.9);
        const double t21Side  = magAtHz(pSide,  fs, 229.9);

        body->setVirtualMics({1.0, 0.0, 0.0}, {-1.0, 0.0, 0.0});
        body->reset();
        std::vector<double> pFrontLF(nDir), pRearLF(nDir);
        std::array<double, AcousticBody::kNumBridgeCh> fSym{};
        for (int s = 0; s < kNumStrings; ++s) fSym[s] = 5.0;
        for (int n = 0; n < nDir; ++n) {
            body->prepareFreeVelocities();
            body->finishStep((n == 0) ? fSym : fZero, pFrontLF[n], pRearLF[n]);
        }
        const double lfFront = magAtHz(pFrontLF, fs, 182.6);
        const double lfRear  = magAtHz(pRearLF,  fs, 182.6);
        allPass &= assertNear(
            "3D directivity: T(2,1) radiates strongly sideways (+y > +x) & LF T(1,1)_2 radiates stronger in front (+x > -x)",
            t21Side > 2.5 * t21Front && lfFront > 1.25 * lfRear,
            "T(2,1) side/front=" + std::to_string(t21Side / std::max(1e-15, t21Front)) +
            ", T(1,1)_2 front/rear=" + std::to_string(lfFront / std::max(1e-15, lfRear)));
    }

    // =========================================================================
    // TEST 14: Calibrated Dreadnought LF Triplet (SPD, Anti-Wolf Detuning & Active Back)
    // =========================================================================
    std::cout << "\n[Test 14] Calibrated Dreadnought LF Triplet (Meyer 1983 / Nicoletti 2022)\n";
    {
        auto dread = std::make_unique<AcousticBody>();
        dread->init(InstrumentType::AcousticDreadnought, fs);
        auto lf = dread->lowFreqTriplet();
        const bool spd = lf.isStiffnessSPD();
        lf.reset();
        const int nImp = 65536;
        std::vector<double> ir(nImp, 0.0);
        for (int n = 0; n < nImp; ++n) {
            lf.prepareFree();
            lf.finishStep((n == 0) ? 100.0 : 0.0);
            ir[n] = lf.v[0];
        }
        const double f1 = findPeakHz(ir, fs, 95.7, 12.0);
        const double f2 = findPeakHz(ir, fs, 178.0, 15.0);
        const double f3 = findPeakHz(ir, fs, 213.4, 15.0);
        auto distCents = [](double fHz) {
            double midi = 69.0 + 12.0 * std::log2(fHz / 440.0);
            return std::abs(midi - std::round(midi)) * 100.0;
        };
        const double c1 = distCents(f1), c2 = distCents(f2), c3 = distCents(f3);
        const double st32 = 12.0 * std::log2(f3 / f2);
        allPass &= assertNear(
            "Dreadnought triplet SPD, detuned >25c/>20c from semitones, non-octave f2/f1, ~3 st active back",
            spd && c1 > 25.0 && c2 > 20.0 && c3 > 20.0 &&
            std::abs(f2 / f1 - 2.0) > 0.08 && st32 >= 2.5 && st32 <= 3.8,
            "f1=" + std::to_string(f1) + " Hz (" + std::to_string(c1) + "c), f2=" +
            std::to_string(f2) + " Hz (" + std::to_string(c2) + "c), f3=" +
            std::to_string(f3) + " Hz (" + std::to_string(c3) + "c, +" + std::to_string(st32) + " st)");
    }

    // =========================================================================
    // TEST 15: ElectricPath ZDF Treble Bleed, Amp Hi/Lo Input & Pole Offset (Lahdevaara 2014)
    // =========================================================================
    std::cout << "\n[Test 15] ElectricPath ZDF Treble Bleed, Amp Hi/Lo Load & Pole Offset\n";
    {
        auto ep = std::make_unique<ElectricPath>();
        ep->init(InstrumentType::ElectricStrat, fs);
        ep->setKnobs(0.5, 1.0); // Rolled-back volume -> cable Ccab rolls off 4 kHz
        const double mNoBleed = ep->circuitMagnitudeAtHz(4000.0);
        ep->setTrebleBleedPf(680.0);
        const double mBleed = ep->circuitMagnitudeAtHz(4000.0);
        const double bleedGainDb = 20.0 * std::log10(mBleed / std::max(1e-15, mNoBleed));

        // Amp Hi (1 MOhm) vs Lo (68 kOhm) resonant peak damping
        ep->setTrebleBleedPf(0.0);
        ep->setKnobs(1.0, 1.0);
        const double mHi = ep->circuitMagnitudeAtHz(3900.0);
        ep->setAmpInputOhms(68.0e3);
        const double mLo = ep->circuitMagnitudeAtHz(3900.0);
        const double loDropDb = 20.0 * std::log10(mHi / std::max(1e-15, mLo));

        // Pole lateral offset breaks horizontal frequency-doubling symmetry
        const auto& pu = ep->pickup(0);
        double dwOff = 0.0;
        const double wOff = ElectricPath::lateralWeight(pu, 1.0e-3, dwOff);
        const int nSin = 16384;
        std::vector<double> emfHOff(nSin);
        for (int n = 0; n < nSin; ++n) {
            double t = n / fs;
            double y = 1.0e-3 * std::sin(kTwoPi * 200.0 * t);
            double v = 1.0e-3 * kTwoPi * 200.0 * std::cos(kTwoPi * 200.0 * t);
            emfHOff[n] = ElectricPath::computeStringEmfBent(pu, 0.0, 0.0, y, v, wOff, dwOff, 0.0, 1.0);
        }
        const double h1Off = magAtHz(emfHOff, fs, 200.0);
        const double h2Off = magAtHz(emfHOff, fs, 400.0);

        allPass &= assertNear(
            "Treble bleed restores 4 kHz at vol=0.5 (+3 dB), Lo 68k jack damps peak, 1 mm pole offset restores H f1",
            bleedGainDb > 3.0 && loDropDb > 2.5 && h1Off > 0.2 * h2Off,
            "bleedGain@4k=" + std::to_string(bleedGainDb) + " dB, loJackDrop=" +
            std::to_string(loDropDb) + " dB, H_f1/f2@1mm=" + std::to_string(h1Off / std::max(1e-15, h2Off)));
    }

    // =========================================================================
    // TEST 16: Carruth Longitudinal Calibration & Tangmongkollert B3->E2 Sympathetic Test
    // =========================================================================
    std::cout << "\n[Test 16] Carruth Longitudinal Pitch Calibration & B3->E2 Sympathetic Resonance\n";
    {
        auto cl = makeClassicalNylonSet();
        auto ac = makeAcousticSteelSet();
        constexpr double carruthCl[6] = {596.0, 780.0, 1020.0, 1700.0, 1858.0, 2414.0};
        constexpr double carruthAc[6] = {1425.0, 1540.0, 1825.0, 2290.0, 3860.0, 3823.0};
        double maxErrPct = 0.0;
        for (int s = 0; s < 6; ++s) {
            maxErrPct = std::max(maxErrPct, 100.0 * std::abs(cl[s].longitudinalFundHz() - carruthCl[s]) / carruthCl[s]);
            maxErrPct = std::max(maxErrPct, 100.0 * std::abs(ac[s].longitudinalFundHz() - carruthAc[s]) / carruthAc[s]);
        }

        // Tangmongkollert (2025): plucking open B3 (247 Hz, string 4) sympathetically excites
        // untouched open low E2 (string 0, 3rd harmonic = 247.2 Hz) through the coupled bridge!
        auto eng = std::make_unique<GuitarEngine>();
        eng->init(InstrumentType::ClassicalSpruce, hostFs, StringSolverType::ModalSav);
        eng->pluckString(4, makePluckPreset(PluckStyle::FingerNail, 0.9, 0.82, true));
        for (int i = 0; i < static_cast<int>(hostFs * 0.4); ++i) {
            double l = 0.0, r = 0.0;
            eng->stepHostSample(l, r);
        }
        const double eSympE2 = eng->stringEnergy(0) - 1.0e-4;
        allPass &= assertNear(
            "Longitudinal f_L1 within 5% of Carruth measurements & B3 pluck excites E2 3rd-harmonic sympathy",
            maxErrPct < 5.0 && eSympE2 > 1e-10,
            "maxLongErr=" + std::to_string(maxErrPct) + "%, E_symp_E2=" + fmtSci(eSympE2) + " J");
    }

    return allPass;
}

} // namespace

int main() {
    std::cout << "=== PhysicalGuitar Milestone 1 & 2 Verification & Benchmark Suite ===\n";
    const double hostFs = 48000.0;
    const double fs = 2.0 * hostFs; // 96 kHz internal physics rate
    auto elecSet = makeElectricSteelSet();
    bool allPass = true;

    // =========================================================================
    // TEST 1: Lossless & Damped Discrete Hamiltonian Energy Conservation
    // =========================================================================
    std::cout << "\n[Test 1] Discrete Hamiltonian Energy Conservation (Lossless & Damped)\n";
    {
        // 1A: FDTD-SAV lossless (nonlinear tension + unilateral fret barrier collision)
        FdtdSavString fdtd;
        FdtdSavString::Config cfg;
        cfg.enableNonlinearity = true;
        cfg.enableBarriers = true;
        cfg.enableDamping = false;
        cfg.rigidBridge = true;
        fdtd.init(elecSet[0], fs, cfg);

        std::vector<double> y0V(fdtd.numActiveNodes()), y0H(fdtd.numActiveNodes());
        for (int i = 0; i < fdtd.numActiveNodes(); ++i) {
            double x = (i + 1) * fdtd.gridSpacing();
            y0V[i] = 3.5e-3 * std::sin(kPi * x / elecSet[0].length);
            y0H[i] = 2.0e-3 * std::sin(2.0 * kPi * x / elecSet[0].length);
        }
        fdtd.setInitialDisplacement(0, y0V);
        fdtd.setInitialDisplacement(1, y0H);

        fdtd.step();
        double H0 = fdtd.computeDiscreteEnergy();
        double maxRelErr = 0.0;
        for (int n = 0; n < 24000; ++n) {
            fdtd.step();
            double H = fdtd.computeDiscreteEnergy();
            maxRelErr = std::max(maxRelErr, std::abs(H - H0) / std::max(1e-30, H0));
        }
        allPass &= assertNear(
            "FDTD-SAV lossless nonlinear+collision |dH/H0| < 1e-12",
            maxRelErr < 1e-12,
            "H0=" + fmtSci(H0) + " J, maxRelErr=" + fmtSci(maxRelErr));

        // 1B: FDTD-SAV damped monotonic
        cfg.enableDamping = true;
        fdtd.init(elecSet[0], fs, cfg);
        fdtd.setInitialDisplacement(0, y0V);
        fdtd.setInitialDisplacement(1, y0H);
        fdtd.step();
        double Hprev = fdtd.computeDiscreteEnergy();
        double maxInc = 0.0;
        for (int n = 0; n < 24000; ++n) {
            fdtd.step();
            double H = fdtd.computeDiscreteEnergy();
            maxInc = std::max(maxInc, H - Hprev);
            Hprev = H;
        }
        allPass &= assertNear(
            "FDTD-SAV damped energy monotonic dH <= 1e-13",
            maxInc <= 1e-13 && Hprev < H0,
            "H_end=" + fmtSci(Hprev) + " J, maxStepInc=" + fmtSci(maxInc));

        // 1C: Modal-SAV lossless (Kirchhoff-Carrier + unilateral fret collision)
        ModalSavString modal;
        ModalSavString::Config mcfg;
        mcfg.enableNonlinearity = true;
        mcfg.enableBarriers = true;
        mcfg.enableDamping = false;
        mcfg.rigidBridge = true;
        modal.init(elecSet[0], fs, mcfg);
        // 2.0e-3 modal amp -> ~3.5 mm peak spatial displacement -> strong fret collision
        modal.setInitialModeDisplacement(0, 0, 2.0e-3);
        modal.setInitialModeDisplacement(1, 1, 1.2e-3);

        modal.step();
        double Hm0 = modal.computeDiscreteEnergy();
        double maxRelErrM = 0.0;
        for (int n = 0; n < 24000; ++n) {
            modal.step();
            double H = modal.computeDiscreteEnergy();
            maxRelErrM = std::max(maxRelErrM, std::abs(H - Hm0) / std::max(1e-30, Hm0));
        }
        allPass &= assertNear(
            "Modal-SAV lossless nonlinear+collision |dH/H0| < 1e-11",
            maxRelErrM < 1e-11,
            "H0=" + fmtSci(Hm0) + " J, maxRelErr=" + fmtSci(maxRelErrM));

        // 1D: Modal-SAV damped monotonic
        mcfg.enableDamping = true;
        mcfg.enableBarriers = false;
        modal.init(elecSet[0], fs, mcfg);
        modal.setInitialModeDisplacement(0, 0, 2.0e-3);
        modal.step();
        double HmPrev = modal.computeDiscreteEnergy();
        double maxIncM = 0.0;
        for (int n = 0; n < 24000; ++n) {
            modal.step();
            double H = modal.computeDiscreteEnergy();
            maxIncM = std::max(maxIncM, H - HmPrev);
            HmPrev = H;
        }
        allPass &= assertNear(
            "Modal-SAV damped energy monotonic dH <= 1e-13",
            maxIncM <= 1e-13 && HmPrev < Hm0,
            "H_end=" + fmtSci(HmPrev) + " J, maxStepInc=" + fmtSci(maxIncM));
    }

    // =========================================================================
    // TEST 2: Pitch & Euler-Bernoulli Inharmonicity FFT Check
    // =========================================================================
    std::cout << "\n[Test 2] Pitch & Inharmonicity FFT Verification (Plain G3, B = "
              << fmtSci(elecSet[3].inharmonicityB()) << ")\n";
    {
        const auto& g3 = elecSet[3];
        const double B = g3.inharmonicityB();
        auto analyticalFn = [&](int n) {
            return n * g3.f0 * std::sqrt((1.0 + B * n * n) / (1.0 + B));
        };

        const int numSamples = 65536;
        ModalSavString modal;
        ModalSavString::Config mcfg;
        mcfg.enableNonlinearity = false;
        mcfg.enableBarriers = false;
        modal.init(g3, fs, mcfg);
        modal.triggerPluck(makePluckPreset(PluckStyle::StiffPick, 0.35, 0.87, true));

        std::vector<double> sigModal(numSamples);
        for (int n = 0; n < numSamples; ++n) {
            modal.step();
            sigModal[n] = modal.rigidBridgeForce(0);
        }

        for (int partial : {1, 5, 10, 15}) {
            double fExact = analyticalFn(partial);
            double fModal = findPeakHz(sigModal, fs, fExact, 25.0);
            double centsModal = 1200.0 * std::log2(fModal / fExact);
            allPass &= assertNear(
                "Modal-SAV partial #" + std::to_string(partial) + " within +/-0.5 cents",
                std::abs(centsModal) < 0.5,
                "exact=" + std::to_string(fExact) + " Hz, measured=" + std::to_string(fModal) +
                " Hz (" + std::to_string(centsModal) + " cents)");
        }
    }

    // =========================================================================
    // TEST 3: Fret Collision / Buzz Stability & Live +4 Semitone Bend Sweep
    // =========================================================================
    std::cout << "\n[Test 3] Fret Collision / Buzz Stability & +4 Semitone Bend Sweep\n";
    {
        auto lowActionE2 = elecSet[0];
        lowActionE2.actionAt12th = 1.2e-3;
        lowActionE2.calibrate();

        const int nSweep = static_cast<int>(fs * 1.5);
        FdtdSavString fdtd;
        fdtd.init(lowActionE2, fs);
        fdtd.setFret(5, 1.0);
        fdtd.triggerPluck(makePluckPreset(PluckStyle::StiffPick, 1.0, 0.85, true));
        bool fdtdOk = true; double fdtdPeak = 0.0;
        for (int n = 0; n < nSweep; ++n) {
            double bend = 2.0 * (1.0 - std::cos(kTwoPi * (n / fs) / 1.5));
            fdtd.setBendSemitones(bend);
            fdtd.step();
            double f = fdtd.rigidBridgeForce(0);
            if (!std::isfinite(f)) { fdtdOk = false; break; }
            fdtdPeak = std::max(fdtdPeak, std::abs(f));
        }
        allPass &= assertNear("FDTD-SAV fret+buzz+4-semitone bend sweep",
                              fdtdOk && fdtdPeak > 0.1 && fdtdPeak < 500.0,
                              "peakBridgeForce=" + std::to_string(fdtdPeak) + " N");

        ModalSavString modal;
        modal.init(lowActionE2, fs);
        modal.setFret(5, 1.0);
        modal.triggerPluck(makePluckPreset(PluckStyle::StiffPick, 1.0, 0.85, true));
        bool modalOk = true; double modalPeak = 0.0;
        for (int n = 0; n < nSweep; ++n) {
            double bend = 2.0 * (1.0 - std::cos(kTwoPi * (n / fs) / 1.5));
            modal.setBendSemitones(bend);
            modal.step();
            double f = modal.rigidBridgeForce(0);
            if (!std::isfinite(f)) { modalOk = false; break; }
            modalPeak = std::max(modalPeak, std::abs(f));
        }
        allPass &= assertNear("Modal-SAV fret+buzz+4-semitone bend sweep",
                              modalOk && modalPeak > 0.1 && modalPeak < 500.0,
                              "peakBridgeForce=" + std::to_string(modalPeak) + " N");
    }

    // =========================================================================
    // TEST 4: Christensen-Vistisen Low-Frequency Triplet (Invariant #1)
    // =========================================================================
    std::cout << "\n[Test 4] Christensen-Vistisen LF Coupled Resonator (SPD & A0/T(1,1)/B(1,1) Peaks)\n";
    {
        AcousticBody body;
        body.init(InstrumentType::ClassicalSpruce, fs);
        allPass &= assertNear(
            "Christensen-Vistisen stiffness matrix K_LF is strictly SPD (+S_p Delta_p)",
            body.lowFreqTriplet().isStiffnessSPD(),
            "K00=" + std::to_string(body.lowFreqTriplet().K[0][0]) +
            ", K01=" + std::to_string(body.lowFreqTriplet().K[0][1]));

        // Impulse test LF triplet directly
        auto lf = body.lowFreqTriplet();
        lf.reset();
        const int nImp = 65536;
        // Driving-point (top) velocity impulse response -> mobility Y(f) = sum v[n] e^{-j w n k} / F
        std::vector<double> ir(nImp, 0.0);
        const double fImp = 100.0;
        for (int n = 0; n < nImp; ++n) {
            lf.prepareFree();
            lf.finishStep((n == 0) ? fImp : 0.0);
            ir[n] = lf.v[0];
        }
        auto mobilityAbs = [&](double fHz) {
            double re = 0.0, im = 0.0;
            for (int n = 0; n < nImp; ++n) {
                const double ph = kTwoPi * fHz * n / fs;
                re += ir[n] * std::cos(ph); im -= ir[n] * std::sin(ph);
            }
            return std::hypot(re, im) / fImp;
        };
        // Table I modes 1, 2, 4: (f Hz, zeta, modal mass kg). Peak mobility of a mode = 1/(2 m zeta w)
        const double tab[3][3] = {{89.4, 0.015, 0.40}, {182.6, 0.0182, 0.08}, {310.2, 0.0089, 0.47}};
        std::string det;
        bool ok = true;
        for (const auto& t : tab) {
            const double fPk = findPeakHz(ir, fs, t[0], 20.0);
            const double yPk = mobilityAbs(fPk);
            const double yTab = 1.0 / (2.0 * t[2] * t[1] * kTwoPi * t[0]);
            ok &= std::abs(fPk - t[0]) < 1.5 && std::abs(yPk / yTab - 1.0) < 0.10;
            det += std::to_string(fPk) + " Hz |Y|/|Y_tab|=" + std::to_string(yPk / yTab) + "; ";
        }
        allPass &= assertNear(
            "LF triplet matches Debut & Antunes Table I modes 1, 2, 4 (f within 1.5 Hz, peak mobility 1/(2 m zeta w) within 10%)",
            ok, det);
    }

    // =========================================================================
    // TEST 5: 6-String Joint Passive Bridge Coupling & Sympathetic Resonance
    // =========================================================================
    std::cout << "\n[Test 5] 6-String Joint Bridge Solve & Sympathetic Resonance\n";
    {
        GuitarEngine eng;
        eng.init(InstrumentType::ClassicalSpruce, hostFs, StringSolverType::ModalSav);
        // Pluck ONLY open low E2 (string 0) — strings 1..5 are completely untouched!
        eng.pluckString(0, makePluckPreset(PluckStyle::FingerNail, 0.9, 0.82, true));

        double peakL = 0.0, peakR = 0.0;
        bool finiteOk = true;
        for (int i = 0; i < static_cast<int>(hostFs * 0.5); ++i) {
            double l = 0.0, r = 0.0;
            eng.stepHostSample(l, r);
            if (!std::isfinite(l) || !std::isfinite(r)) { finiteOk = false; break; }
            peakL = std::max(peakL, std::abs(l));
            peakR = std::max(peakR, std::abs(r));
        }
        // Check sympathetic energy transferred into untouched open high E4 (string 5, 2 octaves up!)
        double e0 = eng.stringEnergy(0);
        double e5 = eng.stringEnergy(5);
        // Subtract gauge epsilon offset (0.5 * 2 * eps = eps = 1e-4)
        double sympExcess = e5 - 1.0e-4;
        allPass &= assertNear(
            "6-string joint bridge stays passive/finite and excites sympathetic resonance on unplucked E4",
            finiteOk && peakL > 1e-3 && peakR > 1e-3 && sympExcess > 1e-11,
            "peakL=" + fmtSci(peakL) + ", E_string0=" + fmtSci(e0 - 1e-4) +
            " J, E_sympathetic_E4=" + fmtSci(sympExcess) + " J");
    }

    // =========================================================================
    // TEST 6: Electric Guitar Path (ZDF RLC Peak, Tone Roll-off & Pickup Nonlinearity)
    // =========================================================================
    std::cout << "\n[Test 6] Clean Electric Path (ZDF RLC Resonance & Nonlinear Faraday Pickup)\n";
    {
        ElectricPath strat, lesPaul;
        strat.init(InstrumentType::ElectricStrat, fs);
        lesPaul.init(InstrumentType::ElectricLesPaulPAF, fs);

        // Scan resonant peak frequency of Strat (250k, 2.4H) vs PAF (500k, 4.6H)
        auto findResPeak = [](const ElectricPath& ep) {
            double bestF = 0.0, bestM = -1.0;
            for (double f = 500.0; f <= 8000.0; f += 50.0) {
                double m = ep.circuitMagnitudeAtHz(f);
                if (m > bestM) { bestM = m; bestF = f; }
            }
            return std::pair<double, double>{bestF, bestM};
        };

        strat.setKnobs(1.0, 1.0);
        lesPaul.setKnobs(1.0, 1.0);
        auto [fStrat, mStrat] = findResPeak(strat);
        auto [fPaf, mPaf] = findResPeak(lesPaul);

        // Tone knob roll-off check at 4 kHz
        double m4kBright = strat.circuitMagnitudeAtHz(4000.0);
        strat.setKnobs(1.0, 0.15);
        double m4kDark = strat.circuitMagnitudeAtHz(4000.0);
        double toneDropDb = 20.0 * std::log10(std::max(1e-12, m4kBright / std::max(1e-12, m4kDark)));

        allPass &= assertNear(
            "Strat peak > PAF peak (typical 3.5-5.0 kHz vs 2.0-3.5 kHz) and Tone knob rolls off highs",
            fStrat > fPaf && fStrat >= 3200.0 && fStrat <= 5500.0 &&
            fPaf >= 1800.0 && fPaf <= 3600.0 && toneDropDb > 10.0,
            "fStrat=" + std::to_string(fStrat) + " Hz, fPAF=" + std::to_string(fPaf) +
            " Hz, toneDrop@4kHz=" + std::to_string(toneDropDb) + " dB");

        // Horton/Paiva nonlinear pickup harmonic check: pure 200 Hz vertical sinusoid -> must generate 2nd harmonic (400 Hz)!
        const auto& pu = strat.pickup(0);
        const int nSin = 16384;
        std::vector<double> emfV(nSin), emfH(nSin);
        const double fTest = 200.0;
        const double amp = 1.0e-3; // 1 mm excursion
        for (int n = 0; n < nSin; ++n) {
            double t = n / fs;
            double y = amp * std::sin(kTwoPi * fTest * t);
            double v = amp * kTwoPi * fTest * std::cos(kTwoPi * fTest * t);
            emfV[n] = ElectricPath::computeStringEmf(pu, y, v, 0.0, 0.0, 1.0);
            emfH[n] = ElectricPath::computeStringEmf(pu, 0.0, 0.0, y, v, 1.0);
        }
        double v1 = magAtHz(emfV, fs, 200.0);
        double v2 = magAtHz(emfV, fs, 400.0);
        double h2 = magAtHz(emfH, fs, 400.0); // Horizontal motion is symmetric -> fundamental is doubled (2*f)!
        double h1 = magAtHz(emfH, fs, 200.0);
        double v2ndDb = 20.0 * std::log10(v2 / std::max(1e-15, v1));
        allPass &= assertNear(
            "Nonlinear pickup generates even 2nd harmonic in vertical & frequency doubling in horizontal",
            v2 > 0.05 * v1 && h2 > 10.0 * h1,
            "V_2nd/1st=" + std::to_string(v2ndDb) + " dB, H_2nd/1st=" + std::to_string(h2 / std::max(1e-15, h1)));
    }

    // =========================================================================
    // TEST 7: Real-Time CPU Benchmark (Full 6-String Engine @ 48 kHz host / 96 kHz phys)
    // =========================================================================
    std::cout << "\n[Test 7] Full 6-String Real-Time CPU Benchmark (1.0 s stereo @ 48 kHz host / 96 kHz internal)\n";
    {
        const int nHost = static_cast<int>(hostFs); // 48,000 host stereo frames = 1.0 s

        // 7A: Full Acoustic Classical (6 coupled Modal-SAV + joint bridge solve + LF triplet + 55-mode body)
        GuitarEngine acEng;
        acEng.init(InstrumentType::ClassicalSpruce, hostFs, StringSolverType::ModalSav);
        PerformanceLayer perfAc;
        perfAc.init(hostFs);
        perfAc.strumChord(acEng, {0, 2, 2, 1, 0, 0}, true, 24.0, 0.85, PluckStyle::FingerNail);

        double acSink = 0.0;
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < nHost; ++i) {
            perfAc.tick(acEng);
            double l = 0.0, r = 0.0;
            acEng.stepHostSample(l, r);
            acSink += l + r;
        }
        auto t1 = std::chrono::steady_clock::now();
        double acMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

        // 7B: Full Clean Electric Strat (6 coupled Modal-SAV + 12x12 joint solve + structural bank + nonlinear pickups + ZDF RLC)
        GuitarEngine elEng;
        elEng.init(InstrumentType::ElectricStrat, hostFs, StringSolverType::ModalSav);
        PerformanceLayer perfEl;
        perfEl.init(hostFs);
        perfEl.strumChord(elEng, {0, 2, 2, 1, 0, 0}, true, 20.0, 0.85, PluckStyle::MediumPick);

        double elSink = 0.0;
        auto t2 = std::chrono::steady_clock::now();
        for (int i = 0; i < nHost; ++i) {
            perfEl.tick(elEng);
            double l = 0.0, r = 0.0;
            elEng.stepHostSample(l, r);
            elSink += l + r;
        }
        auto t3 = std::chrono::steady_clock::now();
        double elMs = std::chrono::duration<double, std::milli>(t3 - t2).count();

        std::cout << std::fixed << std::setprecision(2);
        std::cout << "  Full Acoustic Engine (Modal-SAV + 55-mode body): "
                  << acMs << " ms / 1000 ms (" << (acMs / 10.0) << "% of 1 CPU core) [ok=" << std::isfinite(acSink) << "]\n";
        std::cout << "  Full Electric Engine (Modal-SAV + Pickup + RLC): "
                  << elMs << " ms / 1000 ms (" << (elMs / 10.0) << "% of 1 CPU core) [ok=" << std::isfinite(elSink) << "]\n";

        allPass &= assertNear(
            "Both full 6-string engines run well under real-time (<300 ms / 30% of 1 core)",
            acMs < 300.0 && elMs < 300.0 && std::isfinite(acSink) && std::isfinite(elSink),
            "Acoustic=" + std::to_string(acMs) + " ms, Electric=" + std::to_string(elMs) + " ms");
    }

    // =========================================================================
    // TEST 8: Long-Duration Multi-Chord Fretting + Bend + Hammer-On Stability Audit
    // =========================================================================
    std::cout << "\n[Test 8] Multi-Chord Fretting (incl. Fret 1), Hammer-On & Bend Audio Stability Audit\n";
    {
        GuitarEngine eng;
        eng.init(InstrumentType::ClassicalSpruce, hostFs, StringSolverType::ModalSav);
        PerformanceLayer perf;
        perf.init(hostFs);

        const int nFrames = static_cast<int>(hostFs * 3.0);
        double peak = 0.0, sumSq = 0.0;
        bool finiteOk = true;
        for (int i = 0; i < nFrames; ++i) {
            double t = i / hostFs;
            if (i == 100)            perf.strumChord(eng, { 0, 2, 2, 1, 0, 0}, true, 24.0, 0.85, PluckStyle::FingerNail);
            else if (i == 36000)     perf.strumChord(eng, {-1, 0, 2, 2, 1, 0}, true, 22.0, 0.85, PluckStyle::FingerNail);
            else if (i == 72000)     perf.strumChord(eng, { 1, 3, 3, 2, 1, 1}, true, 25.0, 0.88, PluckStyle::FingerNail); // Full F barre chord (fret 1!)
            else if (i == 105000)    eng.setFret(4, 3, 1.0); // Hammer-on B3 fret 1 -> 3
            if (t >= 2.25 && t <= 2.90) {
                eng.setBendSemitones(4, 2.0 * std::sin(kPi * (t - 2.25) / 0.65));
            }
            perf.tick(eng);
            double l = 0.0, r = 0.0;
            eng.stepHostSample(l, r);
            if (!std::isfinite(l) || !std::isfinite(r)) { finiteOk = false; break; }
            peak = std::max(peak, std::max(std::abs(l), std::abs(r)));
            sumSq += 0.5 * (l * l + r * r);
        }
        double rms = std::sqrt(sumSq / nFrames);
        double crestDb = 20.0 * std::log10(std::max(1e-12, peak / std::max(1e-12, rms)));
        allPass &= assertNear(
            "3.0 s E -> Am -> F barre + hammer-on + bend stays bounded with healthy crest factor (<32 dB)",
            finiteOk && peak > 1.0 && peak < 2000.0 && crestDb < 32.0,
            "peak=" + std::to_string(peak) + ", rms=" + std::to_string(rms) +
            ", crest=" + std::to_string(crestDb) + " dB");
    }

    // =========================================================================
    // TEST 9: High E4 String Regression Sweep (All 5 Instruments x Frets 0..15)
    // =========================================================================
    std::cout << "\n[Test 9] High E4 String Full Fret Sweep Across All 5 Instruments (Regression)\n";
    {
        int failedCases = 0;
        double maxPeakAll = 0.0;
        for (int inst = 0; inst < 5; ++inst) {
            GuitarEngine eng;
            eng.init(static_cast<InstrumentType>(inst), hostFs, StringSolverType::ModalSav);
            for (int fret : {0, 1, 4, 6, 8, 10, 12, 15}) {
                eng.reset();
                eng.setFret(5, fret, 1.0);
                eng.pluckString(5, makePluckPreset(PluckStyle::StiffPick, 0.95, 0.84, true));
                for (int i = 0; i < 16000; ++i) { // 0.33 s per fret
                    double l = 0.0, r = 0.0;
                    eng.stepHostSample(l, r);
                    if (!std::isfinite(l) || !std::isfinite(r) || std::abs(l) > 1e5) {
                        ++failedCases;
                        break;
                    }
                    maxPeakAll = std::max(maxPeakAll, std::max(std::abs(l), std::abs(r)));
                }
            }
        }
        allPass &= assertNear(
            "High E4 string stays strictly finite & bounded across all 5 presets x frets 0..15",
            failedCases == 0 && maxPeakAll > 1.0 && maxPeakAll < 1e5,
            "failedCases=" + std::to_string(failedCases) + ", maxPeak=" + std::to_string(maxPeakAll));
    }

    // =========================================================================
    // TEST 10: Coupled String + Body Passivity (both solvers, acoustic & electric)
    //   With break-angle forcing off and damping on, total mechanical energy of
    //   6 strings + body must be non-increasing at every step once the pluck ends.
    // =========================================================================
    std::cout << "\n[Test 10] Coupled 6-String + Body Passivity (total energy non-increasing)\n";
    {
        for (int inst : {0, 3}) {
            for (auto solver : {StringSolverType::ModalSav, StringSolverType::FdtdSav}) {
                GuitarEngine eng;
                eng.init(static_cast<InstrumentType>(inst), hostFs, solver);
                eng.setBreakAngleForcing(false);
                eng.pluckString(0, makePluckPreset(PluckStyle::StiffPick, 0.9, 0.85, true));
                eng.pluckString(3, makePluckPreset(PluckStyle::StiffPick, 0.7, 0.80, false));
                double l = 0.0, r = 0.0;
                for (int n = 0; n < static_cast<int>(0.02 * fs); ++n) eng.stepPhysicsTick(l, r);
                double ePrev = eng.totalMechanicalEnergy();
                const double e0 = ePrev;
                double maxRelInc = 0.0;
                for (int n = 0; n < static_cast<int>(0.25 * fs); ++n) {
                    eng.stepPhysicsTick(l, r);
                    double e = eng.totalMechanicalEnergy();
                    maxRelInc = std::max(maxRelInc, (e - ePrev) / e0);
                    ePrev = e;
                }
                const char* sName = (solver == StringSolverType::ModalSav) ? "Modal" : "FDTD";
                allPass &= assertNear(
                    std::string(inst == 0 ? "Classical " : "Electric ") + sName +
                        ": coupled energy non-increasing (max rel. step increase < 1e-12)",
                    maxRelInc < 1e-12 && ePrev < e0,
                    "E0=" + fmtSci(e0) + " J, E_end=" + fmtSci(ePrev) + " J, maxRelInc=" + fmtSci(maxRelInc));
            }
        }
    }

    // =========================================================================
    // TEST 11: Fretted Pitch vs 12-TET (D&A note the stiff fret constraint sets tuning)
    // =========================================================================
    std::cout << "\n[Test 11] Fretted Pitch: time-domain modal SAV vs exact continuous-string eigenvalue\n";
    {
        // Reference: the same continuous model (hinged stiff string, rigid bridge, point fret
        // spring k_F1 and finger-pad spring k_Fj; Debut & Antunes 2020 Fig. 12), solved exactly.
        // The springs are a rank-2 update of the diagonal modal stiffness, so the eigenfrequencies
        // are the roots of the 2x2 secular determinant det(I + Kd Phi^T (D - mu w^2)^{-1} Phi) = 0,
        // summed over 20000 modes (no truncation in practice).
        // NOTE: the reference is NOT 12-TET. A point constraint on a continuous stiff string keeps
        // the slope continuous across the fret, so the dead segment rotationally restrains the
        // speaking length (a partly clamped end) while nut and saddle are hinged: fretted notes
        // are sharp by O(sqrt(EI/T)/L_f), ~2-4 cents on a wound E2. It is a consequence of the
        // model's boundary conditions; it is reported but not asserted away.
        auto exactFrettedHz = [](const StringParams& p, int fret, double kF, double kP, double guessHz) {
            const int Nref = 20000;
            const double L = p.length, mu = p.linearDensity, T = p.tension, EI = p.bendingStiffness;
            const double xf = p.fretPosition(fret);
            const double xprev = (fret > 1) ? p.fretPosition(fret - 1) : 0.0;
            const double xfin = xf - std::min(6.0e-3, 0.30 * (xf - xprev));
            std::vector<double> d(Nref), a1(Nref), a2(Nref);
            const double nrm = std::sqrt(2.0 / L);
            for (int m = 0; m < Nref; ++m) {
                const double pm = (m + 1) * kPi / L;
                d[m] = T * pm * pm + EI * pm * pm * pm * pm;
                a1[m] = nrm * std::sin(pm * xf);
                a2[m] = nrm * std::sin(pm * xfin);
            }
            auto det = [&](double fHz) {
                const double lam = mu * (kTwoPi * fHz) * (kTwoPi * fHz);
                double s11 = 0.0, s12 = 0.0, s22 = 0.0;
                for (int m = 0; m < Nref; ++m) {
                    const double r = 1.0 / (d[m] - lam);
                    s11 += a1[m] * a1[m] * r; s12 += a1[m] * a2[m] * r; s22 += a2[m] * a2[m] * r;
                }
                return (1.0 + kF * s11) * (1.0 + kP * s22) - kF * kP * s12 * s12;
            };
            double lo = guessHz * std::pow(2.0, -30.0 / 1200.0), hi = guessHz * std::pow(2.0, 30.0 / 1200.0);
            double dlo = det(lo), dhi = det(hi);
            if (dlo * dhi > 0.0) return -1.0;
            for (int it = 0; it < 60; ++it) {
                const double mid = 0.5 * (lo + hi);
                const double dm = det(mid);
                if (dm * dlo <= 0.0) { hi = mid; } else { lo = mid; dlo = dm; }
            }
            return 0.5 * (lo + hi);
        };
        for (int si : {0, 5}) {
            for (int fret : {1, 5, 9}) {
                const auto& sp = elecSet[si];
                const double target = sp.f0 * std::pow(2.0, fret / 12.0);
                const int nS = 131072;
                ModalSavString::Config c0;
                double ref = -1.0;
                auto measure = [&](bool staticCorr) {
                    ModalSavString m;
                    ModalSavString::Config c;
                    c.enableNonlinearity = false;
                    c.enableBarriers = false;
                    c.staticCorrection = staticCorr;
                    m.init(sp, fs, c);
                    if (ref < 0.0) ref = exactFrettedHz(m.params(), fret, c.fretK, c.padK, target);
                    m.setFret(fret, 1.0);
                    for (int n = 0; n < 4000; ++n) m.step(); // let the finger settle
                    m.triggerPluck(makePluckPreset(PluckStyle::StiffPick, 0.3, 0.85, true));
                    std::vector<double> sig(nS);
                    for (int n = 0; n < nS; ++n) { m.step(); sig[n] = m.rigidBridgeForce(0); }
                    return findPeakHz(sig, fs, target, 0.04 * target);
                };
                const double fSim = measure(true);
                const double fRaw = measure(false);
                const double cVsRef = 1200.0 * std::log2(fSim / ref);
                const double cRawVsRef = 1200.0 * std::log2(fRaw / ref);
                const double cRefVsTet = 1200.0 * std::log2(ref / target);
                allPass &= assertNear(
                    "Modal " + sp.name + " fret " + std::to_string(fret) + " within +/-0.5 cents of the exact model eigenfrequency",
                    ref > 0.0 && std::abs(cVsRef) < 0.5,
                    std::to_string(cVsRef) + " cents (no static correction: " + std::to_string(cRawVsRef)
                        + "); exact model vs 12-TET: " + std::to_string(cRefVsTet) + " cents");
            }
        }
    }

    // =========================================================================
    // TEST 12: High E4 Fret Sweep with the FDTD Solver (fret/pad springs vs CFL)
    // =========================================================================
    std::cout << "\n[Test 12] High E4 Fret Sweep, FDTD-SAV Solver (all 5 instruments)\n";
    {
        int failedCases = 0;
        double maxPeakAll = 0.0;
        for (int inst = 0; inst < 5; ++inst) {
            GuitarEngine eng;
            eng.init(static_cast<InstrumentType>(inst), hostFs, StringSolverType::FdtdSav);
            for (int fret : {0, 1, 5, 12}) {
                eng.reset();
                eng.setFret(5, fret, 1.0);
                eng.pluckString(5, makePluckPreset(PluckStyle::StiffPick, 0.95, 0.84, true));
                for (int i = 0; i < 9600; ++i) {
                    double l = 0.0, r = 0.0;
                    eng.stepHostSample(l, r);
                    if (!std::isfinite(l) || !std::isfinite(r) || std::abs(l) > 1e5) { ++failedCases; break; }
                    maxPeakAll = std::max(maxPeakAll, std::max(std::abs(l), std::abs(r)));
                }
            }
        }
        allPass &= assertNear("FDTD E4 stays finite & bounded across 5 presets x frets {0,1,5,12}",
                              failedCases == 0 && maxPeakAll > 1e-3 && maxPeakAll < 1e5,
                              "failedCases=" + std::to_string(failedCases) + ", maxPeak=" + std::to_string(maxPeakAll));
    }

    allPass &= runPaperCalibrationTests(hostFs, fs);

    std::cout << "\n===============================================================\n";
    std::cout << (allPass ? "ALL MILESTONE 1, 2 & 3 PHYSICS TESTS PASSED!\n" : "SOME TESTS FAILED!\n");
    return allPass ? 0 : 1;
}
