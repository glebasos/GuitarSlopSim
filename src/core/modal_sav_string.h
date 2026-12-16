#pragma once

#include "guitar_types.h"
#include "pluck_exciter.h"
#include <algorithm>
#include <cmath>
#include <vector>

#if defined(__AVX2__)
#include <immintrin.h>
#endif

namespace pg {

#if defined(__AVX2__)
inline double hsum256_pd(__m256d v) {
    __m128d lo = _mm256_castpd256_pd128(v);
    __m128d hi = _mm256_extractf128_pd(v, 1);
    __m128d s = _mm_add_pd(lo, hi);
    __m128d shuf = _mm_unpackhi_pd(s, s);
    return _mm_cvtsd_f64(_mm_add_sd(s, shuf));
}
#endif

// Dual-Polarization Modal String with Exact Woodhouse/Valette Per-Mode Damping,
// Split-Potential SAV (Kirchhoff-Carrier + Fret Clamp + Unilateral Fret Buzz),
// Strictly Passive Zero-Lag Port-Hamiltonian Bridge Coupling, and Explicit AVX2 FMA SIMD!
class ModalSavString {
public:
    struct Config {
        bool enableNonlinearity = true; // Kirchhoff-Carrier (EA - T0) tension modulation
        bool enableBarriers = true;     // Unilateral Hunt-Crossley fret collisions
        bool enableDamping = true;      // Set false for lossless machine-precision energy tests
        bool rigidBridge = true;        // Set false for joint 6-string bridge coupling
        double maxFreqHz = 11500.0;     // Modal cutoff frequency
        int maxModes = 72;              // Cap on modes per polarization (padded to multiple of 4)
        double savGaugeEps = 1.0e-4;    // Regularization shift epsilon > 0
        double barrierK = 8.0e7;        // Pointwise fret contact stiffness (N / m^alpha)
        double barrierAlpha = 1.5;      // Hertzian power-law exponent
        double barrierGamma = 2.0;      // Impact dissipation factor
    };

    void init(const StringParams& params, double sampleRate, const Config& cfg = {}) {
        p_ = params;
        p_.calibrate();
        fs_ = sampleRate;
        k_ = 1.0 / sampleRate;
        cfg_ = cfg;

        const double maxSafeOmega = 1.80 / k_;
        const double maxOmegaTarget = std::min(kTwoPi * cfg_.maxFreqHz, maxSafeOmega);
        const double tMax = p_.maxTension();

        pWave_.clear();
        pWaveSq_.clear();
        gammaBridge_.clear();
        bridgeForceSign_.clear();

        const double norm = std::sqrt(2.0 / p_.length);
        for (int m = 1; m <= cfg_.maxModes; ++m) {
            double pm = m * kPi / p_.length;
            double omMax = pm * std::sqrt((tMax + p_.bendingStiffness * pm * pm) / p_.linearDensity);
            if (omMax > maxOmegaTarget) break;

            pWave_.push_back(pm);
            pWaveSq_.push_back(pm * pm);
            double sign = (m % 2 == 1) ? 1.0 : -1.0;
            gammaBridge_.push_back(sign * norm / pm);
            bridgeForceSign_.push_back(sign * norm * pm);
        }
        Nm_ = static_cast<int>(pWave_.size());
        NmPad_ = (Nm_ + 3) & ~3;
        pWave_.resize(NmPad_, 0.0);
        pWaveSq_.resize(NmPad_, 0.0);
        gammaBridge_.resize(NmPad_, 0.0);
        bridgeForceSign_.resize(NmPad_, 0.0);

        for (int pol = 0; pol < 2; ++pol) {
            q_[pol].assign(NmPad_, 0.0);
            qPrev_[pol].assign(NmPad_, 0.0);
            v_[pol].assign(NmPad_, 0.0);
            g_[pol].assign(NmPad_, 0.0);
            v0_[pol].assign(NmPad_, 0.0);
            w_[pol].assign(NmPad_, 0.0);
            fExt_[pol].assign(NmPad_, 0.0);
        }
        kMode_.assign(NmPad_, 0.0);
        cMode_.assign(NmPad_, 0.0);
        invMd_.assign(NmPad_, 0.0);
        mMinusHalfKC_.assign(NmPad_, 0.0);
        kTimesKMode_.assign(NmPad_, 0.0);
        kTimesGamma_.assign(NmPad_, 0.0);

        fretPhi_.resize(kNumFrets);
        fretPhiNormSq_.resize(kNumFrets);
        fretB_.resize(kNumFrets);
        for (int f = 1; f <= kNumFrets; ++f) {
            double xf = p_.fretPosition(f);
            fretB_[f - 1] = p_.barrierHeight(xf);
            fretPhi_[f - 1].assign(NmPad_, 0.0);
            double n2 = 0.0;
            for (int m = 0; m < Nm_; ++m) {
                double val = norm * std::sin(pWave_[m] * xf);
                fretPhi_[f - 1][m] = val;
                n2 += val * val;
            }
            fretPhiNormSq_[f - 1] = n2;
        }
        fingerPhi_.assign(NmPad_, 0.0);
        pluckPhi_.assign(NmPad_, 0.0);

        bendSemitones_ = 0.0;
        effectiveTension_ = p_.tension;
        palmMute_ = 0.0;
        updateLinearModalParams();

        psi_ = std::sqrt(2.0 * cfg_.savGaugeEps);
        deltaTension_ = 0.0;
        fretTarget_ = 0;
        fingerPress_ = 0.0;
        fingerPressTarget_ = 0.0;
        hasExtForce_ = false;
        pluck_.reset();
    }

    void resetState() {
        for (int pol = 0; pol < 2; ++pol) {
            std::fill(q_[pol].begin(), q_[pol].end(), 0.0);
            std::fill(qPrev_[pol].begin(), qPrev_[pol].end(), 0.0);
            std::fill(v_[pol].begin(), v_[pol].end(), 0.0);
            std::fill(fExt_[pol].begin(), fExt_[pol].end(), 0.0);
        }
        psi_ = std::sqrt(2.0 * cfg_.savGaugeEps);
        deltaTension_ = 0.0;
        hasExtForce_ = false;
        pluck_.reset();
    }

