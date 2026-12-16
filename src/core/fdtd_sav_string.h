#pragma once

#include "guitar_types.h"
#include "pluck_exciter.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace pg {

// 1D Dual-Polarization Stiff Nonlinear String using Split-Potential SAV
// (Bilbao, Ducceschi & Zama 2022, arXiv:2206.12391v2, Section 3.4 & 4.2)
//
// State layout per polarization p in {0=V (normal), 1=H (parallel)}:
//   Grid nodes l = 1..M (index i = l-1 in 0..M-1), where:
//     l = 0 (nut) is rigidly pinned: y_0 = 0
//     l = 1..M-1 are interior nodes with mass m_l = mu * h
//     l = M (index M-1) is the bridge saddle node with half-cell mass m_M = 0.5 * mu * h
//   When rigidBridge == true, node M is pinned (N_active = M - 1).
//   When rigidBridge == false, node M is free to couple jointly to the guitar body (N_active = M).
class FdtdSavString {
public:
    struct Config {
        bool enableNonlinearity = true; // Kirchhoff-Carrier (EA - T0) tension modulation
        bool enableBarriers = true;     // Unilateral Hunt-Crossley fretboard + frets
        bool enableDamping = true;      // Set false for lossless machine-precision energy tests
        bool rigidBridge = true;        // Set false when coupled to 6-string joint bridge
        double savGaugeEps = 1.0e-4;    // Regularization shift epsilon > 0 (Bilbao Eq. 17)
        double barrierK = 3.0e10;       // Hunt-Crossley contact stiffness (N / m^(alpha+1))
        double barrierAlpha = 1.5;      // Hertzian power-law exponent
        double barrierGamma = 2.0;      // Hunt-Crossley impact dissipation (s/m)
    };

    void init(const StringParams& params, double sampleRate, const Config& cfg = {}) {
        p_ = params;
        p_.calibrate();
        fs_ = sampleRate;
        k_ = 1.0 / sampleRate;
        cfg_ = cfg;

        // Bend-safe CFL grid spacing (Invariant #4: size h for max bend tension T_max)
        const double cMax = std::sqrt(p_.maxTension() / p_.linearDensity);
        const double kappa = std::sqrt(p_.bendingStiffness / p_.linearDensity);
        const double hMin = std::sqrt(0.5 * (cMax * cMax * k_ * k_ +
            std::sqrt(cMax * cMax * cMax * cMax * k_ * k_ * k_ * k_ + 16.0 * kappa * kappa * k_ * k_))) * 1.025;

        M_ = std::max(16, static_cast<int>(std::floor(p_.length / hMin)));
        h_ = p_.length / static_cast<double>(M_);
        invH_ = 1.0 / h_;
        invH2_ = invH_ * invH_;
        invH4_ = invH2_ * invH2_;

        N_ = cfg_.rigidBridge ? (M_ - 1) : M_;

        // Allocate state arrays (zero-alloc during audio processing)
        for (int pol = 0; pol < 2; ++pol) {
            q_[pol].assign(N_, 0.0);
            qPrev_[pol].assign(N_, 0.0);
            v_[pol].assign(N_, 0.0);
            g_[pol].assign(N_, 0.0);
            beta_[pol].assign(N_, 0.0);
            rhs_[pol].assign(N_, 0.0);
            v0_[pol].assign(N_, 0.0);
            w_[pol].assign(N_, 0.0);
            uBridge_[pol].assign(N_, 0.0);
            zBridge_[pol].assign(N_, 0.0);
            fExt_[pol].assign(N_, 0.0);
            cExtra_[pol].assign(N_, 0.0);
            kExtra_[pol].assign(N_, 0.0);
            yTgt_[pol].assign(N_, 0.0);
        }

        // Tridiagonal Thomas scratch buffers
        triDiag_.assign(N_, 0.0);
        triOff_.assign(N_, 0.0);
        triCPrime_.assign(N_, 0.0);
        triDPrime_.assign(N_, 0.0);

        // Node masses (interior: mu*h, bridge saddle node M: 0.5*mu*h)
        mass_.assign(N_, p_.linearDensity * h_);
        if (!cfg_.rigidBridge) {
            mass_[N_ - 1] = 0.5 * p_.linearDensity * h_;
        }

        // Precompute continuous fretboard + raised fret crowns barrier profile b_l <= 0
        barrierB_.assign(N_, 0.0);
        for (int i = 0; i < N_; ++i) {
            double x = (i + 1) * h_;
            barrierB_[i] = p_.barrierHeight(x);
        }

        // Initialize SAV scalar psi^{1/2} = sqrt(2 * (V'(0) + eps))
        psi_ = std::sqrt(2.0 * cfg_.savGaugeEps);
        bendSemitones_ = 0.0;
        effectiveTension_ = p_.tension;
        deltaTension_ = 0.0;

        // Stopping finger state
        fretTarget_ = 0;
        fingerPosX_ = 0.0;
        fingerPress_ = 0.0;
        fingerPressTarget_ = 0.0;
        palmMute_ = 0.0;
        pluck_.reset();
    }

