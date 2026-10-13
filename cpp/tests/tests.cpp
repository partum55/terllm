// Byte-for-byte parity with the Python reference: cpp/tests/golden.json (written by golden.py) + a few direct asserts.
#include <cstdio>
#include <fstream>
#include <iostream>

#include "hash.hpp"
#include "json.hpp"
#include "policy.hpp"
#include "pyrandom.hpp"
#include "pystr.hpp"
#include "render.hpp"
#include "sim.hpp"

using nlohmann::ordered_json;
using namespace terllm;

static int bad = 0, total = 0;

static void check(bool ok, const std::string& what, const std::string& got = "", const std::string& want = "") {
    total++;
    if (ok) return;
    if (++bad <= 12) std::cerr << "FAIL " << what << "\n  got : " << got << "\n  want: " << want << "\n";
}

static std::vector<std::string> strs(const ordered_json& j) { return j.get<std::vector<std::string>>(); }
static std::string show(const std::vector<std::string>& v) { return ordered_json(v).dump(); }

static Step step_of(const ordered_json& j) {
    Step s;
    s.cwd = j["cwd"];
    s.ls = strs(j["ls"]);
    if (!j["git"].is_null()) {
        Git g;
        g.branch = j["git"]["branch"];
        g.upstream = j["git"]["upstream"].is_null() ? "" : j["git"]["upstream"].get<std::string>();
        g.dirty = strs(j["git"]["dirty"]);
        s.git = g;
    }
    for (auto& [k, v] : j["env"].items()) s.env.push_back({k, v.get<std::string>()});
    s.cmd = j["cmd"];
    s.exit = j["exit"];
    s.stderr_ = j["stderr"];
    s.stdout_ = j["stdout"];
    s.nl = j["nl"].is_null() ? "" : j["nl"].get<std::string>();
    return s;
}

