#pragma once

#include "chord_voicer.h"
#include "guitar_engine.h"
#include "guitar_types.h"
#include "pluck_exciter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace pg {

// How the left hand / right hand realise incoming notes (keyswitches C0..B0 = MIDI 12..23)
enum class PlayMode : uint8_t {
    Normal = 0,         // fret + pick/finger pluck
    Legato,             // overlapping notes on a string: hammer-on / pull-off, no re-pluck
    Tapping,            // two-hand tapping: notes are tapped, releases pull off to the held note
    NaturalHarmonic,    // note = sounding pitch, found as an open-string node (q = 2..7)
    ArtificialHarmonic, // note = sounding pitch, fretted note + 12/19/24 (q = 2/3/4)
    PinchHarmonic,      // note = sounding pitch of a pick-and-thumb squeal (preferred q)
    TappedHarmonic,     // note = sounding pitch, fretted note + 12, tapped at the half node
    FrettedSlide,       // overlapping notes on a string: finger glissando
    Bottleneck,         // glass slide: notes glide continuously, no frets
    DeadNote,           // left-hand muted "chuck"
    SlapPop,            // thumb slap on E/A/D, finger pop on G/B/E
    BodyTap,            // percussive hit on the top (low/mid/high keys = lower bout/bridge/golpe)
    Strum,              // chord keys are auto-voiced; trigger keys strum / arpeggiate / chuck them
    Count
};
constexpr int kNumPlayModes = static_cast<int>(PlayMode::Count);
constexpr int kKeyswitchLow = 12;  // C0 (MIDI 12) .. C1 (MIDI 24); the guitar's lowest note is 40
// Basses (lowest note B0 = 23 / E1 = 28) and 8-strings (F#1 = 30) move the keyswitches down an
// octave to C-1 (MIDI 0) .. C0 (MIDI 12) so they never collide with playable notes
constexpr int kKeyswitchLowExtended = 0;
inline int keyswitchBaseFor(int lowestOpenNote) { return (lowestOpenNote < 36) ? kKeyswitchLowExtended : kKeyswitchLow; }
inline const char* playModeName(PlayMode m) {
    static const char* const kNames[kNumPlayModes] = {
        "Normal", "Legato", "Tapping", "Natural Harm.", "Artificial Harm.", "Pinch Harm.",
        "Tapped Harm.", "Fretted Slide", "Bottleneck", "Dead Note", "Slap / Pop", "Body Tap", "Strum"};
    const int i = static_cast<int>(m);
    return (i >= 0 && i < kNumPlayModes) ? kNames[i] : "?";
}

// What the global pitch wheel does: bend the latest string, move the tremolo arm, or (MPE)
// per-channel bends drive each note's string while the master channel moves the arm.
enum class PitchWheelMode : uint8_t { LeadBend = 0, Whammy, Mpe };

enum class NoteExpression : uint8_t { Tuning, Vibrato, Pressure };

// Strum-mode trigger keys, relative to the trigger key (default C6 = MIDI 84). The octave above
// them picks single strings (trigger + 12 + s = string s, low string first).
enum class StrumAction : uint8_t {
    Down = 0,       // full downstroke (alternates down/up when Strum Alternate is on)
    Up,             // full upstroke
    DownBass,       // downstroke over the lower half of the voiced strings
    UpTreble,       // upstroke over the upper half
    Chuck,          // fretting hand lifts to a mute: percussive dead strum
    ArpUp,          // slow arpeggio low -> high
    ArpDown,        // slow arpeggio high -> low
    DownForce,      // downstroke, never alternated
    Choke,          // fretting hand damps every string
    Count
};
constexpr int kNumStrumActions = static_cast<int>(StrumAction::Count);

// Expressive Guitarist Performance Layer (MIDI / MPE / CLAP note expression -> physical engine).
// Fixed-size state only: no dynamic allocation anywhere.
class PerformanceLayer {
public:
    static constexpr int kMaxPending = 64;
    static constexpr int kMaxHeld = 8;      // held-note stack per string (legato / tapping / slides)
    static constexpr int kNumChannels = 16;

    void init(double hostSampleRate) {
        hostFs_ = hostSampleRate;
        reset();
    }

    void reset() {
        sampleClock_ = 0;
        handFretPos_ = 2.0;
        nextDownstroke_ = true;
        sustainPedal_ = false;
        pickPosNorm_ = 0.82;
        pluckStyle_ = PluckStyle::MediumPick;
        latestString_ = -1;
        wheelSemis_ = 0.0;
        for (auto& v : voices_) v = Voice{};
        for (auto& c : chan_) c = Channel{};
        for (auto& p : pending_) p.active = false;
        nPending_ = 0;
        chordHeld_.fill(0);
        nChordHeld_ = 0;
        strumFrets_.fill(0);
        strumNextDown_ = true;
        lastStrumSample_ = -(1LL << 40);
    }

    // ------------------------------------------------------------------ settings
    void setPluckStyle(PluckStyle style) { pluckStyle_ = style; }
    void setPickPosition(double posNorm) { pickPosNorm_ = std::clamp(posNorm, 0.12, 0.95); }
    void setHandPosition(double fret) { handFretPos_ = std::clamp(fret, 0.0, 17.0); }
    void setPlayMode(PlayMode m) { mode_ = (static_cast<int>(m) < kNumPlayModes) ? m : PlayMode::Normal; }
    PlayMode playMode() const { return mode_; }
    void setPitchWheelMode(PitchWheelMode m) { wheelMode_ = m; }
    PitchWheelMode pitchWheelMode() const { return wheelMode_; }
    void setHarmonicNumber(int q) { harmQ_ = std::clamp(q, 2, 7); }
    void setHarmonicOffset(double meters) { harmOffset_ = std::clamp(meters, -5.0e-3, 5.0e-3); }
    void setSlideTime(double sec) { slideTime_ = std::clamp(sec, 0.02, 1.0); }
    void setVibratoRate(double hz) { vibRate_ = std::clamp(hz, 0.5, 12.0); }
    void setSustainPedal(bool down) { sustainPedal_ = down; } // pedal state only (no release)
    // Strum mode: trigger-zone start key, base strum duration and auto down/up alternation
    void setStrumTriggerKey(int key) { strumTrigger_ = std::clamp(key, 36, 108); }
    int strumTriggerKey() const { return strumTrigger_; }
    void setStrumSpeedMs(double ms) { strumMs_ = std::clamp(ms, 2.0, 120.0); }
    double strumSpeedMs() const { return strumMs_; }
    void setStrumAlternate(bool on) { strumAlternate_ = on; }
    bool strumAlternate() const { return strumAlternate_; }
    // Current strum-mode fretting (-1 = muted string) and how many chord keys are held
    int strumFret(int s) const { return (s >= 0 && s < nc_) ? strumFrets_[s] : -1; }
    int heldChordKeys() const { return nChordHeld_; }

