#!/usr/bin/env bash
# ABI parity on an Android arm64 device (adb): CBC built for aarch64-linux-android, the native side built by the NDK.
# Usage: PREFIX=<clang install> ANDROID_SERIAL=<device> ENGINE_LIB_DIR=<dir with the Android libcbcengine.so> ./run-android.sh
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PREFIX="${PREFIX:-$HERE/../../build-install}"
NDK="${ANDROID_NDK_HOME:-$(ls -d "$HOME"/Android/Sdk/ndk/* | sort -V | tail -1)}"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64"
: "${ENGINE_LIB_DIR:?directory with the Android libcbcengine.so}"
ADB=(adb ${ANDROID_SERIAL:+-s "$ANDROID_SERIAL"})
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
export CANGJIE_HOME="$work/cjhome"; mkdir -p "$CANGJIE_HOME/tools/lib" "$CANGJIE_HOME/runtime/lib/linux_android_aarch64_cjnative"
cp "$ENGINE_LIB_DIR/libcbcengine.so" "$CANGJIE_HOME/runtime/lib/linux_android_aarch64_cjnative/"
"${ADB[@]}" shell mkdir -p /data/local/tmp/parity
for O in -O0 -O2; do
  printf 'abi parity (arm64 device) %s: ' "$O"
  "$PREFIX/bin/clang" --target=aarch64-linux-android23 --sysroot="$TC/sysroot" -fcbc $O -fvisibility=default -shared -fPIC \
      -I"$HERE" "$HERE/cbc_lib.c" -o "$work/libc_side.so" 2>"$work/err" \
    && "$TC/bin/aarch64-linux-android23-clang" $O -I"$HERE" "$HERE/parity_main.c" -o "$work/parity" -L"$work" -lc_side \
         -L"$CANGJIE_HOME/runtime/lib/linux_android_aarch64_cjnative" -lcbcengine -ldl 2>>"$work/err" \
    && "${ADB[@]}" push "$work/libc_side.so" "$work/parity" "$ENGINE_LIB_DIR/libcbcengine.so" /data/local/tmp/parity/ >/dev/null 2>&1 \
    && out="$("${ADB[@]}" shell "cd /data/local/tmp/parity && LD_LIBRARY_PATH=. ./parity; echo rc=\$?")" \
    && grep -q '^OK' <<<"$out" && { echo ok; continue; }
  echo FAIL; cat "$work/err"; echo "$out"; exit 1
done
