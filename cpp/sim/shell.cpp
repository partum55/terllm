// shell.py: tokenizer, list/pipeline execution and the command set of the simulated shell.
#include <algorithm>
#include <functional>
#include <regex>

#include "sim.hpp"

namespace terllm::sim {
using nlohmann::ordered_json;
using py::has;
using py::starts;

namespace {

const std::set<std::string> PRESENT = {
    "cd", "ls", "pwd", "mkdir", "touch", "rm", "rmdir", "mv", "cp", "cat", "echo", "printf", "head", "tail", "wc", "grep", "find", "chmod", "ln", "export", "unset", "source", ".",
    "deactivate", "clear", "history", "true", "false", "sleep", "which", "type", "tar", "unzip", "zip", "gzip", "gunzip", "wget", "curl", "git", "python", "python3", "pip", "pip3",
    "node", "npm", "npx", "make", "cmake", "gcc", "g++", "cc", "cargo", "bash", "sh", "zsh", "less", "more", "file", "stat", "date", "whoami", "id", "uname", "env", "printenv", "ps",
    "df", "du", "free", "uptime", "hostname", "sudo", "apt", "apt-get", "systemctl", "service", "docker", "kubectl", "ssh", "kill", "top", "tee", "sort", "uniq", "diff", "sed", "awk",
    "xargs", "journalctl", "scp", "docker-compose", "claude", "gh", "uv", "hf", "podman", "code", "ssh-copy-id", "ssh-keygen", "exit", "fx_remote", "fx_archive", "fx_project", "fx_port", "fx_bare", "pnpm", "yarn"};
const std::set<std::string> OPAQUE = {"docker-compose", "journalctl", "scp", "apt", "apt-get", "systemctl", "service", "docker", "kubectl", "ssh", "kill", "top", "ps", "df", "du",
                                      "free", "uptime", "uname", "date", "hostname", "id", "history", "env", "printenv", "sleep", "claude", "gh", "uv", "hf", "podman", "code", "ssh-copy-id", "ssh-keygen"};
const std::set<std::string> VERSIONABLE = {"node", "make", "gcc", "g++", "cargo", "curl", "npm", "wget", "cmake", "tar", "ls", "cat", "grep", "find", "cp", "mv", "git"};
const std::string TS = "2026-01-01T00_00_00_000Z";

const std::map<std::string, Strs>& apt_provides() {
    static const std::map<std::string, Strs> m = [] {
        std::map<std::string, Strs> out;
        for (auto& [cmd, pkg] : fixtures().apt_tools) out[pkg].push_back(cmd);
        return out;
    }();
    return m;
}

std::regex make_regex(const std::string& pat, bool icase = false) {
    try {
        return std::regex(pat, icase ? std::regex::ECMAScript | std::regex::icase : std::regex::ECMAScript);
    } catch (const std::regex_error& e) {
        throw Unsupported(std::string("regex: ") + e.what());                                // ponytail: ECMAScript regex, not Python re
    }
}

bool word_byte(char c) { return isalnum((unsigned char)c) || c == '_' || (unsigned char)c >= 0x80; }
std::string rstrip_nl(std::string l) { if (!l.empty() && l.back() == '\n') l.pop_back(); return l; }
Strs lines_keep(const std::string& s) { return splitlines(s, true); }
std::string cat(const Strs& v) { return py::join(v, ""); }
std::string slice_head(const std::string& s, long n) {                                       // "".join(s.splitlines(True)[:n])
    auto l = lines_keep(s);
    if ((size_t)n < l.size()) l.resize(n);
    return cat(l);
}
std::string slice_tail(const std::string& s, long n) {                                       // "".join(s.splitlines(True)[-n:]): n == 0 gives everything
    auto l = lines_keep(s);
    if (n > 0 && (size_t)n < l.size()) l.erase(l.begin(), l.end() - n);
    return cat(l);
}

void append_utf8(std::string& out, uint32_t c) {
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) { out += (char)(0xC0 | (c >> 6)); out += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { out += (char)(0xE0 | (c >> 12)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    else { out += (char)(0xF0 | (c >> 18)); out += (char)(0x80 | ((c >> 12) & 0x3F)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
}

// x.encode().decode("unicode_escape"): the UTF-8 bytes are read as latin-1, backslash escapes are decoded.
std::string unicode_escape(const std::string& s) {
    std::string out;
    auto hexv = [&](size_t i, size_t n) {
        if (i + n > s.size()) throw std::invalid_argument("truncated escape");
        uint32_t v = 0;
        for (size_t k = 0; k < n; k++) {
            char c = s[i + k];
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) throw std::invalid_argument("bad escape");
            v = v * 16 + d;
        }
        return v;
    };
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = s[i];
        if (c != '\\') { append_utf8(out, c); continue; }
        if (++i >= s.size()) throw std::invalid_argument("\\ at end of string");
        char e = s[i];
        switch (e) {
            case '\n': break;
            case '\\': out += '\\'; break;
            case '\'': out += '\''; break;
            case '"': out += '"'; break;
            case 'a': out += '\a'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'v': out += '\v'; break;
            case 'x': append_utf8(out, hexv(i + 1, 2)); i += 2; break;
            case 'u': append_utf8(out, hexv(i + 1, 4)); i += 4; break;
            case 'U': append_utf8(out, hexv(i + 1, 8)); i += 8; break;
            case 'N': throw std::invalid_argument("\\N{...} unsupported");
            default:
                if (e >= '0' && e <= '7') {
                    uint32_t v = 0;
                    size_t k = 0;
                    while (k < 3 && i < s.size() && s[i] >= '0' && s[i] <= '7') v = v * 8 + (s[i++] - '0'), k++;
                    i--;
                    append_utf8(out, v & 0xFF);
                } else {
                    out += '\\';
                    append_utf8(out, (unsigned char)e);
                }
        }
    }
    return out;
}

// "fmt" % tuple(args) for str arguments: %s %r %% (with - and width/precision); every other conversion fails like Python does with a str argument.
std::string percent_format(const std::string& f, const Strs& args) {
    std::string out;
    size_t used = 0;
    for (size_t i = 0; i < f.size(); i++) {
        if (f[i] != '%') { out += f[i]; continue; }
        if (++i >= f.size()) throw std::invalid_argument("incomplete format");
        if (f[i] == '%') { out += '%'; continue; }
        bool left = false;
        while (i < f.size() && std::string("-+ #0").find(f[i]) != std::string::npos) left = left || f[i] == '-', i++;
        std::string w, pr;
        bool has_pr = false;
        while (i < f.size() && isdigit((unsigned char)f[i])) w += f[i++];
        if (i < f.size() && f[i] == '.') { has_pr = true; i++; while (i < f.size() && isdigit((unsigned char)f[i])) pr += f[i++]; }
        if (i >= f.size()) throw std::invalid_argument("incomplete format");
        char conv = f[i];
        if (conv != 's' && conv != 'r') throw std::invalid_argument(std::string("%") + conv + " format: a real number is required, not str");
        if (used >= args.size()) throw std::invalid_argument("not enough arguments for format string");
        std::string v = conv == 's' ? args[used++] : py::repr(args[used++]);
        if (has_pr) v = cp_prefix(v, pr.empty() ? 0 : py::to_int(pr));
        size_t width = w.empty() ? 0 : py::to_int(w), len = cp_len(v);
        if (len < width) v = left ? v + std::string(width - len, ' ') : std::string(width - len, ' ') + v;
        out += v;
    }
    if (used != args.size()) throw std::invalid_argument("not all arguments converted during string formatting");
    return out;
}

// ---------------------------------------------------------------- tokenizer
Strs brace_expand(const std::string& w) {
    // first {a,b} with no nested braces; otherwise {N..M}
    for (size_t p = 0; p < w.size(); p++) {
        if (w[p] != '{') continue;
        size_t q = w.find_first_of("{}", p + 1);
        if (q == std::string::npos || w[q] != '}') continue;
        std::string inner = w.substr(p + 1, q - p - 1);
        if (!has(inner, ",")) continue;
        Strs out;
        for (auto& part : py::split(inner, ",")) for (auto& x : brace_expand(w.substr(0, p) + part + w.substr(q + 1))) out.push_back(x);
        return out;
    }
    for (size_t p = 0; p < w.size(); p++) {
        if (w[p] != '{') continue;
        size_t q = p + 1;
        while (q < w.size() && isdigit((unsigned char)w[q])) q++;
        if (q == p + 1 || q + 1 >= w.size() || w[q] != '.' || w[q + 1] != '.') continue;
        size_t r = q + 2, s = r;
        while (r < w.size() && isdigit((unsigned char)w[r])) r++;
        if (r == s || r >= w.size() || w[r] != '}') continue;
        long a = py::to_int(w.substr(p + 1, q - p - 1)), b = py::to_int(w.substr(s, r - s));
        Strs out;
        auto push = [&](long n) { for (auto& x : brace_expand(w.substr(0, p) + std::to_string(n) + w.substr(r + 1))) out.push_back(x); };
        if (a <= b) for (long n = a; n <= b; n++) push(n);
        else for (long n = a; n > b - 1; n--) push(n);
        return out;
    }
    return {w};
}

struct Tok {
    char t;                                                  // w(ord) r(edirect) o(perator)
    std::string a;                                           // word / operator
    bool glob = false;
    std::string fd, op, dup;                                 // redirect
};

std::vector<Tok> tokenize(const std::string& line, const OMap<std::string>& env) {
    std::vector<Tok> toks;
    size_t i = 0, n = line.size();
    std::string cur;
    bool have = false, glob = false, anyq = false;
    auto flush = [&] {
        if (have) {
            for (auto& x : (!anyq && has(cur, "{")) ? brace_expand(cur) : Strs{cur}) toks.push_back({'w', x, glob});
        }
        cur.clear();
        have = glob = anyq = false;
    };
    auto envget = [&](const std::string& k, const std::string& d) { auto* v = env.find(k); return v ? *v : d; };
    auto var = [&](size_t j) -> std::pair<std::string, size_t> {
        if (line.compare(j, 2, "${") == 0) {
            size_t k = line.find('}', j);
            if (k == std::string::npos) throw std::invalid_argument("substring not found");
            return {envget(line.substr(j + 2, k - j - 2), ""), k + 1};
        }
        size_t k = j + 1;
        if (k < n && (isalpha((unsigned char)line[k]) || line[k] == '_' || (unsigned char)line[k] >= 0x80)) {
            while (k < n && word_byte(line[k])) k++;
            return {envget(line.substr(j + 1, k - j - 1), ""), k};
        }
        if (k < n && line[k] == '?') return {envget("?", "0"), j + 2};
        return {"$", j + 1};
    };
    while (i < n) {
        char c = line[i];
        if (c == ' ' || c == '\t') { flush(); i++; }
        else if (c == '#' && !have) break;
        else if (c == '\'') {
            size_t j = line.find('\'', i + 1);
            if (j == std::string::npos) throw Unsupported("unterminated quote");
            cur += line.substr(i + 1, j - i - 1);
            have = anyq = true;
            i = j + 1;
        } else if (c == '"') {
            have = anyq = true;
            i++;
            while (i < n && line[i] != '"') {
                if (line[i] == '\\' && i + 1 < n && std::string("\"\\$`").find(line[i + 1]) != std::string::npos) { cur += line[i + 1]; i += 2; }
                else if (line[i] == '$') {
                    if (line.compare(i, 2, "$(") == 0) throw Unsupported("command substitution");
                    auto [v, k] = var(i);
                    cur += v;
                    i = k;
                } else if (line[i] == '`') throw Unsupported("backtick");
                else cur += line[i++];
            }
            if (i >= n) throw Unsupported("unterminated quote");
            i++;
        } else if (c == '\\' && i + 1 < n) {
            cur += line[i + 1];
            have = anyq = true;
            i += 2;
        } else if (c == '$') {
            if (line.compare(i, 2, "$(") == 0) throw Unsupported("command substitution");
            auto [v, k] = var(i);
            cur += v;
            have = anyq = true;
            i = k;
        } else if (c == '`') throw Unsupported("backtick");
        else if (c == '~' && !have && (i + 1 == n || line[i + 1] == '/' || line[i + 1] == ' ' || line[i + 1] == '\t')) {
            cur += envget("HOME", HOME);
            have = anyq = true;
            i++;
        } else if (c == '<' || c == '>' || (isdigit((unsigned char)c) && !have && i + 1 < n && (line[i + 1] == '<' || line[i + 1] == '>')) || (c == '&' && i + 1 < n && line[i + 1] == '>')) {
            // (\d?|&)(>>|>&|>|<<|<)(\d?)
            auto op_at = [&](size_t k) -> std::string {
                for (const char* o : {">>", ">&", ">", "<<", "<"}) if (line.compare(k, strlen(o), o) == 0) return o;
                return "";
            };
            std::string g1, op;
            size_t k = i;
            if (isdigit((unsigned char)line[k])) { g1 = line.substr(k, 1); k++; }
            op = op_at(k);
            if (op.empty() && c == '&') { g1 = "&"; k = i + 1; op = op_at(k); }
            if (op.empty()) throw std::logic_error("redirect regex did not match");
            k += op.size();
            std::string g3;
            if (k < n && isdigit((unsigned char)line[k])) { g3 = line.substr(k, 1); k++; }
            if (op == "<<") throw Unsupported("heredoc");
            if (have) flush();
            toks.push_back({'r', "", false, g1.empty() ? (op == "<" ? "0" : "1") : g1, op, g3});
            i = k;
        } else if (c == '&' || c == '|' || c == ';') {
            flush();
            std::string two = line.substr(i, 2);
            if (two == "&&" || two == "||") { toks.push_back({'o', two}); i += 2; }
            else if (c == '&') throw Unsupported("background job");
            else { toks.push_back({'o', std::string(1, c)}); i++; }
        } else {
            if (c == '*' || c == '?' || c == '[') glob = true;
            if (c == '(' || c == ')') throw Unsupported("subshell");
            cur += c;
            have = true;
            i++;
        }
    }
    flush();
    return toks;
}

using Line = std::vector<std::pair<std::string, std::vector<Cmd>>>;                         // (connector, pipeline); "" = none

Line parse(const std::vector<Tok>& toks) {
    Line out;
    std::string conn;
    std::vector<Cmd> pipe;
    Cmd cmd;
    auto end_cmd = [&] {
        if (!cmd.words.empty() || !cmd.assigns.empty() || !cmd.redirs.empty()) pipe.push_back(cmd);
        cmd = Cmd();
    };
    for (size_t i = 0; i < toks.size(); i++) {
        const Tok& t = toks[i];
        if (t.t == 'w') {
            size_t eq = t.a.find('=');
            bool assign = cmd.words.empty() && eq != std::string::npos && eq > 0 && (isalpha((unsigned char)t.a[0]) || t.a[0] == '_' || (unsigned char)t.a[0] >= 0x80);
            for (size_t k = 1; assign && k < eq; k++) assign = word_byte(t.a[k]);
            if (assign) cmd.assigns.push_back({t.a.substr(0, eq), t.a.substr(eq + 1)});
            else cmd.words.push_back({t.a, t.glob});
        } else if (t.t == 'r') {
            if (t.op == ">&") {
                cmd.redirs.push_back({t.fd, ">&", t.dup.empty() ? std::nullopt : std::optional<std::string>(t.dup)});
            } else {
                if (i + 1 >= toks.size() || toks[i + 1].t != 'w') throw Unsupported("bad redirect");
                cmd.redirs.push_back({t.fd, t.op, toks[i + 1].a});
                i++;
            }
        } else {
            end_cmd();
            if (t.a != "|") {
                if (!pipe.empty()) out.push_back({conn, pipe});
                pipe.clear();
                conn = t.a;
            }
        }
    }
    end_cmd();
    if (!pipe.empty()) out.push_back({conn, pipe});
    return out;
}

}  // namespace

// ---------------------------------------------------------------- simulator
Sim::Sim(const std::string& sh) : shell(sh), cwd(HOME), oldpwd(HOME) {
    env.set("HOME", HOME);
    env.set("USER", "dev");
    env.set("SHELL", "/bin/" + sh);
    sys_pkgs = {"pip", "pkg_resources", "setuptools", "six", "wheel"};
}

std::string Sim::abs(const std::string& p_in) const {
    std::string p = p_in;
    if (starts(p, "~")) p = HOME + p.substr(1);
    return py::normpath(starts(p, "/") ? p : cwd + "/" + p);
}

bool Sim::can_write_dir(const std::string& d) const {
    NodeP n = fs.lookup(d);
    return n && n->kind == 'd' && (root || n->owner == "dev");
}

std::string Sim::display_cwd() const { return cwd == HOME || starts(cwd, HOME + "/") ? "~" + cwd.substr(HOME.size()) : cwd; }

Snapshot Sim::snapshot() const {
    Snapshot s;
    s.ls = fs.listdir(cwd);
    if (s.ls.size() > 40) s.ls.resize(40);
    auto [rt, repo] = find_repo(*this);
    if (repo) {
        GitSnap g;
        g.branch = repo->head;
        g.dirty = short_status(*this, rt, *repo);
        if (g.dirty.size() > 12) g.dirty.resize(12);
        if (auto* u = repo->upstream.find(repo->head)) g.upstream = *u;
        s.git = g;
    }
    s.cwd = display_cwd();
    if (venv) s.env.set("VIRTUAL_ENV", py::basename(*venv));
    return s;
}

OMap<Strs> Sim::fs_for(const std::string& cmd) const {
    static const std::string NOFS = "\"'$*?`=|&;<>()\\{}[]!# \t";                              // render.NOCOMP
    Strs dirs = {cwd};
    for (auto& w : py::split_ws(cmd)) {
        if (starts(w, "-") || !has(w, "/") || w.find_first_of(NOFS) != std::string::npos) continue;
        std::string acc = starts(w, "/") ? "/" : "";
        if (!acc.empty()) dirs.push_back("/");
        std::string before = w.substr(0, w.rfind('/'));
        for (auto& part : py::split(before, "/")) {
            if (part.empty()) continue;
            acc = acc.empty() ? part : acc + (acc == "/" ? "" : "/") + part;
            dirs.push_back(abs(acc));
        }
    }
    OMap<Strs> out;
    for (auto& d : dirs) {
        NodeP n = fs.lookup(d);
        if (!n || n->kind != 'd') continue;
        std::string key = d == HOME || starts(d, HOME + "/") ? "~" + d.substr(HOME.size()) : d;
        std::vector<std::pair<std::string, NodeP>> ch(n->children.begin(), n->children.end());
        std::sort(ch.begin(), ch.end(), [](auto& a, auto& b) { return name_less(a.first, b.first); });
        Strs names;
        for (auto& [k, c] : ch) {
            if (k.find_first_of(NOFS) != std::string::npos) continue;
            names.push_back(k + (c->kind == 'd' ? "/" : (c->mode & 0111) ? "*" : ""));
            if (names.size() >= 300) break;
        }
        out.set(key, names);
    }
    return out;
}

bool Sim::has_cmd(const std::string& c) const {
    if (fake.count(c)) return true;
    if (venv) if (NodeP n = fs.lookup(*venv + "/bin/" + c); n && n->kind != 'd') return true;
    return PRESENT.count(c) > 0;
}

R Sim::run(const std::string& line) {
    v = true;
    try {
        OMap<std::string> tenv = env;
        tenv.set("PWD", cwd);
        Line ast = parse(tokenize(line, tenv));
        R last(0);
        Strs out, err;
        bool long_ = false;
        for (auto& [conn, pipe] : ast) {
            if ((conn == "&&" && last.code != 0) || (conn == "||" && last.code == 0)) continue;
            try {
                last = pipeline(pipe);
            } catch (const ExitSignal& x) {
                last = R(x.code);
                break;
            }
            out.push_back(last.out);
            err.push_back(last.err);
            long_ = long_ || last.long_;
            env.set("?", std::to_string(last.code));
        }
        R res(last.code, cat(out), cat(err), long_, v);
        if (!res.out.empty() && res.out.back() != '\n') res.out += "\n";
        return res;
    } catch (const Unsupported&) {
        throw;
    } catch (const std::exception& e) {                                                       // Python: IndexError, ValueError, ... -> the session is dropped
        throw Unsupported(std::string("internal: ") + e.what());
    }
}

R Sim::pipeline(const std::vector<Cmd>& pipe) {
    R r = command(pipe[0]);
    for (size_t k = 1; k < pipe.size(); k++) {
        Strs argv;
        for (auto& [w, _] : pipe[k].words) argv.push_back(w);
        if (argv.empty()) throw Unsupported("empty stage");
        if (argv[0] == "sudo") { argv.erase(argv.begin()); v = false; }
        const std::string& c = argv.at(0);
        if (c == "grep") {
            r = filter_grep(Strs(argv.begin() + 1, argv.end()), r);
        } else if (c == "head" || c == "tail") {
            long n = 10;
            if (argv.size() > 2 && argv[1] == "-n") n = py::to_int(argv[2]);
            else if (argv.size() > 1 && argv[1].size() > 1 && argv[1][0] == '-' && py::isdigit(argv[1].substr(1))) n = py::to_int(argv[1].substr(1));
            r = R(r.code, c == "head" ? slice_head(r.out, n) : slice_tail(r.out, n), r.err);
        } else if (c == "less" || c == "more" || c == "cat" || c == "sort" || c == "uniq") {
            r = R(0, r.out, r.err);
        } else if (c == "wc" && has(argv, "-l")) {
            r = R(0, std::to_string(splitlines(r.out).size()) + "\n", r.err);
        } else if (c == "tee") {
            for (size_t j = 1; j < argv.size(); j++) if (!starts(argv[j], "-")) write_file(abs(argv[j]), r.out, has(argv, "-a"));
            r = R(0, r.out, r.err);
        } else {
            throw Unsupported("pipe stage " + c);
        }
    }
    return r;
}

R Sim::filter_grep(const Strs& args, const R& r) {
    Strs flags, pat;
    for (auto& a : args) (starts(a, "-") ? flags : pat).push_back(a);
    if (pat.size() != 1) throw Unsupported("grep stage args");
    std::regex rx = make_regex(pat[0], has(flags, "-i"));
    Strs lines;
    for (auto& l : lines_keep(r.out)) if (std::regex_search(rstrip_nl(l), rx) != has(flags, "-v")) lines.push_back(l);
    return R(lines.empty() ? 1 : 0, cat(lines), r.err);
}

R Sim::command(const Cmd& cmd) {
    Strs words;
    for (auto& [w, g] : cmd.words) {
        if (g) {
            auto m = glob(w);
            if (!m) {
                if (shell == "zsh") return glob_nomatch(w);
                words.push_back(w);
            } else {
                words.insert(words.end(), m->begin(), m->end());
            }
        } else {
            words.push_back(w);
        }
    }
    OMap<std::string> saved = env;
    for (auto& [k, val] : cmd.assigns) env.set(k, val);
    if (words.empty()) return R(0);
    std::optional<std::pair<std::optional<std::string>, std::string>> redir_out, redir_err;       // (absolute path or None for /dev/null, op)
    bool merge = false;
    for (auto& rd : cmd.redirs) {
        if (rd.op == "<") {
            if (!fs.lookup(abs(*rd.target))) return e("sh.redir_nodir", {{"path", *rd.target}});
            continue;
        }
        if (rd.op == ">&") {
            bool dup_ok = (rd.fd == "2" || rd.fd == "1") && (rd.target ? *rd.target : std::string("\x01None")) == (rd.fd == "2" ? "1" : "\x01None");
            merge = dup_ok || merge;
            continue;
        }
        const std::string& tgt = *rd.target;
        std::optional<std::string> tgt_abs;
        if (tgt != "/dev/null") {
            tgt_abs = abs(tgt);
            std::string d = py::dirname(*tgt_abs);
            if (!fs.lookup(d)) return e("sh.redir_nodir", {{"path", tgt}});
            if (!can_write_dir(d)) return e("sh.redir_denied", {{"path", tgt}});
        }
        if (rd.fd == "1" || rd.fd.empty()) redir_out = std::make_pair(tgt_abs, rd.op);
        else if (rd.fd == "2") redir_err = std::make_pair(tgt_abs, rd.op);
        else if (rd.fd == "&") redir_out = redir_err = std::make_pair(tgt_abs, rd.op);
    }
    R r;
    auto restore_env = [&] {
        if (cmd.assigns.empty() || words.empty()) return;
        std::set<std::string> assigned;
        for (auto& [k, _] : cmd.assigns) assigned.insert(k);
        OMap<std::string> next = saved;
        for (auto& [k, val] : env) if (!assigned.count(k) && !saved.contains(k)) next.set(k, val);
        env = next;
    };
    try {
        r = dispatch(words);
    } catch (...) {
        restore_env();
        throw;
    }
    restore_env();
    if (merge) r = R(r.code, r.out + r.err, "", r.long_, r.v);
    for (int s = 0; s < 2; s++) {
        auto& red = s == 0 ? redir_out : redir_err;
        if (!red) continue;
        auto& [path, op] = *red;
        std::string& stream = s == 0 ? r.out : r.err;
        if (path) write_file(*path, stream, op == ">>");
        stream.clear();
    }
    return r;
}

std::optional<Strs> Sim::glob(const std::string& pat) const {
    auto [d, base] = py::psplit(pat);
    if (d.find_first_of("*?[") != std::string::npos) throw Unsupported("glob in dir part");
    NodeP n = fs.lookup(d.empty() ? cwd : abs(d));
    if (!n || n->kind != 'd') return std::nullopt;
    Strs names = n->children.keys(), hits;
    std::sort(names.begin(), names.end());
    for (auto& name : names)
        if (py::fnmatchcase(name, base) && (starts(base, ".") || !starts(name, "."))) hits.push_back(d.empty() ? name : py::pjoin(d, name));
    if (hits.empty()) return std::nullopt;
    return hits;
}

void Sim::write_file(const std::string& path, const std::string& text, bool append) {
    NodeP n = fs.lookup(path);
    if (n && n->kind == 'f') n->content = append ? n->content + text : text;
    else fs.put(path, text);
}

R Sim::dispatch(const Strs& argv) {
    const std::string& c = argv.at(0);
    Strs args(argv.begin() + 1, argv.end());
    if (c == "sudo") return sudo(args);
    if (c == "deactivate" && venv) {
        venv.reset();
        env.erase("VIRTUAL_ENV");
        return R(0);
    }
    if ((args == Strs{"--version"} || args == Strs{"-v"}) && VERSIONABLE.count(c)) return R(0, c + " (sim) 1.0\n");
    if (has(c, "/")) return exec_path(c, args);
    if (OPAQUE.count(c)) { v = false; return opaque(c, args); }
    if (fake.count(c)) { v = false; return R(0); }
    if (venv) if (NodeP n = fs.lookup(*venv + "/bin/" + c); n && n->kind != 'd') return venv_tool(c, args, *venv);
    auto it = commands().find(c);
    if (PRESENT.count(c) && it != commands().end()) return (this->*it->second)(args);
    if (PRESENT.count(c)) throw Unsupported("unmodelled command " + c);
    return e("sh.not_found", {{"cmd", c}});
}

R Sim::sudo(const Strs& args) {
    if (args.empty()) throw Unsupported("bare sudo");
    bool old = root;
    root = true;
    R r;
    try {
        r = (args[0] != "apt" && args[0] != "apt-get") ? dispatch(args) : apt(Strs(args.begin() + 1, args.end()));
    } catch (...) {
        root = old;
        throw;
    }
    root = old;
    v = false;
    return r;
}

R Sim::apt(const Strs& args) {
    v = false;
    if (!args.empty() && (args[0] == "install" || args[0] == "reinstall")) {
        for (size_t i = 1; i < args.size(); i++) {
            const std::string& p = args[i];
            if (starts(p, "-")) continue;
            auto it = apt_provides().find(p);
            if (it == apt_provides().end() && !PRESENT.count(p)) return R(100, "", "E: Unable to locate package " + p + "\n");
            if (it != apt_provides().end()) fake.insert(it->second.begin(), it->second.end());
        }
    }
    return R(0);
}

R Sim::opaque(const std::string& c, const Strs& args) {
    if (c == "apt" || c == "apt-get") {
        if (!root) {
            v = true;
            return e(!args.empty() && args[0] == "update" ? "apt.update_denied" : "apt.install_denied");
        }
        return apt(args);
    }
    return R(0);
}

R Sim::exec_path(const std::string& c, const Strs& args) {
    std::string p = abs(c);
    NodeP n = fs.lookup(p);
    static const std::regex venv_bin(R"((.*)/bin/(python[\d.]*|pip[\d.]*|pytest|black|ruff|flake8|mypy|uvicorn|gunicorn)$)");
    std::smatch m;
    if (n && n->kind != 'd' && std::regex_search(p, m, venv_bin)) return venv_tool(m[2], args, m[1], c);
    if (!n) return e("sh.exec_nofile", {{"path", c}});
    if (n->kind == 'd') return e("sh.exec_isdir", {{"path", c}});
    if (!(n->mode & 0100)) return e("sh.exec_denied", {{"path", c}});
    if (n->content == "<elf>") return R(0, "hi\n");
    return run_script(n->content);
}

R Sim::run_script(const std::string& text) {
    std::string saved_cwd = cwd;
    R r(0);
    try {
        for (auto& l : splitlines(text)) {
            if (!blank(l) && !starts(l, "#")) {
                R r2 = run(l);
                r = R(r2.code, r.out + r2.out, r.err + r2.err);
            }
        }
    } catch (...) {
        cwd = saved_cwd;
        throw;
    }
    cwd = saved_cwd;
    return r;
}

const std::map<std::string, Sim::Fn>& Sim::commands() {
    static const std::map<std::string, Fn> m = {
        {"cd", &Sim::c_cd}, {"pwd", &Sim::c_pwd}, {"clear", &Sim::c_clear}, {"true", &Sim::c_clear}, {"false", &Sim::c_false}, {"exit", &Sim::c_exit}, {"echo", &Sim::c_echo},
        {"printf", &Sim::c_printf}, {"export", &Sim::c_export}, {"unset", &Sim::c_unset}, {"whoami", &Sim::c_whoami}, {"which", &Sim::c_which}, {"type", &Sim::c_which},
        {"less", &Sim::c_less}, {"more", &Sim::c_less}, {"ls", &Sim::c_ls}, {"mkdir", &Sim::c_mkdir}, {"touch", &Sim::c_touch}, {"rm", &Sim::c_rm}, {"rmdir", &Sim::c_rmdir},
        {"cp", &Sim::c_cp}, {"mv", &Sim::c_mvc}, {"cat", &Sim::c_cat}, {"head", &Sim::c_head}, {"tail", &Sim::c_tail}, {"wc", &Sim::c_wc}, {"grep", &Sim::c_grep},
        {"find", &Sim::c_find}, {"chmod", &Sim::c_chmod}, {"ln", &Sim::c_ln}, {"source", &Sim::c_source}, {".", &Sim::c_source}, {"bash", &Sim::c_bash}, {"sh", &Sim::c_sh},
        {"zsh", &Sim::c_sh}, {"tar", &Sim::c_tar}, {"zip", &Sim::c_zip}, {"unzip", &Sim::c_unzip}, {"wget", &Sim::c_wget}, {"curl", &Sim::c_curl}, {"python", &Sim::c_python},
        {"python3", &Sim::c_python3}, {"pip", &Sim::c_pip}, {"pip3", &Sim::c_pip}, {"node", &Sim::c_node}, {"npm", &Sim::c_npm}, {"gcc", &Sim::c_gcc}, {"cc", &Sim::c_gcc},
        {"g++", &Sim::c_gcc}, {"make", &Sim::c_make}, {"cmake", &Sim::c_cmake}, {"cargo", &Sim::c_cargo}, {"fx_remote", &Sim::c_fx_remote}, {"fx_archive", &Sim::c_fx_archive},
        {"fx_project", &Sim::c_fx_project}, {"fx_bare", &Sim::c_fx_bare}, {"fx_port", &Sim::c_fx_port}, {"pnpm", &Sim::c_pnpm}, {"yarn", &Sim::c_pnpm}, {"git", &Sim::c_git}};
    return m;
}

// ---------------------------------------------------------------- builtins & coreutils
R Sim::c_cd(const Strs& a_in) {
    Strs a;
    for (auto& x : a_in) if (x != "-P" && x != "-L") a.push_back(x);
    std::string tgt = a.empty() ? HOME : (a[0] == "-" ? oldpwd : a[0]);
    std::string p = abs(tgt);
    NodeP n = fs.lookup(p);
    if (!n) return e("cd.no_dir", {{"path", tgt}});
    if (n->kind != 'd') return e("cd.not_dir", {{"path", tgt}});
    oldpwd = cwd;
    cwd = p;
    return R(0, !a.empty() && a[0] == "-" ? p + "\n" : "");
}

R Sim::c_pwd(const Strs&) { return R(0, cwd + "\n"); }
R Sim::c_clear(const Strs&) { return R(0); }
R Sim::c_false(const Strs&) { return R(1); }
R Sim::c_exit(const Strs& a) { throw ExitSignal{a.empty() ? 0 : (int)py::to_int(a[0])}; }

R Sim::c_echo(const Strs& a_in) {
    Strs a = a_in;
    bool nl = true;
    if (!a.empty() && a[0] == "-n") { nl = false; a.erase(a.begin()); }
    if (!a.empty() && a[0] == "-e") {
        Strs b;
        for (size_t i = 1; i < a.size(); i++) b.push_back(unicode_escape(a[i]));
        a = b;
    }
    return R(0, py::join(a, " ") + (nl ? "\n" : ""));
}

R Sim::c_printf(const Strs& a) {
    if (a.empty()) return R(0);
    std::string f = py::replace(a[0], "\\n", "\n");
    if (has(a[0], "%") && a.size() > 1) return R(0, percent_format(f, Strs(a.begin() + 1, a.end())));
    return R(0, f);
}

R Sim::c_export(const Strs& a) {
    for (auto& x : a) {
        size_t eq = x.find('=');
        if (eq != std::string::npos) env.set(x.substr(0, eq), x.substr(eq + 1));
    }
    return R(0);
}

R Sim::c_unset(const Strs& a) {
    for (auto& x : a) env.erase(x);
    return R(0);
}

R Sim::c_whoami(const Strs&) { return R(0, "dev\n"); }

R Sim::c_which(const Strs& a) {
    bool miss = false;
    std::string out;
    for (auto& x : a) {
        if (!has_cmd(x)) miss = true;
        else out += "/usr/bin/" + x + "\n";
    }
    return R(miss ? 1 : 0, out);
}

R Sim::c_less(const Strs& a) { return a.empty() ? R(0) : c_cat(a); }

R Sim::c_ls(const Strs& a) {
    std::string flags;
    Strs paths;
    for (auto& x : a) {
        if (starts(x, "-") && !starts(x, "--")) flags += x.substr(1);
        if (!starts(x, "-")) paths.push_back(x);
    }
    if (paths.empty()) paths = {"."};
    Strs out, err;
    int code = 0;
    for (auto& p : paths) {
        NodeP n = fs.lookup(abs(p));
        if (!n) { R r = e("ls.no_file", {{"path", p}}); err.push_back(r.err); code = r.code; continue; }
        Strs names = n->kind == 'd' ? fs.listdir(abs(p)) : Strs{p};
        if (n->kind == 'd' && !has(flags, "a") && !has(flags, "A")) {
            Strs vis;
            for (auto& x : names) if (!starts(x, ".")) vis.push_back(x);
            names = vis;
        }
        if (has(flags, "a")) names.insert(names.begin(), {".", ".."});
        if (paths.size() > 1 && n->kind == 'd') out.push_back(p + ":");
        out.push_back(py::join(names, has(flags, "l") || has(flags, "1") ? "\n" : "  "));
    }
    Strs nonempty;
    for (auto& o : out) if (!o.empty()) nonempty.push_back(o);
    return R(code, py::join(nonempty, "\n") + (nonempty.empty() ? "" : "\n"), cat(err));
}

R Sim::c_mkdir(const Strs& a) {
    bool parents = has(a, "-p") || has(a, "--parents");
    R out(0);
    for (auto& p : a) {
        if (starts(p, "-")) continue;
        std::string ap = abs(p), par = py::dirname(ap);
        if (NodeP ex = fs.lookup(ap)) {
            if (parents && ex->kind == 'd') continue;
            out = e("mkdir.exists", {{"path", p}});
            continue;
        }
        if (!parents && !fs.lookup(par)) { out = e("mkdir.no_parent", {{"path", p}}); continue; }
        std::string anc = ap;
        while (!fs.lookup(py::dirname(anc))) anc = py::dirname(anc);
        if (!can_write_dir(py::dirname(anc))) { out = e("mkdir.denied", {{"path", p}}); continue; }
        fs.mkdir(ap, root && !can_write_dir(par) ? "root" : "dev");
    }
    return out;
}

R Sim::c_touch(const Strs& a) {
    R out(0);
    for (auto& p : a) {
        if (starts(p, "-")) continue;
        std::string ap = abs(p), par = py::dirname(ap);
        if (fs.lookup(ap)) continue;
        if (!fs.lookup(par)) { out = e("touch.no_dir", {{"path", p}}); continue; }
        if (!can_write_dir(par)) { out = e("touch.denied", {{"path", p}}); continue; }
        fs.put(ap, "");
    }
    return out;
}

R Sim::c_rm(const Strs& a) {
    std::string flags;
    for (auto& x : a) if (starts(x, "-")) flags += x.substr(1);
    bool rec = has(flags, "r") || has(flags, "R"), force = has(flags, "f");
    R out(0);
    for (auto& p : a) {
        if (starts(p, "-")) continue;
        std::string ap = abs(p);
        NodeP n = fs.lookup(ap, false);
        if (!n) { if (!force) out = e("rm.no_file", {{"path", p}}); continue; }
        if (n->kind == 'd' && !rec) { out = e("rm.is_dir", {{"path", p}}); continue; }
        auto [par, name] = fs.parent(ap);
        if (!can_write_dir(py::dirname(ap))) { out = e("rm.denied", {{"path", p}}); continue; }
        if (!par || !par->children.erase(name)) throw std::logic_error("KeyError " + name);
    }
    return out;
}

R Sim::c_rmdir(const Strs& a) {
    R out(0);
    for (auto& p : a) {
        std::string ap = abs(p);
        NodeP n = fs.lookup(ap);
        if (!n) out = e("rmdir.no_file", {{"path", p}});
        else if (n->kind != 'd') out = e("rmdir.not_dir", {{"path", p}});
        else if (!n->children.empty()) out = e("rmdir.not_empty", {{"path", p}});
        else { auto [par, name] = fs.parent(ap); par->children.erase(name); }
    }
    return out;
}

R Sim::cp_mv(const Strs& a, bool move) {
    std::string flags;
    Strs paths;
    for (auto& x : a) { if (starts(x, "-")) flags += x.substr(1); else paths.push_back(x); }
    bool rec = has(flags, "r") || has(flags, "R") || has(flags, "a");
    if (paths.size() < 2) throw Unsupported("cp/mv args");
    std::string dst = paths.back();
    Strs srcs(paths.begin(), paths.end() - 1);
    std::string dabs = abs(dst);
    NodeP dn = fs.lookup(dabs);
    bool dn_dir = dn && dn->kind == 'd';
    if (py::ends(dst, "/") && !dn_dir) throw Unsupported("cp/mv to missing dir/");
    if (srcs.size() > 1 && !dn_dir) throw Unsupported("multi-src to non-dir");
    std::string key = move ? "mv" : "cp";
    for (auto& s : srcs) {
        std::string sabs = abs(s);
        NodeP sn = fs.lookup(sabs, false);
        if (!sn) return e(key + ".no_file", {{"path", s}});
        if (sn->kind == 'd' && !rec && !move) return e("cp.omit_dir", {{"path", s}});
        std::string target = dn_dir ? dabs + "/" + py::basename(sabs) : dabs;
        if (!can_write_dir(py::dirname(target))) return e(key + ".denied", {{"target", target}, {"src", s}});
        if (!fs.lookup(py::dirname(target))) return e(key + ".no_dir", {{"path", dst}, {"src", s}});
        if (move && sabs == target) continue;
        if (sn->kind == 'd' && starts(target + "/", sabs + "/")) throw Unsupported("copy into self");
        fs.mkdir(py::dirname(target));
        fs.lookup(py::dirname(target))->children.set(py::basename(target), sn->clone());
        if (move) { auto [par, name] = fs.parent(sabs); par->children.erase(name); }
    }
    return R(0);
}

R Sim::c_cp(const Strs& a) { return cp_mv(a, false); }
R Sim::c_mvc(const Strs& a) { return cp_mv(a, true); }

R Sim::c_cat(const Strs& a) {
    Strs out, err;
    int code = 0;
    for (auto& p : a) {
        if (starts(p, "-")) continue;
        NodeP n = fs.lookup(abs(p));
        if (!n) { R r = e("cat.no_file", {{"path", p}}); err.push_back(r.err); code = r.code; }
        else if (n->kind == 'd') { R r = e("cat.is_dir", {{"path", p}}); err.push_back(r.err); code = r.code; }
        else out.push_back(n->content);
    }
    return R(code, cat(out), cat(err));
}

static long take_n(Strs& a2) {                                                               // "-n N" out of the argument list
    long n = 10;
    auto it = std::find(a2.begin(), a2.end(), "-n");
    if (it != a2.end()) {
        if (it + 1 == a2.end()) throw std::logic_error("IndexError");
        n = py::to_int(*(it + 1));
        a2.erase(it, it + 2);
    }
    return n;
}

R Sim::c_head(const Strs& a) {
    Strs a2 = a;
    long n = take_n(a2);
    R r = c_cat(a2);
    return R(r.code, slice_head(r.out, n), r.err);
}

R Sim::c_tail(const Strs& a) {
    if (has(a, "-f") || has(a, "-F")) {
        Strs rest;
        for (auto& x : a) if (!starts(x, "-")) rest.push_back(x);
        c_cat(rest);
        return R(130, "", "", true);
    }
    Strs a2 = a;
    long n = take_n(a2);
    R r = c_cat(a2);
    return R(r.code, slice_tail(r.out, n), r.err);
}

R Sim::c_wc(const Strs& a) {
    Strs rest;
    for (auto& x : a) if (!starts(x, "-")) rest.push_back(x);
    R r = c_cat(rest);
    return R(r.code, std::to_string(has(a, "-l") ? splitlines(r.out).size() : py::split_ws(r.out).size()) + "\n", r.err);
}

R Sim::c_grep(const Strs& a) {
    std::string flags;
    Strs rest;
    for (auto& x : a) { if (starts(x, "-")) flags += x.substr(1); else rest.push_back(x); }
    if (rest.empty()) throw Unsupported("grep args");
    std::string pat = rest[0];
    Strs files(rest.begin() + 1, rest.end());
    std::regex rx = make_regex(pat, has(flags, "i"));
    std::string hits;
    int code = 1;
    std::vector<std::pair<std::string, NodeP>> todo;
    if (files.empty()) files = {"."};
    for (auto& f : files) {
        NodeP n = fs.lookup(abs(f));
        if (!n) return e("grep.no_file", {{"path", f}});
        if (n->kind == 'd') {
            if (!has(flags, "r") && !has(flags, "R")) return R(2, "", "grep: " + f + ": Is a directory\n");
            std::string base = abs(f);
            for (auto& [p, x] : fs.walk(base)) {
                if (x->kind != 'f' || has(p, "/.git/")) continue;
                std::string r = p.size() > base.size() ? p.substr(base.size() + 1) : "";
                todo.push_back({r.empty() ? "" : py::pjoin(f, r), x});
            }
        } else {
            todo.push_back({f, n});
        }
    }
    for (auto& [name, n] : todo)
        for (auto& l : splitlines(n->content))
            if (std::regex_search(l, rx) != has(flags, "v")) { hits += (todo.size() > 1 ? name + ":" : "") + l + "\n"; code = 0; }
    return R(code, hits);
}

R Sim::c_find(const Strs& a) {
    std::string rootp = !a.empty() && !starts(a[0], "-") ? a[0] : ".";
    std::optional<std::string> name, typ;
    long maxd = 99;
    size_t i = !a.empty() && !starts(a[0], "-") ? 1 : 0;
    while (i < a.size()) {
        if (a[i] == "-name") { name = a.at(i + 1); i += 2; }
        else if (a[i] == "-type") { typ = a.at(i + 1); i += 2; }
        else if (a[i] == "-maxdepth") { maxd = py::to_int(a.at(i + 1)); i += 2; }
        else throw Unsupported("find " + a[i]);
    }
    std::string base = abs(rootp);
    if (!fs.lookup(base)) return R(1, "", "find: ‘" + rootp + "’: No such file or directory\n");
    auto all = fs.walk(base);
    std::sort(all.begin(), all.end(), [](auto& x, auto& y) { return x.first < y.first; });
    Strs out;
    for (auto& [p, n] : all) {
        std::string rel = p.substr(std::min(p.size(), base.size()));
        if ((long)std::count(rel.begin(), rel.end(), '/') > maxd) continue;
        if (name && !py::fnmatchcase(py::basename(p), *name)) continue;
        if (typ && !typ->empty()) {
            const std::string& t = *typ;
            bool in_fd = std::string("fd").find(t) != std::string::npos;                    // `typ in "fd"` is a substring test
            bool cond = in_fd && (t == "f" || t == "d") && ((t == "f") != (n->kind != 'd'));
            if (cond && ((t == "f") != (n->kind == 'f'))) continue;
        } else if (typ) {                                                                    // typ == "": falsy in Python
        }
        out.push_back(rel.empty() ? rootp : py::rstrip(rootp, "/") + rel);
    }
    return R(0, py::join(out, "\n") + (out.empty() ? "" : "\n"));
}

R Sim::c_chmod(const Strs& a) {
    Strs args;
    for (auto& x : a) {
        std::string c = x.size() > 1 ? x.substr(1, 1) : "";
        if (!starts(x, "-") || c.empty() || c == "+" || c == "-") args.push_back(x);
    }
    const std::string& mode = args.at(0);
    static const std::regex octal(R"([0-7]{3,4})"), sym(R"(([ugoa]*)([+-])([rwx]+))");
    for (size_t k = 1; k < args.size(); k++) {
        const std::string& f = args[k];
        NodeP n = fs.lookup(abs(f));
        if (!n) return e("chmod.no_file", {{"path", f}});
        if (n->owner != "dev" && !root) return e("chmod.denied", {{"path", f}});
        std::smatch m;
        if (std::regex_match(mode, octal)) n->mode = (int)py::to_int(mode, 8);
        else if (std::regex_match(mode, m, sym)) {
            int bits = has(m[3].str(), "x") ? 0111 : 0;
            n->mode = m[2].str() == "+" ? (n->mode | bits) : (n->mode & ~bits);
        } else throw Unsupported("chmod mode");
    }
    return R(0);
}

R Sim::c_ln(const Strs& a) {
    Strs paths;
    for (auto& x : a) if (!starts(x, "-")) paths.push_back(x);
    if ((!has(a, "-s") && !has(a, "-sf")) || paths.size() != 2) throw Unsupported("ln form");
    std::string d = abs(paths[1]);
    if (fs.lookup(d, false)) return e("ln.exists", {{"path", paths[1]}});
    fs.lookup(py::dirname(d))->children.set(py::basename(d), std::make_shared<Node>('l', "", 0644, "dev", paths[0]));
    return R(0);
}

R Sim::c_source(const Strs& a) {
    if (a.empty()) throw Unsupported("source args");
    NodeP n = fs.lookup(abs(a[0]));
    if (!n) return e("source.no_file", {{"path", a[0]}});
    if (n->kind != 'f') throw Unsupported("source non-file");
    if (starts(n->content, "# venv-activate:")) {
        venv = py::strip_ws(n->content.substr(n->content.find(':') + 1));
        env.set("VIRTUAL_ENV", *venv);
        return R(0);
    }
    return run_script(n->content);
}

R Sim::c_bash(const Strs& a) {
    Strs files;
    for (auto& x : a) if (!starts(x, "-")) files.push_back(x);
    if (files.empty()) throw Unsupported("interactive shell");
    NodeP n = fs.lookup(abs(files[0]));
    if (!n) {
        if (shname != "bash") throw Unsupported("sh script missing");
        return e("sh.script_nofile", {{"path", files[0]}});
    }
    return run_script(n->content);
}

R Sim::c_sh(const Strs& a) {
    shname = "sh";
    R r;
    try { r = c_bash(a); } catch (...) { shname = "bash"; throw; }
    shname = "bash";
    return r;
}

// ---------------------------------------------------------------- archives & downloads
R Sim::c_tar(const Strs& a) {
    if (a.empty()) throw Unsupported("tar args");
    const std::string& first = a[0];
    std::string flags = !starts(first, "--") ? py::lstrip(first, "-") : "";
    Strs rest = !flags.empty() ? Strs(a.begin() + 1, a.end()) : a;
    std::optional<std::string> cdir, fname;
    size_t i = 0;
    for (char ch : flags) {
        if (ch == 'f') fname = rest.at(i++);
        else if (ch == 'C') cdir = rest.at(i++);
    }
    Strs names(rest.begin() + std::min(i, rest.size()), rest.end());
    for (size_t j = 0; j < names.size();) {
        if (names[j] == "-C") { cdir = names.at(j + 1); names.erase(names.begin() + j, names.begin() + j + 2); }
        else j++;
    }
    if (!fname) throw Unsupported("tar without -f");
    std::string base = cdir ? abs(*cdir) : cwd;
    if (has(flags, "c")) {
        std::string kind = has(flags, "z") ? "gz" : has(flags, "J") ? "xz" : has(flags, "j") ? "bz2" : "tar";
        auto ar = std::make_shared<Archive>();
        ar->kind = kind;
        for (auto& nm : names) {
            NodeP src = fs.lookup(!cdir ? abs(nm) : base + "/" + nm);
            if (!src) return e("tar.no_such", {{"path", nm}});
            ar->entries.set(py::basename(py::rstrip(nm, "/")), src->clone());
        }
        if (!can_write_dir(py::dirname(abs(*fname)))) throw Unsupported("tar create denied");
        fs.put(abs(*fname));
        fs.lookup(abs(*fname))->archive = ar;
        return R(0);
    }
    NodeP n = fs.lookup(abs(*fname));
    if (!n) return e("tar.no_file", {{"file", *fname}});
    std::string want = has(flags, "z") ? "gz" : has(flags, "J") ? "xz" : has(flags, "j") ? "bz2" : "";
    if (!n->archive || n->archive->kind == "zip" || (!want.empty() && want != n->archive->kind)) {
        if (want == "xz" || want == "bz2") throw Unsupported("tar J/j mismatch");
        return want == "gz" ? e("tar.not_gzip", {{"file", *fname}}) : e("tar.not_tar", {{"file", *fname}});
    }
    if (has(flags, "t")) {
        std::string out;
        for (auto& [k, _] : n->archive->entries) out += k + "/\n";
        return R(0, out);
    }
    NodeP b = fs.lookup(base);
    if (!b) throw Unsupported("tar -C missing dir");
    for (auto& [nm, node] : n->archive->entries) b->children.set(nm, node->clone());
    return R(0);
}

R Sim::c_zip(const Strs& a) {
    Strs paths;
    for (auto& x : a) if (!starts(x, "-")) paths.push_back(x);
    if (paths.size() < 2) throw Unsupported("zip args");
    std::string out = py::ends(paths[0], ".zip") ? paths[0] : paths[0] + ".zip";
    auto ar = std::make_shared<Archive>();
    ar->kind = "zip";
    for (size_t k = 1; k < paths.size(); k++) {
        NodeP n = fs.lookup(abs(paths[k]));
        if (!n) return e("zip.no_file", {{"path", paths[k]}, {"out", out}});
        ar->entries.set(py::basename(py::rstrip(paths[k], "/")), n->clone());
    }
    fs.put(abs(out));
    fs.lookup(abs(out))->archive = ar;
    return R(0);
}

R Sim::c_unzip(const Strs& a) {
    std::optional<std::string> dest;
    Strs a2 = a;
    if (auto it = std::find(a2.begin(), a2.end(), "-d"); it != a2.end()) {
        if (it + 1 == a2.end()) throw std::logic_error("IndexError");
        dest = *(it + 1);
        a2.erase(it, it + 2);
    }
    Strs files;
    for (auto& x : a2) if (!starts(x, "-")) files.push_back(x);
    if (files.size() != 1) throw Unsupported("unzip args");
    const std::string& f = files[0];
    NodeP n = fs.lookup(abs(f));
    if (!n) n = fs.lookup(abs(f + ".zip"));
    if (!n) return e("unzip.no_file", {{"file", f}});
    if (!n->archive || n->archive->kind != "zip") return e("unzip.not_zip", {{"file", f}});
    std::string base = dest ? abs(*dest) : cwd;
    fs.mkdir(base);
    for (auto& [nm, node] : n->archive->entries) fs.lookup(base)->children.set(nm, node->clone());
    return R(0);
}

std::pair<std::optional<bool>, std::string> Sim::download(const std::string& url, const std::optional<std::string>& out) {
    static const std::regex re(R"(https?://([^/]+)/?(.*)$)");
    std::smatch m;
    if (!std::regex_match(url, m, std::regex(R"(https?://([^/]+)/?([^\n]*))"))) throw Unsupported("url");
    std::string host = m[1], path = m[2];
    std::string base = py::basename(py::split(path, "?")[0]);
    NodeP src = !base.empty() ? fs.lookup("/srv/dl/" + base) : nullptr;
    if (!src) return {std::nullopt, host};
    std::string dst = abs(out && !out->empty() ? *out : base);
    NodeP d = fs.lookup(dst);
    if (d && d->kind == 'd') dst = dst + "/" + base;
    fs.lookup(py::dirname(dst))->children.set(py::basename(dst), src->clone());
    return {true, host};
}

R Sim::c_wget(const Strs& a) {
    std::optional<std::string> out;
    Strs urls;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i] == "-O" || a[i] == "--output-document") out = a.at(++i);
        else if (a[i] == "-P" || a[i] == "--directory-prefix" || a[i] == "-t" || a[i] == "--tries" || a[i] == "-T") i++;
        else if (!starts(a[i], "-")) urls.push_back(a[i]);
    }
    if (urls.size() != 1) throw Unsupported("wget urls");
    auto [ok, host] = download(urls[0], out);
    return ok ? R(0) : e("wget.dns", {{"url", urls[0]}, {"host", host}, {"ts", "2026-01-01 00:00:00"}});
}

