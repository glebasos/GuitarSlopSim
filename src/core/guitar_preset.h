#pragma once

// JSON guitar presets / "Guitar Builder" (roadmap 2.4).
// One file carries everything the CLAP plugin and the standalone app can set: the instrument,
// solver, per-course tuning, fretless board, body output + user IR path, the electronics, the
// technique settings and the build overrides (guitar_build.h: strings, tuning offsets, scale,
// setup, body, neck, pickups, circuit).
// Main thread only (allocates). Unknown keys are ignored and missing keys keep their defaults,
// so older and newer files load both ways.

#include "chord_library.h"
#include "file_path.h"
#include "guitar_engine.h"
#include "output_stage.h"
#include "performance_layer.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace pg {

struct GuitarPreset {
    std::string name = "Untitled";
    InstrumentType instrument = InstrumentType::ClassicalSpruce;
    StringSolverType solver = StringSolverType::ModalSav;
    std::array<int, kMaxStrings> tuning{};   // open MIDI note per course, low first (0 = standard)
    bool fretless = false;
    int bodyOutput = 0;                      // BodyOutputMode
    std::string irPath;                      // user mic/piezo transfer filter (not embedded)
    double actionScale = 1.0;
    double fretboardRadiusM = 0.0;           // 0 = the instrument's own
    int tremolo = 0;                         // TremoloType
    bool hBridge = false;
    int micPreset = 0;                       // VirtualMicPreset
    bool neckDeadSpots = true;
    // electronics
    int pickupSelector = 4;
    double elecVolume = 1.0, elecTone = 0.88;
    double trebleBleedPf = 0.0, ampInputOhms = 1.0e6, cableCapPf = 450.0, poleOffsetMm = 0.0;
    // technique
    int pluckStyle = 1;
    double pickPosition = 0.82, palmMute = 0.0;
    int playMode = 0;
    double palmDistanceMm = 18.0;
    int harmonicNumber = 3;
    double harmonicOffsetMm = 0.0, slideMs = 120.0, squeak = 0.5;
    int pitchWheel = 0;
    double vibratoRateHz = 5.5;
    double strumMs = 22.0;
    bool strumAlternate = true;
    int strumTriggerKey = 84;
    double outputGainDb = 0.0;
    double touch = 0.5;                      // GuitarEngine::setTouch
    double humanize = 0.4;                   // spread between strokes (GuitarEngine::setHumanize)
    // output (OutputStage). hasOutput = false: a file without this section leaves the host's own
    // output settings alone (a DAW track must not jump from Line Out to the amp)
    bool hasOutput = false;
    int electricOutput = 1;                  // ElectricOutput: 0 = Line Out (dry DI), 1 = built-in amp
    double lineTrimDb = 0.0;
    double ampGain = 0.30, ampBass = 0.5, ampMid = 0.5, ampTreble = 0.5;
    double room = 0.25;
    // chord pads and chord loop of the standalone app; hasChords = false leaves the app's own alone
    bool hasChords = false;
    ChordBook chords{};
    // deep build
    BuildOverrides build{};
};

// ------------------------------------------------------------------------------- JSON (tiny)
namespace json {

struct Value {
    enum class Kind { Null, Bool, Number, String, Array, Object } kind = Kind::Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<Value> arr;
    std::map<std::string, Value> obj;

    const Value* get(const std::string& k) const {
        if (kind != Kind::Object) return nullptr;
        auto it = obj.find(k);
        return it == obj.end() ? nullptr : &it->second;
    }
};

class Parser {
public:
    explicit Parser(const std::string& s) : s_(s) {}
    bool parse(Value& out, std::string* err) {
        bool ok = value(out, 0);
        ws();
        if (ok && i_ != s_.size()) ok = fail("trailing characters");
        if (!ok && err) *err = err_ + " at offset " + std::to_string(i_);
        return ok;
    }

private:
    const std::string& s_;
    size_t i_ = 0;
    std::string err_;

