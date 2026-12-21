#pragma once

// Guitar Pro readers -> pg::tab::Song
//   GP3 / GP4 / GP5  binary ("\x18FICHIER GUITAR PRO v3.00 / v4.0x / v5.0x / v5.10")
//   GP6 (.gpx)       "BCFZ" bit-packed LZ stream -> "BCFS" sector filesystem -> score.gpif (XML)
//   GP7/8 (.gp)      ZIP -> Content/score.gpif (XML)
// The format is detected from the leading bytes, never from the file extension.
// Field order follows the PyGuitarPro (binary) and alphaTab (GPX / GPIF) readers.

#include "tab/inflate.h"
#include "tab/tab_model.h"
#include "tab/xml_lite.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pg::tab {

// ============================================================================ GP3 / GP4 / GP5
class Gp345Reader {
public:
    static Song read(const std::vector<uint8_t>& data) {
        Gp345Reader r(data);
        return r.readSong();
    }

private:
    explicit Gp345Reader(const std::vector<uint8_t>& d) : d_(d) {}

    // ---------------------------------------------------------------- primitives
    void need(size_t n) const {
        if (p_ + n > d_.size()) throw std::runtime_error("unexpected end of file at offset " + std::to_string(p_));
    }
    uint8_t u8() { need(1); return d_[p_++]; }
    int8_t i8() { return static_cast<int8_t>(u8()); }
    bool boolean() { return u8() != 0; }
    int16_t i16() { need(2); const int16_t v = static_cast<int16_t>(d_[p_] | (d_[p_ + 1] << 8)); p_ += 2; return v; }
    int32_t i32() {
        need(4);
        const uint32_t v = d_[p_] | (d_[p_ + 1] << 8) | (d_[p_ + 2] << 16) | (static_cast<uint32_t>(d_[p_ + 3]) << 24);
        p_ += 4;
        return static_cast<int32_t>(v);
    }
    double f64() { need(8); double v; std::memcpy(&v, d_.data() + p_, 8); p_ += 8; return v; }
    void skip(size_t n) { need(n); p_ += n; }
    std::string rawString(size_t n) {
        need(n);
        std::string s(reinterpret_cast<const char*>(d_.data() + p_), n);
        p_ += n;
        return s;
    }
    // 1-byte length + fixed block of n bytes
    std::string bss(int n) {
        const int len = u8();
        std::string s = rawString(static_cast<size_t>(n));
        s.resize(std::min(len, n));
        return s;
    }
    // 4-byte length + bytes
    std::string iss() {
        const int32_t n = i32();
        if (n < 0 || static_cast<size_t>(n) > d_.size() - p_) throw std::runtime_error("bad string length");
        return rawString(static_cast<size_t>(n));
    }
    // 4-byte (len+1) + 1-byte len + bytes
    std::string ibss() {
        const int32_t n = i32();
        if (n <= 0) return {};
        if (static_cast<size_t>(n) > d_.size() - p_) throw std::runtime_error("bad string length");
        return bss(n - 1);
    }

    // ---------------------------------------------------------------- song
    Song readSong() {
        Song song;
        song.legacyEncoding = true;
        const std::string version = bss(30);
        const size_t v = version.find(" v");
        if (version.rfind("FICHIER GUITAR PRO", 0) != 0 || v == std::string::npos || v + 5 > version.size())
            throw std::runtime_error("not a Guitar Pro 3-5 file (" + version + ")");
        const int major = version[v + 2] - '0';
        const int minor = std::atoi(version.c_str() + v + 4);
        ver_ = major * 100 + minor;
        if (major < 3 || major > 5) throw std::runtime_error("unsupported version " + version);
        song.format = "GP" + std::to_string(major) + " (" + version.substr(v + 1) + ")";

        // info
        song.title = ibss();
        ibss(); // subtitle
        song.artist = ibss();
        song.album = ibss();
        ibss(); // words
        if (ver_ >= 500) ibss(); // music
        ibss(); // copyright
        ibss(); // tab
        ibss(); // instructions
        const int32_t notice = i32();
        if (notice < 0 || notice > 10000) throw std::runtime_error("bad notice count");
        for (int i = 0; i < notice; ++i) ibss();

        if (ver_ < 500) {
            boolean(); // triplet feel
            if (ver_ >= 400) readLyrics();
            song.tempo = i32();
            i32(); // key
            if (ver_ >= 400) i8(); // octave
        } else {
            readLyrics();
            if (ver_ > 500) { i32(); i32(); skip(11); } // RSE master effect: volume, reserved, 11-band EQ
            // page setup
            skip(4 * 2 + 4 * 4 + 4 + 2);
            for (int i = 0; i < 10; ++i) ibss();
            ibss(); // tempo name
            song.tempo = i32();
            if (ver_ > 500) boolean(); // hide tempo
            i8();  // key
            i32(); // octave
        }
        // MIDI channels: 64 x (instrument, 6 controller bytes, 2 blank)
        skip(64 * 12);
        if (ver_ >= 500) {
            skip(19 * 2); // directions (coda/segno markers)
            i32();        // master reverb
        }
        const int32_t measureCount = i32();
        const int32_t trackCount = i32();
        if (measureCount < 1 || measureCount > 20000) throw std::runtime_error("bad measure count");
        if (trackCount < 1 || trackCount > 128) throw std::runtime_error("bad track count");
        if (song.tempo <= 0.0 || song.tempo > 2000.0) song.tempo = 120.0;

        song.masterBars.resize(measureCount);
        for (int i = 0; i < measureCount; ++i) readMeasureHeader(song.masterBars, i);

        song.tracks.resize(trackCount);
        for (int t = 0; t < trackCount; ++t) readTrack(song.tracks[t], t);
        if (ver_ >= 500) skip(ver_ == 500 ? 2 : 1);

        for (auto& tr : song.tracks) tr.bars.resize(measureCount);
        for (int m = 0; m < measureCount; ++m) {
            for (int t = 0; t < trackCount; ++t) {
                Track& tr = song.tracks[t];
                Bar& bar = tr.bars[m];
                const int nVoices = (ver_ >= 500) ? 2 : 1;
                bar.voices.resize(nVoices);
                for (int vIdx = 0; vIdx < nVoices; ++vIdx) readVoice(song, m, tr, bar.voices[vIdx]);
                if (ver_ >= 500) {
                    if (p_ < d_.size()) u8(); // line break
                }
            }
        }
        if (p_ != d_.size() && !(ver_ < 500 && d_.size() - p_ == 4)) song.format += " [" + std::to_string(d_.size() - p_) + " trailing bytes]";
        return song;
    }

