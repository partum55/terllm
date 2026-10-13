// gitcmd.py: git subcommands on top of the snapshot model.
#include <algorithm>
#include <functional>

#include "sim.hpp"

namespace terllm::sim {
using py::has;
using py::starts;

namespace {

const Strs URL_PREFIXES = {"https://github.com/", "git@github.com:", "https://gitlab.com/", "git@gitlab.com:"};

std::string short_id(const std::string& cid) {                                              // cid[:7]; None -> TypeError
    if (cid.empty()) throw std::logic_error("short(None)");
    return cid.substr(0, 7);
}

std::string rel(const Sim& sim, const std::string& root, const std::string& arg) {
    std::string p = sim.abs(arg);
    if (p != root && !starts(p, root + "/")) throw Unsupported("path outside repo");
    return p == root ? "" : p.substr(root.size() + 1);
}

bool under(const std::string& path, const std::string& pref) { return pref.empty() || path == pref || starts(path, pref + "/"); }

RepoP remote_repo(const Sim& sim, const Repo& repo, const std::string& name) {
    auto* p = repo.remotes.find(name);
    NodeP n = p ? sim.fs.lookup(*p) : nullptr;
    return n ? n->repo : nullptr;
}

std::string url_of(const Repo& repo, const std::string& name) {
    if (repo.has_urls) if (auto* u = repo.urls.find(name)) if (!u->empty()) return *u;
    auto* r = repo.remotes.find(name);
    if (!r) throw std::logic_error("no remote " + name);
    return *r;
}

bool fetch(const Sim& sim, Repo& repo, const std::string& name) {
    RepoP rr = remote_repo(sim, repo, name);
    if (!rr) return false;
    for (auto& [k, c] : rr->commits) repo.commits.set(k, c);
    for (auto& k : repo.remote_refs.keys())
        if (starts(k, name + "/") && !rr->branches.contains(k.substr(name.size() + 1))) repo.remote_refs.erase(k);
    for (auto& [b, c] : rr->branches) repo.remote_refs.set(name + "/" + b, c);
    return true;
}

std::string resolve_commit(const Repo& repo, const std::string& spec) {                    // "" = None
    size_t t = spec.find('~');
    std::string base = spec.substr(0, t), n = t == std::string::npos ? "" : spec.substr(t + 1);
    std::string cid;
    if (base == "HEAD" || base.empty()) cid = repo.head_id();
    else if (auto* b = repo.branches.find(base); b && !b->empty()) cid = *b;
    else if (auto* r = repo.remote_refs.find(base); r && !r->empty()) cid = *r;
    else if (repo.commits.contains(base)) cid = base;
    long times = (py::isdigit(n) || n.empty()) ? (n.empty() ? 0 : py::to_int(n)) : 0;
    for (long i = 0; i < times; i++) {
        if (cid.empty()) break;
        auto* c = repo.commits.find(cid);
        if (!c) throw std::logic_error("unknown commit");
        cid = c->parents.empty() ? "" : c->parents[0];
    }
    return cid;
}

std::set<std::string> changed_between(const Tree& a, const Tree& b) {
    std::set<std::string> out;
    for (auto& [p, v] : a) { auto* o = b.find(p); if (!o || !(*o == v)) out.insert(p); }
    for (auto& [p, v] : b) { auto* o = a.find(p); if (!o || !(*o == v)) out.insert(p); }
    return out;
}

std::set<std::string> dirty_paths(const Sim& sim, const std::string& root, const Repo& repo) {
    std::set<std::string> out;
    for (auto& [xy, p] : status_entries(sim, root, repo)) if (xy != "??" && !has(p, " -> ")) out.insert(p);
    return out;
}

std::string put_mode_path(const std::string& root, const std::string& p) { return root + "/" + p; }
void put_ent(Sim& sim, const std::string& root, const std::string& p, const FileEnt& v) { sim.fs.put(put_mode_path(root, p), v.content, v.exec ? 0755 : 0644); }

std::string first_line(const std::string& msg) {                                           // msg.splitlines()[0]
    auto l = splitlines(msg);
    if (l.empty()) throw std::logic_error("empty message");
    return l[0];
}

bool flag_in(const Strs& a, std::initializer_list<const char*> names) {
    for (auto& x : a) for (auto* n : names) if (x == n) return true;
    return false;
}
Strs flags_of(const Strs& a) { Strs o; for (auto& x : a) if (starts(x, "-")) o.push_back(x); return o; }
Strs pos_of(const Strs& a) { Strs o; for (auto& x : a) if (!starts(x, "-")) o.push_back(x); return o; }

R restore_paths(Sim& sim, const std::string& root, Repo& repo, const Strs& paths, bool staged);

// ---------------------------------------------------------------- init / clone / config
R c_init(Sim& sim, const Strs& args) {
    std::string branch = "main", d = ".";
    bool bare = false;
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "-b" || args[i] == "--initial-branch") branch = args.at(++i);
        else if (args[i] == "--bare") bare = true;
        else if (!starts(args[i], "-")) d = args[i];
    }
    std::string p = sim.abs(d);
    NodeP n = sim.fs.lookup(p);
    bool again = n && n->children.contains(".git");
    if (!n && !sim.can_write_dir(py::dirname(p))) throw Unsupported("init denied");
    if (again) return R(0, "Reinitialized existing Git repository in " + p + "/.git/\n");
    init_repo(sim, p, branch, bare);
    return R(0, "Initialized empty Git repository in " + p + "/.git/\n");
}

