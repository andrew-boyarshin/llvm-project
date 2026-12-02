#!/usr/bin/env bash
# Run the CBC examples, the standalone scenarios and (TORTURE=1) the GCC torture corpus on an Android arm64 device.
# Every program is built as a CBC shared library for aarch64-linux-android and called by a native driver (the test's
# `main` is renamed), because Android has no CBC executables (shared libraries only).
# Usage: PREFIX=<clang install> ENGINE_LIB_DIR=<dir with the Android libcbcengine.so> [ANDROID_SERIAL=<id>] [TORTURE=1] [CJ_ANDROID_RUNTIME=<dir with libcangjie-runtime.so>] ./run-android.sh
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PREFIX="${PREFIX:-$HERE/../build-install-release}"   # what ./build.sh release installs
NDK="${ANDROID_NDK_HOME:-$(ls -d "$HOME"/Android/Sdk/ndk/* | sort -V | tail -1)}"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64"
: "${ENGINE_LIB_DIR:?directory with the Android libcbcengine.so}"
ADB=(adb ${ANDROID_SERIAL:+-s "$ANDROID_SERIAL"})
REMOTE=/data/local/tmp/cbc-tests
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
export CANGJIE_HOME="$work/cjhome"
mkdir -p "$CANGJIE_HOME/tools/lib" "$CANGJIE_HOME/runtime/lib/linux_android_aarch64_cjnative" "$work/out"
cp "$ENGINE_LIB_DIR/libcbcengine.so" "$CANGJIE_HOME/runtime/lib/linux_android_aarch64_cjnative/"
LIBDIR="$CANGJIE_HOME/runtime/lib/linux_android_aarch64_cjnative"
CC_ANDROID="$TC/bin/aarch64-linux-android23-clang"
cbcc() { local drv=$1; shift; "$PREFIX/bin/$drv" --target=aarch64-linux-android23 --sysroot="$TC/sysroot" -fcbc "$@"; }
fail=0

"${ADB[@]}" shell "rm -rf $REMOTE; mkdir -p $REMOTE/t" >/dev/null
"$CC_ANDROID" "$HERE/android/driver.c" -o "$work/driver" -ldl -fPIE -pie
"$CC_ANDROID" "$HERE/standalone/main_native.c" -o "$work/native" -ldl -L"$LIBDIR" -lcbcengine -fPIE -pie
"$CC_ANDROID" "$HERE/standalone/main_remote.c" -o "$work/remote" -ldl -L"$LIBDIR" -lcbcengine -fPIE -pie
"${ADB[@]}" push "$work/driver" "$work/native" "$work/remote" "$ENGINE_LIB_DIR/libcbcengine.so" "$REMOTE/" >/dev/null 2>&1
run() { "${ADB[@]}" shell "cd $REMOTE && export LD_LIBRARY_PATH=. && $*"; }

echo "== standalone scenarios"
cbcc clang -fvisibility=default -shared -fPIC "$HERE/standalone/lib_a.c" -o "$work/liba.so" \
 && cbcc clang -fvisibility=default -shared -fPIC "$HERE/standalone/lib_a.c" -Wl,--cbc-host-only -Wl,--cbc-emit="$work/a.cbc" -o "$work/libhost.so" \
 && "${ADB[@]}" push "$work/liba.so" "$work/libhost.so" "$work/a.cbc" "$REMOTE/" >/dev/null 2>&1
printf 'embedded library: '; run ./native ./liba.so | tail -1 | grep -q '^OK$' && echo ok || { echo FAIL; fail=1; }
printf 'remote CBC: ';       run ./remote ./libhost.so ./a.cbc | tail -1 | grep -q '^OK$' && echo ok || { echo FAIL; fail=1; }

