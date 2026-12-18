#!/usr/bin/env bash
# Build the CJMP engine (libkeels_android.so) as a CBC image with the C++ CBC toolchain, build the CBC interpreter
# (libcbcengine.so) and install both into a CJMP SDK. See agents/38-building-cjmp-engine-with-cbc.md.
#
# usage: build-keels-cbc.sh [stage ...]      (default: all stages in order)
# stages: check patches native compdb compile helpers engine link install
#
# Configuration (environment; the defaults are the layout of the machine this was written on):
#   CBC_PREFIX      CBC toolchain install                     $LLVM/build-install-release
#   CJMP_ENGINE     CJMP-Engine checkout (GN build tree)      ~/dev/CJMP-Engine
#   CBC_ENGINE      cbc-engine checkout                       ~/dev/cbc-engine
#   CJMP_SDK_HOME   CJMP SDK to install into                  ~/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release
#   ANDROID_NDK_HOME  NDK                                     newest in ~/Android/Sdk/ndk
#   KEELS_WORK      work directory (objects, logs, image)     ~/work/keels
#   JOBS            parallel compile jobs                     nproc
#   API             Android API level of the CBC objects      26
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
LLVM="$(cd "$HERE/../.." && pwd)"
export CBC_PREFIX="${CBC_PREFIX:-$LLVM/build-install-release}"
CJMP_ENGINE="${CJMP_ENGINE:-$HOME/dev/CJMP-Engine}"
CBC_ENGINE="${CBC_ENGINE:-$HOME/dev/cbc-engine}"
export CJMP_SDK_HOME="${CJMP_SDK_HOME:-$HOME/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release}"
export ANDROID_NDK_HOME="${ANDROID_NDK_HOME:-$(ls -d "$HOME"/Android/Sdk/ndk/* | sort -V | tail -1)}"
export KEELS_WORK="${KEELS_WORK:-$HOME/work/keels}"
JOBS="${JOBS:-$(nproc)}"
export API="${API:-26}"
TC="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64"
OUT="$CJMP_ENGINE/out/keels"
SDK_ENGINE_DIR="$CJMP_SDK_HOME/ui-engine/android/arm64-v8a"
W="$KEELS_WORK/cbc"
MAP="$CJMP_ENGINE/foundation/arkui/ace_engine/adapter/android/build/libkeels_android.map"
mkdir -p "$KEELS_WORK" "$W/obj"

say() { printf '\n== %s\n' "$*"; }
die() { echo "build-keels-cbc.sh: $*" >&2; exit 1; }

stage_check() {
  say "check"
  for f in "$CBC_PREFIX/bin/clang" "$CBC_PREFIX/bin/clang++" "$CBC_PREFIX/bin/ld.lld" "$CBC_PREFIX/bin/llvm-ar" \
           "$CBC_PREFIX/lib/cbc.aarch64-unknown-linux-android/crt-cbc.bc"; do
    [[ -e "$f" ]] || die "missing $f: build the toolchain first ( cd $LLVM && ./build.sh release x86_64 && ./build.sh release aarch64 )"
  done
  [[ -d "$TC/sysroot" ]] || die "no NDK at $ANDROID_NDK_HOME"
  [[ -d "$CJMP_ENGINE/foundation" ]] || die "no CJMP-Engine checkout at $CJMP_ENGINE"
  [[ -f "$CBC_ENGINE/build.py" ]] || die "no cbc-engine checkout at $CBC_ENGINE"
  [[ -d "$SDK_ENGINE_DIR" ]] || die "no SDK engine directory $SDK_ENGINE_DIR"
  command -v python3 ninja >/dev/null || die "python3 and ninja are needed"
  # The backend bug of agents/35 T16 makes every layout size 0: refuse a toolchain that still has it.
  local t; t="$(mktemp -d)"
  printf 'void f(double a, float *o){ *o = (float)a; }\n' > "$t/t.c"
  "$CBC_PREFIX/bin/clang" --target=aarch64-linux-android$API --sysroot="$TC/sysroot" -fcbc -O1 -S -emit-llvm "$t/t.c" -o "$t/t.ll"
  if "$CBC_PREFIX/bin/llc" -march=cbc "$t/t.ll" -o - 2>/dev/null | grep -B1 'st.raw.mem.f32' | grep -q 'cvt.ff'; then :; else
    die "the toolchain stores a double as a float without converting it (agents/35 T16): rebuild it from commit 482224a2fb93 or later"
  fi
  rm -rf "$t"
  echo "toolchain: $("$CBC_PREFIX/bin/clang" --version | head -1)"; echo "NDK: $ANDROID_NDK_HOME"
}