R Sim::c_curl(const Strs& a) {
    std::optional<std::string> out;
    Strs urls;
    bool rname = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& x = a[i];
        if (x == "-o" || x == "--output") out = a.at(++i);
        else if (x == "-H" || x == "-X" || x == "-d" || x == "--data" || x == "-u" || x == "-A" || x == "--retry") i++;
        else if (x == "--remote-name" || (starts(x, "-") && !starts(x, "--") && has(x, "O"))) rname = true;
        else if (!starts(x, "-")) urls.push_back(x);
    }
    if (urls.size() != 1) throw Unsupported("curl urls");
    if (out || rname) {
        auto [ok, host] = download(urls[0], out);
        return ok ? R(0) : curl_dns(a, host);
    }
    std::smatch m;
    if (!std::regex_search(urls[0], m, std::regex(R"(^https?://([^/]+))"))) throw Unsupported("curl url");
    if (fs.lookup("/srv/dl/" + py::basename(urls[0]))) throw Unsupported("curl to stdout of fixture");
    return curl_dns(a, m[1]);
}

R Sim::curl_dns(const Strs& a, const std::string& host) {
    R r = e("curl.dns", {{"host", host}});
    bool silent = false;
    for (auto& x : a) silent = silent || (starts(x, "-") && !starts(x, "--") && has(x, "s"));
    if (silent && has(r.err, "curl:")) {
        auto ls = splitlines(r.err);
        if (ls.empty()) throw std::logic_error("IndexError");
        r.err = "curl:" + py::split(ls.back(), "curl:").back() + "\n";
    }
    return r;
}

