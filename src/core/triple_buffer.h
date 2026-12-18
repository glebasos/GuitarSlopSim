#pragma once

#include <atomic>
#include <cstdint>

namespace pg {

// Single-producer / single-consumer triple buffer (wait-free on both sides, no allocation).
// The writer fills back(), then publish(); the reader calls acquire() and reads front() until its
// next acquire(). Each side owns one slot exclusively; the third one is swapped through an atomic.
template <class T>
class TripleBuffer {
public:
    // ---- writer (e.g. the audio thread) ----
    T& back() { return slots_[backIdx_]; }
    void publish() {
        const uint32_t prev = middle_.exchange(backIdx_ | kFresh, std::memory_order_acq_rel);
        backIdx_ = prev & kIdxMask;
    }

    // ---- reader (e.g. the UI thread) ----
    // Takes the newest published slot if there is one. Returns true when front() changed.
    bool acquire() {
        if ((middle_.load(std::memory_order_relaxed) & kFresh) == 0) return false;
        const uint32_t prev = middle_.exchange(frontIdx_, std::memory_order_acq_rel);
        frontIdx_ = prev & kIdxMask;
        return true;
    }
    const T& front() const { return slots_[frontIdx_]; }

private:
    static constexpr uint32_t kFresh = 4u, kIdxMask = 3u;
    T slots_[3]{};
    uint32_t backIdx_ = 0;              // writer only
    uint32_t frontIdx_ = 1;             // reader only
    std::atomic<uint32_t> middle_{2u};  // slot in between (+ kFresh when not yet read)
};

} // namespace pg