    void resetState() {
        for (int pol = 0; pol < 2; ++pol) {
            std::fill(q_[pol].begin(), q_[pol].end(), 0.0);
            std::fill(qPrev_[pol].begin(), qPrev_[pol].end(), 0.0);
            std::fill(v_[pol].begin(), v_[pol].end(), 0.0);
        }
        psi_ = std::sqrt(2.0 * cfg_.savGaugeEps);
        deltaTension_ = 0.0;
        pluck_.reset();
    }

    // Set initial displacement shape (for analytical verification tests)
    // Initializes q^0, q^1, v^{1/2}, and psi^{1/2} consistently to 2nd order (Bilbao Eq. 28)
    void setInitialDisplacement(int pol, const std::vector<double>& y0) {
        int lim = std::min(N_, static_cast<int>(y0.size()));
        for (int i = 0; i < lim; ++i) {
            q_[pol][i] = y0[i];
            qPrev_[pol][i] = y0[i];
            v_[pol][i] = 0.0;
        }
        // Compute V'(q^0) and set exact psi^{-1/2} = sqrt(2*(V'(q^0) + eps)) for zero initial velocity
        double Vp = evaluateNonlinearPotentialAndGrad();
        psi_ = std::sqrt(2.0 * (Vp + cfg_.savGaugeEps));
    }

    void setBendSemitones(double semitones) {
        bendSemitones_ = std::clamp(semitones, -2.0, p_.maxBendSemitones);
        effectiveTension_ = p_.tension * std::pow(2.0, bendSemitones_ / 6.0);
    }

    void setFret(int fret, double press01 = 1.0) {
        fretTarget_ = std::clamp(fret, 0, kNumFrets);
        if (fretTarget_ == 0) {
            fingerPressTarget_ = 0.0;
        } else {
            // Finger sits slightly nut-side of the target fret crown
            double xf = p_.fretPosition(fretTarget_);
            double xfPrev = (fretTarget_ > 1) ? p_.fretPosition(fretTarget_ - 1) : 0.0;
            fingerPosX_ = xf - std::min(6.0e-3, 0.30 * (xf - xfPrev));
            fingerPressTarget_ = std::clamp(press01, 0.0, 1.0);
        }
    }

    void setPalmMute(double mute01) {
        palmMute_ = std::clamp(mute01, 0.0, 1.0);
    }

    void triggerPluck(const PluckEvent& ev) {
        pluck_.trigger(ev);
    }

    // Add external point force (e.g., magnetic pickup pull) before step
    void addExternalPointForce(int pol, double x, double forceN) {
        double idxF = x * invH_ - 1.0;
        int i0 = static_cast<int>(std::floor(idxF));
        double frac = idxF - i0;
        if (i0 >= 0 && i0 < N_) fExt_[pol][i0] += forceN * (1.0 - frac);
        if (i0 + 1 >= 0 && i0 + 1 < N_) fExt_[pol][i0 + 1] += forceN * frac;
    }

    // ---- Phase 1 of step: compute unconstrained velocities & bridge mobilities ----
    // Returns (vFreeV, vFreeH, alphaV, alphaH) at the bridge node (if !rigidBridge).
    struct BridgePrep {
        double vFree[2] = {0.0, 0.0};
        double A[2][2] = {{0.0, 0.0}, {0.0, 0.0}}; // v_bridge = vFree - A F (exact, incl. SAV cross-pol term)
        double deltaTension = 0.0;    // Dynamic tension fluctuation Delta T(t) (N)
    };

