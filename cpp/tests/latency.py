"""Latency the way the plugins hit the daemon: one context, then the typed prefix grows one character at a time (KV prefix reuse).

uv run --no-project --with zstandard python cpp/tests/latency.py [--sessions 60] [--model ...]
For each val example the typed prefix is extended with the gold completion, one query per character; the first query of a session pays the whole
prompt, the rest only the new tail. Reports terllmd (in-process) and llama-server (HTTP) for the first query and for the follow-ups.
"""
import argparse
import json
import pathlib
import statistics as st
import subprocess
import sys
import time
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "runtime"))
from bench import BIN, examples, post  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--model", default=str(ROOT / "models/gguf/terllm-v3-q4_k_m.gguf"))
ap.add_argument("--sessions", type=int, default=60)
ap.add_argument("--daemon", default=str(ROOT / "build/terllmd"))
a = ap.parse_args()

ver = max(int(p.name[1:]) for p in (ROOT / "data/train").glob("v*") if list(p.glob("val-*")))
qs, first = [], []                                    # prompts in order; first[i] = this query opens a session
for e in examples(ver, a.sessions * 3):
    head, _, typed = e["prompt"].rpartition("<|cmd|>")
    rest = e["completion"].removesuffix("<|end|>")
    if not rest or len(qs) > a.sessions * 14:
        continue
    for k in range(min(len(rest), 12) + 1):
        qs.append(head + "<|cmd|>" + typed + rest[:k]); first.append(k == 0)
print(f"{len(qs)} queries in sessions")
work = ROOT / "build/latency.jsonl"
work.write_text("".join(json.dumps({"prompt": p}) + "\n" for p in qs))
cpp = [json.loads(l)["ms"] for l in subprocess.run([a.daemon, "--bench", str(work), "--model", a.model], capture_output=True, text=True, check=True).stdout.splitlines()]

port = 8096
srv = subprocess.Popen([str(BIN), "-m", a.model, "--host", "127.0.0.1", "--port", str(port), "-c", "4096", "-t", "4", "-np", "1", "--no-webui", "--log-disable"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    for _ in range(200):
        try:
            urllib.request.urlopen(f"http://127.0.0.1:{port}/health", timeout=1); break
        except OSError:
            time.sleep(0.1)
    py = []
    for p in qs:
        t0 = time.time()
        post(port, {"prompt": p, "n_predict": 48, "temperature": 0, "cache_prompt": True, "n_probs": 1})
        py.append((time.time() - t0) * 1000)
finally:
    srv.terminate()

pct = lambda xs, f: sorted(xs)[min(int(len(xs) * f), len(xs) - 1)]
for name, xs in (("terllmd (in-process)", cpp), ("llama-server + HTTP", py)):
    f = [x for x, o in zip(xs, first) if o]
    r = [x for x, o in zip(xs, first) if not o]
    print(f"{name:22} first query p50 {st.median(f):5.0f} ms p95 {pct(f, .95):5.0f} | follow-ups p50 {st.median(r):5.0f} ms p95 {pct(r, .95):5.0f}")