if [[ -n "${CJ_ANDROID_RUNTIME:-}" && -f "$CJ_ANDROID_RUNTIME/libcangjie-runtime.so" ]]; then
  # a process that hosts the Cangjie runtime and runs CBC from an OS thread and from a cjthread
  "$CC_ANDROID" -O1 -I"$HERE/../llvm/tools/cbc-ld/crt" "$HERE/standalone/main_mixed.c" -o "$work/mixed" -L"$CJ_ANDROID_RUNTIME" -lcangjie-runtime \
      -L"$LIBDIR" -lcbcengine -ldl -fPIE -pie \
    && "${ADB[@]}" push "$work/mixed" "$CJ_ANDROID_RUNTIME/libcangjie-runtime.so" "$CJ_ANDROID_RUNTIME/libboundscheck.so" \
         "$TC/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$REMOTE/" >/dev/null 2>&1
  printf 'CBC with the Cangjie runtime in the process: '; run ./mixed ./liba.so 2>&1 | tail -1 | grep -q '^OK$' && echo ok || { echo FAIL; fail=1; }
fi

echo "== native inputs (agents/30): assembly, native object, native archive"
NAT="$HERE/native"
cbcc clang -c "$NAT/asm_add.S" -o "$work/asm_add.o" \
 && "$TC/bin/aarch64-linux-android23-clang" -fPIC -O1 -c "$NAT/vendor.c" -o "$work/vendor.o" \
 && cbcc clang -fvisibility=default -shared -fPIC -Dmain=cbc_test_main "$NAT/main.c" "$work/asm_add.o" -o "$work/out/nat_asm.so" \
 && cbcc clang -fvisibility=default -shared -fPIC -Dmain=cbc_test_main "$NAT/main2.c" "$work/vendor.o" -o "$work/out/nat_obj.so" \
 && cbcc clang -c "$NAT/hidden_table.S" -o "$work/hidden_table.o" \
 && cbcc clang -fvisibility=default -shared -fPIC -Dmain=cbc_test_main "$NAT/hidden_table.c" "$work/hidden_table.o" -o "$work/out/nat_hidden.so" \
 && "${ADB[@]}" push "$work/out/nat_asm.so" "$work/out/nat_obj.so" "$work/out/nat_hidden.so" "$REMOTE/t/" >/dev/null 2>&1 \
 || { echo "native inputs: BUILD FAIL"; fail=1; }
cbcc clang -fvisibility=default -shared -fPIC -Dmain=cbc_test_main "$NAT/l1_native.c" -o "$work/out/nat_l1.so" 2>/dev/null \
 && cbcc clang -fvisibility=default -shared -fPIC -Dmain=cbc_test_main "$NAT/l1_shared.c" -o "$work/out/nat_l2.so" 2>/dev/null \
 && cbcc clang -fvisibility=default -shared -fPIC -Dmain=cbc_test_main "$NAT/auto_cpuid.c" -o "$work/out/nat_l3.so" 2>/dev/null \
 && cbcc clang -fvisibility=default -shared -fPIC -Dmain=cbc_test_main "$NAT/auto_fp.c" -o "$work/out/nat_l4.so" 2>/dev/null \
 && cbcc clang -fvisibility=default -shared -fPIC -Dmain=cbc_test_main "$NAT/auto_neon.c" -o "$work/out/nat_l5.so" 2>/dev/null \
 && "${ADB[@]}" push "$work/out/nat_l1.so" "$work/out/nat_l2.so" "$work/out/nat_l3.so" "$work/out/nat_l4.so" "$work/out/nat_l5.so" "$REMOTE/t/" >/dev/null 2>&1 \
 || { echo "native functions: BUILD FAIL"; fail=1; }
for b in nat_asm nat_obj nat_hidden nat_l1 nat_l2 nat_l3 nat_l4 nat_l5; do
  rc=$(run "./driver t/$b.so >/dev/null 2>&1; echo \$?" | tail -1 | tr -d '\r')
  [[ $rc == 0 ]] && echo "$b: ok" || { echo "$b: rc=$rc"; fail=1; }
done