    bool fail(const char* m) { err_ = m; return false; }
    void ws() { while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_; }
    bool lit(const char* w) {
        const size_t n = std::strlen(w);
        if (s_.compare(i_, n, w) != 0) return false;
        i_ += n;
        return true;
    }
    bool value(Value& v, int depth) {
        if (depth > 32) return fail("nesting too deep");
        ws();
        if (i_ >= s_.size()) return fail("unexpected end");
        const char c = s_[i_];
        if (c == '{') return object(v, depth);
        if (c == '[') return array(v, depth);
        if (c == '"') { v.kind = Value::Kind::String; return string(v.str); }
        if (lit("true")) { v.kind = Value::Kind::Bool; v.b = true; return true; }
        if (lit("false")) { v.kind = Value::Kind::Bool; v.b = false; return true; }
        if (lit("null")) { v.kind = Value::Kind::Null; return true; }
        return number(v);
    }
    bool number(Value& v) {
        const char* b = s_.c_str() + i_;
        char* e = nullptr;
        const double d = std::strtod(b, &e);
        if (e == b) return fail("bad value");
        i_ += static_cast<size_t>(e - b);
        v.kind = Value::Kind::Number;
        v.num = d;
        return true;
    }
    bool string(std::string& out) {
        ++i_; // opening quote
        out.clear();
        while (i_ < s_.size()) {
            char c = s_[i_++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (i_ >= s_.size()) break;
            c = s_[i_++];
            switch (c) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                if (i_ + 4 > s_.size()) return fail("bad \\u escape");
                const unsigned cp = static_cast<unsigned>(std::strtoul(s_.substr(i_, 4).c_str(), nullptr, 16));
                i_ += 4;
                // BMP only, UTF-8 encoded (presets are ASCII in practice)
                if (cp < 0x80) out += static_cast<char>(cp);
                else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                else { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                break;
            }
            default: out += c; break; // \" \\ \/
            }
        }
        return fail("unterminated string");
    }
    bool array(Value& v, int depth) {
        ++i_;
        v.kind = Value::Kind::Array;
        ws();
        if (i_ < s_.size() && s_[i_] == ']') { ++i_; return true; }
        while (true) {
            v.arr.emplace_back();
            if (!value(v.arr.back(), depth + 1)) return false;
            ws();
            if (i_ < s_.size() && s_[i_] == ',') { ++i_; continue; }
            if (i_ < s_.size() && s_[i_] == ']') { ++i_; return true; }
            return fail("expected , or ]");
        }
    }
    bool object(Value& v, int depth) {
        ++i_;
        v.kind = Value::Kind::Object;
        ws();
        if (i_ < s_.size() && s_[i_] == '}') { ++i_; return true; }
        while (true) {
            ws();
            if (i_ >= s_.size() || s_[i_] != '"') return fail("expected key");
            std::string k;
            if (!string(k)) return false;
            ws();
            if (i_ >= s_.size() || s_[i_] != ':') return fail("expected :");
            ++i_;
            if (!value(v.obj[k], depth + 1)) return false;
            ws();
            if (i_ < s_.size() && s_[i_] == ',') { ++i_; continue; }
            if (i_ < s_.size() && s_[i_] == '}') { ++i_; return true; }
            return fail("expected , or }");
        }
    }
};

inline std::string escape(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\t': o += "\\t"; break;
        case '\r': o += "\\r"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
            else o += c;
        }
    }
    return o;
}

} // namespace json