    BridgePrep prepareStep() {
        // Smooth finger pressure ramp (~3 ms time constant)
        const double fingerAlpha = 1.0 - std::exp(-k_ / 0.0025);
        fingerPress_ += fingerAlpha * (fingerPressTarget_ - fingerPress_);

        // Reset per-step local damping/stiffness/forces
        for (int pol = 0; pol < 2; ++pol) {
            std::fill(cExtra_[pol].begin(), cExtra_[pol].end(), 0.0);
            std::fill(kExtra_[pol].begin(), kExtra_[pol].end(), 0.0);
            // Note: external forces from previous addExternalPointForce are preserved, then cleared after use
        }

        // 1. Biomechanical pluck excitation (stick-slip force + passive re-strike contact damping)
        if (pluck_.isActive()) {
            auto ps = pluck_.step(k_);
            double xp = pluck_.event().posNorm * p_.length;
            double wp = std::max(h_, pluck_.event().widthM);
            // Compute normalized spatial distribution weights over [xp - wp, xp + wp]
            int iMin = std::max(0, static_cast<int>(std::floor((xp - wp) * invH_)) - 1);
            int iMax = std::min(N_ - 1, static_cast<int>(std::ceil((xp + wp) * invH_)) - 1);
            double wSum = 0.0;
            for (int i = iMin; i <= iMax; ++i) {
                double dx = ((i + 1) * h_) - xp;
                if (std::abs(dx) < wp) {
                    wSum += 0.5 * (1.0 + std::cos(kPi * dx / wp));
                }
            }
            if (wSum > 1e-12) {
                double invSum = 1.0 / wSum;
                for (int i = iMin; i <= iMax; ++i) {
                    double dx = ((i + 1) * h_) - xp;
                    if (std::abs(dx) < wp) {
                        double wt = 0.5 * (1.0 + std::cos(kPi * dx / wp)) * invSum;
                        fExt_[0][i] += ps.forceV * wt;
                        fExt_[1][i] += ps.forceH * wt;
                        if (cfg_.enableDamping) {
                            cExtra_[0][i] += ps.dampTouch * wt;
                            cExtra_[1][i] += ps.dampTouch * wt;
                        }
                    }
                }
            }
        }

        // 2. Stopping finger (Debut & Antunes 2020 Fig. 12 parameters): stiff fret constraint
        //    k_F1 = 1e6 N/m, c_F1 = 1 Ns/m + soft pad k = 1e4 N/m, c = 10 Ns/m behind the fret.
        //    Coefficients are TOTALS spread over a normalized window (grid-independent), and the
        //    springs are implicit & centered (mu_t.) so they never limit the time step.
        if (fretTarget_ > 0 && fingerPress_ > 1e-4) {
            const double xf = p_.fretPosition(fretTarget_);
            const double bf = p_.barrierHeight(xf);
            const double fretHalfW = std::max(1.2 * h_, 2.2e-3);
            const double padHalfW = 7.0e-3;
            auto spread = [&](double xc, double halfW, double kTot, double cTot) {
                int iMin = std::max(0, static_cast<int>(std::floor((xc - halfW) * invH_)) - 1);
                int iMax = std::min(N_ - 1, static_cast<int>(std::ceil((xc + halfW) * invH_)));
                double wSum = 0.0;
                for (int i = iMin; i <= iMax; ++i) {
                    double dx = std::abs((i + 1) * h_ - xc);
                    if (dx < halfW) wSum += 0.5 * (1.0 + std::cos(kPi * dx / halfW));
                }
                if (wSum <= 0.0) return;
                for (int i = iMin; i <= iMax; ++i) {
                    double dx = std::abs((i + 1) * h_ - xc);
                    if (dx >= halfW) continue;
                    double wt = 0.5 * (1.0 + std::cos(kPi * dx / halfW)) / wSum;
                    for (int pol = 0; pol < 2; ++pol) {
                        kExtra_[pol][i] += kTot * wt;
                        yTgt_[pol][i] = (pol == 0) ? bf : 0.0;
                        if (cfg_.enableDamping) cExtra_[pol][i] += cTot * wt;
                    }
                }
            };
            spread(xf, fretHalfW, 1.0e6 * fingerPress_, 1.0 * fingerPress_);
            spread(fingerPosX_, padHalfW, 1.0e4 * fingerPress_, 10.0 * fingerPress_);
        }

        // 3. Palm muting near the bridge: total damping of a few string wave impedances
        if (palmMute_ > 1e-4 && cfg_.enableDamping) {
            const double muteStart = p_.length - 0.038;
            const double cTot = 3.0 * palmMute_ * palmMute_ * std::sqrt(effectiveTension_ * p_.linearDensity);
            int iStart = std::max(0, static_cast<int>(std::floor(muteStart * invH_)) - 1);
            double wSum = 0.0;
            for (int i = iStart; i < N_; ++i) {
                double x = (i + 1) * h_;
                if (x >= muteStart) wSum += std::sin(kPi * std::min(1.0, (x - muteStart) / 0.038));
            }
            for (int i = iStart; i < N_ && wSum > 0.0; ++i) {
                double x = (i + 1) * h_;
                if (x >= muteStart) {
                    double wt = std::sin(kPi * std::min(1.0, (x - muteStart) / 0.038)) / wSum;
                    cExtra_[0][i] += cTot * wt;
                    cExtra_[1][i] += cTot * wt;
                }
            }
        }

        // 4. Evaluate nonlinear potential V'(q^n) and SAV vector g^n = grad V' / sqrt(2*(V'+eps))
        //    Also populates Hunt-Crossley dissipative barrier damping into cExtra_[0]
        evaluateNonlinearPotentialAndGrad();

        // Build beta = (k/2) * g^n and compute beta^T * v^{n-1/2}
        double betaDotVPrev = 0.0;
        for (int pol = 0; pol < 2; ++pol) {
            for (int i = 0; i < N_; ++i) {
                beta_[pol][i] = 0.5 * k_ * g_[pol][i];
                betaDotVPrev += beta_[pol][i] * v_[pol][i];
            }
        }

        // 5. Assemble RHS r^n = (M - k/2*C) v^{n-1/2} - k K q^n - k g^n psi^{n-1/2} - beta (beta^T v^{n-1/2}) + k fExt
        //    and solve M_d * v0 = r^n, M_d * w = beta via exact O(N) Thomas tridiagonal solver!
        const double sigma0 = cfg_.enableDamping ? p_.sigma0 : 0.0;
        const double sigma1 = cfg_.enableDamping ? p_.sigma1 : 0.0;
        const double T = effectiveTension_;
        const double EI = p_.bendingStiffness;
        const double mu = p_.linearDensity;
        // Off-diagonal coefficient of (k/2)*C = -k * mu * h * sigma1 * D2:
        // (C v)_i = 2*mu*h*sigma0*v_i - 2*mu*h*sigma1/h^2 * (v_{i-1} - 2*v_i + v_{i+1})
        //         = (2*mu*h*sigma0 + 4*mu*sigma1/h)*v_i - (2*mu*sigma1/h)*(v_{i-1} + v_{i+1})
        const double cOff = -2.0 * mu * sigma1 * invH_; // <= 0
        const double halfK = 0.5 * k_;

        double betaDotV0 = 0.0;
        double betaDotW = 0.0;

        for (int pol = 0; pol < 2; ++pol) {
            const auto& q = q_[pol];
            const auto& v = v_[pol];

            auto qAt = [&](int idx) -> double {
                if (idx < 0 || idx >= N_) return 0.0;
                return q[idx];
            };
            auto vAt = [&](int idx) -> double {
                if (idx < 0 || idx >= N_) return 0.0;
                return v[idx];
            };

            for (int i = 0; i < N_; ++i) {
                const bool isBridge = (!cfg_.rigidBridge && i == N_ - 1);
                // Linear tension stiffness (K_T q)_i
                double ktq = 0.0;
                if (!isBridge) {
                    ktq = T * invH_ * (2.0 * q[i] - qAt(i - 1) - qAt(i + 1));
                } else {
                    ktq = T * invH_ * (q[i] - qAt(i - 1));
                }
                // Linear bending stiffness (K_B q)_i = EI * h * D4 q
                // Built symmetrically from sum_{j=0}^{M-2} EI * h * (D2 q_j)^2 so K_B = K_B^T >= 0!
                auto d2 = [&](int j) -> double {
                    if (j < 0 || j >= M_ - 1) return 0.0; // D2 = 0 at nut (j=-1) and saddle (j=M-1)
                    return (qAt(j - 1) - 2.0 * qAt(j) + qAt(j + 1)) * invH2_;
                };
                double kbq = EI * h_ * (d2(i - 1) - 2.0 * d2(i) + d2(i + 1)) * invH2_;

                // Viscous damping (C v)_i
                double cDiag = 2.0 * mass_[i] * sigma0 + cExtra_[pol][i];
                double cv = cDiag * v[i];
                if (sigma1 > 0.0) {
                    if (!isBridge) {
                        double cOffL = (i > 0) ? cOff : 0.0;
                        double cOffR = (i < N_ - 1) ? cOff : 0.0;
                        // Symmetric sum of (D_- v)^2 across segments 1..M
                        double d2Coeff = (i == M_ - 2 && !cfg_.rigidBridge) ? 2.0 : 2.0;
                        cDiag += (-cOff) * d2Coeff;
                        cv = cDiag * v[i] + cOffL * vAt(i - 1) + cOffR * vAt(i + 1);
                    } else {
                        cDiag += (-cOff);
                        cv = cDiag * v[i] + cOff * vAt(i - 1);
                    }
                }

                // Centered implicit point spring: k F = -k kS (q^n - yT) - (k^2 kS / 2)(v+ - v-)
                const double kS = kExtra_[pol][i];
                rhs_[pol][i] = mass_[i] * v[i] - halfK * cv
                             - k_ * (ktq + kbq)
                             - k_ * g_[pol][i] * psi_
                             - beta_[pol][i] * betaDotVPrev
                             + k_ * fExt_[pol][i]
                             - k_ * kS * (q[i] - yTgt_[pol][i]) + 0.5 * k_ * k_ * kS * v[i];

                // Build tridiagonal M_d = M + (k/2)*C + (k^2/2) K_spring
                triDiag_[i] = mass_[i] + halfK * cDiag + 0.5 * k_ * k_ * kS;
                triOff_[i] = halfK * cOff;
            }

            // Solve M_d * v0 = rhs and M_d * w = beta
            solveTridiagonal(rhs_[pol], v0_[pol]);
            solveTridiagonal(beta_[pol], w_[pol]);

            // If bridge is coupled, also solve M_d * uBridge = e_{N-1}
            if (!cfg_.rigidBridge) {
                solveTridiagonalUnitLast(uBridge_[pol]);
            }

            for (int i = 0; i < N_; ++i) {
                betaDotV0 += beta_[pol][i] * v0_[pol][i];
                betaDotW += beta_[pol][i] * w_[pol][i];
            }
        }

        // Sherman-Morrison exact rank-1 inverse across BOTH polarizations jointly!
        const double denom = 1.0 + betaDotW;
        const double coeff = betaDotV0 / denom;

        BridgePrep prep{};
        prep.deltaTension = deltaTension_;

        for (int pol = 0; pol < 2; ++pol) {
            for (int i = 0; i < N_; ++i) {
                v0_[pol][i] -= coeff * w_[pol][i];
            }
            if (!cfg_.rigidBridge) {
                // P^{-1} e_{bridge,pol} = uBridge_pol - w (beta^T uBridge_pol)/denom  (w spans BOTH pols)
                double betaDotU = 0.0;
                for (int i = 0; i < N_; ++i) betaDotU += beta_[pol][i] * uBridge_[pol][i];
                cU_[pol] = betaDotU / denom;
                prep.vFree[pol] = v0_[pol][N_ - 1];
            }
        }
        if (!cfg_.rigidBridge) {
            for (int p = 0; p < 2; ++p)
                for (int pp = 0; pp < 2; ++pp)
                    prep.A[p][pp] = k_ * (((p == pp) ? uBridge_[p][N_ - 1] : 0.0) - w_[p][N_ - 1] * cU_[pp]);
            double off = 0.5 * (prep.A[0][1] + prep.A[1][0]);
            prep.A[0][1] = prep.A[1][0] = off;
        }
        return prep;
    }