R c_clone(Sim& sim, const Strs& args) {
    std::string branch;
    Strs pos;
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "-b" || args[i] == "--branch") branch = args.at(++i);
        else if (args[i] == "--depth" || args[i] == "--origin" || args[i] == "-o") i++;
        else if (!starts(args[i], "-")) pos.push_back(args[i]);
    }
    if (pos.empty()) throw Unsupported("clone args");
    const std::string& url = pos[0];
    std::string name;
    if (pos.size() > 1) name = pos[1];
    else {
        name = py::split(py::split(py::rstrip(url, "/"), "/").back(), ":").back();
        if (py::ends(name, ".git")) name.resize(name.size() - 4);
    }
    std::string dest = sim.abs(name);
    NodeP n = sim.fs.lookup(dest);
    if (n && (n->kind != 'd' || !n->children.empty())) return sim.e("git.clone.exists", {{"dir", name}});
    if (!sim.can_write_dir(py::dirname(dest))) throw Unsupported("clone denied");
    RepoP repo = clone(sim, url, dest, branch);
    if (!repo) throw Unsupported("clone source unknown");
    repo->has_urls = true;
    repo->urls = OMap<std::string>();
    repo->urls.set("origin", url);
    if (!branch.empty() && repo->head != branch) throw Unsupported("clone -b missing");
    return R(0, "", "Cloning into '" + name + "'...\n");
}

R c_config(Sim&, const Strs& args) {
    Strs a;
    for (auto& x : args) if (!starts(x, "--")) a.push_back(x);
    if (a.size() == 2) return R(0);
    throw Unsupported("git config read");
}

// ---------------------------------------------------------------- status / add / commit
R c_status(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    std::string flags, longs;
    for (auto& x : args) if (starts(x, "-") && !starts(x, "--")) flags += x.substr(1);
    Strs ll;
    for (auto& x : args) if (starts(x, "--")) ll.push_back(x);
    flags += py::join(ll, " ");
    std::string first = py::split(flags, " ")[0];
    if (has(flags, "porcelain") || has(first, "s") || has(flags, "short") || has(first, "b")) {
        Strs lines = short_status(sim, root, repo);
        if (has(first, "b") || has(flags, "branch")) {
            auto t = tracking(repo);
            std::string h = "## " + repo.head + (t ? "..." + t->up : "");
            if (t && (t->ahead || t->behind)) {
                Strs parts;
                if (t->ahead) parts.push_back("ahead " + std::to_string(t->ahead));
                if (t->behind) parts.push_back("behind " + std::to_string(t->behind));
                h += " [" + py::join(parts, ", ") + "]";
            }
            lines.insert(lines.begin(), h);
        }
        std::string out;
        for (auto& l : lines) out += l + "\n";
        return R(0, out);
    }
    return R(0, long_status(sim, root, repo));
}

void stage(Sim& sim, const std::string& root, Repo& repo, const std::string& rel_path) {
    Tree wt = worktree(sim, root);
    Strs pats = gitignore(sim, root);
    for (auto& [p, v] : wt) if (under(p, rel_path) && !ignored(pats, p)) { repo.index.set(p, v); repo.conflicts.erase(p); }
    for (auto& p : repo.index.keys()) if (under(p, rel_path) && !wt.contains(p)) { repo.index.erase(p); repo.conflicts.erase(p); }
}

R c_add(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    Strs flags = flags_of(args), paths = pos_of(args);
    for (auto& f : flags) if (!flag_in({f.c_str()}, {"-A", "--all", "-u", "--update", "-f", "-v", "--verbose"})) throw Unsupported("add flag");
    if (has(flags, "-f")) throw Unsupported("add -f");
    Tree wt = worktree(sim, root);
    if (paths.empty()) {
        if (has(flags, "-A") || has(flags, "--all")) paths = {root};
        else throw Unsupported("add nothing");
    }
    for (auto& p : paths) {
        std::string r = rel(sim, root, p);
        if (has(flags, "-u") || has(flags, "--update")) {
            for (auto& q : repo.index.keys()) {
                if (!under(q, r)) continue;
                if (auto* w = wt.find(q)) repo.index.set(q, *w);
                else repo.index.erase(q);
            }
            continue;
        }
        bool exists = false;
        for (auto& [q, _] : wt) exists = exists || under(q, r);
        for (auto& [q, _] : repo.index) exists = exists || under(q, r);
        if (!exists) return sim.e("git.add.nomatch", {{"path", p}});
        if (!r.empty() && wt.contains(r) && ignored(gitignore(sim, root), r) && !repo.index.contains(r)) throw Unsupported("add ignored file");
        stage(sim, root, repo, r);
    }
    return R(0);
}

