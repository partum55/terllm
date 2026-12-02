// terllmd: keeps per-shell context, runs the model in-process and answers inline-completion requests over a Unix socket (C++ port of runtime/terllmd.py).
//
// Protocol: one tab-separated line per message.
//   shell -> daemon   c <exit> <cwd> <venv> <lastcmd>   (precmd: previous command finished; lastcmd empty on the first prompt)
//                     q <seq> <buf>                     (the user typed `buf`)
//                     a                                 (the suggestion was accepted)
//   daemon -> shell   s <seq> <buf> <completion>        (an answer; there may be two per query: the instant history one, then the better hybrid one)
//                     d <seq>                           (no more answers for <seq>: a synchronous client such as bash can stop waiting)
//
// terllmd [--model FILE] [--threads 4] [--threshold 0.8] [--idle 15] [--no-fs]      the daemon
// terllmd --relay SOCK                                                               stdin <-> socket (bash cannot open a unix socket)
// terllmd --replay SHADOW.jsonl [--model FILE]                                       the logged events re-run with this model: fresh decode + probabilities of every history / fs candidate (tools/shadow_report.py reads it)
// terllmd --bench FILE [--model FILE]                                                one JSON {"prompt":...} per line in, {"ms":..,"toks":[[piece,p],..]} out (parity and latency checks)
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#include "json.hpp"
#include "model.hpp"
#include "policy.hpp"
#include "render.hpp"

extern char** environ;
using namespace terllm;
using nlohmann::ordered_json;
namespace fs = std::filesystem;

