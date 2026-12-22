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
        std::array<double, AcousticBody::kMaxBridgeCh> fAntisym{};
        fAntisym[0] = -10.0; fAntisym[5] = 10.0; // excite T(2,1) cross-dipole strongly
        std::array<double, AcousticBody::kMaxBridgeCh> fZero{};
        for (int n = 0; n < nDir; ++n) {
            body->prepareFreeVelocities();
            body->finishStep((n == 0) ? fAntisym : fZero, pFront[n], pSide[n]);
        }
        const double t21Front = magAtHz(pFront, fs, 229.9);
        const double t21Side  = magAtHz(pSide,  fs, 229.9);

        body->setVirtualMics({1.0, 0.0, 0.0}, {-1.0, 0.0, 0.0});
        body->reset();
        std::vector<double> pFrontLF(nDir), pRearLF(nDir);
        std::array<double, AcousticBody::kMaxBridgeCh> fSym{};
        for (int s = 0; s < kStdStrings; ++s) fSym[s] = 5.0;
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

    // =========================================================================
    // TEST 17: Perov et al. (2016) Table I Pickup Harmonic Ratios & 13th-Harmonic Spatial Null
    // =========================================================================
    std::cout << "\n[Test 17] Perov et al. (2016) Pickup Harmonic Ratios & 13th-Harmonic Spatial Nulling\n";
    {
        auto elec = makeElectricSteelSet();
        StringParams sp = elec[0]; // Low E2 (82.41 Hz) so harmonics 1..14 stay well below 1.5 kHz
        sp.length = 0.643;         // Perov et al. (2016) exact string scale length L = 64.3 cm
        sp.calibrate();

        // Pickup at x_m = 14.8 cm from bridge => x_pu = L - 0.148 = 0.495 m (13 * 14.8 / 64.3 = 2.9922 ~ 3)
        const double xm = 0.148;
        const double xPu = sp.length - xm;
        const double apertureW = 4.0e-3;

        // 17A: Quasi-static triangular center pluck (Perov et al. Eq. 2: released from triangular
        //      rest profile at fret 12, x_p = L/2) -> even harmonics suppressed, odd follow Faraday 1/n scaling
        auto strA = std::make_unique<ModalSavString>();
        ModalSavString::Config cfg;
        cfg.enableNonlinearity = false;
        cfg.enableBarriers = false;
        cfg.rigidBridge = true;
        strA->init(sp, fs, cfg);
        auto wPu = strA->buildPickupWeights(xPu, apertureW, 0.0);

        const double xpMid = 0.5 * sp.length;
        for (int m = 0; m < strA->numModes(); ++m) {
            const int nMode = m + 1;
            const double amp = 1.0e-3 * std::sin(nMode * kPi * xpMid / sp.length) / (nMode * nMode);
            strA->setInitialModeDisplacement(0, m, amp);
        }

        const int nRec = 65536;
        std::vector<double> vMid(nRec, 0.0);
        for (int n = 0; n < nRec; ++n) {
            strA->step();
            vMid[n] = strA->weightedVelocity(0, wPu); // linear Faraday EMF ~ v(x_pu)
        }
        const double m1 = magAtHz(vMid, fs, sp.f0);
        const double m2 = magAtHz(vMid, fs, 2.0 * sp.f0);
        const double m3 = magAtHz(vMid, fs, 3.0 * sp.f0);
        const double evenSuppDb = 20.0 * std::log10(std::max(1e-12, m2) / std::max(1e-12, m1));
        const double theory3 = std::abs(std::sin(3.0 * kPi * xm / sp.length) / (3.0 * std::sin(kPi * xm / sp.length)));
        const double meas3 = m3 / std::max(1e-12, m1);

        // 17B: Bridge-side pluck (x_p = 0.85 L) -> 13th harmonic sits right on pickup node (3*lambda/2)
        auto strB = std::make_unique<ModalSavString>();
        strB->init(sp, fs, cfg);
        PluckEvent evBr = makePluckPreset(PluckStyle::StiffPick, 0.25, 0.85, true);
        evBr.angleRad = 0.0;
        evBr.widthM = 2.0e-3;
        strB->triggerPluck(evBr);

        std::vector<double> vBr(nRec, 0.0);
        for (int n = 0; n < nRec; ++n) {
            strB->step();
            vBr[n] = strB->weightedVelocity(0, wPu);
        }
        // Account for slight inharmonicity B on partials 12, 13, 14
        const double B = sp.inharmonicityB();
        auto fPartial = [&](int k) { return k * sp.f0 * std::sqrt(1.0 + B * k * k); };
        const double h12 = magAtHz(vBr, fs, fPartial(12));
        const double h13 = magAtHz(vBr, fs, fPartial(13));
        const double h14 = magAtHz(vBr, fs, fPartial(14));
        const double nullRatio = h13 / std::max(1e-15, std::sqrt(h12 * h14));
        const double nullDb = 20.0 * std::log10(std::max(1e-12, nullRatio));

        allPass &= assertNear(
            "Perov center pluck suppresses 2nd harmonic (<-20 dB), matches 3rd Faraday ratio, and x_m=14.8cm nulls 13th (<-18 dB)",
            evenSuppDb < -20.0 && std::abs(meas3 - theory3) / theory3 < 0.25 && nullDb < -18.0,
            "2nd/1st=" + std::to_string(evenSuppDb) + " dB, V3/V1=" + std::to_string(meas3) +
            " (theory " + std::to_string(theory3) + "), 13thNull=" + std::to_string(nullDb) + " dB");
    }

    // =========================================================================
    // TEST 18: Lahdevaara (2014) Table 3.1 Horizontal Even Harmonics & Steel Pitch Glide
    // =========================================================================
    std::cout << "\n[Test 18] Lahdevaara (2014) Table 3.1 H-Harmonic Distortion & Steel vs Nylon Pitch Glide\n";
    {
        // 18A: Table 3.1 horizontal centerline sweep a = 0.1, 1.1, 2.1, 3.1 mm
        auto ep = std::make_unique<ElectricPath>();
        ep->init(InstrumentType::ElectricStrat, fs);
        const auto& pu = ep->pickup(0);
        constexpr double ampsMm[4] = {0.1, 1.1, 2.1, 3.1};
        double r42[4]{}, r62[4]{}, maxOddRatio = 0.0;
        const int nSin = 16384;
        std::vector<double> emf(nSin);
        for (int k = 0; k < 4; ++k) {
            const double a = ampsMm[k] * 1.0e-3;
            for (int n = 0; n < nSin; ++n) {
                double t = n / fs;
                double y = a * std::sin(kTwoPi * 200.0 * t);
                double v = a * kTwoPi * 200.0 * std::cos(kTwoPi * 200.0 * t);
                emf[n] = ElectricPath::computeStringEmf(pu, 0.0, 0.0, y, v, 1.0);
            }
            const double m1 = magAtHz(emf, fs, 200.0);
            const double m2 = magAtHz(emf, fs, 400.0);
            const double m3 = magAtHz(emf, fs, 600.0);
            const double m4 = magAtHz(emf, fs, 800.0);
            const double m6 = magAtHz(emf, fs, 1200.0);
            maxOddRatio = std::max({maxOddRatio, m1 / std::max(1e-15, m2), m3 / std::max(1e-15, m2)});
            r42[k] = m4 / std::max(1e-15, m2);
            r62[k] = m6 / std::max(1e-15, m2);
        }
        const bool mono4 = (r42[0] < 0.005) && (r42[0] < r42[1]) && (r42[1] < r42[2]) && (r42[2] < r42[3]) && (r42[3] > 0.15);
        const bool mono6 = (r62[0] < 1e-4) && (r62[1] < r62[2]) && (r62[2] < r62[3]) && (r62[3] > 0.02);
        allPass &= assertNear(
            "Lahdevaara Table 3.1: H centerline kills odd harmonics and f4/f2, f6/f2 grow monotonically (0.1->3.1 mm)",
            maxOddRatio < 1e-4 && mono4 && mono6,
            "maxOdd=" + fmtSci(maxOddRatio) + ", f4/f2=[" + std::to_string(r42[0]) + "," +
            std::to_string(r42[1]) + "," + std::to_string(r42[2]) + "," + std::to_string(r42[3]) +
            "], f6/f2@3.1mm=" + std::to_string(r62[3]));

        // 18B: Hard-pluck tension pitch glide (steel ~6 mm vs nylon ~6 mm, Lahdevaara Ch. 2 pp. 123-128)
        auto measurePitchGlideCents = [&](const StringParams& sp, double peakCenterDispM) {
            auto str = std::make_unique<ModalSavString>();
            ModalSavString::Config cfg;
            cfg.enableNonlinearity = true;
            cfg.enableBarriers = false;
            cfg.enableDamping = true;
            cfg.rigidBridge = true;
            str->init(sp, fs, cfg);
            // Mode 0 center displacement is sqrt(2/L) * q0 => q0 = peakCenterDispM / sqrt(2/L)
            const double q0 = peakCenterDispM / std::sqrt(2.0 / sp.length);
            str->setInitialModeDisplacement(0, 0, q0);
            // Measure mean period over first 6 zero-crossings (initial glide) vs nominal f0
            const int nMax = static_cast<int>(0.06 * fs);
            double prev = str->modalAmplitude(0, 0);
            std::vector<double> crossings;
            for (int n = 1; n < nMax && crossings.size() < 12; ++n) {
                str->step();
                double cur = str->modalAmplitude(0, 0);
                if (prev <= 0.0 && cur > 0.0) {
                    double frac = -prev / std::max(1e-30, cur - prev);
                    crossings.push_back((n - 1 + frac) / fs);
                }
                prev = cur;
            }
            if (crossings.size() < 4) return 0.0;
            const double meanPeriod = (crossings[3] - crossings[0]) / 3.0;
            const double fInit = 1.0 / meanPeriod;
            return 1200.0 * std::log2(fInit / sp.f0);
        };
        auto elec = makeElectricSteelSet();
        auto nyl = makeClassicalNylonSet();
        const double steelGlide = measurePitchGlideCents(elec[3], 6.0e-3); // Electric G3 @ 6 mm
        const double nylonGlide = measurePitchGlideCents(nyl[3],  6.0e-3); // Classical nylon G3 @ 6 mm
        allPass &= assertNear(
            "Lahdevaara Ch. 2 pitch glide: hard-plucked steel (+15..+65c) glides >3x higher than nylon at 6 mm",
            steelGlide >= 15.0 && steelGlide <= 65.0 && nylonGlide > 0.5 && steelGlide > 3.0 * nylonGlide,
            "steelGlide=+" + std::to_string(steelGlide) + " cents, nylonGlide=+" + std::to_string(nylonGlide) + " cents");
    }

    // =========================================================================
    // TEST 19: Meyer (1983) 19-Criteria 1/3-Octave Spectral Balance (6 Spherical Directions)
    // =========================================================================
    std::cout << "\n[Test 19] Meyer (1983) 1/3-Octave Spectral Balance (Delta_L1000 <= 6 dB over 6 Directions)\n";
    {
        auto evalDeltaL1000 = [&](InstrumentType inst) {
            auto body = std::make_unique<AcousticBody>();
            body->init(inst, fs);
            const int nImp = 32768;
            const Vec3 pairs[3][2] = {
                {{ 1.0,  0.0,  0.0}, {-1.0,  0.0,  0.0}},
                {{ 0.0,  1.0,  0.0}, { 0.0, -1.0,  0.0}},
                {{ 0.0,  0.0,  1.0}, { 0.0,  0.0, -1.0}},
            };
            std::array<double, AcousticBody::kMaxBridgeCh> fSym{}, fZero{};
            for (int s = 0; s < kStdStrings; ++s) fSym[s] = 5.0;

            std::vector<double> pwr(nImp / 2, 0.0);
            for (int p = 0; p < 3; ++p) {
                body->setVirtualMics(pairs[p][0], pairs[p][1]);
                body->reset();
                std::vector<std::complex<double>> bufL(nImp), bufR(nImp);
                for (int n = 0; n < nImp; ++n) {
                    double l = 0.0, r = 0.0;
                    body->prepareFreeVelocities();
                    body->finishStep((n == 0) ? fSym : fZero, l, r);
                    bufL[n] = {l, 0.0};
                    bufR[n] = {r, 0.0};
                }
                fft(bufL);
                fft(bufR);
                for (int k = 1; k < nImp / 2; ++k) {
                    pwr[k] += (std::norm(bufL[k]) + std::norm(bufR[k])) / 6.0;
                }
            }

            const double df = fs / static_cast<double>(nImp);
            const double halfOct = std::pow(2.0, 1.0 / 6.0);
            auto bandDb = [&](double fc) {
                const int kLo = std::max(1, static_cast<int>(std::ceil((fc / halfOct) / df)));
                const int kHi = std::min(nImp / 2 - 1, static_cast<int>(std::floor((fc * halfOct) / df)));
                double sum = 0.0;
                for (int k = kLo; k <= kHi; ++k) sum += pwr[k];
                return 10.0 * std::log10(std::max(1e-30, sum));
            };
            constexpr double lowMidBands[12] = {80, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800, 1000};
            constexpr double highBands[5]    = {1250, 1600, 2000, 2500, 3150};
            double meanLM = 0.0, meanHi = 0.0;
            for (double fc : lowMidBands) meanLM += bandDb(fc) / 12.0;
            for (double fc : highBands)   meanHi += bandDb(fc) / 5.0;
            return meanLM - meanHi;
        };

        const double dLClassic = evalDeltaL1000(InstrumentType::ClassicalSpruce);
        const double dLDread   = evalDeltaL1000(InstrumentType::AcousticDreadnought);
        allPass &= assertNear(
            "Meyer Delta_L1000 (mean 80-1000 Hz - mean 1250-3150 Hz) <= 6 dB on Classical & Dreadnought",
            dLClassic <= 6.0 && dLClassic >= -12.0 && dLDread <= 6.0 && dLDread >= -12.0,
            "Classical Delta_L1000=" + std::to_string(dLClassic) + " dB, Dreadnought Delta_L1000=" + std::to_string(dLDread) + " dB");
    }

    // =========================================================================
    // TEST 20: Horizontal Dipole Energy-Sink Coupling & Electric Neck Mobility
    // =========================================================================
    std::cout << "\n[Test 20] Horizontal Dipole Coupling (Perry/Wright) & Electric Neck Mobility (Yudasaka 2025)\n";
    {
        // 20A-1: Perry Y_xy / Y_xx cross-admittance at T(2,1) (229.9 Hz) and T(2,2) (544.2 Hz)
        auto bodyH = std::make_unique<AcousticBody>();
        bodyH->init(InstrumentType::ClassicalSpruce, fs, true);
        const int nDir = 32768;
        std::vector<double> vV0(nDir, 0.0), vH0(nDir, 0.0);
        std::array<double, AcousticBody::kMaxBridgeCh> fImp{}, fZero{};
        fImp[0] = 10.0; // vertical impulse on Low E2 saddle
        for (int n = 0; n < nDir; ++n) {
            auto vf = bodyH->prepareFreeVelocities();
            double l = 0.0, r = 0.0;
            bodyH->finishStep((n == 0) ? fImp : fZero, l, r);
            vV0[n] = vf[0];
            vH0[n] = vf[kStdStrings + 0];
        }
        const double yRatioT21 = magAtHz(vH0, fs, 229.9) / std::max(1e-15, magAtHz(vV0, fs, 229.9));
        const double yRatioT22 = magAtHz(vH0, fs, 544.2) / std::max(1e-15, magAtHz(vV0, fs, 544.2));

        // 20A-2: Wright Ch. 6.3.3 V->H transfer near T(2,1) + strict passivity + CPU cost
        auto runVPluckHDisp = [&](bool hCoup, double& outMaxRelInc, double& outMs) {
            auto eng = std::make_unique<GuitarEngine>();
            eng->init(InstrumentType::ClassicalSpruce, hostFs, StringSolverType::ModalSav);
            eng->setHorizontalBridgeCoupling(hCoup, true);
            eng->setBreakAngleForcing(false);
            // Fret A2 (string 1) at fret 13 (Bb3 = 233.1 Hz, right beside T(2,1) = 229.9 Hz)
            // or open B3 (string 4, 246.9 Hz, strong phi_V = +0.70 on T(2,1)); use open B3 for exact passivity!
            PluckEvent ev = makePluckPreset(PluckStyle::StiffPick, 0.9, 0.82, true);
            ev.angleRad = 0.0; // Strictly vertical pluck (zero horizontal excitation force)
            eng->pluckString(4, ev);

            double l = 0.0, r = 0.0;
            for (int n = 0; n < static_cast<int>(0.02 * fs); ++n) eng->stepPhysicsTick(l, r);

            double ePrev = eng->totalMechanicalEnergy();
            const double e0 = std::max(1e-30, ePrev);
            outMaxRelInc = 0.0;
            double hRmsSq = 0.0;
            const int nMeas = static_cast<int>(0.25 * fs);
            auto t0 = std::chrono::steady_clock::now();
            for (int n = 0; n < nMeas; ++n) {
                eng->stepPhysicsTick(l, r);
                double e = eng->totalMechanicalEnergy();
                outMaxRelInc = std::max(outMaxRelInc, (e - ePrev) / e0);
                ePrev = e;
                double yh = eng->modalString(4).modalAmplitude(1, 0);
                hRmsSq += yh * yh;
            }
            auto t1 = std::chrono::steady_clock::now();
            outMs = std::chrono::duration<double, std::milli>(t1 - t0).count() * (1.0 / 0.25); // scaled to 1.0 s
            return std::sqrt(hRmsSq / nMeas);
        };

        double relIncRigid = 0.0, msRigid = 0.0, relIncH = 0.0, msH = 0.0;
        const double hDispRigid = runVPluckHDisp(false, relIncRigid, msRigid);
        const double hDispCoup  = runVPluckHDisp(true,  relIncH,     msH);
        allPass &= assertNear(
            "Horizontal dipole coupling: Y_xy/Y_xx > 0.35 at T(2,1) & T(2,2), induces H motion from pure V pluck, passive (<1e-12)",
            yRatioT21 > 0.35 && yRatioT22 > 0.35 && hDispCoup > 1e-6 && hDispRigid < 1e-12 &&
            relIncH < 1e-12 && msH < 350.0,
            "Yxy/Yxx(T21)=" + std::to_string(yRatioT21) + ", (T22)=" + std::to_string(yRatioT22) +
            ", H_rms=" + fmtSci(hDispCoup) + " (rigid " + fmtSci(hDispRigid) + "), maxRelInc=" +
            fmtSci(relIncH) + ", 1s_CPU=" + std::to_string(msH) + " ms (vs 6x6 " + std::to_string(msRigid) + " ms)");

        // 20A-3: Toggling H coupling mid-note glides (no body reset, no click) and stays passive.
        //   Classical, open B3 sounding; toggle on at 0.10 s and off at 0.30 s. Compared with the
        //   same note left untoggled, the largest output second difference (a click detector) in
        //   each 30 ms window after a toggle may not grow by more than 1.5x; energy never rises.
        {
            const double tOn = 0.10, tOff = 0.30, tEnd = 0.50;
            auto runToggle = [&](int mode /*0 none, 1 glide, 2 snap*/, double& maxRelInc, double& maxD2On,
                                 double& maxD2Off, double& eEnd, double& gainEnd) {
                auto eng = std::make_unique<GuitarEngine>();
                eng->init(InstrumentType::ClassicalSpruce, hostFs, StringSolverType::ModalSav);
                eng->setBreakAngleForcing(false);
                PluckEvent ev = makePluckPreset(PluckStyle::StiffPick, 0.9, 0.82, true);
                eng->pluckString(4, ev);
                double l = 0.0, r = 0.0, y1 = 0.0, y2 = 0.0;
                for (int n = 0; n < static_cast<int>(0.02 * fs); ++n) { eng->stepPhysicsTick(l, r); y2 = y1; y1 = l; }
                double ePrev = eng->totalMechanicalEnergy();
                const double e0 = std::max(1e-30, ePrev);
                maxRelInc = maxD2On = maxD2Off = 0.0;
                const int nOn = static_cast<int>(tOn * fs), nOff = static_cast<int>(tOff * fs);
                const int nWin = static_cast<int>(0.03 * fs), nEnd = static_cast<int>(tEnd * fs);
                for (int n = static_cast<int>(0.02 * fs); n < nEnd; ++n) {
                    if (mode != 0 && n == nOn) eng->setHorizontalBridgeCoupling(true, mode == 2);
                    if (mode != 0 && n == nOff) eng->setHorizontalBridgeCoupling(false, mode == 2);
                    eng->stepPhysicsTick(l, r);
                    const double e = eng->totalMechanicalEnergy();
                    maxRelInc = std::max(maxRelInc, (e - ePrev) / e0);
                    ePrev = e;
                    const double d2 = std::abs(l - 2.0 * y1 + y2);
                    y2 = y1; y1 = l;
                    if (n >= nOn && n < nOn + nWin) maxD2On = std::max(maxD2On, d2);
                    if (n >= nOff && n < nOff + nWin) maxD2Off = std::max(maxD2Off, d2);
                }
                eEnd = ePrev;
                gainEnd = eng->horizontalBridgeGain();
            };
            double riRef, d2OnRef, d2OffRef, eRef, gRef;
            double riG, d2OnG, d2OffG, eG, gG;
            double riS, d2OnS, d2OffS, eS, gS;
            runToggle(0, riRef, d2OnRef, d2OffRef, eRef, gRef);
            runToggle(1, riG, d2OnG, d2OffG, eG, gG);
            runToggle(2, riS, d2OnS, d2OffS, eS, gS);
            const double clickOn = d2OnG / std::max(1e-30, d2OnRef);
            const double clickOff = d2OffG / std::max(1e-30, d2OffRef);
            allPass &= assertNear(
                "H coupling toggled on/off mid-note glides: no click (<1.5x untoggled), passive (<1e-12), gain back to exactly 0, body not reset",
                clickOn < 1.5 && clickOff < 1.5 && riG < 1e-12 && gG == 0.0 && eG > 0.5 * eRef,
                "click on " + std::to_string(clickOn) + "x / off " + std::to_string(clickOff) +
                    "x (instant switch: " + std::to_string(d2OnS / std::max(1e-30, d2OnRef)) + "x / " +
                    std::to_string(d2OffS / std::max(1e-30, d2OffRef)) + "x), maxRelInc=" + fmtSci(riG) +
                    ", E_end/E_untoggled=" + std::to_string(eG / std::max(1e-30, eRef)));
        }

        // 20B: neck mobility at the nut and frets (Yudasaka et al. 2025, bank in measured_guitar.h)
        auto elec = makeElectricSteelSet();
        const NeckMobilitySpec neck = ElectricPath::makeNeckMobility(InstrumentType::ElectricStrat);

        // 20B-1: lossless string + neck, pluck at 45 deg (both polarisations, full coupling, Kirchhoff-Carrier
        //        and fret contacts on): the discrete energy is constant, open (nut) and fretted
        auto losslessDrift = [&](int str, int fret) {
            auto st = std::make_unique<ModalSavString>();
            ModalSavString::Config c;
            c.enableDamping = false;
            st->init(elec[str], fs, c);
            st->setNeckMobility(neck);
            st->setFret(fret, 1.0);
            for (int n = 0; n < 30000; ++n) st->step();
            PluckEvent ev = makePluckPreset(PluckStyle::StiffPick, 0.75, 0.80, true);
            ev.angleRad = 0.25 * kPi;
            st->triggerPluck(ev);
            for (int n = 0; n < 6000; ++n) st->step();
            auto energy = [&] { return st->computeDiscreteEnergy() + st->pointSpringEnergy(); };
            const double e0 = energy();
            double drift = 0.0;
            for (int n = 0; n < 48000; ++n) { st->step(); drift = std::max(drift, std::abs(energy() - e0) / e0); }
            return drift;
        };
        double drift = 0.0;
        for (int fret : {0, 2, 9}) for (int str : {0, 3}) drift = std::max(drift, losslessDrift(str, fret));
        allPass &= assertNear("Neck modes at nut and frets, V-H coupled: lossless energy constant (<1e-10)",
                              drift < 1e-10, "max relative drift=" + fmtSci(drift));

        // 20B-2: extra decay of a partial = 2 f1 Z0 Re Y(f) (weakly terminated ideal string), with Y
        //        summed from the bank: an independent check of the coupling at the nut and at frets
        auto conductance = [&](int fret, double hz) {
            double y = 0.0;
            const double w = kTwoPi * hz;
            for (int r = 0; r < neck.numModes; ++r) {
                const double wr = kTwoPi * neck.modes[r].freqHz, d = 2.0 * neck.modes[r].zeta * wr * w;
                const double a = wr * wr - w * w, psi = neck.shapeV[r][fret];
                y += psi * psi / neck.modes[r].mass * w * d / (a * a + d * d);
            }
            return y;
        };
        auto decayRate = [&](int str, int fret, int partial, bool neckOn) { // amplitude, 1/s
            auto st = std::make_unique<ModalSavString>();
            ModalSavString::Config c;
            c.enableNonlinearity = false;
            c.enableBarriers = false;
            st->init(elec[str], fs, c);
            if (neckOn) st->setNeckMobility(neck);
            st->setFret(fret, 1.0);
            for (int n = 0; n < 20000; ++n) st->step();
            PluckEvent ev = makePluckPreset(PluckStyle::StiffPick, 0.5, 0.87, true);
            ev.angleRad = 0.0;
            st->triggerPluck(ev);
            for (int n = 0; n < 9600; ++n) st->step();
            const int nWin = 48000, nGap = 28800;
            std::vector<double> early(nWin), late(nWin);
            for (int n = 0; n < nGap + nWin; ++n) {
                st->step();
                const double f = st->bridgeForce(0);
                if (n < nWin) early[n] = f;
                if (n >= nGap) late[n - nGap] = f;
            }
            const double hz = elec[str].f0 * std::exp2(fret / 12.0) * partial;
            double best = 0.0, at = hz;
            for (double f = 0.99 * hz; f < 1.02 * hz; f += 0.5) {
                const double m = magAtHz(early, fs, f);
                if (m > best) { best = m; at = f; }
            }
            return std::log(best / std::max(1e-300, magAtHz(late, fs, at))) / (nGap / fs);
        };
        struct Case { int str, fret, partial; };
        double worst = 1.0;
        std::string detail;
        for (const Case& c : {Case{0, 0, 5}, Case{3, 0, 1}, Case{0, 9, 3}, Case{4, 9, 1}}) {
            const double f1 = elec[c.str].f0 * std::exp2(c.fret / 12.0);
            const double Z0 = std::sqrt(elec[c.str].tension * elec[c.str].linearDensity);
            const double theory = 2.0 * f1 * Z0 * conductance(c.fret, c.partial * f1);
            const double sim = decayRate(c.str, c.fret, c.partial, true) - decayRate(c.str, c.fret, c.partial, false);
            const double ratio = std::max(sim / theory, theory / std::max(1e-9, sim));
            worst = std::max(worst, ratio);
            detail += "s" + std::to_string(c.str) + " f" + std::to_string(c.fret) + " m" + std::to_string(c.partial) +
                      ": " + std::to_string(sim) + " vs " + std::to_string(theory) + " 1/s; ";
        }
        allPass &= assertNear("Extra decay from the neck = 2 f1 Z0 Re Y at the nut and at frets (within 1.35x)", worst < 1.35, detail);

        // 20B-3: the paper's finding (Figs. 7 and 9) in the whole guitar: the low E loses its 175 Hz partial
        //        fast at frets 1-2 and slowly at fret 13, its ~400 Hz partial fast at frets 8-9 and
        //        slowly at fret 4; and the fretted guitar stays passive
        auto partialRate = [&](int fret, int partial, double& outMaxRelInc) {
            auto eng = std::make_unique<GuitarEngine>();
            eng->init(InstrumentType::ElectricStrat, hostFs, StringSolverType::ModalSav);
            eng->setBreakAngleForcing(false);
            for (int c = 1; c < kStdStrings; ++c) eng->setLeftHandMute(c, 1.0);
            eng->setFret(0, fret, 1.0);
            double l = 0.0, r = 0.0;
            for (int n = 0; n < 30000; ++n) eng->stepPhysicsTick(l, r);
            PluckEvent ev = makePluckPreset(PluckStyle::StiffPick, 0.4, 0.87, true);
            ev.angleRad = 0.0;
            eng->pluckString(0, ev);
            for (int n = 0; n < 9600; ++n) eng->stepPhysicsTick(l, r);
            auto totalE = [&] {
                double e = eng->totalMechanicalEnergy();
                for (int s = 0; s < kStdStrings; ++s) {
                    // incl. the constant force that balances a fretted string's rest load on the saddle
                    const ModalSavString& m = eng->modalString(s);
                    e += m.pointSpringEnergy() + m.articulation().bridgePreload() * m.bridgeDisplacement(0);
                }
                return e;
            };
            double ePrev = totalE();
            const double e0 = std::max(1e-30, ePrev);
            const int nWin = 38400, nGap = 38400;
            std::vector<double> early(nWin), late(nWin);
            for (int n = 0; n < nGap + nWin; ++n) {
                eng->stepPhysicsTick(l, r);
                const double e = totalE();
                outMaxRelInc = std::max(outMaxRelInc, (e - ePrev) / e0);
                ePrev = e;
                if (n < nWin) early[n] = eng->bridgeForce(0); else late[n - nGap] = eng->bridgeForce(0);
            }
            const double hz = eng->stringParams()[0].f0 * std::exp2(fret / 12.0) * partial;
            return std::log(magAtHz(early, fs, hz) / std::max(1e-300, magAtHz(late, fs, hz))) / (nGap / fs);
        };
        double relInc = 0.0;
        const double r2 = partialRate(2, 2, relInc), r13 = partialRate(13, 1, relInc);
        const double r9 = partialRate(9, 3, relInc), r4 = partialRate(4, 4, relInc);
        allPass &= assertNear("Low E decay map as measured: 175 Hz dies fast at fret 2, not 13; ~415 Hz at fret 9, not 4; passive (<1e-12)",
                              r2 > 2.0 * r13 && r9 > 2.0 * r4 && relInc < 1e-12,
                              "fret 2: " + std::to_string(r2) + ", fret 13: " + std::to_string(r13) + ", fret 9: " +
                                  std::to_string(r9) + ", fret 4: " + std::to_string(r4) + " 1/s, maxRelInc=" + fmtSci(relInc));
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
        auto engOwner = std::make_unique<GuitarEngine>();
        GuitarEngine& eng = *engOwner;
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

        // Best of 3 fresh 1 s runs per engine: a single run is at the mercy of OS preemption
        // (observed +/-10% run to run), the minimum is the code's own cost.
        constexpr int kBenchRuns = 3;
        auto bench = [&](InstrumentType inst, double velocity, PluckStyle style, double& sink) {
            double best = 1e30;
            for (int run = 0; run < kBenchRuns; ++run) {
                auto engOwner = std::make_unique<GuitarEngine>();
                GuitarEngine& eng = *engOwner;
                eng.init(inst, hostFs, StringSolverType::ModalSav);
                PerformanceLayer perf;
                perf.init(hostFs);
                perf.strumChord(eng, {0, 2, 2, 1, 0, 0}, true, velocity, 0.85, style);
                double runSink = 0.0;
                const auto t0 = std::chrono::steady_clock::now();
                for (int i = 0; i < nHost; ++i) {
                    perf.tick(eng);
                    double l = 0.0, r = 0.0;
                    eng.stepHostSample(l, r);
                    runSink += l + r;
                }
                const auto t1 = std::chrono::steady_clock::now();
                best = std::min(best, std::chrono::duration<double, std::milli>(t1 - t0).count());
                sink += runSink;
            }
            return best;
        };

        // 7A: Full Acoustic Classical (6 coupled Modal-SAV + joint bridge solve + LF triplet + 55-mode body)
        double acSink = 0.0;
        const double acMs = bench(InstrumentType::ClassicalSpruce, 24.0, PluckStyle::FingerNail, acSink);

        // 7B: Full Clean Electric Strat (6 coupled Modal-SAV + 12x12 joint solve + structural bank + nonlinear pickups + ZDF RLC)
        double elSink = 0.0;
        const double elMs = bench(InstrumentType::ElectricStrat, 20.0, PluckStyle::MediumPick, elSink);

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
        auto engOwner = std::make_unique<GuitarEngine>();
        GuitarEngine& eng = *engOwner;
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
            auto engOwner = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engOwner;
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
                auto engOwner = std::make_unique<GuitarEngine>();
                GuitarEngine& eng = *engOwner;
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
            auto engOwner = std::make_unique<GuitarEngine>();
            GuitarEngine& eng = *engOwner;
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
