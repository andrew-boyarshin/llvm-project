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

# 3. hidden native symbols are reached through the host's native table (agents/30): no error, and no name in .dynsym
$CLANG -fcbc -c "$HERE/hidden.S" -o hidden.o
$CLANG -fcbc "$HERE/main3.c" hidden.o -o t5 > err 2>&1
check hidden-native-links 0 test -x t5
check hidden-native-runs 0 ./t5
check hidden-native-not-exported 0 bash -c "! $PREFIX/bin/llvm-nm -D --defined-only t5 | grep -q vendor_hidden"
$CLANG -fcbc -c "$HERE/hidden_table.S" -o hidden_table.o
for O in -O0 -O1 -O2; do
  $CLANG -fcbc $O "$HERE/hidden_table.c" hidden_table.o -o ht$O > err 2>&1
  check "hidden-table$O" 0 ./ht$O
done
check hidden-table-not-exported 0 bash -c "! $PREFIX/bin/llvm-nm -D --defined-only ht-O1 | grep -q 'nat_'"
check hidden-table-uses-ld-native 0 bash -c "python3 /home/user/dev/cbc-engine/tools/extract_cbc.py ht-O1 -o ht.cbc >/dev/null && /home/user/dev/hotfix-sdk/cangjie/tools/bin/disasm ht.cbc | grep -q 'ld.native'"
# a host or image of another toolchain version, or a relinked native table, is a clean error (agents/30 §5.7)
python3 - ht-O1 <<'EOT'
import sys
d = open(sys.argv[1], 'rb').read()
i = d.find(bytes([0x43, 0x42, 0x48, 1]) + b'\x10\x00\x00\x00')       # the descriptor: magic 'CBH\x01', stride 16
assert i > 0
def save(name, data): open(name, 'wb').write(bytes(data)); import os; os.chmod(name, 0o755)
save('ht_oldhost', d[:i] + b'CBCH' + d[i + 4:])                          # the old descriptor magic
b = bytearray(d); b[i + 48] ^= 0xFF; save('ht_badhash', b)               # natives_hash
b = bytearray(d); b[i + 36] = 0; save('ht_nocount', b)                   # native_count
j = d.find(b'CBC\x01')                                                  # the image: poolOffset (offset 8) of the old layout
assert j > 0
b = bytearray(d); b[j + 8] = 57; save('ht_oldimage', b)
EOT
for v in oldhost badhash nocount oldimage; do
  { ./ht_$v > err 2>&1; } 2>/dev/null; rc=$?
  if [[ $rc -ne 0 ]] && grep -q "does not match its host ELF\|older toolchain" err; then echo "PASS stale-$v-clean-error"; else echo "FAIL stale-$v-clean-error (rc=$rc)"; cat err; fail=1; fi
done
# the table: native comparator through qsort, native data written by both sides, an archive member pulled by the
# table's strong reference only (no -u), for default and hidden visibility of the native part
for vis in default hidden; do
  $CLANG -fno-cbc -fPIC -O1 -fvisibility=$vis -c "$HERE/table_native.c" -o tn_$vis.o
  $CLANG -fno-cbc -fPIC -O1 -fvisibility=$vis -c "$HERE/table_archive.c" -o ta_$vis.o
  rm -f libta_$vis.a; "$PREFIX/bin/llvm-ar" rc libta_$vis.a ta_$vis.o
  for O in -O0 -O2; do
    $CLANG -fcbc $O "$HERE/table_main.c" tn_$vis.o libta_$vis.a -o tt_$vis$O > err 2>&1
    check "table-$vis$O" 0 ./tt_$vis$O
  done
