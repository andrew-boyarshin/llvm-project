#!/usr/bin/env bash
# Native inputs in a CBC link (agents/30): assembly, native objects, archives.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PREFIX="${PREFIX:-$ROOT/build-install-release}"
CLANG="$PREFIX/bin/clang"
if [[ -z "${CANGJIE_HOME:-}" ]]; then
  for f in "${ENVSETUP:-}" /home/user/dev/hotfix-sdk/cangjie/envsetup.sh; do
    [[ -n "$f" && -f "$f" ]] && source "$f" && break
  done
fi
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
fail=0
check() { # name, expected-rc, command...
  local name="$1" want="$2"; shift 2
  "$@" > "$work/out" 2>&1; local rc=$?
  if [[ $rc -ne $want ]]; then echo "FAIL $name (rc=$rc, want $want)"; cat "$work/out"; fail=1
  else echo "PASS $name"; fi
}
cd "$work"

# 1. asm + callback (R2, 10 args), PIE
$CLANG -fcbc -O1 -c "$HERE/asm_add.S" -o asm.o && $CLANG -fcbc -O1 "$HERE/main.c" asm.o -o t1
check asm-pie 0 ./t1
# 1b. as DSO + launcher is covered by the same link with -shared
$CLANG -fcbc -O1 -fPIC "$HERE/main.c" asm.o -shared -o libt1.so
check asm-shared-links 0 test -f libt1.so

# 2. native C object and archive (positional and -l)
$CLANG -fno-cbc -fPIC -O1 -c "$HERE/vendor.c" -o vendor.o
$CLANG -fcbc -O1 "$HERE/main2.c" vendor.o -o t2
check native-object 0 ./t2
rm -f libvendor.a; "$PREFIX/bin/llvm-ar" rc libvendor.a vendor.o
$CLANG -fcbc -O1 "$HERE/main2.c" libvendor.a -o t3
check native-archive 0 ./t3
$CLANG -fcbc -O1 "$HERE/main2.c" -L. -lvendor -o t4
check native-archive-l 0 ./t4

# 3. hidden native symbol referenced from CBC: diagnostic
$CLANG -fcbc -c "$HERE/hidden.S" -o hidden.o
$CLANG -fcbc "$HERE/main3.c" hidden.o -o t5 > err 2>&1
if grep -q "is referenced from CBC code but is hidden" err; then echo "PASS hidden-error"; else echo "FAIL hidden-error"; cat err; fail=1; fi
# 4. native code referencing CBC data (R3) and a native main (R5)
$CLANG -fcbc -c "$HERE/data_ref.S" -o data_ref.o
$CLANG -fcbc "$HERE/main4.c" data_ref.o -o t6 > err 2>&1
if grep -q "references CBC data 'g_cbc'" err; then echo "PASS cbc-data-error"; else echo "FAIL cbc-data-error"; cat err; fail=1; fi
$CLANG -fcbc -c "$HERE/dup.S" -o dup.o
$CLANG -fcbc "$HERE/main4.c" dup.o -o t7 > err 2>&1
if grep -q "defined both as CBC code" err || grep -q "native 'main'" err; then echo "PASS duplicate-main-error"; else echo "FAIL duplicate-main-error"; cat err; fail=1; fi
exit $fail