R c_commit(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    Strs msgs;
    bool amend = false, allow_empty = false, autoc = false, noedit = false;
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& x = args[i];
        if (x == "-m" || x == "--message") msgs.push_back(args.at(++i));
        else if (starts(x, "-m") && x.size() > 2 && !starts(x, "--")) msgs.push_back(x.substr(2));
        else if (x == "--amend") amend = true;
        else if (x == "--allow-empty") allow_empty = true;
        else if (x == "--no-edit") noedit = true;
        else if (starts(x, "-") && !starts(x, "--") && x.find_first_not_of("amqv", 1) == std::string::npos) {
            if (has(x.substr(1), "a")) autoc = true;
            if (has(x.substr(1), "m")) msgs.push_back(args.at(++i));
        } else if (x == "-q" || x == "--quiet" || x == "-a" || x == "--all") autoc = autoc || x == "-a" || x == "--all";
        else throw Unsupported("commit flag " + x);
    }
    if (autoc) {
        Tree wt = worktree(sim, root);
        for (auto& p : repo.index.keys()) {
            if (auto* w = wt.find(p)) repo.index.set(p, *w);
            else repo.index.erase(p);
        }
    }
    if (!repo.conflicts.empty()) {
        Strs fl;
        for (auto& p : repo.conflicts) fl.push_back("U\t" + p);
        return sim.e("git.commit.unmerged", {{"files", py::join(fl, "\n")}});
    }
    bool merging = !repo.merging.empty();
    if (msgs.empty() && !(merging && noedit) && !(amend && noedit)) throw Unsupported("commit needs editor");
    std::string head = repo.head_id();
    if (!amend && !merging && !allow_empty && repo.index == repo.tree(head)) return R(1, long_status(sim, root, repo));
    std::string msg = py::join(msgs, "\n\n");
    if (msg.empty()) {
        if (amend) { auto* c = repo.commits.find(head); if (!c) throw std::logic_error("amend without commits"); msg = c->msg; }
        else msg = "Merge branch '" + repo.merging + "'";
    }
    Strs parents;
    if (amend) { auto* c = repo.commits.find(head); if (!c) throw std::logic_error("amend without commits"); parents = c->parents; }
    else if (!head.empty()) parents = {head};
    if (merging) {
        std::string t;
        if (auto* b = repo.branches.find(repo.merging); b && !b->empty()) t = *b;
        else if (auto* r = repo.remote_refs.find(repo.merging)) t = *r;
        parents.push_back(t);
    }
    std::string cid = repo.new_commit(parents, repo.index, msg);
    repo.branches.set(repo.head, cid);
    repo.merging.clear();
    size_t changed = changed_between(repo.index, !parents.empty() ? repo.tree(parents[0]) : Tree()).size();
    return R(0, "[" + repo.head + (parents.empty() ? " (root-commit)" : "") + " " + short_id(cid) + "] " + first_line(msg) + "\n " + std::to_string(changed) + " file" +
                    (changed != 1 ? "s" : "") + " changed\n");
}

// ---------------------------------------------------------------- branches
std::optional<R> switch_to(Sim& sim, const std::string& root, Repo& repo, const std::string& name, const std::string& create_from = "") {
    std::string target = create_from;
    if (target.empty()) { auto* b = repo.branches.find(name); if (!b) throw std::logic_error("KeyError " + name); target = *b; }
    const Tree old = repo.tree(repo.head_id());
    const Tree nw = repo.tree(target);
    auto ch = changed_between(old, nw), dirty = dirty_paths(sim, root, repo);
    Strs clash;
    for (auto& p : ch) if (dirty.count(p)) clash.push_back(p);
    if (!clash.empty()) return sim.e("git.checkout.dirty", {{"files", py::join(clash, "\n\t")}});
    write_tree(sim, root, nw, old);
    repo.index = nw;
    repo.head = name;
    return std::nullopt;
}

std::optional<R> start_branch(Sim& sim, Repo& repo, const std::string& name, const std::string& start, const std::string& track = "") {
    if (repo.branches.contains(name)) return sim.e("git.branch.exists", {{"name", name}});
    std::string cid = !start.empty() ? resolve_commit(repo, start) : repo.head_id();
    repo.branches.set(name, cid);
    if (!track.empty()) repo.upstream.set(name, track);
    return std::nullopt;
}

R tracked_switch(Sim& sim, const std::string& root, Repo& repo, const std::string& name) {
    const std::string ref = "origin/" + name;
    std::string cid = *repo.remote_refs.find(ref);
    if (auto err = switch_to(sim, root, repo, name, cid)) return *err;
    repo.branches.set(name, *repo.remote_refs.find(ref));
    repo.upstream.set(name, ref);
    return R(0, "branch '" + name + "' set up to track '" + ref + "'.\n", "Switched to a new branch '" + name + "'\n");
}

R c_checkout(Sim& sim, const Strs& args_in, const std::string& root, Repo& repo) {
    Strs args = args_in;
    if (!args.empty() && (args[0] == "-b" || args[0] == "-B")) {
        std::string name = args.at(1);
        std::string start = args.size() > 2 ? args[2] : "";
        if (repo.branches.contains(name) && args[0] == "-b") return sim.e("git.branch.exists", {{"name", name}});
        std::string cid = !start.empty() ? resolve_commit(repo, start) : repo.head_id();
        std::string track = !start.empty() && repo.remote_refs.contains(start) ? start : "";
        if (auto err = switch_to(sim, root, repo, name, cid)) return *err;
        repo.branches.set(name, cid);
        if (!track.empty()) repo.upstream.set(name, track);
        return R(0, "", "Switched to a new branch '" + name + "'\n");
    }
    if (!args.empty() && args[0] == "--") return restore_paths(sim, root, repo, Strs(args.begin() + 1, args.end()), false);
    if (args.size() == 1 && args[0] == "-") throw Unsupported("checkout -");
    if (args.size() == 1) {
        const std::string& name = args[0];
        if (repo.branches.contains(name)) {
            if (name == repo.head) return R(0, "", "Already on '" + name + "'\n");
            if (auto err = switch_to(sim, root, repo, name)) return *err;
            return R(0, "", "Switched to branch '" + name + "'\n");
        }
        if (repo.remote_refs.contains("origin/" + name)) return tracked_switch(sim, root, repo, name);
        Tree wt = worktree(sim, root);
        std::string r = rel(sim, root, name);
        bool any = false;
        for (auto& [p, _] : wt) any = any || under(p, r);
        for (auto& [p, _] : repo.index) any = any || under(p, r);
        if (any) return restore_paths(sim, root, repo, {name}, false);
        return sim.e("git.checkout.nomatch", {{"name", name}});
    }
    return restore_paths(sim, root, repo, args, false);
}