    void readLyrics() {
        i32(); // track
        for (int i = 0; i < 5; ++i) { i32(); iss(); }
    }

    void readMeasureHeader(std::vector<MasterBar>& bars, int i) {
        MasterBar& mb = bars[i];
        if (i > 0) { mb.num = bars[i - 1].num; mb.den = bars[i - 1].den; }
        if (ver_ >= 500 && i > 0) skip(1);
        const uint8_t flags = u8();
        if (flags & 0x01) mb.num = i8();
        if (flags & 0x02) mb.den = i8();
        if (mb.num <= 0 || mb.num > 64) mb.num = 4;
        if (mb.den <= 0 || mb.den > 64) mb.den = 4;
        mb.repeatStart = (flags & 0x04) != 0;
        if (flags & 0x08) {
            const int v = i8();
            mb.repeatCount = (ver_ >= 500) ? std::max(2, v) : std::max(2, v + 1);
        }
        if (ver_ < 500) {
            if (flags & 0x10) mb.altEndings = legacyAlternative(bars, i, u8());
            if (flags & 0x20) { mb.marker = ibss(); skip(4); }
            if (flags & 0x40) { i8(); i8(); }
        } else {
            if (flags & 0x20) { mb.marker = ibss(); skip(4); }
            if (flags & 0x40) { i8(); i8(); }
            if (flags & 0x10) mb.altEndings = u8();
            if (flags & 0x03) skip(4); // beam groups
            if (!(flags & 0x10)) skip(1);
            u8(); // triplet feel
        }
    }

    // GP3/4 store the ending number; turn it into a bitmask of endings not yet used in this repeat
    static uint32_t legacyAlternative(const std::vector<MasterBar>& bars, int i, int raw) {
        uint32_t existing = 0;
        for (int j = i - 1; j >= 0; --j) {
            if (bars[j].repeatCount > 0 && j != i - 1) break;
            if (bars[j].repeatStart) break;
            existing |= bars[j].altEndings;
        }
        uint32_t mask = 0;
        for (int k = 0; k < 8; ++k)
            if (raw > k && !(existing & (1u << k))) mask |= 1u << k;
        return mask;
    }

    void readTrack(Track& tr, int index) {
        if (ver_ >= 500 && (index == 0 || ver_ == 500)) skip(1);
        const uint8_t flags = u8();
        tr.name = bss(40);
        const int32_t strings = i32();
        if (strings < 1 || strings > 7) throw std::runtime_error("bad string count");
        std::vector<int> tuning(7);
        for (int i = 0; i < 7; ++i) tuning[i] = i32();
        tr.tuning.assign(tuning.begin(), tuning.begin() + strings);
        i32(); // port
        const int32_t channel = i32();
        i32(); // effect channel
        i32(); // fret count
        tr.capo = std::clamp(static_cast<int>(i32()), 0, 24);
        skip(4); // colour
        tr.percussion = (flags & 0x01) != 0 || channel == 10;
        if (ver_ >= 500) {
            i16();      // display flags
            u8();       // auto accentuation
            u8();       // bank
            u8();       // humanize
            skip(12);   // clef transposes + unknown
            skip(12);   // unknown
            skip(12);   // RSE instrument, unknown, sound bank
            if (ver_ == 500) skip(3); else skip(4); // effect number
            if (ver_ > 500) { skip(4); ibss(); ibss(); }
        }
    }

    // ---------------------------------------------------------------- measures
    static int durationTicks(int8_t value) {
        const int v = std::clamp<int>(value, -2, 6);
        return kTicksWhole * 4 / (1 << (v + 4)); // -2 whole .. 6 256th
    }
    static void applyTuplet(int& ticks, int enters) {
        int times = 0;
        switch (enters) {
        case 3: times = 2; break;
        case 5: case 6: case 7: times = 4; break;
        case 9: case 10: case 11: case 12: case 13: times = 8; break;
        default: break;
        }
        if (times) ticks = ticks * times / enters;
    }

    void readVoice(Song& song, int m, const Track& tr, std::vector<Beat>& beats) {
        const int32_t n = i32();
        if (n < 0 || n > 4096) throw std::runtime_error("bad beat count in bar " + std::to_string(m + 1));
        int tick = 0;
        beats.reserve(n);
        for (int i = 0; i < n; ++i) {
            Beat b;
            b.startTick = tick;
            const bool empty = readBeat(song, m, tr, b);
            if (empty) b.durationTicks = 0;
            tick += b.durationTicks;
            beats.push_back(std::move(b));
        }
    }

    bool readBeat(Song& song, int m, const Track& tr, Beat& b) {
        const uint8_t flags = u8();
        bool empty = false;
        if (flags & 0x40) {
            const uint8_t status = u8();
            empty = (status == 0x00);
            b.rest = (status == 0x02) || empty;
        }
        int ticks = durationTicks(i8());
        if (flags & 0x01) ticks = ticks * 3 / 2;
        if (flags & 0x20) applyTuplet(ticks, i32());
        b.durationTicks = ticks;
        if (flags & 0x02) readChord(tr.stringCount());
        if (flags & 0x04) b.text = ibss();
        HarmonicKind beatHarm = HarmonicKind::None;
        if (flags & 0x08) readBeatEffects(b, beatHarm);
        if (flags & 0x10) {
            const int tempo = readMixTable();
            if (tempo > 0) {
                auto& tempos = song.masterBars[m].tempos;
                auto it = std::find_if(tempos.begin(), tempos.end(), [&](const TempoChange& c) { return c.tick == b.startTick; });
                if (it != tempos.end()) it->bpm = tempo;
                else tempos.push_back({b.startTick, static_cast<double>(tempo)});
            }
        }
        const uint8_t stringFlags = u8();
        for (int s = 1; s <= tr.stringCount(); ++s) {
            if (!(stringFlags & (1 << (7 - s)))) continue;
            Note note;
            note.string = s;
            readNote(note, tr);
            if (beatHarm != HarmonicKind::None && note.harmonic == HarmonicKind::None) {
                note.harmonic = beatHarm;
                note.harmonicFret = static_cast<float>(note.fret);
                note.harmonicSemis = 12;
            }
            if (b.vibrato && !note.vibrato) note.vibrato = b.vibrato;
            b.notes.push_back(std::move(note));
        }
        if (ver_ >= 500) {
            const int16_t flags2 = i16();
            if (flags2 & 0x0800) u8();
        }
        if (!b.notes.empty()) b.rest = false;
        return empty;
    }

