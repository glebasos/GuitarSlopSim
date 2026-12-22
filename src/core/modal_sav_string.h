#pragma once

#include "articulation.h"
#include "guitar_types.h"
#include "pluck_exciter.h"
#include "simd_kernels.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace pg {

// Dual-polarization modal stiff string with SAV nonlinearity and an exact bridge constraint.
//
// Displacement per polarization p:   y_p(x,t) = (x/L) u_p(t) + sum_m phi_m(x) q_{p,m}(t),
//   phi_m(x) = sqrt(2/L) sin(m pi x / L)   (pinned-pinned, exact hinged stiff-string modes)
//   u_p      = bridge (saddle) displacement, constrained to the body motion at the saddle.
//
// Why not the pinned-free basis of Debut & Antunes (2020) Eq. 19?  With a truncated basis the
// bridge constraint is a Rayleigh-Ritz approximation: at the paper's 10 kHz basis size the
// constrained stiff string is 3-12 cents sharp on open strings and up to ~20 cents when fretted
// (bending makes the free-end basis violate the hinged moment condition).  The "ramp + pinned
// modes" basis is exact in the rigid-bridge limit and still couples to the body through an exact
// kinematic constraint Y_s(x_b) = Y_b(r_s) (D&A Eq. 21a), solved jointly at every step.
//
// The ramp makes the mass matrix bordered (Bilbao, Ducceschi & Zama 2022, Sec. 2.1 allows any
// constant SPD M):  M = mu [[L/3, gamma^T], [gamma, I]],  gamma_m = int_0^L (x/L) phi_m dx.
// Stiffness: K_uu = T/L (rigid tilt), K_qq = diag(T p^2 + EI p^4) (pre-warped), no cross term.
//
// Time stepping is the split-potential SAV scheme (Bilbao et al. 2022, Eq. 34) with centered
// damping and centered (mu_t.) implicit point springs, so the discrete energy
//   H = 1/2 v^T M v + 1/2 z^{n+1 T} K z^n + 1/2 psi^2  (+ centered spring energies)
// obeys H^{n+1/2} - H^{n-1/2} = -k vbar^T C vbar + work of external forces.
class ModalSavString {
public:
    struct Config {
        bool enableNonlinearity = true; // Kirchhoff-Carrier (EA - T0) tension modulation
        bool enableBarriers = true;     // Unilateral Hunt-Crossley fret collisions
        bool enableDamping = true;      // Set false for lossless machine-precision energy tests
        bool rigidBridge = true;        // true: u_p held at 0 by the string's own constraint solve
        double maxFreqHz = 10000.0;     // Debut & Antunes (2020) Sec. IV.A basis size criterion
        int maxModes = 160;             // Hard cap per polarization
        double savGaugeEps = 1.0e-4;    // Regularization shift epsilon > 0 (Bilbao Eq. 17)
        double barrierK = 8.0e7;        // Pointwise fret contact stiffness (N / m^alpha)
        double barrierAlpha = 1.5;      // Hertzian power-law exponent
        double barrierGamma = 2.0;      // Hunt-Crossley impact dissipation (s/m)
        // Stopping finger (Debut & Antunes 2020, Fig. 12): stiff fret constraint + soft pad
        double fretK = 1.0e6;           // k_F1 (N/m)
        double fretC = 1.0;             // c_F1 (Ns/m)
        double padK = 1.0e4;            // k_Fj (N/m)
        double padC = 10.0;             // c_Fj (Ns/m)
        bool staticCorrection = true;   // residual flexibility of truncated modes in series with springs
    };

    // Worst case per polarization: 3 fingers x (fret + pad) during a slide crossfade (8), hammer
    // pad, harmonic pair, palm pair, mute pair, pluck + aux dampers, 4 contacts -> 16 is ample.
    static constexpr int kMaxOps = 16;
    // Fret-contact candidates: speaking + 1, + 2, 12th, hammer target, 3 slap/pop strike frets
    static constexpr int kMaxCand = 4 + ArticulationFrame::kMaxStrikeFrets;
    // Response cache holds 2x the operator count so the LRU never has to evict a slot that the
    // current step is still using (every H operator also exists in V, so <= kMaxOps are live).
    static constexpr int kCache = 2 * kMaxOps;
    static constexpr int kCtrlInterval = 16; // control-rate tension / bend-geometry update

    void init(const StringParams& params, double sampleRate, const Config& cfg = {}) {
        p_ = params;
        p_.calibrate();
        fs_ = sampleRate;
        k_ = 1.0 / sampleRate;
        cfg_ = cfg;
        L_ = p_.length;
        mu_ = p_.linearDensity;

        const double maxSafeOmega = 1.80 / k_;
        const double tMax = p_.maxTension();

        std::vector<double> pw;
        for (int m = 1; m <= cfg_.maxModes; ++m) {
            double pm = m * kPi / L_;
            double omNominal = pm * std::sqrt((p_.tension + p_.bendingStiffness * pm * pm) / mu_);
            double omMax = pm * std::sqrt((tMax + p_.bendingStiffness * pm * pm) / mu_);
            if (omNominal > kTwoPi * cfg_.maxFreqHz || omMax > maxSafeOmega) break;
            pw.push_back(pm);
        }
        Nm_ = static_cast<int>(pw.size());
        Np_ = (Nm_ + 3) & ~3;
        const double norm = std::sqrt(2.0 / L_);
        pWave_.assign(Np_, 0.0);
        pWaveSq_.assign(Np_, 0.0);
        gamma_.assign(Np_, 0.0);
        muGamma_.assign(Np_, 0.0);
        for (int m = 0; m < Nm_; ++m) {
            pWave_[m] = pw[m];
            pWaveSq_[m] = pw[m] * pw[m];
            gamma_[m] = (((m + 1) % 2 == 1) ? 1.0 : -1.0) * norm / pw[m];
            muGamma_[m] = mu_ * gamma_[m];
        }

        for (int pol = 0; pol < 2; ++pol) {
            for (auto* vec : {&q_[pol], &qPrev_[pol], &v_[pol], &g_[pol], &r0_[pol]})
                vec->assign(Np_, 0.0);
            u_[pol] = uPrev_[pol] = vu_[pol] = gu_[pol] = 0.0;
            lastBridgeForce_[pol] = 0.0;
        }
        gC_.assign(Np_, 0.0);
        zeros_.assign(Np_, 0.0);
        extra_.assign(Np_, 0.0);
        for (auto& c : cache_) { c.t.assign(Np_, 0.0); c.phi = nullptr; c.ver = -1; c.stamp = 0; }
        kMode_.assign(Np_, 0.0);
        kKMode_.assign(Np_, 0.0);
        cMode_.assign(Np_, 0.0);
        invD_.assign(Np_, 0.0);
        mMinusHalfKC_.assign(Np_, 0.0);
        w0_.assign(Np_, 0.0);

        fretPhi_.assign(kNumFrets, std::vector<double>(Np_, 0.0));
        padPhi_.assign(kNumFrets, std::vector<double>(Np_, 0.0));
        fretB_.assign(kNumFrets, 0.0);
        fretX_.assign(kNumFrets + 1, 0.0);
        for (int f = 1; f <= kNumFrets; ++f) {
            double xf = p_.fretPosition(f);
            fretX_[f] = xf;
            fretB_[f - 1] = p_.barrierHeight(xf);
            fretBOff_[f - 1] = fretB_[f - 1] - p_.actionLine(xf); // action-independent part
            fillPhi(xf, fretPhi_[f - 1]);
            fillPhi(p_.padPosition(f), padPhi_[f - 1]);
        }
        art_.init(p_, k_);
        // Bottleneck dual-anchor grid (precomputed so a moving slide only rotates cache slots)
        const int nA = art_.numAnchors();
        anchorPhi_.assign(nA, std::vector<double>(Np_, 0.0));
        for (int a = 1; a < nA; ++a) fillPhi(StringArticulation::anchorPosition(a), anchorPhi_[a]);
        for (auto& d : dynPhi_) d.assign(Np_, 0.0);
        for (auto& v : dynVer_) v = ~0u;
        for (auto& f : fComb_) f.assign(Np_, 0.0);
        nutK_.assign(Np_, 0.0);
        neckPsi_.assign((kNumFrets + 1) * 2 * kNeckModes, 0.0);

        effectiveTension_ = p_.tension;
        updateStiffness();
        updateDamping();
        buildResidualTables();

        psi_ = std::sqrt(2.0 * cfg_.savGaugeEps);
        deltaTension_ = 0.0;
        ctrlCount_ = 0;
        droppedOps_ = 0;
        frame_ = ArticulationFrame{};
        neck_ = NeckState{};
    }

    void resetState() {
        for (int pol = 0; pol < 2; ++pol) {
            std::fill(q_[pol].begin(), q_[pol].end(), 0.0);
            std::fill(qPrev_[pol].begin(), qPrev_[pol].end(), 0.0);
            std::fill(v_[pol].begin(), v_[pol].end(), 0.0);
            u_[pol] = uPrev_[pol] = vu_[pol] = 0.0;
            lastBridgeForce_[pol] = 0.0;
        }
        psi_ = std::sqrt(2.0 * cfg_.savGaugeEps);
        deltaTension_ = 0.0;
        art_.resetTransients();
        resetNeckState();
    }

    // Add the static deflection of a string held at height h at x to the vertical displacement
    // (velocity untouched): q_m = R phi_m(x) / (T p_m^2 + EI p_m^4), R the holding force. Using
    // the stiff-string shape, not the ideal triangle, leaves no high-mode residue to ring.
    void shiftRestShape(double x, double h) {
        if (h == 0.0 || x <= 0.0 || x >= L_) return;
        fillPhi(x, extra_);
        double comp = 0.0, slopeSq = 0.0;
        for (int m = 0; m < Nm_; ++m) {
            const double phi = extra_[m];
            extra_[m] = phi / (pWaveSq_[m] * (effectiveTension_ + p_.bendingStiffness * pWaveSq_[m]));
            comp += phi * extra_[m];
            slopeSq += pWaveSq_[m] * extra_[m] * extra_[m];
        }
        const double R = h / comp;
        msimd::axpy(q_[0].data(), R, extra_.data(), Np_);
        msimd::axpy(qPrev_[0].data(), R, extra_.data(), Np_);
        // Its share on the saddle, including the tension the stretch itself adds
        const double dT = cfg_.enableNonlinearity
            ? std::max(0.0, p_.axialStiffness - effectiveTension_) / L_ * 0.5 * R * R * slopeSq : 0.0;
        art_.addPreload(R * x / L_ * (1.0 + dT / effectiveTension_));
    }

