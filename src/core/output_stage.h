#pragma once

#include "guitar_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace pg {

// ============================================================================================
// Everything between the instrument and the sound card, shared by the app, the CLAP plugin and
// the offline tools.
//
//   Electric, Line Out : the jack voltage, scaled to full scale and nothing else. It is what an
//                        audio interface's Hi-Z input records, so amp sims see the level they
//                        were built for. Strictly linear: no saturation, EQ, room or limiter.
//   Electric, Amp      : the same voltage into a small tube-style amp with tone stack and 12"
//                        cabinet, for playing without other software.
//   Acoustic           : the microphones.
//   Room               : early reflections and a short tail (amp and microphones only).
//
// The dry DI is always available from di(), whatever is being monitored (jack voltage, or the
// under-saddle piezo for acoustics). process() never allocates.
// ============================================================================================

enum class ElectricOutput : uint8_t { LineOut = 0, Amp = 1 };

namespace outstage {

struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void reset() { z1 = z2 = 0.0; }
    double process(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void set(double B0, double B1, double B2, double A0, double A1, double A2) {
        b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
    }
    // RBJ audio-EQ cookbook sections
    void lowpass(double fs, double f, double q) {
        const double w = kTwoPi * std::min(f, 0.45 * fs) / fs, c = std::cos(w), a = std::sin(w) / (2 * q);
        set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + a, -2 * c, 1 - a);
    }
    void highpass(double fs, double f, double q) {
        const double w = kTwoPi * f / fs, c = std::cos(w), a = std::sin(w) / (2 * q);
        set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + a, -2 * c, 1 - a);
    }
    void peak(double fs, double f, double q, double dB) {
        const double w = kTwoPi * std::min(f, 0.45 * fs) / fs, c = std::cos(w), a = std::sin(w) / (2 * q);
        const double A = std::pow(10.0, dB / 40.0);
        set(1 + a * A, -2 * c, 1 - a * A, 1 + a / A, -2 * c, 1 - a / A);
    }
    void shelf(double fs, double f, double dB, bool high) {
        const double w = kTwoPi * std::min(f, 0.45 * fs) / fs, c = std::cos(w), s = std::sin(w);
        const double A = std::pow(10.0, dB / 40.0), a = s / std::sqrt(2.0), r = 2.0 * std::sqrt(A) * a;
        const double g = high ? -1.0 : 1.0;
        set(A * ((A + 1) - g * (A - 1) * c + r), g * 2 * A * ((A - 1) - g * (A + 1) * c), A * ((A + 1) - g * (A - 1) * c - r),
            (A + 1) + g * (A - 1) * c + r, -g * 2 * ((A - 1) + g * (A + 1) * c), (A + 1) + g * (A - 1) * c - r);
    }
};

// 31-tap half-band FIR for the 2x oversampled amp stages (-60 dB stop band)
class HalfBand {
public:
    HalfBand() {
        double sum = 0.0;
        for (int i = 0; i < kN; ++i) {
            const int k = i - kN / 2;
            const double sinc = (k == 0) ? 0.5 : std::sin(0.5 * kPi * k) / (kPi * k);
            const double w = 0.42 + 0.5 * std::cos(kTwoPi * k / (kN + 1)) + 0.08 * std::cos(2.0 * kTwoPi * k / (kN + 1));
            h_[i] = sinc * w;
            sum += h_[i];
        }
        for (auto& h : h_) h /= sum;
    }
    void reset() { x_.fill(0.0); pos_ = 0; }
    void push(double v) { pos_ = (pos_ + 1) % kN; x_[pos_] = x_[pos_ + kN] = v; }
    double out() const {
        double y = 0.0;
        const double* p = &x_[pos_ + 1]; // oldest .. newest
        for (int i = 0; i < kN; ++i) y += h_[i] * p[i];
        return y;
    }

private:
    static constexpr int kN = 31;
    std::array<double, kN> h_{};
    std::array<double, 2 * kN + 1> x_{};
    int pos_ = 0;
};

