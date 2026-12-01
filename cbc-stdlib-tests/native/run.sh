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
# 5. non-PIC assembly in a shared product: hint after the lld failure (x86-64 only)
if [[ "$(uname -m)" == x86_64 ]]; then
  $CLANG -fcbc -c "$HERE/nonpic.S" -o nonpic.o
  $CLANG -fcbc -fPIC "$HERE/main5.c" nonpic.o -shared -o libnp.so > err 2>&1
  if grep -q "must be position independent" err; then echo "PASS pic-hint"; else echo "FAIL pic-hint"; cat err; fail=1; fi
fi
# 6. exports listing and compiler-runtime libcall in native C (__udivti3 / __int128 division)
cat > rt.c <<'EOT'
__int128 rt_div(__int128 a, __int128 b) { return a / b; }
EOT
cat > mainrt.c <<'EOT'
__int128 rt_div(__int128, __int128);
int main(void) { return rt_div(84, 2) == 42 ? 0 : 1; }
EOT
$CLANG -fno-cbc -fPIC -O1 -c rt.c -o rt.o && $CLANG -fcbc -O1 mainrt.c rt.o -o t8
check native-runtime-libcall 0 ./t8
$CLANG -fcbc -O1 -fPIC mainrt.c rt.o -shared -o librt.so
if "$PREFIX/bin/llvm-nm" -D librt.so | grep -q ' U __divti3'; then echo "FAIL shared-builtins (__divti3 unresolved)"; fail=1; else echo "PASS shared-builtins"; fi
# 7. Level 1: native functions (agents/31)
$CLANG -fcbc -O1 "$HERE/l1_native.c" -o l1
check l1-native-functions 0 ./l1
$CLANG -fcbc -O2 "$HERE/l1_native.c" -o l1o2
check l1-native-functions-O2 0 ./l1o2
$CLANG -fcbc -O1 -fcbc-mode-list="$HERE/l1_modelist.txt" "$HERE/l1_modelist.c" -o l1m
check l1-mode-list 0 ./l1m
$CLANG -fcbc -O1 "$HERE/l1_modelist.c" -o l1m_none -Wno-cbc-unsupported > err 2>&1
if [[ $? -ne 0 ]]; then echo "PASS l1-asm-without-list-fails"; else echo "FAIL l1-asm-without-list-fails"; fail=1; fi
$CLANG -fcbc "$HERE/l1_main_native.c" -o l1x > err 2>&1
if grep -q "cannot be 'cbc(native)'" err; then echo "PASS l1-native-main-error"; else echo "FAIL l1-native-main-error"; cat err; fail=1; fi
$CLANG -fcbc -O1 "$HERE/l1_shared.c" -o l1s
check l1-shared-globals 0 ./l1s
$CLANG -fcbc -O0 "$HERE/l1_shared.c" -o l1s0
check l1-shared-globals-O0 0 ./l1s0
$CLANG -fcbc "$HERE/l1_shared_tls.c" -o l1t > err 2>&1
if grep -q "CBC TLS is emulated" err; then echo "PASS l1-shared-tls-error"; else echo "FAIL l1-shared-tls-error"; cat err; fail=1; fi
$CLANG -fcbc "$HERE/l1_shared_init.c" -o l1i > err 2>&1
if grep -q "takes the address of" err; then echo "PASS l1-shared-init-error"; else echo "FAIL l1-shared-init-error"; cat err; fail=1; fi
$PREFIX/bin/clang++ -fcbc "$HERE/l1_eh.cpp" -o l1z > err 2>&1
if grep -q "cannot contain C++ exception handling" err; then echo "PASS l1-eh-error"; else echo "FAIL l1-eh-error"; cat err; fail=1; fi
exit $fail
