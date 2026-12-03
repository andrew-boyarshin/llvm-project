#!/bin/bash
# Build CJMP-Engine (keels) for Android AArch64 using the latest NDK found in
# the Android SDK.
#
# Usage: ./build_android_arm64.sh [extra args forwarded to build.sh]
# Env overrides:
#   ANDROID_HOME      Android SDK root   (default: /home/user/Android/Sdk)
#   ANDROID_NDK_ROOT  explicit NDK dir   (default: latest in $ANDROID_HOME/ndk)
#   ANDROID_API / ANDROID_BUILD_TOOLS  Java SDK platform + build-tools (34 / 34.0.0)
#   USE_CUSTOM_LLVM=1 compile with clang/LLD from the custom LLVM install below
#   LLVM_ROOT         LLVM install to use (implies USE_CUSTOM_LLVM=1; default:
#                     /home/user/dev/llvm-project-upstream/build-install-release)
# Without these, the repo's prebuilt clang 17.0.2 (prebuilts/clang/ohos) is used.
# The NDK still provides the sysroot, libc++ and compiler-rt builtins/libunwind.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${SCRIPT_DIR}"

export ANDROID_HOME="${ANDROID_HOME:-/home/user/Android/Sdk}"
export ANDROID_SDK_ROOT="${ANDROID_HOME}"

# ---- Locate the latest NDK -------------------------------------------------
if [[ -z "${ANDROID_NDK_ROOT:-}" ]]; then
  latest=$(find "${ANDROID_HOME}/ndk" -mindepth 1 -maxdepth 1 -type d \
             -regex '.*/[0-9]+\.[0-9]+\.[0-9]+' -printf '%f\n' | sort -V | tail -n1)
  if [[ -z "${latest}" ]]; then
    echo "No NDK found in ${ANDROID_HOME}/ndk" >&2
    exit 1
  fi
  ANDROID_NDK_ROOT="${ANDROID_HOME}/ndk/${latest}"
fi
export ANDROID_NDK_ROOT

NDK_REV=$(sed -n 's/^Pkg.Revision *= *//p' "${ANDROID_NDK_ROOT}/source.properties")
NDK_MAJOR=${NDK_REV%%.*}
NDK_MINOR=$(echo "${NDK_REV}" | cut -d. -f2)
# NDK r28 = 28.0.x, r28b = 28.1.x, r28c = 28.2.x ...
NDK_VERSION="r${NDK_MAJOR}"
if [[ "${NDK_MINOR}" -gt 0 ]]; then
  NDK_VERSION+=$(printf "\\x$(printf '%x' $((96 + NDK_MINOR + 1)))")
fi
echo "Using NDK ${ANDROID_NDK_ROOT} (${NDK_VERSION}, major ${NDK_MAJOR})"

# Java SDK platform / build-tools the engine compiles against (the defaults,
# API 26/27 + old build-tools, are not installed). Override via env if needed.
ANDROID_API="${ANDROID_API:-34}"
ANDROID_BUILD_TOOLS="${ANDROID_BUILD_TOOLS:-34.0.0}"

# ---- Host tools / environment ---------------------------------------------
export JAVA_HOME="${JAVA_HOME:-/home/user/.jdks/corretto-17.0.18}"
export PATH="${JAVA_HOME}/bin:${PATH}"

# Cangjie SDK (needed by the CJ-UI frontend), if present.
CJ_ENV="${CJ_ENV:-/home/user/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release/cjmp-tools/third_party/cangjie-android/envsetup.sh}"
# shellcheck disable=SC1090
[[ -f "${CJ_ENV}" ]] && source "${CJ_ENV}"

# ---- Prebuilts: use system tools instead of repo.huaweicloud.com -----------
# The official prebuilts_download.sh needs repo.huaweicloud.com (403 here), so
# provide the layout build.sh expects using system tools. Prebuilts that are
# not on that mirror (clang 14/17 from GitHub, androidx jars from Google Maven)
# are expected to be in prebuilts/ already.
PB="${SCRIPT_DIR}/prebuilts"
link() { mkdir -p "$(dirname "$2")"; ln -sfn "$(command -v "$1")" "$2"; }
link python3 "${PB}/python/linux-x86/current/bin/python3"
# GN must be the April-2024 revision (upstream GN rejects unused assignments in
# this tree). prebuilts/build-tools/linux-x86/bin/gn is built from
# https://gitee.com/openharmony/third_party_gn (OpenHarmony-5.0.0-Release); no fallback to system gn.
[[ -x "${PB}/build-tools/linux-x86/bin/gn" ]] || { echo "ERROR: missing old GN in prebuilts" >&2; exit 1; }
link ninja   "${PB}/build-tools/linux-x86/bin/ninja"
NODE_DIR="${PB}/build-tools/common/nodejs/node-v14.21.1-linux-x64"
link node "${NODE_DIR}/bin/node"
link npm  "${NODE_DIR}/bin/npm"
ln -sfn "node-v14.21.1-linux-x64" "${PB}/build-tools/common/nodejs/current"
# build.sh downloads ohpm (HarmonyOS package manager) if missing; stub it.
OHPM="${PB}/build-tools/common/oh-command-line-tools/ohpm/bin/ohpm"
if [[ ! -x "${OHPM}" ]]; then
  mkdir -p "$(dirname "${OHPM}")"
  printf '#!/bin/sh\necho "ohpm stub (not needed for Android build)"\n' > "${OHPM}"
  chmod +x "${OHPM}"