    // ---- Phase 2 of step: apply joint bridge reaction forces & advance q, v, psi ----
    // fBridgeOnBody[pol] is the force the string exerts ON the body (so -fBridgeOnBody acts on string)
    void finishStep(double fBridgeOnBodyV = 0.0, double fBridgeOnBodyH = 0.0) {
        const double fB[2] = {fBridgeOnBodyV, fBridgeOnBodyH};
        double betaDotVSum = 0.0;

        const double mix = (!cfg_.rigidBridge) ? k_ * (fB[0] * cU_[0] + fB[1] * cU_[1]) : 0.0;
        for (int pol = 0; pol < 2; ++pol) {
            const double scale = (!cfg_.rigidBridge) ? (-k_ * fB[pol]) : 0.0;
            for (int i = 0; i < N_; ++i) {
                double vOld = v_[pol][i];
                double vNew = v0_[pol][i] + scale * uBridge_[pol][i] + mix * w_[pol][i];
                betaDotVSum += beta_[pol][i] * (vNew + vOld);
                v_[pol][i] = vNew;
                qPrev_[pol][i] = q_[pol][i];
                q_[pol][i] += k_ * vNew;
                fExt_[pol][i] = 0.0; // Clear external force accumulator for next step
            }
        }

        // Exact SAV scalar update (Bilbao Eq. 34c / 43c)
        psi_ += betaDotVSum;
    }