R c_switch(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    if (!args.empty() && (args[0] == "-c" || args[0] == "-C")) {
        std::string name = args.at(1);
        if (repo.branches.contains(name) && args[0] == "-c") return sim.e("git.branch.exists", {{"name", name}});
        std::string cid = repo.head_id();
        if (auto err = switch_to(sim, root, repo, name, cid)) return *err;
        repo.branches.set(name, cid);
        return R(0, "", "Switched to a new branch '" + name + "'\n");
    }
    if (args.size() != 1 || starts(args[0], "-")) throw Unsupported("switch form");
    const std::string& name = args[0];
    if (repo.branches.contains(name)) {
        if (name == repo.head) return R(0, "", "Already on '" + name + "'\n");
        if (auto err = switch_to(sim, root, repo, name)) return *err;
        return R(0, "", "Switched to branch '" + name + "'\n");
    }
    if (repo.remote_refs.contains("origin/" + name)) return tracked_switch(sim, root, repo, name);
    return sim.e("git.switch.invalid", {{"name", name}});
}

R c_branch(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    Strs flags = flags_of(args), pos = pos_of(args);
    if (has(flags, "--show-current")) return R(0, repo.head + "\n");
    for (auto& f : flags) {
        if (starts(f, "--set-upstream-to=") || f == "-u") {
            std::string up;
            if (has(f, "=")) up = f.substr(f.find('=') + 1);
            else { if (pos.empty()) throw std::logic_error("pop from empty list"); up = pos.front(); pos.erase(pos.begin()); }
            if (!repo.remote_refs.contains(up)) return sim.e("git.branch.badupstream", {{"name", up}});
            std::string b = !pos.empty() ? pos[0] : repo.head;
            repo.upstream.set(b, up);
            return R(0, "branch '" + b + "' set up to track '" + up + "'.\n");
        }
    }
    if (has(flags, "-d") || has(flags, "-D")) {
        for (auto& b : pos) {
            if (!repo.branches.contains(b)) return sim.e("git.branch.notfound", {{"name", b}});
            if (b == repo.head) return sim.e("git.branch.delete_current", {{"name", b}, {"path", root}});
            repo.branches.erase(b);
            repo.upstream.erase(b);
        }
        std::string out;
        for (auto& b : pos) out += "Deleted branch " + b + " (was abc1234).\n";
        return R(0, out);
    }
    if (has(flags, "-m") || has(flags, "-M")) {
        std::string old_, new_;
        if (pos.size() == 2) { old_ = pos[0]; new_ = pos[1]; } else { old_ = repo.head; new_ = pos.at(0); }
        auto* ob = repo.branches.find(old_);
        if (!ob) return sim.e("git.branch.notfound", {{"name", old_}});
        std::string cid = *ob;
        repo.branches.erase(old_);
        repo.branches.set(new_, cid);
        if (auto* u = repo.upstream.find(old_)) { std::string uv = *u; repo.upstream.erase(old_); repo.upstream.set(new_, uv); }
        if (repo.head == old_) repo.head = new_;
        return R(0);
    }
    if (!pos.empty()) {
        if (repo.head_id().empty()) return sim.e("git.branch.nocommit", {{"head", repo.head}});
        auto r = start_branch(sim, repo, pos[0], pos.size() > 1 ? pos[1] : "");
        return r ? *r : R(0);
    }
    Strs names = repo.branches.keys();
    std::sort(names.begin(), names.end());
    Strs out;
    for (auto& b : names) out.push_back((b == repo.head ? "* " : "  ") + b);
    if (has(flags, "-a") || has(flags, "-r")) {
        Strs refs = repo.remote_refs.keys(), rem;
        std::sort(refs.begin(), refs.end());
        for (auto& k : refs) rem.push_back("  remotes/" + k);
        if (has(flags, "-r")) out = rem; else out.insert(out.end(), rem.begin(), rem.end());
    }
    if (names.empty() && !has(flags, "-r")) out.clear();
    std::string s;
    for (auto& l : out) s += l + "\n";
    return R(0, s);
}

// ---------------------------------------------------------------- remotes
R c_remote(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    if (args.empty() || args[0] == "-v") {
        Strs names = repo.remotes.keys();
        std::sort(names.begin(), names.end());
        std::string out;
        for (auto& n : names) out += args.empty() ? n + "\n" : n + "\t" + url_of(repo, n) + " (fetch)\n" + n + "\t" + url_of(repo, n) + " (push)\n";
        return R(0, out);
    }
    if (args[0] == "add") {
        const std::string &name = args.at(1), &url = args.at(2);
        if (repo.remotes.contains(name)) return sim.e("git.remote.exists", {{"name", name}});
        std::string path = url;
        for (auto& pre : URL_PREFIXES) if (starts(url, pre)) path = "/srv/git/" + url.substr(pre.size());
        repo.remotes.set(name, path);
        repo.has_urls = true;
        repo.urls.set(name, url);
        if (!sim.fs.lookup(path) && sim.fs.lookup(path + ".git")) repo.remotes.set(name, path + ".git");
        return R(0);
    }
    if (args[0] == "remove" || args[0] == "rm") {
        const std::string& name = args.at(1);
        if (!repo.remotes.contains(name)) return sim.e("git.remote.nosuch", {{"name", name}});
        repo.remotes.erase(name);
        for (auto& k : repo.remote_refs.keys()) if (starts(k, name + "/")) repo.remote_refs.erase(k);
        for (auto& [b, u] : std::vector<std::pair<std::string, std::string>>(repo.upstream.begin(), repo.upstream.end())) if (starts(u, name + "/")) repo.upstream.erase(b);
        return R(0);
    }
    if (args[0] == "set-url") {
        const std::string& name = args.at(1);
        if (!repo.remotes.contains(name)) throw Unsupported("set-url missing");
        c_remote(sim, {"add", name + "__tmp", args.at(2)}, root, repo);
        std::string path = *repo.remotes.find(name + "__tmp"), url = *repo.urls.find(name + "__tmp");
        repo.remotes.erase(name + "__tmp");
        repo.remotes.set(name, path);
        repo.urls.erase(name + "__tmp");
        repo.urls.set(name, url);
        return R(0);
    }
    if (args[0] == "get-url") {
        if (!repo.remotes.contains(args.at(1))) throw Unsupported("get-url missing");
        return R(0, url_of(repo, args[1]) + "\n");
    }
    throw Unsupported("remote " + args[0]);
}

