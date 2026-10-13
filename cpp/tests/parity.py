"""terllmd (in-process llama.cpp) vs llama-server on the same prompts: same greedy tokens, probabilities within 1e-3, plus latency of both.

uv run --no-project --with zstandard python cpp/tests/parity.py --model models/gguf/terllm-v3-q4_k_m.gguf [--n 300] [--probe paths_probe.jsonl]
Prompts: val examples of the newest data/train/vN that exists, plus the examples of --probe (datagen/paths_probe.py output, they carry <|fs|> blocks).
Both sides see the prompts in the same order, so the growing-prefix KV reuse is exercised the way the plugins do it.
"""
import argparse
import json
import pathlib
import statistics as st
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "runtime"))
from bench import BIN, examples, post  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--model", default=str(ROOT / "models/gguf/terllm-v3-q4_k_m.gguf"))
ap.add_argument("--n", type=int, default=300)
ap.add_argument("--probe", default="")
ap.add_argument("--nocache", action="store_true", help="no KV reuse on either side (isolates cache-reuse numerics)")
ap.add_argument("--daemon", default=str(ROOT / "build/terllmd"))
a = ap.parse_args()

ver = max(int(p.name[1:]) for p in (ROOT / "data/train").glob("v*") if list((p).glob("val-*")))
prompts = [e["prompt"] for e in examples(ver, a.n)]
if a.probe:
    prompts += [json.loads(l)["prompt"] for l in open(a.probe)][: a.n]
print(f"{len(prompts)} prompts (val of v{ver}{' + probe' if a.probe else ''})")

work = ROOT / "build/parity.jsonl"
work.write_text("".join(json.dumps({"prompt": p}) + "\n" for p in prompts))
cpp = [json.loads(l) for l in subprocess.run([a.daemon, "--bench", str(work), "--model", a.model, "--stop-below", "0"], capture_output=True, text=True, check=True, env={**__import__("os").environ, **({"TERLLM_NOCACHE": "1"} if a.nocache else {})}).stdout.splitlines()]

port = 8097
srv = subprocess.Popen([str(BIN), "-m", a.model, "--host", "127.0.0.1", "--port", str(port), "-c", "4096", "-t", "4", "-np", "1", "--no-webui", "--log-disable"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    import urllib.request
    for _ in range(200):
        try:
            urllib.request.urlopen(f"http://127.0.0.1:{port}/health", timeout=1); break
        except OSError:
            time.sleep(0.1)
    same = bad = 0
    dp, py_ms = 0.0, []
    for p, c in zip(prompts, cpp):
        t0 = time.time()
        r = post(port, {"prompt": p, "n_predict": 48, "temperature": 0, "cache_prompt": not a.nocache, "n_probs": 1})
        py_ms.append((time.time() - t0) * 1000)
        ref = []
        for x in r.get("completion_probabilities", []):
            if x["token"] in ("<|end|>", ""):
                break
            ref.append((x["token"], 2.718281828 ** x["logprob"]))
        mine = [(t, q) for t, q in c["toks"]]
        n = len(mine)
        if [t for t, _ in mine] == [t for t, _ in ref[:n]] and (n == len(ref) or "\n" in mine[-1][0]):
            same += 1
            d = max([abs(q - r_) for (_, q), (_, r_) in zip(mine, ref)] or [0])
            if d > dp:
                dp, worst = d, (p[-60:], mine[:6], ref[:6])
        else:
            bad += 1
            if bad <= 5:
                print("MISMATCH\n  prompt tail:", repr(p[-80:]), "\n  cpp:", mine[:8], "\n  srv:", ref[:8])
    cm = [c["ms"] for c in cpp]
    q = lambda xs, f: sorted(xs)[int(len(xs) * f)]
    if dp > 0.02:
        print("largest |dp| on identical tokens:", worst)
    print(f"identical tokens {same}/{same + bad}, max |dp| = {dp:.5f}")
    print(f"latency ms  terllmd p50 {st.median(cm):.0f} p95 {q(cm, .95):.0f} | llama-server+HTTP p50 {st.median(py_ms):.0f} p95 {q(py_ms, .95):.0f}")
finally:
    srv.terminate()
