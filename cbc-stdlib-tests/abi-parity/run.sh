#!/usr/bin/env bash
# ABI parity of CBC with the host C ABI: native <-> CBC calls in every direction (see parity_main.c).
# Usage: PREFIX=<clang install> ./run.sh      (x86-64 host). The Android arm64 flavour is run by run-android.sh.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PREFIX="${PREFIX:-$HERE/../../build-install-release}"
if [[ -z "${CANGJIE_HOME:-}" ]]; then source "${ENVSETUP:-/home/user/dev/hotfix-sdk/cangjie/envsetup.sh}"; fi
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
for O in -O0 -O2; do
  printf 'abi parity %s: ' "$O"
  "$PREFIX/bin/clang" -fcbc $O -fvisibility=default -shared -fPIC -I"$HERE" "$HERE/cbc_lib.c" -o "$work/libc_side.so" 2>"$work/err" \
    && gcc $O -I"$HERE" "$HERE/parity_main.c" -o "$work/parity" -L"$work" -lc_side -L"$CANGJIE_HOME/tools/lib" -lcbcengine -ldl \
         -Wl,-rpath,"$work" -Wl,-rpath,"$CANGJIE_HOME/tools/lib" 2>>"$work/err" \
    && "$work/parity" >"$work/out" 2>&1 && { echo ok; continue; }
  echo FAIL; cat "$work/err" "$work/out"; exit 1
done
