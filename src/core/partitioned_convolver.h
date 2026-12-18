#pragma once

// Zero-latency uniformly-partitioned convolution (roadmap 2.1a) and the user IR slot.
//
// Output y[n] = sum_k h[k] x[n-k] with no added delay:
//   * head: the first B taps run as a direct-form FIR every sample;
//   * tail: taps [B, B + P*B) run as P uniform partitions (overlap-save, FFT size 2B) through a
//     frequency-domain delay line. Partition p >= 1 only needs inputs up to the previous block,
//     so the whole next block of tail output is computed at each block boundary.
// Construction (prepare) allocates; process() does not.
//
// BodyIrSlot publishes kernels lock-free: the main thread builds a kernel and publishes its
// pointer; the audio thread adopts it behind a hazard pointer (so the main thread never frees a
// kernel the audio thread may still read), fading the old IR out and the new one in.

#include "fft.h"
#include "wav_reader.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <memory>
#include <string>
#include <vector>

namespace pg {

class PartitionedConvolver {
public:
    using cplx = std::complex<double>;
    static constexpr int kMaxChannels = 2;

    // irs: 1 (mono) or 2 (stereo) impulse responses sharing the same mono input
    void prepare(const std::vector<std::vector<double>>& irs, int blockSize = 128) {
        nCh_ = std::clamp(static_cast<int>(irs.size()), 1, kMaxChannels);
        B_ = Fft::nextPow2(std::max(8, blockSize));
        size_t len = 0;
        for (int c = 0; c < nCh_; ++c) len = std::max(len, irs[c].size());
        len = std::max<size_t>(len, 1);
        P_ = static_cast<int>((len > static_cast<size_t>(B_)) ? (len - B_ + B_ - 1) / B_ : 0);
        nb_ = B_ + 1;
        fft_.init(2 * B_);
        work_.assign(2 * B_, cplx(0.0, 0.0));
        for (int c = 0; c < nCh_; ++c) {
            head_[c].assign(B_, 0.0);
            for (int k = 0; k < B_ && k < static_cast<int>(irs[c].size()); ++k) head_[c][k] = irs[c][k];
            parts_[c].assign(static_cast<size_t>(P_) * nb_, cplx(0.0, 0.0));
            for (int p = 0; p < P_; ++p) {
                std::fill(work_.begin(), work_.end(), cplx(0.0, 0.0));
                for (int k = 0; k < B_; ++k) {
                    const size_t idx = static_cast<size_t>(p + 1) * B_ + k;
                    if (idx < irs[c].size()) work_[k] = irs[c][idx];
                }
                fft_.forward(work_.data());
                std::copy(work_.begin(), work_.begin() + nb_, parts_[c].begin() + static_cast<size_t>(p) * nb_);
            }
            tailOut_[c].assign(B_, 0.0);
        }
        hist_.assign(2 * B_, 0.0);
        prevBlock_.assign(B_, 0.0);
        curBlock_.assign(B_, 0.0);
        fdl_.assign(static_cast<size_t>(std::max(P_, 1)) * nb_, cplx(0.0, 0.0));
        acc_.assign(nb_, cplx(0.0, 0.0));
        irLen_ = len;
        reset();
    }

    void reset() {
        std::fill(hist_.begin(), hist_.end(), 0.0);
        std::fill(prevBlock_.begin(), prevBlock_.end(), 0.0);
        std::fill(curBlock_.begin(), curBlock_.end(), 0.0);
        std::fill(fdl_.begin(), fdl_.end(), cplx(0.0, 0.0));
        for (int c = 0; c < nCh_; ++c) std::fill(tailOut_[c].begin(), tailOut_[c].end(), 0.0);
        pos_ = 0;
        histW_ = 0;
        fdlPos_ = 0;
    }

