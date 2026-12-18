#pragma once

// Offline mic/piezo transfer-filter design (roadmap 2.1a, Harriman's method with regularization):
//   H(f) = M(f) P*(f) / (|P(f)|^2 + eps * max|P|^2)     (Tikhonov / Wiener-style)
// Harriman used the plain division M/P, which blows up at piezo spectral nulls and with
// pluck-excited recordings; eps bounds the gain there. Allocates: offline / main thread only.

#include "fft.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace pg {

// mic, piezo: simultaneous recordings of the same excitation (same rate). Returns the causal
// part of h (length outLen) so that piezo * h ~= mic.
inline std::vector<double> designMicPiezoFilter(const std::vector<double>& mic,
                                                const std::vector<double>& piezo,
                                                size_t outLen, double eps = 1.0e-3) {
    using cplx = std::complex<double>;
    const size_t need = std::max(mic.size(), piezo.size()) + outLen;
    const int n = Fft::nextPow2(static_cast<int>(std::max<size_t>(need, 16)));
    Fft fft;
    fft.init(n);
    std::vector<cplx> M(n, cplx(0.0, 0.0)), P(n, cplx(0.0, 0.0));
    for (size_t i = 0; i < mic.size(); ++i) M[i] = mic[i];
    for (size_t i = 0; i < piezo.size(); ++i) P[i] = piezo[i];
    fft.forward(M.data());
    fft.forward(P.data());
    double pmax = 0.0;
    for (const auto& v : P) pmax = std::max(pmax, std::norm(v));
    const double reg = std::max(1e-300, eps * pmax);
    std::vector<cplx> H(n);
    for (int k = 0; k < n; ++k) H[k] = M[k] * std::conj(P[k]) / (std::norm(P[k]) + reg);
    fft.inverse(H.data());
    std::vector<double> h(std::min<size_t>(outLen, static_cast<size_t>(n)));
    for (size_t i = 0; i < h.size(); ++i) h[i] = H[i].real();
    return h;
}

} // namespace pg
