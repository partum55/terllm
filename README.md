# terllm

Local AI command autocomplete for **zsh** and **bash**. A 135M-parameter model suggests the rest of the command you are typing as grey ghost text, like
zsh-autosuggestions, but the suggestion comes from a model that sees your directory, git state and recent commands instead of only matching your history.

- Runs entirely on your CPU: one native C++ daemon with [llama.cpp](https://github.com/ggml-org/llama.cpp) linked in, no Python at runtime. Nothing leaves your machine.
- Never executes anything. It only draws text; accept it with <kbd>→</kbd> / <kbd>End</kbd> (bash also <kbd>Ctrl-E</kbd>) at the end of the line.
- Also completes files, directories and commands (fish style): the model is shown what tab completion would offer and decides whether to use it.

## Install (Debian / Ubuntu, amd64)

Download the `.deb` from the [latest release](https://github.com/partum55/terllm/releases/latest) and install it:

```sh
sudo apt install ./terllm_0.4.0_amd64.deb
```

The package enables terllm in `~/.zshrc` and `~/.bashrc` of every normal user (a marked block; symlinked rc files are left alone and only reported) and
`apt remove terllm` takes it out again. Open a new terminal. The first one starts the daemon (a few seconds to load the model); it exits after 15
minutes without a connected shell and the next terminal starts it again.

Requirements: an x86-64 CPU with AVX2, and zsh or bash >= 5.1.

### Manual setup

```sh
source /usr/lib/terllm/runtime/terllm.zsh     # zsh (disables zsh-autosuggestions: both draw in POSTDISPLAY)
source /usr/lib/terllm/runtime/terllm.bash    # bash >= 5.1
```

### Build from source

```sh
git clone https://github.com/ggml-org/llama.cpp vendor/llama.cpp && git -C vendor/llama.cpp checkout $(cat packaging/llama.cpp.rev)
cmake -S . -B build && cmake --build build -j       # build/terllmd; the plugins find it next to the checkout
./build/terllm_tests                                  # prompt-format parity with the Python reference (cpp/tests/golden.json)
```

The model goes to `models/gguf/` ([Hugging Face](https://huggingface.co/partum/terllm); `packaging/build-deb.sh` downloads it).

## How it works

```
shell plugin ──unix socket──▶ terllmd (C++, llama.cpp in the same process)
 (zsh / bash)                  per-shell context, greedy decoding with KV-cache reuse
```

1. The plugin reports each finished command (exit code, cwd, venv) and every buffer you type.
2. The daemon keeps the last commands of each shell and builds the prompt: cwd, `ls`, git status, venv, recent history, the older history commands that
   extend what you typed, and the tab-completion candidates for the word under the cursor.
3. The answer is a hybrid. The most recent matching history command is sent at once (a few ms); the model continues the line and, when it is
   confident, its suggestion replaces it. The model's suggestion is shown only up to the point where every token has probability >= 0.8
   (`--threshold`), cut at a word boundary. Decoding stops at the first token that is not confident, since nothing after it would be shown.
4. A new keystroke cancels the decode of the old prefix and stale answers are dropped, so the ghost text always belongs to what is on the line now.

The prompt format is defined once, in [`cpp/core/render.cpp`](cpp/core/render.cpp), and used by both the corpus exporter and the daemon;
`terllm_tests` checks it against recorded answers (`cpp/tests/golden.json`) byte for byte.

## The model

[SmolLM2-135M](https://huggingface.co/HuggingFaceTB/SmolLM2-135M) fine-tuned (loss on the completion only) on a synthetic corpus of shell sessions:

- ~220k sessions in 8 classes (error recovery, routine git/tools, state-dependent actions, chained commands, navigation, paths, text-to-command, created-then-used files), including `claude`, `gh`, `uv`, `hf`, `podman`, `ssh` and home-directory navigation.
- About 2.3k examples from the author's own shell log (`terllm-data export-shadow`): every word the synthetic corpus does not know (project, host and user names) is replaced by a neutral word, records with IP addresses, e-mail addresses or secret-looking words are dropped.
- Sessions are scripted from seed scenarios (`scenarios/`), executed by a shell/git/filesystem simulator (`cpp/sim/`) and validated against a real
  Ubuntu container. Text-to-command pairs come from [tldr-pages](https://github.com/tldr-pages/tldr) and [NL2Bash](https://github.com/TellinaTool/nl2bash)
  (see [`data/SOURCES.md`](data/SOURCES.md) for licenses).
- Trained on a Colab/CUDA GPU (`train/train.py`), quantized to GGUF `q4_k_m`. Weights: [huggingface.co/partum/terllm](https://huggingface.co/partum/terllm).

### How good is it

Honest numbers, all measured on synthetic data:

| Check | Result |
|---|---|
| Exact match of the whole completion, held-out synthetic sessions | ~61% |
| Path arguments with fresh names (`tools/fs_eval.py`) | 73.5% (v2 without the candidate list: 33%) |
| Path arguments in unseen command / directory shapes | ~15% (n=61) |

The model generalises across names but not yet across command and tree shapes, and synthetic scores overstate real use. The number that matters is
on your own commands, see below.

On a real shell log (the author's, two weeks that were held out of the training data, 313 commands, `terllmd --replay`; precision = the share of shown suggestions that
were right, saved = the share of typed characters that acceptance would have saved):

| | v3 (0.3.0) | v5 (0.4.0) |
|---|---|---|
| Model alone, threshold 0.8 | 65% / 2.3% | 76% / 3.1% |
| Model alone, without `clear` and `cd` | 45% / 0.6% | 68% / 1.3% |
| Shown by default (model, else history, else the only tab-completion candidate) | 53% / 6.7% | 53% / 8.0% |
| History only (like zsh-autosuggestions) | 37% / 6.8% | 37% / 6.8% |

The model is much more often right when it speaks; the gain in saved keystrokes over plain history is small (about 1 point), most of the saving is `cd` and `clear`. One person, one
machine, a few hundred commands: treat it as a direction, not a benchmark.

## Measure it on your own shell

The daemon appends a local log of what it suggested for every prefix you typed and what you finally ran to `~/.local/share/terllm/shadow.jsonl`
(mode 0600, never uploaded, records that look like they contain secrets are skipped). Then:

```sh
uv run tools/shadow_report.py            # precision and characters saved per confidence threshold
./build/terllmd --replay ~/.local/share/terllm/shadow.jsonl --model NEW.gguf > replay.jsonl; uv run tools/shadow_report.py replay.jsonl   # the same events with another model
uv run tools/hist_baseline.py            # what zsh-autosuggestions (history prefix match) achieves on your ~/.zsh_history
```

## Known limits

- Directories with more than 20 matches give the model no candidates, so it guesses names there.
- Words with quotes, globs, `$`, `=` and similar are not completed.
- x86-64 with AVX2 only for the packaged build; other platforms need a local llama.cpp build.
- English commands; the model is small and will be wrong often. Check the suggestion before pressing <kbd>→</kbd> then <kbd>Enter</kbd>.

## Repository layout

| Path | What |
|---|---|
| `cpp/` | the daemon (`daemon/`), prompt rendering and policy (`core/`), tests (`tests/`: golden parity, llama-server parity, latency, daemon end to end) |
| `cpp/sim`, `cpp/gen` | `terllm-data`: shell/git simulator, session builder, quality gates, corpus export (C++) |
| `scenarios/` | seed scenarios (YAML) and the command list for the prompt renderer |
| `sandbox/` | Docker image and `sandbox.sh` used to validate the simulator against a real shell; `harvest.py` collects error/flag data |
| `runtime/` | zsh and bash plugins |
| `tools/` | Python evaluation scripts (need a `llama-server` build): shadow report, history baseline, EM/latency bench |
| `train/` | `train.py`: fine-tuning on a CUDA GPU (Colab); the only Python in the training path |
| `packaging/` | `.deb` build, maintainer scripts; CI builds it on every push and publishes it on `v*` tags |

Debugging: the daemon logs to `/tmp/terllmd.log`; `TERLLM_SOCK` overrides the socket path. Tests: `./build/terllm_tests`,
`uv run --no-project python cpp/tests/daemon_test.py`, `uv run --no-project --with pyte python tools/test_terllm_bash.py`.
Package: `packaging/build-deb.sh <version>`.

## License

MIT, see [LICENSE](LICENSE). The model derives from SmolLM2 (Apache-2.0); training-data sources are listed in [`data/SOURCES.md`](data/SOURCES.md).