namespace {

std::string HOME, SOCK_PATH, SHADOW;
double THRESHOLD = 0.8;
double STOP_BELOW = -1;                           // decoding stops after the first token below this probability (default: min(0.5, threshold))
bool FS = true;
std::vector<std::string> BINS;
std::vector<std::string> HISTORY;                 // shared by all shells, oldest -> newest
std::mutex HISTORY_MU;
std::atomic<bool> STOP{false};

std::string getenv_or(const char* k, const std::string& d = "") {
    const char* v = getenv(k);
    return v ? v : d;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t a = 0;
    for (size_t b; (b = s.find(sep, a)) != std::string::npos; a = b + 1) out.push_back(s.substr(a, b - a));
    out.push_back(s.substr(a));
    return out;
}

std::string join_from(const std::vector<std::string>& f, size_t from) {
    std::string out;
    for (size_t i = from; i < f.size(); i++) out += (i > from ? "\t" : "") + f[i];
    return out;
}

// ---- file system views -------------------------------------------------------------------------------------------------------------------

struct Entry { std::string name; char kind; };       // kind: '/' dir, '*' executable file, ' ' other

std::optional<std::vector<Entry>> scan(const std::string& dir, size_t cap) {
    DIR* d = opendir(dir.c_str());
    if (!d) return std::nullopt;
    std::vector<Entry> out;
    while (dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (out.size() >= cap) break;
        std::string path = dir + "/" + e->d_name;
        unsigned char t = e->d_type;
        if (t == DT_LNK || t == DT_UNKNOWN) {                          // DirEntry.is_dir()/is_file() follow symlinks
            struct stat st;
            t = stat(path.c_str(), &st) != 0 ? DT_UNKNOWN : S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG : DT_UNKNOWN;
        }
        out.push_back({e->d_name, t == DT_DIR ? '/' : t == DT_REG && access(path.c_str(), X_OK) == 0 ? '*' : ' '});
    }
    closedir(d);
    return out;
}

std::vector<std::string> path_bins(const std::vector<std::string>& dirs) {
    std::set<std::string> names;
    for (auto& d : dirs) {
        if (d.empty()) continue;
        if (auto es = scan(d, SIZE_MAX)) for (auto& e : *es) if (e.kind == '*') names.insert(e.name);
    }
    return {names.begin(), names.end()};
}

std::map<std::string, std::vector<std::string>> DIR_CACHE;       // cleared at every prompt: a chmod/touch shows up with the next command
std::mutex DIR_MU;

std::string expanduser(const std::string& p) {
    return p == "~" ? HOME : p.rfind("~/", 0) == 0 ? HOME + p.substr(1) : p;
}

// render.fs_cands' view of a directory (display path, ~ allowed): [name | name/ | name*], names in `ls -A` order.
std::optional<std::vector<std::string>> listdir(const std::string& key) {
    std::string dir = expanduser(key);
    std::lock_guard<std::mutex> lock(DIR_MU);
    if (auto it = DIR_CACHE.find(dir); it != DIR_CACHE.end()) return it->second;
    auto es = scan(dir, 3000);
    if (!es) return std::nullopt;
    std::sort(es->begin(), es->end(), [](const Entry& a, const Entry& b) { return name_less(a.name, b.name); });
    std::vector<std::string> out;
    for (auto& e : *es) out.push_back(e.name + (e.kind == ' ' ? "" : std::string(1, e.kind)));
    return DIR_CACHE[dir] = out;
}

std::vector<std::string> listing(const std::string& cwd) {
    std::vector<std::string> names;
    if (auto es = scan(cwd, SIZE_MAX)) for (auto& e : *es) names.push_back(e.name);
    std::sort(names.begin(), names.end(), name_less);
    if (names.size() > 40) names.resize(40);
    return names;
}

// ---- git -----------------------------------------------------------------------------------------------------------------------------------

std::optional<std::string> run_capture(const std::vector<std::string>& argv, int timeout_ms) {
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) != 0) return std::nullopt;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    std::vector<char*> av;
    for (auto& a : argv) av.push_back(const_cast<char*>(a.c_str()));
    av.push_back(nullptr);
    std::vector<std::string> envs = {"GIT_OPTIONAL_LOCKS=0", "LC_ALL=C"};
    std::vector<char*> ev;
    for (char** e = environ; *e; e++) if (strncmp(*e, "LC_ALL=", 7) && strncmp(*e, "GIT_OPTIONAL_LOCKS=", 19)) ev.push_back(*e);
    for (auto& e : envs) ev.push_back(const_cast<char*>(e.c_str()));
    ev.push_back(nullptr);
    pid_t pid;
    int rc = posix_spawnp(&pid, av[0], &fa, nullptr, av.data(), ev.data());
    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[1]);
    if (rc != 0) { close(pipefd[0]); return std::nullopt; }
    std::string out;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    bool timed_out = false;
    for (;;) {
        int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        pollfd p{pipefd[0], POLLIN, 0};
        if (left <= 0 || poll(&p, 1, left) == 0) { timed_out = true; break; }
        char buf[4096];
        ssize_t n = read(pipefd[0], buf, sizeof buf);
        if (n <= 0) break;
        out.append(buf, n);
    }
    close(pipefd[0]);
    if (timed_out) kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    if (timed_out) return std::nullopt;
    return out;
}

std::optional<Git> git_state(const std::string& cwd) {
    auto out = run_capture({"git", "-C", cwd, "status", "--porcelain=v1", "--branch"}, 1500);
    if (!out) return std::nullopt;
    auto lines = split(*out, '\n');
    if (lines.empty() || lines[0].rfind("## ", 0) != 0) return std::nullopt;
    std::string head = lines[0].substr(3);
    head = head.substr(0, head.find(" ["));
    Git g;
    size_t dots = head.find("...");
    g.branch = head.substr(0, dots);
    if (dots != std::string::npos) g.upstream = head.substr(dots + 3);
    if (g.branch.rfind("No commits yet on ", 0) == 0) g.branch = g.branch.substr(18);
    for (size_t i = 1; i < lines.size() && g.dirty.size() < 12; i++) if (!lines[i].empty()) g.dirty.push_back(lines[i]);
    return g;
}

// ---- per-shell session ---------------------------------------------------------------------------------------------------------------------

std::string render_cwd(const std::string& cwd) {
    return cwd == HOME || cwd.rfind(HOME + "/", 0) == 0 ? "~" + cwd.substr(HOME.size()) : cwd;
}

