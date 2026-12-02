// terllm-data export-shadow SHADOW.jsonl [--until YYYY-MM-DD] [--repeat 16] [--out data/train/v8]
// The plugin's own log as training data: every logged event (typed prefix, the history / fs candidates the daemon showed the model) of a command that
// exited 0 becomes one example, prompt exactly as the daemon built it, completion = the rest of the command that was really run (or just <|end|> when the
// prefix was already complete: the model learns to stop). Only records older than --until are used (the newer ones stay as the replay test set).
// Written as train-real-00000.jsonl.zst next to the synthetic shards, each example `repeat` times (oversampling); run it after `export`, which clears train-*.
#include <ctime>
#include <fstream>
#include <iostream>
#include <regex>

#include "gen.hpp"
#include "policy.hpp"
#include "render.hpp"
#include "zio.hpp"

using namespace terllm;
using terllm::gen::J;

int cmd_export_shadow(int argc, char** argv) {
    std::string path, until, out = "data/train/v8";
    long repeat = 16;
    for (int i = 0; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--until" && i + 1 < argc) until = argv[++i];
        else if (a == "--repeat" && i + 1 < argc) repeat = atol(argv[++i]);
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else path = a;
    }
    if (path.empty()) { std::cerr << "usage: terllm-data export-shadow SHADOW.jsonl [--until YYYY-MM-DD] [--repeat 16] [--out DIR]\n"; return 2; }
    static const std::regex junk(R"(;\d+;\d+$)");                                // the printable tail of an escape sequence that leaked into the command line
    ZstdWriter w(out + "/train-real-00000.jsonl.zst");
    std::ifstream in(path);
    long records = 0, examples = 0, stops = 0, skipped = 0;
    for (std::string line; std::getline(in, line);) {
        J r = J::parse(line, nullptr, false);
        if (r.is_discarded() || !r.contains("events") || r["exit"].get<int>() != 0) continue;
        std::string cmd = r["cmd"], ctx = r["ctx"];
        time_t t = r["t"].get<long>();
        char day[16];
        strftime(day, sizeof day, "%Y-%m-%d", localtime(&t));
        if ((!until.empty() && std::string(day) >= until) || cmd.empty() || cmd.size() > 300 || has_secret(ctx) || has_secret(cmd) || std::regex_search(cmd, junk)) { skipped++; continue; }
        if (std::any_of(cmd.begin(), cmd.end(), [](unsigned char c) { return c < 0x20; })) { skipped++; continue; }
        records++;
        for (auto& e : r["events"]) {
            if (!e.contains("fs")) continue;                                       // written by the Python daemon: a different prompt
            std::string typed = e["typed"];
            if (cmd.rfind(typed, 0) != 0) continue;                                // edited later: the typed text is not on the way to the final command
            J ex = {{"prompt", terllm::prompt(ctx, typed, e["cands"].get<std::vector<std::string>>(), e["fs"].get<std::vector<std::string>>())},
                    {"completion", cmd.substr(typed.size()) + "<|end|>"}, {"class", "real"}, {"template_id", "real"}, {"source", "real"}, {"kind", "target"}, {"cut", (long)typed.size()}};
            for (long k = 0; k < repeat; k++) w.write(terllm::gen::shard_line(ex));
            examples++;
            stops += typed == cmd;
        }
    }
    std::cout << "records " << records << " skipped " << skipped << " examples " << examples << " (stop examples " << stops << ") x" << repeat << " -> " << out << "/train-real-00000.jsonl.zst\n";
    return 0;
}
