// build.py: plan the corpus, generate sessions per template (dedup: exact digests + MinHash LSH), write zstd JSONL shards.
//   terllm-data build --version N [--sessions 2000] [--workers 7] [--seed 1] [--cap 0.005] [--per-template 0] [--llm 0] [--append-llm 0] [--llm-per-template 6]
#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <thread>

#include "corpus.hpp"
#include "quality.hpp"
#include "t2c.hpp"

namespace terllm::gen {
namespace fs = std::filesystem;

std::string repo_path(const std::string& root, const char* rel) { return root + "/" + rel; }

std::vector<Step> steps_of(const J& s) {
    std::vector<Step> out;
    for (auto& st : s["steps"]) {
        Step x;
        x.cwd = st["cwd"];
        x.ls = st["ls"].get<Strs>();
        if (!st["git"].is_null()) {
            Git g;
            g.branch = st["git"]["branch"];
            g.upstream = st["git"]["upstream"].is_null() ? "" : st["git"]["upstream"].get<std::string>();
            g.dirty = st["git"]["dirty"].get<Strs>();
            x.git = g;
        }
        for (auto& [k, v] : st["env"].items()) x.env.push_back({k, v.get<std::string>()});
        x.cmd = st["cmd"];
        x.exit = st["exit"];
        x.stderr_ = st["stderr"];
        x.stdout_ = st["stdout"];
        if (st.contains("nl") && st["nl"].is_string()) x.nl = st["nl"];
        out.push_back(std::move(x));
    }
    return out;
}

Strs canonical(const J& s) {
    auto steps = steps_of(s);
    Strs out;
    for (size_t i = 0; i < steps.size(); i++)
        if (s["steps"][i]["target"].get<bool>() && s["steps"][i]["exit"].get<int>() == 0) out.push_back(context(steps, i, true) + "<|cmd|>" + steps[i].cmd);
    return out;
}

uint64_t digest(const std::string& text) { return blake2b_int(text, 8); }

MinHash signature(const J& s) {
    Strs toks = py::split_ws(py::join(canonical(s), " "));
    MinHash m;
    size_t n = std::max<long>((long)toks.size() - 2, 1);
    for (size_t i = 0; i < n; i++) {
        Strs w(toks.begin() + std::min(i, toks.size()), toks.begin() + std::min(i + 3, toks.size()));
        m.update(py::join(w, " "));
    }
    return m;
}

namespace {

const std::vector<std::pair<std::string, double>> CLASS_SHARE = {{"created_use", 0.14}, {"chained", 0.13}, {"error_fix", 0.22}, {"state_action", 0.15},
                                                                  {"routine", 0.13}, {"nav_noise", 0.07}, {"t2c", 0.16}, {"paths", 0.15}};
const std::vector<std::pair<std::string, double>> T2C_SPLIT = {{"seed", 0.35}, {"tldr", 0.40}, {"nl2bash", 0.25}};
const std::set<std::string> POPULAR = [] {
    const char* words = R"(git git-commit git-push git-pull git-checkout git-branch git-log git-diff git-stash git-merge git-rebase git-clone git-add git-status git-reset
ls cd cp mv rm mkdir touch cat head tail less find grep tar zip unzip curl wget ssh scp rsync docker docker-compose kubectl npm pip python node cargo make cmake gcc
chmod chown sort uniq wc sed awk xargs ps kill top df du systemctl journalctl apt tmux vim nano echo export source ln date diff tee)";
    auto v = py::split_ws(words);
    return std::set<std::string>(v.begin(), v.end());
}();

long py_round(double x) { return (long)std::nearbyint(x); }                                  // round-half-to-even like Python's round()

struct Task {
    std::string kind, tid;
    long quota;
    uint64_t seed;
};

struct Registry {
    OMap<J> seed;
    std::map<std::string, std::vector<TldrEx>> tldr;
    std::map<std::string, std::vector<std::pair<Nl2Pair, long>>> nl2bash;
};

struct Paths { std::string root, scenarios, raw; };

Registry build_registry(const Paths& p, bool need_t2c) {
    Registry reg;
    reg.seed = load_templates(p.scenarios);
    if (!need_t2c) return reg;
    auto [ok_tl, ok_nl] = valid_commands(p.raw, p.root);
    for (auto& e : tldr_examples(p.raw + "/tldr-src/pages")) if (ok_tl.count(e.tpl)) reg.tldr[e.page].push_back(e);
    std::map<std::string, std::vector<Nl2Pair>> by_prog;
    for (auto& pr : nl2bash_pairs(p.raw + "/nl2bash")) {
        if (!ok_nl.count(pr.second)) continue;
        auto w = py::split_ws(pr.second);
        std::string prog;
        if (!w.empty()) {
            std::string first = py::lstrip(w[0], "(");                                       // re.sub(r"\W", "_", w[0].lstrip("("))
            for (auto& [off, c] : cps(first)) prog += (c >= 0x80 || isalnum((int)c) || c == '_') ? first.substr(off, c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4) : "_";
        } else prog = "x";
        by_prog[prog].push_back(pr);
    }
    for (auto& [prog, ps] : by_prog)
        for (size_t k = 0; k < ps.size(); k += 25) {
            auto& bucket = reg.nl2bash["nl2bash." + prog + "." + std::to_string(k / 25)];
            for (size_t j = 0; j < 25 && k + j < ps.size(); j++) bucket.push_back({ps[k + j], (long)(k + j)});
        }
    return reg;
}

std::pair<std::vector<Task>, J> plan(long n, double cap, uint64_t seed, long per_template, const Registry& reg, const J& templates_by_class) {
    long cap_n = per_template ? per_template : std::max<long>(1, (long)(n * cap));
    PyRandom rng(seed);
    std::vector<Task> tasks;
    J summary = J::object();
    for (auto& [cls, share] : CLASS_SHARE) {
        long total = py_round(n * share);
        std::vector<std::pair<std::string, long>> parts;
        if (cls == "t2c") for (auto& [k, v] : T2C_SPLIT) parts.push_back({k, py_round(total * v)});
        else parts.push_back({"seed", total});
        for (auto& [src, tot] : parts) {
            Strs ids;
            std::map<std::string, long> qs;
            if (src == "seed") {
                if (templates_by_class.contains(cls)) ids = templates_by_class[cls].get<Strs>();
                std::sort(ids.begin(), ids.end());
                long per = std::max<long>(1, std::min<long>(cap_n, tot / std::max<long>((long)ids.size(), 1)));
                for (auto& t : ids) qs[t] = per;
                long sum = per * (long)ids.size();
                long extra = (long)ids.size() * cap_n > tot ? tot - sum : 0;
                for (size_t i = 0; i < ids.size(); i++) if ((long)i < extra && qs[ids[i]] + 1 <= cap_n) qs[ids[i]] += 1;
            } else {
                long reuse = src == "tldr" ? 4 : 2;
                std::map<std::string, long> sizes;
                if (src == "tldr") for (auto& [t, v] : reg.tldr) { ids.push_back(t); sizes[t] = (long)v.size(); }
                else for (auto& [t, v] : reg.nl2bash) { ids.push_back(t); sizes[t] = (long)v.size(); }
                std::sort(ids.begin(), ids.end());
                std::map<std::string, long> w;
                for (auto& t : ids) w[t] = src == "tldr" ? ((POPULAR.count(py::split(t, "-")[0]) || POPULAR.count(t)) ? 6 : 1) : 1;
                long sw = 0;
                for (auto& t : ids) sw += w[t];
                for (auto& t : ids) qs[t] = std::max<long>(1, std::min<long>({cap_n, reuse * sizes[t], py_round((double)tot * w[t] / sw)}));
                long sum = 0;
                for (auto& t : ids) sum += qs[t];
                if (src == "nl2bash" && tot < sum) {                                         // small runs: sample buckets
                    ids = rng.sample(ids, std::max<long>(1, std::min<long>((long)ids.size(), tot / 3)));
                    qs.clear();
                    for (auto& t : ids) qs[t] = std::max<long>(1, std::min<long>(cap_n, tot / (long)ids.size()));
                }
            }
            long qsum = 0;
            for (auto& t : ids) { tasks.push_back({src, t, qs[t], (uint64_t)rng.randrange(100000000)}); qsum += qs[t]; }
            summary[cls + "/" + src] = {{"templates", (long)ids.size()}, {"quota", qsum}};
        }
    }
    return {tasks, summary};
}

std::vector<J> work(const Task& task, const Registry& reg) {
    LshIndex lsh;
    std::set<uint64_t> seen;
    std::vector<J> out;
    long attempts = 0;
    while ((long)out.size() < task.quota && attempts < task.quota * 8) {
        attempts++;
        uint64_t sd = task.seed * 100003 + attempts;
        std::optional<J> s;
        try {
            if (task.kind == "seed") {
                s = make(*reg.seed.find(task.tid), sd, 2).first;
            } else if (task.kind == "tldr") {
                const auto& v = reg.tldr.at(task.tid);
                s = tldr_session(v[PyRandom(sd).randrange((long)v.size())], sd);
            } else {
                const auto& v = reg.nl2bash.at(task.tid);
                const auto& [pair, j] = v[PyRandom(sd).randrange((long)v.size())];
                s = nl2bash_session(pair, j, sd);
            }
        } catch (const Discard&) {
            continue;
        } catch (const sim::Unsupported&) {                                                  // Python would crash here; a session the simulator cannot run is dropped
            continue;
        }
        if (!s) continue;
        static const char* trace = getenv("TERLLM_TRACE");                                   // debugging aid: why attempts of one template are dropped
        auto why = [&](const char* reason) { if (trace && task.tid == trace) std::cerr << "attempt " << attempts << " " << (*s)["id"].get<std::string>() << " dropped: " << reason << "\n"; };
        Strs canon = canonical(*s);
        if (canon.empty() || session_has_secret(*s)) { why("empty/secret"); continue; }
        if (task.kind != "seed") {
            bool bad = false;
            for (auto& st : (*s)["steps"]) if (st["target"].get<bool>()) { auto f = unknown_flags(st["cmd"].get<std::string>()); bad = bad || (f && !f->empty()); }
            if (bad) { why("unknown flag"); continue; }
        }
        std::vector<uint64_t> hs;
        for (auto& c : canon) hs.push_back(digest(c));
        if (std::any_of(hs.begin(), hs.end(), [&](uint64_t h) { return seen.count(h); })) { why("exact duplicate"); continue; }
        MinHash m = signature(*s);
        if (lsh.query(m)) { why("minhash near-duplicate"); continue; }
        if (trace && task.tid == trace) std::cerr << "attempt " << attempts << " " << (*s)["id"].get<std::string>() << " kept\n";
        lsh.insert(m);
        seen.insert(hs.begin(), hs.end());
        out.push_back(std::move(*s));
    }
    return out;
}

struct Profile { double targets; OMap<double> progs; };

Profile profile(const Task& task, const Registry& reg) {
    if (task.kind != "seed") {
        std::string prog = task.kind == "tldr" ? py::split(task.tid, "-")[0] : py::split(task.tid, ".")[1];
        Profile p{1.0, {}};
        p.progs.set(prog, 1.0);
        return p;
    }
    auto sess = work({task.kind, task.tid, 6, task.seed + 7}, reg);
    OMap<long> c;
    long m = 0;
    for (auto& s : sess)
        for (auto& st : s["steps"]) if (st["target"].get<bool>() && st["exit"].get<int>() == 0) { c[program_of(st["cmd"].get<std::string>())]++; m++; }
    double k = std::max<size_t>(sess.size(), 1);
    Profile p{m / k, {}};
    for (auto& [prog, v] : c) p.progs.set(prog, v / k);
    return p;
}

template <class F> void parallel(size_t n, int workers, F&& f) {
    std::atomic<size_t> next{0};
    std::vector<std::thread> ts;
    for (int w = 0; w < std::max(1, workers); w++)
        ts.emplace_back([&] { for (size_t i; (i = next++) < n;) f(i); });
    for (auto& t : ts) t.join();
}

std::pair<std::vector<Task>, J> fit_quotas(std::vector<Task> tasks, const std::map<std::string, std::string>& cls_of, long cap_n, double target_cap, int workers, const Registry& reg) {
    std::vector<Profile> prof(tasks.size());
    parallel(tasks.size(), workers, [&](size_t i) { prof[i] = profile(tasks[i], reg); });
    OMap<Profile> P;
    OMap<long> q;
    for (size_t i = 0; i < tasks.size(); i++) { P.set(tasks[i].tid, prof[i]); q.set(tasks[i].tid, tasks[i].quota); }
    OMap<double> shares;
    for (int round = 0; round < 60; round++) {
        double total = 0;
        for (auto& [t, qv] : q) total += qv * std::max(P.find(t)->targets, 1e-9);
        shares = OMap<double>();
        for (auto& [t, qv] : q)
            for (auto& [p, v] : P.find(t)->progs) shares[p] += qv * v / total;
        if (shares.empty()) break;
        std::string p;
        double s = -1;
        for (auto& [k, v] : shares) if (v > s) { s = v; p = k; }                              // Counter.most_common(1): the first maximum
        if (s <= target_cap) break;
        std::map<std::string, long> freed;
        Strs freed_order;
        for (auto& [t, qv] : q) {
            const Profile& pr = *P.find(t);
            double frac = (pr.progs.find(p) ? *pr.progs.find(p) : 0) / std::max(pr.targets, 1e-9);
            if (frac >= s && qv > 1) {
                long nw = std::max<long>(1, (long)(qv * 0.85));
                const std::string& c = cls_of.at(t);
                if (!freed.count(c)) freed_order.push_back(c);
                freed[c] += qv - nw;
                qv = nw;
            }
        }
        for (auto& cls : freed_order) {
            long f = freed[cls];
            Strs cands;
            for (auto& [t, qv] : q) {
                const Profile& pr = *P.find(t);
                double frac = (pr.progs.find(p) ? *pr.progs.find(p) : 0) / std::max(pr.targets, 1e-9);
                if (cls_of.at(t) == cls && frac < 0.1 && qv < cap_n) cands.push_back(t);
            }
            std::stable_sort(cands.begin(), cands.end(), [&](const std::string& a, const std::string& b) { return *q.find(a) < *q.find(b); });
            size_t i = 0;
            while (f > 0 && !cands.empty()) {
                const std::string& t = cands[i % cands.size()];
                if (*q.find(t) < cap_n) { (*q.find(t))++; f--; }
                i++;
                if (i > 50 * cands.size()) break;
            }
        }
    }
    for (auto& t : tasks) t.quota = *q.find(t.tid);
    std::vector<std::pair<std::string, double>> top(shares.begin(), shares.end());
    std::stable_sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.second > b.second; });
    J topj = J::object();
    for (size_t i = 0; i < top.size() && i < 6; i++) topj[top[i].first] = std::round(top[i].second * 10000) / 10000;
    return {tasks, topj};
}