    // Neck mobility at both of the string's neck-side supports, in both polarisations (Yudasaka et al.
    // 2025; Fleischer & Zwicker 1998/1999; Pate et al. 2014). Allocation-free.
    //  - At the speaking fret the stiff fret clamp pushes on the neck modes instead of on ground: an
    //    exact 2x2 Schur complement per step (realizeOp), implicit like the clamp itself.
    //  - The nut end of the string moves with the neck, y(0) = n. In the pinned basis the elastic
    //    energy is 1/2 sum_m K_m (q_m - g_m n)^2 + T/(2L) (u - n)^2, g_m = norm / p_m the projection of
    //    the ramp 1 - x/L. Its cross terms are plain forces at time n (as K z^n is), so the coupling
    //    is explicit, needs no solve and keeps the discrete energy exactly.
    // Every string carries its own copy of the neck: strings do not hear each other through it.
    void setNeckMobility(const NeckMobilitySpec& spec) {
        neck_.enabled = spec.enabled;
        neck_.nm = std::min(spec.numModes, kNeckModes);
        neck_.np = (neck_.nm + 3) & ~3;
        std::fill(neckPsi_.begin(), neckPsi_.end(), 0.0);
        resetNeckState();
        if (!spec.enabled) return;
        for (int r = 0; r < kNeckModes; ++r) neck_.m[r] = neck_.k[r] = neck_.alpha[r] = neck_.B[r] = 0.0;
        for (int r = 0; r < neck_.nm; ++r) {
            const double mr = std::max(0.05, spec.modes[r].mass);
            const double wr = kTwoPi * std::clamp(spec.modes[r].freqHz, 30.0, 0.35 * fs_);
            const double kr = mr * wr * wr;
            const double cr = cfg_.enableDamping ? (2.0 * mr * std::clamp(spec.modes[r].zeta, 0.001, 0.25) * wr) : 0.0;
            neck_.m[r] = mr;
            neck_.k[r] = kr;
            neck_.alpha[r] = 1.0 / (mr / k_ + 0.5 * cr + 0.5 * k_ * kr);
            neck_.B[r] = mr / k_ - 0.5 * cr + 0.5 * k_ * kr;
            for (int f = 0; f <= kNumFrets; ++f) {
                neckPsi(f, 0)[r] = spec.shapeV[r][f];
                neckPsi(f, 1)[r] = spec.shapeH[r][f];
            }
        }
        for (int f = 0; f <= kNumFrets; ++f) {
            double vv = 0.0, vh = 0.0, hh = 0.0;
            for (int r = 0; r < neck_.nm; ++r) {
                const double a = neckPsi(f, 0)[r], b = neckPsi(f, 1)[r];
                vv += neck_.alpha[r] * a * a; vh += neck_.alpha[r] * a * b; hh += neck_.alpha[r] * b * b;
            }
            neck_.Y[f][0] = vv; neck_.Y[f][1] = vh; neck_.Y[f][2] = hh;
        }
        updateNutStiffness();
    }
    bool neckMobilityEnabled() const { return neck_.enabled; }
    // Displacement of the string's nut end with the neck
    double nutDisplacement(int pol) const {
        return neck_.enabled ? msimd::dot(neckPsi(0, pol), neck_.q, neck_.np) : 0.0;
    }

    // Initial displacement of one mode at rest; psi^{1/2} set from Bilbao Eq. 28 (zero velocity).
    void setInitialModeDisplacement(int pol, int modeIdx0, double amp) {
        if (modeIdx0 >= 0 && modeIdx0 < Nm_) {
            q_[pol][modeIdx0] = amp;
            qPrev_[pol][modeIdx0] = amp;
            v_[pol][modeIdx0] = 0.0;
        }
        double Vp = evaluateNonlinearPotential();
        psi_ = std::sqrt(2.0 * (Vp + cfg_.savGaugeEps));
    }

    // Gesture controls (all forwarded to the solver-independent articulation layer)
    void setBendSemitones(double semitones) { art_.setBendSemitones(semitones); }
    void setFret(int fret, double press01 = 1.0) { art_.setFret(fret, press01); }
    void setPalmMute(double mute01) { art_.setPalmMute(mute01); }
    void triggerPluck(const PluckEvent& ev) { art_.triggerPluck(ev); }
    // Setup: action at the nut and the 12th fret. Refreshes the fret-crown barrier heights in
    // place (no allocation, no transcendentals: action line + precomputed offset); the
    // articulation re-syncs the SAV scalar on the next step.
    void setActionHeights(double nutAction, double actionAt12th) {
        p_.nutAction = nutAction;
        p_.actionAt12th = actionAt12th;
        for (int f = 1; f <= kNumFrets; ++f) fretB_[f - 1] = p_.actionLine(fretX_[f]) + fretBOff_[f - 1];
        art_.setActionHeights(nutAction, actionAt12th);
    }
    // Fretless board on/off (roadmap 2.2): re-derive the fret contact heights; allocation-free
    void setFretless(bool on) {
        if (p_.fretless == on) return;
        p_.fretless = on;
        for (int f = 1; f <= kNumFrets; ++f) {
            fretB_[f - 1] = p_.barrierHeight(fretX_[f]);
            fretBOff_[f - 1] = fretB_[f - 1] - p_.actionLine(fretX_[f]);
        }
        art_.setFretless(on);
    }
    StringArticulation& articulation() { return art_; }
    const StringArticulation& articulation() const { return art_; }

    // Bridge interface for the joint 6-string solve. Velocities and mobilities refer to the
    // saddle displacement u_p; F is the force the string exerts ON the body (string feels -F).
    //   u_p^{n+1/2} = vFree[p] - sum_p' A[p][p'] F_p'
    struct BridgePrep {
        double vFree[2] = {0.0, 0.0};
        double A[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
        double deltaTension = 0.0;
    };

    // One SAV step (Bilbao et al. 2022, Eq. 34) with bordered mass matrix and centered point
    // operators:  P v+ = r,  P = M_d + sum_i W_i a_i a_i^T + beta beta^T,  M_d = M + k/2 C.
    // P^{-1} is applied in closed form: bordered Schur complement for M_d, Woodbury for the
    // point operators (cached M_d^{-1} a_i), Sherman-Morrison for beta (Bilbao Eq. 29).
    // Every solution vector is kept as a scalar combination of invD r0, invD g, w0 and t_i,
    // so the state is touched in three fused passes per step.
    PG_NOINLINE BridgePrep prepareStep() {
        const double k = k_;
        const double halfK = 0.5 * k;
        const double a = mu_ * L_ / 3.0;

        // 0. Gestures: articulation frame (fingers, hammer ODE, exciters, harmonics, mutes, slides)
        //    and the control-rate tension update (bends, vibrato, tremolo; no cache flush)
        Probe probe{this};
        art_.advance(probe, frame_);
        if (frame_.refret) {
            shiftRestShape(frame_.refretFromX, -frame_.refretFromH);
            shiftRestShape(frame_.refretToX, frame_.refretToH);
            art_.catchString(probe, frame_);
        }
        if (++ctrlCount_ >= kCtrlInterval) {
            ctrlCount_ = 0;
            if (art_.updateControl()) applyTension(art_.tension());
        }

        // 1. External point forces (pluck, pull-off hook / tap, friction squeak): one modal force
        //    vector per polarization plus the ramp (bridge) component sum F x/L.
        const double* fPhi[2] = {zeros_.data(), zeros_.data()};
        double fScale[2] = {0.0, 0.0};
        double fRamp[2] = {0.0, 0.0};
        if (frame_.nForces == 1) {
            double resid;
            const ForceRequest& fr = frame_.forces[0];
            const double* phi = resolvePhi(fr.pt, resid);
            for (int pol = 0; pol < 2; ++pol) {
                fPhi[pol] = phi;
                fScale[pol] = k * fr.F[pol];
                fRamp[pol] = fr.F[pol] * fr.pt.x / L_;
            }
        } else if (frame_.nForces > 1) {
            for (int i = 0; i < frame_.nForces; ++i) {
                double resid;
                const ForceRequest& fr = frame_.forces[i];
                const double* phi = resolvePhi(fr.pt, resid);
                for (int pol = 0; pol < 2; ++pol) {
                    if (i == 0) msimd::scale(fComb_[pol].data(), fr.F[pol], phi, Np_);
                    else msimd::axpy(fComb_[pol].data(), fr.F[pol], phi, Np_);
                    fRamp[pol] += fr.F[pol] * fr.pt.x / L_;
                }
            }
            for (int pol = 0; pol < 2; ++pol) { fPhi[pol] = fComb_[pol].data(); fScale[pol] = k; }
        }

        fRamp[0] -= art_.bridgePreload();

        // The nut end moves with the neck: K_m g_m n on the modes (passB), T/L n on the ramp
        double nut[2] = {0.0, 0.0};
        if (neck_.enabled) {
            msimd::dot2(neck_.q, neckPsi(0, 0), neckPsi(0, 1), neck_.np, nut[0], nut[1]);
            for (int pol = 0; pol < 2; ++pol) fRamp[pol] += kuu_ * nut[pol];
        }

        // 2. Pass A: nonlinear potential V'(z^n), Kirchhoff-Carrier tension, contact gradients
        const double Vp = evaluateNonlinearPotential();
        // A moving obstacle (choke-out lift, barrier candidate set change) changes V at fixed z:
        // restart the SAV scalar so psi^2/2 = V + eps again.
        if (frame_.obstacleChanged) psi_ = std::sqrt(2.0 * (Vp + cfg_.savGaugeEps));
        const double gScale = 1.0 / std::sqrt(2.0 * (Vp + cfg_.savGaugeEps)); // g = gScale grad
        const double bS = halfK * gScale;                                       // beta = bS grad

        // 3. Point operators (centered springs / dampers): stiff clamps, then the fret contacts,
        //    then the soft dampers, so the contacts are never the ones dropped at capacity.
        neck_.active = false;
        neck_.cross = 0.0;
        if (neck_.enabled) {
            // Free neck update under the string's pull on the nut, F = sum_m K_m g_m q_m + T/L u - K_nut n
            double pull[2];
            for (int pol = 0; pol < 2; ++pol) pull[pol] = nutPull_[pol] + kuu_ * u_[pol] - nutKself_ * nut[pol];
            neckFreeUpdate(pull[0], pull[1]);
        }
        nOps_[0] = nOps_[1] = 0;
        for (int i = 0; i < frame_.nOps; ++i)
            if (frame_.ops[i].beforeContacts) realizeOp(frame_.ops[i]);
        for (int b = 0; b < numContacts_; ++b) {
            addOp(0, contactAu_[b], fretPhi_[contactFret_[b]].data(), 0.0, contactC_[b], 0.0, 0.0);
        }
        for (int i = 0; i < frame_.nOps; ++i)
            if (!frame_.ops[i].beforeContacts) realizeOp(frame_.ops[i]);
        prepareWoodbury(0);
        if (nOps_[1] > 0 && sameOpsAsV()) {
            for (int i = 0; i < nOps_[1]; ++i) ops_[1][i].ci = ops_[0][i].ci;
            if (!factorMatches(1)) {
                std::copy(&chol_[0][0][0], &chol_[0][0][0] + kMaxOps * kMaxOps, &chol_[1][0][0]);
                std::copy(cholInvDiag_[0], cholInvDiag_[0] + kMaxOps, cholInvDiag_[1]);
                storeFactorSignature(1);
            }
        } else {
            prepareWoodbury(1);
        }

        // 4. Pass B per polarization: r0 (RHS without SAV and point-op terms), g, and the dot
        //    products the closed-form solve needs.
        double gDotVPrev = 0.0;
        for (int pol = 0; pol < 2; ++pol) {
            PolSolve& s = sol_[pol];
            passB(pol, fPhi[pol], fScale[pol], nut[pol]);
            s.r0u = a * vu_[pol] + mu_ * s.gamV - k * kuu_ * u_[pol] + k * fRamp[pol];
            gDotVPrev += s.gv + gu_[pol] * vu_[pol];
            for (int i = 0; i < nOps_[pol]; ++i) {
                const Op& op = ops_[pol][i];
                const CacheEntry& c = cache_[op.ci];
                msimd::dot4(op.phi, c.t.data(), q_[pol].data(), v_[pol].data(),
                            r0_[pol].data(), g_[pol].data(), Np_, s.pq[i], s.pv[i], s.tr[i], s.tg[i]);
            }
        }
        // SAV coefficient on grad in the RHS: k g psi^- + beta (beta^T v^-)
        const double cg = k * gScale * psi_ + bS * bS * gDotVPrev;

        // 5. Closed-form solve per polarization
        double sumGx = 0.0, sumGw = 0.0;
        const bool cross = neck_.cross != 0.0;
        if (neck_.active) refreshNeckResponse();
        for (int pol = 0; pol < 2; ++pol) {
            PolSolve& s = sol_[pol];
            const int K = nOps_[pol];
            const double gu = gu_[pol];
            s.xuR0 = (s.r0u - s.wr) * invSchur_;
            s.xuG = (gu - s.wg) * invSchur_;
            const double gR0 = gu * s.xuR0 + s.dr - s.xuR0 * s.wg;   // grad^T M_d^{-1} r0
            const double gG = gu * s.xuG + s.dg - s.xuG * s.wg;      // grad^T M_d^{-1} grad
            double gt[kMaxOps], tu[kMaxOps], h[kMaxOps], aG[kMaxOps], lam[kMaxOps];
            for (int i = 0; i < K; ++i) {
                const Op& op = ops_[pol][i];
                const CacheEntry& c = cache_[op.ci];
                tu[i] = c.tu;
                gt[i] = s.tg[i] + gu * c.tu;                         // grad^T t_i
                aG[i] = gt[i];                                       // a_i^T M_d^{-1} grad
                const double yN = s.pq[i] + op.au * u_[pol];
                const double vN = s.pv[i] + op.au * vu_[pol];
                s.c[i] = -k * op.kS * (yN - op.yT) + (0.5 * k * k * op.kS - halfK * op.c) * vN + k * op.c * op.vT;
            }
            if (cross) { // fret clamp on the neck: the other polarisation's share of the force
                const int i = neck_.op[pol], io = neck_.op[1 - pol];
                const Op& oo = ops_[1 - pol][io];
                const double yO = sol_[1 - pol].pq[io] + oo.au * u_[1 - pol];
                const double vO = sol_[1 - pol].pv[io] + oo.au * vu_[1 - pol];
                const double kx = neck_.cross * neck_.kS, cx = neck_.cross * neck_.c;
                s.c[i] += -k * kx * (yO - oo.yT) + (0.5 * k * k * kx - halfK * cx) * vO + k * cx * oo.vT;
            }
            // Woodbury right-hand sides: A^T M_d^{-1} r
            for (int j = 0; j < K; ++j) {
                double hj = s.tr[j] + cache_[ops_[pol][j].ci].tu * s.r0u - cg * aG[j];
                for (int i = 0; i < K; ++i) hj += s.c[i] * gram_[ops_[pol][j].ci][ops_[pol][i].ci];
                h[j] = hj;
            }
            cholSolve(pol, h, lam);
            cholSolve(pol, aG, s.muW);
            if (K > 0 && nuStamp_[pol] != sig_[pol].stamp) { // depends on the operators only
                cholSolve(pol, tu, s.nu);
                nuStamp_[pol] = sig_[pol].stamp;
            }
            double gx = gR0 - cg * gG, gw = gG, gte = s.xuG;
            double xU = s.xuR0 - cg * s.xuG, wvU = s.xuG, teU = invSchur_;
            for (int i = 0; i < K; ++i) {
                s.cx[i] = s.c[i] - lam[i];
                gx += s.cx[i] * gt[i];
                gw -= s.muW[i] * gt[i];
                gte -= s.nu[i] * gt[i];
                xU += s.cx[i] * tu[i];
                wvU -= s.muW[i] * tu[i];
                teU -= s.nu[i] * tu[i];
            }
            s.gte = gte;
            s.xU = xU;
            s.wvU = wvU;
            s.teU = teU;
            sumGx += gx;
            sumGw += gw;
            if (neck_.active && pol < neck_.nPol) { // a^T B^{-1} (r, grad), a the fret operator, B the matrix so far
                s.ax = lam[neck_.op[pol]] * nkr_.iW[pol];
                s.aw = s.muW[neck_.op[pol]] * nkr_.iW[pol];
            }
        }
        if (cross) coupleThroughNeck(sumGx, sumGw);
        // 6. Sherman-Morrison for the SAV rank-1 term (Bilbao Eq. 29), across both polarizations
        const double bS2 = bS * bS;
        const double denom = 1.0 + std::max(0.0, bS2 * sumGw);
        sm_ = bS2 * sumGx / denom;
        cg_ = cg;
        bScale_ = bS;
        BridgePrep prep{};
        prep.deltaTension = art_.dynamicTension(deltaTension_, frame_.refret);
        for (int pol = 0; pol < 2; ++pol) {
            PolSolve& s = sol_[pol];
            s.xU -= sm_ * s.wvU;
            cTe_[pol] = bS2 * s.gte / denom;
            prep.vFree[pol] = s.xU;
        }
        for (int p = 0; p < 2; ++p)
            for (int pp = 0; pp < 2; ++pp)
                prep.A[p][pp] = k * ((p == pp ? sol_[p].teU : cross ? nkr_.teCross : 0.0) - sol_[p].wvU * cTe_[pp]);
        const double off = 0.5 * (prep.A[0][1] + prep.A[1][0]); // symmetric in exact arithmetic
        prep.A[0][1] = prep.A[1][0] = off;
        return prep;
    }

