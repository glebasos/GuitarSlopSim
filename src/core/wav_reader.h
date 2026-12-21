#pragma once

// WAV reader (RIFF/WAVE: PCM 8/16/24/32-bit, IEEE float 32/64, WAVE_FORMAT_EXTENSIBLE) and an
// offline windowed-sinc resampler. Both allocate: main thread / offline tools only.

#include "file_path.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace pg {

struct WavData {
    int sampleRate = 0;
    std::vector<std::vector<double>> channels; // channels[c][frame], full-scale = +-1
    size_t frames() const { return channels.empty() ? 0 : channels[0].size(); }
};

inline bool readWav(const std::string& path, WavData& out, std::string* err = nullptr) {
    auto fail = [&](const char* m) { if (err) *err = m; return false; };
    std::ifstream f(pathFromUtf8(path), std::ios::binary);
    if (!f) return fail("cannot open file");
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (buf.size() < 12 || std::memcmp(buf.data(), "RIFF", 4) != 0 || std::memcmp(buf.data() + 8, "WAVE", 4) != 0)
        return fail("not a RIFF/WAVE file");
    auto u16 = [&](size_t o) { return static_cast<uint32_t>(buf[o] | (buf[o + 1] << 8)); };
    auto u32 = [&](size_t o) { return u16(o) | (u16(o + 2) << 16); };

    uint32_t fmtTag = 0, nCh = 0, fs = 0, bits = 0;
    size_t dataOff = 0, dataLen = 0;
    size_t pos = 12;
    while (pos + 8 <= buf.size()) {
        const uint32_t len = u32(pos + 4);
        const size_t body = pos + 8;
        if (std::memcmp(buf.data() + pos, "fmt ", 4) == 0 && body + 16 <= buf.size()) {
            fmtTag = u16(body);
            nCh = u16(body + 2);
            fs = u32(body + 4);
            bits = u16(body + 14);
            if (fmtTag == 0xFFFE && len >= 40 && body + 26 <= buf.size()) fmtTag = u16(body + 24); // sub-format GUID
        } else if (std::memcmp(buf.data() + pos, "data", 4) == 0) {
            dataOff = body;
            dataLen = std::min<size_t>(len, buf.size() - body);
        }
        pos = body + len + (len & 1u);
    }
    if (nCh == 0 || fs == 0 || dataOff == 0) return fail("missing fmt or data chunk");
    const bool isFloat = (fmtTag == 3);
    if (!isFloat && fmtTag != 1) return fail("unsupported WAV encoding (PCM or float only)");
    if (isFloat && bits != 32 && bits != 64) return fail("unsupported float bit depth");
    if (!isFloat && bits != 8 && bits != 16 && bits != 24 && bits != 32) return fail("unsupported PCM bit depth");
    const size_t bps = bits / 8, frameBytes = bps * nCh;
    const size_t nFrames = dataLen / frameBytes;
    if (nFrames == 0) return fail("empty data chunk");

    out.sampleRate = static_cast<int>(fs);
    out.channels.assign(nCh, std::vector<double>(nFrames));
    for (size_t i = 0; i < nFrames; ++i) {
        for (uint32_t c = 0; c < nCh; ++c) {
            const uint8_t* p = buf.data() + dataOff + i * frameBytes + c * bps;
            double v = 0.0;
            if (isFloat && bits == 32) { float x; std::memcpy(&x, p, 4); v = x; }
            else if (isFloat) { std::memcpy(&v, p, 8); }
            else if (bits == 8) v = (static_cast<int>(p[0]) - 128) / 128.0;
            else if (bits == 16) v = static_cast<int16_t>(p[0] | (p[1] << 8)) / 32768.0;
            else if (bits == 24) {
                int32_t s = p[0] | (p[1] << 8) | (p[2] << 16);
                if (s & 0x800000) s |= ~0xFFFFFF;
                v = s / 8388608.0;
            } else {
                int32_t s; std::memcpy(&s, p, 4);
                v = s / 2147483648.0;
            }
            out.channels[c][i] = std::isfinite(v) ? v : 0.0;
        }
    }
    return true;
}

// Band-limited resampling with a Blackman-windowed sinc (cutoff at the lower Nyquist, 32 zero
// crossings per side). Offline quality for IRs; not for the audio thread.
inline std::vector<double> resampleSinc(const std::vector<double>& x, double fsIn, double fsOut) {
    if (x.empty() || fsIn <= 0.0 || fsOut <= 0.0 || std::abs(fsIn - fsOut) < 1e-9) return x;
    const double ratio = fsOut / fsIn;
    const double cutoff = std::min(1.0, ratio) * 0.97; // fraction of the input Nyquist
    constexpr int kZeros = 32;
    const double halfWidth = kZeros / cutoff;          // in input samples
    const size_t nOut = static_cast<size_t>(std::ceil(x.size() * ratio));
    std::vector<double> y(nOut, 0.0);
    const double pi = 3.1415926535897932384626433832795;
    for (size_t n = 0; n < nOut; ++n) {
        const double t = n / ratio; // position in input samples
        const long k0 = static_cast<long>(std::ceil(t - halfWidth));
        const long k1 = static_cast<long>(std::floor(t + halfWidth));
        double acc = 0.0;
        for (long k = std::max(0L, k0); k <= std::min<long>(static_cast<long>(x.size()) - 1, k1); ++k) {
            const double d = t - k;
            const double arg = pi * cutoff * d;
            const double sinc = (std::abs(arg) < 1e-12) ? 1.0 : std::sin(arg) / arg;
            const double w = 0.42 + 0.5 * std::cos(pi * d / halfWidth) + 0.08 * std::cos(2.0 * pi * d / halfWidth);
            acc += x[static_cast<size_t>(k)] * cutoff * sinc * w;
        }
        y[n] = acc;
    }
    return y;
}

} // namespace pg
