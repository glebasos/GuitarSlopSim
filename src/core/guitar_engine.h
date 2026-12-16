#pragma once

#include "acoustic_body.h"
#include "electric_path.h"
#include "fdtd_sav_string.h"
#include "guitar_types.h"
#include "modal_sav_string.h"
#include "pluck_exciter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace pg {

// Simple 2-stage biquad low-pass anti-aliasing decimator (96 kHz -> 48 kHz, fc = 20 kHz)
class Decimator2x {
public:
    void init(double physFs) {
        // 4th-order Butterworth low-pass at 0.215 * physFs (~20.6 kHz at 96 kHz)
        constexpr double Q[2] = {0.54119610, 1.30656296};
        double fc = 0.215 * physFs;
        double w0 = kTwoPi * fc / physFs;
        double cw = std::cos(w0), sw = std::sin(w0);
        for (int s = 0; s < 2; ++s) {
            double alpha = sw / (2.0 * Q[s]);
            double a0 = 1.0 + alpha;
            b0_[s] = ((1.0 - cw) * 0.5) / a0;
            b1_[s] = (1.0 - cw) / a0;
            b2_[s] = ((1.0 - cw) * 0.5) / a0;
            a1_[s] = (-2.0 * cw) / a0;
            a2_[s] = (1.0 - alpha) / a0;
            z1_[s] = z2_[s] = 0.0;
        }
    }

    void reset() {
        for (int s = 0; s < 2; ++s) z1_[s] = z2_[s] = 0.0;
    }

    double filter(double x) {
        double y = x;
        for (int s = 0; s < 2; ++s) {
            double out = b0_[s] * y + z1_[s];
            z1_[s] = b1_[s] * y - a1_[s] * out + z2_[s];
            z2_[s] = b2_[s] * y - a2_[s] * out;
            y = out;
        }
        return y;
    }

private:
    double b0_[2]{}, b1_[2]{}, b2_[2]{}, a1_[2]{}, a2_[2]{};
    double z1_[2]{}, z2_[2]{};
};

// Full 6-String Coupled Physical Guitar Engine (Shared Core + Dual Output Paths)
class GuitarEngine {
public:
    static constexpr int kNumBridgeCh = kNumStrings * 2;

    void init(InstrumentType instrument,
              double hostSampleRate = 48000.0,
              StringSolverType solver = StringSolverType::ModalSav) {
        instrument_ = instrument;
        hostFs_ = hostSampleRate;
        physFs_ = 2.0 * hostSampleRate;
        solver_ = solver;

        // 1. Select calibrated physical string set
        if (instrument == InstrumentType::ClassicalSpruce ||
            instrument == InstrumentType::ClassicalCedar) {
            stringParams_ = makeClassicalNylonSet();
            isElectric_ = false;
        } else if (instrument == InstrumentType::AcousticDreadnought) {
            stringParams_ = makeAcousticSteelSet();
            isElectric_ = false;
        } else {
            stringParams_ = makeElectricSteelSet();
            isElectric_ = true;
        }

        // 2. Initialize 6 strings (with rigidBridge = false for joint 12x12 bridge solve!)
        for (int s = 0; s < kNumStrings; ++s) {
            FdtdSavString::Config fcfg;
            fcfg.rigidBridge = false;
            fcfg.enableNonlinearity = true;
            fcfg.enableBarriers = true;
            fcfg.enableDamping = true;
            fdtdStrings_[s].init(stringParams_[s], physFs_, fcfg);

            ModalSavString::Config mcfg;
            mcfg.rigidBridge = false;
            mcfg.enableNonlinearity = true;
            mcfg.enableBarriers = true;
            mcfg.enableDamping = true;
            mcfg.maxFreqHz = 11500.0;
            mcfg.maxModes = 72;
            modalStrings_[s].init(stringParams_[s], physFs_, mcfg);
        }

        // 3. Initialize active output path (Path A Acoustic or Path B Electric)
        if (!isElectric_) {
            acousticBody_.init(instrument, physFs_);
        } else {
            electricPath_.init(instrument, physFs_);
            rebuildPickupWeights();
        }

        // 4. Initialize anti-aliasing 2x decimators & pre-factor 12x12 Cholesky cache
        decimL_.init(physFs_);
        decimR_.init(physFs_);
        choleskyValid_ = false;
        masterGain_ = isElectric_ ? 2.4 : 0.85;
    }