// ------------------------------------------------------------------------------- chord pads + loop
inline std::string chordBookToJson(const ChordBook& b) {
    std::ostringstream o;
    o.precision(10);
    o << "{\n    \"pads\": [";
    for (int k = 0; k < ChordBook::kPads; ++k) {
        o << (k ? ", [" : "[");
        for (int s = 0; s < 6; ++s) o << (s ? ", " : "") << b.pads[k][s];
        o << "]";
    }
    o << "],\n    \"steps\": [";
    for (int k = 0; k < b.numSteps; ++k) o << (k ? ", " : "") << "[" << b.steps[k].pad << ", " << b.steps[k].beats << "]";
    o << "],\n    \"tempo\": " << b.bpm << ",\n    \"swing\": " << b.swing << ",\n    \"level\": " << b.level
      << ",\n    \"pattern\": " << b.pattern << ",\n    \"repeat\": " << (b.repeat ? "true" : "false") << "\n  }";
    return o.str();
}
inline ChordBook chordBookFromJson(const json::Value& v) {
    using K = json::Value::Kind;
    ChordBook b;
    auto num = [&](const char* k, double& d, double lo, double hi) {
        const json::Value* x = v.get(k);
        if (x && x->kind == K::Number && std::isfinite(x->num)) d = std::clamp(x->num, lo, hi);
    };
    auto integer = [](const json::Value& x, int lo, int hi, int def) {
        return x.kind == K::Number && std::isfinite(x.num) ? static_cast<int>(std::lround(std::clamp(x.num, double(lo), double(hi)))) : def;
    };
    if (const json::Value* p = v.get("pads"); p && p->kind == K::Array)
        for (size_t k = 0; k < p->arr.size() && k < b.pads.size(); ++k)
            for (size_t s = 0; s < p->arr[k].arr.size() && s < 6; ++s) b.pads[k][s] = integer(p->arr[k].arr[s], -1, kMaxChordFret, -1);
    if (const json::Value* p = v.get("steps"); p && p->kind == K::Array) {
        b.numSteps = 0;
        for (const json::Value& x : p->arr)
            if (x.arr.size() >= 2) b.addStep(integer(x.arr[0], 0, ChordBook::kPads - 1, 0), integer(x.arr[1], 1, 16, 4));
    }
    num("tempo", b.bpm, 40.0, 240.0);
    num("swing", b.swing, 0.0, 1.0);
    num("level", b.level, 0.2, 1.0);
    double pat = b.pattern;
    num("pattern", pat, 0.0, 63.0); // the player and the control clamp it to the patterns they know
    b.pattern = static_cast<int>(std::lround(pat));
    if (const json::Value* r = v.get("repeat"); r && r->kind == K::Bool) b.repeat = r->b;
    return b;
}