    // Keyswitch notes (C0.. for guitars, C-1.. for basses / 8-strings: keyswitchBase()) select
    // the play mode; returns true if the note was consumed
    bool handleKeyswitch(int midiNote) {
        if (!isKeyswitch(midiNote)) return false;
        mode_ = static_cast<PlayMode>(midiNote - ksLow_);
        return true;
    }
    bool isKeyswitch(int midiNote) const {
        return midiNote >= ksLow_ && midiNote < ksLow_ + kNumPlayModes;
    }
    int keyswitchBase() const { return ksLow_; }
    // Follow the engine's instrument (course count, keyswitch range). Every engine-taking entry
    // point calls this; call it after re-initialising the engine so isKeyswitch() is current.
    void syncEngine(const GuitarEngine& engine) {
        const int nc = engine.numCourses();
        if (nc == nc_ && engine.instrument() == syncedInstrument_) return;
        nc_ = nc;
        syncedInstrument_ = engine.instrument();
        int lowest = 127;
        for (int c = 0; c < nc_; ++c) lowest = std::min(lowest, engine.courseParams(c).midiNoteOpen);
        ksLow_ = keyswitchBaseFor(lowest);
    }
    int numCourses() const { return nc_; }

    // User palm mute (two-point palm pad on every string) and its distance from the saddle.
    // Note-on/off never touch it: releases use the left hand.
    void setPalmMute(GuitarEngine& engine, double level01) {
        palm_ = std::clamp(level01, 0.0, 1.0);
        engine.setAllPalmMute(palm_);
    }
    double palmMute() const { return palm_; }
    void setPalmDistance(GuitarEngine& engine, double meters) { engine.setPalmDistance(meters); }

    // Pedal with release of the notes it was holding
    void setSustainPedal(GuitarEngine& engine, bool down) {
        syncEngine(engine);
        sustainPedal_ = down;
        if (down) return;
        for (int s = 0; s < nc_; ++s)
            if (voices_[s].note >= 0 && voices_[s].sustained) releaseString(engine, s);
    }

    // ------------------------------------------------------------------ chords
    // Schedule a physical strum across strings (frets[s] < 0 = string muted by the fretting hand)
    void strumChord(GuitarEngine& engine,
                    const std::array<int, kStdStrings>& frets,
                    bool downstroke,
                    double strumDurationMs,
                    double velocity01,
                    PluckStyle style) {
        std::array<int, kMaxStrings> all;
        all.fill(-1);
        for (int s = 0; s < kStdStrings; ++s) all[s] = frets[s];
        strumCourses(engine, all, downstroke, strumDurationMs, velocity01, style);
    }
    // frets per course for any layout (courses beyond engine.numCourses() are ignored)
    void strumCourses(GuitarEngine& engine,
                    const std::array<int, kMaxStrings>& frets,
                    bool downstroke,
                    double strumDurationMs,
                    double velocity01,
                    PluckStyle style) {
        syncEngine(engine);
        int order[kMaxStrings];
        int count = 0;
        if (downstroke) {
            for (int s = 0; s < nc_; ++s) if (frets[s] >= 0) order[count++] = s;
        } else {
            for (int s = nc_ - 1; s >= 0; --s) if (frets[s] >= 0) order[count++] = s;
        }
        for (int s = 0; s < nc_; ++s) {
            clearGestures(engine, s);
            if (frets[s] < 0) {
                engine.setLeftHandMute(s, 1.0);
                voices_[s] = Voice{};
            } else {
                engine.setLeftHandMute(s, 0.0);
                engine.setFret(s, frets[s], 1.0);
                Voice& v = voices_[s];
                v = Voice{};
                v.note = engine.courseParams(s).midiNoteOpen + frets[s];
                v.fret = frets[s];
                v.age = sampleClock_;
            }
        }
        if (count == 0) return;
        const double stepSec = (count > 1) ? ((strumDurationMs * 1.0e-3) / (count - 1)) : 0.0;
        for (int idx = 0; idx < count; ++idx) {
            const int s = order[idx];
            // Natural slight pick-position & velocity taper across a human strum
            const double posJitter = 0.008 * (s - 0.5 * (nc_ - 1)) * (5.0 / std::max(1, nc_ - 1));
            const double velAccent = velocity01 * (downstroke ? (1.0 - 0.04 * idx) : (0.90 + 0.02 * idx));
            const PluckEvent ev = makePluckPreset(style, std::clamp(velAccent, 0.1, 1.0), pickPosNorm_ + posJitter, downstroke);
            const int64_t delay = static_cast<int64_t>(std::llround(strumStep(engine, idx, count) * stepSec * hostFs_));
            schedulePluck(sampleClock_ + delay, s, ev);
        }
        nextDownstroke_ = !downstroke;
    }