    void reset() {
        for (int s = 0; s < kNumStrings; ++s) {
            fdtdStrings_[s].resetState();
            modalStrings_[s].resetState();
        }
        acousticBody_.reset();
        electricPath_.reset();
        decimL_.reset();
        decimR_.reset();
    }

    // String controls
    void setFret(int stringIdx, int fret, double press01 = 1.0) {
        if (stringIdx < 0 || stringIdx >= kNumStrings) return;
        if (solver_ == StringSolverType::ModalSav)
            modalStrings_[stringIdx].setFret(fret, press01);
        else
            fdtdStrings_[stringIdx].setFret(fret, press01);
    }

    void setBendSemitones(int stringIdx, double semitones) {
        if (stringIdx < 0 || stringIdx >= kNumStrings) return;
        if (solver_ == StringSolverType::ModalSav)
            modalStrings_[stringIdx].setBendSemitones(semitones);
        else
            fdtdStrings_[stringIdx].setBendSemitones(semitones);
    }

    void setPalmMute(int stringIdx, double mute01) {
        if (stringIdx < 0 || stringIdx >= kNumStrings) return;
        if (solver_ == StringSolverType::ModalSav)
            modalStrings_[stringIdx].setPalmMute(mute01);
        else
            fdtdStrings_[stringIdx].setPalmMute(mute01);
    }

    void setAllPalmMute(double mute01) {
        for (int s = 0; s < kNumStrings; ++s) setPalmMute(s, mute01);
    }

    void pluckString(int stringIdx, const PluckEvent& ev) {
        if (stringIdx < 0 || stringIdx >= kNumStrings) return;
        if (solver_ == StringSolverType::ModalSav)
            modalStrings_[stringIdx].triggerPluck(ev);
        else
            fdtdStrings_[stringIdx].triggerPluck(ev);
    }

    // Electric-specific controls
    void setPickupSelector(ElectricPath::PickupSelector sel) {
        electricPath_.setSelector(sel);
    }
    void setElectricKnobs(double volume01, double tone01) {
        electricPath_.setKnobs(volume01, tone01);
    }

    // Advance one HOST sample (runs 2 internal 96 kHz physics steps + anti-aliased decimation)
    void stepHostSample(double& outL, double& outR) {
        double filtL = 0.0, filtR = 0.0;
        for (int os = 0; os < 2; ++os) {
            double pL = 0.0, pR = 0.0;
            stepPhysicsTick(pL, pR);
            filtL = decimL_.filter(pL);
            filtR = decimR_.filter(pR);
        }
        outL = filtL * masterGain_;
        outR = filtR * masterGain_;
    }

