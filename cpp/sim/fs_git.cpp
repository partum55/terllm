// fs.py, git.py, errors.py and fixtures.py of the Python simulator.
#include <algorithm>
#include <atomic>
#include <fstream>
#include <mutex>
#include <sstream>

#include "fixtures_data.hpp"
#include "hash.hpp"
#include "sim.hpp"

namespace terllm::sim {
using nlohmann::ordered_json;
using py::dirname;
using py::starts;

// ---------------------------------------------------------------- errors.py: harvested corpus
namespace {
std::string DATA_DIR = "data/harvest";
struct ErrEnt { int exit; std::string out, err; };
std::atomic<const std::map<std::string, ErrEnt>*> CORPUS{nullptr};
std::mutex CORPUS_MU;
}  // namespace

void set_data_dir(const std::string& dir) {                                                  // not thread-safe: call before any simulation starts
    std::lock_guard<std::mutex> l(CORPUS_MU);
    DATA_DIR = dir;
    CORPUS.store(nullptr);                                                                    // the old table is leaked: tests switch directories at most a few times
}

static const std::map<std::string, ErrEnt>& corpus() {                                       // lazy and thread-safe: generator workers all call it
    if (const auto* p = CORPUS.load(std::memory_order_acquire)) return *p;
    std::lock_guard<std::mutex> l(CORPUS_MU);
    if (const auto* p = CORPUS.load()) return *p;
    std::ifstream f(DATA_DIR + "/errors.json");
    if (!f) throw std::runtime_error("cannot read " + DATA_DIR + "/errors.json");
    ordered_json j = ordered_json::parse(f);
    auto* m = new std::map<std::string, ErrEnt>();
    for (auto& [k, e] : j.items()) (*m)[k] = {e["exit"].get<int>(), e["stdout"].get<std::string>(), e["stderr"].get<std::string>()};
    CORPUS.store(m, std::memory_order_release);
    return *m;
}

static std::string pyformat(const std::string& t, const Params& p) {                    // str.format(**p): {name}, {{ and }}
    std::string out;
    for (size_t i = 0; i < t.size(); i++) {
        char c = t[i];
        if (c == '{') {
            if (i + 1 < t.size() && t[i + 1] == '{') { out += '{'; i++; continue; }
            size_t j = t.find('}', i);
            if (j == std::string::npos) throw Unsupported("bad format string");
            auto it = p.find(t.substr(i + 1, j - i - 1));
            if (it == p.end()) throw Unsupported("missing param " + t.substr(i + 1, j - i - 1));
            out += it->second;
            i = j;
        } else if (c == '}') {
            if (i + 1 < t.size() && t[i + 1] == '}') { out += '}'; i++; continue; }
            throw Unsupported("single } in format string");
        } else {
            out += c;
        }
    }
    return out;
}

R Sim::e(const std::string& key, Params p) const {
    p["cwd"] = cwd;
    p["home"] = HOME;
    const auto& c = corpus();
    auto it = c.find(key + "|" + shell);
    if (it == c.end()) it = c.find(key + "|any");
    if (it == c.end()) throw Unsupported("no harvested error for " + key + "|" + shell);
    return R(it->second.exit, pyformat(it->second.out, p), pyformat(it->second.err, p));
}

// ---------------------------------------------------------------- fixtures.py
const Fixtures& fixtures() {
    static const Fixtures f = [] {
        ordered_json j = ordered_json::parse(FIXTURES_JSON);
        Fixtures x;
        auto pairs = [&](const char* k, std::vector<std::pair<std::string, std::string>>& out) { for (auto& e : j[k]) out.push_back({e[0], e[1]}); };
        pairs("pip_pkgs", x.pip_pkgs); pairs("apt_tools", x.apt_tools); pairs("pip_modules", x.pip_modules); pairs("typo_cmds", x.typo_cmds);
        for (auto& [d, m] : x.pip_pkgs) x.pip_map[d] = m;
        auto list = [&](const char* k, Strs& out) { for (auto& e : j[k]) out.push_back(e.get<std::string>()); };
        list("console_scripts", x.console_scripts); list("npm_pkgs", x.npm_pkgs); list("stdlib_ok", x.stdlib_ok); list("langs", x.langs); list("stdlib_modules", x.stdlib_modules);
        return x;
    }();
    return f;
}

std::vector<std::pair<std::string, std::string>> project_files(const std::string& lang, const std::string& name) {
    std::vector<std::pair<std::string, std::string>> out = {{"README.md", "# " + name + "\n"}};
    auto add = [&](const char* p, std::string c) { out.push_back({p, std::move(c)}); };
    const std::string main_c = "#include <stdio.h>\nint main(void){puts(\"hi\");return 0;}\n";
    if (lang == "python") {
        add(".gitignore", ".venv/\n__pycache__/\n"); add("requirements.txt", "requests\n"); add("app.py", "import requests\nprint('ok')\n");
        add("tests/test_app.py", "def test_ok():\n    assert True\n");
    } else if (lang == "node") {
        ordered_json pkg = {{"name", name}, {"version", "1.0.0"}, {"scripts", {{"start", "node index.js"}, {"test", "node test.js"}, {"build", "node build.js"}}},
                            {"dependencies", {{"express", "^4.18.2"}}}};
        add(".gitignore", "node_modules/\ndist/\n"); add("package.json", py::json_dumps(pkg, 2) + "\n"); add("index.js", "console.log('hello');\n");
        add("test.js", "console.log('ok');\n");
        add("build.js", "const fs = require('fs');\nfs.mkdirSync('dist', {recursive: true});\nfs.writeFileSync('dist/bundle.js', '//');\n");
    } else if (lang == "c") {
        add(".gitignore", "main\n"); add("main.c", main_c); add("Makefile", "CC=gcc\nall: main\nmain: main.c\n\t$(CC) -o main main.c\nclean:\n\trm -f main\n.PHONY: all clean\n");
    } else if (lang == "cmake") {
        add(".gitignore", "build/\n"); add("main.c", main_c); add("CMakeLists.txt", "cmake_minimum_required(VERSION 3.10)\nproject(" + name + " C)\nadd_executable(app main.c)\n");
    } else if (lang == "rust") {
        add(".gitignore", "/target\n"); add("Cargo.toml", "[package]\nname = \"" + name + "\"\nversion = \"0.1.0\"\nedition = \"2021\"\n");
        add("src/main.rs", "fn main() { println!(\"hi\"); }\n");
    } else {
        add("LICENSE", "MIT\n"); add("docs/index.md", "# " + name + " docs\n");
    }
    return out;
}

// ---------------------------------------------------------------- fs.py
NodeP Node::clone() const {
    auto n = std::make_shared<Node>(kind, content, mode, owner, target);
    for (auto& [k, c] : children) n->children.set(k, c->clone());
    if (repo) n->repo = std::make_shared<Repo>(*repo);                                      // Repo holds values only: the copy is deep
    if (archive) {
        n->archive = std::make_shared<Archive>();
        n->archive->kind = archive->kind;
        for (auto& [k, c] : archive->entries) n->archive->entries.set(k, c->clone());
    }
    return n;
}

NodeP dnode(const std::string& owner, int mode) { return std::make_shared<Node>('d', "", mode, owner); }

FS::FS() {
    root = dnode("root");
    for (auto& [p, o] : std::vector<std::pair<const char*, const char*>>{{"/etc", "root"}, {"/usr", "root"}, {"/usr/local", "root"}, {"/usr/local/bin", "root"},
                                                                         {"/usr/share", "root"}, {"/usr/lib", "root"}, {"/usr/bin", "root"}, {"/opt", "root"},
                                                                         {"/var", "root"}, {"/home", "root"}, {"/home/dev", "dev"}, {"/tmp", "dev"}, {"/srv", "dev"}})
        mkdir(p, o);
    root->children.find("etc")->get()->children.set("hosts", std::make_shared<Node>('f', "127.0.0.1 localhost\n", 0644, "root"));
}

static Strs path_parts(const std::string& path) {
    Strs out;
    for (auto& p : py::split(path, "/")) if (!p.empty()) out.push_back(p);
    return out;
}

NodeP FS::lookup(const std::string& path, bool follow) const {
    Strs parts = path_parts(path), cur;
    NodeP node = root;
    size_t i = 0;
    int hops = 0;
    while (i < parts.size()) {
        NodeP nxt;
        if (node->kind == 'd') if (auto* p = node->children.find(parts[i])) nxt = *p;
        if (!nxt) return nullptr;
        cur.push_back(parts[i]);
        i++;
        if (nxt->kind == 'l' && (follow || i < parts.size())) {
            if (++hops > 20) return nullptr;
            Strs up(cur.begin(), cur.end() - 1);
            std::string tgt = py::normpath(py::starts(nxt->target, "/") ? nxt->target : py::pjoin("/" + py::join(up, "/"), nxt->target));
            Strs np = path_parts(tgt);
            np.insert(np.end(), parts.begin() + i, parts.end());
            parts = np;
            node = root;
            cur.clear();
            i = 0;
            continue;
        }
        node = nxt;
    }
    return node;
}

std::pair<NodeP, std::string> FS::parent(const std::string& path) const {
    auto [d, name] = py::psplit(py::rstrip(path, "/").empty() ? "/" : py::rstrip(path, "/"));
    return {lookup(d), name};
}

NodeP FS::mkdir(const std::string& path, const std::string& owner) {
    NodeP cur = root;
    for (auto& part : path_parts(path)) {
        if (cur->kind != 'd') throw std::logic_error("mkdir through a non-directory");
        if (auto* p = cur->children.find(part)) { cur = *p; continue; }
        NodeP n = dnode(owner);
        cur->children.set(part, n);
        cur = n;
    }
    return cur;
}

void FS::put(const std::string& path, const std::string& content, int mode, const std::string& owner) {
    mkdir(dirname(path));
    NodeP d = lookup(dirname(path));
    if (!d || d->kind != 'd') throw std::logic_error("put into a non-directory");
    d->children.set(py::basename(path), std::make_shared<Node>('f', content, mode, owner));
}

std::vector<std::pair<std::string, NodeP>> FS::walk(const std::string& path) const {
    std::vector<std::pair<std::string, NodeP>> out, stack;
    if (NodeP node = lookup(path)) stack.push_back({py::rstrip(path, "/"), node});
    while (!stack.empty()) {
        auto [p, n] = stack.back();
        stack.pop_back();
        if (n->kind == 'd') for (auto& [name, c] : n->children) stack.push_back({p + "/" + name, c});
        out.push_back({p, n});
    }
    return out;
}

Strs FS::listdir(const std::string& path) const {
    NodeP n = lookup(path);
    if (!n || n->kind != 'd') return {};
    Strs names = n->children.keys();
    std::sort(names.begin(), names.end(), name_less);
    return names;
}

// ---------------------------------------------------------------- git.py
const Tree& Repo::tree(const std::string& cid) const {
    static const Tree empty;
    if (cid.empty()) return empty;
    auto* c = commits.find(cid);
    if (!c) throw std::logic_error("unknown commit " + cid);                                 // KeyError in Python
    return c->tree;
}

std::string Repo::head_id() const {
    auto* p = branches.find(head);
    return p ? *p : "";
}

std::string Repo::new_commit(const Strs& parents, const Tree& tr, const std::string& msg) {
    n++;
    std::string plist = "[";
    for (size_t i = 0; i < parents.size(); i++) plist += (i ? ", " : "") + (parents[i].empty() ? std::string("None") : py::repr(parents[i]));
    plist += "]";
    Strs keys = tr.keys();
    std::sort(keys.begin(), keys.end());
    std::string cid = sha1_hex(std::to_string(n) + plist + msg + py::repr(keys));
    commits.set(cid, Commit{parents, tr, msg});
    return cid;
}

std::set<std::string> Repo::ancestors(const std::string& cid) const {
    std::set<std::string> seen;
    Strs stack = {cid};
    while (!stack.empty()) {
        std::string c = stack.back();
        stack.pop_back();
        if (!c.empty() && !seen.count(c)) {
            seen.insert(c);
            auto* cm = commits.find(c);
            if (!cm) throw std::logic_error("unknown commit");
            stack.insert(stack.end(), cm->parents.begin(), cm->parents.end());
        }
    }
    return seen;
}

std::pair<std::string, RepoP> find_repo(const Sim& sim, const std::string& path) {
    std::string p = path.empty() ? sim.cwd : path;
    for (;;) {
        NodeP n = sim.fs.lookup(p);
        if (n && n->kind == 'd') if (auto* g = n->children.find(".git")) if ((*g)->repo) return {p, (*g)->repo};
        if (p == "/") return {"", nullptr};
        p = dirname(p);
        if (p.empty()) p = "/";
    }
}

Tree worktree(const Sim& sim, const std::string& root) {
    Tree out;
    for (auto& [p, n] : sim.fs.walk(root)) {
        std::string rel = p.size() > root.size() ? p.substr(root.size() + 1) : "";
        if (rel.empty() || rel == ".git" || starts(rel, ".git/") || n->kind == 'd') continue;
        out.set(rel, FileEnt{n->kind == 'f' ? n->content : "->" + n->target, (n->mode & 0100) != 0});
    }
    return out;
}

bool ignored(const Strs& patterns, const std::string& rel) {
    Strs parts = py::split(rel, "/");
    for (std::string pat : patterns) {
        bool anchored = starts(pat, "/"), dir_only = py::ends(pat, "/");
        pat = py::strip(pat, "/");
        if (anchored || py::has(pat, "/")) {
            if (py::fnmatchcase(rel, pat) || starts(rel, pat + "/")) return true;
            continue;
        }
        for (size_t i = 0; i < parts.size(); i++)
            if (py::fnmatchcase(parts[i], pat) && (!dir_only || i + 1 < parts.size())) return true;
    }
    return false;
}

Strs gitignore(const Sim& sim, const std::string& root) {
    NodeP n = sim.fs.lookup(root + "/.gitignore");
    Strs out;
    if (!n || n->kind != 'f') return out;
    for (auto& l : splitlines(n->content)) {
        std::string s = py::strip_ws(l);
        if (!s.empty() && !starts(l, "#")) out.push_back(s);
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> status_entries(const Sim& sim, const std::string& root, const Repo& repo) {
    const Tree& head = repo.tree(repo.head_id());
    Tree wt = worktree(sim, root);
    Strs pats = gitignore(sim, root);
    const Tree& idx = repo.index;
    std::vector<std::pair<std::string, std::string>> rows;
    Strs untracked;
    std::set<std::string> pset;
    for (auto& [k, _] : head) pset.insert(k);
    for (auto& [k, _] : idx) pset.insert(k);
    for (auto& [k, _] : wt) if (idx.contains(k) || !ignored(pats, k)) pset.insert(k);
    Strs paths(pset.begin(), pset.end());
    OMap<std::string> renames;                                                               // added path -> deleted path
    Strs added, deleted;
    for (auto& p : paths) {
        auto* i = idx.find(p);
        auto* h = head.find(p);
        if (i && !h && !i->content.empty()) added.push_back(p);
        if (h && !i && !h->content.empty()) deleted.push_back(p);
    }
    auto is_rename_target = [&](const std::string& d) { for (auto& [_, v] : renames) if (v == d) return true; return false; };
    for (auto& a : added)
        for (auto& d : deleted)
            if (*head.find(d) == *idx.find(a) && !is_rename_target(d)) { renames.set(a, d); break; }
    for (auto& p : paths) {
        if (repo.conflicts.count(p)) { rows.push_back({"UU", p}); continue; }
        auto* i = idx.find(p);
        auto* h = head.find(p);
        auto* w = wt.find(p);
        if (!i && !h) { untracked.push_back(p); continue; }
        char x = ' ';
        if (i && !h) x = 'A';
        else if (h && !i) x = 'D';
        else if (!(*i == *h)) x = 'M';
        if (auto* r = renames.find(p)) { rows.push_back({"R ", *r + " -> " + p}); continue; }
        if (is_rename_target(p)) continue;
        char y = ' ';
        if (i) {
            if (!w) y = 'D';
            else if (!(*w == *i)) y = 'M';
        }
        if (x != ' ' || y != ' ') rows.push_back({std::string{x, y}, p});
        if (!i && w && !ignored(pats, p)) untracked.push_back(p);
    }
    std::set<std::string> dirs;
    Strs flat;
    for (auto& u : untracked) {
        std::string top = py::split(u, "/")[0];
        bool tracked_below = false;
        for (auto& [q, _] : idx) tracked_below = tracked_below || starts(q, top + "/");
        for (auto& [q, _] : head) tracked_below = tracked_below || starts(q, top + "/");
        if (py::has(u, "/") && !tracked_below) dirs.insert(top + "/");
        else flat.push_back(u);
    }
    auto key = [](const std::pair<std::string, std::string>& r) { auto parts = py::split(r.second, " -> "); return parts.back(); };
    std::stable_sort(rows.begin(), rows.end(), [&](auto& a, auto& b) { return key(a) < key(b); });
    flat.insert(flat.end(), dirs.begin(), dirs.end());
    std::sort(flat.begin(), flat.end());
    for (auto& u : flat) rows.push_back({"??", u});
    return rows;
}

Strs short_status(const Sim& sim, const std::string& root, const Repo& repo) {
    Strs out;
    for (auto& [xy, p] : status_entries(sim, root, repo)) out.push_back(xy + " " + p);
    return out;
}

std::optional<Tracking> tracking(const Repo& repo) {
    auto* up = repo.upstream.find(repo.head);
    if (!up || up->empty() || !repo.remote_refs.contains(*up)) return std::nullopt;
    std::string mine = repo.head_id(), theirs = *repo.remote_refs.find(*up);
    std::set<std::string> a = mine.empty() ? std::set<std::string>{} : repo.ancestors(mine), t = repo.ancestors(theirs);
    int ahead = 0, behind = 0;
    for (auto& c : a) ahead += !t.count(c);
    for (auto& c : t) behind += !a.count(c);
    return Tracking{*up, ahead, behind};
}

std::string long_status(const Sim& sim, const std::string& root, const Repo& repo) {
    Strs out = {"On branch " + repo.head};
    if (auto t = tracking(repo)) {
        auto pl = [](int n) { return std::to_string(n) + " commit" + (n == 1 ? "" : "s"); };
        const std::string& up = t->up;
        if (t->ahead && t->behind) {
            out.push_back("Your branch and '" + up + "' have diverged,");
            out.push_back("and have " + std::to_string(t->ahead) + " and " + std::to_string(t->behind) + " different commits each, respectively.");
            out.push_back("  (use \"git pull\" if you want to integrate the remote branch with yours)");
        } else if (t->ahead) {
            out.push_back("Your branch is ahead of '" + up + "' by " + pl(t->ahead) + ".");
            out.push_back("  (use \"git push\" to publish your local commits)");
        } else if (t->behind) {
            out.push_back("Your branch is behind '" + up + "' by " + pl(t->behind) + ", and can be fast-forwarded.");
            out.push_back("  (use \"git pull\" to update your local branch)");
        } else {
            out.push_back("Your branch is up to date with '" + up + "'.");
        }
        out.push_back("");
    }
    if (repo.head_id().empty()) { out.push_back(""); out.push_back("No commits yet"); out.push_back(""); }
    auto rows = status_entries(sim, root, repo);
    auto word = [](char c) { return c == 'M' ? "modified:   " : c == 'A' ? "new file:   " : c == 'D' ? "deleted:    " : "renamed:    "; };
    std::vector<std::pair<char, std::string>> staged, unst;
    Strs unmerged, untr;
    for (auto& [xy, p] : rows) {
        if (xy != "??" && std::string("MADR").find(xy[0]) != std::string::npos) staged.push_back({xy[0], p});
        if (xy != "UU" && (xy[1] == 'M' || xy[1] == 'D')) unst.push_back({xy[1], p});
        if (xy == "UU") unmerged.push_back(p);
        if (xy == "??") untr.push_back(p);
    }
    bool merging = !repo.merging.empty();
    if (merging && !unmerged.empty()) {
        for (auto* l : {"You have unmerged paths.", "  (fix conflicts and run \"git commit\")", "  (use \"git merge --abort\" to abort the merge)", ""}) out.push_back(l);
    }
    if (merging && unmerged.empty()) {
        for (auto* l : {"All conflicts fixed but you are still merging.", "  (use \"git commit\" to conclude merge)", ""}) out.push_back(l);
    }
    if (!staged.empty()) {
        out.push_back("Changes to be committed:");
        if (!merging) out.push_back(!repo.head_id().empty() ? "  (use \"git restore --staged <file>...\" to unstage)" : "  (use \"git rm --cached <file>...\" to unstage)");
        for (auto& [x, p] : staged) out.push_back(std::string("\t") + word(x) + p);
        out.push_back("");
    }
    if (!unmerged.empty()) {
        out.push_back("Unmerged paths:");
        out.push_back("  (use \"git add <file>...\" to mark resolution)");
        for (auto& p : unmerged) out.push_back("\tboth modified:   " + p);
        out.push_back("");
    }
    if (!unst.empty()) {
        bool dele = std::any_of(unst.begin(), unst.end(), [](auto& u) { return u.first == 'D'; });
        out.push_back("Changes not staged for commit:");
        out.push_back(std::string("  (use \"git add") + (dele ? "/rm" : "") + " <file>...\" to update what will be committed)");
        out.push_back("  (use \"git restore <file>...\" to discard changes in working directory)");
        for (auto& [x, p] : unst) out.push_back(std::string("\t") + word(x) + p);
        out.push_back("");
    }
    if (!untr.empty()) {
        out.push_back("Untracked files:");
        out.push_back("  (use \"git add <file>...\" to include in what will be committed)");
        for (auto& p : untr) out.push_back("\t" + p);
        out.push_back("");
    }
    if (staged.empty()) {
        if (!unst.empty() || !unmerged.empty()) out.push_back("no changes added to commit (use \"git add\" and/or \"git commit -a\")");
        else if (!untr.empty()) out.push_back("nothing added to commit but untracked files present (use \"git add\" to track)");
        else out.push_back(!repo.head_id().empty() ? "nothing to commit, working tree clean" : "nothing to commit (create/copy files and use \"git add\" to track)");
    }
    return py::join(out, "\n") + "\n";
}

void write_tree(Sim& sim, const std::string& root, const Tree& tree, const Tree& old_tree) {
    std::set<std::string> all;
    for (auto& [k, _] : old_tree) all.insert(k);
    for (auto& [k, _] : tree) all.insert(k);
    for (auto& p : all) {
        auto* o = old_tree.find(p);
        auto* t = tree.find(p);
        if ((o && t && *o == *t) || (!o && !t)) continue;
        std::string full = root + "/" + p;
        if (t) {
            sim.fs.put(full, t->content, t->exec ? 0755 : 0644);
        } else {
            auto [parent, name] = sim.fs.parent(full);
            if (parent && parent->children.contains(name)) parent->children.erase(name);
            std::string d = dirname(full);
            for (;;) {
                if (d == root) break;
                NodeP n = sim.fs.lookup(d);
                if (!n || n->kind != 'd' || !n->children.empty()) break;
                auto [pp, nm] = sim.fs.parent(d);
                pp->children.erase(nm);
                d = dirname(d);
            }
        }
    }
}

RepoP init_repo(Sim& sim, const std::string& path, const std::string& branch, bool bare) {
    auto r = std::make_shared<Repo>();
    r->bare = bare;
    r->head = branch;
    NodeP d = sim.fs.mkdir(path);
    if (bare) {
        d->repo = r;
    } else {
        auto g = std::make_shared<Node>('d', "", 0755);
        g->repo = r;
        g->children.set("HEAD", std::make_shared<Node>('f', "ref: refs/heads/" + branch + "\n"));
        d->children.set(".git", g);
    }
    return r;
}

std::string commit_all_files(Sim& sim, const std::string& root, Repo& repo, const std::string& msg) {
    Tree wt = worktree(sim, root);
    repo.index = wt;
    std::string h = repo.head_id();
    std::string cid = repo.new_commit(h.empty() ? Strs{} : Strs{h}, wt, msg);
    repo.branches.set(repo.head, cid);
    return cid;
}

RepoP fx_remote(Sim& sim, const std::string& slug, const std::string& lang, const Strs& branches) {
    std::string name = py::split(slug, "/").back();
    RepoP r = init_repo(sim, "/srv/git/" + slug + ".git", "main", true);
    Tree tree;
    for (auto& [p, c] : project_files(lang, name)) tree.set(p, FileEnt{c, false});
    std::string cid = r->new_commit({}, tree, "Initial commit");
    r->branches.set("main", cid);
    for (auto& b : branches) {
        Tree t = tree;
        t.set(py::replace(b, "/", "_") + ".txt", FileEnt{b + "\n", false});
        r->branches.set(b, r->new_commit({cid}, t, "Add " + b));
    }
    return r;
}

RepoP clone(Sim& sim, const std::string& url, const std::string& dest, const std::string& branch) {
    std::string slug = url;
    bool known = false;
    for (const char* pre : {"https://github.com/", "git@github.com:", "https://gitlab.com/", "git@gitlab.com:"})
        if (starts(slug, pre)) { slug = slug.substr(strlen(pre)); known = true; break; }
    if (!known && !starts(slug, "/")) return nullptr;
    std::string src = starts(slug, "/") ? slug : "/srv/git/" + py::rstrip(slug, "/");
    std::string cand_found;
    NodeP n;
    for (const std::string& cand : {src, src + ".git", py::ends(src, ".git") ? src.substr(0, src.size() - 4) : std::string()}) {
        NodeP m = cand.empty() ? nullptr : sim.fs.lookup(cand);
        if (m && m->repo) { n = m; cand_found = cand; break; }
        if (m) {
            if (m->kind != 'd') throw std::logic_error("clone source is not a directory");
            if (auto* g = m->children.find(".git")) if ((*g)->repo) { n = *g; cand_found = cand; break; }
        }
    }
    if (!n) return nullptr;
    RepoP remote = n->repo;
    RepoP r = init_repo(sim, dest, remote->head);
    r->commits = remote->commits;
    r->remotes.set("origin", cand_found);
    for (auto& [b, c] : remote->branches) r->remote_refs.set("origin/" + b, c);
    if (!branch.empty() && r->remote_refs.contains("origin/" + branch)) r->head = branch;
    auto* hb = remote->branches.find(r->head);
    if (!hb) throw std::logic_error("remote has no head branch");
    r->branches.set(r->head, *hb);
    r->upstream.set(r->head, "origin/" + r->head);
    r->index = remote->tree(r->head_id());
    write_tree(sim, dest, r->index, Tree());
    return r;
}

}  // namespace terllm::sim
