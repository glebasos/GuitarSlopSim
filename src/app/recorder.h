#pragma once

// Recorder of the standalone app. The audio thread pushes frames into a lock-free ring; the UI
// thread drains it to 24-bit WAV files in the temp folder, which stop() hands over to be moved
// where the user wants them. Two files: the main output (stereo) and the dry line signal (mono).

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace pg::audio {

class WavStream24 {
public:
    bool open(const std::filesystem::path& p, int channels, int rate) {
        path = p;
        ch_ = channels;
        rate_ = rate;
        bytes_ = 0;
        f_.open(p, std::ios::binary | std::ios::trunc);
        header();
        return static_cast<bool>(f_);
    }
    void put(float x) {
        const auto v = static_cast<int32_t>(std::lround(std::clamp(static_cast<double>(x), -1.0, 1.0) * 8388607.0));
        const char b[3] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF), static_cast<char>((v >> 16) & 0xFF)};
        f_.write(b, 3);
        bytes_ += 3;
    }
    bool close() { // the sizes are known now
        if (!f_.is_open()) return false;
        if (bytes_ & 1) f_.put('\0');
        f_.seekp(0);
        header();
        const bool ok = static_cast<bool>(f_);
        f_.close();
        return ok;
    }
    uint32_t bytes() const { return bytes_; }
    std::filesystem::path path;

private:
    void header() {
        auto u = [&](uint32_t v, int n) { for (int i = 0; i < n; ++i) f_.put(static_cast<char>((v >> (8 * i)) & 0xFF)); };
        const uint32_t block = static_cast<uint32_t>(ch_) * 3u;
        f_.write("RIFF", 4); u(36u + bytes_ + (bytes_ & 1u), 4); f_.write("WAVEfmt ", 8);
        u(16, 4); u(1, 2); u(static_cast<uint32_t>(ch_), 2); u(static_cast<uint32_t>(rate_), 4);
        u(static_cast<uint32_t>(rate_) * block, 4); u(block, 2); u(24, 2);
        f_.write("data", 4); u(bytes_, 4);
    }
    std::ofstream f_;
    int ch_ = 2, rate_ = 48000;
    uint32_t bytes_ = 0;
};

class Recorder {
public:
    // ---- audio thread
    void push(float l, float r, float dry) {
        if (!on_.load(std::memory_order_acquire)) return;
        const size_t w = w_.load(std::memory_order_relaxed);
        if (w - r_.load(std::memory_order_acquire) >= kFrames) { lost_.store(true, std::memory_order_relaxed); return; }
        float* p = &ring_[(w % kFrames) * 3];
        p[0] = l; p[1] = r; p[2] = dry;
        w_.store(w + 1, std::memory_order_release);
    }

    // ---- UI thread
    bool start(double rate) {
        if (active()) return true;
        if (ring_.empty()) ring_.assign(kFrames * 3, 0.0f); // before on_: the audio thread cannot see it yet
        std::error_code ec;
        const auto dir = std::filesystem::temp_directory_path(ec);
        rate_ = rate;
        frames_ = 0;
        lost_ = false;
        r_.store(w_.load());
        if (ec || !main.open(dir / L"PhysicalGuitar_take.wav", 2, static_cast<int>(std::lround(rate))) ||
            !di.open(dir / L"PhysicalGuitar_take_DI.wav", 1, static_cast<int>(std::lround(rate)))) return false;
        on_.store(true, std::memory_order_release);
        return true;
    }
    void drain() {
        size_t r = r_.load(std::memory_order_relaxed);
        const size_t w = w_.load(std::memory_order_acquire);
        for (; r != w; ++r) {
            const float* p = &ring_[(r % kFrames) * 3];
            main.put(p[0]);
            main.put(p[1]);
            di.put(p[2]);
            ++frames_;
        }
        r_.store(r, std::memory_order_release);
    }
    // Ends the take; the two temp files are complete afterwards. false = nothing usable
    bool stop() {
        on_.store(false, std::memory_order_release);
        drain();
        const bool a = main.close(), b = di.close();
        return a && b && frames_ > 0;
    }
    void discard() {
        std::error_code ec;
        std::filesystem::remove(main.path, ec);
        std::filesystem::remove(di.path, ec);
    }
    bool active() const { return on_.load(std::memory_order_relaxed); }
    bool nearlyFull() const { return main.bytes() > 0xF0000000u; } // WAV sizes are 32 bit (~4 h)
    bool lostFrames() const { return lost_.load(); }
    double rate() const { return rate_; }
    double seconds() const { return static_cast<double>(frames_) / std::max(1.0, rate_); }

    WavStream24 main, di;

private:
    static constexpr size_t kFrames = 1u << 18; // 5.4 s at 48 kHz: rides out modal dialogs
    std::vector<float> ring_;
    std::atomic<size_t> w_{0}, r_{0};
    std::atomic<bool> on_{false}, lost_{false};
    uint64_t frames_ = 0;
    double rate_ = 48000.0;
};

} // namespace pg::audio
