#include "t2c.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "quality.hpp"

namespace terllm::gen {
namespace fs = std::filesystem;

namespace {

bool word_cp(uint32_t c) { return c >= 0x80 || isalnum((int)c) || c == '_'; }          // \w: Unicode letters/digits are approximated by "any non-ASCII"

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("cannot read " + p.string());
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string substr_cp(const std::string& s, const std::vector<std::pair<size_t, uint32_t>>& v, size_t a, size_t b) {     // code points [a, b)
    size_t from = a < v.size() ? v[a].first : s.size(), to = b < v.size() ? v[b].first : s.size();
    return s.substr(from, to - from);
}

std::string clean_desc(const std::string& d0) {
    auto unbracket = [](const std::string& s, bool with_next) {                         // re.sub(r"\[(\w)\](\w)", r"\1\2") / re.sub(r"\[(\w)\]", r"\1")
        auto v = cps(s);
        std::string out;
        for (size_t k = 0; k < v.size(); k++) {
            bool hit = v[k].second == '[' && k + 2 < v.size() && word_cp(v[k + 1].second) && v[k + 2].second == ']';
            if (hit && with_next) hit = k + 3 < v.size() && word_cp(v[k + 3].second);
            if (hit) {
                out += substr_cp(s, v, k + 1, k + 2);
                if (with_next) out += substr_cp(s, v, k + 3, k + 4);
                k += with_next ? 3 : 2;
            } else {
                out += substr_cp(s, v, k, k + 1);
            }
        }
        return out;
    };
    std::string d = unbracket(unbracket(d0, true), false);
    d = py::replace(d, "`", "");
    std::string out;                                                                      // re.sub(r"\s+", " ", ...).strip()
    bool in_space = false;
    for (auto& [off, c] : cps(d)) {
        if (is_space(c)) { in_space = true; continue; }
        if (in_space) out += ' ';
        in_space = false;
        out += d.substr(off, c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4);
    }
    if (in_space) out += ' ';
    return py::strip_ws(out);
}

std::string lower_first(const std::string& d) {                                           // d[0].lower() + d[1:]
    auto v = cps(d);
    if (v.empty()) throw std::out_of_range("empty description");
    std::string first = substr_cp(d, v, 0, 1);
    return py::lower(first) + substr_cp(d, v, 1, v.size());
}

class Fill {
public:
    explicit Fill(PyRandom& r) : r_(r) {}
    Strs files, dirs;

