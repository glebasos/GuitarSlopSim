#pragma once

// Minimal radix-2 complex FFT (double precision) for the partitioned convolver and the offline
// IR tools. init() allocates (twiddles + bit-reversal table); forward()/inverse() do not.

#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

namespace pg {

class Fft {
public:
    using cplx = std::complex<double>;

    // n must be a power of two >= 2
    void init(int n) {
        n_ = n;
        log2n_ = 0;
        while ((1 << log2n_) < n) ++log2n_;
        tw_.resize(static_cast<size_t>(n / 2));
        const double kTwoPiLocal = 6.283185307179586476925286766559;
        for (int k = 0; k < n / 2; ++k)
            tw_[k] = cplx(std::cos(kTwoPiLocal * k / n), -std::sin(kTwoPiLocal * k / n));
        rev_.resize(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            int r = 0;
            for (int b = 0; b < log2n_; ++b) if (i & (1 << b)) r |= 1 << (log2n_ - 1 - b);
            rev_[i] = r;
        }
    }
    int size() const { return n_; }

    // In-place forward DFT: X[k] = sum x[n] e^{-i 2 pi k n / N}
    void forward(cplx* d) const { transform(d, false); }
    // In-place inverse DFT including the 1/N scale
    void inverse(cplx* d) const {
        transform(d, true);
        const double s = 1.0 / n_;
        for (int i = 0; i < n_; ++i) d[i] *= s;
    }

    static int nextPow2(int n) { int p = 1; while (p < n) p <<= 1; return p; }

private:
    void transform(cplx* d, bool inv) const {
        for (int i = 0; i < n_; ++i) {
            const int r = rev_[i];
            if (r > i) std::swap(d[i], d[r]);
        }
        for (int len = 2; len <= n_; len <<= 1) {
            const int half = len >> 1;
            const int step = n_ / len;
            for (int i = 0; i < n_; i += len) {
                for (int k = 0; k < half; ++k) {
                    cplx w = tw_[k * step];
                    if (inv) w = std::conj(w);
                    const cplx a = d[i + k];
                    const cplx b = d[i + k + half] * w;
                    d[i + k] = a + b;
                    d[i + k + half] = a - b;
                }
            }
        }
    }

    int n_ = 0, log2n_ = 0;
    std::vector<cplx> tw_;
    std::vector<int> rev_;
};

} // namespace pg