    void setInitialModeDisplacement(int pol, int modeIdx0, double amp) {
        if (modeIdx0 >= 0 && modeIdx0 < Nm_) {
            q_[pol][modeIdx0] = amp;
            qPrev_[pol][modeIdx0] = amp;
            v_[pol][modeIdx0] = 0.0;
        }
        double invNorm = evaluateNonlinearPotentialAndGrad();
        psi_ = 1.0 / invNorm;
    }

    void setBendSemitones(double semitones) {
        double clamped = std::clamp(semitones, -2.0, p_.maxBendSemitones);
        if (std::abs(clamped - bendSemitones_) < 1e-6) return;
        bendSemitones_ = clamped;
        effectiveTension_ = p_.tension * std::pow(2.0, bendSemitones_ / 6.0);
        updateLinearModalParams();
    }

    void setFret(int fret, double press01 = 1.0) {
        int newFret = std::clamp(fret, 0, kNumFrets);
        if (newFret == 0) {
            fretTarget_ = 0;
            fingerPressTarget_ = 0.0;
            return;
        }
        if (newFret != fretTarget_) {
            fretTarget_ = newFret;
            double xf = p_.fretPosition(fretTarget_);
            double xfPrev = (fretTarget_ > 1) ? p_.fretPosition(fretTarget_ - 1) : 0.0;
            fingerPosX_ = xf - std::min(6.0e-3, 0.30 * (xf - xfPrev));
            double norm = std::sqrt(2.0 / p_.length);
            double n2 = 0.0;
            for (int m = 0; m < Nm_; ++m) {
                double val = norm * std::sin(pWave_[m] * fingerPosX_);
                fingerPhi_[m] = val;
                n2 += val * val;
            }
            fingerPhiNormSq_ = n2;
        }
        fingerPressTarget_ = std::clamp(press01, 0.0, 1.0);
    }

    void setPalmMute(double mute01) {
        double clamped = std::clamp(mute01, 0.0, 1.0);
        if (std::abs(clamped - palmMute_) < 1e-6) return;
        palmMute_ = clamped;
        updateDampingPrecomp();
    }

    void triggerPluck(const PluckEvent& ev) {
        pluck_.trigger(ev);
        double xp = ev.posNorm * p_.length;
        double wp = std::max(1.0e-3, ev.widthM);
        double norm = std::sqrt(2.0 / p_.length);
        double n2 = 0.0;
        for (int m = 0; m < Nm_; ++m) {
            double arg = pWave_[m] * wp;
            double lp = 1.0;
            if (arg > 1e-6) {
                double denom = 1.0 - (arg / kPi) * (arg / kPi);
                lp = (std::abs(denom) > 1e-4) ? (std::sin(arg) / (arg * denom)) : 0.5;
            }
            double val = norm * std::sin(pWave_[m] * xp) * lp;
            pluckPhi_[m] = val;
            n2 += val * val;
        }
        pluckPhiNormSq_ = n2;
    }

    struct BridgePrep {
        double vFree[2] = {0.0, 0.0};
        double alpha[2] = {0.0, 0.0};
        double deltaTension = 0.0;
    };