    // ------------------------------------------------------------------ notes
    // Returns the string the note was given to (-1 if unplayable or consumed as a keyswitch).
    // channel: MIDI channel 0..15 (MPE member channels carry per-note bend/pressure);
    // noteId: CLAP note id (-1 if none) for note expressions.
    int noteOn(GuitarEngine& engine, int midiNote, double velocity01, int channel = 0, int32_t noteId = -1) {
        syncEngine(engine);
        if (handleKeyswitch(midiNote)) return -1;
        const double vel = std::clamp(velocity01, 0.05, 1.0);
        const int ch = std::clamp(channel, 0, kNumChannels - 1);
        int s = -1;
        if (mode_ == PlayMode::Strum) {
            s = noteOnStrum(engine, midiNote, vel);
            if (s < 0) return -1;
            Voice& v = voices_[s];
            v.channel = ch;
            v.noteId = noteId;
            v.key = midiNote;
            v.held = true;
            v.age = sampleClock_;
            latestString_ = s;
            return s;
        }
        switch (mode_) {
        case PlayMode::Legato:
        case PlayMode::Tapping:
        case PlayMode::FrettedSlide:
        case PlayMode::Bottleneck: s = noteOnLegato(engine, midiNote, vel); break;
        case PlayMode::NaturalHarmonic:
        case PlayMode::ArtificialHarmonic:
        case PlayMode::PinchHarmonic:
        case PlayMode::TappedHarmonic: s = noteOnHarmonic(engine, midiNote, vel); break;
        case PlayMode::DeadNote: s = noteOnDead(engine, midiNote, vel); break;
        case PlayMode::SlapPop: s = noteOnPlucked(engine, midiNote, vel, true); break;
        case PlayMode::BodyTap: {
            const BodyTapLocation loc = (midiNote < 52) ? BodyTapLocation::LowerBout
                                      : (midiNote < 64) ? BodyTapLocation::Bridge : BodyTapLocation::Golpe;
            engine.bodyTap(loc, vel);
            return -1;
        }
        default: s = noteOnPlucked(engine, midiNote, vel, false); break;
        }
        if (s < 0) return -1;
        Voice& v = voices_[s];
        v.channel = ch;
        v.noteId = noteId;
        v.key = midiNote;
        v.held = true;
        v.sustained = false;
        v.age = sampleClock_;
        // Per-note state: channel bend (MPE), lead-bend routing, pressure, vibrato
        if (wheelMode_ == PitchWheelMode::Mpe && ch != 0) {
            engine.setBendSemitones(s, chan_[ch].bend);
            engine.setPressurePull(s, chan_[ch].pressure);
        } else if (wheelMode_ == PitchWheelMode::LeadBend || !hasTremolo(engine)) {
            if (latestString_ >= 0 && latestString_ != s) engine.setBendSemitones(latestString_, 0.0);
            engine.setBendSemitones(s, wheelSemis_);
        } else {
            engine.setBendSemitones(s, 0.0);
        }
        latestString_ = s;
        applyVibrato(engine, s);
        return s;
    }

    void noteOff(GuitarEngine& engine, int midiNote, int channel = 0, int32_t noteId = -1) {
        syncEngine(engine);
        if (isKeyswitch(midiNote)) return;
        if (mode_ == PlayMode::BodyTap) return;
        if (mode_ == PlayMode::Strum && noteOffStrum(engine, midiNote)) return;
        const int ch = std::clamp(channel, 0, kNumChannels - 1);
        for (int s = 0; s < nc_; ++s) {
            Voice& v = voices_[s];
            // remove the key from this string's legato stack wherever it sits
            const bool wasTop = (v.nHeld > 0 && v.heldNotes[v.nHeld - 1] == midiNote);
            removeHeld(v, midiNote);
            if (v.note < 0 || v.key != midiNote) continue;
            if (noteId >= 0 && v.noteId >= 0 && v.noteId != noteId) continue;
            if (noteId < 0 && v.channel != ch && wheelMode_ == PitchWheelMode::Mpe) continue;
            if (wasTop && v.nHeld > 0) { legatoBackTo(engine, s, v.heldNotes[v.nHeld - 1]); continue; }
            v.held = false;
            if (sustainPedal_) { v.sustained = true; continue; }
            releaseString(engine, s);
        }
    }

    void allNotesOff(GuitarEngine& engine) {
        syncEngine(engine);
        for (int s = 0; s < nc_; ++s) {
            if (voices_[s].note >= 0) releaseString(engine, s);
            voices_[s] = Voice{};
        }
    }

    // Tablature input (a click on string s, fret f) realised with the current play mode.
    // Natural harmonics touch the node above fret f (12 -> q 2, 7/19 -> 3, 5 -> 4, 4/9/16 -> 5).
    void playAt(GuitarEngine& engine, int s, int fret, double vel01) {
        syncEngine(engine);
        if (!engine.validString(s)) return;
        const int f = std::clamp(fret, 0, kNumFrets);
        const double vel = std::clamp(vel01, 0.05, 1.0);
        const int open = engine.courseParams(s).midiNoteOpen;
        Voice& v = voices_[s];
        const bool sounding = v.note >= 0;
        switch (mode_) {
        case PlayMode::Legato:
        case PlayMode::Tapping:
        case PlayMode::FrettedSlide:
        case PlayMode::Bottleneck:
            if (sounding && f != v.fret && (mode_ != PlayMode::Bottleneck || f > 0 || engine.art(s).bottleneckOn())) {
                continueString(engine, s, f, vel);
                v.note = open + f;
                v.fret = f;
                break;
            }
            beginVoice(engine, s, open + f, f);
            if (mode_ == PlayMode::Bottleneck) {
                if (f > 0) engine.setBottleneck(s, true, static_cast<double>(f));
                else { engine.setBottleneck(s, false, 1.0); engine.setFret(s, 0, 1.0); }
                schedulePluck(sampleClock_, s, makePluckPreset(pluckStyle_, vel, pickPosNorm_, true));
            } else if (mode_ == PlayMode::Tapping && f > 0) {
                engine.setFret(s, 0, 1.0);
                engine.tap(s, f, vel);
            } else {
                engine.setFret(s, f, 1.0);
                schedulePluck(sampleClock_ + settleSamples(f), s, makePluckPreset(pluckStyle_, vel, pickPosNorm_, true));
            }
            break;
        case PlayMode::NaturalHarmonic:
        case PlayMode::ArtificialHarmonic:
        case PlayMode::PinchHarmonic:
        case PlayMode::TappedHarmonic: {
            static constexpr int kSemis[8] = {0, 0, 12, 19, 24, 28, 31, 34};
            PendingAction a;
            a.harmonic = true;
            a.stringIdx = s;
            a.vel = vel;
            a.nodeOffset = harmOffset_;
            a.style = pluckStyle_;
            int stop = f;
            if (mode_ == PlayMode::NaturalHarmonic) {
                a.htype = HarmonicType::Natural;
                a.q = (f == 12) ? 2 : (f == 7 || f == 19) ? 3 : (f == 5) ? 4 : (f == 4 || f == 9 || f == 16) ? 5 : harmQ_;
                stop = 0;
            } else if (mode_ == PlayMode::ArtificialHarmonic) {
                a.htype = HarmonicType::Artificial;
                a.q = std::min(harmQ_, 4);
            } else if (mode_ == PlayMode::PinchHarmonic) {
                a.htype = HarmonicType::Pinch;
                a.q = harmQ_;
                a.style = PluckStyle::StiffPick;
            } else {
                a.htype = HarmonicType::Tapped;
                a.q = 2;
            }
            clearGestures(engine, s);
            beginVoice(engine, s, open + stop + kSemis[a.q], stop);
            engine.setFret(s, stop, 1.0);
            schedule(sampleClock_ + settleSamples(stop), a);
            break;
        }
        case PlayMode::DeadNote: {
            clearGestures(engine, s);
            engine.setFret(s, 0, 1.0);
            const auto& sp = engine.courseParams(s);
            engine.setLeftHandMute(s, 1.0, (f > 0) ? sp.padPosition(f) + 4.0e-3 : 0.293 * sp.length);
            v.note = open + f;
            v.fret = 0;
            v.nHeld = 0;
            schedulePluck(sampleClock_, s, makePluckPreset(pluckStyle_, vel, pickPosNorm_, true));
            break;
        }
        case PlayMode::BodyTap:
            engine.bodyTap((s < 2) ? BodyTapLocation::LowerBout : (s < 4) ? BodyTapLocation::Bridge : BodyTapLocation::Golpe, vel);
            return;
        default: // Normal, SlapPop
            clearGestures(engine, s);
            beginVoice(engine, s, open + f, f);
            engine.setFret(s, f, 1.0);
            schedulePluck(sampleClock_ + settleSamples(f), s,
                          (mode_ == PlayMode::SlapPop)
                              ? makePluckPreset((s < 3) ? PluckStyle::Slap : PluckStyle::Pop, vel, 0.76, true)
                              : makePluckPreset(pluckStyle_, vel, pickPosNorm_, true));
            break;
        }
        v.held = false;
        v.key = v.note;
        v.age = sampleClock_;
        latestString_ = s;
        applyVibrato(engine, s);
    }