    // Convenience single-string standalone step (rigid bridge)
    void step() {
        prepareStep();
        finishStep(0.0, 0.0);
    }

    // Rigid-bridge reaction force exerted by string on bridge (N) when rigidBridge == true
    double rigidBridgeForce(int pol) const {
        if (N_ < 2) return 0.0;
        const auto& q = q_[pol];
        double Ttot = effectiveTension_ + (cfg_.enableNonlinearity ? deltaTension_ : 0.0);
        // -T * dy/dx|_{x=L} + EI * d^3y/dx^3|_{x=L}
        double fT = Ttot * q[N_ - 1] * invH_;
        double fB = -p_.bendingStiffness * (q[N_ - 2] - 2.0 * q[N_ - 1]) * invH2_ * invH_;
        return fT + fB;
    }

    // Read interpolated displacement & velocity at arbitrary x in [0, L] (for magnetic pickups)
    double displacementAt(int pol, double x) const {
        double idxF = x * invH_ - 1.0;
        int i0 = static_cast<int>(std::floor(idxF));
        double frac = idxF - i0;
        double y0 = (i0 >= 0 && i0 < N_) ? q_[pol][i0] : 0.0;
        double y1 = (i0 + 1 >= 0 && i0 + 1 < N_) ? q_[pol][i0 + 1] : 0.0;
        return y0 * (1.0 - frac) + y1 * frac;
    }

