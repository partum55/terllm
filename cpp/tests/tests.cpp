// Byte-for-byte parity with the Python reference: cpp/tests/golden.json (written by golden.py) + a few direct asserts.
#include <cstdio>
#include <fstream>
#include <iostream>

#include "json.hpp"
#include "policy.hpp"
#include "render.hpp"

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

    std::cout << (total - bad) << "/" << total << " ok\n";
    return bad ? 1 : 0;
}
