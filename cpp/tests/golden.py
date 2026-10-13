"""Dump what the Python reference (datagen/render.py, runtime/policy.py) answers for random inputs: cpp/tests/golden.json, checked byte-for-byte by terllm_tests.

uv run --no-project python cpp/tests/golden.py        (re-run only while the Python reference still exists)
"""
import json
import pathlib
import random
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "datagen"))
sys.path.insert(0, str(ROOT / "runtime"))
import policy  # noqa: E402
import render  # noqa: E402

rng = random.Random(20261013)
WORDS = ["src", "app", "Button", "Bubble", "README", "readme", "docs", "test_a", "tests", "main.py", "build.sh", "Makefile", ".env", ".git", ".github", "node_modules",
         "ünï", "Ärger", "z", "a b", "it's", "x=1", "data", "data2", "data10", "logs", "log-2025", "bin", "Cargo.toml", "~tmp", "..x", "-rf"]
CMDS = ["cd", "ls", "cat", "vim", "git", "git add", "python3", "./", "sudo", "rm -r", "mkdir", "cp", "mv", "pushd", "rmdir", "echo", "pip install", "ls |", "make &&"]
DIRS = ["/", "/home/u", "/home/u/p", "/home/u/p/src", "/home/u/p/src/components", "~", "~/p", "~/p/docs", "/etc", "/tmp", "/usr/local"]
BINS = sorted(set(render.load_bins()[:60]) | {"git", "ls", "cd", "cat", "vim", "python3", "pytest", "ruff"})


def sort_key(n):
    return (n.lower().lstrip("."), n)


def tree():
    t = {}
    for d in DIRS:
        if rng.random() < 0.15:
            continue                                            # unreadable / missing
        k = rng.choice([0, 1, 2, 4, 8, 9, 12, 19, 21, 25])
        names = set()
        for _ in range(k):
            w = rng.choice(WORDS) + rng.choice(["", "", "", ".py", ".txt", "2", "_x"])
            names.add(w + rng.choice(["", "", "/", "*"]))
        t[d] = sorted(names, key=lambda n: sort_key(n.rstrip("*").rstrip("/")))
    return t


def disp(t):
    return {k: v for k, v in t.items()}


out = {"fs": [], "hist": [], "ctx": [], "policy": [], "rng": []}

for _ in range(450):
    t = tree()
    cwd = rng.choice(["~", "~/p", "/tmp", "/home/u/p", "/", "/home/u/p/src"])
    cmd = rng.choice(CMDS)
    shape = rng.random()
    if shape < 0.15:
        w = rng.choice(WORDS)[: rng.randrange(0, 4)]                      # word in the cwd
    elif shape < 0.55:
        d = rng.choice(list(t) or ["/"])
        rel = rng.choice([d, d.rstrip("/") + "/", d.replace("/home/u/p", "."), d.replace("~/", ""), "../" + d.rpartition("/")[2], "./" + d.rpartition("/")[2] + "//"])
        w = rel.rstrip("/") + "/" + rng.choice(WORDS)[: rng.randrange(0, 4)] if rng.random() < 0.8 else rel
    else:
        w = rng.choice(["", "s", "./", "../", "~/", "/", "//", "///x/", "a/../b/", "./.", ".", "-", "--", "$H", "\"q", "a=b", ".e", "~", "src/.", "/etc/"]) + rng.choice(["", "", "b", "r"])
    typed = (cmd + " " if cmd else "") + w if rng.random() < 0.9 else w
    if cmd.endswith("|") or cmd.endswith("&&"):
        typed = cmd + " " + w
    bins = rng.sample(BINS, rng.randrange(0, len(BINS)))
    bins = sorted(bins)
    cands = render.fs_cands(typed, cwd, t.get, bins)
    out["fs"].append({"typed": typed, "cwd": cwd, "tree": t, "bins": bins, "expect": cands})
    out.setdefault("key", []).append({"cwd": cwd, "d": w, "expect": render.fs_key(cwd, w)})