R c_fetch(Sim& sim, const Strs& args, const std::string&, Repo& repo) {
    Strs names = pos_of(args);
    if (names.empty()) names = repo.remotes.contains("origin") ? Strs{"origin"} : repo.remotes.keys();
    if (repo.remotes.empty()) return R(0);
    for (auto& n : names) {
        if (!repo.remotes.contains(n)) return sim.e("git.remote.missing", {{"remote", n}});
        if (!fetch(sim, repo, n)) throw Unsupported("fetch from missing remote");
    }
    return R(0);
}

R c_push(Sim& sim, const Strs& args, const std::string&, Repo& repo) {
    bool setup = flag_in(args, {"-u", "--set-upstream"}), force = flag_in(args, {"-f", "--force", "--force-with-lease"});
    Strs pos = pos_of(args);
    for (auto& x : args) if (starts(x, "--") && !flag_in({x.c_str()}, {"--set-upstream", "--force", "--force-with-lease"})) throw Unsupported("push flag");
    std::string up;
    if (auto* u = repo.upstream.find(repo.head)) up = *u;
    std::string remote, branch;
    if (pos.empty()) {
        if (repo.remotes.empty()) return sim.e("git.push.no_remote");
        if (up.empty()) return sim.e("git.push.no_upstream", {{"branch", repo.head}});
        remote = py::split(up, "/")[0];
        branch = repo.head;
    } else {
        remote = pos[0];
        branch = pos.size() > 1 ? pos[1] : repo.head;
        if (has(branch, ":")) throw Unsupported("refspec");
    }
    if (!repo.remotes.contains(remote)) return sim.e("git.remote.missing", {{"remote", remote}});
    RepoP rr = remote_repo(sim, repo, remote);
    if (!rr) throw Unsupported("push to missing remote");
    auto* cb = repo.branches.find(branch);
    std::string cid = cb ? *cb : "";
    if (cid.empty()) return sim.e("git.push.nosrc", {{"branch", branch}, {"url", url_of(repo, remote)}});
    auto* curp = rr->branches.find(branch);
    std::string cur = curp ? *curp : "";
    if (cur == cid) {
        if (setup) repo.upstream.set(branch, remote + "/" + branch);
        return R(0, "", "Everything up-to-date\n");
    }
    auto anc = repo.ancestors(cid);
    if (!cur.empty() && !repo.ancestors(cid).count(cur) && !force) return sim.e("git.push.rejected", {{"branch", branch}, {"url", url_of(repo, remote)}});
    for (auto& [k, v] : repo.commits) if (anc.count(k)) rr->commits.set(k, v);
    rr->branches.set(branch, cid);
    repo.remote_refs.set(remote + "/" + branch, cid);
    if (setup) repo.upstream.set(branch, remote + "/" + branch);
    std::string err = "To " + url_of(repo, remote) + "\n" +
                      (cur.empty() ? " * [new branch]      " + branch + " -> " + branch + "\n" : "   " + short_id(cur) + ".." + short_id(cid) + "  " + branch + " -> " + branch + "\n");
    if (setup) err += "branch '" + branch + "' set up to track '" + remote + "/" + branch + "'.\n";
    return R(0, "", err);
}

Strs topo(const Repo& repo, const std::string& cid) {
    Strs out, queue = {cid};
    std::set<std::string> seen;
    while (!queue.empty()) {
        std::string c = queue.front();
        queue.erase(queue.begin());
        if (seen.count(c)) continue;
        seen.insert(c);
        out.push_back(c);
        auto* cm = repo.commits.find(c);
        if (!cm) throw std::logic_error("unknown commit in topo");
        queue.insert(queue.end(), cm->parents.begin(), cm->parents.end());
    }
    return out;
}

