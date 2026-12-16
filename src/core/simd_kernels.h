#pragma once

#if defined(__AVX2__)
#include <immintrin.h>
#endif

namespace pg {

// Small SIMD kernels. All per-mode arrays are zero-padded to a multiple of 4 (NmPad_).
namespace msimd {
#if defined(__AVX2__)
inline double hsum(__m256d v) {
    __m128d lo = _mm256_castpd256_pd128(v), hi = _mm256_extractf128_pd(v, 1);
    __m128d s = _mm_add_pd(lo, hi);
    return _mm_cvtsd_f64(_mm_add_sd(s, _mm_unpackhi_pd(s, s)));
}
#endif
inline double dot(const double* a, const double* b, int n) {
#if defined(__AVX2__)
    __m256d acc0 = _mm256_setzero_pd(), acc1 = _mm256_setzero_pd();
    int m = 0;
    for (; m + 8 <= n; m += 8) {
        acc0 = _mm256_fmadd_pd(_mm256_loadu_pd(a + m), _mm256_loadu_pd(b + m), acc0);
        acc1 = _mm256_fmadd_pd(_mm256_loadu_pd(a + m + 4), _mm256_loadu_pd(b + m + 4), acc1);
    }
    for (; m < n; m += 4) acc0 = _mm256_fmadd_pd(_mm256_loadu_pd(a + m), _mm256_loadu_pd(b + m), acc0);
    return hsum(_mm256_add_pd(acc0, acc1));
#else
    double s = 0.0; for (int m = 0; m < n; ++m) s += a[m] * b[m]; return s;
#endif
}
inline void dot2(const double* a, const double* x, const double* y, int n, double& ax, double& ay) {
#if defined(__AVX2__)
    __m256d sx = _mm256_setzero_pd(), sy = _mm256_setzero_pd();
    for (int m = 0; m < n; m += 4) {
        __m256d va = _mm256_loadu_pd(a + m);
        sx = _mm256_fmadd_pd(va, _mm256_loadu_pd(x + m), sx);
        sy = _mm256_fmadd_pd(va, _mm256_loadu_pd(y + m), sy);
    }
    ax = hsum(sx); ay = hsum(sy);
#else
    ax = ay = 0.0; for (int m = 0; m < n; ++m) { ax += a[m] * x[m]; ay += a[m] * y[m]; }
#endif
}
// phi.q, phi.v, t.r, t.g in one pass
inline void dot4(const double* phi, const double* t, const double* q, const double* v,
                 const double* r, const double* g, int n,
                 double& pq, double& pv, double& tr, double& tg) {
#if defined(__AVX2__)
    __m256d a = _mm256_setzero_pd(), b = _mm256_setzero_pd(), c = _mm256_setzero_pd(), d = _mm256_setzero_pd();
    for (int m = 0; m < n; m += 4) {
        __m256d p = _mm256_loadu_pd(phi + m), tt = _mm256_loadu_pd(t + m);
        a = _mm256_fmadd_pd(p, _mm256_loadu_pd(q + m), a);
        b = _mm256_fmadd_pd(p, _mm256_loadu_pd(v + m), b);
        c = _mm256_fmadd_pd(tt, _mm256_loadu_pd(r + m), c);
        d = _mm256_fmadd_pd(tt, _mm256_loadu_pd(g + m), d);
    }
    pq = hsum(a); pv = hsum(b); tr = hsum(c); tg = hsum(d);
#else
    pq = pv = tr = tg = 0.0;
    for (int m = 0; m < n; ++m) { pq += phi[m] * q[m]; pv += phi[m] * v[m]; tr += t[m] * r[m]; tg += t[m] * g[m]; }
#endif
}
inline void scale(double* y, double alpha, const double* x, int n) {
    for (int m = 0; m < n; ++m) y[m] = alpha * x[m];
}
inline void axpy(double* y, double alpha, const double* x, int n) {
#if defined(__AVX2__)
    __m256d va = _mm256_set1_pd(alpha);
    for (int m = 0; m < n; m += 4)
        _mm256_storeu_pd(y + m, _mm256_fmadd_pd(va, _mm256_loadu_pd(x + m), _mm256_loadu_pd(y + m)));
#else
    for (int m = 0; m < n; ++m) y[m] += alpha * x[m];
#endif
}
} // namespace msimd

} // namespace pg