    // Physical hammer-on / pull-off on a given string (tablature API)
    void legatoFret(GuitarEngine& engine, int stringIdx, int newFret, double vel01 = 0.7) {
        syncEngine(engine);
        if (!engine.validString(stringIdx)) return;
        const int f = std::clamp(newFret, 0, kNumFrets);
        const int cur = engine.speakingFret(stringIdx);
        if (f > cur) engine.hammerOn(stringIdx, f, vel01);
        else if (f < cur) engine.pullOff(stringIdx, f, vel01);
        Voice& v = voices_[stringIdx];
        v.fret = f;
        v.note = engine.courseParams(stringIdx).midiNoteOpen + f;
    }

    // ------------------------------------------------------------------ pitch & expression
    // Global wheel in semitones (non-MPE channels and the MPE master channel)
    void setPitchWheel(GuitarEngine& engine, double semitones) {
        syncEngine(engine);
        wheelSemis_ = semitones;
        const bool trem = hasTremolo(engine);
        if (wheelMode_ == PitchWheelMode::LeadBend || !trem) {
            if (wheelMode_ == PitchWheelMode::Mpe) {
                // master-channel bend without an arm: shifts every sounding note
                for (int s = 0; s < nc_; ++s)
                    if (voices_[s].note >= 0) engine.setBendSemitones(s, chan_[voices_[s].channel].bend + semitones);
                return;
            }
            if (latestString_ >= 0) engine.setBendSemitones(latestString_, semitones);
            return;
        }
        engine.setWhammy(-semitones); // wheel down = dive
    }
    void setGlobalPitchBend(GuitarEngine& engine, double semitones) { setPitchWheel(engine, semitones); }

    // MPE member-channel pitch bend (semitones) -> the strings playing that channel's notes
    void setChannelBend(GuitarEngine& engine, int channel, double semitones) {
        syncEngine(engine);
        const int ch = std::clamp(channel, 0, kNumChannels - 1);
        if (wheelMode_ != PitchWheelMode::Mpe || ch == 0) { setPitchWheel(engine, semitones); return; }
        chan_[ch].bend = semitones;
        const double master = hasTremolo(engine) ? 0.0 : wheelSemis_;
        for (int s = 0; s < nc_; ++s)
            if (voices_[s].note >= 0 && voices_[s].channel == ch) engine.setBendSemitones(s, semitones + master);
    }

    // Channel pressure: per channel in MPE, otherwise the latest string
    void setChannelPressure(GuitarEngine& engine, int channel, double p01) {
        syncEngine(engine);
        const int ch = std::clamp(channel, 0, kNumChannels - 1);
        chan_[ch].pressure = std::clamp(p01, 0.0, 1.0);
        if (wheelMode_ == PitchWheelMode::Mpe && ch != 0) {
            for (int s = 0; s < nc_; ++s)
                if (voices_[s].note >= 0 && voices_[s].channel == ch) engine.setPressurePull(s, chan_[ch].pressure);
        } else if (latestString_ >= 0) {
            engine.setPressurePull(latestString_, chan_[ch].pressure);
        }
    }
    // Polyphonic key pressure -> fretting-pressure pitch pull on that key's string
    void setPolyPressure(GuitarEngine& engine, int midiNote, double p01) {
        syncEngine(engine);
        for (int s = 0; s < nc_; ++s)
            if (voices_[s].note >= 0 && voices_[s].key == midiNote) engine.setPressurePull(s, p01);
    }

    // Mod wheel: vibrato depth 0..1 (0.5 st transverse / 0.3 st axial at full) on fretted strings
    void setVibratoAmount(GuitarEngine& engine, double amount01) {
        syncEngine(engine);
        vibAmount_ = std::clamp(amount01, 0.0, 1.0);
        for (int s = 0; s < nc_; ++s) applyVibrato(engine, s);
    }
    double vibratoAmount() const { return vibAmount_; }

    // CLAP note expressions, addressed by note id (if >= 0) or by key + channel
    void noteExpression(GuitarEngine& engine, NoteExpression type, int32_t noteId, int channel, int key, double value) {
        syncEngine(engine);
        for (int s = 0; s < nc_; ++s) {
            const Voice& v = voices_[s];
            if (v.note < 0) continue;
            const bool match = (noteId >= 0) ? (v.noteId == noteId)
                                             : ((key < 0 || v.key == key) && (channel < 0 || v.channel == channel));
            if (!match) continue;
            switch (type) {
            case NoteExpression::Tuning: engine.setBendSemitones(s, std::clamp(value, -2.0, 4.0)); break;
            case NoteExpression::Vibrato:
                engine.setVibrato(s, (engine.speakingFret(s) > 0) ? vibDepthFor(engine, s) * std::clamp(value, 0.0, 1.0) : 0.0, vibRate_);
                break;
            case NoteExpression::Pressure: engine.setPressurePull(s, std::clamp(value, 0.0, 1.0)); break;
            }
        }
    }

