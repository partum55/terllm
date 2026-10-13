"""The C++ YAML subset parser against PyYAML on every scenario file (+ probes.yaml): identical data, identical key order.

uv run --no-project --with pyyaml python cpp/tests/yaml_check.py [build/terllm-data]
"""
import json
import pathlib
import subprocess
import sys

import yaml

ROOT = pathlib.Path(__file__).resolve().parents[2]
exe = sys.argv[1] if len(sys.argv) > 1 else str(ROOT / "build/terllm-data")
files = sorted((ROOT / "datagen/scenarios").rglob("*.yaml")) + [ROOT / "datagen/probes.yaml"]
got = subprocess.run([exe, "yaml2json", *map(str, files)], capture_output=True, text=True, check=True).stdout.splitlines()
bad = 0
for f, line in zip(files, got):
    want = yaml.safe_load(f.read_text())
    if json.dumps(want) != json.dumps(json.loads(line)):                 # json.dumps keeps dict order: key order is compared too
        bad += 1
        a, b = json.dumps(want), json.dumps(json.loads(line))
        k = next((i for i in range(min(len(a), len(b))) if a[i] != b[i]), min(len(a), len(b)))
        print("DIFF", f.name, "at", k, "\n  want:", a[max(0, k - 60):k + 80], "\n  got :", b[max(0, k - 60):k + 80])
print(f"{len(files) - bad}/{len(files)} yaml files identical to PyYAML")
sys.exit(1 if bad else 0)
