#pragma once

#include "guitar_types.h"
#include "simd_kernels.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace pg {

// Path A: Physical Acoustic & Classical Guitar Body + Air Cavity + Stereo Radiation
//
// Components:
//  1. Christensen & Vistisen (1980) 3-DOF Coupled Low-Frequency Triplet:
//       Top Plate T(1,1) + Helmholtz Soundhole Air Slug A0 + Back Plate B(1,1)
//     Uses the verified +S_p * Delta_p sign convention (Invariant #1) so K_LF is
//     strictly symmetric positive-definite and cavity air stiffens the top plate.
//  2. Modal body bank: Debut & Antunes (2020) Table I modes 3, 5-10 (f, zeta, modal mass) with
//     Fig. 3 shapes, plus 47 statistical modes 0.9-6.2 kHz (model choice, not measured).
//     The LF triplet is fitted exactly to Table I modes 1, 2 and 4 (f, zeta, mass). Cedar is a scaled spruce body; the
//     dreadnought is hand-set. The in-plane saddle is rigid by default (D&A Eq. 21b).
//     Radiation ~ modal volume acceleration, to two virtual microphones.
class AcousticBody {
public:
    static constexpr int kNumBridgeCh = kNumStrings * 2; // 0..5 = V, 6..11 = H

    struct BodyMode {
        double freqHz = 300.0;
        double zeta = 0.01;
        double mass = 0.5;       // Effective modal mass (kg)
        double omega = 0.0;
        double c = 0.0;          // 2 * m * zeta * omega
        double k = 0.0;          // m * omega^2
        double gamma = 0.0;      // Step mobility k_dt / (m + 0.5*dt*c + 0.25*dt^2*k)
        double aV = 0.0, aQ = 0.0; // free-update coefficients (m - dt c/2 - dt^2 k/4)/D, dt k / D
        std::array<double, kNumBridgeCh> phi{}; // Mode shape at 6 strings x (V, H)
        double radL = 0.0;       // Radiation coupling to Left mic (12th fret / upper bout)
        double radR = 0.0;       // Radiation coupling to Right mic (bridge / lower bout)
        // State (trapezoidal / Verlet interleaved)
        double q = 0.0;
        double v = 0.0;
        double vFree = 0.0;
    };

    // Christensen-Vistisen 3-DOF Low-Frequency Coupled Resonator (T(1,1) + A0 + B(1,1))
    struct LowFreqTriplet {
        // Physical parameters (positive outward displacements x_p, x_h, x_b)
        double rhoAir = 1.21;     // kg/m^3
        double cAir = 343.0;      // m/s
        double volume = 0.0145;   // Cavity air volume V (m^3) (~14.5 L classical, ~18.5 L dreadnought)

        double mP = 0.085, rP = 1.85, kP = 6.2e4, sP = 0.052; // Top plate T(1,1)
        double mH = 0.0011, rH = 0.055, sH = 0.0058;          // Soundhole air slug A0 (dia ~8.6 cm)
        double mB = 0.16,  rB = 2.6,  kB = 2.6e5, sB = 0.050; // Back plate B(1,1)
        double backRadFactor = 0.25; // Back-plate radiation contribution to front mic

        // Assembled 3x3 symmetric matrices: M * x'' + R * x' + K * x = [F_top, 0, 0]^T
        double K[3][3]{};
        double M[3]{};
        double R[3]{};

        // Pre-inverted trapezoidal step matrix A = M + (dt/2)R + (dt^2/4)K
        double invA[3][3]{};
        double dt = 1.0 / 96000.0;

        // Bridge mode shape across the 6 strings (V = strong monopole coupling, H = tiny rocking)
        std::array<double, kNumBridgeCh> phi{};

        // State
        double x[3] = {0.0, 0.0, 0.0};
        double v[3] = {0.0, 0.0, 0.0};
        double vFree[3] = {0.0, 0.0, 0.0};
        double aOut[3] = {0.0, 0.0, 0.0};