    void readChord(int /*strings*/) {
        if (ver_ >= 500) {
            skip(1 + 106);
            return;
        }
        const bool newFormat = boolean();
        if (!newFormat) {
            ibss();
            const int32_t firstFret = i32();
            if (firstFret != 0) skip(4 * ((ver_ >= 406) ? 7 : 6));
            return;
        }
        skip(ver_ >= 400 ? 106 : 124);
    }

    static int strokeTicks(int v) {
        switch (v) {
        case 1: case 2: return 30;
        case 3: return 60;
        case 4: return 120;
        case 5: return 240;
        case 6: return 480;
        default: return 0;
        }
    }

    void readBeatEffects(Beat& b, HarmonicKind& beatHarm) {
        if (ver_ < 400) {
            const uint8_t f1 = u8();
            if (f1 & 0x01) b.vibrato = 1;
            if (f1 & 0x02) b.vibrato = 2;
            if (f1 & 0x04) beatHarm = HarmonicKind::Natural;
            if (f1 & 0x08) beatHarm = HarmonicKind::Artificial;
            if (f1 & 0x20) {
                const uint8_t sel = u8();
                const int32_t value = i32();
                if (sel == 0) {
                    const float semis = -static_cast<float>(value) / 50.0f;
                    b.whammy = {{0.0f, 0.0f}, {0.5f, semis}, {1.0f, 0.0f}};
                } else {
                    b.tap = (sel == 1); b.slap = (sel == 2); b.pop = (sel == 3);
                }
            }
            if (f1 & 0x40) readStroke(b);
            return;
        }
        const int8_t f1 = i8();
        const int8_t f2 = i8();
        if (f1 & 0x01) b.vibrato = 1;
        if (f1 & 0x02) b.vibrato = 2;
        if (f1 & 0x20) {
            const int8_t sp = i8();
            b.tap = (sp == 1); b.slap = (sp == 2); b.pop = (sp == 3);
        }
        if (f2 & 0x04) b.whammy = readBend();
        if (f1 & 0x40) readStroke(b);
        if (f2 & 0x02) {
            const int8_t ps = i8();
            b.pickStroke = (ps == 1) ? -1 : (ps == 2) ? 1 : 0;
        }
    }

    void readStroke(Beat& b) {
        int a = i8(), c = i8();
        int down = a, up = c;
        if (ver_ >= 500) { up = a; down = c; }
        if (up > 0) { b.stroke = -1; b.strokeTicks = strokeTicks(up); }
        else if (down > 0) { b.stroke = 1; b.strokeTicks = strokeTicks(down); }
    }

    std::vector<BendPoint> readBend() {
        i8();  // type
        i32(); // value
        const int32_t n = i32();
        if (n < 0 || n > 128) throw std::runtime_error("bad bend point count");
        std::vector<BendPoint> pts;
        pts.reserve(n);
        for (int i = 0; i < n; ++i) {
            const int32_t pos = i32();
            const int32_t val = i32();
            boolean(); // vibrato
            pts.push_back({std::clamp(pos / 60.0f, 0.0f, 1.0f), val / 50.0f});
        }
        return pts;
    }

    // Returns the new tempo (or -1)
    int readMixTable() {
        i8(); // instrument
        if (ver_ >= 500) skip(16); // RSE instrument
        int8_t vals[6];
        for (auto& v : vals) v = i8();
        if (ver_ >= 500) ibss(); // tempo name
        const int32_t tempo = i32();
        for (int8_t v : vals) if (v >= 0) i8();
        if (tempo >= 0) {
            i8(); // duration
            if (ver_ > 500) boolean(); // hide tempo
        }
        if (ver_ >= 400) u8(); // all-tracks flags
        if (ver_ >= 500) {
            i8(); // wah
            if (ver_ > 500) { ibss(); ibss(); }
        }
        return (tempo > 0 && tempo < 2000) ? tempo : -1;
    }

    void readNote(Note& n, const Track& tr) {
        const uint8_t flags = u8();
        n.heavyAccent = (flags & 0x02) != 0;
        n.ghost = (flags & 0x04) != 0;
        n.accent = (flags & 0x40) != 0;
        int type = 1;
        if (flags & 0x20) type = u8();
        if (ver_ < 500 && (flags & 0x01)) { i8(); i8(); }
        if (flags & 0x10) {
            const int dyn = std::clamp<int>(i8(), 1, 8);
            n.velocity = 15 + 16 * (dyn - 1);
        }
        if (flags & 0x20) {
            const int f = i8();
            n.fret = (f >= 0 && f < 100) ? f : 0;
        }
        if (flags & 0x80) { i8(); i8(); }
        if (ver_ >= 500) {
            if (flags & 0x01) n.durationPercent = static_cast<float>(std::clamp(f64(), 0.05, 1.0));
            u8(); // flags2
        }
        n.tie = (type == 2);
        n.dead = (type == 3);
        if (flags & 0x08) readNoteEffects(n, tr);
    }

    void readGrace(Note& n) {
        int fret = 0, code = 0, transition = 0;
        bool dead = false;
        if (ver_ >= 500) {
            fret = u8();
            u8(); // velocity
            transition = u8();
            code = u8();
            dead = (u8() & 0x01) != 0;
        } else {
            fret = i8();
            u8(); // velocity
            transition = i8();
            code = u8();
            dead = (fret == -1);
        }
        code = std::clamp(code, 1, 7);
        n.graceFret = dead ? 0 : std::clamp(fret, 0, 30);
        n.graceDead = dead;
        n.graceTicks = kTicksWhole / (1 << (7 - code));
        n.graceTransition = (transition == 1) ? GraceTransition::Slide
                          : (transition == 2) ? GraceTransition::Bend
                          : (transition == 3) ? GraceTransition::Hammer : GraceTransition::None;
    }

