#include "quality.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>

#include <unistd.h>

#include "policy.hpp"

namespace terllm::gen {
namespace {

std::string FLAGS_PATH = "data/harvest/flags.json";
const std::set<std::string> WRAPPERS = {"sudo", "time", "nohup", "env", "command", "exec", "xargs", "nice"};

bool word_byte(char c) { return isalnum((unsigned char)c) || c == '_' || (unsigned char)c >= 0x80; }

bool env_assign(const std::string& t) {                                    // re.match(r"[A-Za-z_]\w*=", t)
    if (t.empty() || !(isalpha((unsigned char)t[0]) || t[0] == '_')) return false;
    size_t i = 1;
    while (i < t.size() && word_byte(t[i])) i++;
    return i < t.size() && t[i] == '=';
}

using FlagDb = std::map<std::string, std::set<std::string>>;
std::atomic<const FlagDb*> FLAG_DB{nullptr};
std::string FLAG_DB_PATH;
std::mutex FLAG_DB_MU;

const FlagDb& flag_db() {                                                         // lazy and thread-safe: build workers all call it
    const FlagDb* p = FLAG_DB.load(std::memory_order_acquire);
    if (p && FLAG_DB_PATH == FLAGS_PATH) return *p;
    std::lock_guard<std::mutex> l(FLAG_DB_MU);
    if (!(p = FLAG_DB.load()) || FLAG_DB_PATH != FLAGS_PATH) {
        auto* db = new FlagDb();                                                  // an old db is leaked on purpose: other threads may still read it
        std::ifstream f(FLAGS_PATH);
        if (f) {
            J j = J::parse(f);                                                    // not a temporary: items() only references it
            for (auto& [k, v] : j.items()) { auto& s = (*db)[k]; for (auto& x : v) s.insert(x.get<std::string>()); }
        }
        FLAG_DB_PATH = FLAGS_PATH;
        FLAG_DB.store(db, std::memory_order_release);
        p = db;
    }
    return *p;
}

}  // namespace

void set_flags_path(const std::string& p) { FLAGS_PATH = p; }

// shlex.split(s, comments=False, posix=True): whitespace_split, quotes ' and ", backslash escapes (inside "" only before " and \)
Strs shlex_split(const std::string& s) {
    Strs out;
    std::string token;
    bool quoted = false;
    char state = ' ', escapedstate = ' ';
    auto emit = [&] {
        if (!token.empty() || quoted) out.push_back(token);
        token.clear();
        quoted = false;
    };
    for (size_t i = 0; i <= s.size(); i++) {
        bool eof = i == s.size();
        char c = eof ? 0 : s[i];
        if (state == ' ') {
            if (eof) break;
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { emit(); continue; }
            if (c == '\\') { escapedstate = 'a'; state = '\\'; }
            else if (c == '\'' || c == '"') state = c;
            else { token += c; state = 'a'; }
        } else if (state == '\'' || state == '"') {
            quoted = true;
            if (eof) throw std::invalid_argument("No closing quotation");
            if (c == state) state = 'a';
            else if (c == '\\' && state == '"') { escapedstate = state; state = '\\'; }
            else token += c;
        } else if (state == '\\') {
            if (eof) throw std::invalid_argument("No escaped character");
            if ((escapedstate == '\'' || escapedstate == '"') && c != '"' && c != '\\') token += '\\';
            token += c;
            state = escapedstate;
        } else {                                                                 // 'a': inside a word
            if (eof) { emit(); break; }
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { state = ' '; emit(); continue; }
            if (c == '\'' || c == '"') state = c;
            else if (c == '\\') { escapedstate = 'a'; state = '\\'; }
            else token += c;
        }
    }
    return out;
}

std::string program_of(const std::string& cmd) {
    Strs toks;
    try { toks = shlex_split(cmd); } catch (const std::invalid_argument&) { toks = py::split_ws(cmd); }
    while (!toks.empty() && (WRAPPERS.count(toks[0]) || env_assign(toks[0]))) toks.erase(toks.begin());
    if (toks.empty() || toks[0] == "./") return "?";
    return py::split(toks[0], "/").back();
}

std::optional<Strs> unknown_flags(const std::string& cmd) {
    const auto& db = flag_db();
    Strs toks;
    try { toks = shlex_split(cmd); } catch (const std::invalid_argument&) { return std::nullopt; }
    while (!toks.empty() && (WRAPPERS.count(toks[0]) || env_assign(toks[0]))) toks.erase(toks.begin());
    if (toks.empty()) return std::nullopt;
    std::string key;
    const std::string& prog = toks[0];
    if (prog == "find" || prog == "ssh" || prog == "xargs" || prog == "tar") return std::nullopt;
    if ((prog == "git" || prog == "npm" || prog == "cargo") && toks.size() > 1) {
        for (size_t i = 1; i < toks.size(); i++) if (!py::starts(toks[i], "-")) { key = prog + " " + toks[i]; break; }
    } else if (prog == "pip" && py::has(toks, "install")) {
        key = "pip install";
    } else if (db.count(prog)) {
        key = prog;
    }
    auto it = db.find(key);
    if (key.empty() || it == db.end() || it->second.empty()) return std::nullopt;
    std::set<std::string> allowed = it->second;
    if (auto p = db.find(prog); p != db.end()) allowed.insert(p->second.begin(), p->second.end());
    if (prog == "git") if (auto g = db.find("git (any)"); g != db.end()) allowed.insert(g->second.begin(), g->second.end());
    for (const char* f : {"-h", "--help", "-q", "--quiet", "-v", "--verbose", "-y", "-D", "-S", "-E", "-g", "-f", "-u", "-b"}) allowed.insert(f);
    Strs bad;
    for (size_t k = 1; k < toks.size(); k++) {
        const std::string& t = toks[k];
        if (t == "--") break;
        if (py::starts(t, "--")) {
            std::string f = py::split(t, "=")[0];
            if (!allowed.count(f)) bad.push_back(f);
        } else if (t.size() > 1 && t[0] == '-') {                                   // re.fullmatch(r"-[A-Za-z]+\d*", t)
            size_t i = 1;
            while (i < t.size() && isalpha((unsigned char)t[i])) i++;
            size_t letters = i - 1;
            while (i < t.size() && isdigit((unsigned char)t[i])) i++;
            if (letters == 0 || i != t.size()) continue;
            for (size_t j = 1; j < t.size(); j++) {
                if (isdigit((unsigned char)t[j])) break;
                if (!allowed.count(std::string("-") + t[j])) bad.push_back(std::string("-") + t[j]);
            }
        }
    }
    return bad;
}

bool session_has_secret(const J& s) {
    auto chk = [](const J& j) { return j.is_string() && !j.get<std::string>().empty() && has_secret(j.get<std::string>()); };
    for (auto& l : s["setup"]) if (chk(l)) return true;
    if (s.contains("nl") && chk(s["nl"])) return true;
    for (auto& st : s["steps"]) {
        if (chk(st["cmd"]) || chk(st["stderr"]) || chk(st["stdout"])) return true;
        if (st.contains("nl") && chk(st["nl"])) return true;
    }
    return false;
}

Strs bash_n(const Strs& cmds, const std::string& root, int jobs, size_t chunk) {
    namespace fs = std::filesystem;
    std::vector<Strs> parts;
    for (size_t i = 0; i < cmds.size(); i += chunk) parts.emplace_back(cmds.begin() + i, cmds.begin() + std::min(cmds.size(), i + chunk));
    std::vector<Strs> results(parts.size());
    std::mutex mu;
    size_t next = 0, dirno = 0;
    auto worker = [&] {
        for (;;) {
            size_t k;
            std::string dir;
            { std::lock_guard<std::mutex> l(mu); if (next >= parts.size()) return; k = next++; dir = root + "/data/bashn_" + std::to_string(getpid()) + "_" + std::to_string(dirno++); }
            fs::create_directories(dir);
            { std::ofstream f(dir + "/cmds.txt"); for (auto& c : parts[k]) f << c << "\n"; }
            std::string script = "while IFS= read -r l; do bash -n -c \"$l\" >/dev/null 2>&1 || printf \"%s\\n\" \"$l\"; done </scratch/cmds.txt";
            std::string cmd = root + "/sandbox/sandbox.sh --scratch '" + dir + "' --timeout 600 -- bash -c '" + script + "'";
            FILE* p = popen(cmd.c_str(), "r");
            std::string out;
            char buf[4096];
            while (p && fgets(buf, sizeof buf, p)) out += buf;
            if (p) pclose(p);
            for (auto& l : py::split(out, "\n")) if (!l.empty()) results[k].push_back(l);
            fs::remove_all(dir);
        }
    };
    std::vector<std::thread> ts;
    for (int j = 0; j < jobs; j++) ts.emplace_back(worker);
    for (auto& t : ts) t.join();
    Strs bad;
    for (auto& r : results) bad.insert(bad.end(), r.begin(), r.end());
    return bad;
}

}  // namespace terllm::gen