// ---------------------------------------------------------------- python / pip / venv
bool Sim::mod_installed(const std::string& mod, const std::optional<std::string>& vn) const {
    const Strs& std_mods = fixtures().stdlib_modules;
    if (std::binary_search(std_mods.begin(), std_mods.end(), mod)) return true;
    if (vn) return fs.lookup(py_site(*vn) + "/" + mod) != nullptr;
    return sys_pkgs.count(mod) > 0;
}

R Sim::c_python(const Strs& a) { return python(a, venv, "python"); }
R Sim::c_python3(const Strs& a) { return python(a, venv, "python3"); }

R Sim::venv_tool(const std::string& c, const Strs& a, const std::string& vn, const std::string& argv0) {
    if (starts(c, "python")) return python(a, vn, argv0.empty() ? c : argv0);
    if (starts(c, "pip")) return pip(a, vn);
    v = true;
    return R(0, "ok\n");
}

R Sim::python(const Strs& a, const std::optional<std::string>& vn, const std::string& py_) {
    if (!a.empty() && (a[0] == "--version" || a[0] == "-V")) return R(0, "Python 3.12.3\n");
    if (!a.empty() && a[0] == "-m") {
        const std::string& mod = a.at(1);
        Strs rest(a.begin() + 2, a.end());
        if (mod == "venv") return make_venv(rest);
        if (mod == "pip") return pip(rest, vn);
        if (mod == "http.server") {
            long port = !rest.empty() && py::isdigit(rest[0]) ? py::to_int(rest[0]) : 8000;
            if (ports.count((int)port)) return e("python.port_in_use", {{"port", std::to_string(port)}, {"py", py_}});
            std::string p = std::to_string(port);
            return R(130, "Serving HTTP on 0.0.0.0 port " + p + " (http://0.0.0.0:" + p + "/) ...\n", "\nKeyboard interrupt received, exiting.\n", true);
        }
        if (mod_installed(py::split(mod, ".")[0], vn)) return R(0, "ok\n");
        return e("python.no_module_m", {{"module", mod}, {"py", py_}});
    }
    if (a.empty() || starts(a[0], "-")) throw Unsupported("python args");
    const std::string& f = a[0];
    NodeP n = fs.lookup(abs(f));
    if (!n || n->kind != 'f') return !n ? e("python.no_file", {{"path", abs(f)}, {"py", py_}}) : R(2, "", py_ + ": can't find '__main__' module in '" + abs(f) + "'\n");
    static const std::regex imp(R"(\s*(?:import|from)\s+([A-Za-z_]\w*))");
    long lineno = 0;
    for (auto& line : splitlines(n->content)) {
        lineno++;
        std::smatch m;
        if (std::regex_search(line, m, imp) && m.position(0) == 0) {
            std::string mod = m[1];
            std::string dir = py::dirname(abs(f));
            bool local = fs.lookup(dir + "/" + mod + ".py") || fs.lookup(dir + "/" + mod);
            if (!local && !mod_installed(mod, vn))
                return e("python.no_module", {{"file", abs(f)}, {"lineno", std::to_string(lineno)}, {"src", py::strip_ws(line)}, {"module", mod}});
        }
    }
    return R(0, has(n->content, "print") ? "ok\n" : "");
}