    // v+ = x - k F_p t_e,p + k (sum_p' F_p' cTe_p') w_p   (string feels -F at the saddle)
    void finishStep(double fBridgeOnBodyV = 0.0, double fBridgeOnBodyH = 0.0) {
        const double F[2] = {fBridgeOnBodyV, fBridgeOnBodyH};
        const int N = Np_;
        const double k = k_;
        const double mix = k * (F[0] * cTe_[0] + F[1] * cTe_[1]);
        const bool cross = neck_.cross != 0.0;
        const double vuPrev[2] = {vu_[0], vu_[1]};
        double vFret[2] = {0.0, 0.0};
        double gDotSum = 0.0;
        for (int pol = 0; pol < 2; ++pol) {
            const PolSolve& s = sol_[pol];
            const double kF = k * F[pol];
            const double alpha = -cg_ - sm_ + mix;
            const double beta = -s.xuR0 - alpha * s.xuG + kF * invSchur_;
            const int K = nOps_[pol];
            // Operator responses: the first two inline in the fused pass, the rest pre-summed
            const double* t0 = zeros_.data();
            const double* t1 = zeros_.data();
            const double* ex = zeros_.data();
            double C0 = 0.0, C1 = 0.0;
            const double xi = cross ? s.xiX - (sm_ - mix) * s.xiW - k * (F[0] * nkr_.xiE[0][pol] + F[1] * nkr_.xiE[1][pol]) : 0.0;
            for (int i = 0; i < K; ++i) {
                double Ci = s.cx[i] + (sm_ - mix) * s.muW[i] + kF * s.nu[i];
                if (cross) Ci -= xi * nkr_.rho[pol][i];
                const double* t = cache_[ops_[pol][i].ci].t.data();
                if (i == 0) { t0 = t; C0 = Ci; }
                else if (i == 1) { t1 = t; C1 = Ci; }
                else if (i == 2) { msimd::scale(extra_.data(), Ci, t, N); ex = extra_.data(); }
                else msimd::axpy(extra_.data(), Ci, t, N);
            }
            double vuNew = s.xU - kF * s.teU + mix * s.wvU;
            if (cross) vuNew -= k * F[1 - pol] * nkr_.teCross;
            // New string velocity at the speaking fret (a^T v+), for the force on the neck
            if (neck_.active && pol < neck_.nPol)
                vFret[pol] = s.ax - (sm_ - mix) * s.aw - kF * nkr_.ae[pol] - xi * nkr_.aa[pol];
            gDotSum += gu_[pol] * (vuNew + vu_[pol]) + s.gv;
            vu_[pol] = vuNew;
            uPrev_[pol] = u_[pol];
            u_[pol] += k * vuNew;
#if defined(__AVX2__)
            {
                double gv = 0.0;
                if (K == 0) gv = passC<0, false>(pol, alpha, beta, C0, C1, t0, t1, ex);
                else if (K == 1) gv = passC<1, false>(pol, alpha, beta, C0, C1, t0, t1, ex);
                else if (K == 2) gv = passC<2, false>(pol, alpha, beta, C0, C1, t0, t1, ex);
                else gv = passC<2, true>(pol, alpha, beta, C0, C1, t0, t1, ex);
                gDotSum += gv;
            }
#else
            double* qP = q_[pol].data();
            double* qPrevP = qPrev_[pol].data();
            double* vP = v_[pol].data();
            const double* gP = g_[pol].data();
            const double* rP = r0_[pol].data();
            const double* iD = invD_.data();
            const double* w0 = w0_.data();
            for (int m = 0; m < N; ++m) {
                double vNew = iD[m] * (rP[m] + alpha * gP[m]) + beta * w0[m] + C0 * t0[m] + C1 * t1[m] + ex[m];
                gDotSum += gP[m] * vNew;
                vP[m] = vNew;
                qPrevP[m] = qP[m];
                qP[m] += k * vNew;
            }
#endif
            lastBridgeForce_[pol] = F[pol];
        }
        psi_ += bScale_ * gDotSum; // Bilbao Eq. 23c / 34c: psi+ = psi- + beta^T (v+ + v-)

        // Neck modes under the solved force of the fret clamp
        if (neck_.enabled) {
            double fFret[2] = {0.0, 0.0};
            if (neck_.active) {
                double e[2] = {0.0, 0.0};
                for (int pol = 0; pol < neck_.nPol; ++pol) {
                    const Op& op = ops_[pol][neck_.op[pol]];
                    const PolSolve& s = sol_[pol];
                    const double yN = s.pq[neck_.op[pol]] + op.au * uPrev_[pol];
                    const double vOld = s.pv[neck_.op[pol]] + op.au * vuPrev[pol];
                    const double vNew = vFret[pol];
                    e[pol] = neck_.kS * (yN + 0.5 * k * (vNew - vOld) - op.yT) + neck_.c * (0.5 * (vNew + vOld) - op.vT);
                }
                fFret[0] = neck_.dInv[0] * e[0] + neck_.cross * e[1];
                fFret[1] = neck_.cross * e[0] + neck_.dInv[1] * e[1];
            }
            neckFinish(fFret[0], fFret[1]);
        }
    }

#if defined(__AVX2__)
    // Pass C: v+ = invD (r0 + alpha g) + beta w0 + C0 t0 + C1 t1 (+ ex); q-history update;
    // returns g . v+. Unused operator streams are compiled out.
    template <int kNT, bool kEx>
    double passC(int pol, double alpha, double beta, double C0, double C1,
                 const double* t0, const double* t1, const double* ex) {
        const int N = Np_;
        double* qP = q_[pol].data();
        double* qPrevP = qPrev_[pol].data();
        double* vP = v_[pol].data();
        const double* gP = g_[pol].data();
        const double* rP = r0_[pol].data();
        const double* iD = invD_.data();
        const double* w0 = w0_.data();
        const __m256d vA = _mm256_set1_pd(alpha), vB = _mm256_set1_pd(beta), vK = _mm256_set1_pd(k_);
        const __m256d vC0 = _mm256_set1_pd(C0), vC1 = _mm256_set1_pd(C1);
        __m256d acc = _mm256_setzero_pd();
        for (int m = 0; m < N; m += 4) {
            const __m256d gm = _mm256_loadu_pd(gP + m);
            __m256d vNew = _mm256_mul_pd(_mm256_loadu_pd(iD + m), _mm256_fmadd_pd(vA, gm, _mm256_loadu_pd(rP + m)));
            vNew = _mm256_fmadd_pd(vB, _mm256_loadu_pd(w0 + m), vNew);
            if constexpr (kNT >= 1) vNew = _mm256_fmadd_pd(vC0, _mm256_loadu_pd(t0 + m), vNew);
            if constexpr (kNT >= 2) vNew = _mm256_fmadd_pd(vC1, _mm256_loadu_pd(t1 + m), vNew);
            if constexpr (kEx) vNew = _mm256_add_pd(vNew, _mm256_loadu_pd(ex + m));
            acc = _mm256_fmadd_pd(gm, vNew, acc);
            _mm256_storeu_pd(vP + m, vNew);
            const __m256d qOld = _mm256_loadu_pd(qP + m);
            _mm256_storeu_pd(qPrevP + m, qOld);
            _mm256_storeu_pd(qP + m, _mm256_fmadd_pd(vK, vNew, qOld));
        }
        return msimd::hsum(acc);
    }
#endif