struct Session {
    std::vector<Step> steps;
    std::string venv;
    std::vector<std::string> bins;                  // PATH + venv/bin, sorted
    ordered_json events = ordered_json::array();
    bool accepted = false;
    int cancelled = 0;                              // queries of this command whose decode was aborted by a newer keystroke
    long ctx_ms = 0;                                // how long the last `c` message took to turn into a context (git_state + listing)
    std::mutex mu;

    void log(const std::string& last, int code) {   // shadow record: context, what the model said for every typed prefix, what was run
        steps.back().cmd = "";
        std::string ctx = context(steps, steps.size() - 1, false);
        if (has_secret(ctx) || has_secret(last)) return;
        ordered_json rec = {{"t", (long)time(nullptr)}, {"ctx", ctx}, {"cmd", last}, {"exit", code}, {"events", events}, {"accepted", accepted}, {"cancelled", cancelled}, {"ctx_ms", ctx_ms}};
        std::error_code ec;
        fs::create_directories(fs::path(SHADOW).parent_path(), ec);
        std::ofstream f(SHADOW, std::ios::app);
        chmod(SHADOW.c_str(), 0600);
        f << rec.dump(-1, ' ', false, ordered_json::error_handler_t::replace) << "\n";
    }

    void update(int code, const std::string& cwd, const std::string& venv_, const std::string& last, std::optional<Git> git, long ms = 0) {
        if (!last.empty()) {
            log(last, code);
            { std::lock_guard<std::mutex> l(HISTORY_MU); HISTORY.push_back(last); }
            steps.back().cmd = last;
            steps.back().exit = code;
            if (steps.size() > 16) steps.erase(steps.begin(), steps.end() - 16);
        }
        { std::lock_guard<std::mutex> l(DIR_MU); DIR_CACHE.clear(); }
        events = ordered_json::array();
        accepted = false;
        cancelled = 0;
        ctx_ms = ms;
        venv = venv_;
        bins = BINS;
        if (!venv.empty()) {
            auto vb = path_bins({venv + "/bin"});
            std::set<std::string> all(BINS.begin(), BINS.end());
            all.insert(vb.begin(), vb.end());
            bins.assign(all.begin(), all.end());
        }
        Step st;
        st.cwd = render_cwd(cwd);
        st.ls = listing(cwd);
        st.git = std::move(git);
        if (!venv.empty()) st.env = {{"VIRTUAL_ENV", fs::path(venv).filename().string()}};
        steps.push_back(std::move(st));
    }

    struct Query { std::string prompt; std::vector<std::string> cands, fs; };

    Query prompt(const std::string& buf) {
        steps.back().cmd = buf;
        Query q;
        { std::lock_guard<std::mutex> l(HISTORY_MU); q.cands = history_cands(HISTORY, buf); }
        if (FS) q.fs = fs_cands(buf, steps.back().cwd, listdir, bins);
        q.prompt = terllm::prompt(context(steps, steps.size() - 1, false), buf, q.cands, q.fs);
        return q;
    }
};

// ---- connection ----------------------------------------------------------------------------------------------------------------------------

struct Conn {
    int fd;
    std::mutex wmu;
    bool send(const std::string& line) {
        std::lock_guard<std::mutex> l(wmu);
        for (size_t off = 0; off < line.size();) {
            ssize_t n = ::send(fd, line.data() + off, line.size() - off, MSG_NOSIGNAL);
            if (n <= 0) return false;
            off += n;
        }
        return true;
    }
};

std::atomic<int> LIVE{0};
std::atomic<long> LAST_LEFT{0};
long now_s() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

double round3(double p) { return std::round(p * 1000) / 1000; }