R Sim::make_venv(const Strs& rest) {
    Strs dirs;
    for (auto& x : rest) if (!starts(x, "-")) dirs.push_back(x);
    if (dirs.size() != 1) throw Unsupported("venv args");
    std::string d = abs(dirs[0]), par = py::dirname(d);
    if (!fs.lookup(par) || !can_write_dir(par)) throw Unsupported("venv parent");
    NodeP vn = fs.mkdir(d);
    if (has(rest, "--clear")) vn->children.clear();
    auto dir_node = [] { return std::make_shared<Node>('d', "", 0755); };
    if (!vn->children.contains("bin")) vn->children.set("bin", dir_node());
    NodeP b = *vn->children.find("bin");
    for (const char* name : {"python", "python3", "python3.12"}) b->children.set(name, std::make_shared<Node>('l', "", 0644, "dev", "/usr/bin/python3"));
    for (const char* f : {"Activate.ps1", "activate.csh", "activate.fish", "pip", "pip3", "pip3.12"}) b->children.set(f, std::make_shared<Node>('f', "", 0755));
    b->children.set("activate", std::make_shared<Node>('f', "# venv-activate:" + d + "\n", 0644));
    if (!vn->children.contains("include")) vn->children.set("include", dir_node());
    vn->children.set("lib64", std::make_shared<Node>('l', "", 0644, "dev", "lib"));
    vn->children.set("pyvenv.cfg", std::make_shared<Node>('f', "home = /usr/bin\n"));
    fs.mkdir(d + "/lib/python3.12/site-packages");
    fs.lookup(d + "/lib/python3.12/site-packages")->children.set("pip", dir_node());
    return R(0);
}

