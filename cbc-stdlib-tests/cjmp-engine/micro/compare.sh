#!/bin/bash
# The 21 small functions of m.c compiled at -Oz for CBC and for AArch64 Android, side by side (agents/39-cjmp-engine-size.md, 6.3).
# usage: compare.sh [outdir]   (needs the Cangjie SDK environment for the CBC link: source <sdk>/cangjie/envsetup.sh)
set -euo pipefail
H="$(cd "$(dirname "$0")" && pwd)"
B="${CBC_PREFIX:-$H/../../../build-install-release}/bin"
O="${1:-$(mktemp -d)}"; mkdir -p "$O"; cd "$O"
"$B/clang" -fcbc -Oz -shared -fPIC -o cbc.so "$H/m.c" -Wl,-mllvm=-cbc-print-instructions=cbc.tsv
"$B/clang" --target=aarch64-linux-android30 -Oz -fPIC -c "$H/m.c" -o native.o
"$B/llvm-objdump" -dr native.o > native.s
python3 -I "$H/pair.py" > pairs.txt
grep -E '^---' pairs.txt
echo "full listing: $O/pairs.txt"