    // Standalone step: rigid bridge (u_p held at 0 by the string's own 2x2 constraint solve)
    // or free bridge end (no coupling force).
    void step() {
        BridgePrep pr = prepareStep();
        double F[2] = {0.0, 0.0};
        if (cfg_.rigidBridge) {
            const double det = pr.A[0][0] * pr.A[1][1] - pr.A[0][1] * pr.A[1][0];
            F[0] = (pr.A[1][1] * pr.vFree[0] - pr.A[0][1] * pr.vFree[1]) / det;
            F[1] = (pr.A[0][0] * pr.vFree[1] - pr.A[1][0] * pr.vFree[0]) / det;
        }
        finishStep(F[0], F[1]);
    }

    // Force exerted by the string on the bridge = the constraint force of the last step
    // (Debut & Antunes Eq. 6 F_c, at the string/bridge contact).
    double rigidBridgeForce(int pol) const { return lastBridgeForce_[pol]; }
    double bridgeForce(int pol) const { return lastBridgeForce_[pol]; }

    double displacementAt(int pol, double x) const {
        const double norm = std::sqrt(2.0 / L_);
        double y = (x / L_) * u_[pol];
        for (int m = 0; m < Nm_; ++m) y += norm * std::sin(pWave_[m] * x) * q_[pol][m];
        return y;
    }

    double velocityAt(int pol, double x) const {
        const double norm = std::sqrt(2.0 / L_);
        double vy = (x / L_) * vu_[pol];
        for (int m = 0; m < Nm_; ++m) vy += norm * std::sin(pWave_[m] * x) * v_[pol][m];
        return vy;
    }

    // Weighted readout; weights has Np modal entries followed by one ramp (u) entry.
    void weightedDispAndVel(int pol, const std::vector<double>& weights,
                            double& outDisp, double& outVel) const {
        double y, vy;
        msimd::dot2(weights.data(), q_[pol].data(), v_[pol].data(), Np_, y, vy);
        outDisp = y + weights[Np_] * u_[pol];
        outVel = vy + weights[Np_] * vu_[pol];
    }

    double weightedDisplacement(int pol, const std::vector<double>& weights) const {
        double d = 0.0, v = 0.0; weightedDispAndVel(pol, weights, d, v); return d;
    }
    double weightedVelocity(int pol, const std::vector<double>& weights) const {
        double d = 0.0, v = 0.0; weightedDispAndVel(pol, weights, d, v); return v;
    }

    // Gaussian pole-piece aperture (Fourier transform applied per mode), optional humbucker pair.
    std::vector<double> buildPickupWeights(double xPu, double apertureW, double humbuckerSpacing = 0.0) const {
        std::vector<double> w(Np_ + 1, 0.0);
        const double sigma = apertureW / 2.355;
        const double norm = std::sqrt(2.0 / L_);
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
        w[Np_] = xPu / L_; // the ramp is linear: its aperture average at x_pu is x_pu/L
        return w;
    }

    // Discrete Hamiltonian H^{n+1/2} (Bilbao Eq. 37 with bordered M; excludes point-spring energy)
    double computeDiscreteEnergy() const {
        const double a = mu_ * L_ / 3.0;
        double e = 0.0;
        for (int pol = 0; pol < 2; ++pol) {
            double bDotV = 0.0, vv = 0.0, pot = 0.0;
            for (int m = 0; m < Nm_; ++m) {
                bDotV += gamma_[m] * v_[pol][m];
                vv += v_[pol][m] * v_[pol][m];
                pot += kMode_[m] * q_[pol][m] * qPrev_[pol][m];
            }
            const double vu = vu_[pol];
            e += 0.5 * (a * vu * vu + 2.0 * mu_ * vu * bDotV + mu_ * vv);
            e += 0.5 * (pot + kuu_ * u_[pol] * uPrev_[pol]);
        }
        return e + 0.5 * psi_ * psi_ + neckMechanicalEnergy();
    }

    // Kinetic part of the string energy (the static fretting/clamp potential excluded): a measure
    // of how much the string is actually vibrating
    double kineticEnergy() const {
        const double a = mu_ * L_ / 3.0;
        double e = 0.0;
        for (int pol = 0; pol < 2; ++pol) {
            double bDotV = 0.0, vv = 0.0;
            for (int m = 0; m < Nm_; ++m) { bDotV += gamma_[m] * v_[pol][m]; vv += v_[pol][m] * v_[pol][m]; }
            const double vu = vu_[pol];
            e += 0.5 * (a * vu * vu + 2.0 * mu_ * vu * bDotV + mu_ * vv);
        }
        return e;
    }

    // Neck modes (centered stiffness: 1/4 k (q^{n+1}^2 + q^n^2)) and the nut's share of the string's
    // elastic energy (explicit: products of neighbouring steps)
    double neckMechanicalEnergy() const {
        if (!neck_.enabled) return 0.0;
        double e = 0.0;
        for (int r = 0; r < neck_.nm; ++r)
            e += 0.5 * neck_.m[r] * neck_.v[r] * neck_.v[r]
               + 0.25 * neck_.k[r] * (neck_.q[r] * neck_.q[r] + neck_.qPrev[r] * neck_.qPrev[r]);
        for (int pol = 0; pol < 2; ++pol) {
            const double n1 = msimd::dot(neckPsi(0, pol), neck_.q, neck_.np);
            const double n0 = msimd::dot(neckPsi(0, pol), neck_.qPrev, neck_.np);
            const double s1 = msimd::dot(nutK_.data(), q_[pol].data(), Np_) + kuu_ * u_[pol];
            const double s0 = msimd::dot(nutK_.data(), qPrev_[pol].data(), Np_) + kuu_ * uPrev_[pol];
            e += 0.5 * (nutKself_ * n1 * n0 - n1 * s0 - n0 * s1);
        }
        return e;
    }

    // Potential energy of all active point springs (centered, as above; incl. the fret on the neck)
    double pointSpringEnergy() const {
        double e = 0.0;
        for (int pol = 0; pol < 2; ++pol) {
            for (int i = 0; i < nOps_[pol]; ++i) {
                const Op& op = ops_[pol][i];
                if (op.kS <= 0.0) continue;
                double yCur = op.au * u_[pol] + msimd::dot(op.phi, q_[pol].data(), Np_);
                double yPrev = op.au * uPrev_[pol] + msimd::dot(op.phi, qPrev_[pol].data(), Np_);
                double kS = op.kS, yT = op.yT;
                if (neck_.enabled && neck_.active && pol < neck_.nPol && i == neck_.op[pol]) {
                    kS = neck_.kS;
                    yT = neck_.rest[pol];
                    yCur -= msimd::dot(neckPsi(neck_.fret, pol), neck_.q, neck_.np);
                    yPrev -= msimd::dot(neckPsi(neck_.fret, pol), neck_.qPrev, neck_.np);
                }
                e += 0.25 * kS * ((yCur - yT) * (yCur - yT) + (yPrev - yT) * (yPrev - yT));
            }
        }
        return e;
    }

    int numModes() const { return Nm_; }
    // Diagnostics for the expressive-technique tests
    int dampingVersion() const { return dVersion_; }   // bumps only on a damping (M_d) refresh
    unsigned droppedOps() const { return droppedOps_ + art_.droppedRequests_; }
    int activeOps(int pol) const { return nOps_[pol]; }
    double effectiveTension() const { return effectiveTension_; }
    double contactEnergy() const { return contactEnergy_; } // accumulated barrier potential (J*steps)
    uint32_t contactFretMask() const { return contactFretMask_; } // bit f-1: fret f has been touched
    double modalAmplitude(int pol, int m) const { return (m >= 0 && m < Nm_) ? q_[pol][m] : 0.0; }
    double modalVelocity(int pol, int m) const { return (m >= 0 && m < Nm_) ? v_[pol][m] : 0.0; }
    double modalStiffness(int m) const { return (m >= 0 && m < Nm_) ? kMode_[m] : 0.0; }
    double linearDensity() const { return mu_; }
    double deltaTension() const { return deltaTension_; }
    double bridgeDisplacement(int pol) const { return u_[pol]; }
    const StringParams& params() const { return p_; }

private:
    struct Op {
        double au = 0.0;           // ramp coefficient x_c / L
        const double* phi = nullptr;
        double kS = 0.0;           // spring stiffness (N/m)
        double c = 0.0;            // damping (Ns/m)
        double yT = 0.0;           // spring rest position (m)
        double vT = 0.0;           // damper reference velocity (m/s): force -c (v - vT)
        double W = 0.0;            // coefficient in P: k c/2 + k^2 kS/2
        int ci = -1;               // response cache slot
    };
    // Cached t = M_d^{-1} a for an operator vector a = (au, phi). Shared by both polarizations
    // (M_d is identical for V and H); invalidated when M_d changes or phi is rewritten.
    struct CacheEntry {
        const double* phi = nullptr;
        double au = 0.0;
        int ver = -1;
        std::vector<double> t;
        double tu = 0.0;
        unsigned stamp = 0;
    };
    // Per-polarization scalars of the closed-form solve
    struct PolSolve {
        double gamV = 0.0, gv = 0.0, dr = 0.0, dg = 0.0, wr = 0.0, wg = 0.0;
        double r0u = 0.0, xuR0 = 0.0, xuG = 0.0;
        double xU = 0.0, wvU = 0.0, teU = 0.0, gte = 0.0;
        double pq[kMaxOps]{}, pv[kMaxOps]{}, tr[kMaxOps]{}, tg[kMaxOps]{};
        double c[kMaxOps]{}, cx[kMaxOps]{}, muW[kMaxOps]{}, nu[kMaxOps]{};
        double ax = 0.0, aw = 0.0, xiX = 0.0, xiW = 0.0; // fret clamp on the neck (coupleThroughNeck)
    };