R Sim::c_pip(const Strs& a) { return pip(a, venv); }

static std::string pip_name(const std::string& s) {                                          // re.split(r"[=<>~! ;\[]", s)[0]
    return s.substr(0, s.find_first_of("=<>~! ;["));
}

R Sim::pip(const Strs& a, const std::optional<std::string>& vn) {
    if (a.empty()) throw Unsupported("pip args");
    if (a[0] == "--version" || a[0] == "list" || a[0] == "freeze" || a[0] == "show" || a[0] == "check") return R(0);
    if (a[0] != "install") throw Unsupported("pip " + a[0]);
    Strs flags;
    for (size_t i = 1; i < a.size(); i++) if (starts(a[i], "-")) flags.push_back(a[i]);
    bool venv_sys = false;
    if (has(flags, "--break-system-packages") && !vn) venv_sys = true;
    else if (!vn) return e("pip.external");
    Strs pkgs;
    for (size_t i = 1; i < a.size(); i++) {
        if (a[i] == "-r") {
            NodeP n = fs.lookup(abs(a.at(i + 1)));
            if (!n) return e("pip.no_req", {{"path", a[i + 1]}});
            for (auto& l : splitlines(n->content)) if (!blank(l) && !starts(l, "#")) pkgs.push_back(pip_name(py::strip_ws(l)));
            i++;
        } else if (a[i] == "-e" || a[i] == "--editable" || a[i] == "-c" || a[i] == "-i" || a[i] == "--index-url" || a[i] == "-f" || a[i] == "--find-links" || a[i] == "--target" || a[i] == "-t") {
            throw Unsupported("pip flag");
        } else if (!starts(a[i], "-")) {
            pkgs.push_back(pip_name(a[i]));
        }
    }
    if (pkgs.empty() && !has(a, "-r")) throw Unsupported("pip install nothing");
    auto norm_of = [](const std::string& p) { return py::replace(py::lower(p), "_", "-"); };
    for (auto& p : pkgs) if (!fixtures().pip_map.count(norm_of(p))) return e("pip.no_dist", {{"pkg", p}});
    for (auto& p : pkgs) {
        std::string norm = norm_of(p), mod = fixtures().pip_map.at(norm);
        if (venv_sys) { sys_pkgs.insert(mod); continue; }
        NodeP sp = fs.lookup(py_site(*vn));
        sp->children.set(mod, std::make_shared<Node>('d', "", 0755));
        sp->children.set(py::replace(norm, "-", "_") + "-1.0.0.dist-info", std::make_shared<Node>('d', "", 0755));
        if (py::has(fixtures().console_scripts, norm)) fs.lookup(*vn + "/bin")->children.set(norm, std::make_shared<Node>('f', "", 0755));
    }
    return R(0, "");
}

