// C++ port of datagen/sim/: a virtual filesystem, a minimal git and a shell that runs the commands of the training scenarios. Names and structure follow
// the Python modules (fs.py, git.py, gitcmd.py, shell.py, errors.py) so the two can be read side by side.
#pragma once
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "omap.hpp"
#include "pystr.hpp"

namespace terllm::sim {

using Strs = py::Strs;
inline const std::string HOME = "/home/dev";

struct Unsupported : std::runtime_error {                 // the session uses something the simulator can't model faithfully -> drop it
    using std::runtime_error::runtime_error;
};
struct ExitSignal { int code; };

// ---- harvested error corpus + fixtures --------------------------------------------------------------------------------------------------------
void set_data_dir(const std::string& dir);                // where data/harvest/errors.json lives (default: ./data/harvest)

struct Fixtures {
    std::vector<std::pair<std::string, std::string>> pip_pkgs, apt_tools, pip_modules, typo_cmds;   // pip_pkgs: dist -> module; apt_tools: (cmd, package)
    std::map<std::string, std::string> pip_map;
    Strs console_scripts, npm_pkgs, stdlib_ok, langs, stdlib_modules;
};
const Fixtures& fixtures();
std::vector<std::pair<std::string, std::string>> project_files(const std::string& lang, const std::string& name);

// ---- filesystem -------------------------------------------------------------------------------------------------------------------------------
struct Repo;
struct Node;
using NodeP = std::shared_ptr<Node>;
struct Archive {
    std::string kind;                                      // gz | xz | bz2 | tar | zip
    OMap<NodeP> entries;
};
struct Node {
    char kind;                                             // d | f | l
    std::string content;
    int mode;
    std::string owner;
    OMap<NodeP> children;                                  // directories only
    std::string target;                                    // symlinks only
    std::shared_ptr<Repo> repo;                            // Node.meta: a Repo on a .git directory or a bare repository ...
    std::shared_ptr<Archive> archive;                      // ... or an archive description on a file
    Node(char kind, std::string content = "", int mode = 0644, std::string owner = "dev", std::string target = "")
        : kind(kind), content(std::move(content)), mode(mode), owner(std::move(owner)), target(std::move(target)) {}
    NodeP clone() const;                                   // copy.deepcopy
};
NodeP dnode(const std::string& owner = "dev", int mode = 0755);

class FS {
public:
    NodeP root;
    FS();
    NodeP lookup(const std::string& path, bool follow = true) const;
    std::pair<NodeP, std::string> parent(const std::string& path) const;
    NodeP mkdir(const std::string& path, const std::string& owner = "dev");
    void put(const std::string& path, const std::string& content = "", int mode = 0644, const std::string& owner = "dev");
    std::vector<std::pair<std::string, NodeP>> walk(const std::string& path) const;   // DFS in the order of Python's stack walk
    Strs listdir(const std::string& path) const;
};

// ---- git model --------------------------------------------------------------------------------------------------------------------------------
struct FileEnt {
    std::string content;
    bool exec = false;
    bool operator==(const FileEnt& o) const { return content == o.content && exec == o.exec; }
};
using Tree = OMap<FileEnt>;
struct Commit {
    Strs parents;                                          // "" stands for None
    Tree tree;
    std::string msg;
    bool operator==(const Commit&) const = default;
};
struct StashEnt {
    OMap<std::optional<FileEnt>> mods;
    Tree unt;
    std::string head;
};
struct Repo {
    bool bare = false;
    std::string head = "main";
    OMap<std::string> branches;                            // name -> commit id ("" = None)
    OMap<Commit> commits;
    Tree index;
    OMap<std::string> remotes, remote_refs, upstream, tags, urls;
    bool has_urls = false;                                 // Python sets Repo.urls lazily
    std::vector<StashEnt> stash;
    int n = 0;
    std::string merging;                                   // "" = None
    std::set<std::string> conflicts;