    void fillPhi(double x, std::vector<double>& phi) const {
        const double norm = std::sqrt(2.0 / L_);
        for (int m = 0; m < Nm_; ++m) phi[m] = norm * std::sin(pWave_[m] * x);
    }

    void invalidateCache(const double* phi) {
        for (int i = 0; i < kCache; ++i) {
            if (cache_[i].phi == phi) {
                cache_[i].ver = -1;
                ++cacheEpoch_;
                for (int j = 0; j < kCache; ++j) gramOk_[i][j] = gramOk_[j][i] = false;
            }
        }
    }

    bool sameOpsAsV() const {
        if (nOps_[0] != nOps_[1]) return false;
        for (int i = 0; i < nOps_[0]; ++i) {
            const Op& a = ops_[0][i];
            const Op& b = ops_[1][i];
            if (a.phi != b.phi || a.au != b.au || a.W != b.W) return false;
        }
        return true;
    }

    bool inUseThisStep(int slot) const {
        for (int pol = 0; pol < 2; ++pol)
            for (int i = 0; i < nOps_[pol]; ++i)
                if (ops_[pol][i].ci == slot) return true;
        return false;
    }

    int cacheSlot(const double* phi, double au, int hint) {
        // Fast path: the operator at this position used the same slot last step
        if (hint >= 0) {
            CacheEntry& c = cache_[hint];
            if (c.phi == phi && c.au == au && c.ver == dVersion_) { c.stamp = ++stampCounter_; return hint; }
        }
        for (int i = 0; i < kCache; ++i) {
            CacheEntry& c = cache_[i];
            if (c.phi == phi && c.au == au && c.ver == dVersion_) { c.stamp = ++stampCounter_; return i; }
        }
        // Evict the least recently used slot not already used by the current operator set
        int victim = -1;
        for (int i = 0; i < kCache; ++i) {
            if (inUseThisStep(i)) continue;
            if (victim < 0 || cache_[i].stamp < cache_[victim].stamp) victim = i;
        }
        if (victim < 0) victim = 0;
        CacheEntry& c = cache_[victim];
        c.phi = phi; c.au = au; c.ver = dVersion_; c.stamp = ++stampCounter_;
        c.tu = applyMdInv(au, phi, c.t.data());
        ++cacheEpoch_;
        for (int j = 0; j < kCache; ++j) gramOk_[victim][j] = gramOk_[j][victim] = false;
        return victim;
    }

    void addOp(int pol, double au, const double* phi, double kS, double c, double yT, double vT) {
        const double W = 0.5 * k_ * c + 0.5 * k_ * k_ * kS;
        if (W <= 0.0) return;
        if (nOps_[pol] >= kMaxOps) { ++droppedOps_; return; }
        ops_[pol][nOps_[pol]++] = Op{au, phi, kS, c, yT, vT, W, -1};
    }

    // Map an articulation point to its mode-shape vector. Static points (frets, pads, bottleneck
    // anchors) are precomputed with exact static-correction residuals; dynamic points have one
    // preallocated buffer each, rebuilt (and its cached M_d^-1 response invalidated) only when
    // the articulation moved it. resid < 0: no static correction (soft springs / dampers).
    const double* resolvePhi(const PointRef& pt, double& resid) {
        switch (pt.kind) {
        case PointKind::Fret: resid = residFretTab_[pt.idx]; return fretPhi_[pt.idx - 1].data();
        case PointKind::Pad: resid = residPadTab_[pt.idx]; return padPhi_[pt.idx - 1].data();
        case PointKind::Anchor: resid = residAnchorTab_[pt.idx]; return anchorPhi_[pt.idx].data();
        default: break;
        }
        resid = -1.0;
        const int di = dynIndex(pt.kind);
        const auto& d = art_.dyn(pt.kind);
        std::vector<double>& buf = dynPhi_[di];
        if (dynVer_[di] != d.version) {
            dynVer_[di] = d.version;
            if (d.halfWidth > 0.0) fillWindowedPhi(d.x, d.halfWidth, buf);
            else fillPhi(d.x, buf);
            invalidateCache(buf.data());
        }
        return buf.data();
    }

    void realizeOp(const OpRequest& op) {
        double resid;
        const double* phi = resolvePhi(op.pt, resid);
        const double au = op.pt.x / L_;
        double kS = op.kS;
        if (kS > 0.0 && resid >= 0.0) kS = springWithStaticCorrection(kS, resid);
        const double c = cfg_.enableDamping ? op.c : 0.0;
        if (neck_.enabled && !neck_.active && op.pt.kind == PointKind::Fret && (op.polMask & 1u) &&
            op.pt.idx == frame_.barrierBaseFret && op.pt.idx >= 1 && op.pt.idx <= kNumFrets && kS > 0.0 &&
            std::max(nOps_[0], nOps_[1]) < kMaxOps) {
            // The clamp stands on the neck. Eliminating the modes' centered update leaves the force
            // D^{-1} (kS (y - yT - yNeck) + c (v - vT - vNeck)),  D = I + (k kS + c)/2 Y,  Y the 2x2 step
            // mobility of the neck: a softer clamp per polarisation plus a cross term D^{-1}_VH.
            const int f = op.pt.idx;
            const int nPol = (op.polMask & 2u) ? 2 : 1;
            if (f != neck_.fret || nPol != neck_.nPol || kS != neck_.kS || c != neck_.c) {
                const double h = 0.5 * (k_ * kS + c);
                const double a = 1.0 + h * neck_.Y[f][0];
                if (nPol == 2) {
                    const double b = h * neck_.Y[f][1], d = 1.0 + h * neck_.Y[f][2];
                    const double iDet = 1.0 / (a * d - b * b);
                    neck_.dInv[0] = d * iDet;
                    neck_.dInv[1] = a * iDet;
                    neck_.dCross = -b * iDet;
                } else {
                    neck_.dInv[0] = 1.0 / a;
                    neck_.dInv[1] = neck_.dCross = 0.0;
                }
            }
            neck_.nPol = nPol;
            neck_.cross = neck_.dCross;
            neck_.active = true;
            neck_.fret = f;
            neck_.kS = kS;
            neck_.c = c;
            for (int pol = 0; pol < neck_.nPol; ++pol) {
                double yN, vN;
                msimd::dot2(neckPsi(f, pol), neck_.qFree, neck_.vBarFree, neck_.np, yN, vN);
                neck_.rest[pol] = op.yT[pol];
                neck_.op[pol] = nOps_[pol];
                addOp(pol, au, phi, kS * neck_.dInv[pol], c * neck_.dInv[pol], op.yT[pol] + yN, op.vT[pol] + vN);
            }
            return;
        }
        for (int pol = 0; pol < 2; ++pol)
            if (op.polMask & (1u << pol)) addOp(pol, au, phi, kS, c, op.yT[pol], op.vT[pol]);
    }

    // The cross term W (a_V a_H^T + a_H a_V^T) of the fret clamp on the neck, added to the solves of the
    // two polarisations by a 2x2 low-rank update (between the Woodbury and Sherman-Morrison steps).
    // For any right-hand side z:  B'^{-1} z = B^{-1} z - sum_p (B^{-1} a_p) xi_p,
    //   xi = (M^{-1} + diag(a^T B^{-1} a))^{-1} (a_V^T B^{-1} z, a_H^T B^{-1} z),  M = [0 W; W 0].
    void coupleThroughNeck(double& sumGx, double& sumGw) {
        PolSolve& V = sol_[0];
        PolSolve& H = sol_[1];
        nkr_.xi(V.ax, H.ax, V.xiX, H.xiX);
        nkr_.xi(V.aw, H.aw, V.xiW, H.xiW);
        sumGx -= V.aw * V.xiX + H.aw * H.xiX;
        sumGw -= V.aw * V.xiW + H.aw * H.xiW;
        for (int p = 0; p < 2; ++p) {
            PolSolve& s = sol_[p];
            s.xU -= nkr_.ae[p] * s.xiX;
            s.wvU -= nkr_.ae[p] * s.xiW;
            s.gte -= V.aw * nkr_.xiE[p][0] + H.aw * nkr_.xiE[p][1];
            s.teU -= nkr_.ae[p] * nkr_.xiE[p][p];
        }
    }
    // The parts of that update that depend only on the operators: with a the fret operator,
    // rho -> B^{-1} a, aa = a^T B^{-1} a, ae = a^T B^{-1} e_u, and xi for e_u of each polarisation.
    // Refreshed when a factor or the clamp changes (fingering, tension), not every step.
    void refreshNeckResponse() {
        NeckResponse& n = nkr_;
        const double W = neck_.cross * (0.5 * k_ * neck_.c + 0.5 * k_ * k_ * neck_.kS);
        const unsigned s0 = sig_[0].stamp, s1 = neck_.nPol == 2 ? sig_[1].stamp : 0u;
        if (n.W == W && n.stamp[0] == s0 && n.stamp[1] == s1 && n.op[0] == neck_.op[0] && n.op[1] == neck_.op[1]) return;
        n.W = W;
        n.stamp[0] = s0; n.stamp[1] = s1;
        n.op[0] = neck_.op[0]; n.op[1] = neck_.op[1];
        for (int pol = 0; pol < neck_.nPol; ++pol) {
            const int i = neck_.op[pol];
            n.iW[pol] = 1.0 / ops_[pol][i].W;
            double e[kMaxOps]{}, tu[kMaxOps], nu[kMaxOps];
            e[i] = n.iW[pol];
            for (int j = 0; j < nOps_[pol]; ++j) tu[j] = cache_[ops_[pol][j].ci].tu;
            cholSolve(pol, e, n.rho[pol]);
            cholSolve(pol, tu, nu);
            n.aa[pol] = (1.0 - n.rho[pol][i]) * n.iW[pol];
            n.ae[pol] = nu[i] * n.iW[pol];
        }
        if (W == 0.0) return;
        n.iDet = 1.0 / (1.0 - W * W * n.aa[0] * n.aa[1]);
        n.xi(n.ae[0], 0.0, n.xiE[0][0], n.xiE[0][1]);
        n.xi(0.0, n.ae[1], n.xiE[1][0], n.xiE[1][1]);
        n.teCross = -n.ae[0] * n.xiE[1][0]; // = -W ae_V ae_H / det, symmetric
    }

    // Modal projection of a raised-cosine force window of half-width wp centred at x
    void fillWindowedPhi(double x, double wp, std::vector<double>& phi) const {
        const double norm = std::sqrt(2.0 / L_);
        for (int m = 0; m < Nm_; ++m) {
            double arg = pWave_[m] * wp;
            double lp = 1.0;
            if (arg > 1e-6) {
                double denom = 1.0 - (arg / kPi) * (arg / kPi);
                lp = (std::abs(denom) > 1e-4) ? (std::sin(arg) / (arg * denom)) : 0.5;
            }
            phi[m] = norm * std::sin(pWave_[m] * x) * lp;
        }
    }