fi
# build.sh runs `npm config set registry/strict-ssl` globally; keep it away
# from the user's ~/.npmrc.
export NPM_CONFIG_USERCONFIG="${SCRIPT_DIR}/.npmrc.build"
for f in activity-1.5.1/classes.jar core-1.8.0/classes.jar fragment-1.5.5/classes.jar \
         lifecycle_viewmodel-2.5.1/classes.jar savedstate-1.2.0/classes.jar \
         lifecycle_common-2.5.1/lifecycle_common.jar; do
  [[ -f "${PB}/androidx/${f}" ]] || { echo "ERROR: missing prebuilts/androidx/${f}" >&2; exit 1; }
done

# Python 3.13+ removed the `pipes` module that the build scripts import.
SHIM_DIR="${SCRIPT_DIR}/.pyshims"
mkdir -p "${SHIM_DIR}"
echo 'from shlex import quote  # noqa' > "${SHIM_DIR}/pipes.py"
export PYTHONPATH="${SHIM_DIR}${PYTHONPATH:+:${PYTHONPATH}}"

# build.sh hardcodes NDK 27.2 / clang 18 when copying libclang_rt.profile into
# prebuilts. It skips the copy if the file already exists, so pre-seed it from
# the selected NDK instead.
NDK_LLVM="${ANDROID_NDK_ROOT}/toolchains/llvm/prebuilt/linux-x86_64"
PROFILE_LIB=$(find "${NDK_LLVM}/lib/clang" -name 'libclang_rt.profile-aarch64-android.a' | head -n1)
PROFILE_DST="${SCRIPT_DIR}/prebuilts/clang/ohos/linux-x86_64/llvm/lib/clang/18/lib/linux"
if [[ -n "${PROFILE_LIB}" && ! -f "${PROFILE_DST}/libclang_rt.profile-aarch64-android.a" ]]; then
  mkdir -p "${PROFILE_DST}"
  cp "${PROFILE_LIB}" "${PROFILE_DST}/"
fi

# ---- Optional: custom clang/LLD ---------------------------------------------
LLVM_GN_ARGS=()
if [[ -n "${LLVM_ROOT:-}" || "${USE_CUSTOM_LLVM:-0}" == "1" ]]; then
  LLVM_ROOT="${LLVM_ROOT:-/home/user/dev/llvm-project-upstream/build-install-release}"
  for t in clang clang++ ld.lld llvm-ar llvm-strip; do
    [[ -x "${LLVM_ROOT}/bin/${t}" ]] || { echo "ERROR: ${LLVM_ROOT}/bin/${t} missing" >&2; exit 1; }
  done
  echo "Using custom LLVM: ${LLVM_ROOT} ($("${LLVM_ROOT}/bin/clang" --version | head -n1))"
  LLVM_GN_ARGS=(clang_base_path="\"${LLVM_ROOT}\"")
fi

# ---- Build -----------------------------------------------------------------
./build.sh --product-name keels --target-os android \
  --gn-args build_target_cpu=arm64 \
            aosp_ndk_root="\"${ANDROID_NDK_ROOT}\"" \
            aosp_ndk_version="\"${NDK_VERSION}\"" \
            aosp_ndk_major_version="${NDK_MAJOR}" \
            aosp_sdk_version="${ANDROID_API}" \
            aosp_sdk_build_tools_version="\"${ANDROID_BUILD_TOOLS}\"" \
            "${LLVM_GN_ARGS[@]}" \
  "$@"

echo "Artifacts:"
ls -l out/keels/aosp_clang_arm64_release/arkui/keels/libkeels_android.so \
      out/keels/aosp_clang_arm64_release/keels_android_adapter.jar 2>/dev/null || \
  echo "(expected outputs not found under out/keels/aosp_clang_arm64_release)"
