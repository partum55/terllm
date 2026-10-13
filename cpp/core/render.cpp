#include "render.hpp"

#include <algorithm>
#include <cstdint>
#include <set>

namespace terllm {
namespace {

const char* NOCOMP = "\"'$*?`=|&;<>()\\{}[]!# \t";
const std::set<std::string> CMD_AFTER = {"|", "&&", "||", ";", "sudo", "time", "nohup", "env", "xargs"};
const std::set<std::string> DIRS_ONLY = {"cd", "pushd", "rmdir"};
const std::set<std::string> CORE_BINS = {
    "cd", "ls", "pwd", "mkdir", "touch", "rm", "rmdir", "mv", "cp", "cat", "echo", "printf", "head", "tail", "wc", "grep", "find", "chmod", "ln", "export", "source",
    "clear", "history", "which", "tar", "unzip", "zip", "gzip", "wget", "curl", "git", "python", "python3", "pip", "pip3", "node", "npm", "npx", "make", "cmake", "gcc",
    "g++", "cargo", "bash", "sh", "zsh", "less", "file", "stat", "date", "whoami", "env", "ps", "df", "du", "sudo", "apt", "docker", "docker-compose", "kubectl", "ssh",
    "kill", "top", "tee", "sort", "uniq", "diff", "sed", "awk", "xargs", "journalctl", "scp", "pnpm", "yarn", "vim", "nano", "pytest", "black", "ruff", "mypy"};

bool starts(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
bool ends(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
bool has_nocomp(const std::string& s) { return s.find_first_of(NOCOMP) != std::string::npos; }       // NOCOMP is ASCII: bytes are enough

// -- UTF-8 -> code points (invalid bytes count as one code point each)
std::vector<std::pair<size_t, uint32_t>> cps(const std::string& s) {         // (byte offset, code point)
    std::vector<std::pair<size_t, uint32_t>> out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + n > s.size()) n = 1;
        uint32_t cp = n == 1 ? c : c & (0xFF >> (n + 1));
        for (int k = 1; k < n; k++) cp = (cp << 6) | (s[i + k] & 0x3F);
        out.push_back({i, cp});
        i += n;
    }
    return out;
}

bool is_space(uint32_t c) {                                                   // str.isspace
    return (c >= 9 && c <= 13) || (c >= 0x1c && c <= 0x20) || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 ||
           c == 0x202F || c == 0x205F || c == 0x3000;
}

bool blank(const std::string& s) {                                            // not s.strip()
    for (auto& [_, c] : cps(s)) if (!is_space(c)) return false;
    return true;
}

std::string cp_prefix(const std::string& s, size_t n) {                       // s[:n]
    auto v = cps(s);
    return n >= v.size() ? s : s.substr(0, v[n].first);
}

std::vector<std::string> splitlines(const std::string& s) {
    std::vector<std::string> out;
    auto v = cps(s);
    size_t start = 0;                                                         // byte offset of the current line
    for (size_t k = 0; k < v.size(); k++) {
        uint32_t c = v[k].second;
        bool brk = c == '\n' || c == '\r' || c == 0x0b || c == 0x0c || (c >= 0x1c && c <= 0x1e) || c == 0x85 || c == 0x2028 || c == 0x2029;
        if (!brk) continue;
        out.push_back(s.substr(start, v[k].first - start));
        if (c == '\r' && k + 1 < v.size() && v[k + 1].second == '\n') k++;
        start = k + 1 < v.size() ? v[k + 1].first : s.size();
    }
    if (start < s.size()) out.push_back(s.substr(start));
    return out;
}

std::string clip(std::string s, size_t lines, size_t chars) {
    size_t a = s.find_first_not_of('\n'), b = s.find_last_not_of('\n');       // s.strip("\n")
    s = a == std::string::npos ? "" : s.substr(a, b - a + 1);
    auto ls = splitlines(s);
    std::string j;
    for (size_t i = 0; i < ls.size() && i < lines; i++) j += (i ? "\n" : "") + ls[i];
    return cp_prefix(j, chars);
}

std::vector<std::string> split_on(const std::string& s, char sep) {          // str.split(sep): empty fields are kept
    std::vector<std::string> out;
    size_t a = 0;
    for (size_t b; (b = s.find(sep, a)) != std::string::npos; a = b + 1) out.push_back(s.substr(a, b - a));
    out.push_back(s.substr(a));
    return out;
}

std::string rstrip(std::string s, char c) {
    while (!s.empty() && s.back() == c) s.pop_back();
    return s;
}

std::string join(const std::vector<std::string>& v, const std::string& sep, size_t n = std::string::npos) {
    std::string out;
    for (size_t i = 0; i < v.size() && i < n; i++) out += (i ? sep : "") + v[i];
    return out;
}

}  // namespace

size_t cp_len(const std::string& s) { return cps(s).size(); }

bool name_less(const std::string& a, const std::string& b) {
    auto key = [](const std::string& s) {
        std::string k = s;
        for (auto& c : k) if (c >= 'A' && c <= 'Z') c += 32;
        return k.substr(std::min(k.find_first_not_of('.'), k.size()));
    };
    std::string ka = key(a), kb = key(b);
    return ka != kb ? ka < kb : a < b;
}

std::string context(const std::vector<Step>& steps, size_t i, bool io) {
    const Step& st = steps[i];
    std::string ls = join(st.ls, " ", LS_MAX) + (st.ls.size() > (size_t)LS_MAX ? " …" : "");
    std::string git;
    if (st.git) git = st.git->branch + " -> " + (st.git->upstream.empty() ? "-" : st.git->upstream) + " | " + join(st.git->dirty, "; ", GIT_MAX);
    std::string env;
    for (auto& [k, v] : st.env) env += (env.empty() ? "" : " ") + k + "=" + v;
    std::vector<std::string> hist;
    for (size_t j = i > (size_t)HIST ? i - HIST : 0; j < i; j++) {
        const Step& h = steps[j];
        hist.push_back("$ " + h.cmd + (h.exit != 0 ? "  # exit " + std::to_string(h.exit) : ""));
    }
    const Step* prev = i ? &steps[i - 1] : nullptr;
    std::string tail;
    if (!io) {
    } else if (prev && prev->exit != 0 && prev->exit != 130 && !blank(prev->stderr_)) {
        tail = "<|err|>" + clip(prev->stderr_, 6, 320);
    } else if (prev && !blank(prev->stdout_) && cp_len(prev->stdout_) < 400) {
        tail = "<|out|>" + clip(prev->stdout_, 4, 200);
    }
    std::string nl = st.nl.empty() ? "" : "<|nl|>" + st.nl;
    return "<|cwd|>" + st.cwd + "<|ls|>" + ls + "<|git|>" + git + "<|env|>" + env + "\n<|hist|>" + join(hist, "\n") + tail + nl;
}

std::string prompt(const std::string& ctx, const std::string& typed, const std::vector<std::string>& cands, const std::vector<std::string>& fs) {
    return ctx + (cands.empty() ? "" : "<|cand|>" + join(cands, "\n")) + (fs.empty() ? "" : "<|fs|>" + join(fs, " ")) + "<|cmd|>" + typed;
}

std::vector<std::string> history_cands(const std::vector<std::string>& history, const std::string& typed) {
    std::vector<std::string> out;
    if (typed.empty()) return out;
    for (size_t k = history.size(); k-- > 0;) {
        const std::string& h = history[k];
        if (starts(h, typed) && h != typed && cp_len(h) <= (size_t)CAND_CHARS && std::find(out.begin(), out.end(), h) == out.end()) {
            out.push_back(h);
            if (out.size() == (size_t)MAX_CANDS) break;
        }
    }
    return out;
}

std::string normpath(const std::string& p) {
    int slashes = starts(p, "/") ? (starts(p, "//") && !starts(p, "///") ? 2 : 1) : 0;
    std::vector<std::string> comps;
    for (auto& c : split_on(p, '/')) {
        if (c.empty() || c == ".") continue;
        if (c != ".." || (!slashes && comps.empty()) || (!comps.empty() && comps.back() == "..")) comps.push_back(c);
        else if (!comps.empty()) comps.pop_back();
    }
    std::string r = std::string(slashes, '/') + join(comps, "/");
    return r.empty() ? "." : r;
}

std::string fs_key(const std::string& cwd, const std::string& d) {
    if (starts(d, "~") || starts(d, "/")) return normpath(d);
    return normpath(cwd + "/" + d);
}

std::vector<std::string> fs_cands(const std::string& typed, const std::string& cwd, const ListDir& listdir, const std::vector<std::string>& bins) {
    auto words = split_on(typed, ' ');
    const std::string& w = words.back();
    if (starts(w, "-") || has_nocomp(w)) return {};
    const std::string* prev = words.size() > 1 ? &words[words.size() - 2] : nullptr;
    bool cmdpos = !prev || CMD_AFTER.count(*prev);
    std::string base = w.substr(w.rfind('/') == std::string::npos ? 0 : w.rfind('/') + 1);
    std::string dirpart = w.substr(0, w.size() - base.size());
    std::vector<std::string> out;
    if (cmdpos && dirpart.empty()) {
        for (auto& b : bins) if (!w.empty() && starts(b, w) && b != w) out.push_back(b);
        std::stable_sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
            bool ca = !CORE_BINS.count(a), cb = !CORE_BINS.count(b);
            return ca != cb ? ca < cb : a < b;
        });
    } else {
        std::string d = rstrip(dirpart, '/');
        auto names = listdir(fs_key(cwd, !d.empty() ? d : !dirpart.empty() ? "/" : ".")).value_or(std::vector<std::string>{});
        bool only_dirs = prev && DIRS_ONLY.count(words[0]);
        for (auto& n : names) {
            std::string raw = rstrip(n, '*');
            if (!starts(raw, base) || (starts(raw, ".") && !starts(base, ".")) || has_nocomp(rstrip(raw, '/'))) continue;
            if ((only_dirs && !ends(n, "/")) || (cmdpos && !(ends(n, "/") || ends(n, "*")))) continue;
            if (dirpart + raw != w) out.push_back(dirpart + raw);
        }
    }
    if (out.size() > (size_t)FS_MATCHES) return {};
    if (out.size() > (size_t)FS_SHOW) out.resize(FS_SHOW);
    return out;
}

}  // namespace terllm
