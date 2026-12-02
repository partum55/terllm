#!/usr/bin/env bash
# Train on a Colab GPU from this terminal, bring the model back and turn it into GGUF q4_k_m. The VM is released on exit, also on errors.
#   tools/colab_train.sh VERSION RUN [train.py fit flags...]
#   INIT=v3 tools/colab_train.sh 8 v4 --lr 1e-4 --warmup 100 --micro 64          continue models/terllm-v3 on corpus v8
#   BASE=HuggingFaceTB/SmolLM2-360M GPU=A100 tools/colab_train.sh 8 b360 --micro 64   bigger base, same corpus (same tokenizer)
# env: GPU="A100 L4" (GPUs to try in turn: T4 L4 G4 H100 A100; the training needs bf16, so not T4), TRIES=60 x 2 min while Colab has none free (waiting costs no units),
#      BASE, INIT (a models/terllm-<INIT> dir to continue from), SKIP_GGUF=1
# One-time login (interactive, a human has to do it): see `colab skill`; `colab sessions` must work before this script does.
set -euo pipefail
cd "$(dirname "$0")/.."
# A sleeping laptop drops the websocket and Colab then reclaims the VM together with the unsaved training: hold sleep, idle and the lid switch off while this runs.
if [ -z "${TERLLM_INHIBITED:-}" ] && command -v systemd-inhibit >/dev/null; then
  TERLLM_INHIBITED=1 exec systemd-inhibit --what=sleep:idle:handle-lid-switch --who=terllm --why="Colab training" --mode=block "$0" "$@"
fi
V=${1:?corpus version, e.g. 8}; RUN=${2:?run name, e.g. v4}; shift 2
GPU=${GPU:-"A100 L4"}; TRIES=${TRIES:-60}; INIT=${INIT:-}; BASE=${BASE:-HuggingFaceTB/SmolLM2-135M}
S=terllm-$RUN; D=/content/terllm
HF_FILES="config.json generation_config.json tokenizer.json tokenizer_config.json vocab.json merges.txt added_tokens.json special_tokens_map.json"

retry() { local i; for i in 1 2 3 4 5 6 7 8; do "$@" && return 0; echo "[retry $i/8] $*" >&2; sleep 20; done; return 1; }       # the websocket to a Colab VM drops now and then; not for fit (a retry would restart the training)
# One request with a big file makes the Colab proxy answer 500 (the 16 MB corpus shards are fine): weights travel in 16 MB pieces.
push_big() {                                     # local file -> VM path
  local f=$1 dst=$2 tmp p; tmp=$(mktemp -d); split -b 16m -d "$f" "$tmp/part."
  for p in "$tmp"/part.*; do retry colab upload -s "$S" "$p" "$dst.$(basename "$p")"; done
  echo "import glob, os; ps = sorted(glob.glob('$dst.part.*')); open('$dst', 'wb').write(b''.join(open(p, 'rb').read() for p in ps)); [os.remove(p) for p in ps]; assert os.path.getsize('$dst') == $(stat -c %s "$f"); print('joined')" | colab exec -s "$S" | grep -q joined
  rm -rf "$tmp"
}
pull_big() {                                     # VM path -> local file
  local src=$1 f=$2 tmp n size i; tmp=$(mktemp -d)
  read -r n size < <(echo "d = open('$src', 'rb').read(); k = 16 * 2**20; offs = list(range(0, len(d), k)); [open('$src.part.%03d' % i, 'wb').write(d[o:o + k]) for i, o in enumerate(offs)]; print(len(offs), len(d))" | colab exec -s "$S" | grep -aE '^[0-9]+ [0-9]+$' | tail -1)
  for ((i = 0; i < n; i++)); do retry colab download -s "$S" "$(printf '%s.part.%03d' "$src" "$i")" "$tmp/part.$i"; done
  for ((i = 0; i < n; i++)); do cat "$tmp/part.$i"; done > "$f"
  rm -rf "$tmp"; [ "$(stat -c %s "$f")" = "$size" ]
}
# after the training the model exists only on the VM: if bringing it home fails, the VM stays (stop it yourself once you have the files)
trap 'if [ -n "${KEEP:-}" ]; then echo "model NOT downloaded: VM $S still runs, files are in $D/out/$RUN (colab download -s $S ...; colab stop -s $S)" >&2; else colab stop -s "$S" >/dev/null 2>&1 || true; fi' EXIT
for ((t = 0; t < TRIES; t++)); do                       # "503 Service Unavailable" = no free GPU of that kind right now
  for g in $GPU; do colab new -s "$S" --gpu "$g" && break 2; done
  sleep 120
