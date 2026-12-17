#pragma once

// Minimal raw-DEFLATE decoder (RFC 1951) and ZIP central-directory reader, enough to open
// Guitar Pro 7/8 ".gp" files (a zip holding Content/score.gpif). Canonical-Huffman decoding
// in the style of zlib's "puff" reference decoder: small, bounds-checked, no dependencies.

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace pg::tab {

class Inflater {
public:
    // Decodes a raw deflate stream (no zlib/gzip header) into `out`.
    static void inflate(const uint8_t* in, size_t inLen, std::vector<uint8_t>& out, size_t sizeHint = 0) {
        Inflater z(in, inLen, out);
        if (sizeHint) out.reserve(sizeHint);
        int last = 0;
        do {
            last = z.bits(1);
            const int type = z.bits(2);
            if (type == 0) z.stored();
            else if (type == 1) z.fixed();
            else if (type == 2) z.dynamic();
            else throw std::runtime_error("inflate: invalid block type");
        } while (!last);
    }

private:
    static constexpr int kMaxBits = 15;
    struct Huffman {
        short count[kMaxBits + 1]{};
        short symbol[288]{};
    };

    Inflater(const uint8_t* in, size_t n, std::vector<uint8_t>& out) : in_(in), inLen_(n), out_(out) {}

    int bits(int need) {
        uint32_t val = bitBuf_;
        while (bitCnt_ < need) {
            if (inPos_ >= inLen_) throw std::runtime_error("inflate: unexpected end of data");
            val |= static_cast<uint32_t>(in_[inPos_++]) << bitCnt_;
            bitCnt_ += 8;
        }
        bitBuf_ = val >> need;
        bitCnt_ -= need;
        return static_cast<int>(val & ((1u << need) - 1u));
    }

    void stored() {
        bitBuf_ = 0;
        bitCnt_ = 0;
        if (inPos_ + 4 > inLen_) throw std::runtime_error("inflate: truncated stored block");
        const unsigned len = in_[inPos_] | (in_[inPos_ + 1] << 8);
        const unsigned nlen = in_[inPos_ + 2] | (in_[inPos_ + 3] << 8);
        inPos_ += 4;
        if (len != (~nlen & 0xFFFFu)) throw std::runtime_error("inflate: stored length mismatch");
        if (inPos_ + len > inLen_) throw std::runtime_error("inflate: truncated stored data");
        out_.insert(out_.end(), in_ + inPos_, in_ + inPos_ + len);
        inPos_ += len;
    }

    int decode(const Huffman& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            code |= bits(1);
            const int count = h.count[len];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        throw std::runtime_error("inflate: bad Huffman code");
    }

    static int construct(Huffman& h, const short* length, int n) {
        for (int len = 0; len <= kMaxBits; ++len) h.count[len] = 0;
        for (int s = 0; s < n; ++s) h.count[length[s]]++;
        if (h.count[0] == n) return 0;
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= h.count[len];
            if (left < 0) return left;
        }
        short offs[kMaxBits + 1];
        offs[1] = 0;
        for (int len = 1; len < kMaxBits; ++len) offs[len + 1] = static_cast<short>(offs[len] + h.count[len]);
        for (int s = 0; s < n; ++s)
            if (length[s] != 0) h.symbol[offs[length[s]]++] = static_cast<short>(s);
        return left;
    }

    void codes(const Huffman& lencode, const Huffman& distcode) {
        static constexpr short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                            35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                           3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr int dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                          193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
                                          6145, 8193, 12289, 16385, 24577};
        static constexpr short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                           7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int symbol = decode(lencode);
            if (symbol < 256) { out_.push_back(static_cast<uint8_t>(symbol)); continue; }
            if (symbol == 256) return;
            symbol -= 257;
            if (symbol >= 29) throw std::runtime_error("inflate: bad length symbol");
            const int len = lbase[symbol] + bits(lext[symbol]);
            symbol = decode(distcode);
            if (symbol >= 30) throw std::runtime_error("inflate: bad distance symbol");
            const size_t dist = static_cast<size_t>(dbase[symbol] + bits(dext[symbol]));
            if (dist > out_.size()) throw std::runtime_error("inflate: distance too far back");
            size_t from = out_.size() - dist;
            for (int i = 0; i < len; ++i) out_.push_back(out_[from++]);
        }
    }

    void fixed() {
        static Huffman lencode, distcode;
        static bool built = false;
        if (!built) {
            short lengths[288];
            int s = 0;
            for (; s < 144; ++s) lengths[s] = 8;
            for (; s < 256; ++s) lengths[s] = 9;
            for (; s < 280; ++s) lengths[s] = 7;
            for (; s < 288; ++s) lengths[s] = 8;
            construct(lencode, lengths, 288);
            for (s = 0; s < 30; ++s) lengths[s] = 5;
            construct(distcode, lengths, 30);
            built = true;
        }
        codes(lencode, distcode);
    }

    void dynamic() {
        static constexpr short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        short lengths[320]{};
        const int nlen = bits(5) + 257;
        const int ndist = bits(5) + 1;
        const int ncode = bits(4) + 4;
        if (nlen > 286 || ndist > 30) throw std::runtime_error("inflate: bad counts");
        int index = 0;
        for (; index < ncode; ++index) lengths[order[index]] = static_cast<short>(bits(3));
        for (; index < 19; ++index) lengths[order[index]] = 0;
        Huffman lencode, distcode;
        if (construct(lencode, lengths, 19) != 0) throw std::runtime_error("inflate: incomplete code-length code");
        index = 0;
        while (index < nlen + ndist) {
            int symbol = decode(lencode);
            if (symbol < 16) { lengths[index++] = static_cast<short>(symbol); continue; }
            short len = 0;
            if (symbol == 16) {
                if (index == 0) throw std::runtime_error("inflate: repeat with no first length");
                len = lengths[index - 1];
                symbol = 3 + bits(2);
            } else if (symbol == 17) {
                symbol = 3 + bits(3);
            } else {
                symbol = 11 + bits(7);
            }
            if (index + symbol > nlen + ndist) throw std::runtime_error("inflate: too many lengths");
            while (symbol--) lengths[index++] = len;
        }
        if (lengths[256] == 0) throw std::runtime_error("inflate: no end-of-block code");
        const int err = construct(lencode, lengths, nlen);
        if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) throw std::runtime_error("inflate: bad literal/length code");
        const int err2 = construct(distcode, lengths + nlen, ndist);
        if (err2 < 0 || (err2 > 0 && ndist - distcode.count[0] != 1)) throw std::runtime_error("inflate: bad distance code");
        codes(lencode, distcode);
    }

    const uint8_t* in_;
    size_t inLen_;
    size_t inPos_ = 0;
    uint32_t bitBuf_ = 0;
    int bitCnt_ = 0;
    std::vector<uint8_t>& out_;
};