    double velocityAt(int pol, double x) const {
        double idxF = x * invH_ - 1.0;
        int i0 = static_cast<int>(std::floor(idxF));
        double frac = idxF - i0;
        double v0 = (i0 >= 0 && i0 < N_) ? v_[pol][i0] : 0.0;
        double v1 = (i0 + 1 >= 0 && i0 + 1 < N_) ? v_[pol][i0 + 1] : 0.0;
        return v0 * (1.0 - frac) + v1 * frac;
    }

    // Exact discrete Hamiltonian H^{n+1/2} (Bilbao et al. 2022, Eq. 37)
    // H^{n+1/2} = 1/2 v^T M v + 1/2 (q^{n+1})^T K q^n + 1/2 psi^2
    double computeDiscreteEnergy() const {
        double kin = 0.0;
        double potLin = 0.0;
        const double T = effectiveTension_;
        const double EI = p_.bendingStiffness;

        for (int pol = 0; pol < 2; ++pol) {
            const auto& q1 = q_[pol];
            const auto& q0 = qPrev_[pol];
            const auto& v = v_[pol];
            for (int i = 0; i < N_; ++i) {
                kin += 0.5 * mass_[i] * v[i] * v[i];
            }
            // 1/2 (q^{n+1})^T K_T q^n = T/(2h) * sum_{l=1..M} (q1_l - q1_{l-1})(q0_l - q0_{l-1})
            for (int l = 0; l < M_; ++l) {
                double d1 = ((l < N_) ? q1[l] : 0.0) - ((l > 0) ? q1[l - 1] : 0.0);
                double d0 = ((l < N_) ? q0[l] : 0.0) - ((l > 0) ? q0[l - 1] : 0.0);
                potLin += 0.5 * T * invH_ * d1 * d0;
            }
            // 1/2 (q^{n+1})^T K_B q^n = 1/2 * EI * h * sum_{j=0..M-2} (D2 q1_j)(D2 q0_j)
            auto at = [](const std::vector<double>& a, int idx) {
                return (idx >= 0 && idx < static_cast<int>(a.size())) ? a[idx] : 0.0;
            };
            for (int j = 0; j < M_ - 1; ++j) {
                double d2_1 = (at(q1, j - 1) - 2.0 * at(q1, j) + at(q1, j + 1)) * invH2_;
                double d2_0 = (at(q0, j - 1) - 2.0 * at(q0, j) + at(q0, j + 1)) * invH2_;
                potLin += 0.5 * EI * h_ * d2_1 * d2_0;
            }
        }
        double potSav = 0.5 * psi_ * psi_;
        return kin + potLin + potSav;
    }