stage_patches() {
  say "patches (agents/35 E1-E3)"
  cd "$CJMP_ENGINE"
  for p in "$HERE"/patches/*.patch; do
    if git apply --check "$p" 2>/dev/null; then git apply "$p"; echo "applied $(basename "$p")"
    elif git apply --check -R "$p" 2>/dev/null; then echo "already applied: $(basename "$p")"
    else die "$(basename "$p") neither applies nor is applied: the engine checkout differs from the base of the patches"; fi
  done
}

stage_native() {
  say "native GN build of the engine (gives the compilation database and the link set)"
  [[ -f "$CJMP_ENGINE/build_android_arm64.sh" ]] || cp "$HERE/native-build/build_android_arm64.sh" "$CJMP_ENGINE/"
  ( cd "$CJMP_ENGINE" && ANDROID_NDK_ROOT="$ANDROID_NDK_HOME" ./build_android_arm64.sh ) 2>&1 | tee "$KEELS_WORK/native-build.log" | tail -5
  [[ -f "$OUT/aosp_clang_arm64_release/arkui/keels/libkeels_android.so" ]] || die "the native build did not produce libkeels_android.so (see $KEELS_WORK/native-build.log)"
}

stage_compdb() {
  say "compilation database and link set"
  ( cd "$OUT" && ninja -t compdb > "$KEELS_WORK/keels_compdb.json" )
  python3 "$HERE/make_linkset.py" "$OUT" "$KEELS_WORK/keels_compdb.json" "$CBC_PREFIX/bin/llvm-ar" > "$KEELS_WORK/linkset.json"
}

stage_compile() {
  say "compile every Android arm64 TU with clang -fcbc ($JOBS jobs)"
  python3 "$HERE/compile.py" "$JOBS" 2>&1 | tee "$KEELS_WORK/compile.log" | tail -3
  python3 - "$W/res.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1])); bad = [x for x in r if x['rc'] != 0]
print(f"{len(r) - len(bad)} of {len(r)} compiled")
for x in bad[:20]: print('FAILED', x['file'], x['err'][:200].replace('\n', ' '))
sys.exit(1 if bad else 0)
PY
}

stage_helpers() {
  say "helper objects (E8, E9) and the empty libpthread.a (X8)"
  "$TC/bin/aarch64-linux-android$API-clang" -fPIC -c "$HERE/native_data.c" -o "$W/obj/native_data.o"
  "$CBC_PREFIX/bin/clang" --target=aarch64-linux-android$API --sysroot="$TC/sysroot" -fcbc -c "$HERE/dead_stubs.c" -o "$W/obj/dead_stubs.o"
  mkdir -p "$KEELS_WORK/stublibs" && rm -f "$KEELS_WORK/stublibs/libpthread.a" && "$CBC_PREFIX/bin/llvm-ar" rcs "$KEELS_WORK/stublibs/libpthread.a"
}

stage_engine() {
  say "cbc-engine for Android arm64 (release)"
  ( cd "$CBC_ENGINE" && python3 build.py build --target-os android --target-arch aarch64 --build-type release -j "$JOBS" ) 2>&1 | tail -3
  [[ -f "$CBC_ENGINE/output/android_aarch64/libcbcengine.so" ]] || die "libcbcengine.so was not built"
  # the CBC link needs the interpreter library on its library path (-lcbcengine) inside a Cangjie-style tree
  local d="$KEELS_WORK/cjhome/runtime/lib/linux_android_aarch64_cjnative"
  mkdir -p "$d" "$KEELS_WORK/cjhome/tools/lib"
  cp "$CBC_ENGINE/output/android_aarch64/libcbcengine.so" "$d/"
}

stage_link() {
  say "link the CBC image (about 5 minutes, 5 GB of memory)"
  export CANGJIE_HOME="$KEELS_WORK/cjhome" KEELS_LINKSET="$KEELS_WORK/linkset.json"
  [[ -f "$KEELS_LINKSET" ]] || KEELS_LINKSET="$HERE/linkset.json"
  bash "$HERE/link.sh" -L"$KEELS_WORK/stublibs" -Wl,--version-script="$MAP" -fcbc-mode-list="$HERE/variadic-exports.modelist" -Wl,--gc-sections \
    -Wl,--cbc-short-names -Wl,--icf=all -Wl,--pack-dyn-relocs=android   # agents/03 phase A, agents/24 level 1; android packing as the original library (no RELR)
  [[ -f "$W/libkeels_cbc.so" ]] || { tail -20 "$W/link.log"; die "link failed (see $W/link.log)"; }
  ls -l "$W/libkeels_cbc.so"
}

stage_install() {
  say "install into $SDK_ENGINE_DIR"
  local orig="$CJMP_SDK_HOME/ui-engine/android.original"
  if [[ ! -d "$orig" ]]; then cp -a "$CJMP_SDK_HOME/ui-engine/android" "$orig"; echo "backed up the SDK's engine to $orig"; fi
  cp "$W/libkeels_cbc.so" "$SDK_ENGINE_DIR/libkeels_android.so"
  cp "$CBC_ENGINE/output/android_aarch64/libcbcengine.so" "$SDK_ENGINE_DIR/libcbcengine.so"
  # The SDK's original engine is stripped. Leave the copies in $KEELS_WORK unstripped.
  "$CBC_PREFIX/bin/llvm-strip" --strip-all \
    "$SDK_ENGINE_DIR/libkeels_android.so" "$SDK_ENGINE_DIR/libcbcengine.so"
  ls -l "$SDK_ENGINE_DIR/libkeels_android.so" "$SDK_ENGINE_DIR/libcbcengine.so"
  echo "next: in the app directory run  CJMP_SDK_HOME=$CJMP_SDK_HOME \$CJMP_SDK_HOME/cjmp-tools/bin/keels run -d <device> --force-install"
}

stages=("$@"); [[ ${#stages[@]} -gt 0 ]] || stages=(check patches native compdb compile helpers engine link install)
for s in "${stages[@]}"; do
  declare -F "stage_$s" >/dev/null || die "unknown stage '$s' (check patches native compdb compile helpers engine link install)"
  "stage_$s"
done
say "done"