    BridgePrep prepareStep() {
        if (std::abs(fingerPressTarget_ - fingerPress_) > 1e-7) {
            const double fingerAlpha = 1.0 - std::exp(-k_ / 0.0025);
            fingerPress_ += fingerAlpha * (fingerPressTarget_ - fingerPress_);
        }

        // 1. Pluck external modal force
        activePluckDamp_ = 0.0;
        hasExtForce_ = false;
        if (pluck_.isActive()) {
            auto ps = pluck_.step(k_);
            const double* __restrict pPhi = pluckPhi_.data();
            double* __restrict fV = fExt_[0].data();
            double* __restrict fH = fExt_[1].data();
            const double kFV = k_ * ps.forceV;
            const double kFH = k_ * ps.forceH;
            for (int m = 0; m < NmPad_; ++m) {
                fV[m] = kFV * pPhi[m];
                fH[m] = kFH * pPhi[m];
            }
            hasExtForce_ = true;
            if (cfg_.enableDamping) activePluckDamp_ = ps.dampTouch;
        }

        // 2. Evaluate SAV nonlinear potential & raw gradient g_raw
        const double invNorm = evaluateNonlinearPotentialAndGrad();
        const double halfK = 0.5 * k_;
        const double k = k_;
        const double psi = psi_;
        const int N = NmPad_;

        const double gScale = invNorm;
        const double bScale = halfK * invNorm;

        // 2b. Dot product gDotVPrev = g0.v0 + g1.v1 (AVX2 FMA)
        double gDotVPrev = 0.0;
        {
            const double* __restrict g0 = g_[0].data();
            const double* __restrict g1 = g_[1].data();
            const double* __restrict v0P = v_[0].data();
            const double* __restrict v1P = v_[1].data();
#if defined(__AVX2__)
            __m256d acc = _mm256_setzero_pd();
            for (int m = 0; m < N; m += 4) {
                acc = _mm256_fmadd_pd(_mm256_loadu_pd(g0 + m), _mm256_loadu_pd(v0P + m), acc);
                acc = _mm256_fmadd_pd(_mm256_loadu_pd(g1 + m), _mm256_loadu_pd(v1P + m), acc);
            }
            gDotVPrev = hsum256_pd(acc);
#else
            for (int m = 0; m < N; ++m) {
                gDotVPrev += g0[m] * v0P[m] + g1[m] * v1P[m];
            }
#endif
        }
        const double betaDotVPrev = bScale * gDotVPrev;
        const double gRhsCoeff = -(k * gScale * psi + bScale * betaDotVPrev);

        // 3. Zero-division AVX2 FMA pass: compute M_d^{-1} * r_lin and M_d^{-1} * g_raw
        //    Then apply P^{-1} (exact SPD implicit fret + finger-pad + point dampers) to BOTH v0 and w
        //    BEFORE the SAV Sherman-Morrison rank-1 solve!
        //    This solves (P + beta*beta^T) v = r EXACTLY, guaranteeing strict discrete passivity
        //    even under simultaneous fretting + violent fret buzz + Kirchhoff-Carrier nonlinearity!
        const double* __restrict invMd = invMd_.data();
        const double* __restrict mMinC = mMinusHalfKC_.data();
        const double* __restrict kKm = kTimesKMode_.data();

        // Add known implicit-fret spring force k * k_s * (yTarget - phi^T q^n) * phi into fExt_
        const bool isFretted = (fretTarget_ > 0 && fingerPress_ > 1e-4);
        const double kFret = isFretted ? (1.8e5 * fingerPress_) : 0.0;
        const double cFret = (isFretted && cfg_.enableDamping) ? (5.0 * fingerPress_) : 0.0;
        const double kPad  = isFretted ? (1.5e4 * fingerPress_) : 0.0;
        const double cPad  = (isFretted && cfg_.enableDamping) ? (22.0 * fingerPress_) : 0.0;

        if (isFretted) {
            if (!hasExtForce_) {
                std::fill(fExt_[0].begin(), fExt_[0].end(), 0.0);
                std::fill(fExt_[1].begin(), fExt_[1].end(), 0.0);
                hasExtForce_ = true;
            }
            const double bf = fretB_[fretTarget_ - 1];
            addPointSpringRhs(0, fretPhi_[fretTarget_ - 1], kFret, bf);
            addPointSpringRhs(1, fretPhi_[fretTarget_ - 1], kFret, 0.0);
            addPointSpringRhs(0, fingerPhi_, kPad, bf);
            addPointSpringRhs(1, fingerPhi_, kPad, 0.0);
        }

        const bool hasPointOps = isFretted ||
            (cfg_.enableDamping && (activePluckDamp_ > 1e-6 || numActiveBarrierDamps_ > 0));

        double gDotV0 = 0.0;
        double gDotW = 0.0;

#if defined(__AVX2__)
        __m256d vGRhs = _mm256_set1_pd(gRhsCoeff);
        __m256d accV0 = _mm256_setzero_pd();
        __m256d accW = _mm256_setzero_pd();
        for (int pol = 0; pol < 2; ++pol) {
            const double* __restrict qP = q_[pol].data();
            const double* __restrict vP = v_[pol].data();
            const double* __restrict gP = g_[pol].data();
            double* __restrict v0P = v0_[pol].data();
            double* __restrict wP = w_[pol].data();
            if (hasExtForce_) {
                const double* __restrict fP = fExt_[pol].data();
                for (int m = 0; m < N; m += 4) {
                    __m256d gm = _mm256_loadu_pd(gP + m);
                    __m256d im = _mm256_loadu_pd(invMd + m);
                    __m256d rhs = _mm256_mul_pd(_mm256_loadu_pd(mMinC + m), _mm256_loadu_pd(vP + m));
                    rhs = _mm256_fnmadd_pd(_mm256_loadu_pd(kKm + m), _mm256_loadu_pd(qP + m), rhs);
                    rhs = _mm256_fmadd_pd(vGRhs, gm, rhs);
                    rhs = _mm256_add_pd(rhs, _mm256_loadu_pd(fP + m));
                    __m256d v0m = _mm256_mul_pd(rhs, im);
                    __m256d wm = _mm256_mul_pd(gm, im);
                    _mm256_storeu_pd(v0P + m, v0m);
                    _mm256_storeu_pd(wP + m, wm);
                    if (!hasPointOps) {
                        accV0 = _mm256_fmadd_pd(gm, v0m, accV0);
                        accW = _mm256_fmadd_pd(gm, wm, accW);
                    }
                }
            } else {
                for (int m = 0; m < N; m += 4) {
                    __m256d gm = _mm256_loadu_pd(gP + m);
                    __m256d im = _mm256_loadu_pd(invMd + m);
                    __m256d rhs = _mm256_mul_pd(_mm256_loadu_pd(mMinC + m), _mm256_loadu_pd(vP + m));
                    rhs = _mm256_fnmadd_pd(_mm256_loadu_pd(kKm + m), _mm256_loadu_pd(qP + m), rhs);
                    rhs = _mm256_fmadd_pd(vGRhs, gm, rhs);
                    __m256d v0m = _mm256_mul_pd(rhs, im);
                    __m256d wm = _mm256_mul_pd(gm, im);
                    _mm256_storeu_pd(v0P + m, v0m);
                    _mm256_storeu_pd(wP + m, wm);
                    if (!hasPointOps) {
                        accV0 = _mm256_fmadd_pd(gm, v0m, accV0);
                        accW = _mm256_fmadd_pd(gm, wm, accW);
                    }
                }
            }
        }
        if (!hasPointOps) {
            gDotV0 = hsum256_pd(accV0);
            gDotW = hsum256_pd(accW);
        }
#else
        for (int pol = 0; pol < 2; ++pol) {
            const double* __restrict qP = q_[pol].data();
            const double* __restrict vP = v_[pol].data();
            const double* __restrict gP = g_[pol].data();
            double* __restrict v0P = v0_[pol].data();
            double* __restrict wP = w_[pol].data();
            const double* __restrict fP = fExt_[pol].data();
            for (int m = 0; m < N; ++m) {
                double gm = gP[m];
                double im = invMd[m];
                double rhs = mMinC[m] * vP[m] - kKm[m] * qP[m] + gRhsCoeff * gm + (hasExtForce_ ? fP[m] : 0.0);
                double v0m = rhs * im;
                double wm = gm * im;
                v0P[m] = v0m;
                wP[m] = wm;
                if (!hasPointOps) {
                    gDotV0 += gm * v0m;
                    gDotW += gm * wm;
                }
            }
        }
#endif

        // Apply exact SPD point-constraint inverse P^{-1} to BOTH v0 and w BEFORE SAV Sherman-Morrison!
        // Uses implicit y^{n+1} = y^n + k*v^{n+1/2} (cEff = c + k*k_s, deadbeat-stable |z|=1/sqrt(1+Omega^2) <= 1
        // for arbitrarily stiff frets on the lightest high E4 string!) AND solves ALL simultaneous point
        // constraints jointly via exact Woodbury Cholesky (at most 5x5) so P^{-1} is ALWAYS strictly SPD!
        if (hasPointOps) {
            const double* ptrsV[6]{}; double weightsV[6]{}; int nV = 0;
            const double* ptrsH[4]{}; double weightsH[4]{}; int nH = 0;

            if (isFretted) {
                const double cEffFret = cFret + k_ * kFret;
                const double cEffPad  = cPad  + k_ * kPad;
                ptrsV[nV] = fretPhi_[fretTarget_ - 1].data(); weightsV[nV++] = cEffFret;
                ptrsV[nV] = fingerPhi_.data();                weightsV[nV++] = cEffPad;
                ptrsH[nH] = fretPhi_[fretTarget_ - 1].data(); weightsH[nH++] = cEffFret;
                ptrsH[nH] = fingerPhi_.data();                weightsH[nH++] = cEffPad;
            }
            if (cfg_.enableDamping) {
                if (activePluckDamp_ > 1e-6) {
                    ptrsV[nV] = pluckPhi_.data(); weightsV[nV++] = activePluckDamp_;
                    ptrsH[nH] = pluckPhi_.data(); weightsH[nH++] = activePluckDamp_;
                }
                for (int b = 0; b < numActiveBarrierDamps_ && nV < 6; ++b) {
                    int fi = activeBarrierFretIdx_[b];
                    ptrsV[nV] = fretPhi_[fi].data(); weightsV[nV++] = activeBarrierDampC_[b];
                }
            }

            applyWoodburyExact(v0_[0], w_[0], ptrsV, weightsV, nV);
            applyWoodburyExact(v0_[1], w_[1], ptrsH, weightsH, nH);

            // Recompute exact dot products g^T (P^{-1} r) and g^T (P^{-1} g)
#if defined(__AVX2__)
            __m256d aV0 = _mm256_setzero_pd(), aW = _mm256_setzero_pd();
            for (int pol = 0; pol < 2; ++pol) {
                const double* __restrict gP = g_[pol].data();
                const double* __restrict v0P = v0_[pol].data();
                const double* __restrict wP = w_[pol].data();
                for (int m = 0; m < N; m += 4) {
                    __m256d gm = _mm256_loadu_pd(gP + m);
                    aV0 = _mm256_fmadd_pd(gm, _mm256_loadu_pd(v0P + m), aV0);
                    aW  = _mm256_fmadd_pd(gm, _mm256_loadu_pd(wP + m), aW);
                }
            }
            gDotV0 = hsum256_pd(aV0);
            gDotW  = hsum256_pd(aW);
#else
            for (int pol = 0; pol < 2; ++pol) {
                for (int m = 0; m < N; ++m) {
                    gDotV0 += g_[pol][m] * v0_[pol][m];
                    gDotW  += g_[pol][m] * w_[pol][m];
                }
            }
#endif
        }

        const double bScale2 = bScale * bScale;
        const double smCoeff = (bScale2 * gDotV0) / (1.0 + std::max(0.0, bScale2 * gDotW));
        lastBScale_ = bScale;

        // 4. Fused Sherman-Morrison subtraction + exact midpoint bridge force F_free!
        BridgePrep prep{};
        prep.deltaTension = deltaTension_;

        if (!cfg_.rigidBridge) {
            const double* __restrict kgP = kTimesGamma_.data();
#if defined(__AVX2__)
            __m256d vSm = _mm256_set1_pd(smCoeff);
            __m256d vHalfK = _mm256_set1_pd(halfK);
            for (int pol = 0; pol < 2; ++pol) {
                double* __restrict v0P = v0_[pol].data();
                const double* __restrict wP = w_[pol].data();
                const double* __restrict qP = q_[pol].data();
                __m256d accF = _mm256_setzero_pd();
                for (int m = 0; m < N; m += 4) {
                    __m256d vn = _mm256_fnmadd_pd(vSm, _mm256_loadu_pd(wP + m), _mm256_loadu_pd(v0P + m));
                    _mm256_storeu_pd(v0P + m, vn);
                    __m256d qMid = _mm256_fmadd_pd(vHalfK, vn, _mm256_loadu_pd(qP + m));
                    accF = _mm256_fmadd_pd(_mm256_loadu_pd(kgP + m), qMid, accF);
                }
                double fFree = hsum256_pd(accF);
                lastFFree_[pol] = fFree;
                prep.vFree[pol] = fFree * invZBridge_;
                prep.alpha[pol] = invZBridge_;
            }
#else
            for (int pol = 0; pol < 2; ++pol) {
                double* __restrict v0P = v0_[pol].data();
                const double* __restrict wP = w_[pol].data();
                const double* __restrict qP = q_[pol].data();
                double fFree = 0.0;
                for (int m = 0; m < N; ++m) {
                    double vn = v0P[m] - smCoeff * wP[m];
                    v0P[m] = vn;
                    fFree += kgP[m] * (qP[m] + halfK * vn);
                }
                lastFFree_[pol] = fFree;
                prep.vFree[pol] = fFree * invZBridge_;
                prep.alpha[pol] = invZBridge_;
            }
#endif
        } else {
#if defined(__AVX2__)
            __m256d vSm = _mm256_set1_pd(smCoeff);
            for (int pol = 0; pol < 2; ++pol) {
                double* __restrict v0P = v0_[pol].data();
                const double* __restrict wP = w_[pol].data();
                for (int m = 0; m < N; m += 4) {
                    _mm256_storeu_pd(v0P + m, _mm256_fnmadd_pd(vSm, _mm256_loadu_pd(wP + m), _mm256_loadu_pd(v0P + m)));
                }
            }
#else
            for (int pol = 0; pol < 2; ++pol) {
                for (int m = 0; m < N; ++m) v0_[pol][m] -= smCoeff * w_[pol][m];
            }
#endif
        }
        return prep;
    }

