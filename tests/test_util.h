#pragma once

// Shared FFT / peak helpers for the verification executables.

#include "core/guitar_types.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace pgtest {

inline void fft(std::vector<std::complex<double>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = -pg::kTwoPi / static_cast<double>(len);
        const std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (size_t j = 0; j < len / 2; ++j) {
                auto u = a[i + j];
                auto v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

// Hann-windowed, zero-padded magnitude spectrum (bins 0..N/2)
inline std::vector<double> magSpectrum(const std::vector<double>& x, size_t& nOut) {
    size_t N = 1;
    while (N < x.size()) N <<= 1;
    std::vector<std::complex<double>> buf(N, {0.0, 0.0});
    for (size_t i = 0; i < x.size(); ++i) {
        const double win = 0.5 * (1.0 - std::cos(pg::kTwoPi * i / static_cast<double>(x.size() - 1)));
        buf[i] = {x[i] * win, 0.0};
    }
    fft(buf);
    std::vector<double> mag(N / 2 + 1);
    for (size_t k = 0; k <= N / 2; ++k) mag[k] = std::abs(buf[k]);
    nOut = N;
    return mag;
}

// Peak frequency in [expected - window, expected + window] with log-parabolic interpolation
inline double findPeakHz(const std::vector<double>& x, double fs, double expectedHz, double windowHz) {
    size_t N = 0;
    const auto mag = magSpectrum(x, N);
    const double df = fs / static_cast<double>(N);
    const size_t kMin = static_cast<size_t>(std::max(1.0, std::floor((expectedHz - windowHz) / df)));
    const size_t kMax = static_cast<size_t>(std::min(static_cast<double>(N / 2 - 2), std::ceil((expectedHz + windowHz) / df)));
    size_t bestK = kMin;
    double bestMag = -1.0;
    for (size_t k = kMin; k <= kMax; ++k) {
        if (mag[k] > bestMag) { bestMag = mag[k]; bestK = k; }
    }
    const double y0 = std::log(std::max(1e-30, mag[bestK - 1]));
    const double y1 = std::log(std::max(1e-30, mag[bestK]));
    const double y2 = std::log(std::max(1e-30, mag[bestK + 1]));
    const double denom = (y0 - 2.0 * y1 + y2);
    const double delta = (std::abs(denom) > 1e-18) ? 0.5 * (y0 - y2) / denom : 0.0;
    return (static_cast<double>(bestK) + std::clamp(delta, -0.5, 0.5)) * df;
}

// Largest magnitude within +-2 bins of targetHz
inline double magAtHz(const std::vector<double>& x, double fs, double targetHz) {
    size_t N = 0;
    const auto mag = magSpectrum(x, N);
    const size_t k = static_cast<size_t>(std::llround(targetHz * N / fs));
    double best = 0.0;
    for (size_t j = (k > 2 ? k - 2 : 0); j <= std::min(N / 2, k + 2); ++j) best = std::max(best, mag[j]);
    return best;
}

inline std::string fmtSci(double v) {
    std::ostringstream os;
    os << std::scientific << std::setprecision(3) << v;
    return os.str();
}

inline std::string fmt(double v, int prec = 2) {
    std::ostringstream os;
    os << std::fixed << std::setprecision(prec) << v;
    return os.str();
}

inline bool check(const std::string& label, bool cond, const std::string& detail) {
    std::cout << (cond ? "  [PASS] " : "  [FAIL] ") << label << " -- " << detail << "\n";
    return cond;
}

inline double cents(double f, double ref) { return 1200.0 * std::log2(f / ref); }

} // namespace pgtest
