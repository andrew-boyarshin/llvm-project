#!/usr/bin/env bash
# Lists the native symbols that the CBC runtimes (libc++, libc++abi, compiler-rt builtins) reference but that
# bionic does not export at the given API level (default 23). Expected output: nothing but compiler intrinsics.
# Usage: PREFIX=<clang install> [API=23] ./check-bionic-symbols.sh
set -euo pipefail
export LC_ALL=C
PREFIX="${PREFIX:?clang install prefix}"; API="${API:-23}"
NDK="${ANDROID_NDK_HOME:-$(ls -d "$HOME"/Android/Sdk/ndk/* | sort -V | tail -1)}"
STUBS="$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/$API"
NM="$PREFIX/bin/llvm-nm"; DIR="$PREFIX/lib/cbc.aarch64-unknown-linux-android"; RT="$PREFIX/lib/clang/24/lib/cbc.aarch64-unknown-linux-android"
t="$(mktemp -d)"; trap 'rm -rf "$t"' EXIT
for l in libc libm libdl; do "$NM" -D --defined-only "$STUBS/$l.so" | awk '{print $NF}' | sed 's/@.*//'; done | sort -u > "$t/bionic"
for a in "$DIR/libc++.a" "$DIR/libc++abi.a" "$RT/libclang_rt.builtins.a"; do "$NM" -u "$a" 2>/dev/null; done | awk '$1=="U"{print $2}' | sort -u > "$t/undef"
"$NM" --defined-only "$DIR/libc++.a" "$DIR/libc++abi.a" "$RT/libclang_rt.builtins.a" "$DIR/crt-cbc.bc" 2>/dev/null | awk 'NF==3{print $3}' | sort -u > "$t/def"
comm -23 "$t/undef" "$t/def" | comm -23 - "$t/bionic"
