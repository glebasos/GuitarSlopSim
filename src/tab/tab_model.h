#pragma once

// Format-neutral tablature model filled by the Guitar Pro readers (GP3/4/5 binary, GP6 .gpx,
// GP7/8 .gp). Times are in ticks: 960 per quarter note.

#include <cstdint>
#include <string>
#include <vector>

namespace pg::tab {

constexpr int kTicksPerQuarter = 960;
constexpr int kTicksWhole = 4 * kTicksPerQuarter;

struct BendPoint {
    float pos = 0.0f;    // 0..1 of the note's duration
    float semis = 0.0f;  // pitch offset in semitones (negative = dive, whammy only)
};

enum class SlideOut : uint8_t { None, Shift, Legato, OutDown, OutUp };
enum class SlideIn : uint8_t { None, FromBelow, FromAbove };
enum class HarmonicKind : uint8_t { None, Natural, Artificial, Pinch, Tapped, Semi };
enum class GraceTransition : uint8_t { None, Slide, Bend, Hammer };

struct Note {
    int string = 1;          // 1 = highest-pitched string of the track (GP convention)
    int fret = 0;
    int velocity = 95;       // 15 (ppp) .. 127 (fff); 95 = forte
    bool tie = false;        // continues the previous note on this string (no new attack)
    bool dead = false;
    bool ghost = false;
    bool accent = false;
    bool heavyAccent = false;
    bool staccato = false;
    bool hammer = false;     // hammer-on / pull-off from this note to the next on the string
    bool letRing = false;
    bool palmMute = false;
    uint8_t vibrato = 0;     // 0 none, 1 slight, 2 wide
    bool tapped = false;     // left/right-hand tap (no pick attack)
    SlideOut slideOut = SlideOut::None;
    SlideIn slideIn = SlideIn::None;
    HarmonicKind harmonic = HarmonicKind::None;
    float harmonicFret = 0.0f;   // natural: touch fret; tapped: tap fret
    int harmonicSemis = 0;       // artificial: interval of the harmonic above the stopped note (12/19/24/28)
    std::vector<BendPoint> bend;
    int graceFret = -1;          // grace note before this one (-1 none)
    int graceTicks = 0;
    bool graceDead = false;
    GraceTransition graceTransition = GraceTransition::None;
    int trillFret = -1;
    int trillTicks = 0;
    int tremoloPickTicks = 0;    // tremolo picking subdivision (0 = none)
    float durationPercent = 1.0f;
};

struct Beat {
    int startTick = 0;       // relative to the bar start
    int durationTicks = 0;   // 0 for grace beats
    bool rest = false;
    bool graceBeat = false;  // GPIF grace beat: sounds just before the next beat, takes no time
    int graceTicks = 0;      // written length of a grace beat
    std::vector<Note> notes;
    int8_t stroke = 0;       // brush/strum: +1 down (low->high strings), -1 up
    int strokeTicks = 0;
    int8_t pickStroke = 0;   // +1 down, -1 up, 0 unspecified
    bool slap = false, pop = false, tap = false;
    uint8_t vibrato = 0;     // beat-wide vibrato (GP3)
    std::vector<BendPoint> whammy;
    int tremoloPickTicks = 0;
    std::string text;
};

struct Bar {
    std::vector<std::vector<Beat>> voices;
};

struct TempoChange {
    int tick = 0;        // position within the bar
    double bpm = 120.0;  // quarter notes per minute
};

struct MasterBar {
    int num = 4, den = 4;
    bool repeatStart = false;
    int repeatCount = 0;        // total number of plays when this bar closes a repeat (0 = no repeat end)
    uint32_t altEndings = 0;    // bit n-1 set: bar belongs to ending n
    std::string marker;
    std::vector<TempoChange> tempos;
    int lengthTicks() const { return (den > 0) ? num * kTicksWhole / den : kTicksWhole; }
};

struct Track {
    std::string name;
    std::vector<int> tuning;   // MIDI pitch of string 1 (highest) .. string n (lowest)
    int capo = 0;
    bool percussion = false;
    std::vector<Bar> bars;     // one per master bar
    int stringCount() const { return static_cast<int>(tuning.size()); }
    bool playable() const { return !percussion && stringCount() >= 3 && stringCount() <= 10; }
};

struct Song {
    std::string format;        // e.g. "GP5 (v5.10)", "GPX", "GP7"
    std::string title, artist, album;
    bool legacyEncoding = false; // GP3-5: strings are 8-bit ANSI bytes, else UTF-8
    double tempo = 120.0;
    std::vector<MasterBar> masterBars;
    std::vector<Track> tracks;
};

} // namespace pg::tab
