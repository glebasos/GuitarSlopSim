#pragma once

#include <filesystem>
#include <string>

namespace pg {

// Paths travel through the project as UTF-8 std::string (presets, plugin state). Opening one with
// a plain std::string would read it in the ANSI code page and miss e.g. Cyrillic folder names.
inline std::filesystem::path pathFromUtf8(const std::string& s) {
    try {
        return std::filesystem::path(std::u8string(s.begin(), s.end()));
    } catch (const std::exception&) { // not UTF-8: take it as the system encoding
        return std::filesystem::path(s);
    }
}

} // namespace pg
