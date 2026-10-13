// The YAML subset of datagen/scenarios/*.yaml and probes.yaml: block mappings/sequences, flow {..} and [..], plain/'..'/".." scalars, # comments.
// Result is ordered_json (keys keep their file order, like a Python dict). Checked against PyYAML on every scenario file (cpp/tests/yaml_check.py).
#pragma once
#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "json.hpp"

namespace terllm {

class Yaml {
public:
    using J = nlohmann::ordered_json;
    static J parse(const std::string& text) { return Yaml(text).document(); }
    static J parse_file(const std::string& path) {
        std::ifstream f(path);
        if (!f) throw std::runtime_error("cannot read " + path);
        std::stringstream ss;
        ss << f.rdbuf();
        return parse(ss.str());
    }

private:
    struct Line { int indent; std::string text; };
    std::vector<Line> lines_;
    size_t i_ = 0;

    explicit Yaml(const std::string& text) {
        std::string cur;
        for (size_t a = 0; a <= text.size();) {
            size_t b = text.find('\n', a);
            if (b == std::string::npos) b = text.size();
            std::string raw = text.substr(a, b - a);
            a = b + 1;
            if (!raw.empty() && raw.back() == '\r') raw.pop_back();
            std::string t = strip_comment(raw);
            while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
            size_t ind = 0;
            while (ind < t.size() && t[ind] == ' ') ind++;
            if (ind == t.size()) continue;
            lines_.push_back({(int)ind, t.substr(ind)});
            if (b == text.size()) break;
        }
    }

    static std::string strip_comment(const std::string& s) {
        bool dq = false, sq = false;
        for (size_t k = 0; k < s.size(); k++) {
            char c = s[k];
            if (dq) { if (c == '\\') k++; else if (c == '"') dq = false; }
            else if (sq) { if (c == '\'') sq = false; }
            else if (c == '"' && (k == 0 || !word_char(s[k - 1]) || true)) dq = true;
            else if (c == '\'') sq = true;
            else if (c == '#' && (k == 0 || s[k - 1] == ' ' || s[k - 1] == '\t')) return s.substr(0, k);
        }
        return s;
    }
    static bool word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

    J document() {
        if (lines_.empty()) return J();
        J v = block(lines_[0].indent);
        if (i_ < lines_.size()) throw std::runtime_error("yaml: unexpected content: " + lines_[i_].text);
        return v;
    }

    static bool is_seq(const std::string& t) { return t == "-" || t.compare(0, 2, "- ") == 0; }

    J block(int indent) {
        return is_seq(lines_[i_].text) ? sequence(indent) : mapping(indent);
    }

    // position of the ':' that ends a mapping key (outside quotes and brackets), or npos
    static size_t key_end(const std::string& t) {
        bool dq = false, sq = false;
        int depth = 0;
        for (size_t k = 0; k < t.size(); k++) {
            char c = t[k];
            if (dq) { if (c == '\\') k++; else if (c == '"') dq = false; }
            else if (sq) { if (c == '\'') sq = false; }
            else if (c == '"') dq = true;
            else if (c == '\'' && k == 0) sq = true;
            else if (c == '{' || c == '[') depth++;
            else if (c == '}' || c == ']') depth--;
            else if (c == ':' && depth == 0 && (k + 1 == t.size() || t[k + 1] == ' ')) return k;
        }
        return std::string::npos;
    }

    J sequence(int indent) {
        J out = J::array();
        while (i_ < lines_.size() && lines_[i_].indent == indent && is_seq(lines_[i_].text)) {
            std::string rest = lines_[i_].text.size() > 2 ? lines_[i_].text.substr(2) : "";
            size_t lead = 0;
            while (lead < rest.size() && rest[lead] == ' ') lead++;
            rest = rest.substr(lead);
            if (rest.empty()) {
                i_++;
                out.push_back(i_ < lines_.size() && lines_[i_].indent > indent ? block(lines_[i_].indent) : J());
            } else if (key_end(rest) != std::string::npos && rest[0] != '{' && rest[0] != '[' && rest[0] != '"') {
                int inner = indent + 2 + (int)lead;                              // "- key: v": the mapping continues at the column of `key`
                lines_[i_] = {inner, rest};
                out.push_back(mapping(inner));
            } else {
                out.push_back(value_from_line(rest));
            }
        }
        return out;
    }

    J mapping(int indent) {
        J out = J::object();
        while (i_ < lines_.size() && lines_[i_].indent == indent && !is_seq(lines_[i_].text)) {
            const std::string t = lines_[i_].text;
            size_t ke = key_end(t);
            if (ke == std::string::npos) throw std::runtime_error("yaml: expected a mapping entry: " + t);
            std::string key = unquote_key(t.substr(0, ke));
            std::string rest = ke + 1 < t.size() ? t.substr(ke + 1) : "";
            size_t lead = 0;
            while (lead < rest.size() && rest[lead] == ' ') lead++;
            rest = rest.substr(lead);
            if (rest.empty()) {
                i_++;
                if (i_ < lines_.size() && lines_[i_].indent > indent) out[key] = block(lines_[i_].indent);
                else if (i_ < lines_.size() && lines_[i_].indent == indent && is_seq(lines_[i_].text)) out[key] = sequence(indent);
                else out[key] = J();
            } else {
                out[key] = value_from_line(rest);
            }
        }
        return out;
    }

    static std::string unquote_key(const std::string& k) {
        if (k.size() >= 2 && (k[0] == '"' || k[0] == '\'')) { size_t p = 0; return scalar_quoted(k, p); }
        return k;
    }