// ---------------------------------------------------------------- node / npm
R Sim::c_node(const Strs& a) {
    Strs f;
    for (auto& x : a) if (!starts(x, "-")) f.push_back(x);
    if (f.empty()) throw Unsupported("node repl");
    NodeP n = fs.lookup(abs(f[0]));
    if (!n) return e("node.no_module", {{"path", abs(f[0])}, {"file", f[0]}});
    static const std::regex mk(R"(mkdirSync\('([^']+)')"), wf(R"(writeFileSync\('([^']+)')");
    const std::string content = n->content;
    for (auto it = std::sregex_iterator(content.begin(), content.end(), mk); it != std::sregex_iterator(); ++it) fs.mkdir(abs((*it)[1]));
    for (auto it = std::sregex_iterator(content.begin(), content.end(), wf); it != std::sregex_iterator(); ++it) write_file(abs((*it)[1]), "//");
    return R(0, has(content, "hello") ? "hello\n" : has(content, "ok") ? "ok\n" : "");
}

std::optional<ordered_json> Sim::pkg_json() const {
    NodeP n = fs.lookup(cwd + "/package.json");
    if (!n || n->kind != 'f') return std::nullopt;
    return ordered_json::parse(n->content);
}

R Sim::c_npm(const Strs& a) {
    if (a.empty()) throw Unsupported("npm bare");
    fs.mkdir(HOME + "/.npm");
    const std::string& sub = a[0];
    Strs rest(a.begin() + 1, a.end());
    if (sub == "init") {
        if (!has(rest, "-y") && !has(rest, "--yes")) throw Unsupported("npm init interactive");
        ordered_json pj = {{"name", py::lower(py::basename(cwd))}, {"version", "1.0.0"}, {"description", ""}, {"main", "index.js"},
                           {"scripts", {{"test", "echo \"Error: no test specified\" && exit 1"}}}, {"keywords", ordered_json::array()}, {"author", ""}, {"license", "ISC"}};
        write_file(cwd + "/package.json", py::json_dumps(pj, 2) + "\n");
        return R(0);
    }
    if (sub == "install" || sub == "i" || sub == "add") {
        if (has(rest, "-g") || has(rest, "--global")) throw Unsupported("npm -g");
        auto pjo = pkg_json();
        if (!pjo) {
            if (!fs.lookup(cwd + "/package-lock.json")) write_file(cwd + "/package-lock.json", "{}");
            return e("npm.no_package_json", {{"ts", TS}});
        }
        ordered_json& pj = *pjo;
        Strs pk;
        for (auto& x : rest) if (!starts(x, "-")) pk.push_back(!starts(x, "@") ? py::split(x, "@")[0] : x);
        Strs want = pk;
        if (want.empty()) {
            for (const char* sect : {"dependencies", "devDependencies"})
                if (pj.contains(sect)) for (auto& [k, _] : pj[sect].items()) want.push_back(k);
        }
        for (auto& w : want) if (!py::has(fixtures().npm_pkgs, w)) return e("npm.network", {{"pkg", w}, {"ts", TS}});
        for (auto& w : want) fs.mkdir(cwd + "/node_modules/" + w);
        bool dev = has(rest, "-D") || has(rest, "--save-dev");
        for (auto& w : pk) pj[dev ? "devDependencies" : "dependencies"][w] = "^1.0.0";
        if (!pk.empty()) write_file(cwd + "/package.json", py::json_dumps(pj, 2) + "\n");
        ordered_json lock = {{"name", pj.contains("name") ? pj["name"] : ordered_json("x")}, {"lockfileVersion", 3}};
        write_file(cwd + "/package-lock.json", py::json_dumps(lock));
        write_file(cwd + "/node_modules/.package-lock.json", "{}");
        return R(0, "\nadded " + std::to_string(want.size()) + " packages, and audited " + std::to_string(want.size() + 1) + " packages in 1s\n\nfound 0 vulnerabilities\n");
    }
    if (sub == "run" || sub == "start" || sub == "test" || sub == "run-script" || sub == "t" || sub == "build") {
        std::string script = (sub == "run" || sub == "run-script") && !rest.empty() ? rest[0] : (sub == "t" ? "test" : sub);
        auto pjo = pkg_json();
        if (!pjo) return e("npm.run_no_package_json", {{"ts", TS}});
        std::optional<std::string> cmd;
        if (pjo->contains("scripts") && (*pjo)["scripts"].contains(script)) cmd = (*pjo)["scripts"][script].get<std::string>();
        if (!cmd) {
            if (script == "start" && fs.lookup(cwd + "/server.js")) cmd = "node server.js";
            else return e("npm.missing_script", {{"script", script}, {"ts", TS}});
        }
        R r = run(*cmd);
        v = true;
        if (r.code && !r.long_) r = R(r.code, r.out, script == "test" ? r.err + "npm ERR! Test failed.  See above for more details.\n" : r.err);
        return r;
    }
    throw Unsupported("npm " + sub);
}