    void finishStep(double fBridgeOnBodyV = 0.0, double fBridgeOnBodyH = 0.0) {
        const double fB[2] = {fBridgeOnBodyV, fBridgeOnBodyH};
        const int N = NmPad_;
        const double k = k_;
        double gDotVSum = 0.0;

#if defined(__AVX2__)
        __m256d vK = _mm256_set1_pd(k);
        __m256d accG = _mm256_setzero_pd();
        const double* __restrict gamP = gammaBridge_.data();

        for (int pol = 0; pol < 2; ++pol) {
            double* __restrict qP = q_[pol].data();
            double* __restrict qPrevP = qPrev_[pol].data();
            double* __restrict vP = v_[pol].data();
            const double* __restrict v0P = v0_[pol].data();
            const double* __restrict gP = g_[pol].data();

            if (cfg_.rigidBridge) {
                for (int m = 0; m < N; m += 4) {
                    __m256d vOld = _mm256_loadu_pd(vP + m);
                    __m256d vNew = _mm256_loadu_pd(v0P + m);
                    __m256d qOld = _mm256_loadu_pd(qP + m);
                    accG = _mm256_fmadd_pd(_mm256_loadu_pd(gP + m), _mm256_add_pd(vNew, vOld), accG);
                    _mm256_storeu_pd(vP + m, vNew);
                    _mm256_storeu_pd(qPrevP + m, qOld);
                    _mm256_storeu_pd(qP + m, _mm256_fmadd_pd(vK, vNew, qOld));
                }
            } else {
                __m256d vKVB = _mm256_set1_pd(k * (lastFFree_[pol] - fB[pol]) * invZBridge_);
                for (int m = 0; m < N; m += 4) {
                    __m256d vOld = _mm256_loadu_pd(vP + m);
                    __m256d vNew = _mm256_loadu_pd(v0P + m);
                    __m256d qOld = _mm256_loadu_pd(qP + m);
                    accG = _mm256_fmadd_pd(_mm256_loadu_pd(gP + m), _mm256_add_pd(vNew, vOld), accG);
                    _mm256_storeu_pd(vP + m, vNew);
                    _mm256_storeu_pd(qPrevP + m, qOld);
                    __m256d qNew = _mm256_fmadd_pd(vK, vNew, qOld);
                    qNew = _mm256_fnmadd_pd(vKVB, _mm256_loadu_pd(gamP + m), qNew);
                    _mm256_storeu_pd(qP + m, qNew);
                }
            }
        }
        gDotVSum = hsum256_pd(accG);
#else
        for (int pol = 0; pol < 2; ++pol) {
            double* __restrict qP = q_[pol].data();
            double* __restrict qPrevP = qPrev_[pol].data();
            double* __restrict vP = v_[pol].data();
            const double* __restrict v0P = v0_[pol].data();
            const double* __restrict gP = g_[pol].data();
            const double kVB = cfg_.rigidBridge ? 0.0 : (k * (lastFFree_[pol] - fB[pol]) * invZBridge_);
            const double* __restrict gamP = gammaBridge_.data();
            for (int m = 0; m < N; ++m) {
                double vOld = vP[m];
                double vNew = v0P[m];
                gDotVSum += gP[m] * (vNew + vOld);
                vP[m] = vNew;
                qPrevP[m] = qP[m];
                qP[m] += k * vNew - kVB * gamP[m];
            }
        }
#endif

        psi_ += lastBScale_ * gDotVSum;
    }

