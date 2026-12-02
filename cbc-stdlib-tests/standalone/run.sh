#!/usr/bin/env bash
# Standalone-mode scenarios (no Cangjie runtime): a CBC shared library with embedded CBC used by a native program,
# the remote-CBC scenario (host ELF shipped, CBC registered at run time), and a CBC executable calling a CBC
# library. Usage: PREFIX=<clang install> ./run.sh   (CANGJIE_HOME must be set, see ../run.sh)
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PREFIX="${PREFIX:-$HERE/../../build-install-release}"
CLANG="$PREFIX/bin/clang"
if [[ -z "${CANGJIE_HOME:-}" ]]; then
  source "${ENVSETUP:-/home/user/dev/hotfix-sdk/cangjie/envsetup.sh}"
fi
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
fail=0
step() { printf '%s: ' "$1"; }
ok() { echo ok; }
bad() { echo FAIL; fail=1; }

LIBDIRS=(-L"$CANGJIE_HOME/tools/lib" -Wl,-rpath,"$CANGJIE_HOME/tools/lib" -Wl,-rpath,"$work")
# runtime-free: a native program must never need the Cangjie runtime
nat() { gcc -O1 "$@" -lcbcengine -ldl -lpthread "${LIBDIRS[@]}"; }

step "embedded CBC library, native client"
"$CLANG" -fcbc -fvisibility=default -shared -fPIC "$HERE/lib_a.c" -o "$work/liba.so" 2>"$work/err" \
  && nat "$HERE/main_native.c" -o "$work/native" 2>>"$work/err" \
  && "$work/native" "$work/liba.so" >"$work/out" 2>&1 && grep -q '^OK$' "$work/out" && ok || { bad; cat "$work/err" "$work/out"; }

step "remote CBC (host ELF + separate buffer)"
"$CLANG" -fcbc -fvisibility=default -shared -fPIC "$HERE/lib_a.c" -Wl,--cbc-host-only -Wl,--cbc-emit="$work/a.cbc" -o "$work/libhost.so" 2>"$work/err" \
  && nat "$HERE/main_remote.c" -o "$work/remote" 2>>"$work/err" \
  && "$work/remote" "$work/libhost.so" "$work/a.cbc" >"$work/out" 2>&1 && grep -q '^OK$' "$work/out" && ok || { bad; cat "$work/err" "$work/out"; }

step "CBC executable calling a CBC library"
"$CLANG" -fcbc "$HERE/main_cross.c" -o "$work/cross" -L"$work" -l:liba.so 2>"$work/err" \
  && LD_LIBRARY_PATH="$work:${LD_LIBRARY_PATH:-}" "$work/cross" >"$work/out" 2>&1 && grep -q '^OK$' "$work/out" && ok || { bad; cat "$work/err" "$work/out"; }

step "no Cangjie runtime in a CBC executable"
"$CLANG" -fcbc "$HERE/no_runtime.c" -o "$work/norun" 2>"$work/err" && "$work/norun" >"$work/out" 2>&1 && ok || { bad; cat "$work/err" "$work/out"; }

step "unresolved C symbol is named"
"$CLANG" -fcbc "$HERE/unresolved.c" -o "$work/unres" 2>"$work/err" && ! "$work/unres" >"$work/out" 2>&1 && grep -q "unresolved C symbol 'no_such_fn'" "$work/out" && ok || { bad; cat "$work/err" "$work/out"; }

step "CBC in a process that hosts the Cangjie runtime (OS thread and cjthread)"
RT="$CANGJIE_HOME/runtime/lib/linux_x86_64_cjnative"
if [[ -f "$RT/libcangjie-runtime.so" ]]; then
  gcc -O1 -I"$HERE/../../llvm/tools/cbc-ld/crt" "$HERE/main_mixed.c" -o "$work/mixed" -L"$RT" -lcangjie-runtime -ldl \
      -Wl,-rpath,"$RT" -L"$CANGJIE_HOME/tools/lib" -lcbcengine -Wl,-rpath,"$CANGJIE_HOME/tools/lib" 2>"$work/err" \
    && "$work/mixed" "$work/liba.so" >"$work/out" 2>&1 && grep -q '^OK$' "$work/out" && ok || { bad; cat "$work/err" "$work/out"; }
else
  echo "skipped (no libcangjie-runtime.so)"
fi

exit $fail