// ------------------------------------------------------------------------------- write / read
inline std::string presetToJson(const GuitarPreset& p) {
    std::ostringstream o;
    o.precision(10);
    auto num = [&](const char* k, double v, bool comma = true) { o << "    \"" << k << "\": " << v << (comma ? ",\n" : "\n"); };
    auto flag = [&](const char* k, bool v) { o << "    \"" << k << "\": " << (v ? "true" : "false") << ",\n"; };
    auto str = [&](const char* k, const std::string& v) { o << "    \"" << k << "\": \"" << json::escape(v) << "\",\n"; };
    const int nCourses = makeStringLayout(p.instrument).numCourses;
    o << "{\n";
    o << "  \"format\": \"PhysicalGuitar preset\",\n  \"version\": 1,\n";
    o << "  \"name\": \"" << json::escape(p.name) << "\",\n";
    o << "  \"instrument\": {\n";
    num("index", static_cast<int>(p.instrument));
    str("name", instrumentName(p.instrument));
    str("solver", p.solver == StringSolverType::FdtdSav ? "fdtd" : "modal");
    o << "    \"tuning\": [";
    for (int c = 0; c < nCourses; ++c) o << (c ? ", " : "") << p.tuning[c];
    o << "],\n";
    flag("fretless", p.fretless);
    num("actionScale", p.actionScale);
    num("fretboardRadiusMm", 1000.0 * p.fretboardRadiusM);
    num("tremolo", p.tremolo);
    flag("hBridge", p.hBridge);
    num("micPreset", p.micPreset);
    flag("neckDeadSpots", p.neckDeadSpots);
    num("bodyOutput", p.bodyOutput);
    o << "    \"irPath\": \"" << json::escape(p.irPath) << "\"\n  },\n";
    o << "  \"electronics\": {\n";
    num("pickupSelector", p.pickupSelector);
    num("volume", p.elecVolume);
    num("tone", p.elecTone);
    num("trebleBleedPf", p.trebleBleedPf);
    num("ampInputOhms", p.ampInputOhms);
    num("cableCapPf", p.cableCapPf);
    num("poleOffsetMm", p.poleOffsetMm, false);
    o << "  },\n";
    o << "  \"technique\": {\n";
    num("pluckStyle", p.pluckStyle);
    num("pickPosition", p.pickPosition);
    num("palmMute", p.palmMute);
    num("playMode", p.playMode);
    num("palmDistanceMm", p.palmDistanceMm);
    num("harmonicNumber", p.harmonicNumber);
    num("harmonicOffsetMm", p.harmonicOffsetMm);
    num("slideMs", p.slideMs);
    num("squeak", p.squeak);
    num("pitchWheel", p.pitchWheel);
    num("vibratoRateHz", p.vibratoRateHz);
    num("strumMs", p.strumMs);
    flag("strumAlternate", p.strumAlternate);
    num("strumTriggerKey", p.strumTriggerKey);
    num("touch", p.touch);
    num("humanize", p.humanize);
    num("outputGainDb", p.outputGainDb, false);
    o << "  },\n";
    o << "  \"output\": {\n";
    num("electricOutput", p.electricOutput);
    num("lineTrimDb", p.lineTrimDb);
    num("ampGain", p.ampGain);
    num("ampBass", p.ampBass);
    num("ampMid", p.ampMid);
    num("ampTreble", p.ampTreble);
    num("room", p.room, false);
    o << "  },\n";
    if (p.hasChords) o << "  \"chords\": " << chordBookToJson(p.chords) << ",\n";
    const BuildOverrides& b = p.build;
    o << "  \"build\": {\n";
    o << "    \"_comment\": \"0 (or 'preset') keeps the instrument's own value; per-string lists start at the low string\",\n";
    auto list = [&](const char* k, const auto& v, int n, double scale = 1.0) {
        o << "    \"" << k << "\": [";
        for (int i = 0; i < n; ++i) o << (i ? ", " : "") << scale * v[i];
        o << "],\n";
    };
    list("gauge", b.gauge, nCourses);
    list("gaugeInch", b.gaugeInch, nCourses);
    o << "    \"stringMaterial\": [";
    for (int c = 0; c < nCourses; ++c)
        o << (c ? ", " : "") << '"' << stringMaterialInfo(static_cast<StringMaterial>(b.material[c])).key << '"';
    o << "],\n";
    list("coreRatio", b.coreRatio, nCourses);
    list("detuneCents", b.cents, nCourses);
    list("saddleShiftMm", b.saddleShift, nCourses, 1000.0);
    o << "    \"customMaterial\": { \"density\": " << b.customMat.density << ", \"youngsGPa\": " << b.customMat.youngsGPa
      << ", \"loss\": " << b.customMat.loss << ", \"magnetic\": " << b.customMat.magnetic << " },\n";
    num("stringAge", b.stringAge);
    num("pairDetuneCents", b.pairDetuneCents);
    num("a4Hz", b.a4Hz);
    num("scaleLengthMm", 1000.0 * b.scaleLength);
    num("scaleLengthTrebleMm", 1000.0 * b.scaleTreble);
    num("actionAt12thMm", 1000.0 * b.actionAt12th);
    num("actionBassMm", 1000.0 * b.actionBass);
    num("actionTrebleMm", 1000.0 * b.actionTreble);
    num("nutActionMm", 1000.0 * b.nutAction);
    num("fretCrownHeightMm", 1000.0 * b.fretCrownHeight);
    num("saddleBreakAngleDeg", b.breakAngleDeg);
    num("saddleHeightMm", 1000.0 * b.saddleHeight);
    num("nutToPostMm", 1000.0 * b.nutToPost);
    num("tailLengthMm", 1000.0 * b.tailLength);
    str("topWood", woodInfo(static_cast<Wood>(b.topWood)).key);
    str("backWood", woodInfo(static_cast<Wood>(b.backWood)).key);
    num("topThicknessMm", 1000.0 * b.topThickness);
    num("bodySize", b.bodySize);
    num("bodyDepthMm", 1000.0 * b.bodyDepth);
    num("soundholeMm", 1000.0 * b.soundhole);
    num("bodyDamping", b.bodyDamping);
    str("bodyWood", woodInfo(static_cast<Wood>(b.bodyWood)).key);
    num("neckStiffness", b.neckStiffness);
    num("neckMass", b.neckMass);
    num("tremoloSpringNPerM", b.tremSpring);
    o << "    \"pickupType\": [";
    for (int i = 0; i < 3; ++i) o << (i ? ", " : "") << '"' << pickupTypeInfo(static_cast<PickupType>(b.pickupType[i])).key << '"';
    o << "],\n";
    list("pickupPosition", b.pickupPos, 3);
    list("pickupHeightMm", b.pickupHeight, 3, 1000.0);
    list("pickupOutput", b.pickupOutput, 3);
    num("coilH", b.coilL);
    num("coilOhm", b.coilR);
    num("coilPf", 1.0e12 * b.coilC);
    num("volumePotKOhm", 1.0e-3 * b.volPot);
    num("tonePotKOhm", 1.0e-3 * b.tonePot);
    num("toneCapNf", 1.0e9 * b.toneCap, false);
    o << "  }\n}\n";
    return o.str();
}

