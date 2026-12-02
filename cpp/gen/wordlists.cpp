// wordlists.py: name generators for scenario expansion.
#include "gen.hpp"
#include "wordlists_data.hpp"

namespace terllm::gen {
namespace {

struct Words {
    Strs nouns, adjs, suffixes, prefixes, first, topics, pip, npm, ext_names;
    std::map<std::string, Strs> exts;
    std::vector<std::pair<std::string, std::string>> apt_tools;
};

const Words& W() {
    static const Words w = [] {
        J j = J::parse(WORDLISTS_JSON);
        Words x;
        auto list = [&](const char* k, Strs& out) { for (auto& e : j[k]) out.push_back(e.get<std::string>()); };
        list("nouns", x.nouns); list("adjs", x.adjs); list("suffixes", x.suffixes); list("prefixes", x.prefixes); list("first", x.first); list("topics", x.topics);
        list("pip", x.pip); list("npm", x.npm);
        for (auto& e : j["exts"]) { x.exts[e[0].get<std::string>()] = e[1].get<Strs>(); x.ext_names.push_back(e[0].get<std::string>()); }
        std::sort(x.ext_names.begin(), x.ext_names.end());                                // sorted(EXTS)
        for (auto& e : j["apt_tools"]) x.apt_tools.push_back({e[0], e[1]});
        return x;
    }();
    return w;
}

std::string n_str(long n) { return std::to_string(n); }

}  // namespace

const Strs& pip_names() { return W().pip; }
const Strs& npm_names() { return W().npm; }

std::string pick(PyRandom& r, const Strs& xs) { return xs[r.randrange((long)xs.size())]; }
std::string noun(PyRandom& r) { return pick(r, W().nouns); }

std::string project(PyRandom& r) {
    const Words& w = W();
    long s = r.randrange(8);
    std::string n = noun(r);
    std::string v[8];                                                                     // Python builds the whole dict (all 8 draws) and then indexes it
    v[0] = pick(r, w.adjs) + "-" + n;
    v[1] = n + "-" + pick(r, w.suffixes);
    v[2] = pick(r, w.prefixes) + "-" + n;
    v[3] = n + "-" + noun(r);
    v[4] = pick(r, w.adjs) + "_" + n;
    v[5] = n + "_" + pick(r, w.suffixes);
    { std::string a = pick(r, w.suffixes); v[6] = n + "-" + a + "-v" + n_str(r.randrange(2, 5)); }
    v[7] = n + n_str(r.randrange(2, 99));
    return v[s];
}

std::string user(PyRandom& r) {
    const Words& w = W();
    std::string f = pick(r, w.first);
    Strs xs;
    xs.push_back(f);
    xs.push_back(f + "-dev");
    xs.push_back(f + n_str(r.randrange(1, 99)));
    xs.push_back(f.substr(0, 1) + pick(r, w.first));
    xs.push_back(f + "-" + pick(r, w.nouns));
    return pick(r, xs);
}

std::string version(PyRandom& r);

std::string branch(PyRandom& r) {
    const Words& w = W();
    Strs xs;
    xs.push_back("feature/" + pick(r, w.topics));
    { std::string t = pick(r, w.topics); xs.push_back("fix/" + t + "-" + noun(r)); }
    xs.push_back("feat-" + noun(r));
    xs.push_back("dev");
    xs.push_back("develop");
    { std::string a = n_str(r.randrange(1, 4)); xs.push_back("release-" + a + "." + n_str(r.randrange(0, 9))); }
    xs.push_back("hotfix/" + pick(r, w.topics));
    { std::string a = pick(r, w.first); xs.push_back(a + "/" + pick(r, w.topics)); }
    xs.push_back("wip-" + noun(r));
    xs.push_back("bugfix/" + noun(r));
    return pick(r, xs);
}

std::string version(PyRandom& r) {
    if (r.random() < 0.8) {
        std::string a = n_str(r.randrange(0, 4)), b = n_str(r.randrange(0, 20));
        return a + "." + b + "." + n_str(r.randrange(0, 12));
    }
    std::string a = n_str(r.randrange(1, 9));
    return a + "." + n_str(r.randrange(0, 30));
}

std::string filename(PyRandom& r, const std::string& ext_in) {
    const Words& w = W();
    std::string ext = ext_in.empty() ? pick(r, w.ext_names) : ext_in;
    std::string stem = pick(r, w.exts.at(ext));
    Strs xs;
    xs.push_back(stem);
    xs.push_back(stem + "_" + noun(r));
    xs.push_back(noun(r) + "_" + stem);
    xs.push_back(stem + n_str(r.randrange(2, 9)));
    xs.push_back(stem + "-" + noun(r));
    return pick(r, xs) + "." + ext;
}

std::string base_dir(PyRandom& r) {
    const Words& w = W();
    Strs xs = {"~", "~/projects", "~/dev", "~/code", "~/work", "~/src"};
    { std::string a = pick(r, w.adjs); xs.push_back("~/projects/" + a + "-" + noun(r)); }
    xs.push_back("~/code/" + pick(r, w.first));
    xs.push_back("~/Documents");
    xs.push_back("~/Downloads");
    xs.push_back("~/sandbox");
    xs.push_back("~/work/" + noun(r));
    xs.push_back("~/repos");
    return pick(r, xs);
}

const std::map<std::string, Generator>& generators() {
    static const std::map<std::string, Generator> g = [] {
        std::map<std::string, Generator> m;
        m["project"] = [](PyRandom& r) { return J(project(r)); };
        m["word"] = [](PyRandom& r) { return J(noun(r)); };
        m["user"] = [](PyRandom& r) { return J(user(r)); };
        m["branch"] = [](PyRandom& r) { return J(branch(r)); };
        m["version"] = [](PyRandom& r) { return J(version(r)); };
        m["file"] = [](PyRandom& r) { return J(filename(r)); };
        m["port"] = [](PyRandom& r) { static const long p[] = {3000, 3001, 4000, 5000, 5173, 8000, 8080, 8888, 9000}; return J(p[r.randrange(9)]); };
        m["pip"] = [](PyRandom& r) { return J(pick(r, W().pip)); };
        m["npm"] = [](PyRandom& r) { return J(pick(r, W().npm)); };
        m["apt"] = [](PyRandom& r) { auto& t = W().apt_tools[r.randrange((long)W().apt_tools.size())]; return J::array({t.first, t.second}); };
        m["adj"] = [](PyRandom& r) { return J(pick(r, W().adjs)); };
        m["topic"] = [](PyRandom& r) { return J(pick(r, W().topics)); };
        m["msg"] = [](PyRandom& r) {
            const Words& w = W();
            Strs xs;
            xs.push_back("fix " + pick(r, w.topics));
            xs.push_back("add " + noun(r));
            xs.push_back("update " + noun(r));
            xs.push_back("wip " + pick(r, w.topics));
            xs.push_back("refactor " + noun(r));
            xs.push_back("initial commit");
            { std::string t = pick(r, w.topics); xs.push_back(t + ": handle " + noun(r)); }
            xs.push_back("cleanup");
            { std::string n = noun(r); xs.push_back("bump " + n + " to " + version(r)); }
            return J(pick(r, xs));
        };
        for (auto& e : W().ext_names) m["file_" + e] = [e](PyRandom& r) { return J(filename(r, e)); };
        return m;
    }();
    return g;
}

J draw(PyRandom& r, const J& spec) {
    if (spec.contains("gen")) return generators().at(spec["gen"].get<std::string>())(r);
    if (spec.contains("choice")) {
        const J& c = spec["choice"];
        return c[r.randrange((long)c.size())];
    }
    if (spec.contains("range")) return r.randrange(spec["range"][0].get<long>(), spec["range"][1].get<long>() + 1);
    throw std::invalid_argument("bad var spec");
}

}  // namespace terllm::gen