R merge_in(Sim& sim, const std::string& root, Repo& repo, const std::string& target_id, const std::string& label, bool no_ff = false) {
    std::string head = repo.head_id();
    auto anc_h = repo.ancestors(head), anc_t = repo.ancestors(target_id);
    if (anc_h.count(target_id)) return R(0, "Already up to date.\n");
    if (anc_t.count(head) && !no_ff) {
        const Tree old = repo.tree(head);
        const Tree nw = repo.tree(target_id);
        auto ch = changed_between(old, nw), dirty = dirty_paths(sim, root, repo);
        Strs clash;
        for (auto& p : ch) if (dirty.count(p)) clash.push_back(p);
        if (!clash.empty()) return sim.e("git.merge.dirty", {{"files", py::join(clash, "\n\t")}});
        write_tree(sim, root, nw, old);
        repo.index = nw;
        repo.branches.set(repo.head, target_id);
        return R(0, "Updating " + short_id(head) + ".." + short_id(target_id) + "\nFast-forward\n");
    }
    std::string base_id;
    for (auto& c : topo(repo, head)) if (anc_h.count(c) && anc_t.count(c)) { base_id = c; break; }
    const Tree base = repo.tree(base_id), ours = repo.tree(head), theirs = repo.tree(target_id);
    std::set<std::string> all;
    for (auto* t : {&base, &ours, &theirs}) for (auto& [p, _] : *t) all.insert(p);
    Tree merged;
    Strs conflicts;
    for (auto& p : all) {
        const FileEnt *b = base.find(p), *o = ours.find(p), *t = theirs.find(p);
        auto eq = [](const FileEnt* x, const FileEnt* y) { return (!x && !y) || (x && y && *x == *y); };
        const FileEnt* res;
        if (eq(o, t)) res = o;
        else if (eq(b, o)) res = t;
        else if (eq(b, t)) res = o;
        else { conflicts.push_back(p); res = o; }
        if (res) merged.set(p, *res);
    }
    if (!conflicts.empty()) {
        if (conflicts.size() > 1) throw Unsupported("multi-file conflict");
        const std::string& p = conflicts[0];
        const FileEnt *o = ours.find(p), *t = theirs.find(p);
        if (!o || !t) throw Unsupported("modify/delete conflict");
        Tree merged_wt;
        for (auto& [q, v] : merged) if (q != p) merged_wt.set(q, v);
        write_tree(sim, root, merged_wt, ours);
        sim.fs.put(root + "/" + p, "<<<<<<< HEAD\n" + o->content + "=======\n" + t->content + ">>>>>>> " + label + "\n");
        repo.index = merged_wt;
        repo.index.set(p, *o);
        repo.merging = label;
        repo.conflicts = {p};
        return sim.e("git.merge.conflict", {{"file", p}});
    }
    std::string cid = repo.new_commit({head, target_id}, merged, "Merge branch '" + label + "'");
    write_tree(sim, root, merged, ours);
    repo.index = merged;
    repo.branches.set(repo.head, cid);
    return R(0, "Merge made by the 'ort' strategy.\n");
}

R c_merge(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    if (has(args, "--abort")) {
        if (repo.merging.empty()) return sim.e("git.merge.noabort");
        const Tree nw = repo.tree(repo.head_id());
        Tree zero;
        for (auto& [p, _] : nw) zero.set(p, FileEnt{"", false});
        write_tree(sim, root, nw, zero);
        for (auto& [p, v] : nw) put_ent(sim, root, p, v);
        repo.index = nw;
        repo.merging.clear();
        repo.conflicts.clear();
        return R(0);
    }
    Strs pos = pos_of(args);
    for (auto& x : args) if (!flag_in({x.c_str()}, {"--no-edit", "--no-ff", "-m"}) && starts(x, "-")) throw Unsupported("merge form");
    if (pos.size() != 1) throw Unsupported("merge form");
    const std::string& name = pos[0];
    std::string tid;
    if (auto* b = repo.branches.find(name); b && !b->empty()) tid = *b;
    else if (auto* r = repo.remote_refs.find(name)) tid = *r;
    if (tid.empty()) return sim.e("git.merge.unknown", {{"name", name}});
    return merge_in(sim, root, repo, tid, name, has(args, "--no-ff"));
}

R c_pull(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    Strs pos = pos_of(args);
    for (auto& x : args)
        if ((starts(x, "--") && !flag_in({x.c_str()}, {"--no-edit", "--ff-only", "--no-rebase"})) || (starts(x, "-") && !starts(x, "--"))) throw Unsupported("pull flag");
    std::string up;
    if (auto* u = repo.upstream.find(repo.head)) up = *u;
    std::string remote, branch;
    if (pos.empty()) {
        if (repo.remotes.empty()) return sim.e("git.pull.no_remote", {{"branch", repo.head}});
        if (up.empty()) return sim.e("git.pull.no_tracking", {{"branch", repo.head}});
        auto parts = py::split(up, "/");
        remote = parts[0];
        branch = up.substr(remote.size() + 1);
    } else {
        remote = pos[0];
        branch = pos.size() > 1 ? pos[1] : repo.head;
        if (!repo.remotes.contains(remote)) return sim.e("git.remote.missing", {{"remote", remote}});
    }
    if (!fetch(sim, repo, remote)) throw Unsupported("pull missing remote");
    std::string ref = remote + "/" + branch;
    auto* rr = repo.remote_refs.find(ref);
    if (!rr) return sim.e("git.pull.noref", {{"branch", branch}, {"remote", remote}});
    return merge_in(sim, root, repo, *rr, ref);
}

// ---------------------------------------------------------------- misc
R c_stash(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    std::string sub = !args.empty() && !starts(args[0], "-") ? args[0] : "push";
    bool untracked = flag_in(args, {"-u", "--include-untracked"});
    if (sub == "push" || sub == "save") {
        std::string head = repo.head_id();
        auto dirt = dirty_paths(sim, root, repo);
        Strs unt;
        if (untracked) for (auto& [xy, p] : status_entries(sim, root, repo)) if (xy == "??") unt.push_back(p);
        if (dirt.empty() && unt.empty()) return R(0, "No local changes to save\n");
        Tree wt = worktree(sim, root);
        StashEnt ent;
        ent.head = head;
        for (auto& p : dirt) { auto* w = wt.find(p); ent.mods.set(p, w ? std::optional<FileEnt>(*w) : std::nullopt); }
        for (auto& p : unt) if (auto* w = wt.find(p)) ent.unt.set(p, *w);
        repo.stash.push_back(ent);
        const Tree base = repo.tree(head);
        Tree old;
        for (auto& [p, v] : wt) if (dirt.count(p) || base.contains(p)) old.set(p, v);
        for (auto& p : dirt) if (!base.contains(p)) old.set(p, FileEnt{"", false});
        write_tree(sim, root, base, old);
        for (auto& p : dirt) if (auto* b = base.find(p)) put_ent(sim, root, p, *b);
        for (auto& p : unt) { auto [parent, name] = sim.fs.parent(root + "/" + p); if (parent) parent->children.erase(name); }
        repo.index = base;
        std::string msg = head.empty() ? "" : repo.commits.find(head)->msg;
        return R(0, "Saved working directory and index state WIP on " + repo.head + ": " + short_id(head) + " " + msg + "\n");
    }
    if (sub == "pop" || sub == "apply") {
        if (repo.stash.empty()) return sim.e("git.stash.empty");
        StashEnt ent = repo.stash.back();
        if (sub == "pop") repo.stash.pop_back();
        const Tree base = repo.tree(ent.head), cur = repo.tree(repo.head_id());
        for (auto& [p, _] : ent.mods) {
            auto *b = base.find(p), *c = cur.find(p);
            if (!((!b && !c) || (b && c && *b == *c))) throw Unsupported("stash pop conflict");
        }
        auto apply = [&](const std::string& p, const std::optional<FileEnt>& v) {
            if (!v) { auto [parent, name] = sim.fs.parent(root + "/" + p); if (parent) parent->children.erase(name); }
            else put_ent(sim, root, p, *v);
        };
        OMap<std::optional<FileEnt>> all = ent.mods;
        for (auto& [p, v] : ent.unt) all.set(p, v);
        for (auto& [p, v] : all) apply(p, v);
        return R(0, long_status(sim, root, repo));
    }
    if (sub == "list") {
        std::string out;
        for (size_t i = 0; i < repo.stash.size(); i++)
            out += "stash@{" + std::to_string(repo.stash.size() - 1 - i) + "}: WIP on " + repo.head + ": " + short_id(repo.stash[i].head) + " x\n";
        return R(0, out);
    }
    throw Unsupported("stash " + sub);
}