    // One sample in, nCh outputs (out[1] = out[0] for a mono IR). Allocation-free.
    void process(double x, double* out) {
        // Head FIR over the last B inputs (ring of B written twice -> contiguous window)
        hist_[histW_] = x;
        hist_[histW_ + B_] = x;
        const double* win = hist_.data() + histW_ + 1; // oldest .. newest (win[B-1] = x)
        for (int c = 0; c < nCh_; ++c) {
            const double* h = head_[c].data();
            double y = 0.0;
            for (int k = 0; k < B_; ++k) y += h[k] * win[B_ - 1 - k];
            out[c] = y + tailOut_[c][pos_];
        }
        if (nCh_ == 1) out[1] = out[0];
        histW_ = (histW_ + 1 == B_) ? 0 : histW_ + 1;

        curBlock_[pos_] = x;
        if (++pos_ == B_) {
            pos_ = 0;
            if (P_ > 0) blockBoundary();
            std::swap(prevBlock_, curBlock_);
        }
    }

    int blockSize() const { return B_; }
    int partitions() const { return P_; }
    int channels() const { return nCh_; }
    size_t irLength() const { return irLen_; }

private:
    void blockBoundary() {
        // X_j = FFT([previous block, block just completed])
        for (int k = 0; k < B_; ++k) { work_[k] = prevBlock_[k]; work_[B_ + k] = curBlock_[k]; }
        fft_.forward(work_.data());
        std::copy(work_.begin(), work_.begin() + nb_, fdl_.begin() + static_cast<size_t>(fdlPos_) * nb_);
        // Next block's tail: sum_{p=1..P} H_p X_{j+1-p}  (partition index p-1 pairs with slot j-(p-1))
        for (int c = 0; c < nCh_; ++c) {
            std::fill(acc_.begin(), acc_.end(), cplx(0.0, 0.0));
            for (int p = 0; p < P_; ++p) {
                int slot = fdlPos_ - p;
                if (slot < 0) slot += P_;
                const cplx* X = fdl_.data() + static_cast<size_t>(slot) * nb_;
                const cplx* H = parts_[c].data() + static_cast<size_t>(p) * nb_;
                for (int k = 0; k < nb_; ++k) acc_[k] += H[k] * X[k];
            }
            for (int k = 0; k < nb_; ++k) work_[k] = acc_[k];
            for (int k = 1; k < B_; ++k) work_[2 * B_ - k] = std::conj(acc_[k]);
            fft_.inverse(work_.data());
            for (int k = 0; k < B_; ++k) tailOut_[c][k] = work_[B_ + k].real();
        }
        fdlPos_ = (fdlPos_ + 1 == P_) ? 0 : fdlPos_ + 1;
    }

