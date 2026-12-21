#pragma once

#include "guitar_build.h"
#include "guitar_types.h"
#include "simd_kernels.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace pg {

// 3D Cartesian vector in Perry (2015) guitar body coordinates:
//   +x = normal outward from top plate (front / audience)
//   +y = across bridge toward treble side (E4); -y = bass side (E2)
//   +z = along strings toward neck / soundhole; -z = tailblock / lower bout
struct Vec3 {
    double x = 0.0, y = 0.0, z = 0.0;
};

// 3D Virtual Microphone Presets in Perry (2015) coordinates (+x front, +y treble, +z neck)
enum class VirtualMicPreset {
    StudioStereo = 0,       // 12th-fret / upper-bout (L) + bridge / lower-bout (R)
    CloseSoundhole = 1,     // Close soundhole + close bridge (strong near-field dipole warmth)
    Audience1m = 2,         // 1 m front concert stereo pair
    PlayerPerspective = 3,  // Binaural-like over-the-top player ear positions
    WideSpaced = 4          // Wide stereo spaced pair highlighting T(2,1) y-dipole width
};
constexpr int kNumVirtualMicPresets = 5;

inline const char* virtualMicPresetName(VirtualMicPreset preset) {
    switch (preset) {
    case VirtualMicPreset::StudioStereo:      return "Studio 12+Br";
    case VirtualMicPreset::CloseSoundhole:    return "Close Hole";
    case VirtualMicPreset::Audience1m:        return "Audience 1m";
    case VirtualMicPreset::PlayerPerspective: return "Player POV";
    case VirtualMicPreset::WideSpaced:        return "Wide Spaced";
    }
    return "Studio 12+Br";
}

inline void virtualMicPresetPositions(VirtualMicPreset preset, Vec3& outL, Vec3& outR) {
    switch (preset) {
    case VirtualMicPreset::StudioStereo:
        outL = {0.45, -0.05,  0.24};
        outR = {0.45,  0.11, -0.14};
        break;
    case VirtualMicPreset::CloseSoundhole:
        outL = {0.22, -0.04,  0.14};
        outR = {0.24,  0.08, -0.08};
        break;
    case VirtualMicPreset::Audience1m:
        outL = {1.00, -0.22,  0.06};
        outR = {1.00,  0.22, -0.04};
        break;
    case VirtualMicPreset::PlayerPerspective:
        outL = {0.18, -0.18,  0.42};
        outR = {0.18,  0.06,  0.40};
        break;
    case VirtualMicPreset::WideSpaced:
        outL = {0.55, -0.32,  0.22};
        outR = {0.55,  0.32, -0.18};
        break;
    }
}

// Path A: Physical Acoustic & Classical Guitar Body + Air Cavity + 3D Multipole Stereo Radiation
//
// Components:
//  1. Christensen & Vistisen (1980) 3-DOF Coupled Low-Frequency Triplet:
//       Top Plate T(1,1) + Helmholtz Soundhole Air Slug A0 + Back Plate B(1,1)
//     - Verified +S_p * Delta_p sign convention (Invariant #1) -> K_LF is strictly SPD.
//     - Decoupled cavity-coupling areas (sP, sH, sB) vs far-field radiation areas (radSP, radSH, radSB)
//       per Wright (1996, Ch. 5.5, p. 113).
//     - Physical 3D source offsets (dxBaffle, dzHole) naturally reproduce Perry's (2015) measured
//       LF dipole fractions (~32% at T(1,1)_1 incl. Weinreich sound-hole sum-rule z-dipole,
//       ~18% at T(1,1)_2 front/back x-dipole).
//  2. Modal body bank:
//     - Classical: Debut & Antunes (2020) Table I modes 3, 5..10 + Fig. 3 shapes, with
//       4-component multipole radiation (G00, G1x, G1y, G1z) calibrated to Perry (2015)
//       radiation efficiency eta(f), Wright (1996) signed A/m & positive residual sum, and
//       Meyer (1983) T(1,2)_2 dominance.
//     - Dreadnought: Calibrated LF triplet (95.7 / 178.0 / 213.4 Hz, >25c/>20c chromatic
//       detuning, low Q1~16, 3.1 st active-back spacing), ~2.2-2.5x lower bridge admittance
//       (Carruth; Perry Ch. 8), suppressed bridge rocking, and ~300 Hz monopole-dipole crossover.
//     - Upper statistical modes (0.9-11 kHz): calibrated directly to Perry's measured HF eta(f)
//       roll-off (~0.06-0.08 in 600-2000 Hz, ~0.02-0.04 in 1500-2000 Hz, ~0.01-0.015 > 2 kHz).
//  3. True 3D Virtual Microphones (micL_, micR_) synthesizing exact monopole + near-field reactive
//     dipole (1/r * a) + far-field radiative dipole (1/c * da/dt via bandlimited bilinear diff).
class AcousticBody {
public:
    // Bridge channels: V of strings 0..n-1, then H of strings 0..n-1 (n = numStrings(), <= 12)
    static constexpr int kMaxBridgeCh = kMaxStrings * 2;

    // A measured 6-saddle shape (low E .. high E) sampled at a bridge position in 6-string index
    // units: exact at the integer positions, linear in between (7/8/12-string layouts).
    static double sampleShape(const double* sh, double pos) {
        if (pos <= 0.0) return sh[0];
        if (pos >= kStdStrings - 1) return sh[kStdStrings - 1];
        const int i = static_cast<int>(pos);
        const double t = pos - i;
        return (t == 0.0) ? sh[i] : sh[i] + t * (sh[i + 1] - sh[i]);
    }

    struct BodyMode {
        double freqHz = 300.0;
        double zeta = 0.01;
        double mass = 0.5;       // Effective modal mass (kg)
        double omega = 0.0;
        double c = 0.0;          // 2 * m * zeta * omega
        double k = 0.0;          // m * omega^2
        double gamma = 0.0;      // Step mobility dt / (m + 0.5*dt*c + 0.25*dt^2*k)
        double aV = 0.0, aQ = 0.0; // free-update coefficients
        std::array<double, kMaxBridgeCh> phi{}; // Mode shape at the saddles x (V, H)

