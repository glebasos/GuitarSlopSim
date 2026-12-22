// Writes the LV2 metadata (manifest.ttl, PhysicalGuitar.ttl) from the CLAP plugin's own parameter
// list. Run by the build: physguitar_lv2_ttl <bundle dir> <plugin binary name>

#include "plugin/clap_abi.h"
#include "plugin/lv2_ports.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry;

namespace {

std::string quoted(const std::string& s) {
    std::string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') r += '\\';
        r += c;
    }
    return r + "\"";
}

std::string decimal(double v) {
    char b[64];
    std::snprintf(b, sizeof(b), "%.9g", v);
    std::string s = b;
    if (s.find_first_of(".e") == std::string::npos) s += ".0";
    return s;
}

std::string lower(std::string s) {
    for (char& c : s) c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
    return s;
}

bool writeFile(const std::filesystem::path& p, const std::string& text) {
    std::ofstream f(p, std::ios::binary);
    f << text;
    return static_cast<bool>(f.flush());
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: physguitar_lv2_ttl <bundle dir> <plugin binary name>\n";
        return 2;
    }
    using namespace pglv2;
    clap_entry.init("");
    const auto* factory = static_cast<const clap_plugin_factory_t*>(clap_entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
    const auto* desc = factory->get_plugin_descriptor(factory, 0);
    clap_host_t host{};
    host.clap_version = CLAP_VERSION_INIT;
    const clap_plugin_t* plug = factory->create_plugin(factory, &host, desc->id);
    if (!plug || !plug->init(plug)) return 1;
    const auto* params = static_cast<const clap_plugin_params_t*>(plug->get_extension(plug, CLAP_EXT_PARAMS));

    int major = 0, minor = 0, micro = 0;
    char dot = 0;
    std::istringstream version(desc->version);
    if (!(version >> major >> dot >> minor >> dot >> micro)) return 1;

    std::ostringstream man;
    man << "@prefix lv2:  <http://lv2plug.in/ns/lv2core#> .\n"
           "@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .\n\n"
        << "<" << kPluginUri << ">\n\ta lv2:Plugin , lv2:InstrumentPlugin ;\n\tlv2:binary <" << argv[2]
        << "> ;\n\trdfs:seeAlso <PhysicalGuitar.ttl> .\n";

    std::ostringstream t;
    t << "@prefix atom:  <http://lv2plug.in/ns/ext/atom#> .\n"
         "@prefix doap:  <http://usefulinc.com/ns/doap#> .\n"
         "@prefix lv2:   <http://lv2plug.in/ns/lv2core#> .\n"
         "@prefix midi:  <http://lv2plug.in/ns/ext/midi#> .\n"
         "@prefix pg:    <http://lv2plug.in/ns/ext/port-groups#> .\n"
         "@prefix rdfs:  <http://www.w3.org/2000/01/rdf-schema#> .\n"
         "@prefix state: <http://lv2plug.in/ns/ext/state#> .\n"
         "@prefix urid:  <http://lv2plug.in/ns/ext/urid#> .\n\n";

    std::vector<std::string> groups;
    std::ostringstream ports;
    const uint32_t n = params->count(plug);
    for (uint32_t i = 0; i < n; ++i) {
        clap_param_info_t info{};
        if (!params->get_info(plug, i, &info) || info.id != i) return 1;
        const std::string group = info.module;
        bool known = false;
        for (const auto& g : groups) known |= g == group;
        if (!known) groups.push_back(group);

        ports << " , [\n\t\ta lv2:InputPort , lv2:ControlPort ;\n\t\tlv2:index " << (kPortParam0 + i)
              << " ;\n\t\tlv2:symbol \"param_" << i << "\" ;\n\t\tlv2:name " << quoted(info.name)
              << " ;\n\t\tlv2:default " << decimal(info.default_value) << " ;\n\t\tlv2:minimum " << decimal(info.min_value)
              << " ;\n\t\tlv2:maximum " << decimal(info.max_value) << " ;\n\t\tpg:group <" << kPluginUri << "#group_"
              << lower(group) << ">";
        if (info.flags & CLAP_PARAM_IS_STEPPED) {
            ports << " ;\n\t\tlv2:portProperty lv2:integer";
            const int lo = static_cast<int>(std::lround(info.min_value)), hi = static_cast<int>(std::lround(info.max_value));
            if (hi - lo < 32) { // named choices; longer ranges (the trigger key) stay plain integers
                ports << " , lv2:enumeration";
                for (int v = lo; v <= hi; ++v) {
                    char txt[256] = "";
                    params->value_to_text(plug, i, v, txt, sizeof(txt));
                    ports << (v == lo ? " ;\n\t\tlv2:scalePoint " : " , ") << "[ rdfs:label " << quoted(txt)
                          << " ; <http://www.w3.org/1999/02/22-rdf-syntax-ns#value> " << decimal(v) << " ]";
                }
            }
        }
        ports << "\n\t]";
    }

    for (const auto& g : groups)
        t << "<" << kPluginUri << "#group_" << lower(g) << ">\n\ta pg:InputGroup ;\n\tlv2:symbol " << quoted(lower(g))
          << " ;\n\tlv2:name " << quoted(g) << " .\n\n";
    t << "<" << kPluginUri << ">\n\ta lv2:Plugin , lv2:InstrumentPlugin ;\n\tdoap:name " << quoted(desc->name)
      << " ;\n\trdfs:comment " << quoted(desc->description) << " ;\n\tlv2:minorVersion " << minor << " ;\n\tlv2:microVersion "
      << micro << " ;\n\tlv2:requiredFeature urid:map ;\n\tlv2:extensionData state:interface ;\n\tlv2:port [\n"
      << "\t\ta lv2:InputPort , atom:AtomPort ;\n\t\tatom:bufferType atom:Sequence ;\n\t\tatom:supports midi:MidiEvent ;\n"
         "\t\tlv2:designation lv2:control ;\n\t\tlv2:index " << kPortEvents
      << " ;\n\t\tlv2:symbol \"events\" ;\n\t\tlv2:name \"MIDI In\"\n\t]";
    const struct { unsigned idx; const char *sym, *name, *extra; } audio[] = {
        {kPortOutL, "out_l", "Main Out L", " ;\n\t\tlv2:designation pg:left"},
        {kPortOutR, "out_r", "Main Out R", " ;\n\t\tlv2:designation pg:right"},
        {kPortDi, "line_out", "Line Out (DI)", " ;\n\t\tlv2:portProperty lv2:connectionOptional"},
    };
    for (const auto& a : audio)
        t << " , [\n\t\ta lv2:OutputPort , lv2:AudioPort ;\n\t\tlv2:index " << a.idx << " ;\n\t\tlv2:symbol \"" << a.sym
          << "\" ;\n\t\tlv2:name " << quoted(a.name) << a.extra << "\n\t]";
    t << ports.str() << " .\n";

    plug->destroy(plug);
    clap_entry.deinit();
    const std::filesystem::path dir = argv[1];
    if (!writeFile(dir / "manifest.ttl", man.str()) || !writeFile(dir / "PhysicalGuitar.ttl", t.str())) {
        std::cerr << "cannot write the .ttl files into " << argv[1] << "\n";
        return 1;
    }
    std::cout << "LV2 metadata: " << n << " parameters, " << groups.size() << " groups\n";
    return 0;
}
