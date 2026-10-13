#!/usr/bin/env bash
# Build dist/terllm_<version>_amd64.deb: /usr/lib/terllm/{bin/terllmd, runtime/ (shell plugins), models/gguf/}. terllmd is one static binary
# (portable AVX2 CPU build with llama.cpp linked in), it finds the model relative to itself.
#   packaging/build-deb.sh 0.3.0 [models/gguf/terllm-v3-q4_k_m.gguf]       needs: cmake, g++, fakeroot, dpkg-deb, curl, git (llama.cpp and the model are fetched when missing)
set -euo pipefail
cd "$(dirname "$0")/.."
VER=${1:?usage: build-deb.sh <version> [model.gguf]}
MODEL=${2:-models/gguf/terllm-v3-q4_k_m.gguf}
if [ ! -d vendor/llama.cpp ]; then                       # CI / fresh clone: the pinned llama.cpp revision
  git clone -q https://github.com/ggml-org/llama.cpp vendor/llama.cpp && git -C vendor/llama.cpp checkout -q "$(cat packaging/llama.cpp.rev)"
fi
if [ ! -f "$MODEL" ]; then                               # the model lives on Hugging Face (models/ is not in git): terllm-v3-q4_k_m.gguf -> v3/
  b=$(basename "$MODEL"); v=${b#terllm-}; v=${v%%-*}; mkdir -p "$(dirname "$MODEL")"
  curl -fL --retry 3 -o "$MODEL" "https://huggingface.co/partum/terllm/resolve/main/$v/$b"
fi
B=${TERLLM_BUILD:-packaging/_build}                       # cmake build dir: static llama.cpp + terllmd, reused between runs (CI caches it)
cmake -S . -B "$B" -DCMAKE_BUILD_TYPE=Release -DTERLLM_PORTABLE=ON -DTERLLM_MODEL="$(basename "$MODEL")" >/dev/null
cmake --build "$B" --target terllmd terllm_tests -j"$(nproc)"
"$B/terllm_tests"                                         # prompt-format parity with the Python reference: no package without it
S=$(mktemp -d); trap 'rm -rf "$S"' EXIT
R=$S/usr/lib/terllm
install -d "$R/runtime" "$R/bin" "$R/models/gguf" "$S/DEBIAN" "$S/usr/share/doc/terllm"
install -m644 runtime/terllm.zsh runtime/terllm.bash "$R/runtime/"
install -m755 -s "$B/terllmd" "$R/bin/terllmd"
install -m644 "$MODEL" "$R/models/gguf/$(basename "$MODEL")"
install -m755 packaging/postinst packaging/postrm "$S/DEBIAN/"
install -m644 packaging/copyright "$S/usr/share/doc/terllm/copyright"
cat > "$S/DEBIAN/control" <<CTL
Package: terllm
Version: $VER
Architecture: amd64
Maintainer: Nazar Mykhailyshchuk <partumyt@gmail.com>
Depends: libc6, libstdc++6, libgcc-s1, libgomp1
Recommends: zsh
Section: shells
Priority: optional
Installed-Size: $(du -sk "$S/usr" | cut -f1)
Homepage: https://github.com/partum55/terllm
Description: local AI command autocomplete for zsh and bash (ghost text)
 A 135M-parameter model suggests the rest of the command you are typing, plus files, directories and
 commands (fish style), and never executes anything. Everything runs locally on the CPU.
 .
 Installing it enables it in the ~/.bashrc and ~/.zshrc of every normal user (a marked block, removed again by
 apt remove); new terminals start the suggestion daemon on demand and it exits when idle. Manual setup:
   zsh:  source /usr/lib/terllm/runtime/terllm.zsh      bash (5.1+):  source /usr/lib/terllm/runtime/terllm.bash
CTL
mkdir -p dist
fakeroot dpkg-deb --build -Zxz "$S" "dist/terllm_${VER}_amd64.deb" >/dev/null
ls -la "dist/terllm_${VER}_amd64.deb"