    // a value that starts on the current line; flow collections may continue on the following lines
    J value_from_line(std::string rest) {
        i_++;
        auto balance = [](const std::string& s) {
            int d = 0;
            bool dq = false, sq = false;
            for (size_t k = 0; k < s.size(); k++) {
                char c = s[k];
                if (dq) { if (c == '\\') k++; else if (c == '"') dq = false; }
                else if (sq) { if (c == '\'') sq = false; }
                else if (c == '"') dq = true;
                else if (c == '\'' && (k == 0 || s[k - 1] == ' ' || s[k - 1] == '[' || s[k - 1] == '{' || s[k - 1] == ',')) sq = true;
                else if (c == '{' || c == '[') d++;
                else if (c == '}' || c == ']') d--;
            }
            return d;
        };
        while (balance(rest) > 0 && i_ < lines_.size()) rest += " " + lines_[i_++].text;
        size_t p = 0;
        J v = flow_value(rest, p, false);
        skip_ws(rest, p);
        if (p < rest.size()) throw std::runtime_error("yaml: trailing content: " + rest.substr(p));
        return v;
    }

    static void skip_ws(const std::string& s, size_t& p) { while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) p++; }

    static std::string scalar_quoted(const std::string& s, size_t& p) {
        char q = s[p++];
        std::string out;
        while (p < s.size()) {
            char c = s[p];
            if (q == '\'') {
                if (c == '\'') { if (p + 1 < s.size() && s[p + 1] == '\'') { out += '\''; p += 2; continue; } p++; return out; }
                out += c; p++;
            } else {
                if (c == '"') { p++; return out; }
                if (c == '\\' && p + 1 < s.size()) {
                    char e = s[p + 1];
                    p += 2;
                    switch (e) {
                        case 'n': out += '\n'; break;
                        case 't': out += '\t'; break;
                        case 'r': out += '\r'; break;
                        case '0': out += '\0'; break;
                        case 'e': out += '\x1b'; break;
                        case '/': out += '/'; break;
                        case 'x': { out += utf8(std::stoul(s.substr(p, 2), nullptr, 16)); p += 2; break; }
                        case 'u': { out += utf8(std::stoul(s.substr(p, 4), nullptr, 16)); p += 4; break; }
                        case 'U': { out += utf8(std::stoul(s.substr(p, 8), nullptr, 16)); p += 8; break; }
                        default: out += e;                                         // \\ \" and the rest
                    }
                    continue;
                }
                out += c; p++;
            }
        }
        throw std::runtime_error("yaml: unterminated quoted scalar");
    }
    static std::string utf8(uint32_t c) {
        std::string o;
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
        else { o += (char)(0xF0 | (c >> 18)); o += (char)(0x80 | ((c >> 12) & 0x3F)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
        return o;
    }

    static J resolve(const std::string& s) {                                      // PyYAML's implicit resolver (YAML 1.1) for the cases that occur
        if (s.empty() || s == "~" || s == "null" || s == "Null" || s == "NULL") return J();
        static const char* T[] = {"true", "True", "TRUE", "yes", "Yes", "YES", "on", "On", "ON"};
        static const char* F[] = {"false", "False", "FALSE", "no", "No", "NO", "off", "Off", "OFF"};
        for (auto* t : T) if (s == t) return true;
        for (auto* f : F) if (s == f) return false;
        size_t k = (s[0] == '-' || s[0] == '+') ? 1 : 0;
        if (k < s.size() && std::all_of(s.begin() + k, s.end(), [](unsigned char c) { return isdigit(c); }) && !(s[k] == '0' && s.size() > k + 1)) return std::stoll(s);
        return s;
    }

    // value inside a flow collection or after a key; `in_flow`: plain scalars end at , } ]
    J flow_value(const std::string& s, size_t& p, bool in_flow) {
        skip_ws(s, p);
        if (p >= s.size()) return J();
        if (s[p] == '{') {
            p++;
            J out = J::object();
            for (;;) {
                skip_ws(s, p);
                if (p < s.size() && s[p] == '}') { p++; return out; }
                std::string key;
                if (s[p] == '"' || s[p] == '\'') key = scalar_quoted(s, p);
                else { size_t a = p; while (p < s.size() && s[p] != ':' && s[p] != ',' && s[p] != '}') p++; key = trim(s.substr(a, p - a)); }
                skip_ws(s, p);
                J v;
                if (p < s.size() && s[p] == ':') { p++; v = flow_value(s, p, true); }
                out[key] = v;
                skip_ws(s, p);
                if (p < s.size() && s[p] == ',') p++;
            }
        }
        if (s[p] == '[') {
            p++;
            J out = J::array();
            for (;;) {
                skip_ws(s, p);
                if (p < s.size() && s[p] == ']') { p++; return out; }
                out.push_back(flow_value(s, p, true));
                skip_ws(s, p);
                if (p < s.size() && s[p] == ',') p++;
                else if (p >= s.size()) throw std::runtime_error("yaml: unterminated [");
            }
        }
        if (s[p] == '"' || s[p] == '\'') return scalar_quoted(s, p);
        size_t a = p;
        while (p < s.size()) {
            if (in_flow && (s[p] == ',' || s[p] == '}' || s[p] == ']')) break;
            if (in_flow && s[p] == ':' && (p + 1 == s.size() || s[p + 1] == ' ')) break;
            p++;
        }
        return resolve(trim(s.substr(a, p - a)));
    }

    static std::string trim(const std::string& s) {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
        return s.substr(a, b - a);
    }
};

}  // namespace terllm