int main() {
    std::ifstream f(GOLDEN);
    ordered_json g = ordered_json::parse(f);

    for (auto& c : g["fs"]) {
        ListDir ld = [&](const std::string& k) -> std::optional<std::vector<std::string>> {
            auto it = c["tree"].find(k);
            if (it == c["tree"].end()) return std::nullopt;
            return strs(*it);
        };
        auto got = fs_cands(c["typed"], c["cwd"], ld, strs(c["bins"]));
        check(got == strs(c["expect"]), "fs_cands " + ordered_json(c["typed"]).dump() + " cwd=" + c["cwd"].get<std::string>(), show(got), show(strs(c["expect"])));
    }
    for (auto& c : g["key"]) check(fs_key(c["cwd"], c["d"]) == c["expect"].get<std::string>(), "fs_key " + c["d"].get<std::string>(), fs_key(c["cwd"], c["d"]), c["expect"]);
    for (auto& c : g["hist"]) {
        auto got = history_cands(strs(c["history"]), c["typed"]);
        check(got == strs(c["expect"]), "history_cands " + c["typed"].get<std::string>(), show(got), show(strs(c["expect"])));
    }
    for (auto& c : g["ctx"]) {
        std::vector<Step> steps;
        for (auto& s : c["steps"]) steps.push_back(step_of(s));
        size_t i = c["i"];
        check(context(steps, i, true) == c["io"].get<std::string>(), "context io", context(steps, i, true), c["io"]);
        std::string noio = context(steps, i, false);
        check(noio == c["noio"].get<std::string>(), "context noio", noio, c["noio"]);
        check(prompt(noio, c["typed"], strs(c["cands"]), strs(c["fs"])) == c["prompt"].get<std::string>(), "prompt", "", "");
    }
    for (auto& c : g["policy"]) {
        std::vector<Tok> toks;
        for (auto& t : c["toks"]) toks.push_back({t[0], t[1]});
        std::string got = confident_prefix(toks, c["thr"]);
        check(got == c["expect"].get<std::string>(), "confident_prefix", got, c["expect"]);
    }

    // direct asserts: things the golden file does not randomise
    check(has_secret("export AWS=AKIAABCDEFGHIJKLMNOP"), "secret aws");
    check(has_secret("curl -H 'Authorization: Bearer abc123'"), "secret bearer");
    check(has_secret("PASSWORD=hunter22"), "secret icase password");
    check(!has_secret("git commit -m 'fix password prompt'"), "no secret");
    auto h = parse_history(": 1700000000:0;git status\n: 1700000001:0;echo a \\\nb\nls\n#1700000002\nplain\n\n");
    check(h == std::vector<std::string>{"git status", "ls", "plain"}, "parse_history", show(h), "");
    check(trim_partial_utf8("ab\xC3") == "ab" && trim_partial_utf8("ab\xC3\xA9") == "ab\xC3\xA9" && trim_partial_utf8("a\xE2\x82") == "a", "trim_partial_utf8");



    // CPython random.Random: same words consumed in the same way
    for (auto& c : g["rng"]) {
        PyRandom r = c["seed"].is_string() ? PyRandom(c["seed"].get<std::string>()) : PyRandom(c["seed"].get<uint64_t>());
        const auto& q = c["seq"];
        size_t i = 0;
        auto num = [&](bool ok, const std::string& what) { check(ok, "rng seed " + c["seed"].dump() + " " + what + " #" + std::to_string(i)); i++; };
        num(r.random() == q[i].get<double>(), "random");
        for (int bits : {1, 17, 32, 33, 40, 64}) num(r.getrandbits(bits) == q[i].get<uint64_t>(), "getrandbits");
        for (long n : {1L, 1L, 2L, 10L, 100000000L}) num((long)r.randrange(n) == q[i].get<long>(), "randrange(n)");
        num(r.randrange(3, 40) == q[i].get<long>(), "randrange(a,b)");
        num(r.randint(0, 2) == q[i].get<long>(), "randint");
        num(r.randint(2, 4) == q[i].get<long>(), "randint");
        for (int n : {10, 7}) { std::vector<long> xs(n); for (int k = 0; k < n; k++) xs[k] = k; r.shuffle(xs); num(xs == q[i].get<std::vector<long>>(), "shuffle"); }
        for (auto [n, k] : std::vector<std::pair<int, int>>{{8, 3}, {100, 2}, {60, 10}, {15, 15}}) {
            std::vector<long> pop(n); for (int j = 0; j < n; j++) pop[j] = j;
            num(r.sample(pop, k) == q[i].get<std::vector<long>>(), "sample");
        }
        std::vector<char> letters = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'};
        num(std::string(1, r.choice(letters)) == q[i].get<std::string>(), "choice");
        { std::vector<long> v; for (int k = 0; k < 5; k++) v.push_back(r.randrange(5)); num(v == q[i].get<std::vector<long>>(), "randrange x5"); }
        num(r.random() == q[i].get<double>(), "random end");
    }

    // helpers checked against Python's hashlib / repr / json / fnmatch
    check(sha1_hex("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d" && sha1_hex(std::string(200, 'x')) == "94218caae9904e93a3d7bf578bf4791926fc5e82", "sha1");
    check(blake2b_hex("", 8) == "e4a6a0577479b2b4" && blake2b_hex("hello", 8) == "a7b6eda801e5347d" && blake2b_hex("hello", 4) == "ea6706f7" &&
              blake2b_hex(std::string(300, 'a'), 8) == "8b397aa4c75429a2" && blake2b_hex(std::string(128, 'a'), 8) == "f06643fe9c7e18da" &&
              blake2b_hex(std::string(129, 'a'), 4) == "55ada03e" &&
              blake2b_hex("abc", 64) == "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923",
          "blake2b");
    check(py::repr("it's") == "\"it's\"" && py::repr("say \"hi\"") == "'say \"hi\"'" && py::repr("a'b\"c") == "'a\\'b\"c'" && py::repr("tab\there\n") == "'tab\\there\\n'" &&
              py::repr(py::Strs{"a/b", "c d"}) == "['a/b', 'c d']", "repr");
    {
        ordered_json d = ordered_json::parse(R"({"name":"x","list":[1,2,"é\n"],"o":{"k":true,"n":null},"e":[],"f":{}})");
        check(py::json_dumps(d) == "{\"name\": \"x\", \"list\": [1, 2, \"\\u00e9\\n\"], \"o\": {\"k\": true, \"n\": null}, \"e\": [], \"f\": {}}", "json_dumps compact", py::json_dumps(d));
        check(py::json_dumps(d, 2) == "{\n  \"name\": \"x\",\n  \"list\": [\n    1,\n    2,\n    \"\\u00e9\\n\"\n  ],\n  \"o\": {\n    \"k\": true,\n    \"n\": null\n  },\n  \"e\": [],\n  \"f\": {}\n}",
              "json_dumps indent", py::json_dumps(d, 2));
    }
    {
        const char* cs[][2] = {{"a.py", "*.py"}, {"a.py", "*.p"}, {"abc", "a?c"}, {"abc", "a[b-c]c"}, {"abd", "a[!b]d"}, {"a]", "a[]]"}, {"a[", "a["}, {"x/y", "*"}, {".hidden", "*"}, {"ab", "a*b*"}};
        const bool want[] = {true, false, true, true, false, true, true, true, true, true};
        for (int i = 0; i < 10; i++) check(py::fnmatchcase(cs[i][0], cs[i][1]) == want[i], std::string("fnmatch ") + cs[i][0] + " " + cs[i][1]);
    }
    check(py::dirname("/a/b/") == "/a/b" && py::dirname("a") == "" && py::dirname("/a") == "/" && py::basename("/a/b") == "b" && py::pjoin("a", "/b") == "/b" && py::pjoin("a/", "b") == "a/b", "posixpath");

    // datagen/test_sim.py
    {
        using namespace terllm::sim;
        set_data_dir(DATA_DIR);
        auto run = [](Sim& s, std::initializer_list<const char*> cmds) { for (auto* c : cmds) s.run(c); };
        Sim s("zsh");
        run(s, {"mkdir new-api"});
        check(s.run("cd new-api").code == 0 && s.snapshot().cwd == "~/new-api", "sim: created -> use");
        Sim b("bash");
        run(b, {"fx_remote alice/foo python", "git clone https://github.com/alice/foo"});
        auto ls = b.snapshot().ls;
        check(std::find(ls.begin(), ls.end(), "foo") != ls.end() && b.run("cd foo").code == 0, "sim: clone -> cd");
        run(b, {"git checkout -b feat", "echo x >> README.md", "git commit -am wip"});
        R r = b.run("git push");
        check(r.code == 128 && r.err.find("git push --set-upstream origin feat") != std::string::npos, "sim: push without upstream", r.err);
        check(b.run("git push -u origin feat").code == 0 && b.snapshot().git->upstream == "origin/feat", "sim: push -u");
        check(b.run("rg x").code == 127 && b.run("rg x").err.find("command not found") != std::string::npos, "sim: corpus error");
        run(b, {"python3 -m venv .venv", "source .venv/bin/activate"});
        auto env = b.snapshot().env;
        check(env.size() == 1 && *env.find("VIRTUAL_ENV") == ".venv" && b.run("pip install requests").code == 0, "sim: venv");
        check(b.run("echo y >> README.md").code == 0 && b.snapshot().git->dirty == Strs{" M README.md"}, "sim: state -> action");

        Sim z("zsh");
        run(z, {"mkdir -p ~/projects/app/src/components ~/projects/api", "cd ~/projects/app", "touch src/components/Button.tsx build.sh .env README.md", "chmod +x build.sh"});
        auto fs = z.fs_for("vim src/components/Bu");
        check(*fs.find("~/projects/app/src") == Strs{"components/"} && (*fs.find("~/projects/app"))[0] == "build.sh*" && (*fs.find("~/projects/app"))[1] == ".env", "sim: fs_for");
        auto c = [&](const std::string& t, Strs bins = {"ls", "pytest", "python"}) {
            return fs_cands(t, "~/projects/app", [&](const std::string& k) -> std::optional<Strs> { auto* v = fs.find(k); return v ? std::optional<Strs>(*v) : std::nullopt; }, bins);
        };
        check(c("vim src/components/Bu") == Strs{"src/components/Button.tsx"} && c("cd src/") == Strs{"src/components/"}, "fs_cands via sim 1");
        check(c("./b") == Strs{"./build.sh"} && c("./") == Strs{"./build.sh", "./src/"}, "fs_cands via sim 2");
        check(c("cat ") == Strs{"build.sh", "README.md", "src/"} && c("cat .") == Strs{".env"} && c("cat -").empty(), "fs_cands via sim 3");
        check(c("cd ") == Strs{"src/"} && c("pyt") == Strs{"pytest", "python"} && c("").empty() && c("git commit -m 'x").empty(), "fs_cands via sim 4");
        check(c("ls | py") == Strs{"pytest", "python"}, "fs_cands via sim 5");
    }

    std::cout << (total - bad) << "/" << total << " ok\n";
    return bad ? 1 : 0;
}
