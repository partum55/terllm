// render.py (training half), export.py and gates.py:
//   terllm-data export --version N [--cuts 2] [--p-other 0.25] [--p-io 0.5] [--keep error_fix=0.65] [--vocab MODEL.gguf]
//   terllm-data gates --version N [--tokenize 4000] [--no-bash-n] [--vocab MODEL.gguf]
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

#include "corpus.hpp"
#include "export.hpp"
#include "quality.hpp"

namespace terllm::gen {
namespace fs = std::filesystem;

namespace {

const std::set<std::string> CORE_BINS = {
    "cd", "ls", "pwd", "mkdir", "touch", "rm", "rmdir", "mv", "cp", "cat", "echo", "printf", "head", "tail", "wc", "grep", "find", "chmod", "ln", "export", "source",
    "clear", "history", "which", "tar", "unzip", "zip", "gzip", "wget", "curl", "git", "python", "python3", "pip", "pip3", "node", "npm", "npx", "make", "cmake", "gcc",
    "g++", "cargo", "bash", "sh", "zsh", "less", "file", "stat", "date", "whoami", "env", "ps", "df", "du", "sudo", "apt", "docker", "docker-compose", "kubectl", "ssh",
    "kill", "top", "tee", "sort", "uniq", "diff", "sed", "awk", "xargs", "journalctl", "scp", "pnpm", "yarn", "vim", "nano", "pytest", "black", "ruff", "mypy"};

std::string BINS_PATH = "scenarios/bins.txt";

std::string cp_slice(const std::string& s, const std::vector<std::pair<size_t, uint32_t>>& v, size_t a, size_t b) {          // code points [a, b)
    size_t from = a < v.size() ? v[a].first : s.size(), to = b < v.size() ? v[b].first : s.size();
    return s.substr(from, to - from);
}

Strs cut_points(PyRandom& rng, const std::string& cmd, long n) {
    auto v = cps(cmd);
    long len = (long)v.size();
    std::vector<long> spaces;
    for (long i = 1; i < len; i++) if (v[i - 1].second == ' ') spaces.push_back(i);
    std::vector<long> pts;
    for (long k = 0; k < n; k++) {
        if (k == 0 && rng.random() < 0.5) pts.push_back(0);
        else if (!spaces.empty() && rng.random() < 0.55) pts.push_back(rng.choice(spaces));
        else pts.push_back(rng.randrange(0, std::max<long>(len, 1)));
    }
    std::set<long> uniq;
    for (long p : pts) if (p < len) uniq.insert(p);
    Strs out;
    for (long p : uniq) out.push_back(std::to_string(p));
    return out;
}

std::optional<long> arg_cut(PyRandom& rng, const std::string& cmd) {
    auto v = cps(cmd);
    long len = (long)v.size();
    auto in_sp_slash = [&](long i) { return v[i].second == ' ' || v[i].second == '/'; };
    std::vector<long> pts;
    for (long i = 1; i < len; i++) if (in_sp_slash(i - 1)) pts.push_back(i);
    std::vector<long> second;
    for (long i = 1; i < len; i++) {
        if (in_sp_slash(i - 1)) continue;
        std::string before = cp_slice(cmd, v, 0, i), after = cp_slice(cmd, v, i, len);
        size_t sp = before.rfind(' ');
        std::string head = sp == std::string::npos ? before : before.substr(sp + 1);              // cmd[:i].rpartition(" ")[2]
        std::string tail = after.substr(0, after.find(' '));                                       // cmd[i:].partition(" ")[0]
        if (py::has(head + tail, "/")) second.push_back(i);
    }
    for (size_t k = 0; k < second.size(); k += 2) pts.push_back(second[k]);
    if (pts.empty()) return std::nullopt;
    return rng.choice(pts);
}

Strs synth_history(PyRandom& rng, const J& s, size_t i, const std::string& typed, const Bank* bank, double p_true = 0.3, double p_near = 0.3) {
    const J& st = s["steps"][i];
    Strs h;
    size_t upto = i > (size_t)HIST ? i - HIST : 0;
    for (size_t k = 0; k < upto; k++) h.push_back(s["steps"][k]["cmd"].get<std::string>());
    Strs extra;
    if (!typed.empty() && bank) {
        if (rng.random() < p_near) {
            std::vector<long> opts = {1, 1, 2};
            long k = rng.choice(opts);
            Strs like = bank->like(rng, typed, k);
            extra.insert(extra.end(), like.begin(), like.end());
        }
        if (rng.random() < p_true && st["cmd"].get<std::string>() != typed) extra.push_back(st["cmd"].get<std::string>());
        rng.shuffle(extra);
    }
    h.insert(h.end(), extra.begin(), extra.end());
    return h;
}

std::vector<J> render_step(const J& s, const std::vector<Step>& steps, size_t i, PyRandom& rng, int cuts, const Bank* bank, double p_io, const Strs& bins, double p_fs, double p_end = 0.15) {
    const J& st = s["steps"][i];
    std::string cmd = st["cmd"];
    bool io = rng.random() < p_io;
    std::string ctx = context(steps, i, io);
    std::vector<long> pts;
    for (auto& p : cut_points(rng, cmd, cuts)) pts.push_back(std::stol(p));
    if (py::has(cmd, " ") && rng.random() < 0.5) {
        if (auto a = arg_cut(rng, cmd)) { std::set<long> u(pts.begin(), pts.end()); u.insert(*a); pts.assign(u.begin(), u.end()); }
    }
    auto v = cps(cmd);
    if (rng.random() < p_end) pts.push_back((long)v.size());
    std::vector<J> out;
    for (long c : pts) {
        std::string typed = cp_slice(cmd, v, 0, c);
        Strs cands = history_cands(synth_history(rng, s, i, typed, bank), typed);
        Strs fs_list;
        if (st.contains("fs") && !st["fs"].empty() && rng.random() < p_fs) {
            const J& fsj = st["fs"];
            fs_list = fs_cands(typed, st["cwd"].get<std::string>(), [&](const std::string& k) -> std::optional<Strs> {
                auto it = fsj.find(k);
                if (it == fsj.end()) return std::nullopt;
                return it->get<Strs>();
            }, bins);
        }
        J e = J::object();
        e["prompt"] = prompt(ctx, typed, cands, fs_list);
        e["completion"] = cp_slice(cmd, v, c, v.size()) + "<|end|>";
        e["class"] = s["class"];
        e["template_id"] = s["template_id"];
        e["source"] = s["source"];
        e["kind"] = st["target"].get<bool>() ? "target" : "other";
        e["cut"] = c;
        out.push_back(std::move(e));
    }
    return out;
}

std::string split_of(const std::string& template_id) { return blake2b_int(template_id, 4) % 20 == 0 ? "val" : "train"; }

std::string read_all(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::vector<std::string> shard_files(const std::string& dir) {
    std::vector<std::string> out;
    for (auto& e : fs::directory_iterator(dir)) {
        std::string n = e.path().filename().string();
        if (n.rfind("shard-", 0) == 0 && n.size() > 10 && n.substr(n.size() - 10) == ".jsonl.zst") out.push_back(e.path().string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

struct OutFiles {                                                                                 // train-NNNNN.jsonl.zst, rolled over at `limit` compressed bytes
    OutFiles(std::string dir, std::string name, long limit = 200L << 20) : dir_(std::move(dir)), name_(std::move(name)), limit_(limit) {}
    void write(const std::string& line) {
        if (!w_ || w_->tell() >= limit_) {
            w_.reset();
            char fn[64];
            snprintf(fn, sizeof fn, "%s-%05d.jsonl.zst", name_.c_str(), n_++);
            files.push_back(fn);
            w_ = std::make_unique<ZstdWriter>(dir_ + "/" + fn);
        }
        w_->write(line);
    }
    void close() { w_.reset(); }
    Strs files;
private:
    std::string dir_, name_;
    long limit_;
    int n_ = 0;
    std::unique_ptr<ZstdWriter> w_;
};

}  // namespace

// ---------------------------------------------------------------- public pieces
void set_bins_path(const std::string& p) { BINS_PATH = p; }

const Strs& load_bins() {
    static Strs bins;
    static std::string loaded;
    if (bins.empty() || loaded != BINS_PATH) { bins = py::split_ws(read_all(BINS_PATH)); loaded = BINS_PATH; }
    return bins;
}

Strs sample_bins(PyRandom& rng, bool venv) {
    Strs xs;
    for (auto& b : load_bins()) if (CORE_BINS.count(b) || rng.random() < 0.6) xs.push_back(b);
    if (venv) for (const char* b : {"pytest", "black", "ruff", "flake8", "mypy", "uvicorn", "gunicorn", "pip", "python"}) xs.push_back(b);
    std::set<std::string> u(xs.begin(), xs.end());
    return Strs(u.begin(), u.end());
}

Bank::Bank(const Strs& cmds) {
    std::set<std::string> u;
    for (auto& c : cmds) if (cp_len(c) <= (size_t)CAND_CHARS) u.insert(c);
    xs = Strs(u.begin(), u.end());
}

Strs Bank::like(PyRandom& rng, const std::string& typed, long k) const {
    size_t i = std::lower_bound(xs.begin(), xs.end(), typed) - xs.begin(), j = i;
    while (j < xs.size() && j - i < 40 && py::starts(xs[j], typed)) j++;
    Strs pool;
    for (size_t x = i; x < j; x++) if (xs[x] != typed) pool.push_back(xs[x]);
    return rng.sample(pool, std::min<size_t>(k, pool.size()));
}

std::vector<J> render_session(const J& s, PyRandom& rng, int cuts, double p_other, const Bank* bank, double p_io, double p_fs) {
    bool venv = false;
    for (auto& st : s["steps"]) venv = venv || !st["env"].empty();
    Strs bins = sample_bins(rng, venv);
    auto steps = steps_of(s);
    std::vector<J> out;
    for (size_t i = 0; i < steps.size(); i++) {
        const J& st = s["steps"][i];
        if (st["exit"].get<int>() != 0) continue;                                                // never train on commands that failed
        if (st["target"].get<bool>() || rng.random() < p_other) {
            auto part = render_step(s, steps, i, rng, cuts, bank, p_io, bins, p_fs);
            out.insert(out.end(), part.begin(), part.end());
        }
    }
    return out;
}

// ---------------------------------------------------------------- export
int cmd_export(int argc, char** argv) {
    long version = -1, cuts = 2;
    double p_other = 0.25, p_io = 0.5;
    std::string keep_arg = "error_fix=0.65", root = ".", vocab;
    for (int i = 0; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&] { if (i + 1 >= argc) { std::cerr << "missing value for " << a << "\n"; exit(2); } return std::string(argv[++i]); };
        if (a == "--version") version = atol(next().c_str());
        else if (a == "--cuts") cuts = atol(next().c_str());
        else if (a == "--p-other") p_other = atof(next().c_str());
        else if (a == "--p-io") p_io = atof(next().c_str());
        else if (a == "--keep") keep_arg = next();
        else if (a == "--vocab") vocab = next();
        else if (a == "--root") root = next();
        else { std::cerr << "unknown argument " << a << "\n"; return 2; }
    }
    if (version < 0) { std::cerr << "usage: terllm-data export --version N [--cuts 2] [--p-other 0.25] [--p-io 0.5] [--keep class=p,...] [--vocab MODEL.gguf] [--root DIR]\n"; return 2; }
    set_bins_path(root + "/scenarios/bins.txt");
    std::map<std::string, double> keep;
    OMap<double> keep_order;
    for (auto& kv : py::split(keep_arg, ",")) {
        if (kv.empty()) continue;
        auto p = py::split(kv, "=");
        keep[p[0]] = atof(p[1].c_str());
        keep_order.set(p[0], atof(p[1].c_str()));
    }
    std::string src = root + "/data/sessions/v" + std::to_string(version), dst = root + "/data/train/v" + std::to_string(version);
    fs::create_directories(dst);
    for (auto& e : fs::directory_iterator(dst)) { std::string n = e.path().filename().string(); if (n.rfind("train-", 0) == 0 || n.rfind("val-", 0) == 0) fs::remove(e.path()); }
    std::unique_ptr<Tokenizer> tok = vocab.empty() ? nullptr : std::make_unique<Tokenizer>(vocab);
    Strs bank_cmds;
    for (auto& sh : shard_files(src)) {
        ZstdLines in(sh);
        for (std::string line; in.next(line);) {
            J s = J::parse(line);                                                          // a named object: range-for over a temporary's member would dangle
            for (auto& st : s["steps"]) if (st["exit"].get<int>() == 0) bank_cmds.push_back(st["cmd"].get<std::string>());
        }
    }
    Bank bank(bank_cmds);
    bank_cmds.clear();
    OutFiles outs_train(dst, "train"), outs_val(dst, "val");
    struct Stat { long examples = 0, tokens = 0, completion_tokens = 0; } stat_train, stat_val;
    OMap<std::pair<long, long>> by_class;
    std::vector<J> buf_train, buf_val;
    auto flush = [&](std::vector<J>& buf, OutFiles& out, Stat& st) {
        for (auto& e : buf) {
            long n = 0, c = 0;
            if (tok) { n = tok->count(e["prompt"].get<std::string>() + e["completion"].get<std::string>()); c = tok->count(e["completion"].get<std::string>()); }
            st.examples++; st.tokens += n; st.completion_tokens += c;
            auto& k = by_class[e["class"].get<std::string>()];
            k.first++; k.second += n;
            out.write(shard_line(e));
        }
        buf.clear();
    };
    for (auto& sh : shard_files(src)) {
        ZstdLines in(sh);
        for (std::string line; in.next(line);) {
            J s = J::parse(line);
            std::string sp = split_of(s["template_id"].get<std::string>());
            PyRandom rng(s["id"].get<std::string>());
            auto ex = render_session(s, rng, (int)cuts, p_other, &bank, p_io);
            auto& buf = sp == "val" ? buf_val : buf_train;
            for (auto& e : ex) {
                if (sp == "val") { buf.push_back(std::move(e)); continue; }
                auto k = keep.find(e["class"].get<std::string>());
                if (rng.random() < (k == keep.end() ? 1.0 : k->second)) buf.push_back(std::move(e));
            }
            if (buf.size() >= 20000) sp == "val" ? flush(buf_val, outs_val, stat_val) : flush(buf_train, outs_train, stat_train);
        }
    }
    flush(buf_train, outs_train, stat_train);
    flush(buf_val, outs_val, stat_val);
    outs_train.close();
    outs_val.close();
    auto stat_json = [](const Stat& s) { return J{{"examples", s.examples}, {"tokens", s.tokens}, {"completion_tokens", s.completion_tokens}}; };
    J keepj = J::object();
    for (auto& [k, v] : keep_order) keepj[k] = v;
    J pc = J::object();
    for (auto& [k, v] : by_class) pc[k] = {{"examples", v.first}, {"tokens", v.second}};
    J rep = {{"version", version}, {"cuts", cuts}, {"p_other", p_other}, {"p_io", p_io}, {"keep", keepj}, {"train", stat_json(stat_train)}, {"val", stat_json(stat_val)},
             {"total_tokens", stat_train.tokens + stat_val.tokens}, {"total_examples", stat_train.examples + stat_val.examples}, {"per_class", pc},
             {"files", {{"train", outs_train.files}, {"val", outs_val.files}}}};
    std::ofstream(dst + "/export.json") << py::json_dumps(rep, 1);
    J brief = rep;
    brief.erase("files");
    std::cout << py::json_dumps(brief, 1) << "\n";
    return 0;
}

// ---------------------------------------------------------------- gates
int cmd_gates(int argc, char** argv) {
    long version = -1, ntok = 4000;
    bool no_bash_n = false;
    std::string root = ".", vocab;
    for (int i = 0; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&] { if (i + 1 >= argc) { std::cerr << "missing value for " << a << "\n"; exit(2); } return std::string(argv[++i]); };
        if (a == "--version") version = atol(next().c_str());
        else if (a == "--tokenize") ntok = atol(next().c_str());
        else if (a == "--no-bash-n") no_bash_n = true;
        else if (a == "--vocab") vocab = next();
        else if (a == "--root") root = next();
        else { std::cerr << "unknown argument " << a << "\n"; return 2; }
    }
    if (version < 0) { std::cerr << "usage: terllm-data gates --version N [--tokenize 4000] [--no-bash-n] [--vocab MODEL.gguf] [--root DIR]\n"; return 2; }
    set_bins_path(root + "/scenarios/bins.txt");
    set_flags_path(root + "/data/harvest/flags.json");
    std::string d = root + "/data/sessions/v" + std::to_string(version);
    auto shards = shard_files(d);
    const double TEMPLATE_CAP = 0.005, PROGRAM_CAP = 0.15;

    long n = 0, dup_ids = 0, dup_exact = 0, steps_total = 0, unverified = 0, secrets = 0, flag_checked = 0, flag_bad = 0, rendered = 0;
    OMap<long> cls, src, tpl, prog, cls_targets, flag_examples, split_sessions;
    std::map<std::string, std::set<std::string>> cls_templates, split_templates;
    std::set<std::string> ids;
    std::set<Strs> exact_sets;
    std::vector<std::string> targets;
    std::vector<J> sample;
    PyRandom rng(0);
    for (auto& sh : shards) {
        ZstdLines in(sh);
        for (std::string line; in.next(line);) {
            J s = J::parse(line);
            n++;
            std::string cl = s["class"], tid = s["template_id"];
            cls[cl]++; src[s["source"].get<std::string>()]++; tpl[tid]++; cls_templates[cl].insert(tid);
            std::string sid = s["id"];
            if (ids.count(sid)) dup_ids++;
            ids.insert(sid);
            if (session_has_secret(s)) secrets++;
            Strs h;
            for (auto& c : canonical(s)) h.push_back(std::to_string(digest(c)));
            if (exact_sets.count(h)) dup_exact++;
            exact_sets.insert(h);
            std::string sp = split_of(tid);
            split_sessions[sp]++; split_templates[sp].insert(tid);
            for (auto& st : s["steps"]) {
                steps_total++;
                unverified += !st["v"].get<bool>();
                if (st["target"].get<bool>() && st["exit"].get<int>() == 0) {
                    std::string cmd = st["cmd"];
                    cls_targets[cl]++;
                    targets.push_back(cmd);
                    prog[program_of(cmd)]++;
                    if (auto bad = unknown_flags(cmd)) {
                        flag_checked++;
                        if (!bad->empty()) { flag_bad++; for (auto& b : *bad) flag_examples[program_of(cmd) + " " + b]++; }
                    }
                }
            }
            auto ex = render_session(s, rng);
            rendered += (long)ex.size();
            if (sample.size() < 20000) sample.insert(sample.end(), ex.begin(), ex.end());
        }
    }
    std::set<std::string> unique_targets(targets.begin(), targets.end());
    Strs bad_syntax;
    if (!no_bash_n) bad_syntax = bash_n(Strs(unique_targets.begin(), unique_targets.end()), root);

    auto most_common = [](const OMap<long>& m, size_t k) {                                       // Counter.most_common(k): by count, ties in insertion order
        std::vector<std::pair<std::string, long>> v(m.begin(), m.end());
        std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
        if (v.size() > k) v.resize(k);
        return v;
    };
    auto r4 = [](double x) { return std::round(x * 10000) / 10000; };
    auto top_tpl = most_common(tpl, 5);
    double tpl_share = !top_tpl.empty() && n ? (double)top_tpl[0].second / n : 0;
    auto top_prog = most_common(prog, 30);
    double prog_share = !top_prog.empty() ? (double)top_prog[0].second / std::max<size_t>(targets.size(), 1) : 0;

    J tok_info = J::object();
    if (ntok && !sample.empty() && !vocab.empty()) {
        Tokenizer tok(vocab);
        auto picked = rng.sample(sample, std::min<size_t>(ntok, sample.size()));
        std::vector<long> lens;
        for (auto& e : picked) lens.push_back(tok.count(e["prompt"].get<std::string>() + e["completion"].get<std::string>()));
        double avg = 0;
        for (long l : lens) avg += l;
        avg /= lens.size();
        tok_info = {{"sample", (long)lens.size()}, {"avg_tokens_per_example", std::round(avg * 10) / 10}, {"max_in_sample", *std::max_element(lens.begin(), lens.end())},
                    {"examples_rendered", rendered}, {"estimated_total_tokens", (long)(avg * rendered)}};
    }
    J gates = J::object();
    gates["no_duplicate_ids"] = dup_ids == 0;
    gates["no_exact_duplicates"] = dup_exact == 0;
    gates["template_cap<=0.5%"] = tpl_share <= TEMPLATE_CAP + 1e-9;
    gates["program_cap<=15%"] = prog_share <= PROGRAM_CAP;
    gates["no_secrets"] = secrets == 0;
    gates["bash_n_clean"] = no_bash_n ? J(nullptr) : J(bad_syntax.empty());
    bool shared = false;
    for (auto& t : split_templates["train"]) shared = shared || split_templates["val"].count(t);
    gates["val_split_by_template"] = !shared;
    bool passed = true;
    for (auto& [k, v] : gates.items()) if (!v.is_null() && !v.get<bool>()) passed = false;

    // n-gram stats of the target commands (str.split(), tuples of words)
    J ngram = J::object();
    for (int g = 1; g <= 3; g++) {
        long tot = 0;
        std::set<Strs> seen;
        for (auto& c : targets) {
            auto w = py::split_ws(c);
            for (long i = 0; i + g <= (long)w.size(); i++) { seen.insert(Strs(w.begin() + i, w.begin() + i + g)); tot++; }
        }
        ngram["distinct_" + std::to_string(g) + "gram"] = {{"distinct", (long)seen.size()}, {"total", tot}, {"ratio", r4((double)seen.size() / std::max<long>(tot, 1))}};
    }
    std::string commit;
    if (FILE* p = popen(("git -C '" + root + "' rev-parse HEAD 2>/dev/null").c_str(), "r")) { char b[128]; if (fgets(b, sizeof b, p)) commit = py::strip_ws(b); pclose(p); }
    J val_rep = J::object();
    if (fs::exists(root + "/data/validate/report.json")) val_rep = J::parse(read_all(root + "/data/validate/report.json"));
    auto vget = [&](const char* k) { return val_rep.contains(k) ? val_rep[k] : J(nullptr); };

    J per_class = J::object();
    for (auto& [c, cnt] : cls) per_class[c] = {{"sessions", cnt}, {"share", r4((double)cnt / n)}, {"target_steps", cls_targets.find(c) ? *cls_targets.find(c) : 0}, {"templates", (long)cls_templates[c].size()}};
    J per_source = J::object();
    for (auto& [k, v] : src) per_source[k] = v;
    J top_t = J::array();
    for (auto& [t, c] : top_tpl) top_t.push_back(J::array({t, c, r4((double)c / n)}));
    J top_p = J::array();
    for (auto& [p, c] : top_prog) top_p.push_back(J::array({p, c, r4((double)c / std::max<size_t>(targets.size(), 1))}));
    J top_unknown = J::array();
    for (auto& [k, c] : most_common(flag_examples, 15)) top_unknown.push_back(J::array({k, c}));
    J target_commands = {{"total", (long)targets.size()}, {"unique", (long)unique_targets.size()}, {"unique_ratio", r4((double)unique_targets.size() / std::max<size_t>(targets.size(), 1))}};
    for (auto& [k, v] : ngram.items()) target_commands[k] = v;
    Strs shard_names;
    for (auto& s : shards) shard_names.push_back(fs::path(s).filename().string());
    Strs bad_head(bad_syntax.begin(), bad_syntax.begin() + std::min<size_t>(20, bad_syntax.size()));
    auto sess = [&](const char* k) { auto* v = split_sessions.find(k); return v ? *v : 0L; };
    J manifest = J::object();
    manifest["version"] = version;
    manifest["generator_commit"] = commit;
    manifest["sessions"] = n;
    manifest["shards"] = shard_names;
    manifest["per_class"] = per_class;
    manifest["per_source"] = per_source;
    manifest["templates"] = (long)tpl.size();
    manifest["top_templates"] = top_t;
    manifest["target_commands"] = target_commands;
    manifest["top30_programs"] = top_p;
    manifest["distinct_programs"] = (long)prog.size();
    manifest["unverified_steps_share"] = r4((double)unverified / std::max<long>(steps_total, 1));
    manifest["flags"] = {{"checked_targets", flag_checked}, {"with_unknown_flag", flag_bad}, {"rate", r4((double)flag_bad / std::max<long>(flag_checked, 1))}, {"top_unknown", top_unknown}};
    manifest["bash_n_failures"] = bad_head;
    manifest["secret_sessions"] = secrets;
    manifest["exact_dup_sessions"] = dup_exact;
    manifest["split"] = {{"train_sessions", sess("train")}, {"val_sessions", sess("val")}, {"train_templates", (long)split_templates["train"].size()},
                         {"val_templates", (long)split_templates["val"].size()}};
    manifest["tokens"] = tok_info;
    manifest["simulator_agreement"] = {{"step", vget("step_agreement")}, {"session", vget("session_agreement")}, {"sessions_replayed", vget("sessions")}, {"opaque_steps_excluded", vget("excluded_opaque_steps")}};
    manifest["gates"] = gates;
    manifest["gates_passed"] = passed;
    std::ofstream(d + "/manifest.json") << py::json_dumps(manifest, 1, false);
    J brief = J::object();
    for (const char* k : {"sessions", "per_class", "target_commands", "unverified_steps_share", "tokens", "gates", "gates_passed"}) brief[k] = manifest[k];
    std::cout << py::json_dumps(brief, 1, false) << "\n";
    std::cout << "top templates: " << top_t.dump() << "\n";
    std::cout << "flags: " << manifest["flags"].dump() << "\n";
    std::cout << "bash -n failures: " << J(Strs(bad_syntax.begin(), bad_syntax.begin() + std::min<size_t>(10, bad_syntax.size()))).dump() << "\n";
    return passed ? 0 : 1;
}

}  // namespace terllm::gen

int cmd_export(int argc, char** argv) { return terllm::gen::cmd_export(argc, argv); }
int cmd_gates(int argc, char** argv) { return terllm::gen::cmd_gates(argc, argv); }