        void buildMatrices(double stepDt) {
            dt = stepDt;
            const double Ka = (rhoAir * cAir * cAir) / volume; // Cavity air stiffness (Pa/m^3)

            M[0] = mP; M[1] = mH; M[2] = mB;
            R[0] = rP; R[1] = rH; R[2] = rB;

            // VERIFIED SIGN CONVENTION (Invariant #1):
            // Delta_p = -Ka * (S_p x_p + S_h x_h + S_b x_b)
            // +S_p Delta_p on RHS moves to LHS as +Ka S_p (S_p x_p + S_h x_h + S_b x_b) -> STIFFENS top!
            K[0][0] = kP + Ka * sP * sP;
            K[0][1] = Ka * sP * sH;
            K[0][2] = Ka * sP * sB;

            K[1][0] = Ka * sH * sP;
            K[1][1] = Ka * sH * sH;
            K[1][2] = Ka * sH * sB;

            K[2][0] = Ka * sB * sP;
            K[2][1] = Ka * sB * sH;
            K[2][2] = kB + Ka * sB * sB;

            // A = M + (dt/2) R + (dt^2/4) K
            double A[3][3]{};
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                    A[i][j] = ((i == j) ? (M[i] + 0.5 * dt * R[i]) : 0.0) + 0.25 * dt * dt * K[i][j];
                }
            }
            invert3x3(A, invA);
        }

        // Verify K_LF is symmetric positive definite (Sylvester's criterion: all 3 leading minors > 0)
        bool isStiffnessSPD() const {
            double d1 = K[0][0];
            double d2 = K[0][0] * K[1][1] - K[0][1] * K[1][0];
            double d3 = K[0][0] * (K[1][1] * K[2][2] - K[1][2] * K[2][1])
                      - K[0][1] * (K[1][0] * K[2][2] - K[1][2] * K[2][0])
                      + K[0][2] * (K[1][0] * K[2][1] - K[1][1] * K[2][0]);
            bool sym = std::abs(K[0][1] - K[1][0]) < 1e-9 &&
                       std::abs(K[0][2] - K[2][0]) < 1e-9 &&
                       std::abs(K[1][2] - K[2][1]) < 1e-9;
            return sym && d1 > 0.0 && d2 > 0.0 && d3 > 0.0;
        }

        // Mobility of top plate x_p velocity w.r.t. applied force F_top: dv_p / dF_top = dt * invA[0][0]
        double topMobility() const { return dt * invA[0][0]; }

        void reset() {
            for (int i = 0; i < 3; ++i) x[i] = v[i] = vFree[i] = aOut[i] = 0.0;
        }

        // Phase 1: unconstrained free velocity update (F_top = 0)
        void prepareFree() {
            // Trapezoidal rule:
            // A * v^{n+1} = (M - dt/2 R - dt^2/4 K) v^n - dt K x^n + dt * F_ext
            double rhs[3]{};
            for (int i = 0; i < 3; ++i) {
                double kv = 0.0, kx = 0.0;
                for (int j = 0; j < 3; ++j) {
                    kv += K[i][j] * v[j];
                    kx += K[i][j] * x[j];
                }
                rhs[i] = (M[i] - 0.5 * dt * R[i]) * v[i] - 0.25 * dt * dt * kv - dt * kx;
            }
            for (int i = 0; i < 3; ++i) {
                vFree[i] = invA[i][0] * rhs[0] + invA[i][1] * rhs[1] + invA[i][2] * rhs[2];
            }
        }

        // Phase 2: apply solved force F_top on top plate and advance state, returning monopole pressure
        double finishStep(double fTop) {
            double vNew[3];
            for (int i = 0; i < 3; ++i) {
                vNew[i] = vFree[i] + dt * invA[i][0] * fTop;
                aOut[i] = (vNew[i] - v[i]) / dt;
                x[i] += 0.5 * dt * (v[i] + vNew[i]);
                v[i] = vNew[i];
            }
            // Far-field monopole acoustic pressure proportional to net volume acceleration:
            // p(t) ~ (rho / 2*pi*R) * (S_p * a_p + S_h * a_h + alpha_b * S_b * a_b)
            return sP * aOut[0] + sH * aOut[1] + backRadFactor * sB * aOut[2];
        }

    private:
        static void invert3x3(const double m[3][3], double inv[3][3]) {
            double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
                       - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                       + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
            double id = 1.0 / det;
            inv[0][0] =  (m[1][1] * m[2][2] - m[1][2] * m[2][1]) * id;
            inv[0][1] = -(m[0][1] * m[2][2] - m[0][2] * m[2][1]) * id;
            inv[0][2] =  (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * id;
            inv[1][0] = -(m[1][0] * m[2][2] - m[1][2] * m[2][0]) * id;
            inv[1][1] =  (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * id;
            inv[1][2] = -(m[0][0] * m[1][2] - m[0][2] * m[1][0]) * id;
            inv[2][0] =  (m[1][0] * m[2][1] - m[1][1] * m[2][0]) * id;
            inv[2][1] = -(m[0][0] * m[2][1] - m[0][1] * m[2][0]) * id;
            inv[2][2] =  (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * id;
        }
    };

    // horizontalRocking = false follows Debut & Antunes (2020) Eq. 21b: the string polarization
    // parallel to the top sees a rigid saddle (Z_s(x_b) = 0). The vertical polarization couples to
    // the measured body modes. Set true to add the (unsourced) in-plane bridge-rocking bank.
    void init(InstrumentType type, double sampleRate, bool horizontalRocking = false) {
        type_ = type;
        fs_ = sampleRate;
        dt_ = 1.0 / sampleRate;
        modes_.clear();

        // Scaling of the measured Friederich #694 baseline for the other tops. Bremaud (2012)
        // gives red cedar only qualitatively (lower density, lower E/rho, much lower tan(delta)),
        // so the cedar factors are model choices consistent in direction, not measured values.
        double freqScale = 1.0, dampScale = 1.0, massScale = 1.0, hfBright = 1.0;
        bool tripletHas310 = false;

        if (type == InstrumentType::ClassicalSpruce || type == InstrumentType::ClassicalCedar) {
            // Christensen-Vistisen triplet FITTED to Debut & Antunes (2020) Table I modes 1, 2, 4:
            // 89.4 Hz / 1.5 % / 0.40 kg, 182.6 Hz / 1.82 % / 0.08 kg, 310.2 Hz / 0.89 % / 0.47 kg
            // (frequency, damping and modal mass at the bridge, phi = 1; exact fit). The third
            // (back-plate) triplet mode therefore IS the measured 310.2 Hz monopole-like mode, which
            // is not added again below. Fitted V = 12.5 L, back plate alone ~240 Hz. [Test 4]
            lf_.volume = 0.0125341;
            lf_.mP = 0.0583851; lf_.kP = 55618.7; lf_.rP = 2.72179714; lf_.sP = 0.052;
            lf_.mH = 5.23365e-4; lf_.rH = 5.72934e-3; lf_.sH = 0.0058;
            lf_.mB = 0.0297868; lf_.kB = 67578.9; lf_.rB = 1.06462435; lf_.sB = 0.050;
            tripletHas310 = true;
            hfBright = 0.85;
            if (type == InstrumentType::ClassicalCedar) {
                freqScale = 0.94; dampScale = 0.78; massScale = 0.84; hfBright = 0.72;
                lf_.mP *= massScale;
                lf_.kP *= massScale * freqScale * freqScale;
                lf_.rP *= dampScale * massScale * freqScale;
            }
        } else {
            // Steel-string dreadnought: NOT measured. Hand-set larger volume / stiffer top.
            lf_.volume = 0.0185;
            lf_.mP = 0.095; lf_.kP = 1.05e5; lf_.rP = 2.10; lf_.sP = 0.062;
            lf_.mH = 0.00072; lf_.rH = 0.040; lf_.sH = 0.0078;
            lf_.mB = 0.190; lf_.kB = 3.7e5; lf_.rB = 2.9; lf_.sB = 0.058;
            freqScale = 1.08; dampScale = 0.92; massScale = 1.15; hfBright = 1.25;
        }

        // Top-plate shape at the 6 saddles: mean of measured modes 1 and 2 (D&A Fig. 3), max = 1
        constexpr double lfShape[6] = {1.00, 0.975, 0.95, 0.92, 0.89, 0.86};
        for (int s = 0; s < kNumStrings; ++s) {
            lf_.phi[s] = lfShape[s];
            lf_.phi[kNumStrings + s] = 0.0;
        }
        lf_.buildMatrices(dt_);

        auto addMode = [&](double f, double zeta, double mass, const double* shapeV, const double* shapeH,
                           double radScale) {
            if (f > 0.42 * fs_) return;
            BodyMode bm;
            bm.freqHz = f;
            bm.zeta = std::clamp(zeta, 0.002, 0.12);
            bm.mass = std::max(0.02, mass);
            bm.omega = kTwoPi * bm.freqHz;
            bm.c = 2.0 * bm.mass * bm.zeta * bm.omega;
            bm.k = bm.mass * bm.omega * bm.omega;
            bm.gamma = dt_ / (bm.mass + 0.5 * dt_ * bm.c + 0.25 * dt_ * dt_ * bm.k);
            bm.aV = (bm.mass - 0.5 * dt_ * bm.c - 0.25 * dt_ * dt_ * bm.k) * bm.gamma / dt_;
            bm.aQ = bm.k * bm.gamma;
            // Normalize max|phi| = 1 over the string contacts (D&A Sec. III.B convention)
            double mx = 0.0;
            for (int s = 0; s < kNumStrings; ++s) {
                mx = std::max(mx, std::abs(shapeV[s]));
                if (shapeH) mx = std::max(mx, std::abs(shapeH[s]));
            }
            mx = std::max(mx, 1e-9);
            double sumV = 0.0, asym = 0.0;
            for (int s = 0; s < kNumStrings; ++s) {
                bm.phi[s] = shapeV[s] / mx;
                bm.phi[kNumStrings + s] = shapeH ? shapeH[s] / mx : 0.0;
                sumV += bm.phi[s];
            }
            asym = 0.5 * (bm.phi[kNumStrings - 1] - bm.phi[0]);
            // Far-field radiation ~ volume acceleration of the mode. Effective radiating area is a
            // heuristic (no measured radiation data): net-volume (same-sign) shapes radiate more,
            // cross-dipole shapes radiate mostly sideways (stereo bias).
            const double netVol = std::abs(sumV) / kNumStrings;
            const double sEff = radScale * lf_.sP * (0.15 + 0.85 * netVol) * std::sqrt(0.4 / bm.mass)
                              * std::min(1.8, std::pow(f / 400.0, 0.35));
            const double bias = std::clamp(0.6 * asym, -0.6, 0.6);
            bm.radL = sEff * (1.0 + bias);
            bm.radR = sEff * (1.0 - bias);
            modes_.push_back(bm);
        };

        // Debut & Antunes (2020) Table I modes 3..10 with Fig. 3 real-part shapes (E A D G B E).
        // Modes 1-2 (and 4 for the classical bodies) are represented by the triplet above.
        struct Measured { double f, zetaPct, m; double shape[6]; };
        constexpr Measured measured[] = {
            {229.9, 0.64, 0.20, {-0.60, -0.30, -0.05, 0.30, 0.70, 1.00}},
            {310.2, 0.89, 0.47, { 1.00,  0.97,  0.90, 0.82, 0.73, 0.62}},
            {403.5, 0.55, 1.06, { 0.90,  0.93,  0.95, 0.97, 0.99, 1.00}},
            {511.4, 0.75, 0.58, { 1.00,  1.00,  1.00, 1.00, 1.00, 1.00}},
            {544.2, 0.53, 1.82, { 1.00,  0.85,  0.70, 0.50, 0.33, 0.15}},
            {613.9, 0.61, 0.69, {-0.55, -0.25,  0.00, 0.30, 0.65, 1.00}},
            {669.8, 0.69, 0.38, {-0.75, -0.42, -0.08, 0.25, 0.65, 1.00}},
            {848.4, 0.59, 0.81, { 1.00,  1.00,  1.00, 1.00, 1.00, 1.00}}, // shape not published: uniform assumed
        };
        for (const auto& md : measured) {
            if (tripletHas310 && md.f == 310.2) continue;
            addMode(md.f * freqScale, md.zetaPct * 0.01 * dampScale, md.m * massScale, md.shape, nullptr, 1.0);
        }

        if (horizontalRocking) {
            // In-plane bridge-rocking modes (model choice; NOT from the papers)
            constexpr double rock[][3] = {{265.0, 0.95, 1.65}, {382.0, 0.80, 1.90}, {478.0, 0.75, 1.45},
                                          {592.0, 0.85, 1.75}, {745.0, 0.90, 1.35}, {940.0, 1.05, 1.60}};
            for (const auto& r : rock) {
                double sv[6], sh[6];
                for (int s = 0; s < kNumStrings; ++s) {
                    double u = (s - 2.5) / 2.5;
                    sv[s] = 0.18 * u; sh[s] = 1.0 - 0.18 * u * u;
                }
                addMode(r[0] * freqScale, r[1] * 0.01 * dampScale, r[2] * massScale, sv, sh, 0.55);
            }
        }

        // Statistical extension above the measured band (D&A identification is reliable to ~700 Hz):
        // 47 modes 0.9-6.2 kHz with near-constant plate modal density. Model choice, not measured.
        uint64_t rng = 0x517CC1B727220A95ULL;
        auto nextRand01 = [&]() {
            rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
            return static_cast<double>((rng >> 33) & 0x7FFFFFFF) / 2147483647.0;
        };
        const int nUpper = 47;
        for (int i = 0; i < nUpper; ++i) {
            double frac = static_cast<double>(i) / static_cast<double>(nUpper - 1);
            double f = (910.0 + 5200.0 * std::pow(frac, 1.25) + 45.0 * (nextRand01() - 0.5)) * freqScale;
            double zeta = (0.006 + 0.012 * frac + 0.004 * nextRand01()) * dampScale;
            double mass = (0.75 + 1.8 * frac + 0.6 * nextRand01()) * massScale;
            // Random smooth shape across the bridge (low-order polynomial in string position)
            double c0 = 2.0 * nextRand01() - 1.0, c1 = 2.0 * nextRand01() - 1.0, c2 = 2.0 * nextRand01() - 1.0;
            double sv[6];
            for (int s = 0; s < kNumStrings; ++s) {
                double u = (s - 2.5) / 2.5;
                sv[s] = c0 + c1 * u + c2 * (1.5 * u * u - 0.5);
            }
            addMode(f, zeta, mass, sv, nullptr, (0.65 * hfBright) / (1.0 + 0.45 * frac));
        }

        computeBridgeMobilityMatrix();
        buildSoA();
        reset();
    }

    // Mechanical energy E^{n} = 1/2 v^T M v + 1/2 x^T K x of all body DOFs (trapezoidal invariant)
    double mechanicalEnergy() const {
        double e = 0.0;
        for (int i = 0; i < 3; ++i) {
            e += 0.5 * lf_.M[i] * lf_.v[i] * lf_.v[i];
            for (int j = 0; j < 3; ++j) e += 0.5 * lf_.x[i] * lf_.K[i][j] * lf_.x[j];
        }
        for (int i = 0; i < bank_.n; ++i)
            e += 0.5 * modes_[i].mass * bank_.v[i] * bank_.v[i] + 0.5 * modes_[i].k * bank_.q[i] * bank_.q[i];
        return e;
    }

    void reset() {
        lf_.reset();
        std::fill(bank_.q.begin(), bank_.q.end(), 0.0);
        std::fill(bank_.v.begin(), bank_.v.end(), 0.0);
        std::fill(bank_.vFree.begin(), bank_.vFree.end(), 0.0);
        hpStateL_ = hpStateR_ = 0.0;
        hpPrevL_ = hpPrevR_ = 0.0;
    }

    // Read-only access to 12x12 symmetric positive semi-definite body mobility matrix G_B
    const std::array<std::array<double, kNumBridgeCh>, kNumBridgeCh>& bridgeMobility() const {
        return G_;
    }

    // Phase 1: advance free body velocities and return 12-channel unconstrained bridge velocities v_B^{free}
    std::array<double, kNumBridgeCh> prepareFreeVelocities() {
        std::array<double, kNumBridgeCh> vFree{};
        lf_.prepareFree();
        for (int ch = 0; ch < kNumBridgeCh; ++ch) {
            vFree[ch] += lf_.phi[ch] * lf_.vFree[0];
        }
        // Modal bank (structure-of-arrays, only channels with a nonzero mode shape)
        const int np = bank_.np;
        double* vf = bank_.vFree.data();
        const double* v = bank_.v.data();
        const double* q = bank_.q.data();
        for (int i = 0; i < np; ++i) vf[i] = bank_.aV[i] * v[i] - bank_.aQ[i] * q[i];
        for (int c = 0; c < bank_.nActive; ++c) {
            const int ch = bank_.activeCh[c];
            vFree[ch] += msimd::dot(bank_.phiT[ch].data(), vf, np);
        }
        return vFree;
    }

    // Phase 2: apply solved 12-channel bridge forces + break-angle forces, advance body state,
    // and return stereo acoustic microphone pressure (outL, outR).
    void finishStep(const std::array<double, kNumBridgeCh>& fBridge,
                    double& outL, double& outR) {
        // 1. Christensen-Vistisen Low-Frequency Triplet
        double fTopLF = 0.0;
        for (int ch = 0; ch < kNumBridgeCh; ++ch) {
            fTopLF += lf_.phi[ch] * fBridge[ch];
        }
        double pLF = lf_.finishStep(fTopLF);

        // 2. Modal body bank: far-field pressure ~ modal volume acceleration
        double pMidL = 0.0, pMidR = 0.0;
        {
            const int np = bank_.np;
            double* fm = bank_.fm.data();
            std::fill(bank_.fm.begin(), bank_.fm.end(), 0.0);
            for (int c = 0; c < bank_.nActive; ++c) {
                const int ch = bank_.activeCh[c];
                msimd::axpy(fm, fBridge[ch], bank_.phiT[ch].data(), np);
            }
            double* v = bank_.v.data();
            double* q = bank_.q.data();
            const double* vf = bank_.vFree.data();
            const double* gm = bank_.gamma.data();
            const double halfDt = 0.5 * dt_;
            for (int i = 0; i < np; ++i) {
                const double vNew = vf[i] + gm[i] * fm[i];
                fm[i] = (vNew - v[i]) * fs_;            // reuse as acceleration
                q[i] += halfDt * (v[i] + vNew);
                v[i] = vNew;
            }
            pMidL = msimd::dot(bank_.radL.data(), fm, np);
            pMidR = msimd::dot(bank_.radR.data(), fm, np);
        }

        // Same acoustic gain for the LF volume acceleration and the modal bank (consistent units);
        // L mic (12th fret) slightly less LF than R mic (lower bout).
        double rawL = 42.0 * (0.80 * pLF + pMidL);
        double rawR = 42.0 * (1.00 * pLF + pMidR);

        // Gentle DC / subsonic blocker (25 Hz highpass)
        const double hpAlpha = 0.9983;
        hpStateL_ = hpAlpha * (hpStateL_ + rawL - hpPrevL_);
        hpPrevL_ = rawL;
        hpStateR_ = hpAlpha * (hpStateR_ + rawR - hpPrevR_);
        hpPrevR_ = rawR;

        outL = hpStateL_;
        outR = hpStateR_;
    }

    const LowFreqTriplet& lowFreqTriplet() const { return lf_; }
    size_t numModes() const { return modes_.size(); }

private:
    void computeBridgeMobilityMatrix() {
        for (int i = 0; i < kNumBridgeCh; ++i)
            for (int j = 0; j < kNumBridgeCh; ++j)
                G_[i][j] = 0.0;

        // Add LF triplet contribution: gamma_LF * phi_LF * phi_LF^T
        double gLF = lf_.topMobility();
        for (int i = 0; i < kNumBridgeCh; ++i)
            for (int j = 0; j < kNumBridgeCh; ++j)
                G_[i][j] += gLF * lf_.phi[i] * lf_.phi[j];

        // Add modal bank contribution: sum_r gamma_r * phi_r * phi_r^T
        for (const auto& m : modes_) {
            for (int i = 0; i < kNumBridgeCh; ++i)
                for (int j = 0; j < kNumBridgeCh; ++j)
                    G_[i][j] += m.gamma * m.phi[i] * m.phi[j];
        }
    }

    // Structure-of-arrays copy of the modal bank for the per-sample loops (zero-padded to 4)
    void buildSoA() {
        const int n = static_cast<int>(modes_.size());
        const int np = (n + 3) & ~3;
        bank_.n = n;
        bank_.np = np;
        for (auto* vec : {&bank_.aV, &bank_.aQ, &bank_.gamma, &bank_.radL, &bank_.radR,
                          &bank_.q, &bank_.v, &bank_.vFree, &bank_.fm})
            vec->assign(np, 0.0);
        bank_.nActive = 0;
        for (int ch = 0; ch < kNumBridgeCh; ++ch) {
            bank_.phiT[ch].assign(np, 0.0);
            bool any = false;
            for (int i = 0; i < n; ++i) {
                bank_.phiT[ch][i] = modes_[i].phi[ch];
                any |= (modes_[i].phi[ch] != 0.0);
            }
            if (any) bank_.activeCh[bank_.nActive++] = ch;
        }
        for (int i = 0; i < n; ++i) {
            bank_.aV[i] = modes_[i].aV;
            bank_.aQ[i] = modes_[i].aQ;
            bank_.gamma[i] = modes_[i].gamma;
            bank_.radL[i] = modes_[i].radL;
            bank_.radR[i] = modes_[i].radR;
        }
    }
    struct Bank {
        int n = 0, np = 0;
        std::vector<double> aV, aQ, gamma, radL, radR, q, v, vFree, fm;
        std::array<std::vector<double>, kNumBridgeCh> phiT;
        int activeCh[kNumBridgeCh]{};
        int nActive = 0;
    };
    Bank bank_{};

    InstrumentType type_ = InstrumentType::ClassicalSpruce;
    double fs_ = 96000.0;
    double dt_ = 1.0 / 96000.0;
    LowFreqTriplet lf_{};
    std::vector<BodyMode> modes_;
    std::array<std::array<double, kNumBridgeCh>, kNumBridgeCh> G_{};

    double hpStateL_ = 0.0, hpStateR_ = 0.0;
    double hpPrevL_ = 0.0, hpPrevR_ = 0.0;
};

} // namespace pg