    void step() {
        prepareStep();
        finishStep(0.0, 0.0);
    }

    double rigidBridgeForce(int pol) const {
        const double Ttot = effectiveTension_ + (cfg_.enableNonlinearity ? deltaTension_ : 0.0);
        const double EI = p_.bendingStiffness;
        const double* __restrict qP = q_[pol].data();
        const double* __restrict sP = bridgeForceSign_.data();
        const double* __restrict p2P = pWaveSq_.data();
        double f = 0.0;
        for (int m = 0; m < NmPad_; ++m) {
            f += sP[m] * (Ttot + EI * p2P[m]) * qP[m];
        }
        return f;
    }

    double displacementAt(int pol, double x) const {
        double norm = std::sqrt(2.0 / p_.length);
        double y = 0.0;
        for (int m = 0; m < Nm_; ++m) {
            y += norm * std::sin(pWave_[m] * x) * q_[pol][m];
        }
        return y;
    }

    double velocityAt(int pol, double x) const {
        double norm = std::sqrt(2.0 / p_.length);
        double vy = 0.0;
        for (int m = 0; m < Nm_; ++m) {
            vy += norm * std::sin(pWave_[m] * x) * v_[pol][m];
        }
        return vy;
    }

    // Fused AVX2 pickup readout returning both displacement and velocity in ONE memory pass!
    void weightedDispAndVel(int pol, const std::vector<double>& weights,
                            double& outDisp, double& outVel) const {
        const double* __restrict qP = q_[pol].data();
        const double* __restrict vP = v_[pol].data();
        const double* __restrict wP = weights.data();
        const int N = NmPad_;
#if defined(__AVX2__)
        __m256d accQ = _mm256_setzero_pd();
        __m256d accV = _mm256_setzero_pd();
        for (int m = 0; m < N; m += 4) {
            __m256d wm = _mm256_loadu_pd(wP + m);
            accQ = _mm256_fmadd_pd(wm, _mm256_loadu_pd(qP + m), accQ);
            accV = _mm256_fmadd_pd(wm, _mm256_loadu_pd(vP + m), accV);
        }
        outDisp = hsum256_pd(accQ);
        outVel = hsum256_pd(accV);
#else
        double y = 0.0, vy = 0.0;
        for (int m = 0; m < N; ++m) { y += wP[m] * qP[m]; vy += wP[m] * vP[m]; }
        outDisp = y;
        outVel = vy;
#endif
    }