    // Single internal 96 kHz coupled physics step (exposed for unit tests & diagnostics)
    void stepPhysicsTick(double& outL, double& outR) {
        std::array<double, kNumBridgeCh> vFreeS{};
        std::array<double, kNumBridgeCh> alphaS{};
        std::array<double, kNumStrings> deltaT{};

        // 1. Prepare all 6 strings (free bridge velocities + mobilities + tension fluctuation)
        for (int s = 0; s < kNumStrings; ++s) {
            if (solver_ == StringSolverType::ModalSav) {
                auto prep = modalStrings_[s].prepareStep();
                vFreeS[s] = prep.vFree[0];
                vFreeS[kNumStrings + s] = prep.vFree[1];
                alphaS[s] = prep.alpha[0];
                alphaS[kNumStrings + s] = prep.alpha[1];
                deltaT[s] = prep.deltaTension;
            } else {
                auto prep = fdtdStrings_[s].prepareStep();
                vFreeS[s] = prep.vFree[0];
                vFreeS[kNumStrings + s] = prep.vFree[1];
                alphaS[s] = prep.alpha[0];
                alphaS[kNumStrings + s] = prep.alpha[1];
                deltaT[s] = prep.deltaTension;
            }
        }

        // 2. Prepare body/structure free bridge velocities & mobility matrix G_B
        std::array<double, kNumBridgeCh> vFreeB{};
        const auto& G = isElectric_ ? electricPath_.bridgeMobility() : acousticBody_.bridgeMobility();
        if (isElectric_) {
            vFreeB = electricPath_.prepareFreeVelocities();
        } else {
            vFreeB = acousticBody_.prepareFreeVelocities();
        }

        // 3. Joint 12x12 strictly passive bridge solve: (diag(alphaS) + G_B) * F_coup = vFreeS - vFreeB
        //    Uses cached Cholesky factor L when alphaS is unchanged (zero sqrt per sample!)
        std::array<double, kNumBridgeCh> rhs{};
        bool alphaChanged = !choleskyValid_;
        for (int i = 0; i < kNumBridgeCh; ++i) {
            rhs[i] = vFreeS[i] - vFreeB[i];
            if (std::abs(alphaS[i] - lastAlpha_[i]) > 1e-12) alphaChanged = true;
        }
        if (alphaChanged) {
            lastAlpha_ = alphaS;
            factorSPD12x12(G, alphaS, choleskyL_);
            choleskyValid_ = true;
        }
        std::array<double, kNumBridgeCh> fCoup{};
        solveCholesky12x12(choleskyL_, rhs, fCoup);

        // 4. Finish all 6 strings with solved bridge reaction forces
        for (int s = 0; s < kNumStrings; ++s) {
            if (solver_ == StringSolverType::ModalSav) {
                modalStrings_[s].finishStep(fCoup[s], fCoup[kNumStrings + s]);
            } else {
                fdtdStrings_[s].finishStep(fCoup[s], fCoup[kNumStrings + s]);
            }
        }

        // 5. Add saddle break-angle forcing from dynamic tension Delta_T(t) (Section 2.2)
        //    F_break_V = Delta_T * sin(psi), F_break_H = 0.18 * Delta_T * cos(psi)
        std::array<double, kNumBridgeCh> fBody = fCoup;
        for (int s = 0; s < kNumStrings; ++s) {
            double psi = stringParams_[s].breakAngleRad;
            fBody[s] += deltaT[s] * std::sin(psi);
            fBody[kNumStrings + s] += 0.18 * deltaT[s] * std::cos(psi);
        }

        // 6. Advance output path
        if (!isElectric_) {
            acousticBody_.finishStep(fBody, outL, outR);
        } else {
            electricPath_.finishBridgeStep(fBody);
            double vEmfTotal = 0.0;
            const auto mix = electricPath_.pickupMixWeights();
            for (int puIdx = 0; puIdx < 3; ++puIdx) {
                if (mix[puIdx] <= 1e-6) continue;
                const auto& pu = electricPath_.pickup(puIdx);
                for (int s = 0; s < kNumStrings; ++s) {
                    double yV = 0.0, vV = 0.0, yH = 0.0, vH = 0.0;
                    if (solver_ == StringSolverType::ModalSav) {
                        const auto& w = modalPickupWeights_[puIdx][s];
                        modalStrings_[s].weightedDispAndVel(0, w, yV, vV);
                        modalStrings_[s].weightedDispAndVel(1, w, yH, vH);
                    } else {
                        // 3-point Gaussian aperture sampling on FDTD grid
                        double xPu = pu.posNorm * stringParams_[s].length;
                        double d = 0.5 * pu.humbuckerSpacing;
                        auto sampleCoil = [&](double xc) {
                            double sig = pu.apertureW / 2.355;
                            double yv = 0.5 * fdtdStrings_[s].displacementAt(0, xc)
                                      + 0.25 * fdtdStrings_[s].displacementAt(0, xc - sig)
                                      + 0.25 * fdtdStrings_[s].displacementAt(0, xc + sig);
                            double vv = 0.5 * fdtdStrings_[s].velocityAt(0, xc)
                                      + 0.25 * fdtdStrings_[s].velocityAt(0, xc - sig)
                                      + 0.25 * fdtdStrings_[s].velocityAt(0, xc + sig);
                            double yh = 0.5 * fdtdStrings_[s].displacementAt(1, xc)
                                      + 0.25 * fdtdStrings_[s].displacementAt(1, xc - sig)
                                      + 0.25 * fdtdStrings_[s].displacementAt(1, xc + sig);
                            double vh = 0.5 * fdtdStrings_[s].velocityAt(1, xc)
                                      + 0.25 * fdtdStrings_[s].velocityAt(1, xc - sig)
                                      + 0.25 * fdtdStrings_[s].velocityAt(1, xc + sig);
                            yV += yv; vV += vv; yH += yh; vH += vh;
                        };
                        if (d > 1e-4) {
                            sampleCoil(xPu - d);
                            sampleCoil(xPu + d);
                            yV *= 0.5; vV *= 0.5; yH *= 0.5; vH *= 0.5;
                        } else {
                            sampleCoil(xPu);
                        }
                    }
                    // Ferromagnetic string core area scaling (wound strings have slightly stronger magnetic signature)
                    double magScale = 0.75 + 0.50 * (stringParams_[s].coreRadius / 0.216e-3);
                    vEmfTotal += mix[puIdx] * ElectricPath::computeStringEmf(pu, yV, vV, yH, vH, magScale);
                }
            }
            double vOut = electricPath_.processCircuitSample(vEmfTotal);
            outL = vOut;
            outR = vOut;
        }
    }

