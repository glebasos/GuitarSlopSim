// Guitar Pro tablature tool: parse checks, track listing and offline rendering through the
// physical engine.
//   physguitar_tabtool scan <dir>                     parse every file, print a summary line each
//   physguitar_tabtool info <file>                    tracks, tunings, bars, tempo
//   physguitar_tabtool render <file> <out.wav> [--track N] [--seconds S] [--instrument 0-9]

#include "core/output_stage.h"
#include "core/wav_writer.h"
#include "tab/gp_reader.h"
#include "tab/tab_compiler.h"
#include "tab/tab_player.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace pg::tab;

namespace {

std::vector<uint8_t> readFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open file");
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string noteName(int midi) {
    static const char* const kN[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (midi < 0 || midi > 127) return "?";
    return std::string(kN[midi % 12]) + std::to_string(midi / 12 - 1);
}

std::string tuningString(const Track& t) {
    std::string s;
    for (int i = t.stringCount() - 1; i >= 0; --i) s += noteName(t.tuning[i]) + (i ? " " : "");
    return s;
}

std::string asciiOnly(const std::string& s) {
    std::string o;
    for (char c : s) o += (static_cast<unsigned char>(c) < 0x80 && c >= 0x20) ? c : '?';
    return o;
}

struct Counts { int notes = 0, beats = 0, ties = 0, hammers = 0, slides = 0, bends = 0, harmonics = 0, dead = 0, pm = 0; };

Counts countTrack(const Track& t) {
    Counts c;
    for (const auto& bar : t.bars)
        for (const auto& v : bar.voices)
            for (const auto& b : v) {
                ++c.beats;
                for (const auto& n : b.notes) {
                    ++c.notes;
                    c.ties += n.tie; c.hammers += n.hammer; c.dead += n.dead; c.pm += n.palmMute;
                    c.slides += (n.slideOut != SlideOut::None || n.slideIn != SlideIn::None);
                    c.bends += !n.bend.empty();
                    c.harmonics += (n.harmonic != HarmonicKind::None);
                }
            }
    return c;
}

int scan(const fs::path& dir) {
    int ok = 0, bad = 0;
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(dir)) if (e.is_regular_file()) files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (const auto& p : files) {
        const auto u8 = p.filename().u8string(); const std::string name = asciiOnly(std::string(u8.begin(), u8.end()));
        std::vector<uint8_t> bytes;
        try { bytes = readFile(p); } catch (...) { continue; }
        const bool gp = bytes.size() > 4 &&
                        ((bytes[0] >= 18 && std::memcmp(bytes.data() + 1, "FICHIER GUITAR PRO", 18) == 0) ||
                         std::memcmp(bytes.data(), "BCFZ", 4) == 0 || std::memcmp(bytes.data(), "BCFS", 4) == 0 ||
                         (bytes[0] == 'P' && bytes[1] == 'K'));
        if (!gp) { std::printf("  skip  %s\n", name.c_str()); continue; }
        try {
            const auto t0 = std::chrono::steady_clock::now();
            Song s = loadSong(bytes);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            int notes = 0, playable = 0, badTuning = 0;
            for (const auto& t : s.tracks) {
                notes += countTrack(t).notes;
                if (t.playable()) ++playable;
                for (int m : t.tuning) if (!t.percussion && (m < 20 || m > 90)) ++badTuning;
            }
            std::printf("  OK    %-12s %3zu trk (%d gtr) %4zu bars %6d notes tempo %5.1f %6.1f ms  %s%s\n",
                        s.format.substr(0, 12).c_str(), s.tracks.size(), playable, s.masterBars.size(), notes, s.tempo, ms,
                        name.c_str(), badTuning ? "  [SUSPICIOUS TUNING]" : "");
            ++ok;
        } catch (const std::exception& e) {
            std::printf("  FAIL  %s : %s\n", name.c_str(), e.what());
            ++bad;
        }
    }
    std::printf("\n%d parsed, %d failed\n", ok, bad);
    return bad ? 1 : 0;
}

int info(const fs::path& file) {
    Song s = loadSong(readFile(file));
    std::printf("%s | \"%s\" by \"%s\" | %zu bars | tempo %.1f\n", s.format.c_str(), asciiOnly(s.title).c_str(),
                asciiOnly(s.artist).c_str(), s.masterBars.size(), s.tempo);
    int repeats = 0, endings = 0, tempos = 0;
    for (const auto& mb : s.masterBars) { repeats += mb.repeatCount > 0; endings += mb.altEndings != 0; tempos += static_cast<int>(mb.tempos.size()); }
    std::printf("repeat ends %d, alternate-ending bars %d, tempo changes %d\n", repeats, endings, tempos);
    for (size_t i = 0; i < s.tracks.size(); ++i) {
        const Track& t = s.tracks[i];
        const Counts c = countTrack(t);
        std::printf("  [%zu] %-28s %s%d str  %-22s capo %d  notes %5d  tie %d hp %d sl %d bend %d harm %d dead %d pm %d\n",
                    i, asciiOnly(t.name).substr(0, 28).c_str(), t.percussion ? "DRUMS " : "", t.stringCount(),
                    tuningString(t).c_str(), t.capo, c.notes, c.ties, c.hammers, c.slides, c.bends, c.harmonics, c.dead, c.pm);
    }
    return 0;
}

int render(const fs::path& file, const fs::path& outWav, int track, double seconds, int instrument, double start, bool lineOut, double ampGain) {
    Song s = loadSong(readFile(file));
    const auto playable = playableTracks(s);
    if (playable.empty()) { std::puts("no playable guitar track"); return 1; }
    if (track < 0) track = defaultTrack(s);
    if (track >= static_cast<int>(s.tracks.size())) { std::puts("track out of range"); return 1; }
    const auto c0 = std::chrono::steady_clock::now();
    CompiledTab tab = TabCompiler::compile(s, track);
    const double compileMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
    std::printf("track %d \"%s\" | tuning %s | engine %s%s | %zu bars played | %.1f s | %zu actions | %d unplayable | compile %.1f ms\n",
                track, asciiOnly(tab.trackName).c_str(), tab.tuningText.c_str(),
                tab.retuned ? "retuned" : "standard", tab.remapped ? " (pitch-remapped)" : "",
                tab.bars.size(), tab.duration, tab.actions.size(), tab.unplayableNotes, compileMs);
    int counts[12] = {};
    for (const auto& a : tab.actions) counts[static_cast<int>(a.op)]++;
    std::printf("ops: fret %d pluck %d harm %d hammer %d tap %d slide %d dead %d release %d bendcurves %zu\n",
                counts[0], counts[1], counts[2], counts[3], counts[4], counts[5], counts[6], counts[7], tab.curves.size());

    const int fs = 48000;
    auto enginePtr = std::make_unique<pg::GuitarEngine>(); // large: keep it off the 1 MB stack
    pg::GuitarEngine& engine = *enginePtr;
    // 4/5/7/8-string tracks need their native instrument; 6-string tracks play on the chosen one
    pg::InstrumentType inst = static_cast<pg::InstrumentType>(std::clamp(instrument, 0, pg::kNumInstruments - 1));
    if (tab.nativeInstrument != pg::InstrumentType::Count) inst = tab.nativeInstrument;
    else if (pg::instrumentNumCoursesHint(inst) != 6) inst = pg::InstrumentType::ElectricStrat;
    std::printf("instrument: %s\n", pg::instrumentName(inst));
    engine.init(inst, fs, pg::StringSolverType::ModalSav, &tab.engineTuning);
    TabPlayer player;
    player.init(fs);
    player.setTab(engine, &tab);
    if (start > 0) player.seek(engine, start);
    player.play();
    const double total = std::min(seconds > 0 ? seconds : 1e9, tab.duration + 2.5 - start);
    const size_t n = static_cast<size_t>(total * fs);
    std::vector<double> L(n), R(n);
    engine.setHumanize(0.4);
    pg::OutputStage out;
    out.setElectricOutput(lineOut ? pg::ElectricOutput::LineOut : pg::ElectricOutput::Amp);
    out.setAmp(ampGain, 0.5, 0.5, 0.5);
    out.init(fs);
    size_t nonFinite = 0;
    double peak = 0.0, sumSq = 0.0;
    const auto r0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < n; ++i) {
        player.tick(engine);
        double l = 0, r = 0;
        engine.stepHostSample(l, r);
        if (!std::isfinite(l) || !std::isfinite(r)) { ++nonFinite; l = r = 0; }
        out.process(engine, l, r, L[i], R[i]);
        peak = std::max(peak, std::abs(L[i]));
        sumSq += L[i] * L[i];
    }
    const double renderS = std::chrono::duration<double>(std::chrono::steady_clock::now() - r0).count();
    std::printf("rendered %.1f s in %.1f s (%.2fx realtime) | peak %.3f rms %.4f | non-finite %zu\n",
                total, renderS, total / renderS, peak, std::sqrt(sumSq / std::max<size_t>(1, n)), nonFinite);
    const auto outU8 = outWav.u8string();
    pg::writeWav24(std::string(outU8.begin(), outU8.end()), L, R, fs, false, 0.0);
    return nonFinite ? 1 : 0;
}