    void readNoteEffects(Note& n, const Track& tr) {
        if (ver_ < 400) {
            const uint8_t f = u8();
            n.hammer = (f & 0x02) != 0;
            n.letRing = (f & 0x08) != 0;
            if (f & 0x01) n.bend = readBend();
            if (f & 0x10) readGrace(n);
            if (f & 0x04) n.slideOut = SlideOut::Shift;
            return;
        }
        const int8_t f1 = i8();
        const int8_t f2 = i8();
        n.hammer = (f1 & 0x02) != 0;
        n.letRing = (f1 & 0x08) != 0;
        n.staccato = (f2 & 0x01) != 0;
        n.palmMute = (f2 & 0x02) != 0;
        if (f2 & 0x40) n.vibrato = 1;
        if (f1 & 0x01) n.bend = readBend();
        if (f1 & 0x10) readGrace(n);
        if (f2 & 0x04) {
            const int v = i8();
            n.tremoloPickTicks = (v == 1) ? 480 : (v == 2) ? 240 : (v == 3) ? 120 : 240;
        }
        if (f2 & 0x08) {
            if (ver_ >= 500) {
                const uint8_t s = u8();
                if (s & 0x01) n.slideOut = SlideOut::Shift;
                else if (s & 0x02) n.slideOut = SlideOut::Legato;
                else if (s & 0x04) n.slideOut = SlideOut::OutDown;
                else if (s & 0x08) n.slideOut = SlideOut::OutUp;
                if (s & 0x10) n.slideIn = SlideIn::FromBelow;
                else if (s & 0x20) n.slideIn = SlideIn::FromAbove;
            } else {
                switch (i8()) {
                case -2: n.slideIn = SlideIn::FromAbove; break;
                case -1: n.slideIn = SlideIn::FromBelow; break;
                case 1: n.slideOut = SlideOut::Shift; break;
                case 2: n.slideOut = SlideOut::Legato; break;
                case 3: n.slideOut = SlideOut::OutDown; break;
                case 4: n.slideOut = SlideOut::OutUp; break;
                default: break;
                }
            }
        }
        if (f2 & 0x10) readHarmonic(n, tr);
        if (f2 & 0x20) {
            n.trillFret = std::clamp<int>(i8(), 0, 30);
            const int period = i8();
            n.trillTicks = (period == 1) ? 240 : (period == 2) ? 120 : (period == 3) ? 60 : 120;
        }
    }

    void readHarmonic(Note& n, const Track& tr) {
        const int type = i8();
        if (ver_ < 500) {
            switch (type) {
            case 1: n.harmonic = HarmonicKind::Natural; n.harmonicFret = static_cast<float>(n.fret); break;
            case 3: n.harmonic = HarmonicKind::Tapped; n.harmonicFret = static_cast<float>(n.fret + 12); break;
            case 4: n.harmonic = HarmonicKind::Pinch; break;
            case 5: n.harmonic = HarmonicKind::Semi; break;
            case 15: n.harmonic = HarmonicKind::Artificial; n.harmonicSemis = 24; break;
            case 17: n.harmonic = HarmonicKind::Artificial; n.harmonicSemis = 19; break;
            case 22: n.harmonic = HarmonicKind::Artificial; n.harmonicSemis = 12; break;
            default: break;
            }
            return;
        }
        switch (type) {
        case 1: n.harmonic = HarmonicKind::Natural; n.harmonicFret = static_cast<float>(n.fret); break;
        case 2: {
            const int semitone = u8();
            const int accidental = i8();
            const int octave = u8();
            n.harmonic = HarmonicKind::Artificial;
            const int open = (n.string >= 1 && n.string <= tr.stringCount()) ? tr.tuning[n.string - 1] : 40;
            const int diff = (((semitone + accidental) - (open + n.fret)) % 12 + 12) % 12;
            n.harmonicSemis = (diff == 7) ? 19 : (diff == 4) ? 28 : (octave >= 2 ? 24 : 12);
            break;
        }
        case 3: {
            const int f = u8();
            n.harmonic = HarmonicKind::Tapped;
            n.harmonicFret = static_cast<float>((f > n.fret) ? f : n.fret + 12);
            break;
        }
        case 4: n.harmonic = HarmonicKind::Pinch; break;
        case 5: n.harmonic = HarmonicKind::Semi; break;
        default: break;
        }
    }

    const std::vector<uint8_t>& d_;
    size_t p_ = 0;
    int ver_ = 500;
};

// ============================================================================ GPX container (GP6)
class GpxContainer {
public:
    // Returns the bytes of the named file inside a BCFZ/BCFS container
    static std::vector<uint8_t> extract(const std::vector<uint8_t>& file, const std::string& wanted) {
        if (file.size() < 8) throw std::runtime_error("gpx: file too small");
        std::vector<uint8_t> fs;
        if (std::memcmp(file.data(), "BCFZ", 4) == 0) {
            fs = decompress(file);
        } else if (std::memcmp(file.data(), "BCFS", 4) == 0) {
            fs.assign(file.begin() + 4, file.end());
        } else {
            throw std::runtime_error("gpx: unknown container header");
        }
        return readFileSystem(fs, wanted);
    }

private:
    struct BitReader {
        const std::vector<uint8_t>& d;
        size_t pos;
        int bitPos = 8;
        uint8_t cur = 0;
        bool eof = false;
        int bit() {
            if (bitPos >= 8) {
                if (pos >= d.size()) { eof = true; throw std::out_of_range("eof"); }
                cur = d[pos++];
                bitPos = 0;
            }
            const int v = (cur >> (7 - bitPos)) & 1;
            ++bitPos;
            return v;
        }
        int bits(int n) { int v = 0; for (int i = n - 1; i >= 0; --i) v |= bit() << i; return v; }
        int bitsReversed(int n) { int v = 0; for (int i = 0; i < n; ++i) v |= bit() << i; return v; }
    };

