#pragma once

#include "guitar_types.h"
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
//  2. 60-Mode Calibrated Orthotropic Body Bank (300 Hz .. 6.5 kHz):
//     Anchored on Debut & Antunes (2020) Friederich #694 Table I & Fig. 3 +
//     Bremaud (2012) tonewood scaling (European Spruce, Western Red Cedar, Sitka Dreadnought).
//     Features separate vertical and horizontal bridge admittances (Invariant #5) and
//     separate stereo radiation paths to virtual microphones (12th-fret + lower-bout).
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

    void init(InstrumentType type, double sampleRate) {
        type_ = type;
        fs_ = sampleRate;
        dt_ = 1.0 / sampleRate;
        modes_.clear();

        // Tonewood scaling from Bremaud (2012) Table II & Fig. 8-9:
        double freqScale = 1.0;
        double dampScale = 1.0;
        double massScale = 1.0;
        double hfBright = 1.0;

        if (type == InstrumentType::ClassicalSpruce) {
            // European Spruce (Picea abies), Friederich #694 concert classical
            // Calibrated to A0 ~ 96 Hz, T(1,1) ~ 184 Hz, B(1,1) ~ 232 Hz
            lf_.volume = 0.0145;
            lf_.mP = 0.082; lf_.kP = 7.4e4; lf_.rP = 1.65; lf_.sP = 0.052;
            lf_.mH = 0.00056; lf_.rH = 0.032; lf_.sH = 0.0057;
            lf_.mB = 0.165; lf_.kB = 3.0e5; lf_.rB = 2.4; lf_.sB = 0.050;
            freqScale = 1.00; dampScale = 1.00; massScale = 1.00; hfBright = 0.85;
        } else if (type == InstrumentType::ClassicalCedar) {
            // Western Red Cedar (Thuja plicata): lighter rho (~0.36 vs 0.45), lower tan(delta)
            lf_.volume = 0.0148;
            lf_.mP = 0.068; lf_.kP = 5.9e4; lf_.rP = 1.25; lf_.sP = 0.053;
            lf_.mH = 0.00056; lf_.rH = 0.028; lf_.sH = 0.0057;
            lf_.mB = 0.155; lf_.kB = 2.7e5; lf_.rB = 2.1; lf_.sB = 0.050;
            freqScale = 0.94; dampScale = 0.78; massScale = 0.84; hfBright = 0.72;
        } else {
            // Sitka Spruce X-braced Steel-String Dreadnought: larger volume, stiffer top, brighter highs
            lf_.volume = 0.0185;
            lf_.mP = 0.095; lf_.kP = 1.05e5; lf_.rP = 2.10; lf_.sP = 0.062;
            lf_.mH = 0.00072; lf_.rH = 0.040; lf_.sH = 0.0078; // Larger ~10 cm soundhole
            lf_.mB = 0.190; lf_.kB = 3.7e5; lf_.rB = 2.9; lf_.sB = 0.058;
            freqScale = 1.08; dampScale = 0.92; massScale = 1.15; hfBright = 1.25;
        }

        // Low-frequency triplet bridge mode shapes across the 6 strings (monopole: strong V, slight H)
        for (int s = 0; s < kNumStrings; ++s) {
            double u = (s - 2.5) / 2.5; // -1 (E2) .. +1 (E4)
            lf_.phi[s] = 0.92 - 0.12 * u * u;        // Vertical normal monopole shape
            lf_.phi[kNumStrings + s] = 0.10 * (1.0 - 0.2 * u); // Weak horizontal rocking into T(1,1)
        }
        lf_.buildMatrices(dt_);

        // Mid/High Modal Bank (Modes 4..10 directly from Debut & Antunes 2020 Table I & Fig. 3,
        // plus calibrated orthotropic top/bridge/cavity modes up to 6.5 kHz)
        struct RawMode {
            double f; double zetaPct; double m; int symType; // 0=monopole, 1=dipole, 2=quadrupole, 3=horiz-rock
        };
        constexpr RawMode measuredModes[] = {
            // Measured Friederich #694 modes above LF triplet (Debut & Antunes Table I):
            {310.2, 0.89, 0.47, 1},
            {403.5, 0.55, 1.06, 0},
            {511.4, 0.75, 0.58, 0},
            {544.2, 0.53, 1.82, 1},
            {613.9, 0.61, 0.69, 1},
            {669.8, 0.69, 0.38, 2},
            {848.4, 0.59, 0.81, 0},
            // Dedicated horizontal bridge-rocking modes (separate H admittance & radiation, Invariant #5):
            {265.0, 0.95, 1.65, 3},
            {382.0, 0.80, 1.90, 3},
            {478.0, 0.75, 1.45, 3},
            {592.0, 0.85, 1.75, 3},
            {745.0, 0.90, 1.35, 3},
            {940.0, 1.05, 1.60, 3},
        };

        auto addMode = [&](double f, double zeta, double mass, int symType, double radScale) {
            if (f > 0.42 * fs_) return;
            BodyMode bm;
            bm.freqHz = f;
            bm.zeta = std::clamp(zeta, 0.003, 0.12);
            bm.mass = std::max(0.05, mass);
            bm.omega = kTwoPi * bm.freqHz;
            bm.c = 2.0 * bm.mass * bm.zeta * bm.omega;
            bm.k = bm.mass * bm.omega * bm.omega;
            bm.gamma = dt_ / (bm.mass + 0.5 * dt_ * bm.c + 0.25 * dt_ * dt_ * bm.k);

            for (int s = 0; s < kNumStrings; ++s) {
                double u = (s - 2.5) / 2.5; // -1 (bass E2) .. +1 (treble E4)
                if (symType == 0) {
                    // Monopole-like vertical mode
                    bm.phi[s] = 0.85 - 0.25 * u * u;
                    bm.phi[kNumStrings + s] = 0.12 * u;
                } else if (symType == 1) {
                    // Cross-dipole (treble/bass see opposite phase, Debut & Antunes Fig. 3)
                    bm.phi[s] = 0.85 * u;
                    bm.phi[kNumStrings + s] = 0.20 * (1.0 - 0.4 * u * u);
                } else if (symType == 2) {
                    // Quadrupole / higher top mode
                    bm.phi[s] = 0.75 * (1.0 - 1.8 * u * u);
                    bm.phi[kNumStrings + s] = 0.18 * u;
                } else {
                    // Primarily horizontal bridge-rocking mode (couples strongly to H polarization!)
                    bm.phi[s] = 0.14 * u;
                    bm.phi[kNumStrings + s] = 0.78 * (1.0 - 0.18 * u * u);
                }
            }

            // Separate radiation efficiency & stereo mic directivity (12th-fret Left vs lower-bout Right)
            double freqFactor = std::min(1.8, std::pow(f / 400.0, 0.35));
            double polRad = (symType == 3) ? 0.55 : 1.0; // Horizontal rocking radiates differently than V monopole
            double baseRad = radScale * polRad * freqFactor / std::sqrt(bm.mass);
            double stereoBias = (symType == 1) ? 0.45 : ((symType == 3) ? -0.35 : 0.15 * std::sin(f * 0.017));
            bm.radL = baseRad * (1.0 + stereoBias);
            bm.radR = baseRad * (1.0 - stereoBias);
            modes_.push_back(bm);
        };

        for (const auto& rm : measuredModes) {
            addMode(rm.f * freqScale, (rm.zetaPct * 0.01) * dampScale, rm.m * massScale, rm.symType, 1.0);
        }

        // Generate 47 physically spaced orthotropic upper-plate modes (900 Hz .. 6.2 kHz)
        // Plate modal density in 2D is approximately constant dN/df = const!
        uint64_t rng = 0x517CC1B727220A95ULL;
        auto nextRand01 = [&]() {
            rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
            return static_cast<double>((rng >> 33) & 0x7FFFFFFF) / 2147483647.0;
        };
        const int nUpper = 47;
        for (int i = 0; i < nUpper; ++i) {
            double frac = static_cast<double>(i) / static_cast<double>(nUpper - 1);
            // Smooth density from 900 Hz to 6200 Hz with slight organic modal jitter
            double f = (910.0 + 5200.0 * std::pow(frac, 1.25) + 45.0 * (nextRand01() - 0.5)) * freqScale;
            // Wood internal friction tan(delta) rises slightly with shear at high freq (Bremaud 2012)
            double zeta = (0.008 + 0.018 * frac + 0.005 * nextRand01()) * dampScale;
            // Effective modal mass increases gradually at higher modes (smaller local area, stiffer)
            double mass = (0.75 + 1.8 * frac + 0.6 * nextRand01()) * massScale;
            int symType = (i % 4 == 3) ? 3 : (i % 3); // Mix of V monopole/dipole/quad + H rocking
            double radScale = (0.65 * hfBright) / (1.0 + 0.45 * frac);
            addMode(f, zeta, mass, symType, radScale);
        }

        // Precompute the 12x12 body bridge mobility matrix G_B = sum_r gamma_r phi_r phi_r^T + G_LF
        computeBridgeMobilityMatrix();
        reset();
    }

    void reset() {
        lf_.reset();
        for (auto& m : modes_) {
            m.q = 0.0;
            m.v = 0.0;
            m.vFree = 0.0;
        }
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
        for (auto& m : modes_) {
            double denom = m.mass + 0.5 * dt_ * m.c + 0.25 * dt_ * dt_ * m.k;
            double rhs = (m.mass - 0.5 * dt_ * m.c - 0.25 * dt_ * dt_ * m.k) * m.v
                       - dt_ * m.k * m.q;
            m.vFree = rhs / denom;
            for (int ch = 0; ch < kNumBridgeCh; ++ch) {
                vFree[ch] += m.phi[ch] * m.vFree;
            }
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

        // 2. 60-Mode Orthotropic Body Bank
        double pMidL = 0.0, pMidR = 0.0;
        for (auto& m : modes_) {
            double fm = 0.0;
            for (int ch = 0; ch < kNumBridgeCh; ++ch) {
                fm += m.phi[ch] * fBridge[ch];
            }
            double vNew = m.vFree + m.gamma * fm;
            double acc = (vNew - m.v) * fs_;
            m.q += 0.5 * dt_ * (m.v + vNew);
            m.v = vNew;

            // Acoustic radiation is proportional to modal acceleration (high-freq) + velocity (mid-freq)
            double radSig = 0.00018 * acc + 0.35 * vNew;
            pMidL += m.radL * radSig;
            pMidR += m.radR * radSig;
        }

        // Blend LF monopole cavity/top radiation + mid/high modal soundboard radiation
        // Slight stereo perspective: Left mic (12th fret) has slightly less boom, more clarity;
        // Right mic (lower bout/soundhole) has fuller A0/T(1,1) body resonance.
        double rawL = 42.0 * pLF + 0.52 * pMidL;
        double rawR = 52.0 * pLF + 0.48 * pMidR;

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