R c_log(Sim& sim, const Strs& args, const std::string&, Repo& repo) {
    std::string head = repo.head_id();
    if (head.empty()) return sim.e("git.log.nocommits", {{"branch", repo.head}});
    long n = -1;
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& x = args[i];
        if (x == "-n") n = py::to_int(args.at(i + 1));
        else if (x.size() > 1 && x[0] == '-' && py::isdigit(x.substr(1))) n = py::to_int(x.substr(1));
    }
    Strs chain = topo(repo, head);
    if (n >= 0 && (size_t)n < chain.size()) chain.resize(n);
    bool one = has(args, "--oneline");
    std::string out;
    for (auto& c : chain) {
        const std::string& msg = repo.commits.find(c)->msg;
        out += one ? short_id(c) + " " + first_line(msg) + "\n" : "commit " + c + "\nAuthor: Dev User <dev@example.com>\n\n    " + msg + "\n\n";
    }
    return R(0, out);
}

R c_diff(Sim&, const Strs&, const std::string&, Repo&) { return R(0, ""); }

R restore_paths(Sim& sim, const std::string& root, Repo& repo, const Strs& paths, bool staged) {
    const Tree head = repo.tree(repo.head_id());
    Tree wt = worktree(sim, root);
    for (auto& p : paths) {
        std::string r = rel(sim, root, p);
        std::set<std::string> all;
        for (auto& [q, _] : wt) all.insert(q);
        for (auto& [q, _] : repo.index) all.insert(q);
        for (auto& [q, _] : head) all.insert(q);
        Strs known;
        for (auto& q : all) if (under(q, r)) known.push_back(q);
        if (known.empty()) return sim.e("git.checkout.nomatch", {{"name", p}});
        for (auto& q : known) {
            if (staged) {
                if (auto* h = head.find(q)) repo.index.set(q, *h);
                else repo.index.erase(q);
            } else if (auto* i = repo.index.find(q)) {
                put_ent(sim, root, q, *i);
            }
        }
    }
    return R(0);
}

R c_restore(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    bool staged = has(args, "--staged") || has(args, "-S");
    Strs paths = pos_of(args);
    bool source = false;
    for (auto& x : args) source = source || starts(x, "--source");
    if (paths.empty() || source) throw Unsupported("restore form");
    return restore_paths(sim, root, repo, paths, staged);
}

R c_reset(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    std::string mode = "mixed";
    for (auto& x : args) if (x == "--hard" || x == "--soft" || x == "--mixed") { mode = x.substr(2); break; }
    Strs pos = pos_of(args);
    std::string head = repo.head_id();
    if (!pos.empty() && (starts(pos[0], "HEAD") || repo.commits.contains(pos[0]))) {
        std::string cid = resolve_commit(repo, pos[0]);
        if (cid.empty()) return sim.e("git.reset.badrev", {{"name", pos[0]}});
        const Tree old = repo.tree(head);
        repo.branches.set(repo.head, cid);
        const Tree target = repo.tree(cid);
        if (mode == "mixed" || mode == "hard") repo.index = target;
        if (mode == "hard") {
            Tree tracked_old;
            for (auto& [p, v] : worktree(sim, root)) if (old.contains(p) || target.contains(p)) tracked_old.set(p, v);
            write_tree(sim, root, target, tracked_old);
            for (auto& [p, v] : target) put_ent(sim, root, p, v);
            return R(0, "HEAD is now at " + short_id(cid) + " " + first_line(repo.commits.find(cid)->msg) + "\n");
        }
        return R(0, "");
    }
    if (!pos.empty()) return restore_paths(sim, root, repo, pos, true);
    const Tree base = repo.tree(head);
    if (mode == "hard") {
        Tree old = worktree(sim, root), keep;
        for (auto& [p, v] : old) if (base.contains(p) || repo.index.contains(p)) keep.set(p, v);
        write_tree(sim, root, base, keep);
        for (auto& [p, v] : base) put_ent(sim, root, p, v);
        repo.index = base;
        repo.merging.clear();
        repo.conflicts.clear();
        return R(0, "HEAD is now at " + short_id(head) + " " + first_line(repo.commits.find(head)->msg) + "\n");
    }
    repo.index = base;
    return R(0);
}