done
check table-hidden-not-in-dynsym 0 bash -c "! $PREFIX/bin/llvm-nm -D --defined-only tt_hidden-O2 | grep -q 'nat_'"
# a Level 1 product exports neither __cbc_nat.* nor the shared-variable slots
$CLANG -fcbc -O1 -fvisibility=default -shared -fPIC -Dmain=l1_main "$HERE/l1_native.c" -o libl1n.so > err 2>&1
$CLANG -fcbc -O1 -fvisibility=default -shared -fPIC -Dmain=l1_main "$HERE/l1_shared.c" -o libl1s.so >> err 2>&1
check level1-no-internal-dynsyms 0 bash -c "test -f libl1n.so && test -f libl1s.so && ! $PREFIX/bin/llvm-nm -D --defined-only libl1n.so libl1s.so | grep -q '__cbc_nat\\.\\|__cbc_shared\\.'"
# a host ELF whose native table differs from the CBC image it is paired with is incompatible (remote CBC)
$CLANG -fcbc -O1 -fvisibility=default -shared -fPIC "$HERE/table_remote_a.c" hidden_table.o -Wl,--cbc-host-only -Wl,--cbc-emit=ra.cbc -o libra.so > err 2>&1
$CLANG -fcbc -O1 -fvisibility=default -shared -fPIC "$HERE/table_remote_b.c" hidden_table.o -Wl,--cbc-host-only -Wl,--cbc-emit=rb.cbc -o librb.so >> err 2>&1
if [[ -f libra.so && -f librb.so ]]; then
  gcc -O1 "$HERE/../standalone/main_remote.c" -o remote_t -ldl -L"$CANGJIE_HOME/tools/lib" -lcbcengine -Wl,-rpath,"$CANGJIE_HOME/tools/lib" > err2 2>&1
  check table-remote-paired 0 bash -c "./remote_t ./libra.so ./ra.cbc | tail -1 | grep -q '^OK$'"
  check table-remote-reordered-incompatible 0 bash -c "! ./remote_t ./libra.so ./rb.cbc 2>&1 | tail -1 | grep -q '^OK$'"
