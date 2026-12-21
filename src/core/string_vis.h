#pragma once

#include "guitar_types.h"

#include <algorithm>
#include <cmath>
#include <type_traits>

namespace pg {

// Snapshot of the strings' transverse shapes for live drawing (roadmap 2.5).
// The audio thread only copies state into it (GuitarEngine::captureVis, ~60 Hz): the first
// kModes modal amplitudes + saddle displacement for the modal solver, or kPts interpolated
// node displacements for the FDTD solver. The UI rebuilds y(x) with displacement().
struct StringVisSnapshot {
    static constexpr int kModes = 24;
    static constexpr int kPts = 64;

    struct Str {
        bool modal = true;
        int nModes = 0;
        double L = 0.65;
        double q[2][kModes]{};   // modal amplitudes, V (0) and H (1) polarization
        double u[2]{};           // saddle (bridge) displacement
        double y[2][kPts]{};     // FDTD: displacement at x = L * i / (kPts - 1)
        int speakingFret = 0;    // stopping fret (fretless: nearest position of the stop)
        double energy = 0.0;
        // geometry for the side profile (plain values: StringParams itself holds a std::string,
        // which the audio thread must not copy)
        double setback = 0.0, nutAction = 0.5e-3, actionAt12th = 2.2e-3, crownHeight = 1.1e-3;
        bool fretless = false;

        void setGeometry(const StringParams& sp) {
            L = sp.length;
            setback = sp.saddleSetback;
            nutAction = sp.nutAction;
            actionAt12th = sp.actionAt12th;
            crownHeight = sp.fretCrownHeight;
            fretless = sp.fretless;
        }
        // UI thread: a StringParams with this geometry (for barrierHeight / padPosition)
        StringParams geometry() const {
            StringParams sp;
            sp.length = L;
            sp.saddleSetback = setback;
            sp.nutAction = nutAction;
            sp.actionAt12th = actionAt12th;
            sp.fretCrownHeight = crownHeight;
            sp.fretless = fretless;
            return sp;
        }

        // Transverse displacement (m) of polarization pol at x in [0, L]
        double displacement(int pol, double x) const {
            x = std::clamp(x, 0.0, L);
            if (!modal) {
                const double f = x / L * (kPts - 1);
                const int i = std::min(static_cast<int>(f), kPts - 2);
                const double t = f - i;
                return y[pol][i] * (1.0 - t) + y[pol][i + 1] * t;
            }
            const double norm = std::sqrt(2.0 / L);
            double v = (x / L) * u[pol];
            for (int m = 0; m < nModes; ++m) v += norm * std::sin((m + 1) * kPi * x / L) * q[pol][m];
            return v;
        }
    };

    int numStrings = 0;
    int numCourses = 0;
    int courseOf[kMaxStrings]{};   // course of each physical string
    int numPickups = 0;
    double pickupPos[3]{};         // x / L of the bridge, middle and neck pickups
    uint64_t frame = 0;            // bumps on every capture
    Str str[kMaxStrings]{};
};
static_assert(std::is_trivially_copyable_v<StringVisSnapshot>, "the vis snapshot is copied by the audio thread");

} // namespace pg