    // Probe used by the articulation (hammering fingertip): y^n and v^{n-1/2} at a point
    struct Probe {
        ModalSavString* s;
        double disp(const PointRef& pt, int pol) const {
            double r; const double* phi = s->resolvePhi(pt, r);
            return (pt.x / s->L_) * s->u_[pol] + msimd::dot(phi, s->q_[pol].data(), s->Np_);
        }
        double vel(const PointRef& pt, int pol) const {
            double r; const double* phi = s->resolvePhi(pt, r);
            return (pt.x / s->L_) * s->vu_[pol] + msimd::dot(phi, s->v_[pol].data(), s->Np_);
        }
    };

    // Static correction (residual flexibility): a point spring k at x acting on a truncated basis
    // is over-stiff by the static compliance of the discarded modes,
    //   R(x) = sum_{m>N} phi_m(x)^2 / (T p_m^2 + EI p_m^4),
    // so the spring is replaced by k_eff = 1 / (1/k + R(x)) (springs in series). R(x) is summed
    // exactly over 4000 tail modes (sine recurrence) plus the integral of the averaged remainder;
    // under a bend it is rescaled by the ratio of the position-averaged residuals.
    double springWithStaticCorrection(double kS, double Rx) const {
        if (kS <= 0.0) return 0.0;
        if (!cfg_.staticCorrection) return kS;
        return 1.0 / (1.0 / kS + Rx * (staticR_ / staticRRef_));
    }

    // Position-averaged residual from mode a = Nfrom + 1/2 to infinity, at the current tension
    double averagedResidual(double aFrom) const {
        const double T = effectiveTension_;
        const double B = kPi * kPi * p_.bendingStiffness / (T * L_ * L_);
        const double sB = std::sqrt(std::max(0.0, B));
        const double tail = 1.0 / aFrom - sB * (0.5 * kPi - std::atan(sB * aFrom));
        return L_ / (kPi * kPi * T) * tail;
    }

    void updateStaticCorrection() { staticR_ = averagedResidual(Nm_ + 0.5); }

    double exactResidual(double x, int kTail = 4000) const {
        const double T = effectiveTension_, EI = p_.bendingStiffness;
        const double th = kPi * x / L_;
        const double c2 = 2.0 * std::cos(th);
        double sPrev = std::sin(Nm_ * th), sCur = std::sin((Nm_ + 1) * th);
        double R = 0.0;
        for (int m = Nm_ + 1; m <= Nm_ + kTail; ++m) {
            const double pm = m * kPi / L_;
            R += (2.0 / L_) * sCur * sCur / (T * pm * pm + EI * pm * pm * pm * pm);
            const double sNext = c2 * sCur - sPrev;
            sPrev = sCur;
            sCur = sNext;
        }
        return R + averagedResidual(Nm_ + kTail + 0.5);
    }

    // Exact residuals at every fret and finger position, at the nominal tension (built at init so
    // that setFret does no heavy work on the audio thread)
    void buildResidualTables() {
        residFretTab_.assign(kNumFrets + 1, 0.0);
        residPadTab_.assign(kNumFrets + 1, 0.0);
        for (int f = 1; f <= kNumFrets; ++f) {
            const double xf = fretX_[f];
            const double xfPrev = (f > 1) ? fretX_[f - 1] : 0.0;
            residFretTab_[f] = exactResidual(xf);
            residPadTab_[f] = exactResidual(xf - std::min(6.0e-3, 0.30 * (xf - xfPrev)));
        }
        // Bottleneck anchors: 1000 exact tail modes + averaged remainder (init only, never on the
        // audio path; a 4e5 N/m slide is in the regime where the correction matters, cf. Test 11)
        const int nA = static_cast<int>(anchorPhi_.size());
        residAnchorTab_.assign(nA, 0.0);
        for (int a = 1; a < nA; ++a) residAnchorTab_[a] = exactResidual(StringArticulation::anchorPosition(a), 1000);
        staticRRef_ = staticR_;
    }

    // Pass B: g = dT p^2 q (+ contact gradient), r0 = (M - k/2 C)_qq v + M_qu vu - k K q + k F phi_pluck,
    // and the dot products gamma.v, g.v, (invD g).r0, (invD g).g, w0.r0, w0.g
    // n: displacement of the nut end (neck); its force K_m g_m n goes in as q_m - g_m n, g_m = |gamma_m|
    void passB(int pol, const double* fPhi, double kF, double n) {
#if defined(__AVX2__)
        const bool gc = (pol == 0 && hasContactGrad_);
        const bool pl = (kF != 0.0);
        if (n != 0.0) {
            if (gc) { if (pl) passBImpl<true, true, true>(pol, fPhi, kF, n); else passBImpl<true, false, true>(pol, fPhi, kF, n); }
            else    { if (pl) passBImpl<false, true, true>(pol, fPhi, kF, n); else passBImpl<false, false, true>(pol, fPhi, kF, n); }
            return;
        }
        if (gc) { if (pl) passBImpl<true, true, false>(pol, fPhi, kF, n); else passBImpl<true, false, false>(pol, fPhi, kF, n); }
        else    { if (pl) passBImpl<false, true, false>(pol, fPhi, kF, n); else passBImpl<false, false, false>(pol, fPhi, kF, n); }
#else
        passBScalar(pol, fPhi, kF, n);
#endif
    }

#if defined(__AVX2__)
    // Load-port bound: zero streams are compiled out, and mu*gamma and w0 = invD*mu*gamma are
    // recomputed from gamma (bitwise identical to the stored muGamma_ / w0_).
    template <bool kGc, bool kPl, bool kNut>
    void passBImpl(int pol, const double* fPhi, double kFpluck, [[maybe_unused]] double n) {
        PolSolve& s = sol_[pol];
        const int N = Np_;
        const double* qP = q_[pol].data();
        const double* vP = v_[pol].data();
        const double* gc = gC_.data();
        const double* pl = fPhi;
        double* gP = g_[pol].data();
        double* rP = r0_[pol].data();
        const double* pSq = pWaveSq_.data();
        const double* gam = gamma_.data();
        const double* mmk = mMinusHalfKC_.data();
        const double* kk = kKMode_.data();
        const double* iD = invD_.data();
        const __m256d vVu = _mm256_set1_pd(vu_[pol]), vDT = _mm256_set1_pd(dTGrad_), vKF = _mm256_set1_pd(kFpluck);
        const __m256d vMu = _mm256_set1_pd(mu_);
        __m256d aGam = _mm256_setzero_pd(), aGv = _mm256_setzero_pd(), aDr = _mm256_setzero_pd();
        __m256d aDg = _mm256_setzero_pd(), aWr = _mm256_setzero_pd(), aWg = _mm256_setzero_pd();
        for (int m = 0; m < N; m += 4) {
            const __m256d vm = _mm256_loadu_pd(vP + m);
            const __m256d qm = _mm256_loadu_pd(qP + m);
            const __m256d gmm = _mm256_loadu_pd(gam + m);
            const __m256d id = _mm256_loadu_pd(iD + m);
            __m256d gm = _mm256_mul_pd(_mm256_mul_pd(vDT, _mm256_loadu_pd(pSq + m)), qm);
            if constexpr (kGc) gm = _mm256_add_pd(gm, _mm256_loadu_pd(gc + m));
            _mm256_storeu_pd(gP + m, gm);
            const __m256d muG = _mm256_mul_pd(vMu, gmm);
            __m256d r = _mm256_mul_pd(muG, vVu);
            r = _mm256_fmadd_pd(_mm256_loadu_pd(mmk + m), vm, r);
            if constexpr (kNut) {
                const __m256d g = _mm256_andnot_pd(_mm256_set1_pd(-0.0), gmm);
                r = _mm256_fnmadd_pd(_mm256_loadu_pd(kk + m), _mm256_fnmadd_pd(_mm256_set1_pd(n), g, qm), r);
            } else {
                r = _mm256_fnmadd_pd(_mm256_loadu_pd(kk + m), qm, r);
            }
            if constexpr (kPl) r = _mm256_fmadd_pd(vKF, _mm256_loadu_pd(pl + m), r);
            _mm256_storeu_pd(rP + m, r);
            const __m256d dgm = _mm256_mul_pd(id, gm);
            const __m256d wm = _mm256_mul_pd(id, muG);
            aGam = _mm256_fmadd_pd(gmm, vm, aGam);
            aGv = _mm256_fmadd_pd(gm, vm, aGv);
            aDr = _mm256_fmadd_pd(dgm, r, aDr);
            aDg = _mm256_fmadd_pd(dgm, gm, aDg);
            aWr = _mm256_fmadd_pd(wm, r, aWr);
            aWg = _mm256_fmadd_pd(wm, gm, aWg);
        }
        s.gamV = msimd::hsum(aGam); s.gv = msimd::hsum(aGv); s.dr = msimd::hsum(aDr);
        s.dg = msimd::hsum(aDg); s.wr = msimd::hsum(aWr); s.wg = msimd::hsum(aWg);
    }
#endif

    void passBScalar(int pol, const double* fPhi, double kFpluck, double n) {
        PolSolve& s = sol_[pol];
        const int N = Np_;
        const double vu = vu_[pol];
        const double dT = dTGrad_;
        const double* qP = q_[pol].data();
        const double* vP = v_[pol].data();
        const double* gc = (pol == 0 && hasContactGrad_) ? gC_.data() : zeros_.data();
        const double* pl = fPhi;
        double* gP = g_[pol].data();
        double* rP = r0_[pol].data();
        double gamV = 0, gv = 0, dr = 0, dg = 0, wr = 0, wg = 0;
        for (int m = 0; m < N; ++m) {
            const double gm = dT * pWaveSq_[m] * qP[m] + gc[m];
            gP[m] = gm;
            const double r = muGamma_[m] * vu + mMinusHalfKC_[m] * vP[m] - kKMode_[m] * (qP[m] - std::abs(gamma_[m]) * n) + kFpluck * pl[m];
            rP[m] = r;
            const double dgm = invD_[m] * gm;
            gamV += gamma_[m] * vP[m]; gv += gm * vP[m]; dr += dgm * r; dg += dgm * gm;
            wr += w0_[m] * r; wg += w0_[m] * gm;
        }
        s.gamV = gamV; s.gv = gv; s.dr = dr; s.dg = dg; s.wr = wr; s.wg = wg;
    }

    // Bordered M_d^{-1}: [[a, b^T],[b, D]] x = r with a = mu L/3, b = mu gamma, D = diag(1/invD)
    double applyMdInv(double ru, const double* rq, double* xq) const {
        const int N = Np_;
        double bDotY = 0.0;
        for (int m = 0; m < N; ++m) { double y = invD_[m] * rq[m]; xq[m] = y; bDotY += muGamma_[m] * y; }
        const double xu = (ru - bDotY) * invSchur_;
        msimd::axpy(xq, -xu, w0_.data(), N);
        return xu;
    }