    int numActiveNodes() const { return N_; }
    int numSegments() const { return M_; }
    double gridSpacing() const { return h_; }
    double deltaTension() const { return deltaTension_; }
    const StringParams& params() const { return p_; }

private:
    // Evaluates V'(q^n) = V'_KC + V'_bar >= 0 and g^n = grad V' / sqrt(2*(V' + eps))
    double evaluateNonlinearPotentialAndGrad() {
        double Vp = 0.0;
        for (int pol = 0; pol < 2; ++pol) {
            std::fill(g_[pol].begin(), g_[pol].end(), 0.0);
        }

        // A. Kirchhoff-Carrier nonlinear tension potential with exact (EA - T0) coefficient (Invariant #2)
        double eaMinusT = std::max(0.0, p_.axialStiffness - effectiveTension_);
        if (cfg_.enableNonlinearity && eaMinusT > 0.0) {
            double S = 0.0;
            for (int pol = 0; pol < 2; ++pol) {
                const auto& q = q_[pol];
                for (int l = 0; l < M_; ++l) {
                    double qR = (l < N_) ? q[l] : 0.0;
                    double qL = (l > 0) ? q[l - 1] : 0.0;
                    double slope = (qR - qL) * invH_;
                    S += 0.5 * h_ * slope * slope;
                }
            }
            Vp += (0.5 * eaMinusT / p_.length) * S * S;
            deltaTension_ = (eaMinusT / p_.length) * S;

            if (deltaTension_ > 0.0) {
                for (int pol = 0; pol < 2; ++pol) {
                    const auto& q = q_[pol];
                    for (int i = 0; i < N_; ++i) {
                        bool isBridge = (!cfg_.rigidBridge && i == N_ - 1);
                        double qL = (i > 0) ? q[i - 1] : 0.0;
                        double qR = (i + 1 < N_) ? q[i + 1] : 0.0;
                        double gradI = isBridge
                            ? deltaTension_ * invH_ * (q[i] - qL)
                            : deltaTension_ * invH_ * (2.0 * q[i] - qL - qR);
                        g_[pol][i] += gradI;
                    }
                }
            }
        } else {
            deltaTension_ = 0.0;
        }

        // B. Unilateral Hunt-Crossley fretboard & raised fret crowns barrier potential (vertical pol=0)
        if (cfg_.enableBarriers) {
            const double alpha = cfg_.barrierAlpha;
            const double invAlphaP1 = 1.0 / (alpha + 1.0);
            const double hK = h_ * cfg_.barrierK;
            for (int i = 0; i < N_; ++i) {
                double pen = barrierB_[i] - q_[0][i];
                if (pen > 0.0) {
                    double penA = (alpha == 1.5) ? (pen * std::sqrt(pen)) : std::pow(pen, alpha);
                    Vp += hK * invAlphaP1 * penA * pen;
                    g_[0][i] -= hK * penA; // Pushes string upward (+y_perp)
                    if (cfg_.enableDamping && cfg_.barrierGamma > 0.0) {
                        // Passive Hunt-Crossley impact dissipation
                        cExtra_[0][i] += hK * cfg_.barrierGamma * penA;
                    }
                }
            }
        }

        const double invNorm = 1.0 / std::sqrt(2.0 * (Vp + cfg_.savGaugeEps));
        for (int pol = 0; pol < 2; ++pol) {
            for (int i = 0; i < N_; ++i) {
                g_[pol][i] *= invNorm;
            }
        }
        return Vp;
    }