    const Tree& tree(const std::string& cid) const;
    std::string head_id() const;
    std::string new_commit(const Strs& parents, const Tree& tree, const std::string& msg);
    std::set<std::string> ancestors(const std::string& cid) const;
};
using RepoP = std::shared_ptr<Repo>;

class Sim;
std::pair<std::string, RepoP> find_repo(const Sim& sim, const std::string& path = "");
Tree worktree(const Sim& sim, const std::string& root);
bool ignored(const Strs& patterns, const std::string& rel);
Strs gitignore(const Sim& sim, const std::string& root);
std::vector<std::pair<std::string, std::string>> status_entries(const Sim& sim, const std::string& root, const Repo& repo);
Strs short_status(const Sim& sim, const std::string& root, const Repo& repo);
struct Tracking { std::string up; int ahead, behind; };
std::optional<Tracking> tracking(const Repo& repo);
std::string long_status(const Sim& sim, const std::string& root, const Repo& repo);
void write_tree(Sim& sim, const std::string& root, const Tree& tree, const Tree& old_tree);
RepoP init_repo(Sim& sim, const std::string& path, const std::string& branch = "main", bool bare = false);
std::string commit_all_files(Sim& sim, const std::string& root, Repo& repo, const std::string& msg);
RepoP fx_remote(Sim& sim, const std::string& slug, const std::string& lang, const Strs& branches);
RepoP clone(Sim& sim, const std::string& url, const std::string& dest, const std::string& branch);

// ---- shell ------------------------------------------------------------------------------------------------------------------------------------
struct R {
    int code = 0;
    std::string out, err;
    bool long_ = false, v = true;
    R() = default;
    R(int code, std::string out = "", std::string err = "", bool long_ = false, bool v = true) : code(code), out(std::move(out)), err(std::move(err)), long_(long_), v(v) {}
};

struct GitSnap { std::string branch; Strs dirty; std::optional<std::string> upstream; };
struct Snapshot {
    std::string cwd;
    Strs ls;
    std::optional<GitSnap> git;
    OMap<std::string> env;
};

struct Cmd {                                               // one simple command of the parsed line
    std::vector<std::pair<std::string, bool>> words;       // (text, has unquoted glob characters)
    std::vector<std::pair<std::string, std::string>> assigns;
    struct Redir { std::string fd, op; std::optional<std::string> target; };
    std::vector<Redir> redirs;
};
using Params = std::map<std::string, std::string>;

class Sim {
public:
    std::string shell;
    FS fs;
    std::string cwd, oldpwd;
    OMap<std::string> env;
    std::optional<std::string> venv;
    std::set<std::string> fake;                            // commands installed by (opaque) apt
    std::set<int> ports;
    bool root = false;
    std::set<std::string> sys_pkgs;
    bool v = true;
    std::string shname = "bash";

    explicit Sim(const std::string& shell = "bash");
    R run(const std::string& line);                        // throws Unsupported
    Snapshot snapshot() const;
    OMap<Strs> fs_for(const std::string& cmd) const;
    std::string abs(const std::string& p) const;
    R e(const std::string& key, Params p = {}) const;
    bool can_write_dir(const std::string& d) const;
    std::string display_cwd() const;
    R c_mv(const Strs& a) { return cp_mv(a, true); }       // used by `git mv`

private:
    using Fn = R (Sim::*)(const Strs&);
    static const std::map<std::string, Fn>& commands();
    bool has_cmd(const std::string& c) const;
    R pipeline(const std::vector<Cmd>& pipe);
    R filter_grep(const Strs& args, const R& r);
    R command(const Cmd& cmd);
    R glob_nomatch(const std::string& w) const { return e("sh.nomatch", {{"pattern", w}}); }
    std::optional<Strs> glob(const std::string& pat) const;
    void write_file(const std::string& path, const std::string& text, bool append = false);
    R dispatch(const Strs& argv);
    R sudo(const Strs& args);
    R apt(const Strs& args);
    R opaque(const std::string& c, const Strs& args);
    R exec_path(const std::string& c, const Strs& args);
    R run_script(const std::string& text);

    R c_cd(const Strs&); R c_pwd(const Strs&); R c_clear(const Strs&); R c_false(const Strs&); R c_exit(const Strs&); R c_echo(const Strs&); R c_printf(const Strs&);
    R c_export(const Strs&); R c_unset(const Strs&); R c_whoami(const Strs&); R c_which(const Strs&); R c_less(const Strs&); R c_ls(const Strs&); R c_mkdir(const Strs&);
    R c_touch(const Strs&); R c_rm(const Strs&); R c_rmdir(const Strs&); R cp_mv(const Strs&, bool move); R c_cp(const Strs&); R c_mvc(const Strs&); R c_cat(const Strs&);
    R c_head(const Strs&); R c_tail(const Strs&); R c_wc(const Strs&); R c_grep(const Strs&); R c_find(const Strs&); R c_chmod(const Strs&); R c_ln(const Strs&);
    R c_source(const Strs&); R c_bash(const Strs&); R c_sh(const Strs&); R c_tar(const Strs&); R c_zip(const Strs&); R c_unzip(const Strs&); R c_wget(const Strs&);
    R c_curl(const Strs&); R c_python(const Strs&); R c_python3(const Strs&); R c_pip(const Strs&); R c_node(const Strs&); R c_npm(const Strs&); R c_gcc(const Strs&);
    R c_make(const Strs&); R c_cmake(const Strs&); R c_cargo(const Strs&); R c_fx_remote(const Strs&); R c_fx_archive(const Strs&); R c_fx_project(const Strs&);
    R c_fx_bare(const Strs&); R c_pnpm(const Strs&); R c_fx_port(const Strs&); R c_git(const Strs&);

    std::pair<std::optional<bool>, std::string> download(const std::string& url, const std::optional<std::string>& out);
    R curl_dns(const Strs& a, const std::string& host);
    std::string py_site(const std::string& venv) const { return venv + "/lib/python3.12/site-packages"; }
    bool mod_installed(const std::string& mod, const std::optional<std::string>& venv) const;
    R venv_tool(const std::string& c, const Strs& a, const std::string& venv, const std::string& argv0 = "");
    R python(const Strs& a, const std::optional<std::string>& venv, const std::string& py);
    R make_venv(const Strs& rest);
    R pip(const Strs& a, const std::optional<std::string>& venv);
    std::optional<nlohmann::ordered_json> pkg_json() const;
};

Strs npm_equiv(const Strs& a);
R git(Sim& sim, const Strs& a);                            // gitcmd.git

}  // namespace terllm::sim