done
colab status -s "$S" >/dev/null || { echo "no GPU after $TRIES rounds" >&2; exit 1; }
retry colab install -s "$S" tokenizers zstandard 'transformers>=4.56'
retry sh -c "echo \"import os; [os.makedirs(d, exist_ok=True) for d in ('$D/train/v$V', '$D/out/${INIT:-none}')]\" | colab exec -s $S"      # colab upload does not create directories
retry colab upload -s "$S" train/train.py /content/train.py
for f in data/train/v$V/*.jsonl.zst; do retry colab upload -s "$S" "$f" "$D/train/v$V/$(basename "$f")"; done
if [ -n "$INIT" ]; then
  for f in $HF_FILES; do retry colab upload -s "$S" "models/terllm-$INIT/$f" "$D/out/$INIT/$f"; done
  push_big "models/terllm-$INIT/model.safetensors" "$D/out/$INIT/model.safetensors"
fi

# colab exec runs code in a persistent kernel and has no argv: a stub sets sys.argv and runs train.py as __main__ (--timeout: exec stops after 30 s by default)
run() {
  local args; args=$(printf "'%s'," "$@")
  echo "import runpy, sys; sys.argv = ['train.py', ${args}]; _ = runpy.run_path('/content/train.py', run_name='__main__')" | colab exec -s "$S" --timeout 36000 --env PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True
}
retry run prep --version "$V" --data "$D" --base "$BASE"
run fit --version "$V" --run "$RUN" --data "$D" --base "$BASE" ${INIT:+--init "$INIT"} "$@" || echo "[fit exec ended abnormally: checking the VM]" >&2

# colab exec exits 0 even when the cell raised (an OOM, say), and it also ends when its websocket drops while the kernel keeps training. This check runs in the same
# kernel, so it queues behind a still running fit and answers when that is over: FIT_OK = final.json exists, FIT_MISSING = it raised, nothing = no answer.
res=""
for i in 1 2 3 4 5 6; do
  res=$(echo "import os; print('FIT_OK' if os.path.exists('$D/out/$RUN/final.json') else 'FIT_MISSING')" | colab exec -s "$S" --timeout 36000 2>/dev/null || true)
  case "$res" in *FIT_OK*|*FIT_MISSING*) break;; esac
  sleep 30
done
case "$res" in
  *FIT_OK*) ;;
  *FIT_MISSING*) echo "training did not finish (see the log above); VM is stopped" >&2; exit 1 ;;
  *) KEEP=1; echo "lost contact with the VM; it is left running" >&2; exit 1 ;;
esac
KEEP=1
mkdir -p "models/terllm-$RUN"
pull_big "$D/out/$RUN/model.safetensors" "models/terllm-$RUN/model.safetensors"      # the weights first: they exist only on the VM
for f in config.json generation_config.json tokenizer.json tokenizer_config.json; do retry colab download -s "$S" "$D/out/$RUN/$f" "models/terllm-$RUN/$f"; done
for f in vocab.json merges.txt added_tokens.json special_tokens_map.json final.json metrics.jsonl; do colab download -s "$S" "$D/out/$RUN/$f" "models/terllm-$RUN/$f" || true; done   # which tokenizer files exist depends on the transformers version
KEEP=""
colab stop -s "$S"

[ -n "${SKIP_GGUF:-}" ] && exit 0
uv run --no-project --with torch --with transformers --with gguf --with numpy --with sentencepiece --with safetensors \
  python vendor/llama.cpp/convert_hf_to_gguf.py "models/terllm-$RUN" --outfile "models/gguf/terllm-$RUN-bf16.gguf" --outtype bf16
vendor/llama.cpp/build/bin/llama-quantize "models/gguf/terllm-$RUN-bf16.gguf" "models/gguf/terllm-$RUN-q4_k_m.gguf" q4_k_m
echo "next: ./build/terllmd --replay ~/.local/share/terllm/shadow.jsonl --model models/gguf/terllm-$RUN-q4_k_m.gguf > replay-$RUN.jsonl; python3 tools/shadow_report.py replay-$RUN.jsonl --since 2026-11-18"