inline bool presetFromJson(const std::string& text, GuitarPreset& out, std::string* err = nullptr) {
    json::Value root;
    json::Parser ps(text);
    if (!ps.parse(root, err)) return false;
    if (root.kind != json::Value::Kind::Object) { if (err) *err = "not a JSON object"; return false; }
    GuitarPreset p;
    auto num = [](const json::Value* sec, const char* k, double& v, double lo, double hi) {
        const json::Value* x = sec ? sec->get(k) : nullptr;
        if (x && x->kind == json::Value::Kind::Number && std::isfinite(x->num)) v = std::clamp(x->num, lo, hi);
    };
    auto inum = [&](const json::Value* sec, const char* k, int& v, int lo, int hi) {
        double d = v;
        num(sec, k, d, lo, hi);
        v = static_cast<int>(std::lround(d));
    };
    auto flag = [](const json::Value* sec, const char* k, bool& v) {
        const json::Value* x = sec ? sec->get(k) : nullptr;
        if (x && x->kind == json::Value::Kind::Bool) v = x->b;
        else if (x && x->kind == json::Value::Kind::Number) v = x->num != 0.0;
    };
    auto str = [](const json::Value* sec, const char* k, std::string& v) {
        const json::Value* x = sec ? sec->get(k) : nullptr;
        if (x && x->kind == json::Value::Kind::String) v = x->str;
    };
    auto arr = [](const json::Value* sec, const char* k, double* v, int n, double scale, double lo, double hi) {
        const json::Value* x = sec ? sec->get(k) : nullptr;
        if (!x || x->kind != json::Value::Kind::Array) return;
        for (int i = 0; i < n && i < static_cast<int>(x->arr.size()); ++i)
            if (x->arr[i].kind == json::Value::Kind::Number && std::isfinite(x->arr[i].num))
                v[i] = (x->arr[i].num <= 0.0) ? 0.0 : std::clamp(x->arr[i].num * scale, lo, hi);
    };

    str(&root, "name", p.name);
    const json::Value* in = root.get("instrument");
    int idx = static_cast<int>(p.instrument);
    inum(in, "index", idx, 0, kNumInstruments - 1);
    p.instrument = static_cast<InstrumentType>(idx);
    std::string solver;
    str(in, "solver", solver);
    p.solver = (solver == "fdtd") ? StringSolverType::FdtdSav : StringSolverType::ModalSav;
    {
        double t[kMaxStrings]{};
        arr(in, "tuning", t, kMaxStrings, 1.0, 0.0, 127.0);
        for (int c = 0; c < kMaxStrings; ++c) p.tuning[c] = static_cast<int>(std::lround(t[c]));
    }
    flag(in, "fretless", p.fretless);
    num(in, "actionScale", p.actionScale, GuitarEngine::kMinActionScale, GuitarEngine::kMaxActionScale);
    double radMm = 1000.0 * p.fretboardRadiusM;
    num(in, "fretboardRadiusMm", radMm, 0.0, 2000.0);
    p.fretboardRadiusM = 1.0e-3 * radMm;
    inum(in, "tremolo", p.tremolo, 0, 2);
    flag(in, "hBridge", p.hBridge);
    inum(in, "micPreset", p.micPreset, 0, kNumVirtualMicPresets - 1);
    flag(in, "neckDeadSpots", p.neckDeadSpots);
    inum(in, "bodyOutput", p.bodyOutput, 0, 1);
    str(in, "irPath", p.irPath);

    const json::Value* el = root.get("electronics");
    inum(el, "pickupSelector", p.pickupSelector, 0, 4);
    num(el, "volume", p.elecVolume, 0.0, 1.0);
    num(el, "tone", p.elecTone, 0.0, 1.0);
    num(el, "trebleBleedPf", p.trebleBleedPf, 0.0, 1500.0);
    num(el, "ampInputOhms", p.ampInputOhms, 10.0e3, 10.0e6);
    num(el, "cableCapPf", p.cableCapPf, 50.0, 1500.0);
    num(el, "poleOffsetMm", p.poleOffsetMm, -2.0, 2.0);

    const json::Value* te = root.get("technique");
    inum(te, "pluckStyle", p.pluckStyle, 0, 5);
    num(te, "pickPosition", p.pickPosition, 0.15, 0.95);
    num(te, "palmMute", p.palmMute, 0.0, 1.0);
    inum(te, "playMode", p.playMode, 0, kNumPlayModes - 1);
    num(te, "palmDistanceMm", p.palmDistanceMm, 10.0, 45.0);
    inum(te, "harmonicNumber", p.harmonicNumber, 2, 7);
    num(te, "harmonicOffsetMm", p.harmonicOffsetMm, -3.0, 3.0);
    num(te, "slideMs", p.slideMs, 20.0, 600.0);
    num(te, "squeak", p.squeak, 0.0, 1.0);
    inum(te, "pitchWheel", p.pitchWheel, 0, 2);
    num(te, "vibratoRateHz", p.vibratoRateHz, 3.0, 9.0);
    num(te, "strumMs", p.strumMs, 2.0, 120.0);
    flag(te, "strumAlternate", p.strumAlternate);
    inum(te, "strumTriggerKey", p.strumTriggerKey, 36, 108);
    num(te, "outputGainDb", p.outputGainDb, -18.0, 18.0);
    num(te, "touch", p.touch, 0.0, 1.0);
    num(te, "humanize", p.humanize, 0.0, 1.0);

    const json::Value* ou = root.get("output");
    p.hasOutput = ou != nullptr;
    if (const json::Value* ch = root.get("chords"); ch && ch->kind == json::Value::Kind::Object) {
        p.hasChords = true;
        p.chords = chordBookFromJson(*ch);
    }
    inum(ou, "electricOutput", p.electricOutput, 0, 1);
    num(ou, "lineTrimDb", p.lineTrimDb, OutputStage::kMinTrimDb, OutputStage::kMaxTrimDb);
    num(ou, "ampGain", p.ampGain, 0.0, 1.0);
    num(ou, "ampBass", p.ampBass, 0.0, 1.0);
    num(ou, "ampMid", p.ampMid, 0.0, 1.0);
    num(ou, "ampTreble", p.ampTreble, 0.0, 1.0);
    num(ou, "room", p.room, 0.0, 1.0);

    const json::Value* bu = root.get("build");
    BuildOverrides& b = p.build;
    double v = 0.0;
    // 0 = keep the preset value; anything else is clamped to its range (scale: file unit -> SI)
    auto dim = [&](const json::Value* sec, const char* k, double& dst, const double (&r)[2], double scale = 1.0) {
        const json::Value* x = sec ? sec->get(k) : nullptr;
        if (x && x->kind == json::Value::Kind::Number && std::isfinite(x->num))
            dst = (x->num <= 0.0) ? 0.0 : inRange(x->num * scale, r);
    };
    auto signedArr = [&](const char* k, double* dst, int n, const double (&r)[2], double scale = 1.0) {
        const json::Value* x = bu ? bu->get(k) : nullptr;
        if (!x || x->kind != json::Value::Kind::Array) return;
        for (int i = 0; i < n && i < static_cast<int>(x->arr.size()); ++i)
            if (x->arr[i].kind == json::Value::Kind::Number && std::isfinite(x->arr[i].num)) dst[i] = inRange(x->arr[i].num * scale, r);
    };
    auto keys = [&](const char* k, int* dst, int n, int count, auto info) {
        const json::Value* x = bu ? bu->get(k) : nullptr;
        if (!x) return;
        auto one = [&](const json::Value& e, int& d) {
            if (e.kind != json::Value::Kind::String) return;
            for (int i = 0; i < count; ++i) if (e.str == info(i)) d = i;
        };
        if (x->kind == json::Value::Kind::Array) for (int i = 0; i < n && i < static_cast<int>(x->arr.size()); ++i) one(x->arr[i], dst[i]);
        else one(*x, dst[0]);
    };
    auto matKey = [](int i) { return stringMaterialInfo(static_cast<StringMaterial>(i)).key; };
    auto woodKey = [](int i) { return woodInfo(static_cast<Wood>(i)).key; };
    auto puKey = [](int i) { return pickupTypeInfo(static_cast<PickupType>(i)).key; };
    constexpr double kMm = 1.0e-3;
    arr(bu, "gauge", b.gauge.data(), kMaxStrings, 1.0, 0.4, 2.5);
    arr(bu, "gaugeInch", b.gaugeInch.data(), kMaxStrings, 1.0, build_range::kGaugeInch[0], build_range::kGaugeInch[1]);
    keys("stringMaterial", b.material.data(), kMaxStrings, kNumStringMaterials, matKey);
    arr(bu, "coreRatio", b.coreRatio.data(), kMaxStrings, 1.0, build_range::kCoreRatio[0], build_range::kCoreRatio[1]);
    signedArr("detuneCents", b.cents.data(), kMaxStrings, build_range::kCents);
    signedArr("saddleShiftMm", b.saddleShift.data(), kMaxStrings, build_range::kSaddleShift, kMm);
    if (const json::Value* cm = bu ? bu->get("customMaterial") : nullptr) {
        num(cm, "density", b.customMat.density, 500.0, 20000.0);
        num(cm, "youngsGPa", b.customMat.youngsGPa, 0.5, 450.0);
        num(cm, "loss", b.customMat.loss, 1.0e-4, 0.2);
        num(cm, "magnetic", b.customMat.magnetic, 0.0, 2.0);
    }
    num(bu, "stringAge", b.stringAge, 0.0, 1.0);
    num(bu, "pairDetuneCents", b.pairDetuneCents, -1.0, build_range::kPairCents[1]);
    dim(bu, "a4Hz", b.a4Hz, build_range::kA4);
    dim(bu, "scaleLengthMm", b.scaleLength, build_range::kScale, kMm);
    dim(bu, "scaleLengthTrebleMm", b.scaleTreble, build_range::kScale, kMm);
    dim(bu, "actionAt12thMm", b.actionAt12th, build_range::kAction12, kMm);
    dim(bu, "actionBassMm", b.actionBass, build_range::kAction12, kMm);
    dim(bu, "actionTrebleMm", b.actionTreble, build_range::kAction12, kMm);
    dim(bu, "nutActionMm", b.nutAction, build_range::kNutAction, kMm);
    dim(bu, "fretCrownHeightMm", b.fretCrownHeight, build_range::kFretHeight, kMm);
    dim(bu, "saddleBreakAngleDeg", b.breakAngleDeg, build_range::kBreakAngle);
    dim(bu, "saddleHeightMm", b.saddleHeight, build_range::kSaddleHeight, kMm);
    dim(bu, "nutToPostMm", b.nutToPost, build_range::kNutToPost, kMm);
    dim(bu, "tailLengthMm", b.tailLength, build_range::kTail, kMm);
    keys("topWood", &b.topWood, 1, kNumWoods, woodKey);
    keys("backWood", &b.backWood, 1, kNumWoods, woodKey);
    dim(bu, "topThicknessMm", b.topThickness, build_range::kTopThickness, kMm);
    dim(bu, "bodySize", b.bodySize, build_range::kBodySize);
    dim(bu, "bodyDepthMm", b.bodyDepth, build_range::kBodyDepth, kMm);
    dim(bu, "soundholeMm", b.soundhole, build_range::kSoundhole, kMm);
    dim(bu, "bodyDamping", b.bodyDamping, build_range::kBodyDamping);
    keys("bodyWood", &b.bodyWood, 1, kNumWoods, woodKey);
    dim(bu, "neckStiffness", b.neckStiffness, build_range::kNeck);
    dim(bu, "neckMass", b.neckMass, build_range::kNeck);
    dim(bu, "tremoloSpringNPerM", b.tremSpring, build_range::kTremSpring);
    keys("pickupType", b.pickupType, 3, kNumPickupTypes, puKey);
    arr(bu, "pickupPosition", b.pickupPos, 3, 1.0, build_range::kPickupPos[0], build_range::kPickupPos[1]);
    arr(bu, "pickupHeightMm", b.pickupHeight, 3, kMm, build_range::kPickupHeight[0], build_range::kPickupHeight[1]);
    arr(bu, "pickupOutput", b.pickupOutput, 3, 1.0, build_range::kPickupOutput[0], build_range::kPickupOutput[1]);
    num(bu, "coilH", b.coilL, 0.0, 15.0);
    num(bu, "coilOhm", b.coilR, 0.0, 25.0e3);
    v = 1.0e12 * b.coilC; num(bu, "coilPf", v, 0.0, 1000.0); b.coilC = 1.0e-12 * v;
    v = 1.0e-3 * b.volPot; num(bu, "volumePotKOhm", v, 0.0, 2000.0); b.volPot = 1.0e3 * v;
    v = 1.0e-3 * b.tonePot; num(bu, "tonePotKOhm", v, 0.0, 2000.0); b.tonePot = 1.0e3 * v;
    v = 1.0e9 * b.toneCap; num(bu, "toneCapNf", v, 0.0, 220.0); b.toneCap = 1.0e-9 * v;

    out = std::move(p);
    return true;
}