        // 4-component multipole radiation vector (Perry 2015, Eqs. 3.25-3.29):
        //   G00 (m^2, signed): monopole effective piston area (Wright 1996 signed A)
        //   G1  (m^3): 3-axis Cartesian dipole strength (G1x, G1y, G1z)
        double g00 = 0.0;
        Vec3 g1{};

        // Bridge-rocking coupling weight for longitudinal saddle torque tau = h_saddle * Delta_T
        // (Carruth String Theory pp. 13-17; strongest on classical T(1,2) ~350-440 Hz)
        double rockCoupling = 0.0;

        // In-plane energy-sink mode (Perry 2015 Ch. 5): exists only through the horizontal
        // bridge coupling, so all of its saddle coupling scales with the coupling gain.
        bool hSink = false;

        // Projected per-mic scalar radiation weights (computed from g00, g1 and mic positions):
        //   p_mic(t) ~ radAcc * a(t) + d/dt(radDip * a(t))
        double radAccL = 0.0, radDipL = 0.0;
        double radAccR = 0.0, radDipR = 0.0;

        // Legacy diagnostic aliases (= monopole+near-field weight)
        double radL = 0.0, radR = 0.0;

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
        double volume = 0.0145;   // Cavity air volume V (m^3)

        // Mechanical & cavity-coupling areas sP, sH, sB (A_cav in K_LF)
        double mP = 0.085, rP = 1.85, kP = 6.2e4, sP = 0.052; // Top plate T(1,1)
        double mH = 0.0011, rH = 0.055, sH = 0.0058;          // Soundhole air slug A0
        double mB = 0.16,  rB = 2.6,  kB = 2.6e5, sB = 0.050; // Back plate B(1,1)

        // Decoupled far-field monopole radiation areas (Wright 1996, Ch. 5.5, p. 113):
        // Cavity pumping area A_cav (~0.8 A_rad for top) differs from on-axis radiation area A_rad.
        double radSP = 0.061;
        double radSH = 0.0058;
        double radSB = 0.0175;
        double backRadFactor = 0.35; // Retained for diagnostics (radSB = backRadFactor * sB)

        // 3D source geometry for LF multipole expansion (Perry 2015, pp. 117-119):
        //   Top plate: (+dxBaffle/2, 0, -dzHole/2)
        //   Soundhole: (+dxBaffle/2, 0, +dzHole/2)
        //   Back plate: (-dxBaffle/2, 0, -dzHole/2)
        double dxBaffle = 0.19;   // Effective acoustic front-to-back baffle separation (m)
        double dzHole = 0.14;     // Bridge/lower-bout to soundhole separation along z (m)

        // Assembled 3x3 symmetric matrices: M * x'' + R * x' + K * x = [F_top, 0, 0]^T
        double K[3][3]{};
        double M[3]{};
        double R[3]{};

        // Pre-inverted trapezoidal step matrix A = M + (dt/2)R + (dt^2/4)K
        double invA[3][3]{};
        double dt = 1.0 / 96000.0;

        // Bridge mode shape across the saddles (V = strong monopole coupling, H = 0)
        std::array<double, kMaxBridgeCh> phi{};

        // State
        double x[3] = {0.0, 0.0, 0.0};
        double v[3] = {0.0, 0.0, 0.0};
        double vFree[3] = {0.0, 0.0, 0.0};
        double aOut[3] = {0.0, 0.0, 0.0};

        // Latest LF multipole volume-acceleration outputs (monopole m^3/s^2, dipole m^4/s^2)
        double lastMonoAcc = 0.0;
        Vec3 lastDipAcc{};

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
            lastMonoAcc = 0.0;
            lastDipAcc = {};
        }

