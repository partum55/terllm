// Port of the runtime half of datagen/render.py: the prompt format shared by training and the daemon. Strings are UTF-8; Python's
// character counts and slices are reproduced on code points.
#pragma once
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace terllm {

constexpr int MAX_CANDS = 3, CAND_CHARS = 160, HIST = 6, LS_MAX = 30, GIT_MAX = 8, FS_SHOW = 8, FS_MATCHES = 20;

struct Git {
    std::string branch, upstream;            // upstream empty = none
    std::vector<std::string> dirty;
};

struct Step {                                // what render.context reads from a session step
    std::string cwd;
    std::vector<std::string> ls;
    std::optional<Git> git;
    std::vector<std::pair<std::string, std::string>> env;
    std::string cmd;
    int exit = 0;
    std::string stderr_, stdout_, nl;        // nl empty = no natural-language query
};

std::string context(const std::vector<Step>& steps, size_t i, bool io);
std::string prompt(const std::string& ctx, const std::string& typed, const std::vector<std::string>& cands, const std::vector<std::string>& fs);
std::vector<std::string> history_cands(const std::vector<std::string>& history, const std::string& typed);   // history: oldest -> newest

std::string normpath(const std::string& p);                  // posixpath.normpath
std::string fs_key(const std::string& cwd, const std::string& d);
// listdir(key) -> [name | name/ | name*] or nullopt when unreadable; bins: sorted command names.
using ListDir = std::function<std::optional<std::vector<std::string>>(const std::string&)>;
std::vector<std::string> fs_cands(const std::string& typed, const std::string& cwd, const ListDir& listdir, const std::vector<std::string>& bins);

// Sort order of `ls -A` in the simulator and the daemon: (lower().lstrip("."), s). ponytail: ASCII-only lower(), non-ASCII names sort by bytes.
bool name_less(const std::string& a, const std::string& b);
size_t cp_len(const std::string& s);                          // code points, like len(str)

}  // namespace terllm