    // ------------------------------------------------------------------ per-sample
    // Advance one host sample, firing any due scheduled actions
    void tick(GuitarEngine& engine) {
        syncEngine(engine);
        if (nPending_ > 0) {
            for (auto& p : pending_) {
                if (!p.active || sampleClock_ < p.triggerSample) continue;
                if (p.harmonic) engine.playHarmonic(p.stringIdx, p.htype, p.q, p.vel, p.style, p.nodeOffset);
                else engine.pluckString(p.stringIdx, p.pluck);
                p.active = false;
                --nPending_;
            }
        }
        ++sampleClock_;
    }

    int64_t sampleClock() const { return sampleClock_; }
    int stringNote(int s) const { return (s >= 0 && s < nc_) ? voices_[s].note : -1; }
    int stringChannel(int s) const { return (s >= 0 && s < nc_) ? voices_[s].channel : -1; }
    int heldCount(int s) const { return (s >= 0 && s < nc_) ? voices_[s].nHeld : 0; }
    int latestString() const { return latestString_; }

private:
    struct PendingAction {
        bool active = false;
        bool harmonic = false;
        int64_t triggerSample = 0;
        int stringIdx = 0;
        PluckEvent pluck{};
        HarmonicType htype = HarmonicType::Natural;
        int q = 2;
        double vel = 0.7, nodeOffset = 0.0;
        PluckStyle style = PluckStyle::MediumPick;
    };
    struct Voice {
        int note = -1;          // sounding MIDI pitch (-1 = silent / released)
        int key = -1;           // key that started it (= note except for harmonics)
        int fret = 0;
        int channel = 0;
        int32_t noteId = -1;
        int64_t age = 0;
        bool held = false, sustained = false;
        int heldNotes[kMaxHeld]{};
        int nHeld = 0;
    };
    struct Channel { double bend = 0.0, pressure = 0.0; };

    static bool hasTremolo(const GuitarEngine& e) { return e.tremoloType() != TremoloType::Hardtail; }

    double vibDepthFor(const GuitarEngine& e, int s) const { return e.courseParams(s).isNylon ? 0.3 : 0.5; }
    void applyVibrato(GuitarEngine& engine, int s) {
        const bool fretted = engine.speakingFret(s) > 0 || engine.art(s).bottleneckOn();
        const double depth = (fretted && voices_[s].note >= 0) ? vibDepthFor(engine, s) * vibAmount_ : 0.0;
        engine.setVibrato(s, depth, vibRate_);
    }

    void releaseString(GuitarEngine& engine, int s) {
        // Realistic release: the fretting hand relaxes onto the string (two-point flesh damper)
        engine.setLeftHandMute(s, 0.55);
        engine.setVibrato(s, 0.0, vibRate_);
        engine.setPressurePull(s, 0.0);
        Voice& v = voices_[s];
        v.note = -1;
        v.held = v.sustained = false;
        v.nHeld = 0;
    }

    // Stop sliding hardware and right-hand touches before a plain fretted note
    void clearGestures(GuitarEngine& engine, int s) {
        if (engine.art(s).bottleneckOn()) engine.setBottleneck(s, false, 1.0);
    }

    static void pushHeld(Voice& v, int note) {
        removeHeld(v, note);
        if (v.nHeld == kMaxHeld) { for (int i = 1; i < kMaxHeld; ++i) v.heldNotes[i - 1] = v.heldNotes[i]; --v.nHeld; }
        v.heldNotes[v.nHeld++] = note;
    }
    static void removeHeld(Voice& v, int note) {
        int w = 0;
        for (int i = 0; i < v.nHeld; ++i) if (v.heldNotes[i] != note) v.heldNotes[w++] = v.heldNotes[i];
        v.nHeld = w;
    }

    // Best string for `note` sounding at fret + interval; minFret..maxFret limits the fret
    int chooseString(const GuitarEngine& engine, int note, int interval, int minFret, int maxFret, int& fretOut) const {
        int bestS = -1;
        double bestScore = 1e9;
        for (int s = 0; s < nc_; ++s) {
            const int fret = note - engine.courseParams(s).midiNoteOpen - interval;
            if (fret < minFret || fret > maxFret || fret > kNumFrets) continue;
            // prefer close to the hand, open strings near the nut, free strings over ringing ones
            const double dist = (fret == 0 && handFretPos_ <= 4.5) ? 0.5 : std::abs(fret - handFretPos_);
            const double occupied = (voices_[s].note >= 0 && (voices_[s].held || voices_[s].sustained)) ? 4.5
                                  : (voices_[s].note >= 0 ? 1.0 : 0.0);
            const double high = (fret > 15) ? 0.35 * (fret - 15) : 0.0;
            const double score = dist + occupied + high;
            if (score < bestScore) { bestScore = score; bestS = s; fretOut = fret; }
        }
        return bestS;
    }

    void moveHand(int fret) { if (fret > 0) handFretPos_ = 0.7 * handFretPos_ + 0.3 * fret; }

    int64_t settleSamples(int fret) const { return (fret > 0) ? static_cast<int64_t>(0.0015 * hostFs_) : 0; }

    void beginVoice(GuitarEngine& engine, int s, int note, int fret) {
        engine.setLeftHandMute(s, 0.0);
        Voice& v = voices_[s];
        v.note = note;
        v.fret = fret;
        v.nHeld = 0;
        pushHeld(v, note);
        moveHand(fret);
    }

    // Plain plucked note (Normal / SlapPop)
    int noteOnPlucked(GuitarEngine& engine, int note, double vel, bool slapPop) {
        int fret = 0;
        const int s = chooseString(engine, note, 0, 0, kNumFrets, fret);
        if (s < 0) return -1;
        clearGestures(engine, s);
        beginVoice(engine, s, note, fret);
        engine.setFret(s, fret, 1.0);
        PluckEvent ev;
        if (slapPop) {
            ev = makePluckPreset((s < 3) ? PluckStyle::Slap : PluckStyle::Pop, vel, 0.76, true);
        } else {
            ev = makePluckPreset(pluckStyle_, vel, pickPosNorm_, nextDownstroke_);
            nextDownstroke_ = !nextDownstroke_;
        }
        schedulePluck(sampleClock_ + settleSamples(fret), s, ev);
        return s;
    }