class ShardWriter {
public:
    ShardWriter(const std::string& dir, std::string prefix = "shard", long limit = 100L << 20) : dir_(dir), prefix_(std::move(prefix)), limit_(limit) { fs::create_directories(dir); }
    void write(const J& obj) {
        if (!w_ || w_->tell() >= limit_) {
            close();
            char name[64];
            snprintf(name, sizeof name, "%s-%05d.jsonl.zst", prefix_.c_str(), n_++);
            paths.push_back(name);
            w_ = std::make_unique<ZstdWriter>(dir_ + "/" + name);
        }
        w_->write(shard_line(obj));
    }
    void close() { w_.reset(); }
    Strs paths;

private:
    std::string dir_, prefix_;
    long limit_;
    int n_ = 0;
    std::unique_ptr<ZstdWriter> w_;
};

// LLM sessions (datagen/llm_sessions.py output): only filtered and capped here
std::vector<J> llm_sessions(const std::string& raw, long limit, long per_template, uint64_t seed) {
    std::vector<J> out;
    std::string p = raw + "/llm/sessions.jsonl.zst";
    if (!limit || !fs::exists(p)) return out;
    OMap<std::vector<J>> by_t;
    ZstdLines in(p);
    for (std::string line; in.next(line);) {
        J s = J::parse(line);
        long git = 0;
        for (auto& st : s["steps"]) git += py::starts(st["cmd"].get<std::string>(), "git ");
        double ratio = (double)git / (double)s["steps"].size();
        if (ratio > 0.34 || session_has_secret(s)) continue;
        bool bad = false;
        for (auto& st : s["steps"]) { auto f = unknown_flags(st["cmd"].get<std::string>()); bad = bad || (f && !f->empty()); }
        if (!bad) by_t[s["template_id"].get<std::string>()].push_back(std::move(s));
    }
    PyRandom rng(seed);
    for (auto& [t, ss] : by_t) {
        rng.shuffle(ss);
        for (long i = 0; i < per_template && i < (long)ss.size(); i++) out.push_back(ss[i]);
    }
    rng.shuffle(out);
    if ((long)out.size() > limit) out.resize(limit);
    return out;
}

}  // namespace

