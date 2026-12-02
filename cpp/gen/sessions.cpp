// sessions.py: scenario YAML -> concrete sessions, executed in the simulator.
#include <algorithm>
#include <filesystem>

#include "gen.hpp"
#include "yaml.hpp"

namespace terllm::gen {
namespace fs = std::filesystem;

// ---------------------------------------------------------------- str.format
namespace {

std::string json_str(const J& j) {                                                           // str(value)
    if (j.is_string()) return j.get<std::string>();
    if (j.is_number_integer()) return std::to_string(j.get<long>());
    if (j.is_boolean()) return j.get<bool>() ? "True" : "False";
    if (j.is_null()) return "None";
    if (j.is_array()) {
        std::string out = "[";
        for (size_t i = 0; i < j.size(); i++) out += (i ? ", " : "") + (j[i].is_string() ? py::repr(j[i].get<std::string>()) : json_str(j[i]));
        return out + "]";
    }
    throw std::invalid_argument("cannot format " + j.dump());
}

}  // namespace

std::string pyformat(const std::string& t, const Vars& v) {
    std::string out;
    for (size_t i = 0; i < t.size(); i++) {
        char c = t[i];
        if (c == '{') {
            if (i + 1 < t.size() && t[i + 1] == '{') { out += '{'; i++; continue; }
            size_t j = t.find('}', i);
            if (j == std::string::npos) throw std::invalid_argument("Single '{' encountered in format string");
            std::string field = t.substr(i + 1, j - i - 1), name = field;
            std::optional<long> idx;
            if (size_t b = field.find('['); b != std::string::npos) {
                if (field.back() != ']') throw std::invalid_argument("bad field " + field);
                name = field.substr(0, b);
                idx = py::to_int(field.substr(b + 1, field.size() - b - 2));
            }
            if (name.find_first_of(".!:") != std::string::npos) throw std::invalid_argument("unsupported format field " + field);
            const J* val = v.find(name);
            if (!val) throw std::out_of_range("KeyError: " + name);
            if (idx) {
                if (val->is_array()) {
                    if (*idx < 0 || (size_t)*idx >= val->size()) throw std::out_of_range("list index out of range");
                    out += json_str((*val)[*idx]);
                } else {
                    std::string s = json_str(*val);
                    auto cp = cps(s);
                    if (*idx < 0 || (size_t)*idx >= cp.size()) throw std::out_of_range("string index out of range");
                    size_t a = cp[*idx].first, b2 = (size_t)*idx + 1 < cp.size() ? cp[*idx + 1].first : s.size();
                    out += s.substr(a, b2 - a);
                }
            } else {
                out += json_str(*val);
            }
            i = j;
        } else if (c == '}') {
            if (i + 1 < t.size() && t[i + 1] == '}') { out += '}'; i++; continue; }
            throw std::invalid_argument("Single '}' encountered in format string");
        } else {
            out += c;
        }
    }
    return out;
}

std::string fmt(const std::string& s, const Vars& v) {
    std::string out = pyformat(s, v), res;
    for (size_t i = 0; i < out.size(); i++) {                                                // re.sub(r"\{(\w+)\}", known names only)
        if (out[i] == '{') {
            size_t j = i + 1;
            while (j < out.size() && (isalnum((unsigned char)out[j]) || out[j] == '_' || (unsigned char)out[j] >= 0x80)) j++;
            if (j > i + 1 && j < out.size() && out[j] == '}') {
                if (auto* val = v.find(out.substr(i + 1, j - i - 1))) { res += json_str(*val); i = j; continue; }
            }
        }
        res += out[i];
    }
    return res;
}

std::string typo(PyRandom& r, const std::string& w) {
    for (int k = 0; k < 20; k++) {
        long i = r.randrange(1, std::max<long>((long)w.size() - 1, 2));
        long op = r.randrange(3);
        std::string t;
        if (op == 0) t = w.substr(0, i) + w.substr(i + 1);
        else if (op == 1) t = i + 1 < (long)w.size() ? w.substr(0, i) + w.at(i + 1) + w.at(i) + w.substr(i + 2) : w;
        else t = w.substr(0, i) + w.at(i) + w.substr(i);
        if (t != w && !t.empty()) return t;
    }
    return w + "x";
}

// ---------------------------------------------------------------- templates
OMap<J> load_templates(const std::string& dir) {
    std::vector<fs::path> files;
    for (auto& e : fs::recursive_directory_iterator(dir)) if (e.is_regular_file() && e.path().extension() == ".yaml") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    OMap<J> out;
    for (auto& f : files) {
        J docs = Yaml::parse_file(f.string());
        std::vector<J> list = docs.is_array() ? docs.get<std::vector<J>>() : std::vector<J>{docs};
        for (J t : list) {
            J variants = J::object();
            if (t.contains("variants")) { if (!t["variants"].is_null()) variants = t["variants"]; t.erase("variants"); }
            std::vector<std::pair<std::string, J>> vl = {{"", J::object()}};
            for (auto& [k, v] : variants.items()) vl.push_back({k, v});
            for (auto& [vname, ov] : vl) {
                J spec = t;
                for (auto& [k, v] : ov.items()) if (k != "vars") spec[k] = v;
                J vars = J::object();
                if (t.contains("vars")) for (auto& [k, v] : t["vars"].items()) vars[k] = v;
                if (ov.contains("vars")) for (auto& [k, v] : ov["vars"].items()) vars[k] = v;
                spec["vars"] = vars;
                std::string tid = t["id"].get<std::string>() + (vname.empty() ? "" : "/" + vname);
                if (spec.contains("foreach")) {                                              // one template per item (held-out split by tool/module/typo)
                    J fe = spec["foreach"];
                    spec.erase("foreach");
                    if (fe.size() != 1) throw std::runtime_error("foreach must have one entry");
                    std::string name = fe.items().begin().key();
                    J items = fe.items().begin().value();
                    if (items.is_string()) {
                        std::string named = items.get<std::string>().substr(1);
                        items = J::array();
                        auto add = [&](const std::vector<std::pair<std::string, std::string>>& v) { for (auto& [a, b] : v) items.push_back(J::array({a, b})); };
                        if (named == "apt_tools") add(sim::fixtures().apt_tools);
                        else if (named == "pip_modules") add(sim::fixtures().pip_modules);
                        else if (named == "typo_cmds") add(sim::fixtures().typo_cmds);
                        else throw std::runtime_error("unknown named list " + named);
                    }
                    for (const J& it : items) {
                        std::string raw = it.is_array() ? (it[0].is_string() ? it[0].get<std::string>() : it[0].dump()) : (it.is_string() ? it.get<std::string>() : it.dump());
                        std::string key;                                                      // re.sub(r"[^\w.+-]", "_", ...)
                        for (auto& [off, cp] : cps(raw)) {
                            bool keep = cp >= 0x80 || isalnum((int)cp) || cp == '_' || cp == '.' || cp == '+' || cp == '-';
                            if (keep) { size_t n = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4; key += raw.substr(off, n); }
                            else key += '_';
                        }
                        J sp = spec;
                        J nv = J::object();
                        nv[name] = {{"choice", J::array({it})}};
                        for (auto& [k, v] : spec["vars"].items()) nv[k] = v;
                        sp["vars"] = nv;
                        sp["template_id"] = tid + "@" + key;
                        out.set(sp["template_id"].get<std::string>(), sp);                  // the later of two items with the same key replaces the earlier one
                    }
                    continue;
                }
                spec["template_id"] = tid;
                out.set(tid, spec);
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------- execution
J snapshot_json(const sim::Sim& s, const std::string& cmd) {
    auto sn = s.snapshot();
    J j = J::object();
    j["cwd"] = sn.cwd;
    j["ls"] = sn.ls;
    if (sn.git) j["git"] = J{{"branch", sn.git->branch}, {"dirty", sn.git->dirty}, {"upstream", sn.git->upstream ? J(*sn.git->upstream) : J(nullptr)}};
    else j["git"] = nullptr;
    j["env"] = J::object();
    for (auto& [k, v] : sn.env) j["env"][k] = v;
    j["fs"] = J::object();
    for (auto& [k, v] : s.fs_for(cmd)) j["fs"][k] = v;
    return j;
}

J run_step(sim::Sim& s, const std::string& cmd, bool target, const std::optional<std::string>& expect) {
    J rec = snapshot_json(s, cmd);
    sim::R res;
    try {
        res = s.run(cmd);
    } catch (const sim::Unsupported& e) {
        throw Discard(std::string("unsupported:") + e.what());
    }
    if (res.long_) res.code = 130;
    const std::string ex = expect ? *expect : "";
    if (ex == "any") {
    } else if (ex == "fail" && res.code == 0) {
        throw Discard("expected failure: " + cmd);
    } else if ((!expect || ex == "ok") && res.code != 0) {
        throw Discard("unexpected failure(" + std::to_string(res.code) + "): " + cmd);
    } else if (ex == "fail" && res.code == 130) {
        throw Discard("interrupted, not failed: " + cmd);
    }
    rec["cmd"] = cmd;
    rec["exit"] = res.code;
    rec["stderr"] = cp_prefix(res.err, MAX_ERR);
    rec["stdout"] = cp_prefix(res.out, MAX_OUT);
    rec["target"] = target;
    rec["v"] = res.v;
    if (res.long_) rec["long"] = true;
    return rec;
}

namespace {

Strs noise_pool(const sim::Sim& s) {
    Strs names = s.fs.listdir(s.cwd);
    Strs pool = {"ls", "ls", "ls -la", "ls -a", "pwd", "clear"};
    auto [root, repo] = sim::find_repo(s);
    if (repo) {
        pool.push_back("git status");
        pool.push_back("git status");
        pool.push_back("git branch");
        if (!repo->head_id().empty()) pool.push_back("git log --oneline -3");
    }
    Strs cats;
    for (auto& n : names) {
        static const Strs known = {"README.md", "requirements.txt", "Makefile", "package.json", "main.c", "app.py"};
        if (py::has(known, n) || py::ends(n, ".txt") || py::ends(n, ".md")) cats.push_back("cat " + n);
    }
    if (cats.size() > 2) cats.resize(2);
    pool.insert(pool.end(), cats.begin(), cats.end());
    return pool;
}

std::string str_of(const J& j) { return j.is_string() ? j.get<std::string>() : j.dump(); }

}  // namespace

J build_session(const J& spec, uint64_t seed) {
    PyRandom r(seed);
    Vars v;
    v.set("base", J(base_dir(r)));
    if (spec.contains("vars")) {
        for (auto& [name, vs] : spec["vars"].items()) {
            if (vs.contains("fmt")) v.set(name, J(fmt(vs["fmt"].get<std::string>(), v)));
            else if (vs.contains("typo")) v.set(name, J(typo(r, str_of(*v.find(vs["typo"].get<std::string>())))));
            else if (vs.contains("add")) {
                const J& a = *v.find(vs["add"][0].get<std::string>());
                const J& b = vs["add"][1];
                if (a.is_string()) v.set(name, J(a.get<std::string>() + b.get<std::string>()));
                else v.set(name, J(a.get<long>() + b.get<long>()));
            } else v.set(name, draw(r, vs));
        }
    }
    Strs shells = spec.contains("shell") ? spec["shell"].get<Strs>() : Strs{"bash", "zsh"};
    std::string shell = pick(r, shells);
    sim::Sim sim(shell);
    Strs setup = {"mkdir -p " + str_of(*v.find("base")) + " && cd " + str_of(*v.find("base"))};
    if (spec.contains("setup")) for (auto& s : spec["setup"]) setup.push_back(fmt(s.get<std::string>(), v));
    for (auto& line : setup) {
        sim::R res;
        try {
            res = sim.run(line);
        } catch (const sim::Unsupported& e) {
            throw Discard(std::string("setup unsupported:") + e.what());
        }
        if (res.code != 0) throw Discard("setup failed: " + line + ": " + cp_prefix(res.err, 80));
    }
    J steps = J::array();
    std::string nl;
    bool has_nl = false;
    J noise = spec.contains("noise") ? spec["noise"] : J{{"before", {0, 2}}, {"between", 0.12}};
    bool noise_on = !noise.is_null() && !(noise.is_object() && noise.empty()) && !(noise.is_boolean() && !noise.get<bool>());
    if (noise_on) {
        J before = noise.contains("before") ? noise["before"] : J::array({0, 2});
        long n = r.randint(before[0].get<long>(), before[1].get<long>());
        for (long k = 0; k < n; k++) {
            Strs pool = noise_pool(sim);
            steps.push_back(run_step(sim, pick(r, pool), false, std::string("any")));
        }
    }
    size_t nsteps = spec["steps"].size();
    for (size_t i = 0; i < nsteps; i++) {
        const J& st = spec["steps"][i];
        std::string cmd = fmt(st["cmd"].get<std::string>(), v);
        bool tgt = st.contains("target") && st["target"].get<bool>();
        std::optional<std::string> expect;
        if (st.contains("expect") && !st["expect"].is_null()) expect = st["expect"].get<std::string>();
        J rec = run_step(sim, cmd, tgt, expect);
        if (st.contains("nl")) {
            Strs phrasings = st["nl"].get<Strs>();
            rec["nl"] = fmt(pick(r, phrasings), v);
            if (!has_nl || nl.empty()) { nl = rec["nl"].get<std::string>(); has_nl = true; }
        }
        steps.push_back(rec);
        if (noise_on && i + 1 < nsteps && rec["exit"].get<int>() == 0) {
            double between = noise.contains("between") ? noise["between"].get<double>() : 0.12;
            if (r.random() < between && !(st.contains("no_noise_after") && st["no_noise_after"].get<bool>())) {
                Strs pool = noise_pool(sim);
                steps.push_back(run_step(sim, pick(r, pool), false, std::string("any")));
            }
        }
    }
    bool any_target = false;
    for (auto& s : steps) any_target = any_target || s["target"].get<bool>();
    if (!any_target) throw Discard("no target step");

    J idsrc = J::array({shell, setup, J::array()});
    for (auto& s : steps) idsrc[2].push_back(J::array({s["cmd"], s.contains("nl") ? s["nl"] : J("")}));
    std::string sid = blake2b_hex(py::json_dumps(idsrc), 8);
    J out = J::object();
    out["id"] = "s-" + sid;
    out["class"] = spec["class"];
    out["source"] = "seed";
    out["template_id"] = spec["template_id"];
    out["shell"] = shell;
    out["setup"] = setup;
    out["steps"] = steps;
    if (!nl.empty()) out["nl"] = nl;
    return out;
}

std::pair<std::optional<J>, std::string> make(const J& spec, uint64_t seed, int tries) {
    std::string last;
    for (int k = 0; k < tries; k++) {
        try {
            return {build_session(spec, seed * 1000 + k), ""};
        } catch (const Discard& e) {
            last = e.what();
        }
    }
    return {std::nullopt, last};
}

std::string shard_line(const J& j) { return j.dump(-1, ' ', false, J::error_handler_t::replace) + "\n"; }

}  // namespace terllm::gen