else echo "FAIL table-remote-build"; cat err; fail=1; fi
# --version-script reaches the deferred native link (agents/24 §6 step 4): a native input's symbol that the script makes
# local is not exported, the node's version is in the product (.gnu.version_d), and the product still loads
$CLANG -fno-cbc -fPIC -O1 -c "$HERE/vs4_native.c" -o vs4_native.o
$CLANG -fcbc -O1 -fvisibility=default -shared -fPIC "$HERE/../standalone/lib_a.c" vs4_native.o -Wl,--version-script="$HERE/vs4.map" -o liba_vs4.so > err 2>&1
check vs4-links 0 test -f liba_vs4.so
check vs4-native-local-hidden 0 bash -c "! $PREFIX/bin/llvm-nm -D --defined-only liba_vs4.so | grep -q ' nat_priv'"
check vs4-native-global-exported 0 bash -c "$PREFIX/bin/llvm-nm -D --defined-only liba_vs4.so | grep -q ' nat_pub'"
check vs4-host-exported 0 bash -c "$PREFIX/bin/llvm-nm -D --defined-only liba_vs4.so | grep -q ' __cbc_host' && $PREFIX/bin/llvm-nm -D --defined-only liba_vs4.so | grep -q ' __cbc_lib_start'"
check vs4-version-definition 0 bash -c "$PREFIX/bin/llvm-readelf -V liba_vs4.so | grep -q 'V1'"
gcc -O1 "$HERE/../standalone/main_native.c" -o native_vs4 -ldl -lpthread -L"$CANGJIE_HOME/tools/lib" -lcbcengine -Wl,-rpath,"$CANGJIE_HOME/tools/lib" > err 2>&1
check vs4-loads-and-runs 0 bash -c "./native_vs4 ./liba_vs4.so | tail -1 | grep -q '^OK$'"
$CLANG -fcbc -O1 "$HERE/vs4_main.c" vs4_native.o -Wl,--version-script="$HERE/vs4_exe.map" -o t_vs4_exe > err 2>&1
check vs4-executable-runs 0 ./t_vs4_exe
# --gc-sections: constructors tied to template static members behave as in a native link; the removed definitions are listed
for f in a b; do $CLANG -fno-cbc -O1 -fvisibility=hidden -ffunction-sections -fdata-sections -c "$HERE/gc_$f.cpp" -o gcn_$f.o; done
$CLANG -fno-cbc gcn_a.o gcn_b.o -Wl,--gc-sections -o gc_native
$CLANG -fcbc -O1 -fvisibility=hidden "$HERE/gc_a.cpp" "$HERE/gc_b.cpp" -Wl,--gc-sections -Wl,--print-gc-sections=gc_removed.txt -o gc_cbc > err 2>&1
check gc-ctor-same-as-native 0 bash -c "test \"\$(./gc_cbc)\" = \"\$(./gc_native)\" && test \"\$(./gc_cbc)\" = 'unused=1 used=1 both=1'"
check gc-removes-dead-function 0 grep -q "_Z7touch3av" gc_removed.txt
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
# Without an annotation the asm function now falls back to native (Level 2).
$CLANG -fcbc -O1 "$HERE/l1_modelist.c" -o l1m_auto > /dev/null 2>&1
check l1-asm-without-list-falls-back 0 ./l1m_auto
$CLANG -fcbc "$HERE/l1_main_native.c" -o l1x > err 2>&1
if grep -q "cannot be 'cbc(native)'" err; then echo "PASS l1-native-main-error"; else echo "FAIL l1-native-main-error"; cat err; fail=1; fi
$CLANG -fcbc -O1 "$HERE/l1_shared.c" -o l1s
check l1-shared-globals 0 ./l1s
$CLANG -fcbc -O0 "$HERE/l1_shared.c" -o l1s0
check l1-shared-globals-O0 0 ./l1s0
$CLANG -fcbc "$HERE/l1_shared_tls.c" -o l1t > err 2>&1
if grep -q "CBC TLS is emulated" err; then echo "PASS l1-shared-tls-error"; else echo "FAIL l1-shared-tls-error"; cat err; fail=1; fi
# Native data whose initializer takes the address of a shared variable is shared too (agents/31 N2, since 5496bac7ccc1).
$CLANG -fcbc "$HERE/l1_shared_init.c" -o l1i
check l1-shared-init 0 ./l1i
# vtable used only by native code, slots are bytecode functions
$PREFIX/bin/clang++ -fcbc -fno-exceptions -fno-rtti -O1 "$HERE/l1_vtable.cpp" -o l1vt
check native-vtable-stubs 0 ./l1vt
$PREFIX/bin/clang++ -fcbc -fno-exceptions -fno-rtti -O2 "$HERE/l1_vtable.cpp" -o l1vt2
check native-vtable-stubs-o2 0 ./l1vt2
# constructor/destructor aliases referenced from native code
$PREFIX/bin/clang++ -fcbc -fno-exceptions -O1 "$HERE/l1_alias.cpp" -o l1al
check native-ctor-alias 0 ./l1al
$PREFIX/bin/clang++ -fcbc -fno-exceptions -O2 "$HERE/l1_alias.cpp" -o l1al2
check native-ctor-alias-o2 0 ./l1al2
# native constructors/destructors: the C1/D1 alias of a native body (agents/31 §5.7)
for O in -O0 -O1 -O2; do
  $PREFIX/bin/clang++ -fcbc -fno-exceptions -fno-rtti $O "$HERE/l1_alias_native.cpp" -o l1an$O
  check "native-ctor-dtor-body$O" 0 ./l1an$O
done
# exported alias of a native function: moves into the native module, dlsym finds and calls it
$PREFIX/bin/clang++ -fcbc -fno-exceptions -O1 -Wl,--export-dynamic "$HERE/l1_alias_exported.cpp" -o l1ae
check native-alias-exported 0 ./l1ae
check native-alias-exported-symbol 0 bash -c "$PREFIX/bin/llvm-nm -D --defined-only l1ae | grep -q ' T _ZN1SC1Ei\$'"
# --version-script (local: *): only the listed symbols are exported
$CLANG -fcbc -O1 -shared -fPIC -Wl,--version-script="$HERE/vs_lib.map" "$HERE/vs_lib.c" -o libvs.so
check version-script-links 0 test -f libvs.so
check version-script-exports-one 0 bash -c "$PREFIX/bin/llvm-nm -D --defined-only libvs.so | grep -q ' vs_exported\$' && ! $PREFIX/bin/llvm-nm -D --defined-only libvs.so | grep -q vs_hidden_by_script"
# --version-script: the CBC image exports what a native lld link exports (agents/24 §6)
"$HERE/vs_diff.sh" > vsd.out 2>&1; vsd=$?
if [[ $vsd -eq 0 ]]; then echo "PASS version-script-differential ($(grep -c '^PASS' vsd.out) scripts)"; else echo "FAIL version-script-differential"; cat vsd.out; fail=1; fi
# linker options (agents/24): the ELF facts equal a native link's, and every named option does its job
for sc in flags_diff flags; do
  "$HERE/$sc.sh" > $sc.out 2>&1; rc=$?
  if [[ $rc -eq 0 ]]; then echo "PASS $sc ($(grep -c '^PASS' $sc.out) checks)"; else echo "FAIL $sc"; cat $sc.out; fail=1; fi
