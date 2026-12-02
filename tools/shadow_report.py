"""Offline precision / chars saved from the plugin's shadow log, or from its replay (`terllmd --replay`: same records, fresh decode + candidate scores).

uv run tools/shadow_report.py [~/.local/share/terllm/shadow.jsonl | replay.jsonl] [--thresholds 0.8,0.95] [--since 2026-11-20] [--until ...]

An event is a (typed prefix, what the daemon showed) pair. A suggestion is correct iff typed + suggestion is a prefix of the command that was finally run.
Only events with something left to predict count (fs key present = written by the C++ daemon; typed is a proper prefix of the final command).
saved = best single acceptance per command (len(suggestion) - 1 for the accept key) / characters of all commands that exited 0.
Columns: everything / without clear+cd / cd only. Prints aggregates only.
"""
import argparse
import datetime
import json
import os

import policy

ap = argparse.ArgumentParser()
ap.add_argument("path", nargs="?", default="~/.local/share/terllm/shadow.jsonl")
ap.add_argument("--thresholds", default="0.8,0.95")
ap.add_argument("--since", default="")
ap.add_argument("--until", default="")
a = ap.parse_args()
day = lambda r: datetime.date.fromtimestamp(r["t"]).isoformat()
recs = [json.loads(l) for l in open(os.path.expanduser(a.path)) if l.strip()]
recs = [r for r in recs if r["exit"] == 0 and r["cmd"].strip() and a.since <= day(r) and (not a.until or day(r) < a.until)]
recs = [r for r in recs if r["events"] and all("fs" in e for e in r["events"])]
first = lambda r: r["cmd"].split()[0]
groups = {"all": recs, "no clear/cd": [r for r in recs if first(r) not in ("clear", "cd")], "cd": [r for r in recs if first(r) == "cd"]}
replay = any("cand_toks" in e for r in recs for e in r["events"])
print(f"{len(recs)} commands ({'replay' if replay else 'shadow log'}), accepted in-shell {sum(r['accepted'] for r in recs)}, "
      f"avg {sum(len(e['typed']) for r in recs for e in r['events']) / max(sum(len(r['events']) for r in recs), 1):.1f} chars typed per event")


def live(r, e):
    return r["cmd"].startswith(e["typed"]) and e["typed"] != r["cmd"]


def evaluate(rs, pick):
    total = sum(len(r["cmd"]) for r in rs) or 1
    saved = shown = right = 0
    for r in rs:
        best = 0
        for e in r["events"]:
            if not live(r, e):
                continue
            s = pick(e)
            if not s:
                continue
            shown += 1
            if r["cmd"].startswith(e["typed"] + s):
                right += 1
                best = max(best, len(s) - 1)
        saved += best
    return f"{right / max(shown, 1):5.1%} {saved / total:5.1%}"


def row(name, pick):
    print(f"{name:34}" + "  ".join(f"{evaluate(rs, pick)}" for rs in groups.values()))


print(f"{'':34}" + "  ".join(f"{g:^11}" for g in groups) + "      (precision saved)")
hist = lambda e: e["cands"][0][len(e["typed"]):] if e["cands"] else ""
toks = lambda e: [tuple(x) for x in e["toks"]]
conf = lambda x, t: policy.confident_prefix([tuple(y) for y in x if y[0] != "<|end|>"], t)     # candidate scores end with <|end|>: not part of the text
row("logged shown (what you saw)", lambda e: e["shown"])
row("history", hist)
for t in map(float, a.thresholds.split(",")):
    m = lambda e, t=t: policy.confident_prefix(toks(e), t)
    row(f"model {t}", m)
    row(f"hybrid {t} (model, else history)", lambda e, m=m: m(e) or hist(e))
if replay:
    def word(e):
        return e["typed"].rpartition(" ")[2]

    def fs_one(e):                                       # fish-like: one file/dir/command candidate for the word under the cursor
        return e["fs"][0][len(word(e)):] if len(e["fs"]) == 1 and e["fs"][0].startswith(word(e)) and e["fs"][0] != word(e) else ""

    def scored(e, t):                                    # the longest prefix of any history / fs candidate that the model believes (all tokens >= t)
        c = [conf(x, t) for x in e["cand_toks"] if x] + [conf(x, t) for x in e["fs_toks"] if x]
        return max(c, key=len) if c else ""

    for tm in (0.8, 0.95):
        m = lambda e, tm=tm: policy.confident_prefix(toks(e), tm)
        row(f"model {tm}, else fs single", lambda e, m=m: m(e) or fs_one(e))
        row(f"model {tm}, else hist, else fs", lambda e, m=m: m(e) or hist(e) or fs_one(e))
        for tc in (0.05, 0.2, 0.5):
            row(f"judge m{tm} c{tc}: model else scored", lambda e, m=m, tc=tc: m(e) or scored(e, tc))
            row(f"judge m{tm} c{tc}: + hist/fs if silent", lambda e, m=m, tc=tc: m(e) or scored(e, tc) or fs_one(e))