    std::string file(const std::string& ext = "") {
        std::string n = filename(r_, ext);
        files.push_back(n);
        return n;
    }
    std::string dir() {
        std::string a = noun(r_), b = project(r_);
        std::string n = pick(r_, {a, b});
        dirs.push_back(n);
        return n;
    }
    std::string one(const std::string& ph) {
        const std::string low = py::lower(ph);
        // re.fullmatch(r"\[(-\w)\|(--[\w-]+)\]", ph)
        if (ph.size() >= 8 && ph[0] == '[' && ph[1] == '-' && word_cp((unsigned char)ph[2]) && ph[3] == '|' && ph.compare(4, 2, "--") == 0 && ph.back() == ']') {
            std::string mid = ph.substr(6, ph.size() - 7);
            bool ok = !mid.empty() && std::all_of(mid.begin(), mid.end(), [](unsigned char c) { return word_cp(c) || c == '-'; });
            if (ok) return r_.random() < 0.6 ? ph.substr(1, 2) : ph.substr(4, ph.size() - 5);
        }
        // re.search(r"\.(\w{1,5})$", ph)
        if (size_t dot = ph.rfind('.'); dot != std::string::npos) {
            std::string e = ph.substr(dot + 1);
            if (e.size() >= 1 && e.size() <= 5 && std::all_of(e.begin(), e.end(), [](unsigned char c) { return word_cp(c); })) {
                static const Strs known = {"txt", "md", "py", "js", "c", "sh", "json", "yaml", "csv"};
                if (py::has(known, e)) return file(e);
            }
        }
        if (py::has(low, "tar.gz") || py::has(low, "tgz")) { std::string a = noun(r_), b = project(r_); return pick(r_, {a, b}) + ".tar.gz"; }
        if (py::has(low, "zip")) return noun(r_) + ".zip";
        if (py::has(low, "director") || py::has(low, "folder") || py::ends(low, "/dir") || low == "dir") return dir();
        if (py::has(low, "file") || py::has(low, "path")) return file();
        {
            bool any_kw = false;
            for (const char* k : {"number", "count", "seconds", "size", "lines", "depth", "pid", "n"}) any_kw = any_kw || py::has(low, k);
            if (any_kw) {
                std::string rest = low;
                for (const char* k : {"number", "count", "seconds", "size", "lines", "depth", "pid"}) rest = py::replace(rest, k, "");
                bool alpha = false;
                for (auto& [_, c] : cps(rest)) alpha = alpha || (c < 0x80 ? isalpha((int)c) != 0 : true);
                if (!alpha) return std::to_string(r_.randrange(1, 100));
            }
        }
        if (py::has(low, "port")) return generators().at("port")(r_).dump();
        if (py::has(low, "url") || py::has(low, "http")) return "https://example.com/" + noun(r_);
        if (py::has(low, "user")) return user(r_);
        if (py::has(low, "host") || py::has(low, "domain") || py::has(low, "ip")) return pick(r_, {"example.com", "192.168.1.10", "localhost", "10.0.0.5"});
        if (py::has(low, "branch")) return branch(r_);
        if (py::has(low, "package") || py::has(low, "module")) { Strs all = pip_names(); all.insert(all.end(), npm_names().begin(), npm_names().end()); return pick(r_, all); }
        if (py::has(low, "message") || py::has(low, "text") || py::has(low, "string") || py::has(low, "pattern") || py::has(low, "regex") || py::has(low, "query") || py::has(low, "keyword")) return noun(r_);
        if (py::has(low, "version")) return version(r_);
        return noun(r_);
    }
    std::string command(const std::string& tpl) {                                       // re.sub(r"\{\{(.*?)\}\}", sub, tpl)
        std::string out;
        size_t a = 0;
        while (a < tpl.size()) {
            size_t open = tpl.find("{{", a);
            if (open == std::string::npos) break;
            size_t close = tpl.find("}}", open + 2);
            if (close == std::string::npos || tpl.find('\n', open) < close) break;
            out += tpl.substr(a, open - a);
            std::string inner = tpl.substr(open + 2, close - open - 2);
            if (py::has(inner, " ") && py::has(inner, "path/to/file")) {
                long n = r_.randrange(2, 4);
                Strs fs_;
                for (long i = 0; i < n; i++) fs_.push_back(file());
                out += py::join(fs_, " ");
            } else {
                out += one(inner);
            }
            a = close + 2;
        }
        return out + tpl.substr(a);
    }

private:
    PyRandom& r_;
};

std::string nl_phrase(PyRandom& r, const std::string& desc) {
    std::string d = clean_desc(desc);
    auto v = cps(d);
    std::string head2 = substr_cp(d, v, 0, 2);
    std::string upper2;                                                                   // d[:2].upper() != d[:2]
    for (char c : head2) upper2 += (c >= 'a' && c <= 'z') ? c - 32 : c;
    std::string low = upper2 != head2 ? lower_first(d) : d;
    std::string dl = py::lower(d);
    if (py::starts(dl, "how") || py::starts(dl, "what")) return d;
    Strs xs;
    xs.push_back(r.random() < 0.3 ? d : low);
    xs.push_back(low);
    xs.push_back("how do I " + low);
    xs.push_back("command to " + low);
    xs.push_back(low + " in the terminal");
    return pick(r, xs);
}

J context_session(PyRandom& r, const Strs& setup_files, const Strs& setup_dirs, const std::string& final_cmd, const std::string& nl, const std::string& tid, const std::string& source,
                  const J& meta) {
    std::string base = base_dir(r);
    sim::Sim sm(pick(r, {"bash", "zsh"}));
    Strs setup = {"mkdir -p " + base + " && cd " + base};
    Strs seen;
    for (auto& d : setup_dirs) if (!py::has(seen, d)) { seen.push_back(d); setup.push_back("mkdir -p " + d); }
    seen.clear();
    for (auto& f : setup_files) if (!py::has(seen, f)) { seen.push_back(f); setup.push_back("echo " + noun(r) + " > " + f); }
    {
        std::string a = noun(r);
        std::string line = "echo " + a + " > " + pick(r, {"README.md", "notes.txt", "todo.md"});
        if (r.random() < 0.5) setup.push_back(line);
    }
    for (auto& line : setup) {
        sim::R res = sm.run(line);
        if (res.code != 0) throw Discard("t2c setup failed: " + line);
    }
    J steps = J::array();
    long n = r.randint(0, 2);
    for (long i = 0; i < n; i++) steps.push_back(run_step(sm, pick(r, {"ls", "ls -la", "pwd", "ls -a"}), false, std::string("any")));
    J pre = snapshot_json(sm, final_cmd);
    pre["cmd"] = final_cmd;
    pre["exit"] = 0;
    pre["stderr"] = "";
    pre["stdout"] = "";
    pre["target"] = true;
    pre["v"] = false;
    pre["nl"] = nl;
    steps.push_back(pre);
    Strs cmds;
    for (auto& s : steps) cmds.push_back(s["cmd"].get<std::string>());
    std::string sid = blake2b_hex("(" + py::repr(setup) + ", " + py::repr(cmds) + ", " + py::repr(final_cmd) + ", " + py::repr(nl) + ", " + py::repr(sm.shell) + ")", 8);
    J out = J::object();
    out["id"] = "s-" + sid;
    out["class"] = "t2c";
    out["source"] = source;
    out["template_id"] = tid;
    out["shell"] = sm.shell;
    out["setup"] = setup;
    out["steps"] = steps;
    out["nl"] = nl;
    if (!meta.is_null() && !meta.empty()) out["meta"] = meta;
    return out;
}

}  // namespace

std::vector<TldrEx> tldr_examples(const std::string& pages) {
    std::vector<TldrEx> out;
    for (const char* plat : {"common", "linux"}) {
        std::vector<fs::path> files;
        fs::path dir = fs::path(pages) / plat;
        if (!fs::exists(dir)) continue;
        for (auto& e : fs::directory_iterator(dir)) if (e.path().extension() == ".md") files.push_back(e.path());
        std::sort(files.begin(), files.end());
        for (auto& f : files) {
            std::string page = f.stem().string(), desc;
            bool have = false;
            for (auto& line : splitlines(read_text(f))) {
                if (py::starts(line, "- ")) {
                    desc = py::strip_ws(py::rstrip(line.substr(2), ":"));
                    have = !desc.empty();
                } else if (py::starts(line, "`") && py::ends(line, "`") && have) {
                    out.push_back({page, desc, py::strip(line, "`")});
                    have = false;
                }
            }
        }
    }
    return out;
}

std::vector<Nl2Pair> nl2bash_pairs(const std::string& dir) {
    auto nl = splitlines(read_text(fs::path(dir) / "all.nl")), cm = splitlines(read_text(fs::path(dir) / "all.cm"));
    std::set<Nl2Pair> seen;
    std::vector<Nl2Pair> out;
    for (size_t i = 0; i < nl.size() && i < cm.size(); i++) {
        std::string a = py::strip_ws(nl[i]), b = cm[i];
        for (const char* tag : {"(GNU", "(BSD", "(OSX", "(Linux", "(Mac"}) {                // re.sub(r"^\((?:GNU|BSD|OSX|Linux|Mac)[^)]*\)\s*", "", a)
            if (py::starts(a, tag)) {
                size_t close = a.find(')');
                if (close != std::string::npos) {
                    std::string rest = a.substr(close + 1);
                    auto v = cps(rest);
                    size_t k = 0;
                    while (k < v.size() && is_space(v[k].second)) k++;
                    a = substr_cp(rest, v, k, v.size());
                }
                break;
            }
        }
        if (a.empty() || b.empty() || cp_len(b) > 200 || py::has(b, "\\") || seen.count({a, b})) continue;
        seen.insert({a, b});
        out.push_back({a, py::strip_ws(b)});
    }
    return out;
}

std::pair<std::set<std::string>, std::set<std::string>> valid_commands(const std::string& raw_dir, const std::string& root) {
    auto tld = tldr_examples(raw_dir + "/tldr-src/pages");
    auto nl = nl2bash_pairs(raw_dir + "/nl2bash");
    auto key = [](const std::string& c) {                                                  // re.sub(r"\{\{.*?\}\}", "x", c)
        std::string out;
        size_t a = 0;
        for (;;) {
            size_t open = c.find("{{", a);
            size_t close = open == std::string::npos ? open : c.find("}}", open + 2);
            if (close == std::string::npos) break;
            out += c.substr(a, open - a) + "x";
            a = close + 2;
        }
        return out + c.substr(a);
    };
    std::set<std::string> tl, nls;
    for (auto& e : tld) tl.insert(e.tpl);
    for (auto& p : nl) nls.insert(p.second);
    std::set<std::string> bad;
    fs::path cache = fs::path(raw_dir) / "bash_n_cache.json";
    if (fs::exists(cache)) {
        J j = J::parse(read_text(cache));
        for (auto& x : j) bad.insert(x.get<std::string>());
    } else {
        std::set<std::string> cands;
        for (auto& c : tl) cands.insert(key(c));
        for (auto& c : nls) cands.insert(key(c));
        Strs b = bash_n(Strs(cands.begin(), cands.end()), root, 6);
        bad.insert(b.begin(), b.end());
        std::ofstream(cache) << J(Strs(bad.begin(), bad.end())).dump();
    }
    std::set<std::string> ok_tl, ok_nl;
    for (auto& c : tl) if (!bad.count(key(c))) ok_tl.insert(c);
    for (auto& c : nls) if (!bad.count(c)) ok_nl.insert(c);
    return {ok_tl, ok_nl};
}

J tldr_session(const TldrEx& ex, uint64_t seed) {
    PyRandom r(seed);
    Fill f(r);
    std::string cmd = f.command(ex.tpl);
    if (py::has(cmd, "{{") || py::has(cmd, "...") || cp_len(cmd) > 180 || py::has(cmd, "\n")) throw Discard("tldr: unfilled/long");
    std::string nl = nl_phrase(r, ex.desc);
    return context_session(r, f.files, f.dirs, cmd, nl, "tldr." + ex.page, "tldr", J{{"page", ex.page}});
}

J nl2bash_session(const Nl2Pair& pair, long idx, uint64_t seed) {
    PyRandom r(seed);
    const std::string& nl = pair.first;
    const std::string& cmd = pair.second;
    auto words = py::split_ws(cmd);
    std::string prog = !words.empty() ? py::lstrip(words[0], "(") : "x";
    {
        std::string out;                                                                  // re.sub(r"\W", "_", prog) or "x"
        for (auto& [off, c] : cps(prog)) out += word_cp(c) ? prog.substr(off, c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4) : "_";
        prog = out.empty() ? "x" : out;
    }
    // re.findall(r"(?<![\w/.-])([\w.-]+\.(?:txt|md|py|sh|c|log|csv|json|conf))\b", cmd)[:3]
    Strs files;
    {
        auto isc = [](unsigned char c) { return word_cp(c) || c == '.' || c == '-'; };
        static const Strs exts = {"txt", "md", "py", "sh", "c", "log", "csv", "json", "conf"};
        size_t n = cmd.size(), pos = 0;
        while (pos < n && files.size() < 3) {
            bool found = false;
            for (size_t p = pos; p < n; p++) {
                if (p > 0 && (isc((unsigned char)cmd[p - 1]) || cmd[p - 1] == '/')) continue;
                if (!isc((unsigned char)cmd[p])) continue;
                size_t q = p;
                while (q < n && isc((unsigned char)cmd[q])) q++;
                for (size_t k = q; k-- > p + 1;) {                                         // greedy: the longest group first
                    if (cmd[k] != '.') continue;
                    bool hit = false;
                    size_t end = 0;
                    for (auto& e : exts) {
                        size_t ee = k + 1 + e.size();
                        if (cmd.compare(k + 1, e.size(), e) == 0 && (ee >= n || !word_cp((unsigned char)cmd[ee]))) { hit = true; end = ee; break; }
                    }
                    if (hit) { files.push_back(cmd.substr(p, end - p)); pos = end; found = true; break; }
                }
                if (found) break;
            }
            if (!found) break;
        }
    }
    bool low_first = r.random() < 0.5;
    return context_session(r, files, {}, cmd, low_first ? lower_first(nl) : nl, "nl2bash." + prog + "." + std::to_string(idx / 25), "nl2bash", J(nullptr));
}

}  // namespace terllm::gen
