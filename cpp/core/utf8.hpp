// UTF-8 strings seen as Python `str`: code point counts, slices, whitespace and line splitting.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace terllm {

inline std::vector<std::pair<size_t, uint32_t>> cps(const std::string& s) {         // (byte offset, code point); invalid bytes count as one each
    std::vector<std::pair<size_t, uint32_t>> out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + n > s.size()) n = 1;
        uint32_t cp = n == 1 ? c : c & (0xFF >> (n + 1));
        for (size_t k = 1; k < n; k++) cp = (cp << 6) | (s[i + k] & 0x3F);
        out.push_back({i, cp});
        i += n;
    }
    return out;
}

inline bool is_space(uint32_t c) {                                                   // str.isspace
    return (c >= 9 && c <= 13) || (c >= 0x1c && c <= 0x20) || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 ||
           c == 0x202F || c == 0x205F || c == 0x3000;
}

inline bool is_ascii(const std::string& s) {
    for (unsigned char c : s) if (c >= 0x80) return false;
    return true;
}

inline size_t cp_len(const std::string& s) {                                          // len(str)
    if (is_ascii(s)) return s.size();
    size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

inline std::string cp_prefix(const std::string& s, size_t n) {                        // s[:n]
    if (n >= s.size()) return s;
    if (is_ascii(s)) return s.substr(0, n);
    auto v = cps(s);
    return n >= v.size() ? s : s.substr(0, v[n].first);
}

inline bool blank(const std::string& s) {                                             // not s.strip()
    for (auto& [_, c] : cps(s)) if (!is_space(c)) return false;
    return true;
}

// str.splitlines(keepends): \n \r \r\n \v \f \x1c-\x1e \x85     end a line.
inline std::vector<std::string> splitlines(const std::string& s, bool keepends = false) {
    std::vector<std::string> out;
    auto v = cps(s);
    size_t start = 0;
    for (size_t k = 0; k < v.size(); k++) {
        uint32_t c = v[k].second;
        bool brk = c == '\n' || c == '\r' || c == 0x0b || c == 0x0c || (c >= 0x1c && c <= 0x1e) || c == 0x85 || c == 0x2028 || c == 0x2029;
        if (!brk) continue;
        size_t line_end = v[k].first;
        if (c == '\r' && k + 1 < v.size() && v[k + 1].second == '\n') k++;
        size_t next = k + 1 < v.size() ? v[k + 1].first : s.size();
        out.push_back(s.substr(start, (keepends ? next : line_end) - start));
        start = next;
    }
    if (start < s.size()) out.push_back(s.substr(start));
    return out;
}

}  // namespace terllm
