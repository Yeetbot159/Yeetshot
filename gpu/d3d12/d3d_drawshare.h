// (longshot) The draws' pipelines as text, for players to share (docs/d3d12.md section 3.9): what play asked for on one console
// (d3d_drawstates.h) goes into a file, which players attach to a comment of a GitHub issue. What they sent comes back with the package, for
// Precompile to make before anything of it is seen. The launcher writes it (xbox/app/share_pipelines.h), scripts/d3d12_pipelines.py checks and merges it, and
// d3d_drawlist.cpp reads what that wrote. Hashes and state only, nothing of the game's. No Direct3D and no Windows here.
//
// A part is text that stands alone: a line "YSP1 <pipelines> <crc32 of the bytes>", the bytes in base64, a line "YSP1 end". The bytes:
//   1; three tables: what the lists say of a draw (98 words), what they do not (20), the vertex elements (their number, then 96);
//   the pipelines in the order given: the program's key (8 bytes), a place in each table, and the low 16 bits of the shaders' hash.
// Numbers are LEB128. A table's row is what changed since the row before it: how many words, then for each the words skipped and its value.
#pragma once

#include <map>

#include "d3d_drawstates.h"

namespace d3d {
namespace drawshare {

constexpr uint8_t kVersion = 1;
constexpr size_t kLine = 100;
constexpr size_t kElementRow = 1 + kDrawElements * kDrawElementWords;

/// All of a shared one's `code` that is kept: enough to tell one program's few variants apart
inline uint64_t tag_of(uint64_t code) { return code & 0xFFFF; }

inline uint32_t crc32(const std::string& s) {
    uint32_t c = ~0U;
    for (const char ch : s) {
        c ^= (uint8_t)ch;
        for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xEDB88320U : 0);
    }
    return ~c;
}

inline void put(std::string& out, uint64_t v) {
    for (; v >= 0x80; v >>= 7) out += (char)(uint8_t)(v | 0x80);
    out += (char)(uint8_t)v;
}
/// What is read, up to its end: ok goes false there, and at a number that does not fit
struct Reader {
    const std::string& s;
    size_t at = 0;
    bool ok = true;
    uint8_t byte() {
        if (at < s.size()) return (uint8_t)s[at++];
        ok = false;
        return 0;
    }
    uint32_t number() {
        uint64_t v = 0;
        for (int shift = 0; shift < 35; shift += 7) {
            const uint8_t b = byte();
            v |= (uint64_t)(b & 0x7F) << shift;
            if (!(b & 0x80)) {
                ok = ok && v <= UINT32_MAX;
                return ok ? (uint32_t)v : 0;
            }
        }
        ok = false;
        return 0;
    }
};

/// Rows of N words, each once
template <size_t N>
class Table {
public:
    using Row = std::array<uint32_t, N>;
    size_t place(const Row& r) {
        const auto [it, fresh] = at_.emplace(r, rows_.size());
        if (fresh) rows_.push_back(r);
        return it->second;
    }
    void write(std::string& out) const {
        put(out, rows_.size());
        Row last{};
        for (const Row& r : rows_) {
            size_t changed = 0;
            for (size_t i = 0; i < N; i++) changed += r[i] != last[i];
            put(out, changed);
            for (size_t i = 0, next = 0; i < N; i++)
                if (r[i] != last[i]) put(out, i - next), put(out, r[i]), next = i + 1;
            last = r;
        }
    }
    bool read(Reader& in, size_t most) {
        const uint32_t n = in.number();
        if (!in.ok || n > most) return false;
        Row r{};
        for (uint32_t k = 0; k < n; k++) {
            const uint32_t changed = in.number();
            if (changed > N) return false;
            for (uint32_t c = 0, i = 0; c < changed; c++, i++) {
                const uint32_t skipped = in.number();
                if (!in.ok || skipped >= N || (i += skipped) >= N) return false;
                r[i] = in.number();
            }
            if (!in.ok) return false;
            rows_.push_back(r);
        }
        return true;
    }
    const Row* row(uint32_t i) const { return i < rows_.size() ? &rows_[i] : nullptr; }

private:
    std::vector<Row> rows_;
    std::map<Row, size_t> at_;
};

inline std::array<uint32_t, kElementRow> element_row(const DrawState& s) {
    std::array<uint32_t, kElementRow> r{};
    r[0] = s.elements;
    std::copy(s.element.begin(), s.element.end(), r.begin() + 1);
    return r;
}

inline std::string bytes_of(const DrawState* s, size_t n) {
    Table<kDrawSeen> seen;
    Table<kDrawHidden> hidden;
    Table<kElementRow> elements;
    std::string list, out(1, (char)kVersion);
    for (size_t i = 0; i < n; i++) {
        for (int b = 0; b < 64; b += 8) list += (char)(uint8_t)(s[i].program >> b);
        put(list, seen.place(s[i].seen)), put(list, hidden.place(s[i].hidden)), put(list, elements.place(element_row(s[i])));
        list += (char)(uint8_t)s[i].code, list += (char)(uint8_t)(s[i].code >> 8);
    }
    seen.write(out), hidden.write(out), elements.write(out);
    put(out, n);
    return out + list;
}

/// bytes_of's `most` at most added to out. false: not whole, and none is added
inline bool bytes_read(const std::string& bytes, size_t most, std::vector<DrawState>& out) {
    Reader in{bytes};
    Table<kDrawSeen> seen;
    Table<kDrawHidden> hidden;
    Table<kElementRow> elements;
    if (in.byte() != kVersion || !seen.read(in, most) || !hidden.read(in, most) || !elements.read(in, most)) return false;
    const uint32_t n = in.number();
    if (!in.ok || n > most) return false;
    std::vector<DrawState> all;
    all.reserve(n);
    for (uint32_t i = 0; i < n; i++) {
        DrawState s;
        for (int b = 0; b < 64; b += 8) s.program |= (uint64_t)in.byte() << b;
        const auto* const a = seen.row(in.number());
        const auto* const h = hidden.row(in.number());
        const auto* const e = elements.row(in.number());
        s.code = in.byte(), s.code |= (uint64_t)in.byte() << 8;
        if (!in.ok || !a || !h || !e || (*e)[0] > kDrawElements) return false;
        s.seen = *a, s.hidden = *h, s.elements = (*e)[0];
        std::copy(e->begin() + 1, e->end(), s.element.begin());
        all.push_back(s);
    }
    if (in.at != bytes.size()) return false;
    out.insert(out.end(), all.begin(), all.end());
    return true;
}

constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
inline std::string base64(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i += 3) {
        uint32_t v = 0;
        for (size_t k = 0; k < 3; k++) v = v << 8 | (i + k < s.size() ? (uint8_t)s[i + k] : 0);
        for (size_t k = 0; k < 4; k++) out += i + k > s.size() ? '=' : kDigits[v >> (18 - 6 * k) & 63];
    }
    return out;
}
inline std::string unbase64(const std::string& s) {   // (what is no digit is passed over: the check says whether that did harm)
    int8_t digit[256];
    std::memset(digit, -1, sizeof digit);
    for (int i = 0; i < 64; i++) digit[(uint8_t)kDigits[i]] = (int8_t)i;
    std::string out;
    uint32_t v = 0;
    int bits = 0;
    for (const char c : s) {
        if (digit[(uint8_t)c] < 0) continue;
        v = v << 6 | (uint32_t)digit[(uint8_t)c], bits += 6;
        if (bits >= 8) bits -= 8, out += (char)(uint8_t)(v >> bits);
    }
    return out;
}

