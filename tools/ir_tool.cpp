// physguitar_irtool: offline helpers for the acoustic user IR slot (roadmap 2.1a).
//
//   physguitar_irtool design <mic.wav> <piezo.wav> <out.wav> [--eps E] [--len SEC] [--hp HZ] [--fade SEC]
//       Regularized mic/piezo transfer filter H = M P* / (|P|^2 + eps max|P|^2) from simultaneous
//       mic and under-saddle piezo recordings of the same pluck/tap (Harriman's method; he used
//       the plain division, which is unstable at piezo nulls). Stereo mic files give a stereo
//       filter. The result is trimmed, high-passed, faded and written as 32-bit float... as 24-bit.
//   physguitar_irtool info <ir.wav>
//       Rate, channels, length, peak and the conditioned length the engine would use.
//
// The engine feeds its total vertical saddle load ("piezo") through the filter, so load a
// mic/piezo TRANSFER filter, not a raw body or room IR (a raw body IR double-counts the body).

#include "core/ir_design.h"
#include "core/partitioned_convolver.h"
#include "core/wav_reader.h"
#include "core/wav_writer.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace pg;

namespace {

int usage() {
    std::printf("usage:\n"
                "  physguitar_irtool design <mic.wav> <piezo.wav> <out.wav> [--eps E] [--len SEC] [--hp HZ] [--fade SEC]\n"
                "  physguitar_irtool info <ir.wav>\n");
    return 2;
}

int cmdInfo(const char* path) {
    WavData w;
    std::string err;
    if (!readWav(path, w, &err)) { std::printf("error: %s\n", err.c_str()); return 1; }
    double peak = 0.0;
    for (auto& c : w.channels) for (double v : c) peak = std::max(peak, std::abs(v));
    std::printf("%s: %d Hz, %zu ch, %zu frames (%.3f s), peak %.2f dBFS\n", path, w.sampleRate,
                w.channels.size(), w.frames(), static_cast<double>(w.frames()) / w.sampleRate,
                20.0 * std::log10(std::max(peak, 1e-12)));
    std::vector<std::vector<double>> ch(w.channels.begin(), w.channels.begin() + std::min<size_t>(2, w.channels.size()));
    conditionIr(ch, w.sampleRate, IrPrepOptions{});
    std::printf("conditioned (engine defaults: trim -50 dB, 30 Hz HP, 1 s max, 50 ms fade): %zu frames (%.3f s)\n",
                ch[0].size(), static_cast<double>(ch[0].size()) / w.sampleRate);
    return 0;
}

int cmdDesign(int argc, char** argv) {
    if (argc < 5) return usage();
    double eps = 1e-3, lenSec = 0.5;
    IrPrepOptions opt;
    opt.normalize = false;
    for (int i = 5; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--eps")) eps = std::atof(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--len")) lenSec = std::atof(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--hp")) opt.highpassHz = std::atof(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--fade")) opt.fadeOutSec = std::atof(argv[i + 1]);
        else return usage();
    }
    WavData mic, piezo;
    std::string err;
    if (!readWav(argv[2], mic, &err)) { std::printf("mic: %s\n", err.c_str()); return 1; }
    if (!readWav(argv[3], piezo, &err)) { std::printf("piezo: %s\n", err.c_str()); return 1; }
    std::vector<double> p = piezo.channels[0];
    if (piezo.sampleRate != mic.sampleRate) p = resampleSinc(p, piezo.sampleRate, mic.sampleRate);
    const size_t outLen = static_cast<size_t>(lenSec * mic.sampleRate);
    std::vector<std::vector<double>> h;
    for (size_t c = 0; c < std::min<size_t>(2, mic.channels.size()); ++c)
        h.push_back(designMicPiezoFilter(mic.channels[c], p, outLen, eps));
    opt.maxLengthSec = lenSec;
    conditionIr(h, mic.sampleRate, opt);
    const bool ok = writeWav24(argv[4], h[0], h.size() > 1 ? h[1] : std::vector<double>{}, mic.sampleRate, true, -1.0);
    std::printf("%s %s (%zu ch, %zu frames, eps %.2g)\n", ok ? "wrote" : "FAILED to write", argv[4], h.size(), h[0].size(), eps);
    return ok ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    if (!std::strcmp(argv[1], "info") && argc >= 3) return cmdInfo(argv[2]);
    if (!std::strcmp(argv[1], "design")) return cmdDesign(argc, argv);
    return usage();
}