void handle(int fd, Model* model) {
    LIVE++;
    auto conn = std::make_shared<Conn>();
    conn->fd = fd;
    auto ses = std::make_shared<Session>();
    ses->update(0, HOME, "", "", git_state(HOME));

    struct Pending { std::mutex mu; std::condition_variable cv; std::optional<std::pair<std::string, std::string>> latest; std::atomic<bool> cancel{false}; bool done = false; };
    auto pend = std::make_shared<Pending>();

    std::thread worker([=] {
        for (;;) {
            std::pair<std::string, std::string> q;
            {
                std::unique_lock<std::mutex> l(pend->mu);
                pend->cv.wait(l, [&] { return pend->latest || pend->done; });
                if (pend->done) return;
                q = *pend->latest;
                pend->latest.reset();
                pend->cancel = false;
            }
            const auto& [seq, buf] = q;
            try {
                Session::Query sq;
                { std::lock_guard<std::mutex> l(ses->mu); sq = ses->prompt(buf); }
                std::string hist = sq.cands.empty() ? "" : sq.cands[0].substr(buf.size());          // the zsh-autosuggestions answer, instantly
                if (hist.find('\n') != std::string::npos) hist.clear();
                if (!hist.empty() && !conn->send("s\t" + seq + "\t" + buf + "\t" + hist + "\n")) return;
                auto t0 = std::chrono::steady_clock::now();
                auto toks = model->complete(sq.prompt, pend->cancel, STOP_BELOW);
                long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
                if (pend->cancel) {                                                                    // a newer query is waiting; the instant history answer was still shown
                    std::lock_guard<std::mutex> l(ses->mu);
                    ses->cancelled++;
                    if (!hist.empty()) ses->events.push_back({{"typed", buf}, {"toks", ordered_json::array()}, {"shown", hist}, {"cands", sq.cands}, {"fs", sq.fs}, {"ms", ms}, {"src", "hist"}, {"cancelled", true}});
                    continue;
                }
                std::string comp = trim_partial_utf8(confident_prefix(toks, THRESHOLD));
                if (comp.find('\n') != std::string::npos) comp.clear();
                if (comp.empty()) comp = hist;                                                         // hybrid: the model first, history as the fallback
                std::string fs_one;                                                                    // third tier (fish-like): the only file/dir/command that tab completion offers
                if (comp.empty() && sq.fs.size() == 1) {
                    size_t sp = buf.rfind(' ');
                    std::string word = sp == std::string::npos ? buf : buf.substr(sp + 1);
                    if (sq.fs[0].size() > word.size() && sq.fs[0].rfind(word, 0) == 0 && sq.fs[0].find('\n') == std::string::npos) comp = fs_one = sq.fs[0].substr(word.size());
                }
                {
                    std::lock_guard<std::mutex> l(ses->mu);
                    ordered_json tj = ordered_json::array();
                    for (auto& [t, p] : toks) tj.push_back({t, round3(p)});
                    ses->events.push_back({{"typed", buf}, {"toks", tj}, {"shown", comp}, {"cands", sq.cands}, {"fs", sq.fs}, {"ms", ms}, {"src", comp.empty() ? "" : comp == fs_one ? "fs" : comp == hist ? "hist" : "model"}});
                }
                if (!comp.empty() && comp != hist && !conn->send("s\t" + seq + "\t" + buf + "\t" + comp + "\n")) return;
                if (!conn->send("d\t" + seq + "\n")) return;
            } catch (const std::exception& e) {                                                        // never break the shell
                std::cerr << "query failed: " << e.what() << "\n";
                if (!conn->send("d\t" + seq + "\n")) return;
            }
        }
    });

    std::string acc;
    char chunk[8192];
    for (ssize_t n; (n = recv(fd, chunk, sizeof chunk, 0)) > 0;) {
        acc.append(chunk, n);
        for (size_t nl; (nl = acc.find('\n')) != std::string::npos; acc.erase(0, nl + 1)) {
            auto f = split(acc.substr(0, nl), '\t');
            if (f[0] == "c" && f.size() >= 5) {
                int code = atoi(f[1].c_str());
                auto t0 = std::chrono::steady_clock::now();
                auto git = git_state(f[2]);                                                            // outside the session lock: up to 1.5 s
                long git_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
                std::lock_guard<std::mutex> l(ses->mu);
                ses->update(code, f[2], f[3], join_from(f, 4), std::move(git), git_ms);
            } else if (f[0] == "a") {
                std::lock_guard<std::mutex> l(ses->mu);
                ses->accepted = true;
            } else if (f[0] == "q" && f.size() >= 3) {
                std::lock_guard<std::mutex> l(pend->mu);
                pend->latest = std::make_pair(f[1], join_from(f, 2));
                pend->cancel = true;                                                                   // abort the decode of an older prefix
                pend->cv.notify_one();
            }
        }
    }
    { std::lock_guard<std::mutex> l(pend->mu); pend->done = true; pend->cancel = true; pend->cv.notify_one(); }
    worker.join();
    close(fd);
    LAST_LEFT = now_s();
    LIVE--;
}

