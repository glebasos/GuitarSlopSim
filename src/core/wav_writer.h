#pragma once

#include "file_path.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace pg {

// Simple 24-bit PCM WAV writer (mono or stereo, auto-peak-normalized option)
inline bool writeWav24(const std::string& path,
                       const std::vector<double>& left,
                       const std::vector<double>& right,
                       int sampleRate,
                       bool normalize = true,
                       double targetPeakDb = -1.5) {
    const bool stereo = !right.empty();
    const uint16_t numChannels = stereo ? 2 : 1;
    const size_t numFrames = stereo ? std::min(left.size(), right.size()) : left.size();
    if (numFrames == 0) return false;

    double peak = 0.0;
    for (size_t i = 0; i < numFrames; ++i) {
        peak = std::max(peak, std::abs(left[i]));
        if (stereo) peak = std::max(peak, std::abs(right[i]));
    }
    double gain = 1.0;
    if (normalize && peak > 1e-12) {
        double targetLin = std::pow(10.0, targetPeakDb / 20.0);
        gain = targetLin / peak;
    }

    const uint16_t bitsPerSample = 24;
    const uint16_t blockAlign = numChannels * (bitsPerSample / 8);
    const uint32_t byteRate = static_cast<uint32_t>(sampleRate) * blockAlign;
    const uint32_t dataBytes = static_cast<uint32_t>(numFrames) * blockAlign;
    const uint32_t riffSize = 36 + dataBytes;

    std::ofstream f(pathFromUtf8(path), std::ios::binary);
    if (!f) return false;

    auto writeU32 = [&](uint32_t v) {
        char b[4] = {
            static_cast<char>(v & 0xFF),
            static_cast<char>((v >> 8) & 0xFF),
            static_cast<char>((v >> 16) & 0xFF),
            static_cast<char>((v >> 24) & 0xFF)
        };
        f.write(b, 4);
    };
    auto writeU16 = [&](uint16_t v) {
        char b[2] = {
            static_cast<char>(v & 0xFF),
            static_cast<char>((v >> 8) & 0xFF)
        };
        f.write(b, 2);
    };
    auto writeSample24 = [&](double x) {
        double clamped = std::clamp(x * gain, -1.0, 1.0);
        int32_t s = static_cast<int32_t>(std::llround(clamped * 8388607.0));
        char b[3] = {
            static_cast<char>(s & 0xFF),
            static_cast<char>((s >> 8) & 0xFF),
            static_cast<char>((s >> 16) & 0xFF)
        };
        f.write(b, 3);
    };

    f.write("RIFF", 4);
    writeU32(riffSize);
    f.write("WAVE", 4);
    f.write("fmt ", 4);
    writeU32(16);
    writeU16(1); // PCM
    writeU16(numChannels);
    writeU32(static_cast<uint32_t>(sampleRate));
    writeU32(byteRate);
    writeU16(blockAlign);
    writeU16(bitsPerSample);
    f.write("data", 4);
    writeU32(dataBytes);

    for (size_t i = 0; i < numFrames; ++i) {
        writeSample24(left[i]);
        if (stereo) writeSample24(right[i]);
    }
    return f.good();
}

inline bool writeWav24Mono(const std::string& path,
                           const std::vector<double>& mono,
                           int sampleRate,
                           bool normalize = true) {
    static const std::vector<double> kEmpty;
    return writeWav24(path, mono, kEmpty, sampleRate, normalize);
}

} // namespace pg