    // Factor the K x K Woodbury capacitance S = diag(1/W) + A^T M_d^{-1} A for one polarization
    void prepareWoodbury(int pol) {
        const int K = nOps_[pol];
        if (K == 0) return;
        for (int i = 0; i < K; ++i) {
            const int ci = cacheSlot(ops_[pol][i].phi, ops_[pol][i].au, lastCi_[pol][i]);
            ops_[pol][i].ci = ci;
            lastCi_[pol][i] = ci;
        }
        if (factorMatches(pol)) return;
        for (int i = 0; i < K; ++i) {
            for (int j = 0; j <= i; ++j) {
                const int ci = ops_[pol][i].ci, cj = ops_[pol][j].ci;
                if (!gramOk_[ci][cj]) {
                    const CacheEntry& ej = cache_[cj];
                    gram_[ci][cj] = gram_[cj][ci] = cache_[ci].au * ej.tu + msimd::dot(cache_[ci].phi, ej.t.data(), Np_);
                    gramOk_[ci][cj] = gramOk_[cj][ci] = true;
                }
            }
        }
        for (int i = 0; i < K; ++i) {
            for (int j = 0; j <= i; ++j) {
                double sum = gram_[ops_[pol][i].ci][ops_[pol][j].ci] + ((i == j) ? 1.0 / ops_[pol][i].W : 0.0);
                for (int p = 0; p < j; ++p) sum -= chol_[pol][i][p] * chol_[pol][j][p];
                if (i == j) {
                    chol_[pol][i][i] = std::sqrt(std::max(1e-300, sum));
                    cholInvDiag_[pol][i] = 1.0 / chol_[pol][i][i];
                } else {
                    chol_[pol][i][j] = sum * cholInvDiag_[pol][j];
                }
            }
        }
        storeFactorSignature(pol);
    }

    // The factor depends only on the operator set (slots, W) and the cached responses
    bool factorMatches(int pol) const {
        const FactorSig& f = sig_[pol];
        if (f.epoch != cacheEpoch_ || f.n != nOps_[pol]) return false;
        for (int i = 0; i < f.n; ++i)
            if (f.ci[i] != ops_[pol][i].ci || f.W[i] != ops_[pol][i].W) return false;
        return true;
    }
    void storeFactorSignature(int pol) {
        FactorSig& f = sig_[pol];
        f.epoch = cacheEpoch_;
        f.stamp = ++factorStamp_;
        f.n = nOps_[pol];
        for (int i = 0; i < f.n; ++i) { f.ci[i] = ops_[pol][i].ci; f.W[i] = ops_[pol][i].W; }
    }

    void cholSolve(int pol, const double* rhs, double* out) const {
        const int K = nOps_[pol];
        if (K == 0) return;
        if (K == 2) { // a fretted string at rest under the finger: crown + pad (same arithmetic as below)
            const double L = chol_[pol][1][0], d0 = cholInvDiag_[pol][0], d1 = cholInvDiag_[pol][1];
            const double y0 = rhs[0] * d0;
            out[1] = (rhs[1] - L * y0) * d1 * d1;
            out[0] = (y0 - L * out[1]) * d0;
            return;
        }
        double y[kMaxOps];
        for (int i = 0; i < K; ++i) {
            double s = rhs[i];
            for (int p = 0; p < i; ++p) s -= chol_[pol][i][p] * y[p];
            y[i] = s * cholInvDiag_[pol][i];
        }
        for (int i = K - 1; i >= 0; --i) {
            double s = y[i];
            for (int p = i + 1; p < K; ++p) s -= chol_[pol][p][i] * out[p];
            out[i] = s * cholInvDiag_[pol][i];
        }
    }

    // Stiffness only (bends, vibrato, tremolo). M_d = M + k/2 C contains no K, so the cached
    // Woodbury responses M_d^-1 a_i and the Gram matrix stay valid: only the K x K factor is
    // refreshed (through W via the static correction). The Verlet pre-warp
    //   omega_d^2 = (2/k^2)(1 - cos(k omega)) = omega^2 sum_n (-1)^n 2 (k omega)^{2n} / (2n+2)!
    // is evaluated as a polynomial in (k omega)^2 (k omega <= 1.8 by the CFL sizing at T_max;
    // 6 terms -> relative error < 3e-8, i.e. < 0.0001 cents) so no sqrt/sin per mode.
    void updateStiffness() {
        const double T = effectiveTension_;
        const double EI = p_.bendingStiffness;
        const double k2 = k_ * k_;
        for (int m = 0; m < Nm_; ++m) {
            const double p2 = pWaveSq_[m];
            const double om2 = p2 * (T + EI * p2) / mu_;
            const double x2 = k2 * om2;
            const double ser = 1.0 + x2 * (-1.0 / 12.0 + x2 * (1.0 / 360.0 + x2 * (-1.0 / 20160.0
                             + x2 * (1.0 / 1814400.0 + x2 * (-1.0 / 239500800.0)))));
            kMode_[m] = mu_ * om2 * ser;
            kKMode_[m] = k_ * kMode_[m];
        }
        kuu_ = T / L_;
        updateStaticCorrection();
        if (neck_.enabled) updateNutStiffness();
    }

    // K_m g_m and sum_m K_m g_m^2 + T/L of the moving nut end (setNeckMobility)
    void updateNutStiffness() {
        const double norm = std::sqrt(2.0 / L_);
        nutKself_ = kuu_;
        for (int m = 0; m < Nm_; ++m) {
            const double g = norm / pWave_[m];
            nutK_[m] = g * kMode_[m];
            nutKself_ += g * nutK_[m];
        }
    }

    // Woodhouse (2004) / Debut & Antunes (2020) Eq. 49 loss at the current tension. A +2 semitone
    // bend changes C_m by only a few percent, so this is refreshed lazily (it flushes the cache).
    void updateDamping() {
        const double T = effectiveTension_;
        for (int m = 0; m < Nm_; ++m) {
            double pm = pWave_[m];
            double omExact = pm * std::sqrt((T + p_.bendingStiffness * pm * pm) / mu_);
            cMode_[m] = 2.0 * mu_ * p_.modeZeta(T, pm, omExact) * omExact;
        }
        dampTension_ = T;
        updateDampingPrecomp();
    }

    void applyTension(double T) {
        if (T == effectiveTension_) return;
        effectiveTension_ = T;
        updateStiffness();
        // Lazy damping refresh once the tension has drifted by >= 1.5 semitones (2^(1.5/6))
        const double r = T / dampTension_;
        if (r > 1.189207 || r < 1.0 / 1.189207) updateDamping();
    }

    void updateDampingPrecomp() {
        const double halfK = 0.5 * k_;
        double bw = 0.0;
        for (int m = 0; m < Nm_; ++m) {
            double c = cfg_.enableDamping ? cMode_[m] : 0.0;
            invD_[m] = 1.0 / (mu_ + halfK * c);
            mMinusHalfKC_[m] = mu_ - halfK * c;
            w0_[m] = invD_[m] * muGamma_[m];
            bw += muGamma_[m] * w0_[m];
        }
        schur_ = mu_ * L_ / 3.0 - bw; // > 0 for any finite basis
        invSchur_ = 1.0 / schur_;
        ++dVersion_;
        ++cacheEpoch_;
        for (auto& row : gramOk_) for (auto& b : row) b = false;
    }

    // Pass A: V'(z^n) >= 0. Sets the Kirchhoff-Carrier tension increment (grad_q = dT p^2 q),
    // the ramp gradient gu_, the contact gradient gC_ and the contact dampers.
    double evaluateNonlinearPotential() {
        double Vp = 0.0;
        gu_[0] = gu_[1] = 0.0;
        dTGrad_ = 0.0;
        deltaTension_ = 0.0;

        // Candidate contact frets: just beyond the speaking fret (and the 12th fret for low frets /
        // open strings), plus the hammer-on target while the finger is still driving the string
        // onto it, plus the slap/pop strike window. No amplitude gating, so V' is a genuine
        // function of the state.
        int frets[kMaxCand]; int nf = 0;
        if (cfg_.enableBarriers) {
            auto addFret = [&](int f) {
                if (f < 1 || f > kNumFrets) return;
                for (int i = 0; i < nf; ++i) if (frets[i] == f) return;
                frets[nf++] = f;
            };
            const int base = frame_.barrierBaseFret;
            addFret(base + 1);
            addFret(base + 2);
            if (base + 2 < 12) addFret(12);
            addFret(frame_.extraBarrierFret);
            for (int i = 0; i < frame_.nStrikeFrets; ++i) addFret(frame_.strikeFrets[i]);
        }
        const double* ph[kMaxCand];
        for (int c = 0; c < kMaxCand; ++c) ph[c] = (c < nf) ? fretPhi_[frets[c] - 1].data() : zeros_.data();

        // A. Kirchhoff-Carrier: S = 1/2 int (y_V'^2 + y_H'^2) dx = 1/2 (sum_p u_p^2/L + sum p^2 q^2)
        //    fused with the fret-crown displacements y_V(x_f)
        const double eaMinusT = std::max(0.0, p_.axialStiffness - effectiveTension_);
        const bool kc = cfg_.enableNonlinearity && eaMinusT > 0.0;
        double S = 0.0, yq[kMaxCand]{};
        if (neck_.enabled) {
            if (nf > 4) passA<kMaxCand, true>(ph, S, yq);
            else if (nf > 3) passA<4, true>(ph, S, yq);
            else passA<3, true>(ph, S, yq);
        } else if (kc || nf > 0) {
            if (nf > 4) passA<kMaxCand, false>(ph, S, yq);
            else if (nf > 3) passA<4, false>(ph, S, yq);
            else passA<3, false>(ph, S, yq);
        }
        if (kc) {
            S += 0.5 * (u_[0] * u_[0] + u_[1] * u_[1]) / L_;
            Vp += (0.5 * eaMinusT / L_) * S * S;
            deltaTension_ = (eaMinusT / L_) * S;
            dTGrad_ = deltaTension_;
            for (int pol = 0; pol < 2; ++pol) gu_[pol] = deltaTension_ * u_[pol] / L_;
        }

        // B. Unilateral Hunt-Crossley fret contacts (vertical polarization). Under a bend on a
        //    radiused board the crowns beyond the speaking fret rise by the choke-out lift.
        numContacts_ = 0;
        hasContactGrad_ = false;
        bool targetContact = false;
        double vBar = 0.0;
        for (int c = 0; c < nf; ++c) {
            const int fi = frets[c] - 1;
            const double au = fretX_[frets[c]] / L_;
            const double yF = au * u_[0] + yq[c];
            const double pen = fretB_[fi] + art_.chokeLift(frets[c]) - yF;
            if (pen > 0.0) {
                if (frets[c] == frame_.extraBarrierFret) targetContact = true;
                contactFretMask_ |= 1u << fi;
                const double* phi = ph[c];
                const double penA = (cfg_.barrierAlpha == 1.5) ? pen * std::sqrt(pen)
                                                               : std::pow(pen, cfg_.barrierAlpha);
                const double vb = cfg_.barrierK * penA * pen / (cfg_.barrierAlpha + 1.0);
                Vp += vb;
                vBar += vb;
                const double fGrad = -cfg_.barrierK * penA;
                gu_[0] += fGrad * au;
                if (!hasContactGrad_) {
                    msimd::scale(gC_.data(), fGrad, phi, Np_);
                    hasContactGrad_ = true;
                } else {
                    msimd::axpy(gC_.data(), fGrad, phi, Np_);
                }
                if (cfg_.enableDamping && cfg_.barrierGamma > 0.0) {
                    contactFret_[numContacts_] = fi;
                    contactAu_[numContacts_] = au;
                    contactC_[numContacts_] = cfg_.barrierK * cfg_.barrierGamma * penA;
                    ++numContacts_;
                }
            }
        }
        contactEnergy_ += vBar;
        art_.reportFretContact(targetContact);
        return Vp;
    }

