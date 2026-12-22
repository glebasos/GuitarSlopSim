#pragma once

#include <iterator>

// Tooltip texts for the controls that the app and the plugin window share. A control that offers
// several options has a text for each of them.
namespace pg::tips {

inline constexpr const wchar_t* kKnobHow = L"Drag or scroll (Shift = fine). Double-click = default";
inline constexpr const wchar_t* kChoiceHow = L"Right-click = default";

template <size_t N> const wchar_t* pick(const wchar_t* const (&t)[N], int i) { return i >= 0 && i < static_cast<int>(N) ? t[i] : L""; }

// ---- options, by their value

inline const wchar_t* guitar(int i) {
    static constexpr const wchar_t* k[] = {
        L"Nylon strings and a spruce top: clear and quick to answer.",
        L"Nylon strings and a cedar top: darker and softer than spruce.",
        L"Large steel-string acoustic, made for picking and strumming.",
        L"Solid body with three single-coil pickups: bright and clear.",
        L"Mahogany body with humbuckers: thick, with less treble.",
        L"Four-string bass, tuned E A D G.",
        L"Five-string bass with a low B.",
        L"Seven-string electric with a low B and humbuckers.",
        L"Eight-string electric with a low F# and humbuckers.",
        L"Steel-string acoustic with six pairs of strings, the lower four in octaves."};
    return pick(k, i);
}
inline const wchar_t* pluck(int i) {
    static constexpr const wchar_t* k[] = {
        L"A hard pick: fast, crisp attack.",
        L"A medium pick: works for single notes and for strumming.",
        L"Flesh and nail together, as classical players pluck.",
        L"Thumb or fingertip without nail: warm and soft.",
        L"The thumb hits the string down onto the frets.",
        L"A finger pulls the string up and lets it snap back onto the frets."};
    return pick(k, i);
}
inline const wchar_t* playMode(int i) {
    static constexpr const wchar_t* k[] = {
        L"Each note is fretted and picked.",
        L"Overlapping notes on a string are hammered on and pulled off instead of picked.",
        L"Notes are tapped onto the fretboard. Letting go pulls off to the note still held.",
        L"A finger touches the open string at a node, so only the harmonic rings.",
        L"The note is fretted, and the picking hand touches a node above it: a clear harmonic.",
        L"Pick and thumb touch the string together: a squealing harmonic.",
        L"The note is fretted, and its harmonic is tapped 12 frets higher.",
        L"Overlapping notes on a string slide from fret to fret.",
        L"A glass slide on the string: notes glide, without frets.",
        L"The fretting hand damps the string: a short click without a pitch.",
        L"The thumb slaps the low strings, a finger pops the high ones.",
        L"Keys knock on the guitar's body: low, middle and high keys hit different places.",
        L"Hold a chord and play it with the strum keys: strokes down and up, chucks and arpeggios."};
    return pick(k, i);
}
inline const wchar_t* wheel(int i) {
    static constexpr const wchar_t* k[] = {
        L"The pitch wheel bends the string you played last.",
        L"The pitch wheel moves the tremolo arm. On a hardtail bridge it bends the last string.",
        L"Every note has its own bend, for MPE keyboards and controllers."};
    return pick(k, i);
}
inline const wchar_t* pickup(int i) {
    static constexpr const wchar_t* k[] = {
        L"The pickup nearest the bridge: brightest, with the most bite.",
        L"Bridge and middle pickups together.",
        L"The middle pickup alone.",
        L"Middle and neck pickups together.",
        L"The pickup nearest the neck: round and full."};
    return pick(k, i);
}
inline const wchar_t* mics(int i) {
    static constexpr const wchar_t* k[] = {
        L"One microphone near the 12th fret, one near the bridge.",
        L"Microphones close to the soundhole and the bridge: warm and direct.",
        L"A stereo pair 1 m in front, as a listener hears the guitar.",
        L"Where the ears of the player are, above the guitar.",
        L"Two microphones far apart, for a wide stereo image."};
    return pick(k, i);
}
inline const wchar_t* soundFrom(int i) {
    static constexpr const wchar_t* k[] = {
        L"A stereo pair of microphones in front of the body.",
        L"The pickup under the saddle. Load an impulse response (IR) to give it the sound of a miked body."};
    return pick(k, i);
}
inline const wchar_t* output(int i) {
    static constexpr const wchar_t* k[] = {
        L"The dry signal from the guitar's jack, for an amp sim.",
        L"The guitar through the built-in amp, speaker and room."};
    return pick(k, i);
}
inline const wchar_t* bridge(int i) {
    static constexpr const wchar_t* k[] = {
        L"The bridge is fixed.",
        L"The tremolo rests on the body: the arm only lowers the pitch.",
        L"The tremolo floats on its springs: the arm works both ways, and bending one string detunes the others."};
    return pick(k, i);
}

// ---- knobs, menus and switches

inline constexpr const wchar_t* kTouch = L"How firmly you pick: soft and round, or hard with a sharp attack.";
inline constexpr const wchar_t* kHumanize = L"Makes every stroke a little different in force, place and angle. At 0 % all are the same.";
inline constexpr const wchar_t* kPickPos = L"Where the string is struck: bright near the bridge, round near the neck.";
inline constexpr const wchar_t* kPalmMute = L"How heavily the palm rests on the strings near the bridge: from ringing to a short thud.";
inline constexpr const wchar_t* kPalmDist = L"How far the palm lies from the saddle. Farther away mutes more.";
inline constexpr const wchar_t* kStrumMs = L"Time the pick takes across all strings: short = one hit, long = strings heard one by one.";
inline constexpr const wchar_t* kStrumAlt = L"Repeated strums go down and up in turn. Off = always down.";
inline constexpr const wchar_t* kStrumKey = L"Lowest of the strum keys. Hold a chord below it; this key and those above it strum, mute and arpeggiate.";
inline constexpr const wchar_t* kSlideMs = L"Time a slide takes from one note to the next.";
inline constexpr const wchar_t* kSqueak = L"Noise of a finger or slide moving along wound strings.";
inline constexpr const wchar_t* kVibrato = L"Speed of the vibrato. The mod wheel sets how deep it is.";
inline constexpr const wchar_t* kHarmNumber = L"Which harmonic rings: 2 = an octave up, 3 = an octave and a fifth, 4 = two octaves.";
inline constexpr const wchar_t* kHarmOffset = L"How far the touching finger misses the exact spot. Off the spot, the harmonic gets weaker.";
inline constexpr const wchar_t* kAction = L"How high the strings lie. Low buzzes on the frets when you play hard, high stays clean.";
inline constexpr const wchar_t* kFretless = L"Takes the frets out: notes slide freely and stop where the finger lands.";
inline constexpr const wchar_t* kFbRadius = L"Curve of the fretboard. On a strongly curved one, big bends on the high strings choke.";
inline constexpr const wchar_t* kVolume = L"The guitar's volume knob. Turned down it also loses some treble, as a real one does.";
inline constexpr const wchar_t* kTone = L"The guitar's tone knob: turn it down for a darker sound.";
inline constexpr const wchar_t* kBleed = L"A small capacitor across the volume knob. It keeps the treble when you turn the volume down.";
inline constexpr const wchar_t* kCable = L"Capacitance of the guitar cable: a longer cable sounds darker.";
inline constexpr const wchar_t* kLoad = L"Input the guitar is plugged into. 1 M\u03A9 is the usual amp input, lower ones take away treble.";
inline constexpr const wchar_t* kPoles = L"How far the strings lie beside the pickup's magnets: slightly quieter, with a changed tone.";
inline constexpr const wchar_t* kDeadSpots = L"On some frets the neck soaks up the string's energy, so notes die sooner, as on real guitars.";
inline constexpr const wchar_t* kRocking = L"Lets the bridge also rock sideways, which couples both directions of the string to the top.";
inline constexpr const wchar_t* kTrim = L"Level of the dry line signal. 0 dB suits amp sims that expect 12.2 dBu at full scale.";
inline constexpr const wchar_t* kGain = L"How hard the amp is driven: clean when low, distorted when high.";
inline constexpr const wchar_t* kBass = L"Amount of low end in the amp.";
inline constexpr const wchar_t* kMid = L"Amount of midrange in the amp: more cuts through, less sounds hollow.";
inline constexpr const wchar_t* kTreble = L"Amount of high end in the amp.";
inline constexpr const wchar_t* kRoom = L"How much of a small room you hear around the amp or the microphones.";
inline constexpr const wchar_t* kMaster = L"Loudness of the main output. It does not change the tone.";
inline constexpr const wchar_t* kLoadIr = L"Load a measured body sound (WAV impulse response) for the under-saddle pickup.";

} // namespace pg::tips