// ---------------------------------------------------------------- build tools
R Sim::c_gcc(const Strs& a) {
    std::optional<std::string> out;
    Strs srcs;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i] == "-o") out = a.at(++i);
        else if (!starts(a[i], "-")) srcs.push_back(a[i]);
    }
    if (srcs.empty()) return e("gcc.no_input");
    for (auto& s : srcs) if (!fs.lookup(abs(s))) return e("gcc.no_file", {{"file", s}});
    fs.put(abs(out && !out->empty() ? *out : "a.out"), "<elf>", 0755);
    return R(0);
}

namespace {
struct Rules {
    OMap<std::pair<Strs, Strs>> rules;
    OMap<std::string> vars;
    std::set<std::string> phony;
};
Rules makefile_rules(const std::string& text) {
    static const std::regex var_re(R"((\w+)\s*=\s*(.*))"), rule_re(R"(([\w./-]+)\s*:\s*(.*))");
    Rules r;
    std::string cur;
    for (auto& l : splitlines(text)) {
        std::smatch m;
        if (starts(l, "\t") && !cur.empty()) r.rules[cur].second.push_back(l.substr(1));
        else if (std::regex_search(l, m, var_re) && m.position(0) == 0) r.vars.set(m[1], m[2]);
        else if (starts(l, ".PHONY:")) { for (auto& p : py::split_ws(l.substr(l.find(':') + 1))) r.phony.insert(p); }
        else if (std::regex_search(l, m, rule_re) && m.position(0) == 0) { cur = m[1]; r.rules.set(cur, {py::split_ws(m[2]), {}}); }
    }
    return r;
}
}  // namespace