    // Exact O(N) Thomas algorithm for symmetric positive-definite tridiagonal M_d
    void solveTridiagonal(const std::vector<double>& b, std::vector<double>& x) {
        if (triOff_[0] == 0.0) {
            // Fast diagonal path (lossless or sigma1 == 0)
            for (int i = 0; i < N_; ++i) x[i] = b[i] / triDiag_[i];
            return;
        }
        double invD0 = 1.0 / triDiag_[0];
        triCPrime_[0] = triOff_[0] * invD0;
        triDPrime_[0] = b[0] * invD0;
        for (int i = 1; i < N_; ++i) {
            double off = triOff_[i];
            double denom = 1.0 / (triDiag_[i] - off * triCPrime_[i - 1]);
            triCPrime_[i] = (i < N_ - 1) ? (off * denom) : 0.0;
            triDPrime_[i] = (b[i] - off * triDPrime_[i - 1]) * denom;
        }
        x[N_ - 1] = triDPrime_[N_ - 1];
        for (int i = N_ - 2; i >= 0; --i) {
            x[i] = triDPrime_[i] - triCPrime_[i] * x[i + 1];
        }
    }

    void solveTridiagonalUnitLast(std::vector<double>& x) {
        if (triOff_[0] == 0.0) {
            std::fill(x.begin(), x.end(), 0.0);
            x[N_ - 1] = 1.0 / triDiag_[N_ - 1];
            return;
        }
        double invD0 = 1.0 / triDiag_[0];
        triCPrime_[0] = triOff_[0] * invD0;
        triDPrime_[0] = 0.0;
        for (int i = 1; i < N_; ++i) {
            double off = triOff_[i];
            double denom = 1.0 / (triDiag_[i] - off * triCPrime_[i - 1]);
            triCPrime_[i] = (i < N_ - 1) ? (off * denom) : 0.0;
            double bi = (i == N_ - 1) ? 1.0 : 0.0;
            triDPrime_[i] = (bi - off * triDPrime_[i - 1]) * denom;
        }
        x[N_ - 1] = triDPrime_[N_ - 1];
        for (int i = N_ - 2; i >= 0; --i) {
            x[i] = triDPrime_[i] - triCPrime_[i] * x[i + 1];
        }
    }

    StringParams p_{};
    Config cfg_{};
    double fs_ = 96000.0;
    double k_ = 1.0 / 96000.0;
    int M_ = 0;
    int N_ = 0;
    double h_ = 0.0, invH_ = 0.0, invH2_ = 0.0, invH4_ = 0.0;

    std::vector<double> mass_;
    std::vector<double> barrierB_;
    std::array<std::vector<double>, 2> q_, qPrev_, v_, g_, beta_, rhs_, v0_, w_;
    std::array<std::vector<double>, 2> uBridge_, zBridge_, fExt_, cExtra_, kExtra_, yTgt_;
    double cU_[2]{};
    std::vector<double> triDiag_, triOff_, triCPrime_, triDPrime_;

    double psi_ = 0.0;
    double bendSemitones_ = 0.0;
    double effectiveTension_ = 75.0;
    double deltaTension_ = 0.0;

    int fretTarget_ = 0;
    double fingerPosX_ = 0.0;
    double fingerPress_ = 0.0;
    double fingerPressTarget_ = 0.0;
    double palmMute_ = 0.0;
    PluckExciter pluck_{};
};

} // namespace pg
