#pragma once

// Tiny non-validating XML DOM parser for Guitar Pro's score.gpif: elements, attributes,
// text, CDATA, comments, processing instructions and the five predefined + numeric entities.

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pg::tab {

struct XmlNode {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::string text; // concatenated character data directly inside this element
    std::vector<XmlNode> children;

    const XmlNode* child(std::string_view n) const {
        for (const auto& c : children) if (c.name == n) return &c;
        return nullptr;
    }
    // Path lookup: child("A/B/C")
    const XmlNode* path(std::string_view p) const {
        const XmlNode* cur = this;
        while (cur && !p.empty()) {
            const size_t slash = p.find('/');
            cur = cur->child(p.substr(0, slash));
            p = (slash == std::string_view::npos) ? std::string_view{} : p.substr(slash + 1);
        }
        return cur;
    }
    std::string attr(std::string_view n, std::string_view def = {}) const {
        for (const auto& a : attrs) if (a.first == n) return a.second;
        return std::string(def);
    }
    std::string childText(std::string_view p, std::string_view def = {}) const {
        const XmlNode* c = path(p);
        return c ? c->text : std::string(def);
    }
};

class XmlParser {
public:
    static XmlNode parse(std::string_view src) {
        XmlParser p(src);
        p.skipMisc();
        if (p.pos_ >= p.s_.size() || p.s_[p.pos_] != '<') throw std::runtime_error("xml: no root element");
        XmlNode root;
        p.element(root, 0);
        return root;
    }

private:
    explicit XmlParser(std::string_view s) : s_(s) {
        if (s_.size() >= 3 && static_cast<uint8_t>(s_[0]) == 0xEF && static_cast<uint8_t>(s_[1]) == 0xBB &&
            static_cast<uint8_t>(s_[2]) == 0xBF)
            pos_ = 3; // UTF-8 BOM
    }

    bool startsWith(std::string_view t) const { return s_.compare(pos_, t.size(), t) == 0; }

    void skipTo(std::string_view end) {
        const size_t e = s_.find(end, pos_);
        if (e == std::string_view::npos) throw std::runtime_error("xml: unterminated construct");
        pos_ = e + end.size();
    }

    void skipWs() { while (pos_ < s_.size() && isSpace(s_[pos_])) ++pos_; }
    static bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

    // Prolog / trailing whitespace, comments, PIs, DOCTYPE
    void skipMisc() {
        for (;;) {
            skipWs();
            if (startsWith("<?")) skipTo("?>");
            else if (startsWith("<!--")) skipTo("-->");
            else if (startsWith("<!DOCTYPE") || startsWith("<!doctype")) skipTo(">");
            else return;
        }
    }

    std::string readName() {
        const size_t b = pos_;
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (isSpace(c) || c == '>' || c == '/' || c == '=') break;
            ++pos_;
        }
        if (b == pos_) throw std::runtime_error("xml: expected a name");
        return std::string(s_.substr(b, pos_ - b));
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) out += static_cast<char>(cp);
        else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    static void decodeInto(std::string& out, std::string_view raw) {
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] != '&') { out += raw[i]; continue; }
            const size_t semi = raw.find(';', i);
            if (semi == std::string_view::npos || semi - i > 12) { out += raw[i]; continue; }
            const std::string_view ent = raw.substr(i + 1, semi - i - 1);
            if (ent == "amp") out += '&';
            else if (ent == "lt") out += '<';
            else if (ent == "gt") out += '>';
            else if (ent == "quot") out += '"';
            else if (ent == "apos") out += '\'';
            else if (!ent.empty() && ent[0] == '#') {
                uint32_t cp = 0;
                const bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
                for (size_t k = hex ? 2 : 1; k < ent.size(); ++k) {
                    const char c = ent[k];
                    const int d = (c >= '0' && c <= '9') ? c - '0'
                                : (hex && c >= 'a' && c <= 'f') ? c - 'a' + 10
                                : (hex && c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
                    if (d < 0) break;
                    cp = cp * (hex ? 16 : 10) + static_cast<uint32_t>(d);
                }
                appendUtf8(out, cp);
            } else {
                out.append(raw.substr(i, semi - i + 1));
            }
            i = semi;
        }
    }

    void element(XmlNode& node, int depth) {
        if (depth > 256) throw std::runtime_error("xml: nesting too deep");
        ++pos_; // '<'
        node.name = readName();
        for (;;) {
            skipWs();
            if (pos_ >= s_.size()) throw std::runtime_error("xml: unterminated start tag");
            if (s_[pos_] == '/') {
                if (pos_ + 1 >= s_.size() || s_[pos_ + 1] != '>') throw std::runtime_error("xml: bad empty tag");
                pos_ += 2;
                return;
            }
            if (s_[pos_] == '>') { ++pos_; break; }
            std::string an = readName();
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != '=') throw std::runtime_error("xml: expected '='");
            ++pos_;
            skipWs();
            if (pos_ >= s_.size() || (s_[pos_] != '"' && s_[pos_] != '\'')) throw std::runtime_error("xml: expected quote");
            const char q = s_[pos_++];
            const size_t e = s_.find(q, pos_);
            if (e == std::string_view::npos) throw std::runtime_error("xml: unterminated attribute");
            std::string av;
            decodeInto(av, s_.substr(pos_, e - pos_));
            pos_ = e + 1;
            node.attrs.emplace_back(std::move(an), std::move(av));
        }
        // content
        for (;;) {
            if (pos_ >= s_.size()) throw std::runtime_error("xml: unterminated element <" + node.name + ">");
            if (s_[pos_] != '<') {
                const size_t e = s_.find('<', pos_);
                const size_t end = (e == std::string_view::npos) ? s_.size() : e;
                decodeInto(node.text, s_.substr(pos_, end - pos_));
                pos_ = end;
                continue;
            }
            if (startsWith("<![CDATA[")) {
                const size_t b = pos_ + 9;
                const size_t e = s_.find("]]>", b);
                if (e == std::string_view::npos) throw std::runtime_error("xml: unterminated CDATA");
                node.text.append(s_.substr(b, e - b));
                pos_ = e + 3;
            } else if (startsWith("<!--")) {
                skipTo("-->");
            } else if (startsWith("<?")) {
                skipTo("?>");
            } else if (startsWith("</")) {
                pos_ += 2;
                const std::string closeName = readName();
                if (closeName != node.name) throw std::runtime_error("xml: mismatched </" + closeName + "> for <" + node.name + ">");
                skipWs();
                if (pos_ >= s_.size() || s_[pos_] != '>') throw std::runtime_error("xml: bad end tag");
                ++pos_;
                trim(node.text);
                return;
            } else {
                node.children.emplace_back();
                element(node.children.back(), depth + 1);
            }
        }
    }

    static void trim(std::string& t) {
        size_t b = 0, e = t.size();
        while (b < e && isSpace(t[b])) ++b;
        while (e > b && isSpace(t[e - 1])) --e;
        if (b != 0 || e != t.size()) t = t.substr(b, e - b);
    }

    std::string_view s_;
    size_t pos_ = 0;
};

} // namespace pg::tab
