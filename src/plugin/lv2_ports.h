#pragma once

// LV2 port layout, shared by the plugin and the .ttl generator. Saved sessions refer to the port
// symbols ("param_<id>"), which follow the stable CLAP parameter ids: never reorder.
namespace pglv2 {

inline constexpr const char* kPluginUri = "urn:physicalguitar:synth";
inline constexpr const char* kStateUri  = "urn:physicalguitar:synth#state"; // the CLAP state as one chunk

enum Port : unsigned {
    kPortEvents = 0, // atom sequence with MIDI
    kPortOutL   = 1,
    kPortOutR   = 2,
    kPortDi     = 3, // Line Out (DI), optional
    kPortParam0 = 4  // + CLAP parameter id
};

} // namespace pglv2