    int nCh_ = 1, B_ = 128, P_ = 0, nb_ = 129;
    size_t irLen_ = 0;
    Fft fft_;
    std::vector<double> head_[kMaxChannels];
    std::vector<cplx> parts_[kMaxChannels];
    std::vector<double> tailOut_[kMaxChannels];
    std::vector<double> hist_, prevBlock_, curBlock_;
    std::vector<cplx> fdl_, acc_, work_;
    int pos_ = 0, histW_ = 0, fdlPos_ = 0;
};

// Loading guardrails for user IRs (roadmap 2.1a): trim, high-pass and fade so room slapback and
// subsonic drift (Harriman's Dobro/banjo artefacts) do not muddy the dry synthesis.
struct IrPrepOptions {
    double maxLengthSec = 1.0;   // truncate after this
    double fadeOutSec = 0.05;    // half-Hann fade at the (truncated) end
    double highpassHz = 30.0;    // 2nd-order Butterworth high-pass (0 = off)
    double trimLeadingDb = -50.0;// drop leading samples below this (re peak), keeping 1 ms pre-roll
    bool normalize = true;       // unit total energy (the engine then applies its own scale)
};

// Shared IR conditioning (used by the slot and by tools/ir_tool)
inline void conditionIr(std::vector<std::vector<double>>& ch, double fs, const IrPrepOptions& o) {
    if (ch.empty() || ch[0].empty()) return;
    const size_t n0 = ch[0].size();
    // 1. Leading-silence trim (common offset across channels keeps the stereo image)
    if (o.trimLeadingDb < 0.0) {
        double peak = 0.0;
        for (auto& c : ch) for (double v : c) peak = std::max(peak, std::abs(v));
        const double thr = peak * std::pow(10.0, o.trimLeadingDb / 20.0);
        size_t first = n0;
        for (auto& c : ch)
            for (size_t i = 0; i < c.size(); ++i) if (std::abs(c[i]) > thr) { first = std::min(first, i); break; }
        const size_t preRoll = static_cast<size_t>(1.0e-3 * fs);
        const size_t cut = (first > preRoll && first < n0) ? first - preRoll : 0;
        if (cut > 0) for (auto& c : ch) c.erase(c.begin(), c.begin() + static_cast<long>(std::min(cut, c.size())));
    }
    // 2. High-pass (bilinear 2nd-order Butterworth)
    if (o.highpassHz > 0.0 && o.highpassHz < 0.45 * fs) {
        const double w0 = 6.283185307179586 * o.highpassHz / fs;
        const double cw = std::cos(w0), alpha = std::sin(w0) / (2.0 * 0.70710678118654752);
        const double a0 = 1.0 + alpha;
        const double b0 = (1.0 + cw) * 0.5 / a0, b1 = -(1.0 + cw) / a0, b2 = b0;
        const double a1 = -2.0 * cw / a0, a2 = (1.0 - alpha) / a0;
        for (auto& c : ch) {
            double z1 = 0.0, z2 = 0.0;
            for (double& v : c) {
                const double y = b0 * v + z1;
                z1 = b1 * v - a1 * y + z2;
                z2 = b2 * v - a2 * y;
                v = y;
            }
        }
    }
    // 3. Truncate + half-Hann fade-out
    const size_t maxLen = static_cast<size_t>(std::max(1.0, o.maxLengthSec * fs));
    for (auto& c : ch) if (c.size() > maxLen) c.resize(maxLen);
    const size_t fade = static_cast<size_t>(std::max(0.0, o.fadeOutSec * fs));
    for (auto& c : ch) {
        const size_t n = c.size(), f = std::min(fade, n);
        for (size_t i = 0; i < f; ++i) {
            const double t = static_cast<double>(i + 1) / (f + 1); // 0..1 towards the end
            c[n - f + i] *= 0.5 * (1.0 + std::cos(3.1415926535897932 * t));
        }
    }
    // 4. Unit energy (summed over channels)
    if (o.normalize) {
        double e = 0.0;
        for (auto& c : ch) for (double v : c) e += v * v;
        if (e > 1e-300) {
            const double g = 1.0 / std::sqrt(e / ch.size());
            for (auto& c : ch) for (double& v : c) v *= g;
        }
    }
}

// The engine's user IR slot (mic/piezo transfer filter, Harriman's method, regularized offline).
class BodyIrSlot {
public:
    struct Kernel {
        PartitionedConvolver conv;
        double fs = 0.0;
        std::string name;
    };

    BodyIrSlot() = default;
    BodyIrSlot(const BodyIrSlot&) = delete;
    BodyIrSlot& operator=(const BodyIrSlot&) = delete;
    ~BodyIrSlot() {
        for (auto* k : owned_) delete k;
    }

    // ---- main thread -------------------------------------------------------------------
    // Load a WAV (mono or stereo, any rate), condition it and publish it for hostFs.
    bool loadWav(const std::string& path, double hostFs, const IrPrepOptions& opt = {}, std::string* err = nullptr) {
        WavData w;
        if (!readWav(path, w, err)) return false;
        std::vector<std::vector<double>> ch;
        for (size_t c = 0; c < std::min<size_t>(2, w.channels.size()); ++c) ch.push_back(std::move(w.channels[c]));
        std::string name = path;
        const size_t slash = name.find_last_of("/\\");
        if (slash != std::string::npos) name = name.substr(slash + 1);
        rawPath_ = path;
        return loadSamples(std::move(ch), w.sampleRate, hostFs, opt, name);
    }