inline bool savePresetFile(const std::string& path, const GuitarPreset& p, std::string* err = nullptr) {
    std::ofstream f(pathFromUtf8(path), std::ios::binary);
    if (!f) { if (err) *err = "cannot write " + path; return false; }
    f << presetToJson(p);
    return static_cast<bool>(f);
}

inline bool loadPresetFile(const std::string& path, GuitarPreset& out, std::string* err = nullptr) {
    std::ifstream f(pathFromUtf8(path), std::ios::binary);
    if (!f) { if (err) *err = "cannot open " + path; return false; }
    std::ostringstream ss;
    ss << f.rdbuf();
    if (ss.str().size() > (1u << 20)) { if (err) *err = "file too large for a preset"; return false; }
    return presetFromJson(ss.str(), out, err);
}

// The preset's output section (the output stage must be init()ed)
inline void applyPresetOutput(const GuitarPreset& p, OutputStage& out) {
    out.setElectricOutput(static_cast<ElectricOutput>(p.electricOutput));
    out.setLineTrimDb(p.lineTrimDb);
    out.setAmp(p.ampGain, p.ampBass, p.ampMid, p.ampTreble);
    out.setRoom(p.room);
    out.setMasterDb(p.outputGainDb);
}

// Apply a preset to an engine + performance layer (main thread / init time: re-inits the engine
// and loads the IR). The plugin and the app map the same fields onto their own parameters.
inline void applyPreset(const GuitarPreset& p, GuitarEngine& e, PerformanceLayer& perf, double hostFs,
                        std::string* irErr = nullptr) {
    e.setBuildOverrides(p.build);
    e.init(p.instrument, hostFs, p.solver, &p.tuning);
    e.setFretless(p.fretless);
    e.setActionScale(p.actionScale, true);
    e.setFretboardRadius(p.fretboardRadiusM > 0.0 ? p.fretboardRadiusM : e.instrumentFretboardRadius());
    e.setTremoloType(static_cast<TremoloType>(p.tremolo));
    e.setHorizontalBridgeCoupling(p.hBridge, true);
    e.setVirtualMicPreset(static_cast<VirtualMicPreset>(p.micPreset));
    e.setNeckDeadSpotsEnabled(p.neckDeadSpots);
    e.setPickupSelector(static_cast<ElectricPath::PickupSelector>(p.pickupSelector));
    e.setElectricKnobs(p.elecVolume, p.elecTone);
    e.setElectricTrebleBleedPf(p.trebleBleedPf);
    e.setElectricAmpInputOhms(p.ampInputOhms);
    e.setElectricCableCapPf(p.cableCapPf);
    e.setElectricPoleOffsetY(1.0e-3 * p.poleOffsetMm);
    e.setSqueakLevel(p.squeak);
    e.setTouch(p.touch);
    e.setHumanize(p.humanize);
    e.setBodyOutputMode(static_cast<BodyOutputMode>(p.bodyOutput));
    if (p.irPath.empty()) e.bodyIrSlot().clear();
    else if (!e.loadBodyIr(p.irPath, irErr)) e.bodyIrSlot().clear();

    perf.init(hostFs);
    perf.syncEngine(e);
    perf.setPluckStyle(static_cast<PluckStyle>(p.pluckStyle));
    perf.setPickPosition(p.pickPosition);
    perf.setPalmMute(e, p.palmMute);
    perf.setPlayMode(static_cast<PlayMode>(p.playMode));
    perf.setPalmDistance(e, 1.0e-3 * p.palmDistanceMm);
    perf.setHarmonicNumber(p.harmonicNumber);
    perf.setHarmonicOffset(1.0e-3 * p.harmonicOffsetMm);
    perf.setSlideTime(1.0e-3 * p.slideMs);
    perf.setPitchWheelMode(static_cast<PitchWheelMode>(p.pitchWheel));
    perf.setVibratoRate(p.vibratoRateHz);
    perf.setStrumSpeedMs(p.strumMs);
    perf.setStrumAlternate(p.strumAlternate);
    perf.setStrumTriggerKey(p.strumTriggerKey);
}

} // namespace pg