    static std::vector<uint8_t> decompress(const std::vector<uint8_t>& file) {
        const uint32_t expected = file[4] | (file[5] << 8) | (file[6] << 16) | (static_cast<uint32_t>(file[7]) << 24);
        if (expected > 256u * 1024u * 1024u) throw std::runtime_error("gpx: implausible size");
        std::vector<uint8_t> out;
        out.reserve(expected);
        BitReader br{file, 8};
        try {
            while (out.size() < expected) {
                if (br.bits(1) == 1) {
                    const int wordSize = br.bits(4);
                    const size_t offset = static_cast<size_t>(br.bitsReversed(wordSize));
                    const size_t size = static_cast<size_t>(br.bitsReversed(wordSize));
                    if (offset == 0 || offset > out.size()) throw std::runtime_error("gpx: bad back-reference");
                    const size_t src = out.size() - offset;
                    const size_t n = std::min(offset, size);
                    for (size_t i = 0; i < n; ++i) out.push_back(out[src + i]);
                } else {
                    const int size = br.bitsReversed(2);
                    for (int i = 0; i < size; ++i) out.push_back(static_cast<uint8_t>(br.bits(8)));
                }
            }
        } catch (const std::out_of_range&) {
            // end of the bit stream: keep what was decoded
        }
        if (out.size() < 4 || std::memcmp(out.data(), "BCFS", 4) != 0) throw std::runtime_error("gpx: bad BCFS payload");
        out.erase(out.begin(), out.begin() + 4);
        return out;
    }

    static std::vector<uint8_t> readFileSystem(const std::vector<uint8_t>& data, const std::string& wanted) {
        constexpr size_t kSector = 0x1000;
        auto getInt = [&](size_t o) -> uint32_t {
            if (o + 4 > data.size()) return 0;
            return data[o] | (data[o + 1] << 8) | (data[o + 2] << 16) | (static_cast<uint32_t>(data[o + 3]) << 24);
        };
        size_t offset = kSector;
        while (offset + 3 < data.size()) {
            if (getInt(offset) == 2) {
                std::string name;
                for (size_t i = 0; i < 127 && offset + 4 + i < data.size(); ++i) {
                    const char c = static_cast<char>(data[offset + 4 + i]);
                    if (c == 0) break;
                    name += c;
                }
                const uint32_t size = getInt(offset + 0x8c);
                const bool keep = name.size() >= wanted.size() &&
                                  name.compare(name.size() - wanted.size(), wanted.size(), wanted) == 0;
                std::vector<uint8_t> file;
                size_t ptr = offset + 0x94;
                for (int guard = 0; guard < 1 << 20; ++guard, ptr += 4) {
                    const uint32_t sector = getInt(ptr);
                    if (sector == 0) break;
                    const size_t so = static_cast<size_t>(sector) * kSector;
                    offset = std::max(offset, so);
                    if (keep && file.size() < size && so < data.size()) {
                        const size_t n = std::min(kSector, data.size() - so);
                        file.insert(file.end(), data.begin() + so, data.begin() + so + n);
                    }
                }
                if (keep) {
                    if (file.size() > size) file.resize(size);
                    return file;
                }
            }
            offset += kSector;
        }
        throw std::runtime_error("gpx: " + wanted + " not found");
    }
};

// ============================================================================ GPIF (GP6/7/8 XML)
class GpifReader {
public:
    static Song read(const std::string& xml, const std::string& format) {
        const XmlNode root = XmlParser::parse(xml);
        if (root.name != "GPIF") throw std::runtime_error("gpif: root element is <" + root.name + ">");
        GpifReader r(root);
        Song song = r.build();
        song.format = format;
        return song;
    }

private:
    explicit GpifReader(const XmlNode& root) : root_(root) {}

    using Index = std::unordered_map<std::string, const XmlNode*>;

    static void indexChildren(const XmlNode* parent, Index& idx) {
        if (!parent) return;
        for (const auto& c : parent->children) idx[c.attr("id")] = &c;
    }
    static std::vector<std::string> split(const std::string& s) {
        std::vector<std::string> out;
        size_t i = 0;
        while (i < s.size()) {
            while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            const size_t b = i;
            while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            if (i > b) out.push_back(s.substr(b, i - b));
        }
        return out;
    }
    static int toInt(const std::string& s, int def = 0) {
        if (s.empty()) return def;
        char* end = nullptr;
        const long v = std::strtol(s.c_str(), &end, 10);
        return (end == s.c_str()) ? def : static_cast<int>(v);
    }
    static double toDouble(const std::string& s, double def = 0.0) {
        if (s.empty()) return def;
        char* end = nullptr;
        const double v = std::strtod(s.c_str(), &end);
        return (end == s.c_str()) ? def : v;
    }
    static bool ieq(const std::string& a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
        return true;
    }

    // <Properties><Property name="X">...</Property></Properties>
    static const XmlNode* property(const XmlNode* owner, std::string_view name) {
        const XmlNode* props = owner ? owner->child("Properties") : nullptr;
        if (!props) return nullptr;
        for (const auto& p : props->children)
            if (p.name == "Property" && p.attr("name") == name) return &p;
        return nullptr;
    }
    static bool propEnabled(const XmlNode* owner, std::string_view name) {
        const XmlNode* p = property(owner, name);
        return p && p->child("Enable");
    }
    static double propFloat(const XmlNode* owner, std::string_view name, double def) {
        const XmlNode* p = property(owner, name);
        if (!p) return def;
        if (const XmlNode* f = p->child("Float")) return toDouble(f->text, def);
        if (const XmlNode* f = p->child("Int")) return toDouble(f->text, def);
        return def;
    }

    static int rhythmTicks(const XmlNode* r) {
        if (!r) return kTicksPerQuarter;
        const std::string v = r->childText("NoteValue", "Quarter");
        int t = kTicksPerQuarter;
        if (v == "Long") t = 4 * kTicksWhole;
        else if (v == "DoubleWhole") t = 2 * kTicksWhole;
        else if (v == "Whole") t = kTicksWhole;
        else if (v == "Half") t = kTicksWhole / 2;
        else if (v == "Quarter") t = kTicksWhole / 4;
        else if (v == "Eighth") t = kTicksWhole / 8;
        else if (v == "16th") t = kTicksWhole / 16;
        else if (v == "32nd") t = kTicksWhole / 32;
        else if (v == "64th") t = kTicksWhole / 64;
        else if (v == "128th") t = kTicksWhole / 128;
        else if (v == "256th") t = kTicksWhole / 256;
        if (const XmlNode* dot = r->child("AugmentationDot")) {
            const int dots = toInt(dot->attr("count"), 1);
            if (dots == 1) t = t * 3 / 2;
            else if (dots >= 2) t = t * 7 / 4;
        }
        if (const XmlNode* tup = r->child("PrimaryTuplet")) {
            const int num = toInt(tup->attr("num"), 1), den = toInt(tup->attr("den"), 1);
            if (num > 0 && den > 0) t = t * den / num;
        }
        return t;
    }