    // kNut: also the string's elastic pull on the moving nut end, sum_m K_m g_m q_m
    template <int NS, bool kNut>
    void passA(const double* const* ph, double& S, double* yq) {
        const int N = Np_;
        const double* q0 = q_[0].data();
        const double* q1 = q_[1].data();
        [[maybe_unused]] const double* nk = nutK_.data();
#if defined(__AVX2__)
        __m256d acc = _mm256_setzero_pd();
        [[maybe_unused]] __m256d n0 = _mm256_setzero_pd(), n1 = _mm256_setzero_pd();
        __m256d d[NS];
        for (int c = 0; c < NS; ++c) d[c] = _mm256_setzero_pd();
        for (int m = 0; m < N; m += 4) {
            __m256d a0 = _mm256_loadu_pd(q0 + m), a1 = _mm256_loadu_pd(q1 + m);
            acc = _mm256_fmadd_pd(_mm256_loadu_pd(pWaveSq_.data() + m),
                                  _mm256_fmadd_pd(a0, a0, _mm256_mul_pd(a1, a1)), acc);
            for (int c = 0; c < NS; ++c) d[c] = _mm256_fmadd_pd(_mm256_loadu_pd(ph[c] + m), a0, d[c]);
            if constexpr (kNut) {
                const __m256d kg = _mm256_loadu_pd(nk + m);
                n0 = _mm256_fmadd_pd(kg, a0, n0);
                n1 = _mm256_fmadd_pd(kg, a1, n1);
            }
        }
        S = 0.5 * msimd::hsum(acc);
        for (int c = 0; c < NS; ++c) yq[c] = msimd::hsum(d[c]);
        if constexpr (kNut) { nutPull_[0] = msimd::hsum(n0); nutPull_[1] = msimd::hsum(n1); }
#else
        S = 0.0;
        for (int m = 0; m < N; ++m) {
            S += 0.5 * pWaveSq_[m] * (q0[m] * q0[m] + q1[m] * q1[m]);
            for (int c = 0; c < NS; ++c) yq[c] += ph[c][m] * q0[m];
        }
        if constexpr (kNut) msimd::dot2(nk, q0, q1, N, nutPull_[0], nutPull_[1]);
#endif
    }

    // Neck modes: free velocities and centered free values under the pull at the nut
    void neckFreeUpdate(double pullV, double pullH) {
        const double* p0 = neckPsi(0, 0);
        const double* p1 = neckPsi(0, 1);
        const double halfK = 0.5 * k_;
#if defined(__AVX2__)
        const __m256d fV = _mm256_set1_pd(pullV), fH = _mm256_set1_pd(pullH);
        const __m256d hk = _mm256_set1_pd(halfK), half = _mm256_set1_pd(0.5);
        for (int r = 0; r < neck_.np; r += 4) {
            const __m256d q = _mm256_loadu_pd(neck_.q + r), v = _mm256_loadu_pd(neck_.v + r);
            __m256d a = _mm256_mul_pd(_mm256_loadu_pd(neck_.B + r), v);
            a = _mm256_fnmadd_pd(_mm256_loadu_pd(neck_.k + r), q, a);
            a = _mm256_fmadd_pd(_mm256_loadu_pd(p0 + r), fV, a);
            a = _mm256_fmadd_pd(_mm256_loadu_pd(p1 + r), fH, a);
            const __m256d vf = _mm256_mul_pd(_mm256_loadu_pd(neck_.alpha + r), a);
            _mm256_storeu_pd(neck_.vFree + r, vf);
            _mm256_storeu_pd(neck_.qFree + r, _mm256_fmadd_pd(hk, _mm256_sub_pd(vf, v), q));
            _mm256_storeu_pd(neck_.vBarFree + r, _mm256_mul_pd(half, _mm256_add_pd(vf, v)));
        }
#else
        for (int r = 0; r < neck_.np; ++r) {
            const double vf = neck_.alpha[r] * (neck_.B[r] * neck_.v[r] - neck_.k[r] * neck_.q[r] + p0[r] * pullV + p1[r] * pullH);
            neck_.vFree[r] = vf;
            neck_.qFree[r] = neck_.q[r] + halfK * (vf - neck_.v[r]);
            neck_.vBarFree[r] = 0.5 * (vf + neck_.v[r]);
        }
#endif
    }
    // ... and their step under the force of the fret clamp
    void neckFinish(double fV, double fH) {
        const double* p0 = neckPsi(neck_.fret, 0);
        const double* p1 = neckPsi(neck_.fret, 1);
#if defined(__AVX2__)
        const __m256d vV = _mm256_set1_pd(fV), vH = _mm256_set1_pd(fH), vK = _mm256_set1_pd(k_);
        for (int r = 0; r < neck_.np; r += 4) {
            const __m256d f = _mm256_fmadd_pd(_mm256_loadu_pd(p0 + r), vV, _mm256_mul_pd(_mm256_loadu_pd(p1 + r), vH));
            const __m256d v = _mm256_fmadd_pd(_mm256_loadu_pd(neck_.alpha + r), f, _mm256_loadu_pd(neck_.vFree + r));
            const __m256d q = _mm256_loadu_pd(neck_.q + r);
            _mm256_storeu_pd(neck_.v + r, v);
            _mm256_storeu_pd(neck_.qPrev + r, q);
            _mm256_storeu_pd(neck_.q + r, _mm256_fmadd_pd(vK, v, q));
        }
#else
        for (int r = 0; r < neck_.np; ++r) {
            neck_.v[r] = neck_.vFree[r] + neck_.alpha[r] * (p0[r] * fV + p1[r] * fH);
            neck_.qPrev[r] = neck_.q[r];
            neck_.q[r] += k_ * neck_.v[r];
        }
#endif
    }

    StringParams p_{};
    Config cfg_{};
    double fs_ = 96000.0, k_ = 1.0 / 96000.0, L_ = 0.65, mu_ = 1e-3;
    int Nm_ = 0, Np_ = 0;

    std::vector<double> pWave_, pWaveSq_, gamma_, muGamma_;
    std::vector<double> kMode_, kKMode_, cMode_, invD_, mMinusHalfKC_, w0_;
    std::vector<double> gC_, zeros_, extra_;
    double kuu_ = 0.0, schur_ = 1.0, invSchur_ = 1.0, staticR_ = 0.0, staticRRef_ = 1.0;
    std::vector<double> residFretTab_, residPadTab_;
    int dVersion_ = 0;

    std::array<std::vector<double>, 2> q_, qPrev_, v_, g_, r0_;
    double u_[2]{}, uPrev_[2]{}, vu_[2]{}, gu_[2]{};
    double dTGrad_ = 0.0;
    bool hasContactGrad_ = false;
    PolSolve sol_[2]{};
    double cTe_[2]{};
    double cg_ = 0.0, sm_ = 0.0, bScale_ = 0.0;
    double lastBridgeForce_[2]{};

    Op ops_[2][kMaxOps]{};
    int lastCi_[2][kMaxOps] = {{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1},
                               {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1}};
    int nOps_[2]{};
    double chol_[2][kMaxOps][kMaxOps]{};
    double cholInvDiag_[2][kMaxOps]{};
    struct FactorSig { unsigned epoch = ~0u, stamp = 0; int n = -1; int ci[kMaxOps]{}; double W[kMaxOps]{}; };
    FactorSig sig_[2]{};
    unsigned nuStamp_[2] = {~0u, ~0u}; // factor that PolSolve::nu belongs to
    unsigned cacheEpoch_ = 0, factorStamp_ = 0;
    std::array<CacheEntry, kCache> cache_{};
    unsigned stampCounter_ = 0;
    double gram_[kCache][kCache]{};
    bool gramOk_[kCache][kCache]{};

    std::vector<std::vector<double>> fretPhi_, padPhi_, anchorPhi_;
    std::vector<double> fretB_, fretX_, residAnchorTab_;
    std::array<double, kNumFrets> fretBOff_{};
    std::array<std::vector<double>, kNumDynPoints> dynPhi_;
    std::array<unsigned, kNumDynPoints> dynVer_{};
    std::array<std::vector<double>, 2> fComb_;

    int numContacts_ = 0;
    int contactFret_[kMaxCand]{};
    double contactAu_[kMaxCand]{}, contactC_[kMaxCand]{};
    double contactEnergy_ = 0.0;
    uint32_t contactFretMask_ = 0;

    double psi_ = 0.0;
    double effectiveTension_ = 75.0;
    double dampTension_ = 75.0;
    double deltaTension_ = 0.0;

    static constexpr int kNeckModes = NeckMobilitySpec::kMaxModes; // a multiple of 4 (SIMD)
    static_assert(kNeckModes % 4 == 0);
    struct NeckState {
        bool enabled = false;
        int nm = 0, np = 0;               // modes, padded to 4
        double m[kNeckModes]{}, k[kNeckModes]{};
        double alpha[kNeckModes]{}, B[kNeckModes]{};
        double Y[kNumFrets + 1][3]{};     // step mobility per support: VV, VH, HH
        double q[kNeckModes]{}, qPrev[kNeckModes]{}, v[kNeckModes]{};
        double vFree[kNeckModes]{}, qFree[kNeckModes]{}, vBarFree[kNeckModes]{};
        // The clamp of the speaking fret this step
        bool active = false;
        int fret = 0, nPol = 0;
        int op[2]{};                      // its operator index per polarisation
        double kS = 0.0, c = 0.0, rest[2]{};
        double dInv[2]{}, dCross = 0.0;   // D^{-1}: diagonal, off-diagonal
        double cross = 0.0;               // dCross while the clamp couples V and H this step, else 0
    };
    void resetNeckState() {
        for (int r = 0; r < kNeckModes; ++r) {
            neck_.q[r] = neck_.qPrev[r] = neck_.v[r] = 0.0;
            neck_.vFree[r] = neck_.qFree[r] = neck_.vBarFree[r] = 0.0;
        }
        neck_.active = false;
        neck_.fret = 0;
        neck_.cross = 0.0;
        neck_.kS = 0.0; // forget D^{-1}: the mobilities may be new
    }
    // Neck mode shapes at the nut (f = 0) or fret f, per polarisation
    double* neckPsi(int f, int pol) { return neckPsi_.data() + (2 * f + pol) * kNeckModes; }
    const double* neckPsi(int f, int pol) const { return neckPsi_.data() + (2 * f + pol) * kNeckModes; }
    NeckState neck_{};
    std::vector<double> neckPsi_, nutK_;
    double nutKself_ = 0.0, nutPull_[2]{};
    struct NeckResponse {
        double W = 0.0;
        unsigned stamp[2] = {~0u, ~0u};
        int op[2]{-1, -1};
        double iW[2]{}, rho[2][kMaxOps]{}, aa[2]{}, ae[2]{}, iDet = 1.0, xiE[2][2]{}, teCross = 0.0;
        void xi(double zV, double zH, double& xV, double& xH) const {
            xV = W * (zH - W * aa[1] * zV) * iDet;
            xH = W * (zV - W * aa[0] * zH) * iDet;
        }
    };
    NeckResponse nkr_{};

    StringArticulation art_{};
    ArticulationFrame frame_{};
    int ctrlCount_ = 0;
    unsigned droppedOps_ = 0;
};

} // namespace pg
