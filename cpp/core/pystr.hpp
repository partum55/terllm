// Python-compatible string, posixpath, fnmatch, repr() and json.dumps() behaviour for the simulator and the generator.
#pragma once
#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#include "json.hpp"
#include "render.hpp"
#include "utf8.hpp"

namespace terllm::py {

using Strs = std::vector<std::string>;

inline bool starts(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
inline bool ends(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
inline bool has(const std::string& s, const std::string& sub) { return s.find(sub) != std::string::npos; }
inline bool has(const Strs& v, const std::string& x) { return std::find(v.begin(), v.end(), x) != v.end(); }

inline Strs split(const std::string& s, const std::string& sep) {                      // str.split(sep), sep non-empty: empty fields are kept
    Strs out;
    size_t a = 0;
    for (size_t b; (b = s.find(sep, a)) != std::string::npos; a = b + sep.size()) out.push_back(s.substr(a, b - a));
    out.push_back(s.substr(a));
    return out;
}

inline Strs split_ws(const std::string& s) {                                          // str.split()
    Strs out;
    std::string cur;
    bool in = false;
    auto v = cps(s);
    for (size_t k = 0; k < v.size(); k++) {
        size_t end = k + 1 < v.size() ? v[k + 1].first : s.size();
        if (is_space(v[k].second)) {
            if (in) out.push_back(cur), cur.clear(), in = false;
        } else {
            cur += s.substr(v[k].first, end - v[k].first), in = true;
        }
    }
    if (in) out.push_back(cur);
    return out;
}

inline std::string lstrip(const std::string& s, const std::string& chars) {
    size_t a = s.find_first_not_of(chars);
    return a == std::string::npos ? "" : s.substr(a);
}
inline std::string rstrip(const std::string& s, const std::string& chars) {
    size_t b = s.find_last_not_of(chars);
    return b == std::string::npos ? "" : s.substr(0, b + 1);
}
inline std::string strip(const std::string& s, const std::string& chars) { return lstrip(rstrip(s, chars), chars); }
inline std::string strip_ws(const std::string& s) {                                    // str.strip()
    auto v = cps(s);
    size_t a = 0, b = v.size();
    while (a < b && is_space(v[a].second)) a++;
    while (b > a && is_space(v[b - 1].second)) b--;
    if (a == b) return "";
    return s.substr(v[a].first, (b < v.size() ? v[b].first : s.size()) - v[a].first);
}

inline std::string join(const Strs& v, const std::string& sep = "") {
    std::string out;
    for (size_t i = 0; i < v.size(); i++) out += (i ? sep : "") + v[i];
    return out;
}

inline std::string replace(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    std::string out;
    size_t a = 0;
    for (size_t b; (b = s.find(from, a)) != std::string::npos; a = b + from.size()) out += s.substr(a, b - a) + to;
    return out + s.substr(a);
}

inline std::string lower(std::string s) {                                              // ponytail: ASCII-only lower()
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 32;
    return s;
}

inline bool isdigit(const std::string& s) {                                            // ASCII digits only, non-empty
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
}

inline long to_int(const std::string& str, int base = 10) {                            // int(str[, base]): ValueError -> exception
    std::string s = strip_ws(str);
    size_t i = 0;
    bool neg = false;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) neg = s[i++] == '-';
    if (i >= s.size()) throw std::invalid_argument("int(" + str + ")");
    long v = 0;
    bool prev_us = true;
    for (; i < s.size(); i++) {
        if (s[i] == '_' && !prev_us) { prev_us = true; continue; }
        int d = s[i] >= '0' && s[i] <= '9' ? s[i] - '0' : s[i] >= 'a' && s[i] <= 'z' ? s[i] - 'a' + 10 : s[i] >= 'A' && s[i] <= 'Z' ? s[i] - 'A' + 10 : 99;
        if (d >= base) throw std::invalid_argument("int(" + str + ")");
        v = v * base + d;
        prev_us = false;
    }
    if (prev_us) throw std::invalid_argument("int(" + str + ")");
    return neg ? -v : v;
}

// -- posixpath
inline std::pair<std::string, std::string> psplit(const std::string& p) {
    size_t i = p.rfind('/');
    i = i == std::string::npos ? 0 : i + 1;
    std::string head = p.substr(0, i), tail = p.substr(i);
    if (!head.empty() && head.find_first_not_of('/') != std::string::npos) head = rstrip(head, "/");
    return {head, tail};
}
inline std::string dirname(const std::string& p) { return psplit(p).first; }
inline std::string basename(const std::string& p) { return psplit(p).second; }
inline std::string pjoin(const std::string& a, const std::string& b) {
    if (starts(b, "/")) return b;
    if (a.empty() || ends(a, "/")) return a + b;
    return a + "/" + b;
}
inline std::string normpath(const std::string& p) { return terllm::normpath(p); }

// -- fnmatch.fnmatchcase (POSIX: no case folding)
inline bool fnmatch_here(const std::string& n, size_t ni, const std::string& p, size_t pi) {
    while (pi < p.size()) {
        char c = p[pi];
        if (c == '*') {
            while (pi < p.size() && p[pi] == '*') pi++;
            if (pi == p.size()) return true;
            for (size_t k = ni; k <= n.size(); k++) if (fnmatch_here(n, k, p, pi)) return true;
            return false;
        }
        if (ni >= n.size()) return false;
        if (c == '?') { ni++; pi++; continue; }
        if (c == '[') {
            size_t j = pi + 1;
            if (j < p.size() && p[j] == '!') j++;
            if (j < p.size() && p[j] == ']') j++;
            while (j < p.size() && p[j] != ']') j++;
            if (j >= p.size()) {                                                       // no closing bracket: a literal '['
                if (n[ni] != '[') return false;
                ni++; pi++; continue;
            }
            size_t k = pi + 1;
            bool neg = p[k] == '!';
            if (neg) k++;
            bool hit = false;
            for (size_t first = k; k < j; k++) {
                if (k + 2 < j && p[k + 1] == '-') { if ((unsigned char)n[ni] >= (unsigned char)p[k] && (unsigned char)n[ni] <= (unsigned char)p[k + 2]) hit = true; k += 2; }
                else if (p[k] == n[ni]) hit = true;
                (void)first;
            }
            if (hit == neg) return false;
            ni++; pi = j + 1; continue;
        }
        if (c != n[ni]) return false;
        ni++; pi++;
    }
    return ni == n.size();
}
inline bool fnmatchcase(const std::string& name, const std::string& pat) { return fnmatch_here(name, 0, pat, 0); }

// -- repr(str)
inline bool py_printable(uint32_t c) {                                                  // str.isprintable() for the code points that matter here
    if (c < 0x20 || c == 0x7f) return false;
    if (c < 0x7f) return true;
    if (c <= 0xa0 || c == 0xad) return false;                                           // C1 controls, NBSP, soft hyphen
    if (c == 0x1680 || (c >= 0x2000 && c <= 0x200f) || (c >= 0x2028 && c <= 0x202f) || (c >= 0x205f && c <= 0x206f) || c == 0x3000 || c == 0xfeff) return false;
    if ((c >= 0x600 && c <= 0x605) || c == 0x61c || c == 0x6dd || c == 0x70f || c == 0x180e || (c >= 0xd800 && c <= 0xf8ff) || (c >= 0xfff9 && c <= 0xfffb)) return false;
    if (c == 0xe0001 || (c >= 0xe0020 && c <= 0xe007f) || c >= 0xf0000) return false;
    return true;
}
inline std::string repr(const std::string& s) {
    char q = has(s, "'") && !has(s, "\"") ? '"' : '\'';
    std::string out(1, q);
    auto v = cps(s);
    for (size_t k = 0; k < v.size(); k++) {
        uint32_t c = v[k].second;
        size_t end = k + 1 < v.size() ? v[k + 1].first : s.size();
        char b[16];
        if (c == (uint32_t)(unsigned char)q || c == '\\') { out += '\\'; out += (char)c; }
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (!py_printable(c)) {
            if (c < 0x100) snprintf(b, sizeof b, "\\x%02x", c);
            else if (c < 0x10000) snprintf(b, sizeof b, "\\u%04x", c);
            else snprintf(b, sizeof b, "\\U%08x", c);
            out += b;
        } else out += s.substr(v[k].first, end - v[k].first);
    }
    return out + q;
}
inline std::string repr(const Strs& v) {                                              // repr(list of str)
    std::string out = "[";
    for (size_t i = 0; i < v.size(); i++) out += (i ? ", " : "") + repr(v[i]);
    return out + "]";
}

// -- json.dumps(obj[, indent]) with Python's separators and ensure_ascii=True
inline void dump_str(const std::string& s, std::string& out, bool ascii = true) {
    out += '"';
    for (auto& [off, c] : cps(s)) {
        char b[16];
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c == '\b') out += "\\b";
        else if (c == '\f') out += "\\f";
        else if (c < 0x20 || (ascii && c == 0x7f)) { snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else if (c < 0x80) out += (char)c;
        else if (!ascii) out += s.substr(off, c < 0x800 ? 2 : c < 0x10000 ? 3 : 4);
        else if (c < 0x10000) { snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else { c -= 0x10000; snprintf(b, sizeof b, "\\u%04x\\u%04x", 0xd800 + (c >> 10), 0xdc00 + (c & 0x3ff)); out += b; }
    }
    out += '"';
}
inline void dump_val(const nlohmann::ordered_json& j, int indent, int level, std::string& out, bool ascii = true) {
    using J = nlohmann::ordered_json;
    auto nl = [&](int lv) { if (indent >= 0) out += "\n" + std::string(indent * lv, ' '); };
    if (j.is_object()) {
        if (j.empty()) { out += "{}"; return; }
        out += '{';
        bool first = true;
        for (auto& [k, v] : j.items()) {
            if (!first) out += indent >= 0 ? "," : ", ";
            first = false;
            nl(level + 1);
            dump_str(k, out, ascii);
            out += ": ";
            dump_val(v, indent, level + 1, out, ascii);
        }
        nl(level);
        out += '}';
    } else if (j.is_array()) {
        if (j.empty()) { out += "[]"; return; }
        out += '[';
        for (size_t i = 0; i < j.size(); i++) {
            if (i) out += indent >= 0 ? "," : ", ";
            nl(level + 1);
            dump_val(j[i], indent, level + 1, out, ascii);
        }
        nl(level);
        out += ']';
    } else if (j.is_string()) dump_str(j.get<std::string>(), out, ascii);
    else if (j.is_boolean()) out += j.get<bool>() ? "true" : "false";
    else if (j.is_null()) out += "null";
    else out += j.dump();
}
inline std::string json_dumps(const nlohmann::ordered_json& j, int indent = -1, bool ascii = true) {
    std::string out;
    dump_val(j, indent, 0, out, ascii);
    return out;
}

}  // namespace terllm::py