R c_rm(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    bool cached = has(args, "--cached");
    Strs paths = pos_of(args);
    for (auto& p : paths) {
        std::string r = rel(sim, root, p);
        Strs hits;
        for (auto& [q, _] : repo.index) if (under(q, r)) hits.push_back(q);
        if (hits.empty()) return sim.e("git.rm.nomatch", {{"path", p}});
        if (hits.size() > 1 && !has(args, "-r")) throw Unsupported("rm dir without -r");
        Tree wt = worktree(sim, root);
        const Tree head = repo.tree(repo.head_id());
        for (auto& q : hits) {
            const FileEnt& ie = *repo.index.find(q);
            auto* w = wt.find(q);
            if (!has(args, "-f") && w && !(*w == ie) && !cached) return sim.e("git.rm.modified", {{"path", q}});
            auto* h = head.find(q);
            if (!has(args, "-f") && !(h && *h == ie) && !cached) throw Unsupported("git rm staged changes");
        }
        for (auto& q : hits) {
            repo.index.erase(q);
            if (!cached) { auto [parent, name] = sim.fs.parent(root + "/" + q); if (parent) parent->children.erase(name); }
        }
    }
    std::string out;
    for (auto& p : paths) out += "rm '" + rel(sim, root, p) + "'\n";
    return R(0, out);
}

R c_mv(Sim& sim, const Strs& args, const std::string& root, Repo& repo) {
    Strs paths = pos_of(args);
    if (paths.size() != 2) throw Unsupported("git mv args");
    std::string s = rel(sim, root, paths[0]), d = rel(sim, root, paths[1]);
    if (!repo.index.contains(s)) return sim.e("git.mv.untracked", {{"path", paths[0]}, {"dest", paths[1]}});
    R r = sim.c_mv(paths);
    if (r.code) return r;
    NodeP dn = sim.fs.lookup(sim.abs(paths[1]));
    if (dn && dn->kind == 'd') throw Unsupported("git mv into dir");
    FileEnt v = *repo.index.find(s);
    repo.index.erase(s);
    repo.index.set(d, v);
    return R(0);
}

R c_tag(Sim& sim, const Strs& args, const std::string&, Repo& repo) {
    Strs pos = pos_of(args);
    if (has(args, "-d")) {
        for (auto& t : pos) {
            if (!repo.tags.contains(t)) return sim.e("git.tag.notfound", {{"name", t}});
            repo.tags.erase(t);
        }
        return R(0);
    }
    if (pos.empty()) {
        Strs names = repo.tags.keys();
        std::sort(names.begin(), names.end());
        std::string out;
        for (auto& t : names) out += t + "\n";
        return R(0, out);
    }
    if (repo.tags.contains(pos[0])) return sim.e("git.tag.exists", {{"name", pos[0]}});
    if (repo.head_id().empty()) throw Unsupported("tag without commits");
    repo.tags.set(pos[0], repo.head_id());
    return R(0);
}

const std::set<std::string> QUIET_OK = {"init", "clone", "checkout", "switch", "push", "pull", "fetch", "merge", "stash", "reset", "add", "restore"};

}  // namespace

R git(Sim& sim, const Strs& a_in) {
    Strs a = a_in;
    struct Restore {
        Sim& s;
        std::string cwd;
        ~Restore() { s.cwd = cwd; }
    } restore{sim, sim.cwd};
    while (!a.empty() && (a[0] == "-C" || a[0] == "-c" || a[0] == "--no-pager" || a[0] == "-P")) {
        if (a[0] == "-C") { sim.cwd = sim.abs(a.at(1)); a.erase(a.begin(), a.begin() + 2); }
        else if (a[0] == "-c") { if (a.size() < 2) throw std::logic_error("-c"); a.erase(a.begin(), a.begin() + 2); }
        else a.erase(a.begin());
    }
    if (a.empty()) throw Unsupported("bare git");
    std::string sub = a[0];
    Strs args(a.begin() + 1, a.end());
    if (sub == "--version" || sub == "version") return R(0, "git version 2.43.0\n");

    using RepoFn = R (*)(Sim&, const Strs&, const std::string&, Repo&);
    static const std::map<std::string, RepoFn> repo_subs = {{"status", c_status}, {"add", c_add}, {"commit", c_commit}, {"checkout", c_checkout}, {"switch", c_switch},
                                                           {"branch", c_branch}, {"remote", c_remote}, {"fetch", c_fetch}, {"push", c_push}, {"pull", c_pull},
                                                           {"merge", c_merge}, {"stash", c_stash}, {"log", c_log}, {"diff", c_diff}, {"show", c_diff},
                                                           {"restore", c_restore}, {"reset", c_reset}, {"rm", c_rm}, {"mv", c_mv}, {"tag", c_tag}};
    bool top = sub == "init" || sub == "clone" || sub == "config";
    auto it = repo_subs.find(sub);
    if (!top && it == repo_subs.end()) return sim.e("git.typo." + sub, {{"cmd", sub}});
    bool quiet = QUIET_OK.count(sub) && (has(args, "-q") || has(args, "--quiet"));
    if (quiet) { Strs f; for (auto& x : args) if (x != "-q" && x != "--quiet") f.push_back(x); args = f; }
    R res;
    if (top) {
        res = sub == "init" ? c_init(sim, args) : sub == "clone" ? c_clone(sim, args) : c_config(sim, args);
    } else {
        auto [root, repo] = find_repo(sim);
        if (!repo) return sim.e("git.not_repo");
        res = it->second(sim, args, root, *repo);
    }
    if (quiet && res.code == 0) res.out = res.err = "";
    return res;
}

}  // namespace terllm::sim