inline std::string part(const DrawState* s, size_t n) {
    const std::string bytes = bytes_of(s, n), digits = base64(bytes);
    char crc[16];
    snprintf(crc, sizeof crc, "%08x", (unsigned)crc32(bytes));
    std::string out = "YSP1 " + std::to_string(n) + " " + crc + "\n";
    for (size_t i = 0; i < digits.size(); i += kLine) out += digits.substr(i, kLine) + "\n";
    return out + "YSP1 end\n";
}

/// Every whole part in text, whatever is around them, `most` pipelines at most. The parts that are damaged are counted in bad
inline std::vector<DrawState> read_parts(const std::string& text, size_t most, size_t* bad = nullptr) {
    std::vector<DrawState> all;
    size_t wrong = 0;
    for (size_t at = 0; (at = text.find("YSP1 ", at)) != std::string::npos;) {
        unsigned n = 0, crc = 0;
        int used = 0;
        const size_t line = text.find('\n', at), end = text.find("YSP1 end", at);
        const std::string head = text.substr(at, (std::min<size_t>)(line == std::string::npos ? 0 : line - at, 64));
        at += 5;
        if (sscanf(head.c_str(), "YSP1 %u %x%n", &n, &crc, &used) != 2 || line == std::string::npos) continue;   // (an end, or a word about it)
        if (end == std::string::npos || end < line) {
            wrong++;
            continue;
        }
        const std::string bytes = unbase64(text.substr(line + 1, end - line - 1));
        const size_t before = all.size();
        if (crc32(bytes) != crc || !bytes_read(bytes, most - (std::min)(most, all.size()), all) || all.size() - before != n) all.resize(before), wrong++;
        else at = end + 8;
    }
    if (bad) *bad = wrong;
    return all;
}

/// The same draw, whatever its shaders were translated as
inline uint64_t name_of(const DrawState& s) {
    DrawState n = s;
    n.code = 0, n.pad = 0;
    return draw_hash(&n, sizeof n);
}

/// What longshot_d3d12_draws.bin holds (DrawStates), read from its bytes
inline std::vector<DrawState> noted(const std::string& file) {
    std::vector<DrawState> all;
    uint32_t head[4];
    if (file.size() < sizeof head) return all;
    std::memcpy(head, file.data(), sizeof head);
    if (head[0] != DrawStates::kMagic || head[1] != DrawStates::kFormat || head[2] != sizeof(DrawState)) return all;
    for (size_t at = sizeof head; at + sizeof(DrawState) <= file.size() && all.size() < DrawStates::kMost; at += sizeof(DrawState)) {
        DrawState s;
        std::memcpy(&s, file.data() + at, sizeof s);
        if (s.elements > kDrawElements) break;
        all.push_back(s);
    }
    return all;
}

}  // namespace drawshare
}  // namespace d3d