int dump(const fs::path& file, int track, int count) {
    Song s = loadSong(readFile(file));
    if (track < 0) track = std::max(0, defaultTrack(s));
    CompiledTab tab = TabCompiler::compile(s, track);
    static const char* const kOp[] = {"Fret", "Pluck", "Harm", "Hammer", "Tap", "Slide", "Dead", "Release", "Vib", "Palm", "Bend", "AllOff"};
    int shown = 0;
    for (const auto& a : tab.actions) {
        if (a.op == Op::Palm || a.op == Op::Vibrato || (a.op == Op::Bend && a.idx < 0)) continue;
        const bool pitched = a.op == Op::Fret || a.op == Op::Hammer || a.op == Op::Tap || a.op == Op::SlideTo;
        std::printf("%8.3f  %-7s str %d (%s) fret %2d %s\n", a.t, kOp[static_cast<int>(a.op)], a.s,
                    midiNoteName(tab.engineTuning[a.s]).c_str(), a.fret,
                    pitched ? midiNoteName(tab.engineTuning[a.s] + a.fret).c_str() : "");
        if (a.op == Op::Bend && a.idx >= 0) {
            const auto& c = tab.curves[a.idx];
            std::printf("          curve:");
            for (int k = 0; k < c.count; ++k) std::printf(" (%+.3fs %+.2f st)", tab.curvePts[c.first + k].t - a.t, tab.curvePts[c.first + k].semis);
            std::printf("\n");
        }
        if (++shown >= count) break;
    }
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::puts("usage: physguitar_tabtool scan <dir> | info <file> | render <file> <out.wav> [--track N] [--seconds S] [--start S] [--instrument I] [--line-out 0|1] [--amp-gain 0..1]");
        return 2;
    }
    const std::wstring cmd = argv[1];
    try {
        if (cmd == L"scan") return scan(argv[2]);
        if (cmd == L"info") return info(argv[2]);
        if (cmd == L"gpif" && argc >= 4) { // extract score.gpif from a .gpx for inspection
            const auto bytes = readFile(argv[2]);
            const auto x = GpxContainer::extract(bytes, "score.gpif");
            std::ofstream(fs::path(argv[3]), std::ios::binary).write(reinterpret_cast<const char*>(x.data()), static_cast<std::streamsize>(x.size()));
            return 0;
        }
        if (cmd == L"dump") return dump(argv[2], argc > 3 ? _wtoi(argv[3]) : -1, argc > 4 ? _wtoi(argv[4]) : 40);
        if (cmd == L"render" && argc >= 4) {
            int track = -1, instrument = 3;
            double seconds = 0.0, start = 0.0, ampGain = 0.3;
            bool lineOut = false;
            for (int i = 4; i + 1 < argc; i += 2) {
                const std::wstring k = argv[i];
                if (k == L"--track") track = _wtoi(argv[i + 1]);
                else if (k == L"--seconds") seconds = _wtof(argv[i + 1]);
                else if (k == L"--instrument") instrument = _wtoi(argv[i + 1]);
                else if (k == L"--start") start = _wtof(argv[i + 1]);
                else if (k == L"--line-out") lineOut = _wtoi(argv[i + 1]) != 0;
                else if (k == L"--amp-gain") ampGain = _wtof(argv[i + 1]);
            }
            return render(argv[2], argv[3], track, seconds, instrument, start, lineOut, ampGain);
        }
    } catch (const std::exception& e) {
        std::printf("error: %s\n", e.what());
        return 1;
    }
    std::puts("unknown command");
    return 2;
}