    // Legato / tapping / slide modes: a note reachable on a held string continues that string
    int noteOnLegato(GuitarEngine& engine, int note, double vel) {
        const bool tapping = (mode_ == PlayMode::Tapping);
        const int reach = tapping ? 14 : 5;
        int bestS = -1, bestFret = 0;
        int64_t bestAge = -1;
        for (int s = 0; s < nc_; ++s) {
            const Voice& v = voices_[s];
            if (v.note < 0 || !(v.held || v.sustained)) continue;
            const int fret = note - engine.courseParams(s).midiNoteOpen;
            if (fret < 0 || fret > kNumFrets || fret == v.fret || std::abs(fret - v.fret) > reach) continue;
            if (v.age > bestAge) { bestAge = v.age; bestS = s; bestFret = fret; }
        }
        if (bestS >= 0) {
            continueString(engine, bestS, bestFret, vel);
            Voice& v = voices_[bestS];
            pushHeld(v, note);
            v.note = note;
            v.fret = bestFret;
            moveHand(bestFret);
            return bestS;
        }
        // First note of a phrase on this string
        int fret = 0;
        const int s = chooseString(engine, note, 0, 0, kNumFrets, fret);
        if (s < 0) return -1;
        beginVoice(engine, s, note, fret);
        if (mode_ == PlayMode::Bottleneck) {
            if (fret > 0) engine.setBottleneck(s, true, static_cast<double>(fret));
            else { engine.setBottleneck(s, false, 1.0); engine.setFret(s, 0, 1.0); }
            schedulePluck(sampleClock_, s, makePluckPreset(pluckStyle_, vel, pickPosNorm_, nextDownstroke_));
            nextDownstroke_ = !nextDownstroke_;
            return s;
        }
        clearGestures(engine, s);
        if (tapping && fret > 0) {
            engine.setFret(s, 0, 1.0);
            engine.tap(s, fret, vel); // tapped from silence: no pick
            return s;
        }
        engine.setFret(s, fret, 1.0);
        schedulePluck(sampleClock_ + settleSamples(fret), s, makePluckPreset(pluckStyle_, vel, pickPosNorm_, nextDownstroke_));
        nextDownstroke_ = !nextDownstroke_;
        return s;
    }

    // Move a sounding string to `fret` with the current mode's left-hand technique
    void continueString(GuitarEngine& engine, int s, int fret, double vel) {
        const int cur = engine.speakingFret(s);
        switch (mode_) {
        case PlayMode::FrettedSlide:
            if (fret > 0 && cur > 0) engine.slideTo(s, fret, slideTime_);
            else if (fret > cur) engine.hammerOn(s, fret, vel);
            else engine.pullOff(s, fret, vel);
            break;
        case PlayMode::Bottleneck:
            if (fret > 0 && engine.art(s).bottleneckOn()) engine.glideBottleneck(s, static_cast<double>(fret), slideTime_);
            else if (fret > 0) engine.setBottleneck(s, true, static_cast<double>(fret));
            else engine.setBottleneck(s, false, 1.0);
            break;
        case PlayMode::Tapping:
            if (fret > cur) engine.tap(s, fret, vel);
            else engine.pullOff(s, fret, vel);
            break;
        default:
            if (fret > cur) engine.hammerOn(s, fret, vel);
            else engine.pullOff(s, fret, vel);
            break;
        }
    }

    // Releasing the top note while a lower one is still held: pull-off / slide back to it
    void legatoBackTo(GuitarEngine& engine, int s, int note) {
        const int fret = note - engine.courseParams(s).midiNoteOpen;
        if (fret < 0 || fret > kNumFrets) { releaseString(engine, s); return; }
        continueString(engine, s, fret, 0.6);
        Voice& v = voices_[s];
        v.note = note;
        v.key = note;
        v.fret = fret;
    }

    // Harmonic modes: the MIDI note is the sounding pitch
    int noteOnHarmonic(GuitarEngine& engine, int note, double vel) {
        // round(12 log2 q): sounding interval of harmonic q above the stopped note
        static constexpr int kSemis[8] = {0, 0, 12, 19, 24, 28, 31, 34};
        int s = -1, fret = 0, q = 2;
        HarmonicType type = HarmonicType::Natural;
        switch (mode_) {
        case PlayMode::NaturalHarmonic:
            // lowest q (strongest harmonic) that has this pitch on some open string
            for (int qq = 2; qq <= 7 && s < 0; ++qq) {
                int f = 0;
                const int cand = chooseString(engine, note, kSemis[qq], 0, 0, f);
                if (cand >= 0) { s = cand; q = qq; fret = 0; }
            }
            if (s >= 0) break;
            [[fallthrough]]; // not on an open string: play it as an artificial harmonic
        case PlayMode::ArtificialHarmonic:
            type = HarmonicType::Artificial;
            for (int qq : {harmQ_ <= 4 ? harmQ_ : 2, 2, 3, 4}) {
                int f = 0;
                const int cand = chooseString(engine, note, kSemis[qq], 0, 15, f);
                if (cand >= 0) { s = cand; q = qq; fret = f; break; }
            }
            break;
        case PlayMode::PinchHarmonic:
            type = HarmonicType::Pinch;
            for (int qq : {harmQ_, 3, 4, 5, 2, 6, 7}) {
                int f = 0;
                const int cand = chooseString(engine, note, kSemis[qq], 0, 17, f);
                if (cand >= 0) { s = cand; q = qq; fret = f; break; }
            }
            break;
        default: // TappedHarmonic: the touch is at the half node, 12 frets up
            type = HarmonicType::Tapped;
            s = chooseString(engine, note, 12, 0, 10, fret);
            q = 2;
            break;
        }
        if (s < 0) return -1;
        clearGestures(engine, s);
        beginVoice(engine, s, note, fret);
        engine.setFret(s, fret, 1.0);
        PendingAction a;
        a.harmonic = true;
        a.stringIdx = s;
        a.htype = type;
        a.q = q;
        a.vel = vel;
        a.nodeOffset = harmOffset_;
        a.style = (type == HarmonicType::Pinch) ? PluckStyle::StiffPick : pluckStyle_;
        schedule(sampleClock_ + settleSamples(fret), a);
        return s;
    }