// Triode-like stage: tanh with a bias offset (even harmonics), first-order antiderivative
// anti-aliasing (Parker et al. 2016)
class TubeStage {
public:
    explicit TubeStage(double bias = 0.0) : bias_(bias) {}
    void reset() { x1_ = bias_; F1_ = logCosh(bias_); }
    double process(double x) {
        x += bias_;
        const double F = logCosh(x), d = x - x1_;
        const double y = (std::abs(d) > 1e-5) ? (F - F1_) / d : std::tanh(0.5 * (x + x1_));
        x1_ = x;
        F1_ = F;
        return y - std::tanh(bias_);
    }

private:
    static double logCosh(double x) { const double a = std::abs(x); return a + std::log1p(std::exp(-2.0 * a)) - 0.6931471805599453; }
    double bias_ = 0.0, x1_ = 0.0, F1_ = 0.0;
};

// Clean-to-crunch combo: input coupling, two triode stages around a tone stack, push-pull power
// stage, open-back 12" speaker. A voicing, not a circuit model of one particular amp.
class TubeAmp {
public:
    void init(double fs) {
        fs_ = fs;
        inHp_.highpass(2 * fs, 35.0, 0.707);
        bright_.shelf(2 * fs, 1800.0, 3.0, true);
        midHp_.highpass(2 * fs, 60.0, 0.6);
        powerHp_.highpass(2 * fs, 30.0, 0.707);
        // Speaker: cone resonance, box dip, cone-breakup presence, steep roll-off above 5 kHz
        cab_[0].highpass(fs, 78.0, 1.1);
        cab_[1].peak(fs, 115.0, 1.2, 2.5);
        cab_[2].peak(fs, 420.0, 0.9, -3.5);
        cab_[3].peak(fs, 2500.0, 1.1, 5.0);
        cab_[4].lowpass(fs, 5200.0, 0.85);
        cab_[5].lowpass(fs, 6200.0, 0.62);
        setTone(bass_, mid_, treble_);
        setGain(gain_);
        reset();
    }
    void reset() {
        for (Biquad* b : {&inHp_, &bright_, &midHp_, &powerHp_, &low_, &midB_, &high_}) b->reset();
        for (auto& c : cab_) c.reset();
        up_.reset(); down_.reset();
        v1_.reset(); v2_.reset(); pw_.reset();
        drive_ = driveT_;
    }
    void setGain(double g01) {
        gain_ = std::clamp(g01, 0.0, 1.0);
        driveT_ = 0.55 * std::pow(10.0, 1.75 * gain_); // 0.55 .. 31 (35 dB)
    }
    void setTone(double bass, double mid, double treble) {
        bass_ = std::clamp(bass, 0.0, 1.0); mid_ = std::clamp(mid, 0.0, 1.0); treble_ = std::clamp(treble, 0.0, 1.0);
        const double f2 = 2 * fs_;
        low_.shelf(f2, 160.0, 20.0 * (bass_ - 0.5), false);
        midB_.peak(f2, 550.0, 0.7, 16.0 * (mid_ - 0.65)); // the scoop of a passive tone stack at noon
        high_.shelf(f2, 2200.0, 20.0 * (treble_ - 0.5), true);
    }
    double process(double volts) {
        drive_ += 0.002 * (driveT_ - drive_);
        double y = 0.0;
        for (int os = 0; os < 2; ++os) {
            up_.push(os == 0 ? 2.0 * volts : 0.0);
            double x = bright_.process(inHp_.process(up_.out()));
            x = v1_.process(1.6 * drive_ * x);
            x = midHp_.process(high_.process(midB_.process(low_.process(x))));
            x = v2_.process((0.9 + 0.05 * drive_) * x);
            x = powerHp_.process(x);
            x = pw_.process(1.15 * x);
            down_.push(x);
            if (os == 0) y = down_.out();
        }
        for (auto& c : cab_) y = c.process(y);
        // The tubes compress as they are driven; this evens out the rest, so that turning up
        // Gain changes the sound more than the volume
        return y * 0.36 / std::pow(std::max(0.2, drive_), 0.17);
    }

private:
    double fs_ = 48000.0;
    double gain_ = 0.30, bass_ = 0.5, mid_ = 0.5, treble_ = 0.5;
    double drive_ = 1.0, driveT_ = 1.0;
    Biquad inHp_, bright_, midHp_, powerHp_, low_, midB_, high_;
    std::array<Biquad, 6> cab_{};
    HalfBand up_, down_;
    TubeStage v1_{0.18}, v2_{-0.12}, pw_{0.0};
};