    const AcousticBody& acousticBody() const { return acousticBody_; }
    const ElectricPath& electricPath() const { return electricPath_; }
    const std::array<StringParams, kNumStrings>& stringParams() const { return stringParams_; }
    double stringEnergy(int s) const {
        if (s < 0 || s >= kNumStrings) return 0.0;
        return (solver_ == StringSolverType::ModalSav)
            ? modalStrings_[s].computeDiscreteEnergy()
            : fdtdStrings_[s].computeDiscreteEnergy();
    }
    bool isElectric() const { return isElectric_; }
    InstrumentType instrument() const { return instrument_; }
    StringSolverType solver() const { return solver_; }

private:
    void rebuildPickupWeights() {
        for (int puIdx = 0; puIdx < 3; ++puIdx) {
            const auto& pu = electricPath_.pickup(puIdx);
            for (int s = 0; s < kNumStrings; ++s) {
                double xPu = pu.posNorm * stringParams_[s].length;
                modalPickupWeights_[puIdx][s] =
                    modalStrings_[s].buildPickupWeights(xPu, pu.apertureW, pu.humbuckerSpacing);
            }
        }
    }

    // Pre-factor 12x12 SPD Cholesky L * L^T = G + diag(alpha)
    static void factorSPD12x12(const std::array<std::array<double, kNumBridgeCh>, kNumBridgeCh>& G,
                               const std::array<double, kNumBridgeCh>& diagAlpha,
                               double L[kNumBridgeCh][kNumBridgeCh]) {
        for (int i = 0; i < kNumBridgeCh; ++i) {
            for (int j = 0; j < kNumBridgeCh; ++j) L[i][j] = 0.0;
            for (int j = 0; j <= i; ++j) {
                double sum = G[i][j] + ((i == j) ? diagAlpha[i] : 0.0);
                for (int k = 0; k < j; ++k) sum -= L[i][k] * L[j][k];
                L[i][j] = (i == j) ? std::sqrt(std::max(1e-30, sum)) : (sum / L[j][j]);
            }
        }
    }

    static void solveCholesky12x12(const double L[kNumBridgeCh][kNumBridgeCh],
                                   const std::array<double, kNumBridgeCh>& b,
                                   std::array<double, kNumBridgeCh>& x) {
        double y[kNumBridgeCh]{};
        for (int i = 0; i < kNumBridgeCh; ++i) {
            double sum = b[i];
            for (int k = 0; k < i; ++k) sum -= L[i][k] * y[k];
            y[i] = sum / L[i][i];
        }
        for (int i = kNumBridgeCh - 1; i >= 0; --i) {
            double sum = y[i];
            for (int k = i + 1; k < kNumBridgeCh; ++k) sum -= L[k][i] * x[k];
            x[i] = sum / L[i][i];
        }
    }

    double choleskyL_[kNumBridgeCh][kNumBridgeCh]{};
    std::array<double, kNumBridgeCh> lastAlpha_{};
    bool choleskyValid_ = false;

    InstrumentType instrument_ = InstrumentType::ClassicalSpruce;
    StringSolverType solver_ = StringSolverType::ModalSav;
    bool isElectric_ = false;
    double hostFs_ = 48000.0;
    double physFs_ = 96000.0;
    double masterGain_ = 1.0;

    std::array<StringParams, kNumStrings> stringParams_{};
    std::array<FdtdSavString, kNumStrings> fdtdStrings_{};
    std::array<ModalSavString, kNumStrings> modalStrings_{};

    AcousticBody acousticBody_{};
    ElectricPath electricPath_{};
    std::array<std::array<std::vector<double>, kNumStrings>, 3> modalPickupWeights_{};

    Decimator2x decimL_{}, decimR_{};
};

} // namespace pg
