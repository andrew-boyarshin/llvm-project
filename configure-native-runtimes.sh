#!/usr/bin/env bash
# Configure the NATIVE Android AArch64 runtimes (compiler-rt builtins, libunwind, libc++abi, libc++) with the
# installed clang, so that a native build of an Android product (for instance the CJMP engine) uses exactly the
# compiler and the library sources of this tree, the same ones the CBC runtimes are built from.
#
# Usage: ./configure-native-runtimes.sh <prefix> <build-dir>
# Environment: CBC_SYSROOT (NDK sysroot, set by build.sh), CBC_ANDROID_API (default 23),
#              NATIVE_RUNTIMES_BUILD_TYPE (default Release; MinSizeRel gives smaller archives).
#
# Install layout (LLVM per-target runtime dirs; "cbc." directories of the CBC runtimes are separate):
#   <prefix>/lib/aarch64-unknown-linux-android<API>/libc++.a, libc++abi.a, libunwind.a
#   <prefix>/lib/clang/<ver>/lib/... libclang_rt.builtins.a (the name clang looks for)
#   <prefix>/include/aarch64-unknown-linux-android<API>/c++/v1/__config_site
#   <prefix>/include/c++/v1/...   generic headers, shared with the CBC runtimes (same options, see below)
# The inline namespace is __ndk1, as in the NDK's libc++, so objects and symbols are interchangeable with it.
set -euo pipefail

