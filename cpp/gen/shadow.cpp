// terllm-data export-shadow SHADOW.jsonl [--until YYYY-MM-DD] [--repeat 16] [--out data/train/v8]
// The plugin's own log as training data: every logged event (typed prefix, the history / fs candidates the daemon showed the model) of a command that
// exited 0 becomes one example, prompt exactly as the daemon built it, completion = the rest of the command that was really run (or just <|end|> when the
// prefix was already complete: the model learns to stop). Only records older than --until are used (the newer ones stay as the replay test set).
// Written as train-real-00000.jsonl.zst next to the synthetic shards, each example `repeat` times (oversampling); run it after `export`, which clears train-*.
// Default = scrubbed, for a model that is published: every word that the synthetic corpus does not know (project, host and user names, the typos of one person) is
// replaced by a neutral word, the same one everywhere inside a record, so that copying a candidate from `ls` / tab completion is still what the model learns, and the
// typed prefix is cut at the same relative place of the new word. Records with IP addresses, e-mail addresses or secret-looking words are dropped.
// --raw keeps everything as it was typed: a model for one's own machine only.
#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <set>
#include <unordered_map>

#include "gen.hpp"
#include "policy.hpp"
#include "render.hpp"
#include "zio.hpp"

using namespace terllm;
using terllm::gen::J;

namespace {

bool is_word(unsigned char c) { return isalnum(c) || c >= 0x80; }
uint64_t fnv(const std::string& s, uint64_t h = 1469598103934665603ULL) { for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; } return h; }
std::string lower(std::string s) { for (auto& c : s) c = (unsigned char)c < 0x80 ? tolower(c) : c; return s; }
bool all_digits(const std::string& s) { return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return isdigit(c); }); }

const std::regex& identity_re() {                       // IPs, e-mail addresses and secret-looking words: never in the data, also not as a replacement word
    static const std::regex re(R"(\b\d{1,3}(\.\d{1,3}){3}\b|[\w.+-]+@[\w-]+\.[\w.-]+|(?:token|secret|passw|api[_-]?key|bearer|credential|private))", std::regex::icase);
    return re;
}

struct Vocab {                                         // what the synthetic corpus knows: words that occur in it often enough are not anybody's secret
    std::unordered_map<std::string, long> count;
    std::vector<std::string> pool;                     // neutral replacement words, sorted: the same input always gives the same output
    bool pub(const std::string& w) const {
        if (w.size() <= 1 || (all_digits(w) && w.size() <= 4)) return true;
        auto it = count.find(lower(w));
        return it != count.end() && it->second >= 30;
    }
    explicit Vocab(const std::string& shard, long max_lines = 400000) {
        ZstdLines in(shard);
        std::string line;
        for (long n = 0; n < max_lines && in.next(line); n++) {
            J e = J::parse(line, nullptr, false);
            if (e.is_discarded()) continue;
            for (const char* k : {"prompt", "completion"}) {
                std::string t = e[k].get<std::string>();
                for (size_t i = 0; i < t.size();) {
                    if (!is_word(t[i])) { i++; continue; }
                    size_t j = i;
                    while (j < t.size() && is_word(t[j])) j++;
                    count[lower(t.substr(i, j - i))]++;
                    i = j;
                }
            }
        }
        for (auto& [w, c] : count)
            if (c >= 30 && c <= 3000 && w.size() >= 3 && w.size() <= 10 && std::all_of(w.begin(), w.end(), [](unsigned char ch) { return isalpha(ch) && ch < 0x80; }) && !std::regex_search(w, identity_re())) pool.push_back(w);
        std::sort(pool.begin(), pool.end());
    }
};

struct Scrubber {                                      // one per record: the same private word becomes the same neutral word in the context, the history and the command
    const Vocab& v;
    uint64_t salt;
    std::map<std::string, std::string> m;
    std::set<std::string> used;
    long leaked = 0;

    std::string alias(const std::string& w) {
        std::string key = lower(w);
        auto it = m.find(key);
        std::string a;
        if (it != m.end()) a = it->second;
        else {
            if (all_digits(w)) { a = w; for (size_t i = 0; i < a.size(); i++) a[i] = '0' + (fnv(key + std::to_string(i), salt) % 10); if (a[0] == '0') a[0] = '1'; }
            else {
                size_t idx = fnv(key, salt) % v.pool.size();
                while (used.count(v.pool[idx])) idx = (idx + 1) % v.pool.size();
                a = v.pool[idx];
            }
            used.insert(a);
            m[key] = a;
        }
        if (!all_digits(w) && isupper((unsigned char)w[0])) {                                   // Name -> Name, NAME -> NAME
            bool all_up = std::all_of(w.begin(), w.end(), [](unsigned char c) { return !isalpha(c) || isupper(c); });
            for (auto& c : a) c = all_up ? toupper(c) : c;
            if (!all_up) a[0] = toupper(a[0]);
        }
        return a;
    }
    // text with private words replaced; if cut is given, *cut_out = where the byte offset `cut` of the original lands in the result
    std::string apply(const std::string& s, size_t cut = std::string::npos, size_t* cut_out = nullptr) {
        std::string out;
        for (size_t i = 0; i < s.size();) {
            if (!is_word(s[i])) { if (cut_out && cut == i) *cut_out = out.size(); out += s[i++]; continue; }
            size_t j = i;
            while (j < s.size() && is_word(s[j])) j++;
            std::string w = s.substr(i, j - i), a = v.pub(w) ? w : alias(w);
            if (cut_out && cut >= i && cut <= j) {
                size_t k = cut - i;
                *cut_out = out.size() + (k == 0 ? 0 : k == w.size() ? a.size() : (k * a.size() + w.size() / 2) / w.size());
            }
            out += a;
            i = j;
        }
        if (cut_out && cut >= s.size()) *cut_out = out.size();
        return out;
    }
    long unknown_words(const std::string& s) const {                                           // audit: words of the result that the corpus does not know
        long n = 0;
        for (size_t i = 0; i < s.size();) {
            if (!is_word(s[i])) { i++; continue; }
            size_t j = i;
            while (j < s.size() && is_word(s[j])) j++;
            std::string w = s.substr(i, j - i);
            if (!v.pub(w) && !all_digits(w)) n++;
            i = j;
        }
        return n;
    }
};

}  // namespace