// Small treated room: six early reflections per side and a 4-line feedback delay network
// (RT60 ~0.45 s, faster at high frequencies)
class Room {
public:
    void init(double fs) {
        static constexpr double kErMsL[kEr] = {7.1, 11.3, 17.9, 23.5, 31.7, 41.9};
        static constexpr double kErMsR[kEr] = {8.3, 13.1, 16.7, 26.3, 34.1, 39.7};
        static constexpr double kFdnMs[4] = {29.3, 37.1, 41.3, 47.9};
        buf_.assign(static_cast<size_t>(0.05 * fs) + 2, 0.0);
        for (int i = 0; i < kEr; ++i) {
            erL_[i] = static_cast<int>(kErMsL[i] * 1e-3 * fs);
            erR_[i] = static_cast<int>(kErMsR[i] * 1e-3 * fs);
            g_[i] = 0.5 * std::pow(0.74, i) * ((i & 1) ? -1.0 : 1.0);
        }
        for (int i = 0; i < 4; ++i) {
            line_[i].assign(std::max<size_t>(8, static_cast<size_t>(kFdnMs[i] * 1e-3 * fs)), 0.0);
            fb_[i] = std::pow(10.0, -3.0 * kFdnMs[i] * 1e-3 / 0.45);
        }
        damp_ = 1.0 - std::exp(-kTwoPi * 3800.0 / fs);
        hp_ = 1.0 - std::exp(-kTwoPi * 120.0 / fs);
        reset();
    }
    void reset() {
        std::fill(buf_.begin(), buf_.end(), 0.0);
        for (auto& l : line_) std::fill(l.begin(), l.end(), 0.0);
        pos_ = 0;
        for (int i = 0; i < 4; ++i) { at_[i] = 0; lp_[i] = 0.0; }
        hpZ_ = erLp_[0] = erLp_[1] = 0.0;
    }
    void process(double in, double& l, double& r) {
        hpZ_ += hp_ * (in - hpZ_);
        const double x = in - hpZ_; // no boom: the room adds nothing below ~120 Hz
        buf_[pos_] = x;
        double eL = 0.0, eR = 0.0;
        for (int i = 0; i < kEr; ++i) { eL += g_[i] * tap(erL_[i]); eR += g_[i] * tap(erR_[i]); }
        erLp_[0] += 0.55 * (eL - erLp_[0]);
        erLp_[1] += 0.55 * (eR - erLp_[1]);
        double o[4], sum = 0.0;
        for (int i = 0; i < 4; ++i) {
            lp_[i] += damp_ * (line_[i][at_[i]] - lp_[i]);
            o[i] = lp_[i] * fb_[i];
            sum += o[i];
        }
        const double feed = 0.35 * tap(erL_[1]);
        for (int i = 0; i < 4; ++i) { // Householder feedback matrix I - 1/2 (energy preserving)
            line_[i][at_[i]] = o[i] - 0.5 * sum + feed;
            if (++at_[i] >= line_[i].size()) at_[i] = 0;
        }
        if (++pos_ >= buf_.size()) pos_ = 0;
        l = erLp_[0] + 0.6 * (o[0] - o[2]);
        r = erLp_[1] + 0.6 * (o[1] - o[3]);
    }

private:
    static constexpr int kEr = 6;
    double tap(int d) const {
        const size_t n = buf_.size();
        return buf_[(pos_ + n - static_cast<size_t>(d)) % n];
    }
    std::vector<double> buf_{std::vector<double>(4, 0.0)};
    std::array<std::vector<double>, 4> line_{std::vector<double>(8, 0.0), std::vector<double>(8, 0.0),
                                             std::vector<double>(8, 0.0), std::vector<double>(8, 0.0)};
    std::array<int, kEr> erL_{}, erR_{};
    std::array<double, kEr> g_{};
    std::array<size_t, 4> at_{};
    std::array<double, 4> lp_{}, fb_{};
    double damp_ = 0.4, hp_ = 0.01, hpZ_ = 0.0, erLp_[2]{};
    size_t pos_ = 0;
};

} // namespace outstage

class OutputStage {
public:
    // Line Out calibration: 0 dBFS = 12.2 dBu = 4.46 V peak, the Hi-Z full scale of common
    // interfaces that amp-sim makers calibrate to. Change it with the trim, not here.
    static constexpr double kLineFullScaleVolts = 4.46;
    static constexpr double kMinTrimDb = -12.0, kMaxTrimDb = 24.0;
    static constexpr double kAcousticGain = 0.0045;   // microphone units -> full scale
    static constexpr double kPiezoFullScaleN = 12.0;  // saddle force at DI full scale