    double weightedDisplacement(int pol, const std::vector<double>& weights) const {
        double d = 0.0, v = 0.0;
        weightedDispAndVel(pol, weights, d, v);
        return d;
    }

    double weightedVelocity(int pol, const std::vector<double>& weights) const {
        double d = 0.0, v = 0.0;
        weightedDispAndVel(pol, weights, d, v);
        return v;
    }

    std::vector<double> buildPickupWeights(double xPu, double apertureW, double humbuckerSpacing = 0.0) const {
        std::vector<double> w(NmPad_, 0.0);
        double sigma = apertureW / 2.355;
        double norm = std::sqrt(2.0 / p_.length);
        for (int m = 0; m < Nm_; ++m) {
            double pm = pWave_[m];
            double lp = std::exp(-0.5 * pm * pm * sigma * sigma);
            double comb = std::sin(pm * xPu);
            if (humbuckerSpacing > 1e-4) {
                comb = 0.5 * (std::sin(pm * (xPu - 0.5 * humbuckerSpacing)) +
                              std::sin(pm * (xPu + 0.5 * humbuckerSpacing)));
            }
            w[m] = norm * comb * lp;
        }
        return w;
    }

    double computeDiscreteEnergy() const {
        double kin = 0.0;
        double potLin = 0.0;
        const double mu = p_.linearDensity;
        for (int pol = 0; pol < 2; ++pol) {
            for (int m = 0; m < Nm_; ++m) {
                kin += 0.5 * mu * v_[pol][m] * v_[pol][m];
                potLin += 0.5 * kMode_[m] * q_[pol][m] * qPrev_[pol][m];
            }
        }
        return kin + potLin + 0.5 * psi_ * psi_;
    }

    int numModes() const { return Nm_; }
    double bridgeMobilityAlpha() const { return invZBridge_; }
    double deltaTension() const { return deltaTension_; }
    const StringParams& params() const { return p_; }

private:
    // Add known implicit-fret spring force k * k_s * (yTarget - phi^T q^n) * phi into fExt_[pol]
    void addPointSpringRhs(int pol, const std::vector<double>& phi, double kSpring, double yTarget) {
        if (kSpring <= 0.0) return;
        const double* __restrict qP = q_[pol].data();
        const double* __restrict pP = phi.data();
        double* __restrict fP = fExt_[pol].data();
        const int N = NmPad_;
        double yCur = 0.0;
#if defined(__AVX2__)
        __m256d acc = _mm256_setzero_pd();
        for (int m = 0; m < N; m += 4) acc = _mm256_fmadd_pd(_mm256_loadu_pd(pP + m), _mm256_loadu_pd(qP + m), acc);
        yCur = hsum256_pd(acc);
        __m256d vKF = _mm256_set1_pd(k_ * kSpring * (yTarget - yCur));
        for (int m = 0; m < N; m += 4) {
            _mm256_storeu_pd(fP + m, _mm256_fmadd_pd(vKF, _mm256_loadu_pd(pP + m), _mm256_loadu_pd(fP + m)));
        }
#else
        for (int m = 0; m < N; ++m) yCur += pP[m] * qP[m];
        double kF = k_ * kSpring * (yTarget - yCur);
        for (int m = 0; m < N; ++m) fP[m] += kF * pP[m];
#endif
    }