        // Phase 1: unconstrained free velocity update (F_top = 0)
        void prepareFree() {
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

        // Phase 2: apply solved force F_top on top plate, advance state, and compute
        // exact 3D displaced-source monopole & dipole volume accelerations.
        double finishStep(double fTop) {
            double vNew[3];
            for (int i = 0; i < 3; ++i) {
                vNew[i] = vFree[i] + dt * invA[i][0] * fTop;
                aOut[i] = (vNew[i] - v[i]) / dt;
                x[i] += 0.5 * dt * (v[i] + vNew[i]);
                v[i] = vNew[i];
            }
            // Volume accelerations of top plate, soundhole air plug, and back plate:
            const double qP = radSP * aOut[0];
            const double qH = radSH * aOut[1];
            const double qB = radSB * aOut[2];
            lastMonoAcc = qP + qH + qB;
            // Displaced-monopole dipole moment D = sum_i q_i * p_i:
            //   D_x: front-vs-back radiation asymmetry (+x = front)
            //   D_z: Weinreich sound-hole sum-rule dipole (+z = neck/soundhole)
            lastDipAcc.x = 0.5 * dxBaffle * (qP + qH - qB);
            lastDipAcc.y = 0.0;
            lastDipAcc.z = 0.5 * dzHole * (qH - qP - qB);
            return lastMonoAcc;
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
    // parallel to the top sees a rigid saddle (Z_s(x_b) = 0). Set true to include in-plane
    // bridge-rocking modes (which also absorb in-plane energy on symmetric modes per Perry 2015).
    // The in-plane modes are always built; setHorizontalCouplingGain() fades them in and out
    // without rebuilding (allocation-free), and init only picks the starting gain (0 or 1).
    // numStrings / bridgePos: physical strings and their saddle positions in 6-string index units
    // (nullptr = evenly spread over the standard six saddles).
    // build: optional woods / plate thickness / body dimensions relative to the preset.
    void init(InstrumentType type, double sampleRate, bool horizontalRocking = false,
              int numStrings = kStdStrings, const double* bridgePos = nullptr,
              const BuildOverrides* build = nullptr) {
        type_ = type;
        nStr_ = std::clamp(numStrings, 1, kMaxStrings);
        nCh_ = 2 * nStr_;
        for (int s = 0; s < nStr_; ++s)
            pos_[s] = bridgePos ? bridgePos[s]
                                : ((nStr_ > 1) ? (kStdStrings - 1) * static_cast<double>(s) / (nStr_ - 1) : 0.0);
        fs_ = sampleRate;
        dt_ = 1.0 / sampleRate;
        modes_.clear();

        // Bandlimited bilinear differentiator for far-field dipole pressure (1/c * d/dt):
        //   H(s) = s / (1 + s / w_d), f_d = 1200 Hz (physical kd ~ 2 diffraction saturation for
        //   a ~15-20 cm guitar body dipole: exact j*w +6 dB/oct within 1-5% across 80-450 Hz
        //   while physically bounding dipole gain on high-frequency pick/fret-collision transients).
        const double wd = kTwoPi * 1200.0;
        diffB_ = (2.0 * wd) / (2.0 + wd * dt_);
        diffA_ = (2.0 - wd * dt_) / (2.0 + wd * dt_);

        // Default stereo virtual microphone positions (Perry coordinates: +x front, +y treble, +z neck)
        micPreset_ = VirtualMicPreset::StudioStereo;
        virtualMicPresetPositions(micPreset_, micL_, micR_);

        double freqScale = 1.0, dampScale = 1.0, massScale = 1.0, hfEtaScale = 1.0;
        bool tripletHas310 = false;
        const bool isDread = (type == InstrumentType::AcousticDreadnought || type == InstrumentType::Acoustic12String);

        if (type == InstrumentType::ClassicalSpruce || type == InstrumentType::ClassicalCedar) {
            // Christensen-Vistisen triplet FITTED to Debut & Antunes (2020) Table I modes 1, 2, 4:
            //   89.4 Hz / 1.5% / 0.40 kg, 182.6 Hz / 1.82% / 0.08 kg, 310.2 Hz / 0.89% / 0.47 kg
            // (exact driving-point mobility fit; verified by Test 4).
            lf_.volume = 0.0125341;
            lf_.mP = 0.0583851; lf_.kP = 55618.7; lf_.rP = 2.72179714; lf_.sP = 0.052;
            lf_.mH = 5.23365e-4; lf_.rH = 5.72934e-3; lf_.sH = 0.0058;
            lf_.mB = 0.0297868; lf_.kB = 67578.9; lf_.rB = 1.06462435; lf_.sB = 0.050;
            // Wright (1996, Ch. 5.5) decoupled far-field radiation areas & Perry 3D offsets:
            lf_.radSP = 1.18 * lf_.sP;
            lf_.radSH = lf_.sH;
            lf_.backRadFactor = 0.35;
            lf_.radSB = lf_.backRadFactor * lf_.sB;
            lf_.dxBaffle = 0.19;
            lf_.dzHole = 0.14;
            tripletHas310 = true;
            hfEtaScale = 1.0;
            if (type == InstrumentType::ClassicalCedar) {
                // Bremaud (2012) red cedar: lower density, lower stiffness, slightly lower loss
                freqScale = 0.94; dampScale = 0.82; massScale = 0.84; hfEtaScale = 0.85;
                lf_.mP *= massScale;
                lf_.kP *= massScale * freqScale * freqScale;
                lf_.rP *= dampScale * massScale * freqScale;
            }
        } else {
            // Calibrated Steel-String Dreadnought (Carruth; Perry 2015 Ch. 8; Nicoletti 2022; Meyer 1983):
            //   - Cavity V = 18.5 L, 100 mm soundhole (sH = 7.85e-3 m^2), f_h = 112.4 Hz
            //   - Coupled modes: T(1,1)_1 = 95.7 Hz (-40.5c from G2, Q1 = 15.8 -> low Q1 per Meyer!),
            //                    T(1,1)_2 = 178.0 Hz (+32.9c from F3, Q2 = 28.7, m_br = 167 g ~2.1x classical),
            //                    T(1,1)_3 = 213.4 Hz (+47.1c from G#3, Q3 = 34.7, +3.14 st above f2 per Nicoletti/Meyer!)
            //   - Ratio f2/f1 = 1.859 (safely away from 2:1 octave).
            lf_.volume = 0.0185;
            lf_.mP = 0.125; lf_.kP = 1.33e5; lf_.rP = 4.9; lf_.sP = 0.056;
            lf_.mH = 0.00095; lf_.rH = 0.036; lf_.sH = 0.00785;
            lf_.mB = 0.145; lf_.kB = 2.22e5; lf_.rB = 5.6; lf_.sB = 0.048;
            lf_.radSP = 1.18 * lf_.sP;
            lf_.radSH = lf_.sH;
            lf_.backRadFactor = 0.45; // Stronger back-plate participation on steel-string bodies (Perry Ch. 8)
            lf_.radSB = lf_.backRadFactor * lf_.sB;
            lf_.dxBaffle = 0.21;
            lf_.dzHole = 0.15;
            // Stiffer X-braced top -> ~2.2x lower upper-mode admittance (Carruth p. 14; Perry Ch. 8)
            freqScale = 1.06; dampScale = 0.92; massScale = 2.20; hfEtaScale = 1.20;
        }

        if (build) {
            const BodyScales b = bodyScales(type, *build);
            freqScale *= b.topF; massScale *= b.topM; dampScale *= b.topD; hfEtaScale *= b.hfEta;
            lf_.mP *= b.topM; lf_.kP *= b.topM * b.topF * b.topF; lf_.rP *= b.topD * b.topM * b.topF;
            lf_.mB *= b.backM; lf_.kB *= b.backM * b.backF * b.backF; lf_.rB *= b.backD * b.backM * b.backF;
            for (double* a : {&lf_.sP, &lf_.sB, &lf_.radSP, &lf_.radSB}) *a *= b.area;
            lf_.volume *= b.volume;
            lf_.dxBaffle *= b.size; lf_.dzHole *= b.size;
            // Soundhole of diameter d: area ~ d^2, air slug length ~ d, so the Helmholtz pitch
            // rises with sqrt(d); the loss keeps the air resonance's Q
            const double d2 = b.hole * b.hole;
            lf_.sH *= d2; lf_.radSH *= d2;
            lf_.mH *= d2 * b.hole;
            lf_.rH *= d2 * b.hole * std::sqrt(b.hole / b.volume);
        }

        // Top-plate shape at the 6 saddles: mean of measured modes 1 and 2 (D&A Fig. 3), max = 1
        constexpr double lfShape[6] = {1.00, 0.975, 0.95, 0.92, 0.89, 0.86};
        for (int s = 0; s < nStr_; ++s) {
            lf_.phi[s] = sampleShape(lfShape, pos_[s]);
            lf_.phi[nStr_ + s] = 0.0;
        }
        lf_.buildMatrices(dt_);

        // Helper: add a body mode calibrated directly to Perry's (2015) analytical radiation
        // efficiency eta = eta_S + eta_D, dipole power fraction dipFrac, Wright's (1996) signed
        // monopole polarity monoSign, and unit dipole orientation dipDir.
        auto addMode = [&](double f, double zeta, double mass, const double* shapeV, const double* shapeH,
                           double etaTarget, double dipFrac, double monoSign, Vec3 dipDir,
                           double rockCoup = 0.0) {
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
            bm.rockCoupling = rockCoup;

            // Normalize max|phi_V| = 1 over vertical contacts (D&A Sec. III.B convention) when the
            // mode has significant vertical motion so enabling shapeH preserves exact vertical
            // driving-point mobility; fall back to max(|phi_V|, |phi_H|) for H-dominated modes.
            // (normalized over the measured six saddles, then sampled at this layout's saddles)
            double mxV = 0.0, mxH = 0.0;
            for (int s = 0; s < kStdStrings; ++s) {
                mxV = std::max(mxV, std::abs(shapeV[s]));
                if (shapeH) mxH = std::max(mxH, std::abs(shapeH[s]));
            }
            const double mx = std::max((mxV > 0.25) ? mxV : std::max(mxV, mxH), 1e-9);
            for (int s = 0; s < nStr_; ++s) {
                bm.phi[s] = sampleShape(shapeV, pos_[s]) / mx;
                bm.phi[nStr_ + s] = shapeH ? sampleShape(shapeH, pos_[s]) / mx : 0.0;
            }

            // Analytical inversion of Perry (2015) Eqs. 3.36-3.37 at resonance:
            //   eta_S = rho * w * G00^2 / (8 pi c m zeta)
            //   eta_D = rho * w^3 * |G1|^2 / (24 pi c^3 m zeta)
            const double etaClamped = std::clamp(etaTarget, 0.0, 0.96);
            const double dfClamped = std::clamp(dipFrac, 0.0, 1.0);
            const double etaS = (1.0 - dfClamped) * etaClamped;
            const double etaD = dfClamped * etaClamped;
            const double rho = lf_.rhoAir;
            const double cAir = lf_.cAir;
            const double w = bm.omega;

            bm.g00 = monoSign * std::sqrt(std::max(0.0, (8.0 * kPi * cAir * bm.mass * bm.zeta * etaS) / (rho * w)));
            const double g1Mag = std::sqrt(std::max(0.0, (24.0 * kPi * cAir * cAir * cAir * bm.mass * bm.zeta * etaD) / (rho * w * w * w)));
            const double dNorm = std::sqrt(dipDir.x * dipDir.x + dipDir.y * dipDir.y + dipDir.z * dipDir.z);
            if (dNorm > 1e-12) {
                bm.g1 = {g1Mag * dipDir.x / dNorm, g1Mag * dipDir.y / dNorm, g1Mag * dipDir.z / dNorm};
            } else {
                bm.g1 = {g1Mag, 0.0, 0.0};
            }
            modes_.push_back(bm);
        };

        // Debut & Antunes (2020) Table I modes 3..10 with Fig. 3 real-part shapes (E A D G B E),
        // paired with Perry (2015) modal radiation efficiencies, dipole axes, Wright (1996) signed
        // monopole polarities (negative above T(1,1) until T(5,1)), and Carruth bridge-rocking weights.
        // Modes 1-2 (and 4 for classical bodies) are represented by the LF triplet above.
        struct MeasuredSpec {
            double f, zetaPct, m;
            double shape[6];
            double shapeH[6];        // Per-mode in-plane H coupling when horizontalRocking=true (Perry 2015; Wright Ch. 6.3.3)
            bool hasH;
            double etaCl, dipCl;     // Classical efficiency & dipole power fraction (Perry Ch. 5)
            double etaDr, dipDr;     // Dreadnought efficiency & dipole fraction (Perry Ch. 8: ~300 Hz crossover)
            double monoSign;         // Wright (1996) signed A_n polarity
            Vec3 dipDir;             // Dominant dipole orientation (Perry Table 1.1 & Ch. 5)
            double rockCl, rockDr;   // Longitudinal bridge-rocking participation (Carruth p. 14)
        };
        constexpr MeasuredSpec measured[] = {
            // Mode 3: T(2,1) cross-dipole — Perry: eta~0.07, pure y-dipole, front-axis null;
            // Wright Ch. 6.3.3: cross-bridge tilt induces >100% H string motion on E2 via saddle lever arm!
            {229.9, 0.64, 0.20, {-0.60, -0.30, -0.05, 0.30, 0.70, 1.00},
             {0.50, 0.52, 0.54, 0.54, 0.52, 0.50}, true,
             0.07, 0.90,  0.14, 0.72, -1.0, {0.10, 1.00, 0.05}, 0.0, 0.0},
            // Mode 4: B(1,2)_1 / monopole-like (only added separately for Dreadnought; classical uses triplet mode 3)
            {310.2, 0.89, 0.47, { 1.00,  0.97,  0.90, 0.82, 0.73, 0.62},
             {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}, false,
             0.45, 0.30,  0.32, 0.58, -1.0, {-0.60, 0.10, 0.80}, 0.05, 0.02},
            // Mode 5: T(1,2)_2 — Meyer #1-#3 quality predictor (high Q~91!), Perry peak radiator (eta=0.88-0.99),
            // coupled in-phase with 2nd internal air mode; strong bridge-rocking on classical, suppressed on dreadnought!
            {403.5, 0.55, 1.06, { 0.90,  0.93,  0.95, 0.97, 0.99, 1.00},
             {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}, false,
             0.88, 0.20,  0.50, 0.62, -1.0, {-0.75, 0.05, 0.65}, 0.65, 0.18},
            // Mode 6: T(3,1) — Perry upper boundary of high-efficiency plateau (odd-lobe monopole + upper-bout z-dipole)
            {511.4, 0.75, 0.58, { 1.00,  1.00,  1.00, 1.00, 1.00, 1.00},
             {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}, false,
             0.52, 0.35,  0.28, 0.72, -1.0, {-0.55, 0.20, 0.80}, 0.12, 0.04},
            // Mode 7: T(2,2)/T(4,2) — Perry: <0.2 eta, dipole-dominated cancellation; Y_xy ~ Y_xx at 540 Hz!
            {544.2, 0.53, 1.82, { 1.00,  0.85,  0.70, 0.50, 0.33, 0.15},
             {0.84, 0.78, 0.72, 0.64, 0.54, 0.44}, true,
             0.14, 0.82,  0.11, 0.85, -1.0, {0.25, 0.75, 0.60}, 0.0, 0.0},
            // Mode 8: T(4,1) — cross-antisymmetric, dipole-dominated, lateral bridge-rocking sink
            {613.9, 0.61, 0.69, {-0.55, -0.25,  0.00, 0.30, 0.65, 1.00},
             {0.34, 0.36, 0.38, 0.38, 0.36, 0.34}, true,
             0.11, 0.80,  0.09, 0.84, -1.0, {0.20, 0.90, -0.35}, 0.0, 0.0},
            // Mode 9: T(3,2) — mixed dipole, low monopole, lateral bridge-rocking sink
            {669.8, 0.69, 0.38, {-0.75, -0.42, -0.08, 0.25, 0.65, 1.00},
             {0.28, 0.30, 0.32, 0.32, 0.30, 0.28}, true,
             0.12, 0.78,  0.09, 0.84, -1.0, {-0.30, 0.80, 0.50}, 0.0, 0.0},
            // Mode 10: T(5,1)-like — Perry isolated odd-lobe monopole bump (~700-850 Hz), positive A (Wright Table 7.1)
            {848.4, 0.59, 0.81, { 1.00,  1.00,  1.00, 1.00, 1.00, 1.00},
             {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}, false,
             0.15, 0.55,  0.10, 0.75, +1.0, {-0.50, 0.25, 0.80}, 0.0, 0.0},
        };
        for (const auto& md : measured) {
            if (tripletHas310 && md.f == 310.2) continue;
            const double eta = isDread ? md.etaDr : md.etaCl;
            const double dip = isDread ? md.dipDr : md.dipCl;
            const double rock = isDread ? md.rockDr : md.rockCl;
            const double* sh = md.hasH ? md.shapeH : nullptr;
            addMode(md.f * freqScale, md.zetaPct * 0.01 * dampScale, md.m * massScale,
                    md.shape, sh, eta, dip, md.monoSign, md.dipDir, rock);
        }

        // Statistical extension above the measured band (0.9-11 kHz, 116 modes).
        // Mobility: the measured modes above give a mean bridge conductance of ~5e-3 s/kg around
        // 0.4-0.85 kHz (mean mass ~0.6 kg, ~85 Hz apart). The extension continues from that level
        // (top + back plate + air modes stay about evenly spaced) and then rolls off above
        // ~2.8 kHz, where the bridge's own mass takes over. (An earlier version was ~20 dB less
        // mobile right above 900 Hz and stopped at 6 kHz, which left bass strings without attack.)
        // Radiation: Perry (2015, Table 8.1, pp. 125-128, 140, 182): eta(f) rolls off smoothly from
        // ~0.065 near 950 Hz to ~0.02 at 2 kHz and ~0.011-0.015 above, with ~80-85% dipole power
        // and quasi-random 3D dipole orientations (destroying single-axis beaming above 600 Hz).
        uint64_t rng = 0x517CC1B727220A95ULL;
        auto nextRand01 = [&]() {
            rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
            return static_cast<double>((rng >> 33) & 0x7FFFFFFF) / 2147483647.0;
        };
        const int nUpper = 116;
        for (int i = 0; i < nUpper; ++i) {
            double frac = static_cast<double>(i) / static_cast<double>(nUpper - 1);
            double f = (910.0 + 9900.0 * std::pow(frac, 1.15) + 45.0 * (nextRand01() - 0.5)) * freqScale;
            double zeta = (0.006 + 0.016 * frac + 0.004 * nextRand01()) * dampScale;
            const double fm = f / 2800.0;
            double mass = (0.40 + 0.25 * nextRand01()) * (1.0 + fm * fm) * massScale;
            double c0 = 2.0 * nextRand01() - 1.0, c1 = 2.0 * nextRand01() - 1.0, c2 = 2.0 * nextRand01() - 1.0;
            double sv[kStdStrings];
            for (int s = 0; s < kStdStrings; ++s) {
                double u = (s - 2.5) / 2.5;
                sv[s] = c0 + c1 * u + c2 * (1.5 * u * u - 0.5);
            }
            // Perry HF efficiency curve: mean ~0.06-0.08 in 600-2000 Hz, ~0.02-0.04 in 1500-2000 Hz,
            // ~0.012-0.015 in 2-6 kHz (preserving crisp 4-8 kHz attack per Meyer #19).
            const double df600 = std::max(0.0, f - 600.0) / 550.0;
            const double etaHF = (0.010 + 0.075 / (1.0 + df600 * df600)) * hfEtaScale;
            const double dipFracHF = isDread ? 0.85 : 0.80;
            // Random alternating monopole sign (prevents coherent HF summation spike, Wright Ch. 8)
            const double mSign = (i % 2 == 0) ? -1.0 : 1.0;
            // Random 3D dipole axis with gentle front-hemisphere bias (+x)
            Vec3 dDir = {
                0.35 + 0.65 * (2.0 * nextRand01() - 1.0),
                2.0 * nextRand01() - 1.0,
                2.0 * nextRand01() - 1.0
            };
            addMode(f, zeta, mass, sv, nullptr, etaHF, dipFracHF, mSign, dDir, 0.0);
        }

        // Additional in-plane symmetric dipole energy-sink modes (Perry 2015 Ch. 5), kept last so
        // the bank loops can stop short of them while the coupling is off:
        //   - T(1,2)_1 (~368 Hz, anti-phase with 2nd internal air mode, eta ~ 0.12, low monopole)
        //   - Upper in-plane bridge-rocking sinks (860 Hz, 1120 Hz, eta ~ 0.03)
        nCore_ = static_cast<int>(modes_.size());
        {
            constexpr double rock[][4] = {
                {368.0, 0.80, 1.35, 0.12},
                {860.0, 0.90, 1.50, 0.03},
                {1120.0, 1.05, 1.80, 0.03},
            };
            for (const auto& r : rock) {
                double sv[kStdStrings], sh[kStdStrings];
                for (int s = 0; s < kStdStrings; ++s) {
                    double u = (s - 2.5) / 2.5;
                    sv[s] = 0.16 * u;
                    sh[s] = 1.0 - 0.16 * u * u;
                }
                const size_t before = modes_.size();
                addMode(r[0] * freqScale, r[1] * 0.01 * dampScale, r[2] * massScale,
                        sv, sh, r[3], 0.90, -1.0, {0.10, 0.85, 0.50}, 0.0);
                if (modes_.size() > before) modes_.back().hSink = true;
            }
        }

        computeBridgeMobilityParts();
        buildSoA();
        rebuildRadiationWeights();
        hGain_ = -1.0;
        setHorizontalCouplingGain(horizontalRocking ? 1.0 : 0.0);
        reset();
    }

    // In-plane (horizontal) bridge coupling gain in [0, 1]: scales the H saddle shapes of the
    // dipole modes and all saddle coupling of the in-plane sink modes. The modal state is
    // untouched (energy lives in q, v, not in phi), so changing the gain between steps keeps the
    // coupled system passive; at exactly 0 the H rows of G are exactly zero (6x6 fast path).
    // Allocation-free: O(modes x channels), cheap enough to call every step of a glide.
    void setHorizontalCouplingGain(double g) {
        g = std::clamp(g, 0.0, 1.0);
        if (g == hGain_) return;
        hGain_ = g;
        const double g2 = g * g;
        for (int i = 0; i < nCh_; ++i)
            for (int j = 0; j < nCh_; ++j)
                G_[i][j] = G0_[i][j] + g * G1_[i][j] + g2 * G2_[i][j];
        const int n = bank_.n;
        bank_.nActive = 0;
        for (int ch = 0; ch < nCh_; ++ch) {
            bool any = false;
            double* dst = bank_.phiT[ch].data();
            for (int i = 0; i < n; ++i) {
                const double scale = (modes_[i].hSink || ch >= nStr_) ? g : 1.0;
                dst[i] = modes_[i].phi[ch] * scale;
                any |= (dst[i] != 0.0);
            }
            if (any) bank_.activeCh[bank_.nActive++] = ch;
        }
        if (g > 0.0) sinkRinging_ = true;
        updateRunLength();
    }
    double horizontalCouplingGain() const { return hGain_; }

    // Reposition the two virtual microphones in 3D Perry coordinates (allocation-free).
    void setVirtualMics(Vec3 leftPos, Vec3 rightPos) {
        micL_ = leftPos;
        micR_ = rightPos;
        rebuildRadiationWeights();
    }

    void setVirtualMicPreset(VirtualMicPreset preset) {
        micPreset_ = preset;
        virtualMicPresetPositions(preset, micL_, micR_);
        rebuildRadiationWeights();
    }

    VirtualMicPreset micPreset() const { return micPreset_; }
    bool isHorizontalRocking() const { return hGain_ > 0.0; }
    Vec3 micLeft() const { return micL_; }
    Vec3 micRight() const { return micR_; }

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
        diffInPrevL_ = diffInPrevR_ = 0.0;
        diffOutPrevL_ = diffOutPrevR_ = 0.0;
        hpStateL_ = hpStateR_ = 0.0;
        hpPrevL_ = hpPrevR_ = 0.0;
        sinkRinging_ = hGain_ > 0.0;
        updateRunLength();
    }

    int numStrings() const { return nStr_; }
    int numBridgeChannels() const { return nCh_; }

    // Read-only access to the (2n x 2n used) symmetric positive semi-definite body mobility G_B
    const std::array<std::array<double, kMaxBridgeCh>, kMaxBridgeCh>& bridgeMobility() const {
        return G_;
    }

    // Phase 1: advance free body velocities and return the 2n-channel unconstrained bridge velocities v_B^{free}
    std::array<double, kMaxBridgeCh> prepareFreeVelocities() {
        std::array<double, kMaxBridgeCh> vFree{};
        lf_.prepareFree();
        for (int ch = 0; ch < nCh_; ++ch) {
            vFree[ch] += lf_.phi[ch] * lf_.vFree[0];
        }
        // Modal bank (structure-of-arrays, only channels with a nonzero mode shape)
        const int np = bank_.npRun;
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

    // Phase 2 (backward-compatible 3-arg overload with zero bridge-rocking torque)
    void finishStep(const std::array<double, kMaxBridgeCh>& fBridge,
                    double& outL, double& outR) {
        finishStep(fBridge, 0.0, outL, outR);
    }

    // Phase 2: apply solved 12-channel bridge forces + optional longitudinal saddle-height rocking
    // torque force fRockTotal (N, Carruth String Theory pp. 16-17), advance body state, and
    // synthesize 3D multipole pressure at virtual microphones (outL, outR).
    void finishStep(const std::array<double, kMaxBridgeCh>& fBridge,
                    double fRockTotal,
                    double& outL, double& outR) {
        // 1. Christensen-Vistisen Low-Frequency Triplet
        double fTopLF = 0.0;
        for (int ch = 0; ch < nCh_; ++ch) {
            fTopLF += lf_.phi[ch] * fBridge[ch];
        }
        lf_.finishStep(fTopLF);

        // Project LF displaced-source monopole & dipole onto Left and Right virtual mics
        const double lfDotL = lf_.lastDipAcc.x * uL_.x + lf_.lastDipAcc.y * uL_.y + lf_.lastDipAcc.z * uL_.z;
        const double lfDotR = lf_.lastDipAcc.x * uR_.x + lf_.lastDipAcc.y * uR_.y + lf_.lastDipAcc.z * uR_.z;
        const double lfAccL = invRL_ * (lf_.lastMonoAcc + invRL_ * lfDotL);
        const double lfDipL = (invRL_ * invCAir_) * lfDotL;
        const double lfAccR = invRR_ * (lf_.lastMonoAcc + invRR_ * lfDotR);
        const double lfDipR = (invRR_ * invCAir_) * lfDotR;

        // 2. Modal body bank: advance state and project 4-component multipole radiation
        double pAccL = 0.0, pDipL = 0.0, pAccR = 0.0, pDipR = 0.0;
        {
            const int np = bank_.npRun;
            double* fm = bank_.fm.data();
            std::fill(bank_.fm.begin(), bank_.fm.end(), 0.0);
            for (int c = 0; c < bank_.nActive; ++c) {
                const int ch = bank_.activeCh[c];
                msimd::axpy(fm, fBridge[ch], bank_.phiT[ch].data(), np);
            }
            if (fRockTotal != 0.0) {
                msimd::axpy(fm, fRockTotal, bank_.rock.data(), np);
            }
            double* v = bank_.v.data();
            double* q = bank_.q.data();
            const double* vf = bank_.vFree.data();
            const double* gm = bank_.gamma.data();
            const double halfDt = 0.5 * dt_;
            for (int i = 0; i < np; ++i) {
                const double vNew = vf[i] + gm[i] * fm[i];
                fm[i] = (vNew - v[i]) * fs_; // reuse fm[] as modal acceleration a_m(t)
                q[i] += halfDt * (v[i] + vNew);
                v[i] = vNew;
            }
            msimd::dot2(fm, bank_.radAccL.data(), bank_.radDipL.data(), np, pAccL, pDipL);
            msimd::dot2(fm, bank_.radAccR.data(), bank_.radDipR.data(), np, pAccR, pDipR);

            // Coupling faded out: the decoupled sink modes ring down on their own; once they are
            // inaudible (< 1e-24 J), park them at rest and stop stepping them.
            if (hGain_ == 0.0 && sinkRinging_) {
                double eSink = 0.0;
                for (int i = nCore_; i < bank_.n; ++i)
                    eSink += 0.5 * modes_[i].mass * v[i] * v[i] + 0.5 * modes_[i].k * q[i] * q[i];
                if (eSink < 1e-24) {
                    for (int i = nCore_; i < bank_.n; ++i) q[i] = v[i] = 0.0;
                    sinkRinging_ = false;
                    updateRunLength();
                }
            }
        }

        // 3. Combine monopole + near-field dipole with far-field dipole (bandlimited d/dt)
        const double totAccL = lfAccL + pAccL;
        const double totDipInL = lfDipL + pDipL;
        const double totDipOutL = diffB_ * (totDipInL - diffInPrevL_) + diffA_ * diffOutPrevL_;
        diffInPrevL_ = totDipInL;
        diffOutPrevL_ = totDipOutL;

        const double totAccR = lfAccR + pAccR;
        const double totDipInR = lfDipR + pDipR;
        const double totDipOutR = diffB_ * (totDipInR - diffInPrevR_) + diffA_ * diffOutPrevR_;
        diffInPrevR_ = totDipInR;
        diffOutPrevR_ = totDipOutR;

        // Calibrated acoustic scaling (matched to reference output RMS at default r ~ 0.5 m)
        const double rawL = 13.5 * (totAccL + totDipOutL);
        const double rawR = 13.5 * (totAccR + totDipOutR);

        // Gentle DC / subsonic blocker (25 Hz highpass)
        const double hpAlpha = 0.9983;
        hpStateL_ = hpAlpha * (hpStateL_ + rawL - hpPrevL_);
        hpPrevL_ = rawL;
        hpStateR_ = hpAlpha * (hpStateR_ + rawR - hpPrevR_);
        hpPrevR_ = rawR;

        outL = hpStateL_;
        outR = hpStateR_;
    }

    // Analytical radiation efficiency eta_m = (Pi_S + Pi_D) / P_m at resonance (Perry 2015)
    double modeRadiationEfficiency(size_t idx) const {
        if (idx >= modes_.size()) return 0.0;
        const auto& m = modes_[idx];
        const double rho = lf_.rhoAir;
        const double c = lf_.cAir;
        const double w = m.omega;
        const double etaS = (rho * w * m.g00 * m.g00) / (8.0 * kPi * c * m.mass * m.zeta);
        const double g1Sq = m.g1.x * m.g1.x + m.g1.y * m.g1.y + m.g1.z * m.g1.z;
        const double etaD = (rho * w * w * w * g1Sq) / (24.0 * kPi * c * c * c * m.mass * m.zeta);
        return etaS + etaD;
    }

    // Wright (1996, Table 8.1) high-frequency monopole residual sum: A_rad(T(1,1))/m_br + sum_k G00_k/m_k
    double monopoleResidualSum() const {
        // Approximate bridge effective mass of T(1,1)_2 (~0.080 kg classical, ~0.167 kg dreadnought)
        const double mT11 = (type_ == InstrumentType::AcousticDreadnought || type_ == InstrumentType::Acoustic12String) ? 0.167 : 0.080;
        double sum = lf_.radSP / mT11;
        for (size_t i = 0; i < numModes(); ++i) sum += modes_[i].g00 / modes_[i].mass;
        return sum;
    }

    const LowFreqTriplet& lowFreqTriplet() const { return lf_; }
    // Modes coupled to the bridge right now (the in-plane sink modes only while the gain > 0)
    size_t numModes() const { return hGain_ > 0.0 ? modes_.size() : static_cast<size_t>(nCore_); }
    const BodyMode& mode(size_t idx) const { return modes_[idx]; }

private:
    // G_B(g) = G0 + g G1 + g^2 G2, split by how many factors of the coupling gain g each entry
    // carries: V-V of the dipole modes (and the LF triplet) none, V-H one, H-H two; every entry
    // of an in-plane sink mode two.
    void computeBridgeMobilityParts() {
        for (int i = 0; i < kMaxBridgeCh; ++i)
            for (int j = 0; j < kMaxBridgeCh; ++j)
                G0_[i][j] = G1_[i][j] = G2_[i][j] = G_[i][j] = 0.0;

        double gLF = lf_.topMobility();
        for (int i = 0; i < nCh_; ++i)
            for (int j = 0; j < nCh_; ++j)
                G0_[i][j] += gLF * lf_.phi[i] * lf_.phi[j];

        for (const auto& m : modes_) {
            for (int i = 0; i < nCh_; ++i)
                for (int j = 0; j < nCh_; ++j) {
                    const double e = m.gamma * m.phi[i] * m.phi[j];
                    const int deg = m.hSink ? 2 : (i >= nStr_) + (j >= nStr_);
                    (deg == 0 ? G0_ : deg == 1 ? G1_ : G2_)[i][j] += e;
                }
        }
    }

    // Bank loops run over every mode while the sink modes are coupled or still ringing, else
    // only up to the (4-padded) core modes.
    void updateRunLength() {
        bank_.npRun = sinkRinging_ ? bank_.np : std::min(bank_.np, (nCore_ + 3) & ~3);
    }

    // Project 4-component multipole vectors (g00, g1) onto Left and Right 3D virtual microphones
    void rebuildRadiationWeights() {
        auto normalizeMic = [](Vec3 pos, double& invR, Vec3& u) {
            double r = std::sqrt(pos.x * pos.x + pos.y * pos.y + pos.z * pos.z);
            r = std::max(0.10, r);
            invR = 1.0 / r;
            u = {pos.x * invR, pos.y * invR, pos.z * invR};
        };
        normalizeMic(micL_, invRL_, uL_);
        normalizeMic(micR_, invRR_, uR_);
        invCAir_ = 1.0 / lf_.cAir;

        for (size_t i = 0; i < modes_.size(); ++i) {
            auto& m = modes_[i];
            const double dL = m.g1.x * uL_.x + m.g1.y * uL_.y + m.g1.z * uL_.z;
            const double dR = m.g1.x * uR_.x + m.g1.y * uR_.y + m.g1.z * uR_.z;
            // Exact time-domain multipole weights (Perry Eqs. 2.13, 2.16, 3.25-3.29):
            //   p(r, u, t) ~ (1/r) * [ (G00 + (G1.u)/r) * a(t) + ((G1.u)/c) * da/dt ]
            m.radAccL = invRL_ * (m.g00 + invRL_ * dL);
            m.radDipL = (invRL_ * invCAir_) * dL;
            m.radAccR = invRR_ * (m.g00 + invRR_ * dR);
            m.radDipR = (invRR_ * invCAir_) * dR;
            m.radL = m.radAccL;
            m.radR = m.radAccR;
            if (static_cast<int>(i) < bank_.n) {
                bank_.radAccL[i] = m.radAccL;
                bank_.radDipL[i] = m.radDipL;
                bank_.radAccR[i] = m.radAccR;
                bank_.radDipR[i] = m.radDipR;
            }
        }
    }

    // Structure-of-arrays copy of the modal bank for the per-sample loops (zero-padded to 4)
    void buildSoA() {
        const int n = static_cast<int>(modes_.size());
        const int np = (n + 3) & ~3;
        bank_.n = n;
        bank_.np = np;
        for (auto* vec : {&bank_.aV, &bank_.aQ, &bank_.gamma,
                          &bank_.radAccL, &bank_.radDipL, &bank_.radAccR, &bank_.radDipR,
                          &bank_.rock, &bank_.q, &bank_.v, &bank_.vFree, &bank_.fm})
            vec->assign(np, 0.0);
        bank_.nActive = 0;
        for (int ch = 0; ch < kMaxBridgeCh; ++ch) bank_.phiT[ch].assign(ch < nCh_ ? np : 0, 0.0);
        for (int ch = 0; ch < nCh_; ++ch) {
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
            bank_.rock[i] = modes_[i].rockCoupling;
        }
    }

    struct Bank {
        int n = 0, np = 0, npRun = 0;
        std::vector<double> aV, aQ, gamma;
        std::vector<double> radAccL, radDipL, radAccR, radDipR;
        std::vector<double> rock;
        std::vector<double> q, v, vFree, fm;
        std::array<std::vector<double>, kMaxBridgeCh> phiT;
        int activeCh[kMaxBridgeCh]{};
        int nActive = 0;
    };
    Bank bank_{};

    InstrumentType type_ = InstrumentType::ClassicalSpruce;
    double fs_ = 96000.0;
    double dt_ = 1.0 / 96000.0;
    double hGain_ = 0.0;     // in-plane bridge coupling gain (0 = rigid-H, 1 = full)
    int nCore_ = 0;          // modes before the in-plane sink modes
    bool sinkRinging_ = false;
    VirtualMicPreset micPreset_ = VirtualMicPreset::StudioStereo;
    LowFreqTriplet lf_{};
    std::vector<BodyMode> modes_;
    std::array<std::array<double, kMaxBridgeCh>, kMaxBridgeCh> G_{};
    std::array<std::array<double, kMaxBridgeCh>, kMaxBridgeCh> G0_{}, G1_{}, G2_{};
    int nStr_ = kStdStrings, nCh_ = 2 * kStdStrings;
    std::array<double, kMaxStrings> pos_{};

    // 3D virtual microphones
    Vec3 micL_{0.45, -0.05, 0.24};
    Vec3 micR_{0.45,  0.11, -0.14};
    Vec3 uL_{}, uR_{};
    double invRL_ = 2.0, invRR_ = 2.0, invCAir_ = 1.0 / 343.0;

    // Bandlimited bilinear differentiator for far-field dipole pressure
    double diffB_ = 0.0, diffA_ = 0.0;
    double diffInPrevL_ = 0.0, diffInPrevR_ = 0.0;
    double diffOutPrevL_ = 0.0, diffOutPrevR_ = 0.0;

    double hpStateL_ = 0.0, hpStateR_ = 0.0;
    double hpPrevL_ = 0.0, hpPrevR_ = 0.0;
};

} // namespace pg