HIST = ["git status", "git stash", "git push origin main", "git push -u origin feat", "ls -la", "ls", "cd ~/p", "cd ..", "python3 app.py", "x" * 170, "ünï git", "cat README.md", "git s", "git status"]
for _ in range(300):
    h = [rng.choice(HIST) for _ in range(rng.randrange(0, 12))]
    typed = rng.choice(["", "g", "git ", "git s", "git status", "ls", "c", "ünï", "x", "python3 a", "cat R", "nope"])
    out["hist"].append({"history": h, "typed": typed, "expect": render.history_cands(h, typed)})

STD = ["", "ok\n", "line1\nline2\nline3\nline4\nline5\nline6\nline7\n", "\n\nx\n\n", "  \n", "a\r\nb\rc\x0bd\x0ce\x1cf\x85g h i", "é" * 450, "ü\nö\n" * 90, "short"]
for _ in range(120):
    steps = []
    for j in range(rng.randrange(1, 12)):
        git = None
        if rng.random() < 0.5:
            git = {"branch": rng.choice(["main", "feat/x"]), "upstream": rng.choice([None, "origin/main", ""]), "dirty": [rng.choice([" M a.py", "?? b", "A  c"]) for _ in range(rng.randrange(0, 12))]}
        steps.append({"cwd": rng.choice(["~", "~/p", "/tmp"]), "ls": [rng.choice(WORDS) for _ in range(rng.choice([0, 3, 30, 31, 40]))], "git": git,
                      "env": rng.choice([{}, {"VIRTUAL_ENV": ".venv"}, {"B": "1", "A": "2"}]), "cmd": rng.choice(["ls", "git status", "", "cd ~/p", "echo é"]),
                      "exit": rng.choice([0, 0, 0, 1, 2, 127, 130]), "stderr": rng.choice(STD), "stdout": rng.choice(STD), "nl": rng.choice([None, None, "list files", ""])})
    i = rng.randrange(len(steps))
    typed = rng.choice(["", "git s", "cd s"])
    cands = render.history_cands(["git status", "git stash"], typed)
    fs = rng.choice([[], ["src/", "scripts/"], ["a.py"]])
    out["ctx"].append({"steps": steps, "i": i, "typed": typed, "cands": cands, "fs": fs,
                       "io": render.context({"steps": steps}, i, True), "noio": render.context({"steps": steps}, i, False),
                       "prompt": render.prompt(render.context({"steps": steps}, i, False), typed, cands, fs)})

TOK = [" git", " status", "eckout", " main", "/", "src", " -", "-m", " \"fix\"", "\n", " ", "x", "é", "ä", ""]
for _ in range(500):
    toks = [[rng.choice(TOK), rng.choice([0.99, 0.95, 0.9, 0.81, 0.8, 0.79, 0.5, 0.1, 1.0])] for _ in range(rng.randrange(0, 9))]
    thr = rng.choice([0.5, 0.7, 0.8, 0.9, 0.95])
    out["policy"].append({"toks": toks, "thr": thr, "expect": policy.confident_prefix([tuple(x) for x in toks], thr)})

for seed in [0, 1, 7, 12345, 99999999, 2**32 - 1, 2**32, 2**40 + 7, 10**13 + 5, "s-abc", "task/0", "é", "x" * 100]:
    r = random.Random(seed)
    seq = [r.random(), r.getrandbits(1), r.getrandbits(17), r.getrandbits(32), r.getrandbits(33), r.getrandbits(40), r.getrandbits(64), r.randrange(1), r.randrange(1), r.randrange(2),
           r.randrange(10), r.randrange(10**8), r.randrange(3, 40), r.randint(0, 2), r.randint(2, 4)]
    xs = list(range(10)); r.shuffle(xs); seq.append(xs)
    xs = list(range(7)); r.shuffle(xs); seq.append(xs)
    seq += [r.sample(list(range(8)), 3), r.sample(list(range(100)), 2), r.sample(list(range(60)), 10), r.sample(list(range(15)), 15), r.choice(list("abcdefgh")),
            [r.randrange(5) for _ in range(5)], r.random()]
    out["rng"].append({"seed": seed, "seq": seq})

p = ROOT / "cpp/tests/golden.json"
p.write_text(json.dumps(out, ensure_ascii=False))
print({k: len(v) for k, v in out.items()}, p.stat().st_size, "bytes")