    // Bend / whammy curve from Origin/Middle/Destination value+offset properties
    static std::vector<BendPoint> curve(double ov, double oo, double mv, double mo1, double mo2, bool hasMiddle,
                                        double dv, double dOff) {
        std::vector<BendPoint> pts;
        pts.push_back({static_cast<float>(std::clamp(oo / 100.0, 0.0, 1.0)), static_cast<float>(ov / 50.0)});
        if (hasMiddle) {
            const double a = (mo1 >= 0.0) ? mo1 : 50.0;
            pts.push_back({static_cast<float>(std::clamp(a / 100.0, 0.0, 1.0)), static_cast<float>(mv / 50.0)});
            if (mo2 >= 0.0 && mo2 > a)
                pts.push_back({static_cast<float>(std::clamp(mo2 / 100.0, 0.0, 1.0)), static_cast<float>(mv / 50.0)});
        }
        pts.push_back({static_cast<float>(std::clamp(dOff / 100.0, 0.0, 1.0)), static_cast<float>(dv / 50.0)});
        std::stable_sort(pts.begin(), pts.end(), [](const BendPoint& x, const BendPoint& y) { return x.pos < y.pos; });
        return pts;
    }

    static int dynamicVelocity(const std::string& d) {
        static const char* const kNames[8] = {"PPP", "PP", "P", "MP", "MF", "F", "FF", "FFF"};
        for (int i = 0; i < 8; ++i) if (d == kNames[i]) return 15 + 16 * i;
        return -1;
    }

    Song build() {
        Song song;
        if (const XmlNode* score = root_.child("Score")) {
            song.title = score->childText("Title");
            song.artist = score->childText("Artist");
            song.album = score->childText("Album");
        }
        const XmlNode* tracksNode = root_.child("Tracks");
        const XmlNode* masterBarsNode = root_.child("MasterBars");
        if (!tracksNode || !masterBarsNode) throw std::runtime_error("gpif: missing Tracks or MasterBars");
        indexChildren(root_.child("Bars"), bars_);
        indexChildren(root_.child("Voices"), voices_);
        indexChildren(root_.child("Beats"), beats_);
        indexChildren(root_.child("Notes"), notes_);
        indexChildren(root_.child("Rhythms"), rhythms_);

        // Tracks, in MasterTrack order when given
        Index trackIdx;
        indexChildren(tracksNode, trackIdx);
        std::vector<const XmlNode*> trackNodes;
        const XmlNode* master = root_.child("MasterTrack");
        if (master && master->child("Tracks")) {
            for (const auto& id : split(master->childText("Tracks"))) {
                auto it = trackIdx.find(id);
                if (it != trackIdx.end()) trackNodes.push_back(it->second);
            }
        }
        if (trackNodes.empty()) for (const auto& c : tracksNode->children) if (c.name == "Track") trackNodes.push_back(&c);

        std::vector<int> staffOffset;
        int staffTotal = 0;
        for (const XmlNode* tn : trackNodes) {
            Track tr;
            tr.name = tn->childText("Name");
            const XmlNode* staves = tn->child("Staves");
            const XmlNode* firstStaff = staves ? staves->child("Staff") : nullptr;
            const XmlNode* tun = property(firstStaff, "Tuning");
            if (!tun) tun = property(tn, "Tuning");
            if (tun) {
                const auto pitches = split(tun->childText("Pitches"));
                for (auto it = pitches.rbegin(); it != pitches.rend(); ++it) tr.tuning.push_back(toInt(*it, 40));
            }
            const XmlNode* capo = property(firstStaff, "CapoFret");
            if (!capo) capo = property(tn, "CapoFret");
            if (capo) tr.capo = std::clamp(toInt(capo->childText("Fret")), 0, 24);
            if (const XmlNode* is = tn->child("InstrumentSet")) {
                if (ieq(is->childText("Type"), "drumKit")) tr.percussion = true;
            }
            for (const char* midiNode : {"GeneralMidi", "MidiConnection", "MIDISettings"}) {
                if (const XmlNode* gm = tn->child(midiNode))
                    if (gm->attr("table") == "Percussion") tr.percussion = true;
            }
            int nStaves = 1;
            if (staves) {
                nStaves = 0;
                for (const auto& c : staves->children) if (c.name == "Staff") ++nStaves;
                nStaves = std::max(1, nStaves);
            } else if (const XmlNode* inst = tn->child("Instrument")) {
                const std::string ref = inst->attr("ref");
                if (ref.size() >= 3 && (ref.compare(ref.size() - 3, 3, "-gs") == 0 || ref.find("GrandStaff") != std::string::npos)) nStaves = 2;
            }
            staffOffset.push_back(staffTotal);
            staffTotal += nStaves;
            song.tracks.push_back(std::move(tr));
        }

        // Master bars
        std::vector<std::vector<std::string>> barsOfMaster;
        for (const auto& mbn : masterBarsNode->children) {
            if (mbn.name != "MasterBar") continue;
            MasterBar mb;
            const std::string time = mbn.childText("Time", "4/4");
            const size_t slash = time.find('/');
            mb.num = std::clamp(toInt(time.substr(0, slash), 4), 1, 64);
            mb.den = (slash != std::string::npos) ? std::clamp(toInt(time.substr(slash + 1), 4), 1, 64) : 4;
            if (const XmlNode* rep = mbn.child("Repeat")) {
                mb.repeatStart = ieq(rep->attr("start"), "true");
                if (ieq(rep->attr("end"), "true")) mb.repeatCount = std::max(2, toInt(rep->attr("count"), 2));
            }
            for (const auto& e : split(mbn.childText("AlternateEndings"))) {
                const int k = toInt(e);
                if (k >= 1 && k <= 32) mb.altEndings |= 1u << (k - 1);
            }
            if (const XmlNode* sec = mbn.child("Section")) {
                mb.marker = sec->childText("Text");
                if (mb.marker.empty()) mb.marker = sec->childText("Letter");
            }
            barsOfMaster.push_back(split(mbn.childText("Bars")));
            song.masterBars.push_back(std::move(mb));
        }
        if (song.masterBars.empty()) throw std::runtime_error("gpif: no bars");

        // Tempo automations
        if (master) {
            if (const XmlNode* autos = master->child("Automations")) {
                for (const auto& a : autos->children) {
                    if (a.name != "Automation" || a.childText("Type") != "Tempo") continue;
                    const int bar = toInt(a.childText("Bar"), 0);
                    const double pos = toDouble(a.childText("Position"), 0.0);
                    const auto parts = split(a.childText("Value"));
                    if (parts.empty()) continue;
                    double bpm = toDouble(parts[0], 120.0);
                    int ref = (parts.size() > 1) ? toInt(parts[1], 2) : 2;
                    if (ref < 1 || ref > 5) ref = 2;
                    static constexpr double kRef[6] = {1.0, 0.5, 1.0, 1.5, 2.0, 3.0};
                    bpm *= kRef[ref];
                    if (bpm <= 0.0 || bpm > 2000.0) continue;
                    if (bar == 0 && pos <= 0.0 && song.masterBars[0].tempos.empty()) song.tempo = bpm;
                    if (bar < 0 || bar >= static_cast<int>(song.masterBars.size())) continue;
                    MasterBar& mb = song.masterBars[bar];
                    const int tick = static_cast<int>(std::lround(std::clamp(pos, 0.0, 1.0) * mb.lengthTicks()));
                    mb.tempos.push_back({tick, bpm});
                }
                for (auto& mb : song.masterBars)
                    std::stable_sort(mb.tempos.begin(), mb.tempos.end(),
                                     [](const TempoChange& x, const TempoChange& y) { return x.tick < y.tick; });
            }
        }

        // Bars -> voices -> beats -> notes
        for (size_t t = 0; t < song.tracks.size(); ++t) {
            Track& tr = song.tracks[t];
            tr.bars.resize(song.masterBars.size());
            int lastVelocity = 95;
            for (size_t m = 0; m < song.masterBars.size(); ++m) {
                const auto& ids = barsOfMaster[m];
                const size_t si = static_cast<size_t>(staffOffset[t]);
                if (si >= ids.size()) continue;
                auto bit = bars_.find(ids[si]);
                if (bit == bars_.end()) continue;
                for (const auto& vid : split(bit->second->childText("Voices"))) {
                    if (vid == "-1") continue;
                    auto vit = voices_.find(vid);
                    if (vit == voices_.end()) continue;
                    std::vector<Beat> beats;
                    int tick = 0;
                    for (const auto& bid : split(vit->second->childText("Beats"))) {
                        auto bt = beats_.find(bid);
                        if (bt == beats_.end()) continue;
                        Beat b = readBeat(*bt->second, tr, lastVelocity);
                        b.startTick = tick;
                        tick += b.durationTicks;
                        beats.push_back(std::move(b));
                    }
                    tr.bars[m].voices.push_back(std::move(beats));
                }
            }
        }
        return song;
    }