int cmd_export_shadow(int argc, char** argv) {
    std::string path, until, out = "data/train/v8", vocab;
    long repeat = 16;
    bool raw = false;
    for (int i = 0; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--until" && i + 1 < argc) until = argv[++i];
        else if (a == "--repeat" && i + 1 < argc) repeat = atol(argv[++i]);
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--vocab" && i + 1 < argc) vocab = argv[++i];
        else if (a == "--raw") raw = true;
        else path = a;
    }
    if (path.empty()) { std::cerr << "usage: terllm-data export-shadow SHADOW.jsonl [--until YYYY-MM-DD] [--repeat 16] [--out DIR] [--raw] [--vocab SYNTHETIC_SHARD]\n"; return 2; }
    std::unique_ptr<Vocab> voc;
    if (!raw) voc = std::make_unique<Vocab>(vocab.empty() ? out + "/train-00000.jsonl.zst" : vocab);
    static const std::regex junk(R"(;\d+;\d+$)");                                // the printable tail of an escape sequence that leaked into the command line
    const std::regex& identity = identity_re();
    ZstdWriter w(out + "/train-real-00000.jsonl.zst");
    std::ifstream in(path);
    long records = 0, examples = 0, stops = 0, skipped = 0, unknown = 0;
    for (std::string line; std::getline(in, line);) {
        J r = J::parse(line, nullptr, false);
        if (r.is_discarded() || !r.contains("events") || r["exit"].get<int>() != 0) continue;
        std::string cmd = r["cmd"], ctx = r["ctx"];
        time_t t = r["t"].get<long>();
        char day[16];
        strftime(day, sizeof day, "%Y-%m-%d", localtime(&t));
        if ((!until.empty() && std::string(day) >= until) || cmd.empty() || cmd.size() > 300 || has_secret(ctx) || has_secret(cmd) || std::regex_search(cmd, junk)) { skipped++; continue; }
        if (std::any_of(cmd.begin(), cmd.end(), [](unsigned char c) { return c < 0x20; })) { skipped++; continue; }
        static const std::regex esc(R"(;\d+;\d+)");
        if (!raw && (std::regex_search(cmd, identity) || std::regex_search(ctx, identity) || std::regex_search(ctx, esc))) { skipped++; continue; }
        records++;
        std::unique_ptr<Scrubber> sc;
        if (!raw) sc = std::make_unique<Scrubber>(Scrubber{*voc, fnv(std::to_string(t))});
        for (auto& e : r["events"]) {
            if (!e.contains("fs")) continue;                                       // written by the Python daemon: a different prompt
            std::string typed = e["typed"];
            if (cmd.rfind(typed, 0) != 0) continue;                                // edited later: the typed text is not on the way to the final command
            auto cands = e["cands"].get<std::vector<std::string>>();
            auto fs = e["fs"].get<std::vector<std::string>>();
            if (!raw) {                                                            // history candidates come from other shells too: they are checked on their own
                static const std::regex esc2(R"(;\d+;\d+)");
                auto bad = [&](const std::string& c) { return std::regex_search(c, identity) || std::regex_search(c, esc2); };
                cands.erase(std::remove_if(cands.begin(), cands.end(), bad), cands.end());
                fs.erase(std::remove_if(fs.begin(), fs.end(), bad), fs.end());
            }
            std::string c2 = cmd, ctx2 = ctx, typed2 = typed;
            if (!raw) {
                size_t cut2 = 0;
                c2 = sc->apply(cmd, typed.size(), &cut2);
                typed2 = c2.substr(0, cut2);
                ctx2 = sc->apply(ctx);
                std::string word2 = typed2.substr(typed2.rfind(' ') == std::string::npos ? 0 : typed2.rfind(' ') + 1);
                std::vector<std::string> c3, f3;
                for (auto& c : cands) { std::string a = sc->apply(c); if (a.rfind(typed2, 0) == 0) c3.push_back(a); }
                for (auto& f : fs) { std::string a = sc->apply(f); if (a.rfind(word2, 0) == 0) f3.push_back(a); }
                cands = c3; fs = f3;
            }
            J ex = {{"prompt", terllm::prompt(ctx2, typed2, cands, fs)}, {"completion", c2.substr(typed2.size()) + "<|end|>"}, {"class", "real"}, {"template_id", "real"}, {"source", "real"}, {"kind", "target"}, {"cut", (long)typed2.size()}};
            if (!raw) unknown += sc->unknown_words(ex["prompt"].get<std::string>() + ex["completion"].get<std::string>());
            for (long k = 0; k < repeat; k++) w.write(terllm::gen::shard_line(ex));
            examples++;
            stops += typed2 == c2;
        }
    }
    std::cout << "records " << records << " skipped " << skipped << " examples " << examples << " (stop examples " << stops << ") x" << repeat << (raw ? " RAW" : " scrubbed")
              << (raw ? "" : "; words the synthetic corpus does not know left in the output: " + std::to_string(unknown)) << " -> " << out << "/train-real-00000.jsonl.zst\n";
    return 0;
}
