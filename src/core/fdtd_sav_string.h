#pragma once

#include "articulation.h"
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
            kyT_[pol].assign(N_, 0.0);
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
        crownProfile_.assign(N_, 0.0);
        for (int i = 0; i < N_; ++i) {
            double x = (i + 1) * h_;
            barrierB_[i] = p_.barrierHeight(x);
            crownProfile_[i] = barrierB_[i] - p_.actionLine(x); // action-independent part
        }

        // Initialize SAV scalar psi^{1/2} = sqrt(2 * (V'(0) + eps))
        psi_ = std::sqrt(2.0 * cfg_.savGaugeEps);
        effectiveTension_ = p_.tension;
        deltaTension_ = 0.0;

        art_.init(p_, k_);
        frame_ = ArticulationFrame{};
        ctrlCount_ = 0;
    }

    void resetState() {
        for (int pol = 0; pol < 2; ++pol) {
            std::fill(q_[pol].begin(), q_[pol].end(), 0.0);
            std::fill(qPrev_[pol].begin(), qPrev_[pol].end(), 0.0);
            std::fill(v_[pol].begin(), v_[pol].end(), 0.0);
        }
        psi_ = std::sqrt(2.0 * cfg_.savGaugeEps);
        deltaTension_ = 0.0;
        art_.resetTransients();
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

    // Gesture controls (all forwarded to the solver-independent articulation layer)
    void setBendSemitones(double semitones) { art_.setBendSemitones(semitones); }
    void setFret(int fret, double press01 = 1.0) { art_.setFret(fret, press01); }
    void setPalmMute(double mute01) { art_.setPalmMute(mute01); }
    void triggerPluck(const PluckEvent& ev) { art_.triggerPluck(ev); }
    // Setup: action at the nut and the 12th fret. Refreshes the barrier profile in place, O(N)
    // and allocation-free (action line + precomputed crown profile); the articulation re-syncs
    // the SAV scalar. The full-grid barrier already covers every fret, so slap/pop needs no
    // extra contact candidates here.
    void setActionHeights(double nutAction, double actionAt12th) {
        p_.nutAction = nutAction;
        p_.actionAt12th = actionAt12th;
        for (int i = 0; i < N_; ++i) barrierB_[i] = p_.actionLine((i + 1) * h_) + crownProfile_[i];
        art_.setActionHeights(nutAction, actionAt12th);
    }
    // Fretless board on/off (roadmap 2.2): re-derive the barrier profile; allocation-free
    void setFretless(bool on) {
        if (p_.fretless == on) return;
        p_.fretless = on;
        for (int i = 0; i < N_; ++i) {
            const double x = (i + 1) * h_;
            barrierB_[i] = p_.barrierHeight(x);
            crownProfile_[i] = barrierB_[i] - p_.actionLine(x);
        }
        art_.setFretless(on);
    }
    // Add a static triangular deflection of height h at x (silent fretting; velocity untouched)
    void shiftRestShape(double x, double h) {
        const double L = p_.length;
        if (h == 0.0 || x <= 0.0 || x >= L) return;
        for (int i = 0; i < N_; ++i) {
            const double xi = (i + 1) * h_;
            const double d = h * ((xi < x) ? xi / x : std::max(0.0, (L - xi) / (L - x)));
            q_[0][i] += d;
            qPrev_[0][i] += d;
        }
        art_.addPreload(effectiveTension_ * h / (L - x));
    }
    double contactEnergy() const { return contactEnergy_; } // accumulated barrier potential (J*steps)
    StringArticulation& articulation() { return art_; }
    const StringArticulation& articulation() const { return art_; }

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
        // Reset per-step local damping/stiffness/targets (external forces from
        // addExternalPointForce are preserved, then cleared after use)
        for (int pol = 0; pol < 2; ++pol) {
            std::fill(cExtra_[pol].begin(), cExtra_[pol].end(), 0.0);
            std::fill(kExtra_[pol].begin(), kExtra_[pol].end(), 0.0);
            std::fill(kyT_[pol].begin(), kyT_[pol].end(), 0.0);
        }

        // 1-3. Gestures: the articulation frame realized as normalized raised-cosine windows
        //      (coefficients are TOTALS, grid-independent; springs implicit & centered)
        Probe probe{this};
        art_.advance(probe, frame_);
        if (frame_.refret) {
            shiftRestShape(frame_.refretFromX, -frame_.refretFromH);
            shiftRestShape(frame_.refretToX, frame_.refretToH);
            art_.catchString(probe, frame_);
        }
        if (++ctrlCount_ >= kCtrlInterval) {
            ctrlCount_ = 0;
            if (art_.updateControl()) effectiveTension_ = art_.tension();
        }
        for (int i = 0; i < frame_.nOps; ++i) {
            const OpRequest& op = frame_.ops[i];
            const double c = cfg_.enableDamping ? op.c : 0.0;
            spread(op.pt.x, windowHalfWidth(op.pt), [&](int idx, double wt) {
                for (int pol = 0; pol < 2; ++pol) {
                    if (!(op.polMask & (1u << pol))) continue;
                    kExtra_[pol][idx] += op.kS * wt;
                    kyT_[pol][idx] += op.kS * wt * op.yT[pol];
                    cExtra_[pol][idx] += c * wt;
                    fExt_[pol][idx] += c * wt * op.vT[pol]; // damper force -c (v - vT)
                }
            });
        }
        for (int i = 0; i < frame_.nForces; ++i) {
            const ForceRequest& fr = frame_.forces[i];
            spread(fr.pt.x, windowHalfWidth(fr.pt), [&](int idx, double wt) {
                fExt_[0][idx] += fr.F[0] * wt;
                fExt_[1][idx] += fr.F[1] * wt;
            });
        }

        if (!cfg_.rigidBridge) fExt_[0][N_ - 1] -= art_.bridgePreload();

        // 4. Evaluate nonlinear potential V'(q^n) and SAV vector g^n = grad V' / sqrt(2*(V'+eps))
        //    Also populates Hunt-Crossley dissipative barrier damping into cExtra_[0]
        const double Vp = evaluateNonlinearPotentialAndGrad();
        if (frame_.obstacleChanged) psi_ = std::sqrt(2.0 * (Vp + cfg_.savGaugeEps)); // moving obstacle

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
                             - k_ * (kS * q[i] - kyT_[pol][i]) + 0.5 * k_ * k_ * kS * v[i];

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
        prep.deltaTension = art_.dynamicTension(deltaTension_, frame_.refret);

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
    double effectiveTension() const { return effectiveTension_; }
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
            const double chokeC = frame_.chokeCoef, xb = frame_.chokeBaseX;
            int targetNode = -1;
            if (frame_.extraBarrierFret > 0)
                targetNode = std::clamp(static_cast<int>(std::lround(p_.fretPosition(frame_.extraBarrierFret) * invH_)) - 1, 0, N_ - 1);
            bool targetContact = false;
            for (int i = 0; i < N_; ++i) {
                double lift = 0.0;
                if (chokeC > 0.0) {
                    const double x = (i + 1) * h_;
                    if (x > xb) { const double lam = (p_.length - x) / (p_.length - xb); lift = lam * (1.0 - lam) * chokeC; }
                }
                double pen = barrierB_[i] + lift - q_[0][i];
                if (pen > 0.0 && std::abs(i - targetNode) <= 1) targetContact = true;
                if (pen > 0.0) {
                    double penA = (alpha == 1.5) ? (pen * std::sqrt(pen)) : std::pow(pen, alpha);
                    const double vb = hK * invAlphaP1 * penA * pen;
                    Vp += vb;
                    contactEnergy_ += vb;
                    g_[0][i] -= hK * penA; // Pushes string upward (+y_perp)
                    if (cfg_.enableDamping && cfg_.barrierGamma > 0.0) {
                        // Passive Hunt-Crossley impact dissipation
                        cExtra_[0][i] += hK * cfg_.barrierGamma * penA;
                    }
                }
            }
            art_.reportFretContact(targetContact);
        }

        const double invNorm = 1.0 / std::sqrt(2.0 * (Vp + cfg_.savGaugeEps));
        for (int pol = 0; pol < 2; ++pol) {
            for (int i = 0; i < N_; ++i) {
                g_[pol][i] *= invNorm;
            }
        }
        return Vp;
    }

    // Window half-width used to realize an articulation point on the grid
    double windowHalfWidth(const PointRef& pt) const {
        switch (pt.kind) {
        case PointKind::Fret: return std::max(1.2 * h_, 2.2e-3);
        case PointKind::Pad: return 7.0e-3;
        case PointKind::Anchor: return std::max(1.2 * h_, 3.0e-3);
        case PointKind::Pluck: case PointKind::Aux: case PointKind::HammerPad:
            return std::max(h_, pt.halfWidth);
        default: return std::max(1.2 * h_, std::max(1.5e-3, pt.halfWidth));
        }
    }
    // Normalized raised-cosine window over the grid nodes: fn(nodeIndex, weight), sum weights = 1
    template <class Fn>
    void spread(double xc, double halfW, Fn&& fn) const {
        const int iMin = std::max(0, static_cast<int>(std::floor((xc - halfW) * invH_)) - 1);
        const int iMax = std::min(N_ - 1, static_cast<int>(std::ceil((xc + halfW) * invH_)));
        double wSum = 0.0;
        for (int i = iMin; i <= iMax; ++i) {
            const double dx = std::abs((i + 1) * h_ - xc);
            if (dx < halfW) wSum += 0.5 * (1.0 + std::cos(kPi * dx / halfW));
        }
        if (wSum <= 0.0) return;
        for (int i = iMin; i <= iMax; ++i) {
            const double dx = std::abs((i + 1) * h_ - xc);
            if (dx >= halfW) continue;
            fn(i, 0.5 * (1.0 + std::cos(kPi * dx / halfW)) / wSum);
        }
    }
    struct Probe {
        const FdtdSavString* s;
        double disp(const PointRef& pt, int pol) const { return s->displacementAt(pol, pt.x); }
        double vel(const PointRef& pt, int pol) const { return s->velocityAt(pol, pt.x); }
    };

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
    std::vector<double> barrierB_, crownProfile_;
    double contactEnergy_ = 0.0;
    std::array<std::vector<double>, 2> q_, qPrev_, v_, g_, beta_, rhs_, v0_, w_;
    std::array<std::vector<double>, 2> uBridge_, zBridge_, fExt_, cExtra_, kExtra_, kyT_;
    double cU_[2]{};
    std::vector<double> triDiag_, triOff_, triCPrime_, triDPrime_;

    double psi_ = 0.0;
    double effectiveTension_ = 75.0;
    double deltaTension_ = 0.0;

    static constexpr int kCtrlInterval = 16;
    StringArticulation art_{};
    ArticulationFrame frame_{};
    int ctrlCount_ = 0;
};

} // namespace pg
