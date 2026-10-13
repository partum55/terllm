"""terllmd end to end on a temporary socket (never the real one): protocol, hybrid replies, latest-query-wins, relay, single instance, shadow log.

uv run --no-project python cpp/tests/daemon_test.py [--daemon build/terllmd] [--model models/gguf/terllm-v3-q4_k_m.gguf]
"""
import argparse
import json
import os
import pathlib
import socket
import subprocess
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
ap = argparse.ArgumentParser()
ap.add_argument("--daemon", default=str(ROOT / "build/terllmd"))
ap.add_argument("--model", default=str(ROOT / "models/gguf/terllm-v3-q4_k_m.gguf"))
a = ap.parse_args()

tmp = pathlib.Path(tempfile.mkdtemp())
sock, home = tmp / "t.sock", tmp / "home"
proj = home / "proj"
(proj / "src/components").mkdir(parents=True)
for n in ("Button.tsx", "Card.tsx"):
    (proj / "src/components" / n).write_text("x")
(proj / "README.md").write_text("x")
hist = tmp / "hist"
hist.write_text(": 1700000000:0;git status\n: 1700000001:0;git stash list\nls -la\n")
env = {**os.environ, "TERLLM_SOCK": str(sock), "HOME": str(home), "HISTFILE": str(hist), "XDG_DATA_HOME": str(tmp / "data")}
d = subprocess.Popen([a.daemon, "--model", a.model, "--idle", "0"], env=env, stderr=subprocess.PIPE)


def connect():
    for _ in range(100):
        try:
            s = socket.socket(socket.AF_UNIX); s.connect(str(sock)); s.settimeout(5)
            return s, s.makefile("rb")
        except OSError:
            time.sleep(0.1)
    raise SystemExit("daemon did not come up: " + d.stderr.read().decode())


def ask(s, f, seq, buf):
    """-> (answers in arrival order, seconds until the first answer / until `d`)"""
    t0 = time.time()
    s.sendall(f"q\t{seq}\t{buf}\n".encode())
    got, t_first = [], None
    while True:
        f_ = f.readline().decode().rstrip("\n").split("\t")
        if f_[0] == "s" and f_[1] == str(seq):
            got.append(f_[3]); t_first = t_first or time.time() - t0
        if f_[0] == "d" and f_[1] == str(seq):
            return got, t_first, time.time() - t0


try:
    s, f = connect()
    s.sendall(f"c\t0\t{proj}\t\t\n".encode())

    got, t1, t2 = ask(s, f, 1, "git s")
    assert got and got[0] == "tash list", got                               # the instant answer is the newest history match (`git stash list`)
    print(f"hist+model answers for 'git s': {got}  first {t1 * 1000:.0f} ms, done {t2 * 1000:.0f} ms")

    got, _, t = ask(s, f, 2, "vim src/components/Bu")
    print(f"'vim src/components/Bu': {got} ({t * 1000:.0f} ms)")
    assert any(g.startswith("tton") for g in got) or got == [], got        # the model may abstain, it must not invent another name

    for i in range(3, 9):                                                    # a burst: only the newest query is answered in full, `d` always arrives for it
        s.sendall(f"q\t{i}\tcat R\n".encode())
    seen = {}
    while "d" not in seen.get(8, []):
        r = f.readline().decode().rstrip("\n").split("\t")
        seen.setdefault(int(r[1]), []).append(r[0])
    print("burst: answered seqs", sorted(seen))
    assert 8 in seen

    s.sendall(b"a\n")
    s.sendall(f"c\t0\t{proj}\t\tgit status\n".encode())                       # the previous command finished -> shadow record
    time.sleep(0.5)
    rec = [json.loads(l) for l in (tmp / "data/terllm/shadow.jsonl").read_text().splitlines()]
    assert rec and rec[0]["cmd"] == "git status" and rec[0]["accepted"] is True and rec[0]["events"], rec
    assert oct((tmp / "data/terllm/shadow.jsonl").stat().st_mode & 0o777) == "0o600"
    print(f"shadow log ok: {len(rec[0]['events'])} events, ctx {len(rec[0]['ctx'])} chars")

    s.sendall(f"c\t0\t{proj}\t\tkubectl --token=AKIAABCDEFGHIJKLMNOP\n".encode())    # secrets never reach the log
    time.sleep(0.3)
    assert len((tmp / "data/terllm/shadow.jsonl").read_text().splitlines()) == 1

    second = subprocess.run([a.daemon, "--model", a.model], env=env, capture_output=True, text=True, timeout=10)    # single instance
    assert second.returncode == 0 and "already running" in second.stderr, second

    r = subprocess.Popen([a.daemon, "--relay", str(sock)], stdin=subprocess.PIPE, stdout=subprocess.PIPE)           # relay for bash
    r.stdin.write(b"q\t99\tgit s\n"); r.stdin.flush()
    lines = []
    while not (lines and lines[-1].startswith(b"d\t99")):
        lines.append(r.stdout.readline())
    r.kill()
    print("relay ok:", [l.decode().rstrip() for l in lines])
    print("daemon_test ok")
finally:
    d.terminate()
    d.wait(5)