int cmd_build(int argc, char** argv) {
    long version = -1, sessions = 2000, llm = 0, append_llm = 0, llm_per_template = 6, per_template = 0;
    int workers = 7;
    uint64_t seed = 1;
    double cap = 0.005;
    std::string root = ".";
    for (int i = 0; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&] { if (i + 1 >= argc) { std::cerr << "missing value for " << a << "\n"; exit(2); } return std::string(argv[++i]); };
        if (a == "--version") version = atol(next().c_str());
        else if (a == "--sessions") sessions = atol(next().c_str());
        else if (a == "--workers") workers = atoi(next().c_str());
        else if (a == "--seed") seed = strtoull(next().c_str(), nullptr, 10);
        else if (a == "--cap") cap = atof(next().c_str());
        else if (a == "--llm") llm = atol(next().c_str());
        else if (a == "--append-llm") append_llm = atol(next().c_str());
        else if (a == "--llm-per-template") llm_per_template = atol(next().c_str());
        else if (a == "--per-template") per_template = atol(next().c_str());
        else if (a == "--root") root = next();
        else { std::cerr << "unknown argument " << a << "\n"; return 2; }
    }
    if (version < 0) { std::cerr << "usage: terllm-data build --version N [--sessions N] [--workers N] [--seed N] [--cap F] [--per-template N] [--llm N] [--append-llm N] [--llm-per-template N] [--root DIR]\n"; return 2; }
    Paths P{root, root + "/scenarios", root + "/data/raw"};
    sim::set_data_dir(root + "/data/harvest");
    set_flags_path(root + "/data/harvest/flags.json");
    std::string out_dir = root + "/data/sessions/v" + std::to_string(version);

    if (append_llm) {                                                                        // add LLM sessions to an existing version as shard-llm-*
        std::set<uint64_t> gseen;
        for (auto& e : fs::directory_iterator(out_dir)) {
            std::string name = e.path().filename().string();
            if (name.rfind("shard-", 0) != 0 || name.find("llm") != std::string::npos) continue;
            ZstdLines in(e.path().string());
            for (std::string line; in.next(line);) for (auto& c : canonical(J::parse(line))) gseen.insert(digest(c));
        }
        for (auto& e : fs::directory_iterator(out_dir)) if (e.path().filename().string().rfind("shard-llm", 0) == 0) fs::remove(e.path());
        ShardWriter wr(out_dir, "shard-llm");
        std::map<std::string, long> kept;
        for (auto& s : llm_sessions(P.raw, append_llm, llm_per_template, seed)) {
            std::vector<uint64_t> hs;
            for (auto& c : canonical(s)) hs.push_back(digest(c));
            if (hs.empty() || std::any_of(hs.begin(), hs.end(), [&](uint64_t h) { return gseen.count(h); })) continue;
            gseen.insert(hs.begin(), hs.end());
            wr.write(s);
            kept[s["class"].get<std::string>()]++;
        }
        wr.close();
        long total = 0;
        for (auto& [k, v] : kept) total += v;
        std::cout << "appended " << total << " LLM sessions\n";
        return 0;
    }

    Registry reg = build_registry(P, true);
    J by_class = J::object();
    for (auto& [tid, spec] : reg.seed) by_class[spec["class"].get<std::string>()].push_back(tid);
    auto [tasks, summary] = plan(sessions, cap, seed, per_template, reg, by_class);
    std::map<std::string, std::string> cls_of;
    for (auto& t : tasks) cls_of[t.tid] = t.kind == "seed" ? (*reg.seed.find(t.tid))["class"].get<std::string>() : "t2c";
    auto [fitted, top_shares] = fit_quotas(tasks, cls_of, per_template ? per_template : std::max<long>(1, (long)(sessions * cap)), 0.12, workers, reg);
    std::cout << "program shares after quota fitting (est.): " << top_shares.dump() << "\n";

    fs::create_directories(out_dir);
    for (auto& e : fs::directory_iterator(out_dir)) if (e.path().filename().string().rfind("shard-", 0) == 0) fs::remove(e.path());
    std::vector<std::vector<J>> results(fitted.size());
    parallel(fitted.size(), workers, [&](size_t i) { results[i] = work(fitted[i], reg); });
    ShardWriter wr(out_dir);
    std::set<uint64_t> gseen;
    std::map<std::string, long> kept, shortq;
    long nkept = 0;
    for (size_t i = 0; i < fitted.size(); i++) {                                             // task order: deterministic (Python's imap_unordered is not)
        long n = 0;
        for (auto& s : results[i]) {
            std::vector<uint64_t> hs;
            for (auto& c : canonical(s)) hs.push_back(digest(c));
            if (std::any_of(hs.begin(), hs.end(), [&](uint64_t h) { return gseen.count(h); })) continue;
            gseen.insert(hs.begin(), hs.end());
            wr.write(s);
            n++;
            kept[s["class"].get<std::string>()]++;
            nkept++;
        }
        if (n < fitted[i].quota) shortq[fitted[i].tid] = fitted[i].quota - n;
        results[i].clear();
    }
    long llm_kept = 0;
    for (auto& s : llm_sessions(P.raw, llm, llm_per_template, seed)) {
        std::vector<uint64_t> hs;
        for (auto& c : canonical(s)) hs.push_back(digest(c));
        if (hs.empty() || std::any_of(hs.begin(), hs.end(), [&](uint64_t h) { return gseen.count(h); })) continue;
        gseen.insert(hs.begin(), hs.end());
        wr.write(s);
        kept[s["class"].get<std::string>()]++;
        llm_kept++;
    }
    wr.close();
    J kc = J::object();
    for (auto& [k, v] : kept) kc[k] = v;
    std::cout << nkept << " sessions in " << wr.paths.size() << " shard(s); per class " << kc.dump() << "\n";
    long missing = 0;
    for (auto& [k, v] : shortq) missing += v;
    std::cout << "templates short of quota: " << shortq.size() << " (missing " << missing << " sessions)\n";
    J sq = J::object();
    for (auto& [k, v] : shortq) sq[k] = v;
    J plan_json = {{"plan", summary}, {"shards", wr.paths}, {"short", sq}};
    std::ofstream(out_dir + "/plan.json") << py::json_dumps(plan_json, 1);
    return 0;
}

}  // namespace terllm::gen

int cmd_build(int argc, char** argv) { return terllm::gen::cmd_build(argc, argv); }