// Extracts one entry from a ZIP archive held in memory. The entry is matched against `name`
// either as its full path or, failing that, by the final path component. Sizes and offsets
// come from the central directory (local headers may defer sizes to a data descriptor).
inline bool zipExtract(const std::vector<uint8_t>& zip, const std::string& name, std::vector<uint8_t>& out) {
    auto u16 = [&](size_t o) -> uint32_t {
        if (o + 2 > zip.size()) throw std::runtime_error("zip: truncated");
        return zip[o] | (zip[o + 1] << 8);
    };
    auto u32 = [&](size_t o) -> uint32_t {
        if (o + 4 > zip.size()) throw std::runtime_error("zip: truncated");
        return zip[o] | (zip[o + 1] << 8) | (zip[o + 2] << 16) | (static_cast<uint32_t>(zip[o + 3]) << 24);
    };
    if (zip.size() < 22) return false;
    // End of central directory: scan backwards over a possible archive comment
    size_t eocd = std::string::npos;
    const size_t minPos = (zip.size() > 22 + 65535) ? zip.size() - 22 - 65535 : 0;
    for (size_t p = zip.size() - 22 + 1; p-- > minPos;) {
        if (u32(p) == 0x06054b50u) { eocd = p; break; }
    }
    if (eocd == std::string::npos) throw std::runtime_error("zip: no end-of-central-directory record");
    const uint32_t entries = u16(eocd + 10);
    size_t p = u32(eocd + 16);
    struct Hit { uint32_t method, csize, usize, local; };
    bool found = false;
    Hit hit{};
    for (uint32_t i = 0; i < entries; ++i) {
        if (u32(p) != 0x02014b50u) throw std::runtime_error("zip: bad central directory entry");
        const uint32_t method = u16(p + 10), csize = u32(p + 20), usize = u32(p + 24);
        const uint32_t nlen = u16(p + 28), xlen = u16(p + 30), clen = u16(p + 32), local = u32(p + 42);
        if (p + 46 + nlen > zip.size()) throw std::runtime_error("zip: truncated name");
        const std::string entry(reinterpret_cast<const char*>(zip.data() + p + 46), nlen);
        const size_t slash = entry.find_last_of('/');
        const std::string base = (slash == std::string::npos) ? entry : entry.substr(slash + 1);
        if (entry == name) { hit = {method, csize, usize, local}; found = true; break; }
        if (!found && base == name) { hit = {method, csize, usize, local}; found = true; }
        p += 46 + nlen + xlen + clen;
    }
    if (!found) return false;
    if (u32(hit.local) != 0x04034b50u) throw std::runtime_error("zip: bad local header");
    const size_t data = hit.local + 30 + u16(hit.local + 26) + u16(hit.local + 28);
    if (data + hit.csize > zip.size()) throw std::runtime_error("zip: entry data out of range");
    out.clear();
    if (hit.method == 0) {
        out.assign(zip.begin() + data, zip.begin() + data + hit.csize);
    } else if (hit.method == 8) {
        Inflater::inflate(zip.data() + data, hit.csize, out, hit.usize);
    } else {
        throw std::runtime_error("zip: unsupported compression method " + std::to_string(hit.method));
    }
    return true;
}

} // namespace pg::tab