done
$PREFIX/bin/clang++ -fcbc "$HERE/l1_eh.cpp" -o l1z > err 2>&1
if grep -q "cannot contain C++ exception handling" err; then echo "PASS l1-eh-error"; else echo "FAIL l1-eh-error"; cat err; fail=1; fi
# 8. Level 2: automatic fallback (agents/31)
for t in auto_cpuid auto_fp; do
  $CLANG -fcbc -O1 "$HERE/$t.c" -o $t
  check "l2-$t" 0 ./$t
  $CLANG -fcbc -O0 "$HERE/$t.c" -o ${t}0
  check "l2-$t-O0" 0 ./${t}0
done
if [[ "$(uname -m)" == x86_64 ]]; then
  $CLANG -fcbc -O1 "$HERE/auto_sse.c" -o auto_sse
  check l2-auto_sse 0 ./auto_sse
  $CLANG -fcbc -O0 "$HERE/auto_sse.c" -o auto_sse0
  check l2-auto_sse-O0 0 ./auto_sse0
fi
$CLANG -fcbc "$HERE/auto_bytecode_asm.c" -o x > err 2>&1
if grep -q "unsupported IR in .*inline assembly" err; then echo "PASS l2-bytecode-asm-error"; else echo "FAIL l2-bytecode-asm-error"; cat err; fail=1; fi
$CLANG -fcbc -fcbc-fallback=error "$HERE/auto_cpuid.c" -o x > err 2>&1
if grep -q "unsupported IR in .*inline assembly" err; then echo "PASS l2-fallback-error"; else echo "FAIL l2-fallback-error"; cat err; fail=1; fi
$CLANG -fcbc "$HERE/auto_main_asm.c" -o x > err 2>&1
if grep -q "unsupported IR in 'main': inline assembly" err; then echo "PASS l2-main-asm-error"; else echo "FAIL l2-main-asm-error"; cat err; fail=1; fi
if [[ "$(uname -m)" == x86_64 ]]; then
  $CLANG -fcbc -O1 "$HERE/auto_modasm.c" -o auto_modasm
  check l2-module-asm 0 ./auto_modasm
fi
$CLANG -fcbc -O1 "$HERE/auto_ifunc.c" -o auto_ifunc
check l2-ifunc 0 ./auto_ifunc
# 9. Mode consistency across files (agents/31 §5.5)
$CLANG -fcbc "$HERE/l1_mode_decl_a.c" "$HERE/l1_mode_decl_b.c" -o x > err 2>&1
if grep -q "'f' is declared native in .*l1_mode_decl_a.c but defined as bytecode" err; then echo "PASS l1-mode-mismatch-error"; else echo "FAIL l1-mode-mismatch-error"; cat err; fail=1; fi
$CLANG -fcbc "$HERE/l1_mode_decl_a.c" "$HERE/l1_mode_decl_b_native.c" -o l1md
check l1-mode-decl-agrees 0 ./l1md
# 10. A hidden CBC function that native code calls keeps its stub: internalization (agents/39 §10.4, the default) must not
# take it away, and --no-cbc-internalize must behave the same.
$CLANG -fno-cbc -fPIC -O1 -c "$HERE/hid_native.c" -o hid_native.o
$CLANG -fcbc -O1 -fvisibility=hidden "$HERE/hid_cbc.c" hid_native.o -o hid1
check hidden-called-from-native 0 ./hid1
$CLANG -fcbc -O1 -fvisibility=hidden "$HERE/hid_cbc.c" hid_native.o -Wl,--no-cbc-internalize -o hid2
check hidden-called-from-native-no-internalize 0 ./hid2
exit $fail