    // Exact SPD KxK Woodbury inverse applied simultaneously to BOTH vecA (v0) and vecB (w)!
    // Solves (M_d + sum_i k*w_i * phi_i * phi_i^T)^{-1} for K <= 6 overlapping point constraints.
    // Factors S = diag(1/(k*w)) + U^T M_d^{-1} U ONCE via Cholesky and back-solves for both vectors!
    void applyWoodburyExact(std::vector<double>& vecA, std::vector<double>& vecB,
                            const double* const* phis, const double* cWeights, int K) {
        if (K <= 0) return;
        double* __restrict aP = vecA.data();
        double* __restrict bP = vecB.data();
        const double* __restrict imP = invMd_.data();
        const int N = NmPad_;

        double S[6][6]{};
        double rA[6]{}, rB[6]{};

        for (int i = 0; i < K; ++i) {
            const double* __restrict pi = phis[i];
            double ra = 0.0, rb = 0.0;
#if defined(__AVX2__)
            __m256d vra = _mm256_setzero_pd(), vrb = _mm256_setzero_pd();
            for (int m = 0; m < N; m += 4) {
                __m256d vpi = _mm256_loadu_pd(pi + m);
                vra = _mm256_fmadd_pd(vpi, _mm256_loadu_pd(aP + m), vra);
                vrb = _mm256_fmadd_pd(vpi, _mm256_loadu_pd(bP + m), vrb);
            }
            ra = hsum256_pd(vra);
            rb = hsum256_pd(vrb);
#else
            for (int m = 0; m < N; ++m) { ra += pi[m] * aP[m]; rb += pi[m] * bP[m]; }
#endif
            rA[i] = ra;
            rB[i] = rb;

            for (int j = 0; j <= i; ++j) {
                const double* __restrict pj = phis[j];
                double dot = 0.0;
#if defined(__AVX2__)
                __m256d vd = _mm256_setzero_pd();
                for (int m = 0; m < N; m += 4) {
                    __m256d prod = _mm256_mul_pd(_mm256_loadu_pd(pi + m), _mm256_loadu_pd(pj + m));
                    vd = _mm256_fmadd_pd(prod, _mm256_loadu_pd(imP + m), vd);
                }
                dot = hsum256_pd(vd);
#else
                for (int m = 0; m < N; ++m) dot += pi[m] * pj[m] * imP[m];
#endif
                S[i][j] = dot + ((i == j) ? (1.0 / std::max(1e-30, k_ * cWeights[i])) : 0.0);
                S[j][i] = S[i][j];
            }
        }

        // Small KxK Cholesky factorization L * L^T = S (strictly SPD!)
        double L[6][6]{};
        for (int i = 0; i < K; ++i) {
            for (int j = 0; j <= i; ++j) {
                double sum = S[i][j];
                for (int p = 0; p < j; ++p) sum -= L[i][p] * L[j][p];
                L[i][j] = (i == j) ? std::sqrt(std::max(1e-30, sum)) : (sum / L[j][j]);
            }
        }

        auto solveChol = [&](const double r[6], double lam[6]) {
            double y[6]{};
            for (int i = 0; i < K; ++i) {
                double sum = r[i];
                for (int p = 0; p < i; ++p) sum -= L[i][p] * y[p];
                y[i] = sum / L[i][i];
            }
            for (int i = K - 1; i >= 0; --i) {
                double sum = y[i];
                for (int p = i + 1; p < K; ++p) sum -= L[p][i] * lam[p];
                lam[i] = sum / L[i][i];
            }
        };

        double lamA[6]{}, lamB[6]{};
        solveChol(rA, lamA);
        solveChol(rB, lamB);

        // Subtract M_d^{-1} * sum_i lam_i * phi_i from both vecA and vecB in one fused AVX2 pass!
#if defined(__AVX2__)
        for (int m = 0; m < N; m += 4) {
            __m256d cA = _mm256_setzero_pd();
            __m256d cB = _mm256_setzero_pd();
            for (int i = 0; i < K; ++i) {
                __m256d vpi = _mm256_loadu_pd(phis[i] + m);
                cA = _mm256_fmadd_pd(_mm256_set1_pd(lamA[i]), vpi, cA);
                cB = _mm256_fmadd_pd(_mm256_set1_pd(lamB[i]), vpi, cB);
            }
            __m256d vim = _mm256_loadu_pd(imP + m);
            _mm256_storeu_pd(aP + m, _mm256_fnmadd_pd(cA, vim, _mm256_loadu_pd(aP + m)));
            _mm256_storeu_pd(bP + m, _mm256_fnmadd_pd(cB, vim, _mm256_loadu_pd(bP + m)));
        }
#else
        for (int m = 0; m < N; ++m) {
            double cA = 0.0, cB = 0.0;
            for (int i = 0; i < K; ++i) {
                cA += lamA[i] * phis[i][m];
                cB += lamB[i] * phis[i][m];
            }
            aP[m] -= cA * imP[m];
            bP[m] -= cB * imP[m];
        }
#endif
    }

    void updateLinearModalParams() {
        const double mu = p_.linearDensity;
        const double twoOverK = 2.0 / k_;
        double sumKGammaSq = 0.0;
        for (int m = 0; m < Nm_; ++m) {
            double pm = pWave_[m];
            double omExact = pm * std::sqrt((effectiveTension_ + p_.bendingStiffness * pm * pm) / mu);
            double arg = std::min(0.95 * (kPi * 0.5), 0.5 * k_ * omExact);
            double omDiscrete = twoOverK * std::sin(arg);

            double zeta = 0.5 * (effectiveTension_ * (p_.etaF + p_.etaA / omExact) +
                                 p_.etaB * p_.bendingStiffness * pm * pm)
                        / (effectiveTension_ + p_.bendingStiffness * pm * pm);
            kMode_[m] = mu * omDiscrete * omDiscrete;
            kTimesKMode_[m] = k_ * kMode_[m];
            cMode_[m] = 2.0 * mu * zeta * omExact;
            kTimesGamma_[m] = kMode_[m] * gammaBridge_[m];
            sumKGammaSq += kMode_[m] * gammaBridge_[m] * gammaBridge_[m];
        }
        zBridge_ = 0.5 * k_ * sumKGammaSq;
        invZBridge_ = 1.0 / std::max(1e-12, zBridge_);
        updateDampingPrecomp();
    }

    void updateDampingPrecomp() {
        const double mu = p_.linearDensity;
        const double halfK = 0.5 * k_;
        const double palmExtra = cfg_.enableDamping ? (32.0 * palmMute_ * palmMute_) : 0.0;
        for (int m = 0; m < Nm_; ++m) {
            double cEff = cfg_.enableDamping
                ? (cMode_[m] + palmExtra * mu * (1.0 + 0.06 * m))
                : 0.0;
            invMd_[m] = 1.0 / (mu + halfK * cEff);
            mMinusHalfKC_[m] = mu - halfK * cEff;
        }
        for (int m = Nm_; m < NmPad_; ++m) {
            invMd_[m] = 0.0;
            mMinusHalfKC_[m] = 0.0;
            kTimesKMode_[m] = 0.0;
            kTimesGamma_[m] = 0.0;
        }
    }