    // Publish raw IR samples recorded at fsIr (resampled to hostFs, then conditioned)
    bool loadSamples(std::vector<std::vector<double>> ch, double fsIr, double hostFs,
                     const IrPrepOptions& opt = {}, const std::string& name = "IR") {
        if (ch.empty() || ch[0].empty() || hostFs <= 0.0 || fsIr <= 0.0) return false;
        raw_ = ch;
        rawFs_ = fsIr;
        rawOpt_ = opt;
        rawName_ = name;
        return publishFromRaw(hostFs);
    }

    // Re-prepare the kept raw IR for a new host rate (plugin activate at another rate)
    bool prepareForRate(double hostFs) {
        if (raw_.empty()) return false;
        const Kernel* cur = published_.load();
        if (cur && std::abs(cur->fs - hostFs) < 1e-6) return true;
        return publishFromRaw(hostFs);
    }

    void clear() {
        raw_.clear();
        rawPath_.clear();
        rawName_.clear();
        published_.store(nullptr);
        collect();
    }

    bool hasIr() const { return published_.load() != nullptr; }
    size_t ownedKernels() const { return owned_.size(); } // main thread (tests)
    const std::string& path() const { return rawPath_; }
    const std::string& name() const { return rawName_; }

    // Free kernels the audio thread can no longer reach
    void collect() {
        const Kernel* pub = published_.load();
        const Kernel* haz = hazard_.load();
        for (size_t i = 0; i < owned_.size();) {
            Kernel* k = owned_[i];
            if (k != pub && k != haz) { delete k; owned_.erase(owned_.begin() + static_cast<long>(i)); }
            else ++i;
        }
    }

    // ---- audio thread ------------------------------------------------------------------
    // Returns false (out untouched) when no usable IR is active and none is fading.
    bool process(double x, double hostFs, double& outL, double& outR) {
        Kernel* pub = published_.load(std::memory_order_acquire);
        if (pub != cur_ && fadeDir_ >= 0) fadeDir_ = -1;       // new IR waiting: fade the old one out
        if (fadeDir_ < 0 && (cur_ == nullptr || fade_ <= 0.0)) { // old one silent: adopt the new one
            Kernel* k;
            do { k = published_.load(); hazard_.store(k); } while (published_.load() != k);
            cur_ = k;
            if (cur_) cur_->conv.reset();
            fadeDir_ = 1;
            fade_ = 0.0;
        }
        if (!cur_ || std::abs(cur_->fs - hostFs) > 1e-6) { fade_ = 0.0; return false; }
        double y[2];
        cur_->conv.process(x, y);
        fade_ = std::clamp(fade_ + fadeDir_ * (1.0 / (kFadeSec * hostFs)), 0.0, 1.0);
        const double g = fade_ * fade_ * (3.0 - 2.0 * fade_);
        outL = g * y[0];
        outR = g * y[1];
        return true;
    }
    // Audio-thread reset (zeroes the active kernel's history; no allocation)
    void resetState() { if (cur_) cur_->conv.reset(); }
    // Gain of the active kernel's fade (diagnostics/tests)
    double fadeGain() const { return fade_; }

    static constexpr double kFadeSec = 0.02;

private:
    bool publishFromRaw(double hostFs) {
        auto* k = new Kernel();
        std::vector<std::vector<double>> ch;
        for (auto& c : raw_) ch.push_back(resampleSinc(c, rawFs_, hostFs));
        conditionIr(ch, hostFs, rawOpt_);
        k->conv.prepare(ch, 128);
        k->fs = hostFs;
        k->name = rawName_;
        owned_.push_back(k);
        published_.store(k);
        collect();
        return true;
    }

    std::atomic<Kernel*> published_{nullptr};
    std::atomic<Kernel*> hazard_{nullptr};
    std::vector<Kernel*> owned_;                 // main thread only
    std::vector<std::vector<double>> raw_;       // main thread only
    double rawFs_ = 0.0;
    IrPrepOptions rawOpt_{};
    std::string rawPath_, rawName_;
    // audio thread only
    Kernel* cur_ = nullptr;
    double fade_ = 0.0;
    int fadeDir_ = 1;
};

} // namespace pg
