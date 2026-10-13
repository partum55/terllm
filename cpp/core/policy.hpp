// runtime/policy.py + the secret filter of datagen/quality.py + the history-file rules of runtime/hist_baseline.py.
#pragma once
#include <algorithm>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "render.hpp"

namespace terllm {

using Tok = std::pair<std::string, double>;                  // (token text, probability)

// The longest prefix of the completion whose tokens are all confident, cut at a word boundary.
inline std::string confident_prefix(const std::vector<Tok>& toks, double thr) {
    std::string text;
    for (auto& [t, p] : toks) {
        if (p < thr) {
            if (!text.empty() && text.back() != ' ' && (t.empty() || t[0] != ' ')) text.resize(text.rfind(' ') == std::string::npos ? 0 : text.rfind(' ') + 1);
            return text;
        }
        text += t;
    }
    return text;
}

inline std::string trim_partial_utf8(std::string s) {        // a token cut may end inside a multi-byte character
    size_t n = s.size(), k = n;
    while (k > 0 && n - k < 4 && ((unsigned char)s[k - 1] & 0xC0) == 0x80) k--;
    if (k > 0) {
        unsigned char lead = s[k - 1];
        size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        if (need > n - (k - 1)) s.resize(k - 1);
    }
    return s;
}

inline bool has_secret(const std::string& text) {           // quality.SECRET_RES (the last four are case-insensitive)
    static const std::vector<std::regex> res = [] {
        std::vector<std::regex> r;
        for (const char* p : {R"(AKIA[0-9A-Z]{16})", R"(gh[pousr]_[A-Za-z0-9]{30,})", R"(github_pat_[A-Za-z0-9_]{20,})", R"(sk-[A-Za-z0-9]{20,})",
                              R"(xox[baprs]-[A-Za-z0-9-]{10,})", R"(-----BEGIN [A-Z ]*PRIVATE KEY-----)"})
            r.emplace_back(p);
        for (const char* p : {R"(://[^/\s:@]+:[^/\s@]+@)",
                              R"(\b(password|passwd|secret|api[_-]?key|access[_-]?token|auth[_-]?token)\b\s*[=:]\s*[^\s"']{4,})",
                              R"(\bAuthorization:\s*(Bearer|Basic)\s+\S+)", R"(\beyJ[A-Za-z0-9_-]{15,}\.[A-Za-z0-9_-]{10,}\.)"})
            r.emplace_back(p, std::regex::icase);
        return r;
    }();
    return std::any_of(res.begin(), res.end(), [&](const std::regex& r) { return std::regex_search(text, r); });
}

// hist_baseline.load: zsh extended-history prefix, backslash continuations, single-line commands under 200 characters.
inline std::vector<std::string> parse_history(const std::string& file) {
    static const std::regex zsh_ts(R"(^: \d+:\d+;)"), bash_ts(R"(^#\d{9,}$)");
    std::vector<std::string> out;
    std::string cur;
    size_t a = 0;
    for (bool last = false; !last;) {
        size_t b = file.find('\n', a);
        last = b == std::string::npos;
        std::string line = file.substr(a, last ? std::string::npos : b - a);
        a = last ? a : b + 1;
        if (cur.empty()) {
            line = std::regex_replace(line, zsh_ts, "", std::regex_constants::format_first_only);
            if (std::regex_match(line, bash_ts)) continue;      // bash HISTTIMEFORMAT marker lines
        }
        cur = cur.empty() ? line : cur + "\n" + line;
        if (!cur.empty() && cur.back() == '\\') continue;
        if (cur.find_first_not_of(" \t\r\f\v") != std::string::npos && cur.find('\n') == std::string::npos && cp_len(cur) < 200) out.push_back(cur);
        cur.clear();
    }
    return out;
}

}  // namespace terllm