    Beat readBeat(const XmlNode& bn, const Track& tr, int& lastVelocity) {
        Beat b;
        const XmlNode* rh = nullptr;
        if (const XmlNode* r = bn.child("Rhythm")) {
            auto it = rhythms_.find(r->attr("ref"));
            if (it != rhythms_.end()) rh = it->second;
        }
        const int ticks = rhythmTicks(rh);
        if (bn.child("GraceNotes")) {
            b.graceBeat = true;
            b.graceTicks = ticks;
            b.durationTicks = 0;
        } else {
            b.durationTicks = ticks;
        }
        const int dyn = dynamicVelocity(bn.childText("Dynamic"));
        if (dyn > 0) lastVelocity = dyn;
        if (const XmlNode* p = property(&bn, "Brush")) {
            b.stroke = (p->childText("Direction") == "Up") ? -1 : 1;
            b.strokeTicks = 60;
        }
        if (const XmlNode* arp = bn.child("Arpeggio")) {
            b.stroke = (arp->text == "Up") ? -1 : 1;
            b.strokeTicks = 120;
        }
        if (const XmlNode* p = property(&bn, "PickStroke")) b.pickStroke = (p->childText("Direction") == "Up") ? -1 : 1;
        b.slap = propEnabled(&bn, "Slapped");
        b.pop = propEnabled(&bn, "Popped");
        const std::string trem = bn.childText("Tremolo");
        if (trem == "1/2") b.tremoloPickTicks = 480;
        else if (trem == "1/4") b.tremoloPickTicks = 240;
        else if (trem == "1/8") b.tremoloPickTicks = 120;
        if (propEnabled(&bn, "WhammyBar") || property(&bn, "WhammyBarDestinationValue")) {
            const bool hasMid = property(&bn, "WhammyBarMiddleValue") != nullptr;
            b.whammy = curve(propFloat(&bn, "WhammyBarOriginValue", 0), propFloat(&bn, "WhammyBarOriginOffset", 0),
                             propFloat(&bn, "WhammyBarMiddleValue", 0), propFloat(&bn, "WhammyBarMiddleOffset1", -1),
                             propFloat(&bn, "WhammyBarMiddleOffset2", -1), hasMid,
                             propFloat(&bn, "WhammyBarDestinationValue", 0), propFloat(&bn, "WhammyBarDestinationOffset", 100));
        } else if (const XmlNode* w = bn.child("Whammy")) {
            b.whammy = curve(toDouble(w->attr("originValue")), toDouble(w->attr("originOffset")),
                             toDouble(w->attr("middleValue")), toDouble(w->attr("middleOffset1"), -1),
                             toDouble(w->attr("middleOffset2"), -1), !w->attr("middleValue").empty(),
                             toDouble(w->attr("destinationValue")), toDouble(w->attr("destinationOffset"), 100));
        }
        bool flat = true;
        for (const auto& p : b.whammy) if (std::abs(p.semis) > 1e-3f) flat = false;
        if (flat) b.whammy.clear();

        const XmlNode* vib = property(&bn, "VibratoWTremBar");
        if (vib) b.vibrato = (vib->childText("Strength") == "Wide") ? 2 : 1;

        for (const auto& nid : split(bn.childText("Notes"))) {
            auto it = notes_.find(nid);
            if (it == notes_.end()) continue;
            Note n = readNote(*it->second, tr);
            n.velocity = lastVelocity;
            if (n.string < 1 || n.string > tr.stringCount()) continue;
            if (b.vibrato && !n.vibrato) n.vibrato = b.vibrato;
            if (n.tapped) b.tap = true;
            b.notes.push_back(std::move(n));
        }
        b.rest = b.notes.empty();
        return b;
    }