R Sim::c_make(const Strs& a) {
    Strs tgts;
    for (auto& x : a) if (!starts(x, "-")) tgts.push_back(x);
    NodeP mk = fs.lookup(cwd + "/Makefile");
    if (!mk) mk = fs.lookup(cwd + "/makefile");
    if (!mk) return tgts.empty() ? e("make.no_makefile") : e("make.no_rule", {{"target", tgts[0]}});
    if (starts(mk->content, "# cmake")) {
        fs.put(cwd + "/app", "<elf>", 0755);
        return R(0, "[100%] Built target app\n");
    }
    Rules rl = makefile_rules(mk->content);
    Strs out;
    std::optional<R> err;
    // build(t, top): nullopt = failed (err set), false = nothing done, true = something was built
    std::function<std::optional<bool>(const std::string&, const std::optional<std::string>&)> build = [&](const std::string& t, const std::optional<std::string>& top) -> std::optional<bool> {
        auto* rule = rl.rules.find(t);
        if (!rule) {
            if (fs.lookup(abs(t))) return false;
            err = e("make.no_rule_needed", {{"target", t}, {"parent", top ? *top : "None"}});
            return std::nullopt;
        }
        auto [deps, recipe] = *rule;
        bool did = false;
        for (auto& d : deps) {
            auto r = build(d, t);
            if (!r) return std::nullopt;
            did = did || *r;
        }
        bool exists = fs.lookup(abs(t)) != nullptr;
        if (rl.phony.count(t) || !exists) {
            if (recipe.empty() && rl.phony.count(t)) return did;
            for (std::string line : recipe) {
                for (auto& [k, val] : rl.vars) line = py::replace(line, "$(" + k + ")", val);
                out.push_back(line + "\n");
                R r = run(py::lstrip(line, "@-"));
                out.push_back(r.out);
                if (r.code) { err = R(2, cat(out), r.err + "make: *** [Makefile:1: " + t + "] Error " + std::to_string(r.code) + "\n"); return std::nullopt; }
            }
            return true;
        }
        return did;
    };
    std::string target = !tgts.empty() ? tgts[0] : (rl.rules.empty() ? "" : rl.rules.begin()->first);
    if (target.empty()) return e("make.no_makefile");
    auto res = build(target, std::nullopt);
    if (!res) return *err;
    if (!*res) out.push_back(!rl.phony.count(target) ? "make: '" + target + "' is up to date.\n" : "make: Nothing to be done for '" + target + "'.\n");
    return R(0, cat(out));
}

R Sim::c_cmake(const Strs& a) {
    if (has(a, "--build")) {
        const std::string& d = a.at(std::find(a.begin(), a.end(), "--build") - a.begin() + 1);
        NodeP n = fs.lookup(abs(d));
        if (!n || n->kind != 'd') return e("cmake.build_nodir", {{"dir", abs(d)}});
        if (!n->children.contains("Makefile")) return e("cmake.build_nocache", {{"dir", abs(d)}});
        fs.put(abs(d) + "/app", "<elf>", 0755);
        return R(0, "[100%] Built target app\n");
    }
    std::optional<std::string> src, build;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i] == "-S") src = a.at(++i);
        else if (a[i] == "-B") build = a.at(++i);
        else if (starts(a[i], "-D") || a[i] == "-G") { if (a[i] == "-G") i++; }
        else if (!starts(a[i], "-")) src = a[i];
    }
    std::string s = abs(src ? *src : ".");
    std::string bld;
    if (!build) bld = ".";
    else { bld = *build; if (!src) src = "."; }
    if (!fs.lookup(s + "/CMakeLists.txt")) {
        if (src) return e("cmake.no_source", {{"src", s}});
        if (!a.empty() && (a.back() == "." || a.back() == "..")) return e(a.back() == "." ? "cmake.no_source_dot" : "cmake.no_source_up", {{"src", s}});
        throw Unsupported("cmake no source form");
    }
    std::string b = abs(bld);
    fs.mkdir(b);
    NodeP bn = fs.lookup(b);
    bn->children.set("CMakeCache.txt", std::make_shared<Node>('f'));
    bn->children.set("CMakeFiles", std::make_shared<Node>('d', "", 0755));
    bn->children.set("Makefile", std::make_shared<Node>('f', "# cmake\n# src=" + s + "\n"));
    bn->children.set("cmake_install.cmake", std::make_shared<Node>('f'));
    return R(0, "-- Configuring done\n-- Generating done\n");
}

R Sim::c_cargo(const Strs& a) {
    if (a.empty()) throw Unsupported("cargo bare");
    const std::string& sub = a[0];
    Strs rest;
    for (size_t i = 1; i < a.size(); i++) if (!starts(a[i], "-")) rest.push_back(a[i]);
    if (sub == "new" || sub == "init") {
        std::string name = !rest.empty() ? rest[0] : py::basename(cwd);
        std::string d = sub == "new" ? abs(rest.at(0)) : cwd;
        if (sub == "new" && fs.lookup(d)) return e("cargo.exists", {{"path", d}, {"name", name}});
        fs.mkdir(d);
        auto files = project_files("rust", name);
        for (const char* p : {"Cargo.toml", "src/main.rs"})
            for (auto& [fp, c] : files) if (fp == p) fs.put(d + "/" + p, c);
        if (!find_repo(*this, d).second) {
            init_repo(*this, d, "master");
            fs.put(d + "/.gitignore", "/target\n");
        }
        return R(0, "", "     Created binary (application) `" + name + "` package\n");
    }
    if (sub == "build" || sub == "run" || sub == "test" || sub == "check" || sub == "clean") {
        std::string p = cwd;
        while (p != "/" && !fs.lookup(p + "/Cargo.toml")) p = py::dirname(p);
        if (p == "/") return e("cargo.no_manifest");
        if (sub == "clean") {
            auto [par, _] = fs.parent(p + "/target");
            par->children.erase("target");
            return R(0);
        }
        fs.mkdir(HOME + "/.cargo");
        fs.mkdir(p + "/target/debug");
        fs.lookup(p + "/target")->children.set("CACHEDIR.TAG", std::make_shared<Node>('f'));
        fs.put(p + "/Cargo.lock", "# lock\n");
        return R(0, sub == "run" ? "hi\n" : "");
    }
    throw Unsupported("cargo " + sub);
}

// ---------------------------------------------------------------- setup helpers (mirror docker/bin/fx_*)
R Sim::c_fx_remote(const Strs& a) {
    fx_remote(*this, a.at(0), a.size() > 1 ? a[1] : "docs", Strs(a.begin() + std::min<size_t>(2, a.size()), a.end()));
    return R(0);
}

R Sim::c_fx_archive(const Strs& a) {
    const std::string& fn = a.at(0);
    std::string lang = a.size() > 1 ? a[1] : "docs", top = fn, kind = "tar";
    for (auto& [ext, k] : std::vector<std::pair<std::string, std::string>>{{".tar.gz", "gz"}, {".tgz", "gz"}, {".tar.xz", "xz"}, {".tar.bz2", "bz2"}, {".zip", "zip"}})
        if (py::ends(fn, ext)) { top = fn.substr(0, fn.size() - ext.size()); kind = k; }
    NodeP rootn = std::make_shared<Node>('d', "", 0755);
    for (auto& [p, c] : project_files(lang, top)) {
        NodeP d = rootn;
        Strs parts = py::split(p, "/");
        for (size_t k = 0; k + 1 < parts.size(); k++) {
            if (!d->children.contains(parts[k])) d->children.set(parts[k], std::make_shared<Node>('d', "", 0755));
            d = *d->children.find(parts[k]);
        }
        d->children.set(parts.back(), std::make_shared<Node>('f', c));
    }
    fs.put("/srv/dl/" + fn);
    auto ar = std::make_shared<Archive>();
    ar->kind = kind;
    ar->entries.set(top, rootn);
    fs.lookup("/srv/dl/" + fn)->archive = ar;
    return R(0);
}

R Sim::c_fx_project(const Strs& a) {
    std::string d = abs(a.at(0)), lang = a.size() > 1 ? a[1] : "docs";
    for (auto& [p, c] : project_files(lang, py::basename(d))) fs.put(d + "/" + p, c);
    if (a.size() > 2 && py::has(Strs(a.begin() + 2, a.end()), "git")) {
        RepoP repo = init_repo(*this, d);
        commit_all_files(*this, d, *repo, "Initial commit");
    }
    return R(0);
}

R Sim::c_fx_bare(const Strs& a) {
    init_repo(*this, "/srv/git/" + a.at(0) + ".git", "main", true);
    return R(0);
}

R Sim::c_pnpm(const Strs& a) {
    v = false;
    return c_npm(npm_equiv(a));
}

R Sim::c_fx_port(const Strs& a) {
    ports.insert((int)py::to_int(a.at(0)));
    return R(0);
}

R Sim::c_git(const Strs& a) { return git(*this, a); }

Strs npm_equiv(const Strs& a) {
    auto tail = [&] { return Strs(a.begin() + 1, a.end()); };
    auto with = [&](Strs head, Strs rest) { head.insert(head.end(), rest.begin(), rest.end()); return head; };
    if (a.empty() || a[0] == "install" || a[0] == "i") return with({"install"}, a.empty() ? Strs{} : tail());
    if (a[0] == "add") return with({"install"}, tail());
    if (a[0] == "run") return a;
    if (a[0] == "start" || a[0] == "test" || a[0] == "build" || a[0] == "dev") return (a[0] == "build" || a[0] == "dev") ? with({"run"}, a) : a;
    throw Unsupported("pnpm/yarn form");
}

}  // namespace terllm::sim