    void init(double fs) {
        fs_ = fs;
        amp_.init(fs);
        room_.init(fs);
        k_ = 1.0 - std::exp(-1.0 / (0.012 * fs));
        reset();
    }
    void reset() {
        amp_.reset();
        room_.reset();
        mix_ = mixT_; trim_ = trimT_; master_ = masterT_; roomAmt_ = roomT_;
        di_ = 0.0;
    }
    void setElectricOutput(ElectricOutput o) { mode_ = o; mixT_ = (o == ElectricOutput::Amp) ? 1.0 : 0.0; }
    ElectricOutput electricOutput() const { return mode_; }
    void setLineTrimDb(double dB) { trimT_ = std::pow(10.0, std::clamp(dB, kMinTrimDb, kMaxTrimDb) / 20.0); }
    void setAmp(double gain, double bass, double mid, double treble) { amp_.setGain(gain); amp_.setTone(bass, mid, treble); }
    void setRoom(double amount01) { roomT_ = std::clamp(amount01, 0.0, 1.0); }
    // Listening level of the main output. Also applies in Line Out mode (it is a plain gain),
    // never to di().
    void setMasterDb(double dB) { masterT_ = std::pow(10.0, std::clamp(dB, -60.0, 18.0) / 20.0); }

    // l, r: GuitarEngine::stepHostSample output of this sample -> main output, full scale = 1
    void process(const GuitarEngine& engine, double l, double r, double& outL, double& outR) {
        trim_ += k_ * (trimT_ - trim_);
        master_ += k_ * (masterT_ - master_);
        roomAmt_ += k_ * (roomT_ - roomAmt_);
        mix_ += k_ * (mixT_ - mix_);
        if (std::abs(mix_ - mixT_) < 1e-6) mix_ = mixT_; // land exactly: Line Out is then bit-linear
        if (std::abs(trim_ - trimT_) < 1e-9) trim_ = trimT_;
        if (std::abs(master_ - masterT_) < 1e-9) master_ = masterT_;

        double wetL = 0.0, wetR = 0.0, line = 0.0;
        if (engine.isElectric()) {
            const double v = engine.lastJackVolts();
            di_ = v / kLineFullScaleVolts * trim_;
            line = (1.0 - mix_) * di_;
            if (mix_ > 0.0) {
                const double a = amp_.process(v);
                addRoom(a, a, wetL, wetR);
                wetL *= mix_; wetR *= mix_;
            }
        } else {
            di_ = engine.lastPiezoForce() / kPiezoFullScaleN * trim_;
            addRoom(l * kAcousticGain, r * kAcousticGain, wetL, wetR);
        }
        // The safety knee sits on the amp / microphone path only
        outL = line * master_ + knee(wetL * master_);
        outR = line * master_ + knee(wetR * master_);
    }
    // Dry direct signal of the last sample (0 dBFS = kLineFullScaleVolts at 0 dB trim)
    double di() const { return di_; }

    // Exactly linear up to -2.5 dBFS, then bends smoothly toward 1.0
    static double knee(double x) {
        constexpr double t = 0.75;
        const double a = std::abs(x);
        return (a <= t) ? x : std::copysign(t + (1.0 - t) * std::tanh((a - t) / (1.0 - t)), x);
    }

private:
    void addRoom(double dl, double dr, double& oL, double& oR) {
        double rl = 0.0, rr = 0.0;
        if (roomAmt_ > 1e-5) room_.process(0.5 * (dl + dr), rl, rr);
        oL = dl + roomAmt_ * rl;
        oR = dr + roomAmt_ * rr;
    }

    double fs_ = 48000.0, k_ = 0.002;
    ElectricOutput mode_ = ElectricOutput::Amp;
    double mix_ = 1.0, mixT_ = 1.0;
    double trim_ = 1.0, trimT_ = 1.0;
    double master_ = 1.0, masterT_ = 1.0;
    double roomAmt_ = 0.25, roomT_ = 0.25;
    double di_ = 0.0;
    outstage::TubeAmp amp_;
    outstage::Room room_;
};

} // namespace pg