if [[ $# -ne 2 || -z "${1:-}" || -z "${2:-}" ]]; then
  echo "usage: ./configure-native-runtimes.sh <prefix> <build-dir>" >&2
  exit 1
fi
ROOT="$(cd "$(dirname "$0")" && pwd)"
PREFIX="$1"
NATIVE_BUILD="$2"
BUILD_TYPE="${NATIVE_RUNTIMES_BUILD_TYPE:-Release}"
if [[ -z "${CBC_SYSROOT:-}" || ! -d "$CBC_SYSROOT/usr/include" ]]; then
  echo "configure-native-runtimes.sh: needs CBC_SYSROOT (NDK sysroot); run via ./build.sh <mode> aarch64" >&2
  exit 1
fi
TARGET="aarch64-linux-android${CBC_ANDROID_API:-23}"
DIR_TRIPLE=aarch64-unknown-linux-android

CLANG="$PREFIX/bin/clang"
CLANGXX="$PREFIX/bin/clang++"
for tool in "$CLANG" "$CLANGXX" "$PREFIX/bin/llvm-ar" "$PREFIX/bin/llvm-ranlib" "$PREFIX/bin/llvm-nm"; do
  [[ -x "$tool" ]] || { echo "configure-native-runtimes.sh: missing installed tool $tool; run ./build.sh first" >&2; exit 1; }
done

RES_DIR="$("$CLANG" -print-resource-dir)"

# Plain native code: no -fcbc. -g0 keeps the archives small.
FLAGS="-g0"

cmake -G Ninja -S "$ROOT/runtimes" -B "$NATIVE_BUILD" \
  -DCMAKE_SYSROOT="$CBC_SYSROOT" \
  -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
  -DCMAKE_INSTALL_PREFIX="$PREFIX" \
  -DCMAKE_C_COMPILER="$CLANG" \
  -DCMAKE_CXX_COMPILER="$CLANGXX" \
  -DCMAKE_ASM_COMPILER="$CLANG" \
  -DCMAKE_C_COMPILER_TARGET="$TARGET" \
  -DCMAKE_CXX_COMPILER_TARGET="$TARGET" \
  -DCMAKE_ASM_COMPILER_TARGET="$TARGET" \
  -DCMAKE_C_FLAGS="$FLAGS" \
  -DCMAKE_CXX_FLAGS="$FLAGS" \
  -DCMAKE_AR="$PREFIX/bin/llvm-ar" \
  -DCMAKE_RANLIB="$PREFIX/bin/llvm-ranlib" \
  -DCMAKE_NM="$PREFIX/bin/llvm-nm" \
  -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
  -DLLVM_ENABLE_RUNTIMES="compiler-rt;libunwind;libcxxabi;libcxx" \
  -DLLVM_DEFAULT_TARGET_TRIPLE="$TARGET" \
  -DLLVM_ENABLE_PER_TARGET_RUNTIME_DIR=ON \
  -DCOMPILER_RT_DEFAULT_TARGET_ONLY=ON \
  -DCOMPILER_RT_BUILD_BUILTINS=ON \
  -DCOMPILER_RT_BUILD_SANITIZERS=OFF \
  -DCOMPILER_RT_BUILD_XRAY=OFF \
  -DCOMPILER_RT_BUILD_LIBFUZZER=OFF \
  -DCOMPILER_RT_BUILD_PROFILE=OFF \
  -DCOMPILER_RT_BUILD_CTX_PROFILE=OFF \
  -DCOMPILER_RT_BUILD_MEMPROF=OFF \
  -DCOMPILER_RT_BUILD_ORC=OFF \
  -DCOMPILER_RT_BUILD_GWP_ASAN=OFF \
  -DCOMPILER_RT_BUILD_CRT=OFF \
  -DCOMPILER_RT_INSTALL_LIBRARY_DIR="$RES_DIR/lib" \
  -DLIBUNWIND_HAS_PTHREAD_LIB=OFF \
  -DLIBUNWIND_HAS_DL_LIB=OFF \
  -DLIBCXXABI_HAS_PTHREAD_LIB=OFF \
  -DLIBCXX_HAS_PTHREAD_LIB=OFF \
  -DLIBCXX_HAS_RT_LIB=OFF \
  -DLIBUNWIND_ENABLE_SHARED=OFF \
  -DLIBUNWIND_ENABLE_STATIC=ON \
  -DLIBUNWIND_USE_COMPILER_RT=ON \
  -DLIBUNWIND_HIDE_SYMBOLS=ON \
  -DLIBCXXABI_USE_LLVM_UNWINDER=ON \
  -DLIBCXXABI_USE_COMPILER_RT=ON \
  -DLIBCXXABI_ENABLE_SHARED=OFF \
  -DLIBCXXABI_ENABLE_STATIC=ON \
  -DLIBCXXABI_ENABLE_EXCEPTIONS=ON \
  -DLIBCXXABI_ENABLE_THREADS=ON \
  -DLIBCXX_CXX_ABI=libcxxabi \
  -DLIBCXX_ENABLE_SHARED=OFF \
  -DLIBCXX_ENABLE_STATIC=ON \
  -DLIBCXX_ENABLE_EXCEPTIONS=ON \
  -DLIBCXX_ENABLE_RTTI=ON \
  -DLIBCXX_ENABLE_THREADS=ON \
  -DLIBCXX_ENABLE_FILESYSTEM=ON \
  -DLIBCXX_ENABLE_LOCALIZATION=ON \
  -DLIBCXX_ENABLE_UNICODE=ON \
  -DLIBCXX_ENABLE_WIDE_CHARACTERS=ON \
  -DLIBCXX_ENABLE_RANDOM_DEVICE=ON \
  -DLIBCXX_ENABLE_TIME_ZONE_DATABASE=ON \
  -DLIBCXX_ENABLE_VENDOR_AVAILABILITY_ANNOTATIONS=OFF \
  -DLIBCXX_ENABLE_ABI_LINKER_SCRIPT=OFF \
  -DLIBCXX_USE_COMPILER_RT=ON \
  -DLIBCXX_ABI_NAMESPACE=__ndk1 \
  -DLIBCXX_HARDENING_MODE=none \
  -DLIBCXX_ASSERTION_SEMANTIC=hardening_dependent \
  -DLIBCXX_ASSERTION_HANDLER_FILE=vendor/llvm/default_assertion_handler.in
# The three LIBCXX_* assertion options are pinned to the CBC runtimes' values (libc++'s defaults) so the shared
# generic header include/c++/v1/__assertion_handler is byte-identical whichever build installs it last;
# build.sh verifies it.

echo "configured $NATIVE_BUILD (native $TARGET runtimes, build type $BUILD_TYPE)"