    // Left-hand dead note: the fretting hand rests on the string at the fret without pressing
    int noteOnDead(GuitarEngine& engine, int note, double vel) {
        int fret = 0;
        const int s = chooseString(engine, note, 0, 0, kNumFrets, fret);
        if (s < 0) return -1;
        clearGestures(engine, s);
        engine.setFret(s, 0, 1.0);
        const auto& sp = engine.courseParams(s);
        const double xHand = (fret > 0) ? sp.padPosition(fret) + 4.0e-3 : 0.293 * sp.length;
        engine.setLeftHandMute(s, 1.0, xHand);
        Voice& v = voices_[s];
        v.note = note;
        v.fret = 0;
        v.nHeld = 0;
        pushHeld(v, note);
        schedulePluck(sampleClock_, s, makePluckPreset(pluckStyle_, vel, pickPosNorm_, nextDownstroke_));
        nextDownstroke_ = !nextDownstroke_;
        return s;
    }

    // ---------------------------------------------------------------- strum mode (roadmap 2.3)
    bool isStrumTrigger(int key) const { return key >= strumTrigger_ && key < strumTrigger_ + 12; }
    bool isStrumPick(int key) const { return key >= strumTrigger_ + 12 && key < strumTrigger_ + 24; }

    void revoice(const GuitarEngine& engine) {
        int notes[128];
        int n = 0;
        for (int k = 0; k < 128; ++k) if (chordHeld_[k]) notes[n++] = k;
        if (n == 0) return; // keep the last shape (a strum with no keys replays it)
        int open[kMaxStrings];
        for (int s = 0; s < nc_; ++s) open[s] = engine.courseParams(s).midiNoteOpen;
        const ChordVoicing v = voiceChord(open, nc_, notes, n, handFretPos_);
        if (!v.valid) return;
        for (int s = 0; s < nc_; ++s) strumFrets_[s] = v.frets[s];
        handFretPos_ = (v.position == 0) ? 1.5 : v.position + 1.5;
    }

    // Returns the picked string for single-string picks, else -1
    int noteOnStrum(GuitarEngine& engine, int key, double vel) {
        if (isStrumPick(key)) return pickChordString(engine, key - strumTrigger_ - 12, vel);
        if (!isStrumTrigger(key)) {
            if (key < 0 || key > 127) return -1;
            if (!chordHeld_[key]) { chordHeld_[key] = 1; ++nChordHeld_; }
            revoice(engine);
            return -1;
        }
        const auto act = static_cast<StrumAction>(key - strumTrigger_);
        if (act < StrumAction::Count) strumAction(engine, act, vel);
        return -1;
    }

public:
    // ---- the chord hand and the strumming hand, one gesture at a time (also used by ChordPlayer)
    // Moves the fretting hand to a new shape: strings it leaves stop ringing, common tones go on
    void setChordShape(GuitarEngine& engine, const std::array<int, kMaxStrings>& frets) {
        syncEngine(engine);
        for (int s = 0; s < nc_; ++s) {
            if (voices_[s].note >= 0 && voices_[s].fret != frets[s]) releaseString(engine, s);
            strumFrets_[s] = frets[s];
        }
    }
    // The fingers leave for the next shape a moment early: strings that will change are damped now,
    // so that no fret closes on a string in full swing
    void leaveChordFor(GuitarEngine& engine, const std::array<int, kMaxStrings>& next) {
        syncEngine(engine);
        for (int s = 0; s < nc_; ++s)
            if (voices_[s].note >= 0 && voices_[s].fret != next[s]) releaseString(engine, s);
    }
    // Picks one string of the current shape; returns it, or -1 when the shape mutes it
    int pickChordString(GuitarEngine& engine, int s, double vel) {
        syncEngine(engine);
        if (s < 0 || s >= nc_ || strumFrets_[s] < 0) return -1;
        const int f = strumFrets_[s];
        clearGestures(engine, s);
        beginVoice(engine, s, engine.courseParams(s).midiNoteOpen + f, f);
        engine.setFret(s, f, 1.0);
        schedulePluck(sampleClock_ + settleSamples(f), s, makePluckPreset(pluckStyle_, vel, pickPosNorm_, true));
        return s;
    }
    void strumAction(GuitarEngine& engine, StrumAction act, double vel) {
        syncEngine(engine);
        // Harder hits strum faster; arpeggios step slower
        const double dur = strumMs_ * (1.45 - 0.9 * vel);
        int lo = 0, hi = nc_ - 1;
        int first = 0;
        while (first < nc_ && strumFrets_[first] < 0) ++first;
        const int voiced = nc_ - first;
        switch (act) {
        case StrumAction::Down:
        case StrumAction::Up:
        case StrumAction::DownForce: {
            bool down = (act != StrumAction::Up);
            if (act == StrumAction::Down && strumAlternate_) {
                // A pause longer than a beat at 60 bpm restarts the pattern on a downstroke
                if (sampleClock_ - lastStrumSample_ > static_cast<int64_t>(1.0 * hostFs_)) strumNextDown_ = true;
                down = strumNextDown_;
            }
            // Upstrokes skip the lowest voiced string or two (they catch the treble side)
            if (!down) lo = first + std::min(2, std::max(0, voiced - 4));
            strumRange(engine, down, lo, hi, dur, vel, false, 1.0);
            strumNextDown_ = !down;
            break;
        }
        case StrumAction::DownBass:
            strumRange(engine, true, 0, first + std::max(1, (voiced + 1) / 2) - 1, dur, vel, false, 1.0);
            strumNextDown_ = false;
            break;
        case StrumAction::UpTreble:
            strumRange(engine, false, first + voiced / 2, hi, dur, vel, false, 1.0);
            strumNextDown_ = true;
            break;
        case StrumAction::Chuck:
            strumRange(engine, strumNextDown_ || !strumAlternate_, 0, hi, 0.6 * dur, vel, true, 1.0);
            if (strumAlternate_) strumNextDown_ = !strumNextDown_;
            break;
        case StrumAction::ArpUp:
        case StrumAction::ArpDown: {
            const double stepMs = std::clamp(4.0 * strumMs_ * (1.3 - 0.6 * vel), 40.0, 300.0);
            strumRange(engine, act == StrumAction::ArpUp, 0, hi, stepMs * std::max(1, voiced - 1), vel, false, 0.85);
            break;
        }
        case StrumAction::Choke:
            for (int s = 0; s < nc_; ++s) {
                if (voices_[s].note >= 0) releaseString(engine, s);
                // the whole hand flattens onto the strings, away from the frets it was holding
                engine.setFret(s, 0, 1.0);
                engine.setLeftHandMute(s, 1.0, 0.293 * engine.courseParams(s).length);
            }
            break;
        default: break;
        }
        if (act != StrumAction::Choke) lastStrumSample_ = sampleClock_;
    }

private:

    // Strum strings lo..hi of the current shape. dead = fretting hand lifted (chuck).
    void strumRange(GuitarEngine& engine, bool down, int lo, int hi, double durMs, double vel, bool dead, double velScale) {
        int order[kMaxStrings];
        int count = 0;
        lo = std::max(lo, 0);
        hi = std::min(hi, nc_ - 1);
        if (down) { for (int s = lo; s <= hi; ++s) if (strumFrets_[s] >= 0) order[count++] = s; }
        else { for (int s = hi; s >= lo; --s) if (strumFrets_[s] >= 0) order[count++] = s; }
        if (count == 0) return;
        for (int s = 0; s < nc_; ++s) {
            const int f = strumFrets_[s];
            if (f < 0) {
                // Strings outside the shape: the fretting hand keeps them quiet
                if (voices_[s].note < 0) engine.setLeftHandMute(s, 1.0);
                continue;
            }
            if (s < lo || s > hi) continue;
            clearGestures(engine, s);
            Voice& v = voices_[s];
            if (dead) {
                engine.setFret(s, 0, 1.0);
                const auto& sp = engine.courseParams(s);
                engine.setLeftHandMute(s, 1.0, (f > 0) ? sp.padPosition(f) + 4.0e-3 : 0.293 * sp.length);
                v = Voice{};
                continue;
            }
            engine.setLeftHandMute(s, 0.0);
            engine.setFret(s, f, 1.0);
            v = Voice{};
            v.note = engine.courseParams(s).midiNoteOpen + f;
            v.key = v.note;
            v.fret = f;
            v.held = nChordHeld_ > 0;
            v.age = sampleClock_;
        }
        const double stepSec = (count > 1) ? (durMs * 1.0e-3) / (count - 1) : 0.0;
        const int64_t settle = static_cast<int64_t>(0.0015 * hostFs_);
        for (int idx = 0; idx < count; ++idx) {
            const int s = order[idx];
            const double posJitter = 0.008 * (s - 0.5 * (nc_ - 1)) * (5.0 / std::max(1, nc_ - 1));
            const double accent = vel * velScale * (down ? (1.0 - 0.04 * idx) : (0.90 + 0.02 * idx));
            const PluckEvent ev = makePluckPreset(dead ? PluckStyle::MediumPick : pluckStyle_, std::clamp(accent, 0.1, 1.0),
                                                  pickPosNorm_ + posJitter, down);
            schedulePluck(sampleClock_ + settle + static_cast<int64_t>(std::llround(strumStep(engine, idx, count) * stepSec * hostFs_)), s, ev);
        }
    }

    // Strum-mode note-off. Returns true when the key was a chord or trigger key (consumed).
    bool noteOffStrum(GuitarEngine& engine, int key) {
        if (isStrumTrigger(key)) return true;
        if (isStrumPick(key)) return false; // a single pick behaves like a normal note
        if (key < 0 || key > 127 || !chordHeld_[key]) return true;
        chordHeld_[key] = 0;
        --nChordHeld_;
        if (nChordHeld_ > 0) { revoice(engine); return true; }
        // Last chord key up: the fretting hand lets go and damps (unless the pedal holds it)
        if (sustainPedal_) {
            for (int s = 0; s < nc_; ++s) if (voices_[s].note >= 0) { voices_[s].held = false; voices_[s].sustained = true; }
            return true;
        }
        for (int s = 0; s < nc_; ++s) if (voices_[s].note >= 0) releaseString(engine, s);
        return true;
    }

    // Position of stroke idx in a strum, in steps: the hand never crosses the strings evenly
    double strumStep(const GuitarEngine& engine, int idx, int count) {
        if (idx == 0 || engine.humanize() <= 0.0) return idx;
        rng_ = rng_ * 1664525u + 1013904223u;
        const double u = static_cast<double>(rng_ >> 8) / 8388608.0 - 1.0;
        return idx + (idx < count - 1 ? 0.45 : 0.25) * engine.humanize() * u;
    }

    void schedulePluck(int64_t atSample, int s, const PluckEvent& ev) {
        PendingAction a;
        a.stringIdx = s;
        a.pluck = ev;
        schedule(atSample, a);
    }
    void schedule(int64_t atSample, const PendingAction& a) {
        for (auto& p : pending_) {
            if (p.active) continue;
            p = a;
            p.active = true;
            p.triggerSample = atSample;
            ++nPending_;
            return;
        }
    }

    double hostFs_ = 48000.0;
    uint32_t rng_ = 0x1234567u;
    int64_t sampleClock_ = 0;
    double handFretPos_ = 2.0;
    bool nextDownstroke_ = true;
    bool sustainPedal_ = false;
    double pickPosNorm_ = 0.82;
    PluckStyle pluckStyle_ = PluckStyle::MediumPick;
    PlayMode mode_ = PlayMode::Normal;
    PitchWheelMode wheelMode_ = PitchWheelMode::LeadBend;
    int harmQ_ = 3;
    double harmOffset_ = 0.0;
    double slideTime_ = 0.12;
    double vibRate_ = 5.5, vibAmount_ = 0.0;
    double palm_ = 0.0;
    double wheelSemis_ = 0.0;
    int latestString_ = -1;

    // strum mode
    int strumTrigger_ = 84;   // C6
    double strumMs_ = 22.0;
    bool strumAlternate_ = true;
    bool strumNextDown_ = true;
    int64_t lastStrumSample_ = 0;
    std::array<uint8_t, 128> chordHeld_{};
    int nChordHeld_ = 0;
    std::array<int, kMaxStrings> strumFrets_{}; // starts as the open strings

    std::array<Voice, kMaxStrings> voices_{};
    int nc_ = kStdStrings;                 // courses of the engine last seen (syncEngine)
    int ksLow_ = kKeyswitchLow;            // first keyswitch note for that instrument
    InstrumentType syncedInstrument_ = InstrumentType::Count;
    std::array<Channel, kNumChannels> chan_{};
    std::array<PendingAction, kMaxPending> pending_{};
    int nPending_ = 0;
};

} // namespace pg