echo "== linker options (agents/37): the NDK's link line, and the facts of the product"
cat > "$work/ndk_lib.c" <<'EOT'
int ndk_pub(int x) { return x + 1; }
EOT
if cbcc clang -O1 -fvisibility=default -shared -fPIC "$work/ndk_lib.c" -Wl,--build-id=sha1 -Wl,--no-rosegment -Wl,-z,noexecstack -Wl,-z,relro -Wl,-z,now \
     -Wl,--no-undefined -Wl,--fatal-warnings -Wl,--hash-style=gnu -Wl,-soname,libndk_t.so.3 -Wl,--gc-sections -o "$work/out/ndk_lib.so" 2>"$work/ndk.err" \
   && "$PREFIX/bin/llvm-readelf" -d "$work/out/ndk_lib.so" | grep -q 'libndk_t.so.3' \
   && "$PREFIX/bin/llvm-readelf" -d "$work/out/ndk_lib.so" | grep -qi 'BIND_NOW\|FLAGS.*NOW' \
   && "$PREFIX/bin/llvm-readelf" -n "$work/out/ndk_lib.so" | grep -q 'Build ID'; then echo "ndk link line: ok"; else echo "ndk link line: FAIL"; cat "$work/ndk.err"; fail=1; fi

echo "== examples (puts, stdio-file, iostream write to /tmp, which Android lacks: expected rc=1)"
for f in "$HERE"/c/*.c "$HERE"/cxx/*.cpp; do
  n=$(basename "$f"); b=${n%.*}; drv=clang; std=; [[ $f == *.cpp ]] && { drv=clang++; std=-std=c++20; }
  if ! cbcc $drv $std -fvisibility=default -shared -fPIC -Dmain=cbc_test_main "$f" -o "$work/out/$b.so" 2>"$work/out/$b.err"; then echo "$n: COMPILE FAIL"; fail=1; continue; fi
  "${ADB[@]}" push "$work/out/$b.so" "$REMOTE/t/" >/dev/null 2>&1
  rc=$(run "timeout 60 ./driver t/$b.so >/dev/null 2>&1; echo \$?" | tail -1 | tr -d '\r')
  case "$n:$rc" in puts.c:1|stdio-file.c:1|iostream.cpp:1) ;; *:0) ;; *) echo "$n: rc=$rc"; fail=1;; esac
done

if [[ "${TORTURE:-0}" == 1 ]]; then
  echo "== GCC torture corpus (-O1), compared with android/torture-expected-failures.txt"
  mkdir -p "$work/tort"
  export -f cbcc 2>/dev/null; export PREFIX TC WORK="$work/tort"
  find "$HERE/gcc-c-torture" -name '*.c' | xargs -P "$(nproc)" -I{} bash -c '
    f={}; b=$(basename ${f%.c}); d=$(basename $(dirname $f))
    "$PREFIX/bin/clang" --target=aarch64-linux-android23 --sysroot="$TC/sysroot" -fcbc -fvisibility=default -shared -fPIC -O1 -w \
      -Wno-implicit-int -Wno-int-conversion -Wno-implicit-function-declaration -Wno-error=incompatible-pointer-types \
      -Dmain=cbc_test_main $f -o "$WORK/$d-$b.so" >/dev/null 2>&1 || true' 2>/dev/null
  "${ADB[@]}" shell "rm -rf $REMOTE/tt; mkdir -p $REMOTE/tt" >/dev/null
  "${ADB[@]}" push --sync "$work/tort/." "$REMOTE/tt/" >/dev/null 2>&1
  run 'for f in tt/*.so; do timeout 20 ./driver $f >/dev/null 2>&1; echo "$f $?"; done' | tr -d '\r' \
    | awk '$2!=0{sub("tt/","",$1); sub(".so","",$1); print $1}' | sort > "$work/actual.txt"
  grep -v '^#' "$HERE/android/torture-expected-failures.txt" | awk '{print $1}' | sort > "$work/expected.txt"
  if diff -u "$work/expected.txt" "$work/actual.txt"; then echo "torture: only the expected failures"; else echo "torture: DIFFERENT from the expected failures"; fail=1; fi
fi
exit $fail