    Note readNote(const XmlNode& nn, const Track& tr) {
        Note n;
        const int strings = std::max(1, tr.stringCount());
        if (const XmlNode* p = property(&nn, "String")) n.string = strings - toInt(p->childText("String"), 0);
        if (const XmlNode* p = property(&nn, "Fret")) n.fret = std::clamp(toInt(p->childText("Fret"), 0), 0, 40);
        n.dead = propEnabled(&nn, "Muted");
        n.palmMute = propEnabled(&nn, "PalmMuted");
        n.hammer = propEnabled(&nn, "HopoOrigin");
        n.tapped = propEnabled(&nn, "Tapped") || propEnabled(&nn, "LeftHandTapped");
        if (const XmlNode* p = property(&nn, "Slide")) {
            const int f = toInt(p->childText("Flags"), 0);
            if (f & 1) n.slideOut = SlideOut::Shift;
            else if (f & 2) n.slideOut = SlideOut::Legato;
            else if (f & 4) n.slideOut = SlideOut::OutDown;
            else if (f & 8) n.slideOut = SlideOut::OutUp;
            if (f & 16) n.slideIn = SlideIn::FromBelow;
            else if (f & 32) n.slideIn = SlideIn::FromAbove;
        }
        if (propEnabled(&nn, "Bended") || property(&nn, "BendDestinationValue")) {
            const bool hasMid = property(&nn, "BendMiddleValue") != nullptr;
            n.bend = curve(propFloat(&nn, "BendOriginValue", 0), propFloat(&nn, "BendOriginOffset", 0),
                           propFloat(&nn, "BendMiddleValue", 0), propFloat(&nn, "BendMiddleOffset1", -1),
                           propFloat(&nn, "BendMiddleOffset2", -1), hasMid,
                           propFloat(&nn, "BendDestinationValue", 0), propFloat(&nn, "BendDestinationOffset", 100));
            bool flat = true;
            for (const auto& p : n.bend) if (std::abs(p.semis) > 1e-3f) flat = false;
            if (flat) n.bend.clear();
        }
        if (const XmlNode* p = property(&nn, "HarmonicType")) {
            const std::string h = p->childText("HType");
            const XmlNode* hf = property(&nn, "HarmonicFret");
            const float hfret = hf ? static_cast<float>(toDouble(hf->childText("HFret"), 12.0)) : 12.0f;
            if (ieq(h, "natural")) { n.harmonic = HarmonicKind::Natural; n.harmonicFret = hfret; }
            else if (ieq(h, "artificial")) {
                n.harmonic = HarmonicKind::Artificial;
                const int r = static_cast<int>(std::lround(hfret));
                n.harmonicSemis = (r == 7 || r == 19) ? 19 : (r == 5 || r == 24) ? 24 : (r == 4 || r == 9 || r == 16) ? 28 : 12;
            }
            else if (ieq(h, "pinch")) n.harmonic = HarmonicKind::Pinch;
            else if (ieq(h, "tap")) { n.harmonic = HarmonicKind::Tapped; n.harmonicFret = static_cast<float>(n.fret) + hfret; }
            else if (ieq(h, "semi") || ieq(h, "feedback")) n.harmonic = HarmonicKind::Semi;
        }
        if (const XmlNode* tie = nn.child("Tie")) n.tie = ieq(tie->attr("destination"), "true");
        if (const XmlNode* v = nn.child("Vibrato")) n.vibrato = (v->text == "Wide") ? 2 : 1;
        if (nn.child("LetRing")) n.letRing = true;
        if (const XmlNode* aa = nn.child("AntiAccent")) n.ghost = ieq(aa->text, "normal");
        if (const XmlNode* acc = nn.child("Accent")) {
            const int a = toInt(acc->text, 0);
            n.staccato = (a & 0x01) != 0;
            n.heavyAccent = (a & 0x04) != 0;
            n.accent = (a & 0x08) != 0;
        }
        if (const XmlNode* tr2 = nn.child("Trill")) {
            // GPIF stores the trill note as a MIDI pitch (GP3-5 store a fret): convert it,
            // falling back to a fret for files that hold a small fret number instead
            const int v = toInt(tr2->text, -1);
            const int open = (n.string >= 1 && n.string <= tr.stringCount()) ? tr.tuning[n.string - 1] : 0;
            n.trillFret = (v - open >= 0 && v - open <= 30) ? v - open : (v >= 0 && v <= 30) ? v : -1;
            n.trillTicks = 120;
        }
        return n;
    }

    const XmlNode& root_;
    Index bars_, voices_, beats_, notes_, rhythms_;
};

// ============================================================================ entry point
inline Song loadSong(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 4) throw std::runtime_error("file too small");
    if (bytes.size() > 31 && bytes[0] >= 18 && std::memcmp(bytes.data() + 1, "FICHIER GUITAR PRO", 18) == 0)
        return Gp345Reader::read(bytes);
    if (std::memcmp(bytes.data(), "BCFZ", 4) == 0 || std::memcmp(bytes.data(), "BCFS", 4) == 0) {
        const auto gpif = GpxContainer::extract(bytes, "score.gpif");
        return GpifReader::read(std::string(gpif.begin(), gpif.end()), "GP6 (.gpx)");
    }
    if (bytes[0] == 'P' && bytes[1] == 'K' && bytes[2] == 3 && bytes[3] == 4) {
        std::vector<uint8_t> gpif;
        if (!zipExtract(bytes, "Content/score.gpif", gpif) && !zipExtract(bytes, "score.gpif", gpif))
            throw std::runtime_error("zip archive has no score.gpif (not a Guitar Pro 7/8 file)");
        return GpifReader::read(std::string(gpif.begin(), gpif.end()), "GP7 (.gp)");
    }
    throw std::runtime_error("not a Guitar Pro file (unrecognised header)");
}

} // namespace pg::tab