// ---- entry points --------------------------------------------------------------------------------------------------------------------------

int relay(const std::string& path) {
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
    if (connect(s, (sockaddr*)&a, sizeof a) != 0) return 1;
    pollfd p[2] = {{0, POLLIN, 0}, {s, POLLIN, 0}};
    char buf[65536];
    for (;;) {
        if (poll(p, 2, -1) < 0) { if (errno == EINTR) continue; return 1; }
        for (int i = 0; i < 2; i++) {
            if (!(p[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = read(p[i].fd, buf, sizeof buf);
            if (n <= 0) return 0;
            for (ssize_t off = 0; off < n;) {
                ssize_t w = write(i == 0 ? s : 1, buf + off, n - off);
                if (w <= 0) return 0;
                off += w;
            }
        }
    }
}

std::string exe_dir() {
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    return n > 0 ? fs::path(std::string(buf, n)).parent_path().string() : ".";
}

// The logged events of a shadow log re-run with the current model: same prompt (context + typed + the logged candidates), a fresh greedy decode, and
// the model's probability of every history / fs candidate. Output = the shadow record with `toks` replaced (the old ones are in `toks_logged`) plus
// `cand_toks` / `fs_toks` ([[piece, p], ..] per candidate, last piece "<|end|>"; null when the candidate does not extend what was typed).
int replay(const std::string& path, Model& m) {
    std::atomic<bool> never{false};
    std::ifstream in(path);
    auto tj = [](const std::vector<Tok>& v) { ordered_json a = ordered_json::array(); for (auto& [t, p] : v) a.push_back({t, round3(p)}); return a; };
    long n = 0;
    for (std::string line; std::getline(in, line);) {
        auto rec = ordered_json::parse(line, nullptr, false);
        if (rec.is_discarded() || !rec.contains("events")) continue;
        for (auto& e : rec["events"]) {
            if (!e.contains("fs")) continue;                                     // written by the Python daemon: a different prompt
            std::string typed = e["typed"], pr = terllm::prompt(rec["ctx"], typed, e["cands"].get<std::vector<std::string>>(), e["fs"].get<std::vector<std::string>>());
            e["toks_logged"] = e["toks"];
            e["toks"] = tj(m.complete(pr, never, STOP_BELOW));
            size_t sp = typed.rfind(' ');
            std::string word = sp == std::string::npos ? typed : typed.substr(sp + 1);
            ordered_json ct = ordered_json::array(), ft = ordered_json::array();
            for (auto& c : e["cands"]) {
                std::string cs = c;
                ct.push_back(cs.size() > typed.size() && cs.rfind(typed, 0) == 0 ? tj(m.score(pr, cs.substr(typed.size()), never)) : ordered_json(nullptr));
            }
            for (auto& c : e["fs"]) {
                std::string cs = c;
                ft.push_back(cs.size() > word.size() && cs.rfind(word, 0) == 0 ? tj(m.score(pr, cs.substr(word.size()), never)) : ordered_json(nullptr));
            }
            e["cand_toks"] = ct;
            e["fs_toks"] = ft;
            if (++n % 200 == 0) std::cerr << n << " events\n";
        }
        std::cout << rec.dump(-1, ' ', false, ordered_json::error_handler_t::replace) << "\n";
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    HOME = getenv_or("HOME");
    if (HOME.empty()) if (auto* pw = getpwuid(getuid())) HOME = pw->pw_dir;
    std::string model_path = exe_dir() + "/../models/gguf/" + TERLLM_MODEL;
    int threads = 4;
    double idle = 15;
    std::string bench, replay_path;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&] { if (i + 1 >= argc) { std::cerr << "missing value for " << a << "\n"; exit(2); } return std::string(argv[++i]); };
        if (a == "--relay") return relay(next());
        else if (a == "--model") model_path = next();
        else if (a == "--threads") threads = atoi(next().c_str());
        else if (a == "--threshold") THRESHOLD = atof(next().c_str());
        else if (a == "--idle") idle = atof(next().c_str());
        else if (a == "--no-fs") FS = false;
        else if (a == "--bench") bench = next();
        else if (a == "--replay") replay_path = next();
        else if (a == "--stop-below") STOP_BELOW = atof(next().c_str());
        else { std::cerr << "usage: terllmd [--model FILE] [--threads N] [--threshold P] [--idle MIN] [--stop-below P] [--no-fs] | --relay SOCK | --bench FILE | --replay SHADOW.jsonl\n"; return 2; }
    }
    if (STOP_BELOW < 0) STOP_BELOW = std::min(0.5, THRESHOLD);
    if (!replay_path.empty()) {
        Model m(model_path, threads);
        return replay(replay_path, m);
    }
    if (!bench.empty()) {
        Model m(model_path, threads);
        std::atomic<bool> never{false};
        std::ifstream in(bench);
        for (std::string line; std::getline(in, line);) {
            auto t0 = std::chrono::steady_clock::now();
            auto toks = m.complete(ordered_json::parse(line)["prompt"].get<std::string>(), never, STOP_BELOW);
            double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            ordered_json tj = ordered_json::array();
            for (auto& [t, p] : toks) tj.push_back({t, p});
            std::cout << ordered_json{{"ms", ms}, {"toks", tj}}.dump(-1, ' ', false, ordered_json::error_handler_t::replace) << "\n";
        }
        return 0;
    }
    SOCK_PATH = getenv_or("TERLLM_SOCK", getenv_or("XDG_RUNTIME_DIR", "/tmp") + "/terllm.sock");
    SHADOW = getenv_or("XDG_DATA_HOME", HOME + "/.local/share") + "/terllm/shadow.jsonl";

    int lock = open((SOCK_PATH + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);     // one daemon per socket, held for our lifetime
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) { std::cerr << "terllmd is already running\n"; return 0; }

    std::string hf = getenv_or("HISTFILE");                                  // a plugin may pass an empty HISTFILE
    if (hf.empty()) hf = HOME + "/.zsh_history";
    if (std::ifstream f(hf); f) {
        std::stringstream ss;
        ss << f.rdbuf();
        HISTORY = parse_history(ss.str());
    }
    {
        std::vector<std::string> dirs = split(getenv_or("PATH"), ':');
        BINS = path_bins(dirs);
    }

    std::unique_ptr<Model> model;
    try {
        model = std::make_unique<Model>(model_path, threads);
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }

    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, SOCK_PATH.c_str(), sizeof a.sun_path - 1);
    unlink(SOCK_PATH.c_str());
    if (bind(ls, (sockaddr*)&a, sizeof a) != 0 || listen(ls, 16) != 0) { perror("bind"); return 1; }
    chmod(SOCK_PATH.c_str(), 0600);
    for (int sig : {SIGTERM, SIGINT, SIGHUP}) signal(sig, [](int) { STOP = true; });
    LAST_LEFT = now_s();

    while (!STOP) {
        pollfd p{ls, POLLIN, 0};
        if (poll(&p, 1, 1000) > 0) {
            int fd = accept4(ls, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd >= 0) std::thread(handle, fd, model.get()).detach();
        }
        if (idle > 0 && LIVE == 0 && now_s() - LAST_LEFT > idle * 60) break;   // nobody connected for `idle` minutes: the next terminal starts us again
    }
    unlink(SOCK_PATH.c_str());
    _exit(0);                                                                    // detached connection threads may still be running
}