    double evaluateNonlinearPotentialAndGrad() {
        double Vp = 0.0;
        double* __restrict g0 = g_[0].data();
        double* __restrict g1 = g_[1].data();
        const double* __restrict q0 = q_[0].data();
        const double* __restrict q1 = q_[1].data();
        const double* __restrict p2 = pWaveSq_.data();
        const int N = NmPad_;

        // A. Exact Kirchhoff-Carrier quartic potential with (EA - T0) (AVX2 FMA)
        double eaMinusT = std::max(0.0, p_.axialStiffness - effectiveTension_);
        if (cfg_.enableNonlinearity && eaMinusT > 0.0) {
            double S = 0.0;
#if defined(__AVX2__)
            __m256d accS = _mm256_setzero_pd();
            for (int m = 0; m < N; m += 4) {
                __m256d vq0 = _mm256_loadu_pd(q0 + m);
                __m256d vq1 = _mm256_loadu_pd(q1 + m);
                __m256d sq = _mm256_fmadd_pd(vq0, vq0, _mm256_mul_pd(vq1, vq1));
                accS = _mm256_fmadd_pd(_mm256_loadu_pd(p2 + m), sq, accS);
            }
            S = 0.5 * hsum256_pd(accS);
            Vp += (0.5 * eaMinusT / p_.length) * S * S;
            deltaTension_ = (eaMinusT / p_.length) * S;
            __m256d vdT = _mm256_set1_pd(deltaTension_);
            for (int m = 0; m < N; m += 4) {
                __m256d c = _mm256_mul_pd(vdT, _mm256_loadu_pd(p2 + m));
                _mm256_storeu_pd(g0 + m, _mm256_mul_pd(c, _mm256_loadu_pd(q0 + m)));
                _mm256_storeu_pd(g1 + m, _mm256_mul_pd(c, _mm256_loadu_pd(q1 + m)));
            }
#else
            for (int m = 0; m < N; ++m) S += 0.5 * p2[m] * (q0[m] * q0[m] + q1[m] * q1[m]);
            Vp += (0.5 * eaMinusT / p_.length) * S * S;
            deltaTension_ = (eaMinusT / p_.length) * S;
            const double dT = deltaTension_;
            for (int m = 0; m < N; ++m) {
                double coeff = dT * p2[m];
                g0[m] = coeff * q0[m];
                g1[m] = coeff * q1[m];
            }
#endif
        } else {
            deltaTension_ = 0.0;
            for (int m = 0; m < N; ++m) { g0[m] = 0.0; g1[m] = 0.0; }
        }

        // (Fret-clamp and finger-pad constraints are solved via exact A-stable implicit trapezoidal
        //  rank-1 Sherman-Morrison in prepareStep, so time-varying fretting never causes SAV drift!)

        // B. Unilateral Hunt-Crossley fret-buzz collisions (AVX2 FMA)
        numActiveBarrierDamps_ = 0;
        if (cfg_.enableBarriers) {
            double lowModeSq = q0[0] * q0[0] + q0[1] * q0[1] + q0[2] * q0[2];
            if (lowModeSq > 4.0e-7 || (fretTarget_ > 0 && lowModeSq > 5.0e-8)) {
                int checkFrets[2];
                int nCheck = 0;
                if (fretTarget_ + 1 <= kNumFrets) checkFrets[nCheck++] = fretTarget_ + 1;
                if (fretTarget_ < 12) checkFrets[nCheck++] = 12;

                for (int c = 0; c < nCheck; ++c) {
                    int fi = checkFrets[c] - 1;
                    const double* __restrict phi = fretPhi_[fi].data();
#if defined(__AVX2__)
                    __m256d accY = _mm256_setzero_pd();
                    for (int m = 0; m < N; m += 4) {
                        accY = _mm256_fmadd_pd(_mm256_loadu_pd(phi + m), _mm256_loadu_pd(q0 + m), accY);
                    }
                    double yF = hsum256_pd(accY);
#else
                    double yF = 0.0;
                    for (int m = 0; m < N; ++m) yF += phi[m] * q0[m];
#endif
                    double pen = fretB_[fi] - yF;
                    if (pen > 0.0) {
                        double penA = (cfg_.barrierAlpha == 1.5)
                            ? (pen * std::sqrt(pen))
                            : std::pow(pen, cfg_.barrierAlpha);
                        Vp += cfg_.barrierK * (penA * pen) / (cfg_.barrierAlpha + 1.0);
                        double fGrad = -cfg_.barrierK * penA;
#if defined(__AVX2__)
                        __m256d vFG = _mm256_set1_pd(fGrad);
                        for (int m = 0; m < N; m += 4) {
                            _mm256_storeu_pd(g0 + m, _mm256_fmadd_pd(vFG, _mm256_loadu_pd(phi + m), _mm256_loadu_pd(g0 + m)));
                        }
#else
                        for (int m = 0; m < N; ++m) g0[m] += fGrad * phi[m];
#endif
                        if (cfg_.enableDamping && cfg_.barrierGamma > 0.0) {
                            activeBarrierFretIdx_[numActiveBarrierDamps_] = fi;
                            activeBarrierDampC_[numActiveBarrierDamps_] = cfg_.barrierK * cfg_.barrierGamma * penA;
                            ++numActiveBarrierDamps_;
                        }
                    }
                }
            }
        }

        return 1.0 / std::sqrt(2.0 * (Vp + cfg_.savGaugeEps));
    }

    StringParams p_{};
    Config cfg_{};
    double fs_ = 96000.0;
    double k_ = 1.0 / 96000.0;
    int Nm_ = 0;
    int NmPad_ = 0;

    std::vector<double> pWave_, pWaveSq_, gammaBridge_, bridgeForceSign_;
    double zBridge_ = 1.0, invZBridge_ = 1.0;

    std::array<std::vector<double>, 2> q_, qPrev_, v_, g_, v0_, w_, fExt_;
    std::vector<double> kMode_, cMode_, invMd_, mMinusHalfKC_, kTimesKMode_, kTimesGamma_;
    double lastFFree_[2] = {0.0, 0.0};
    double lastBScale_ = 0.0;
    bool hasExtForce_ = false;

    std::vector<std::vector<double>> fretPhi_;
    std::vector<double> fretPhiNormSq_;
    std::vector<double> fretB_;
    std::vector<double> fingerPhi_;
    double fingerPhiNormSq_ = 0.0;
    std::vector<double> pluckPhi_;
    double pluckPhiNormSq_ = 0.0;

    double activePluckDamp_ = 0.0;
    int numActiveBarrierDamps_ = 0;
    int activeBarrierFretIdx_[4]{};
    double activeBarrierDampC_[4]{};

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
