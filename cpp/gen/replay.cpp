// terllm-data replay: re-run the recorded sessions through the C++ simulator and compare every step with the recording (the Python simulator's output).
// The state before each step (cwd, ls, git, env, the completer's directory listings) and what the step printed (exit, stdout, stderr, v) must agree.
#include <chrono>
#include <cstring>
#include <iostream>
#include <map>

#include "json.hpp"
#include "sim.hpp"
#include "zio.hpp"

using namespace terllm;
using nlohmann::ordered_json;

namespace {

constexpr size_t MAX_OUT = 1000, MAX_ERR = 1500;

ordered_json snap_json(const sim::Sim& s, const std::string& cmd) {
    auto sn = s.snapshot();
    ordered_json j;
    j["cwd"] = sn.cwd;
    j["ls"] = sn.ls;
    if (sn.git) j["git"] = {{"branch", sn.git->branch}, {"dirty", sn.git->dirty}, {"upstream", sn.git->upstream ? ordered_json(*sn.git->upstream) : ordered_json(nullptr)}};
    else j["git"] = nullptr;
    j["env"] = ordered_json::object();
    for (auto& [k, v] : sn.env) j["env"][k] = v;
    j["fs"] = ordered_json::object();
    for (auto& [k, v] : s.fs_for(cmd)) j["fs"][k] = v;
    return j;
}

bool same_json(const ordered_json& a, const ordered_json& b) {            // objects compare as dicts (order-free)
    if (a.is_object() && b.is_object()) {
        if (a.size() != b.size()) return false;
        for (auto& [k, v] : a.items()) if (!b.contains(k) || !same_json(v, b[k])) return false;
        return true;
    }
    return a == b;
}

}  // namespace

int cmd_replay(int argc, char** argv) {
    std::string shard, source = "", data_dir = "data/harvest";
    long limit = -1, show = 12;
    for (int i = 0; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&] { if (i + 1 >= argc) { std::cerr << "missing value for " << a << "\n"; exit(2); } return std::string(argv[++i]); };
        if (a == "--n") limit = atol(next().c_str());
        else if (a == "--source") source = next();
        else if (a == "--show") show = atol(next().c_str());
        else if (a == "--data-dir") data_dir = next();
        else shard = a;
    }
    if (shard.empty()) { std::cerr << "no shard given\n"; return 2; }
    sim::set_data_dir(data_dir);

    ZstdLines in(shard);
    std::string line;
    long sessions = 0, steps = 0, ok_steps = 0, ok_sessions = 0, shown = 0;
    std::map<std::string, long> field_bad, by_source_total, by_source_ok;
    std::map<std::string, long> bad_cmd;                                   // first word of the command -> mismatching steps
    auto t0 = std::chrono::steady_clock::now();
    while ((limit < 0 || sessions < limit) && in.next(line)) {
        ordered_json s = ordered_json::parse(line);
        std::string src = s["source"];
        if (!source.empty() && src != source) continue;
        sessions++;
        by_source_total[src]++;
        bool session_ok = true;
        auto report = [&](size_t i, const std::string& field, const std::string& want, const std::string& got) {
            session_ok = false;
            field_bad[field]++;
            if (shown++ < show) {
                std::cout << "MISMATCH " << s["id"].get<std::string>() << " [" << src << "/" << s["template_id"].get<std::string>() << "] step " << i << " " << field << "\n  cmd : "
                          << s["steps"][i]["cmd"].get<std::string>() << "\n  want: " << want << "\n  got : " << got << "\n";
            }
        };
        try {
            sim::Sim sm(s["shell"]);
            for (auto& l : s["setup"]) {
                sim::R r = sm.run(l.get<std::string>());
                if (r.code != 0) throw sim::Unsupported("setup failed: " + l.get<std::string>());
            }
            size_t n = s["steps"].size();
            if (src == "tldr" || src == "nl2bash") n--;                    // the target step of a text-to-command session is never executed
            for (size_t i = 0; i < n; i++) {
                const ordered_json& st = s["steps"][i];
                std::string cmd = st["cmd"];
                steps++;
                bool step_ok = true;
                ordered_json pre = snap_json(sm, cmd);
                for (const char* f : {"cwd", "ls", "git", "env", "fs"}) {
                    if (!same_json(pre[f], st[f])) { step_ok = false; report(i, f, st[f].dump(), pre[f].dump()); }
                }
                sim::R r = sm.run(cmd);
                int code = r.long_ ? 130 : r.code;
                std::string out = cp_prefix(r.out, MAX_OUT), err = cp_prefix(r.err, MAX_ERR);
                if (code != st["exit"].get<int>()) { step_ok = false; report(i, "exit", std::to_string(st["exit"].get<int>()), std::to_string(code)); }
                if (out != st["stdout"].get<std::string>()) { step_ok = false; report(i, "stdout", ordered_json(st["stdout"]).dump(), ordered_json(out).dump()); }
                if (err != st["stderr"].get<std::string>()) { step_ok = false; report(i, "stderr", ordered_json(st["stderr"]).dump(), ordered_json(err).dump()); }
                if (r.v != st["v"].get<bool>()) { step_ok = false; report(i, "v", st["v"].get<bool>() ? "true" : "false", r.v ? "true" : "false"); }
                if (r.long_ != (st.contains("long") && st["long"].get<bool>())) { step_ok = false; report(i, "long", "", r.long_ ? "long" : "not long"); }
                ok_steps += step_ok;
                if (!step_ok) bad_cmd[py::split_ws(cmd).empty() ? "" : py::split_ws(cmd)[0]]++;
            }
        } catch (const sim::Unsupported& e) {
            session_ok = false;
            field_bad["unsupported"]++;
            if (shown++ < show) std::cout << "UNSUPPORTED " << s["id"].get<std::string>() << " [" << src << "/" << s["template_id"].get<std::string>() << "]: " << e.what() << "\n";
        }
        ok_sessions += session_ok;
        by_source_ok[src] += session_ok;
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    printf("%ld sessions, %ld steps in %.1fs (%.0f sessions/s)\n", sessions, steps, secs, sessions / std::max(secs, 1e-9));
    printf("steps agreeing: %ld/%ld (%.3f%%)   sessions agreeing: %ld/%ld (%.3f%%)\n", ok_steps, steps, 100.0 * ok_steps / std::max(steps, 1L), ok_sessions, sessions,
           100.0 * ok_sessions / std::max(sessions, 1L));
    for (auto& [k, v] : by_source_total) printf("  %-8s %ld/%ld sessions\n", k.c_str(), by_source_ok[k], v);
    for (auto& [k, v] : field_bad) printf("  mismatching field %-12s %ld\n", k.c_str(), v);
    std::vector<std::pair<long, std::string>> worst;
    for (auto& [k, v] : bad_cmd) worst.push_back({v, k});
    std::sort(worst.rbegin(), worst.rend());
    for (size_t i = 0; i < worst.size() && i < 15; i++) printf("  command %-14s %ld bad steps\n", worst[i].second.c_str(), worst[i].first);
    return ok_sessions == sessions ? 0 : 1;
}
