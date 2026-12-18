# 38 — Building the CJMP engine with the CBC toolchain

This document is the procedure for building the CJMP-Engine (`keels`) as one CBC image with this repository's toolchain (`clang -fcbc`, `ld.lld --cbc`), installing it into a CJMP SDK and checking it on a phone. It documents the scripts in `cbc-stdlib-tests/cjmp-engine/`: their stages, arguments, environment variables, outputs, prerequisites and the options of the final link. It does not explain why each step exists (every toolchain fix, engine change and workaround is catalogued in `35-cjmp-engine-port.md`, cited here by its identifiers T, X, E, S) and it does not analyse the size of the result (`39-cjmp-engine-size.md`).

Related: `35-cjmp-engine-port.md` (why of every workaround, issues X1–X20), `39-cjmp-engine-size.md` (size of the image against the native engine, tools for size analysis), `24-lld-integration.md` (link options used in §5), `13-engine-changes.md` (the `cbc-engine` interpreter), `30-native-inputs-and-asm.md` (native inputs in a CBC link), `31-native-functions.md` (native fallback, mode lists).

Result: `libkeels_android.so` (the engine as one CBC image) and `libcbcengine.so` (the interpreter) installed in a CJMP SDK, and the test app showing the same screen as with the native engine. Both installed files are stripped (`llvm-strip --strip-all`); the current stripped image is 26.3 MiB, the native original 21.90 MiB (`39-cjmp-engine-size.md`, headline table).

## 1. What is built, and with what

| Artifact | Built from | With |
|---|---|---|
| `libkeels_android.so` | the 5 303 Android arm64 translation units of the CJMP-Engine (keels) GN build | `clang -fcbc` (C++ CBC) and `ld.lld --cbc`; 14 assembly files and a few helper objects stay native |
| `libcbcengine.so` | the `cbc-engine` repository (the bytecode interpreter, runtime interface v6, with `ld.native`) | `python3 build.py` of `cbc-engine` with the Android NDK's clang (it is not CBC code) |
| the CBC toolchain | this repository | `./build.sh release x86_64` and `./build.sh release aarch64` (see `~/dev/AGENTS.md`) |

The engine's own GN build is run once natively only to get the compilation database (every compile command, flags and include paths of every unit) and the list of objects that make up the library. Nothing in GN is changed for CBC.

## 2. Prerequisites

* Linux x86-64 host, about 60 GB free disk, 32 GB RAM (the link needs about 5 GB; 20 compile jobs about 1 GB each at peak).
* The CBC toolchain installed in `build-install-release` of this repository with the aarch64 flavour (`lib/cbc.aarch64-unknown-linux-android/crt-cbc.bc` must exist), **from commit `482224a2fb93` or later** (T16 of `35-cjmp-engine-port.md`). Earlier toolchains compile everything, but the engine draws nothing because `double`→`float` stores were wrong. Stage `check` refuses such a toolchain.
* Android NDK r28 (tested: 28.2.13676358) in `~/Android/Sdk/ndk`, JDK 17, `python3`, `ninja`.
* A `CJMP-Engine` checkout (tested base: `main` at 61f4b1389c) with its `prebuilts/` as `build_android_arm64.sh` expects them: the April-2024 GN in `prebuilts/build-tools/linux-x86/bin/gn` (newer GN rejects the tree), the androidx jars in `prebuilts/androidx`, and a Cangjie SDK for the frontend (`CJ_ENV`). The official prebuilts download needs a mirror that may be unreachable; `native-build/build_android_arm64.sh` substitutes system tools (§3.5).
* A `cbc-engine` checkout (branch `cbc`; `build.py` at its root).
* A CJMP SDK (tested: `cjmp-sdk-mac-arm64-0.8.1-release`) and a test app built with `keels` (tested: `dbg/cjmp_sdk_test`).
* An arm64 Android device with USB debugging for the final check (tested: API 33-ish, serial `3QK0225126007164`).

## 3. The scripts and their stages

### 3.1 One command

```
cd llvm-project-upstream/cbc-stdlib-tests/cjmp-engine
CJMP_ENGINE=~/dev/CJMP-Engine CBC_ENGINE=~/dev/cbc-engine CJMP_SDK_HOME=~/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release \
KEELS_WORK=~/work/keels JOBS=20 ./build-keels-cbc.sh
```

or stage by stage: `./build-keels-cbc.sh check patches native compdb compile helpers engine link install` (the default order; any subset in any order is accepted, an unknown name aborts with the list). The script runs with `set -euo pipefail`: the first failing stage stops it. All stages are restartable. Typical partial runs: after a toolchain change `check compile helpers link install` (the compile stage rewrites every object); after a change of the interpreter only `engine install` (bitcode and link are untouched); after a change of link options only `link install`.

### 3.2 Configuration (environment of `build-keels-cbc.sh`)

| Variable | Meaning | Default |
|---|---|---|
| `CBC_PREFIX` | CBC toolchain install (exported; `compile.py` and `link.sh` read it too) | `<this repository>/build-install-release` |
| `CJMP_ENGINE` | CJMP-Engine checkout (GN build tree, output in `$CJMP_ENGINE/out/keels`) | `~/dev/CJMP-Engine` |
| `CBC_ENGINE` | `cbc-engine` checkout | `~/dev/cbc-engine` |
| `CJMP_SDK_HOME` | CJMP SDK to install into (exported; target directory `$CJMP_SDK_HOME/ui-engine/android/arm64-v8a`) | `~/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release` |
| `ANDROID_NDK_HOME` | NDK (exported; its `toolchains/llvm/prebuilt/linux-x86_64/sysroot` is the CBC sysroot) | newest in `~/Android/Sdk/ndk` |
| `KEELS_WORK` | work directory: database, objects, logs, image (exported) | `~/work/keels` |
| `JOBS` | parallel compile jobs (also passed to the `cbc-engine` build) | `nproc` |
| `API` | Android API level of the CBC objects (exported; read by `compile.py` and the `helpers` stage) | 26 |

`link.sh` does not read `API`: its target is the fixed `aarch64-linux-android26`. When run outside `build-keels-cbc.sh`, `compile.py` and `link.sh` fall back to `KEELS_WORK` = the script directory, `CBC_PREFIX` = `build-install-release` of this repository, and a hard-coded NDK path (`ANDROID_NDK_HOME` should always be set). `link.sh` also reads `KEELS_LINKSET` (default `linkset.json` next to it; the `link` stage sets it, §3.3).

### 3.3 Stages

| Stage | What it does | Time | Output |
|---|---|---|---|
| `check` | `clang`, `clang++`, `ld.lld`, `llvm-ar` and the aarch64 `crt-cbc.bc` exist in `CBC_PREFIX`; the NDK sysroot, the three checkouts and the SDK engine directory exist; `python3` and `ninja` are on `PATH`. Compiles a probe (`*o = (float)a;`) to IR and runs `llc -march=cbc`: the output must contain `cvt.ff` on the line before `st.raw.mem.f32` (T16), otherwise it aborts. Prints the compiler version and the NDK | seconds | nothing |
| `patches` | In `$CJMP_ENGINE`, applies `patches/*.patch` with `git apply` unless already applied (checked with `git apply --check -R`); a patch that neither applies nor is applied aborts (the checkout differs from the base `61f4b1389c`). E1–E3 of `35-cjmp-engine-port.md`: `dimension.h` raw literal operators, `optional::__get`, NDK clang resource version (`patches/README.md`) | seconds | the engine tree edited |
| `native` | Copies `native-build/build_android_arm64.sh` to `$CJMP_ENGINE` only if `$CJMP_ENGINE/build_android_arm64.sh` does not exist, then runs `ANDROID_NDK_ROOT=$ANDROID_NDK_HOME ./build_android_arm64.sh` there (§3.5); the other environment passes through | hours on a first run (Skia, ICU, ffmpeg, ...); incremental afterwards | `$CJMP_ENGINE/out/keels/aosp_clang_arm64_release/arkui/keels/libkeels_android.so` (native, about 24 MB); log `$KEELS_WORK/native-build.log` |
| `compdb` | `ninja -t compdb` in `out/keels`; then `make_linkset.py <out/keels> <compdb> $CBC_PREFIX/bin/llvm-ar` (§3.4) | about 1 min | `$KEELS_WORK/keels_compdb.json`, `$KEELS_WORK/linkset.json` |
| `compile` | `python3 compile.py $JOBS` (§4); afterwards reads `res.json`, prints `<n> of <total> compiled` and up to 20 failures (file, first 200 characters of the error); exit status 1 if any unit failed | about 20 min with 20 cores | `$KEELS_WORK/cbc/obj/<compdb index>.o`, `res.json`, `compile.log`; `cbc/asm/`, `cbc/patched/` |
| `helpers` | `native_data.o` (NDK clang, `-fPIC`, native), `dead_stubs.o` (`clang -fcbc`), and an empty `libpthread.a` made with `llvm-ar rcs` | seconds | `$KEELS_WORK/cbc/obj/native_data.o`, `dead_stubs.o`, `$KEELS_WORK/stublibs/libpthread.a` |
| `engine` | `python3 build.py build --target-os android --target-arch aarch64 --build-type release -j $JOBS` in `$CBC_ENGINE`; checks `output/android_aarch64/libcbcengine.so`; copies it into a Cangjie-style tree for the link | a few minutes | `$CBC_ENGINE/output/android_aarch64/libcbcengine.so`, `$KEELS_WORK/cjhome/runtime/lib/linux_android_aarch64_cjnative/libcbcengine.so` (also creates `cjhome/tools/lib`) |
| `link` | exports `CANGJIE_HOME=$KEELS_WORK/cjhome` and `KEELS_LINKSET` (`$KEELS_WORK/linkset.json`, else the committed `linkset.json`), runs `link.sh` with the arguments of §5; on failure prints the tail of `link.log` | about 5 min, 5 GB | `$KEELS_WORK/cbc/libkeels_cbc.so` (unstripped), `link.rsp`, `link.log` |
| `install` | copies the SDK's `ui-engine/android` to `ui-engine/android.original` once (never overwritten); copies `libkeels_cbc.so` as `$SDK_ENGINE_DIR/libkeels_android.so` and `libcbcengine.so` next to it; runs `llvm-strip --strip-all` on both installed copies (the originals in `KEELS_WORK` and `output/` stay unstripped); lists them | seconds | the SDK |

Times were measured on 2026-12-03 with 20 cores; the `link` time was not re-measured after `--icf=all` and `--cbc-short-names` were added to the link (not re-verified). The `engine` and `install` stages can be run alone to replace the interpreter without touching the image.

### 3.4 The link set and the work directory

`make_linkset.py <out/keels dir> <compdb> <llvm-ar> [ninja target]` (default target `aosp_clang_arm64_release/arkui/keels/libkeels_android.so`) asks `ninja -t query` for the inputs of the shared-library link edge and writes `{"objs": [compdb index...], "miss": [object paths without a compdb entry]}` to stdout (one summary line on stderr). Object files are taken as they are; static archives inside the build directory are expanded with `llvm-ar t` (a member is matched to a compile command by file name and, when several match, by the longest common directory with the archive); archives outside it (the NDK's `libunwind.a`, builtins) are skipped because the CBC link brings its own runtime. The result reproduces the validated hand-made set except for two `libxml2` objects that exist in two variants (`dict.o`, `hash.o`). `linkset.json` in the repository is the validated list and is used by stage `link` when `$KEELS_WORK/linkset.json` does not exist.

`link.sh` turns the set into `link.rsp`: the objects `cbc/obj/<index>.o` for every `objs` entry and for every `miss` entry that has a compdb output of that name, then `dead_stubs.o` and `native_data.o`; objects that were not compiled are reported (`<n> inputs, <m> missing objects`) and left out.

| Path under `$KEELS_WORK` | Content |
|---|---|
| `keels_compdb.json`, `linkset.json` | stage `compdb` |
| `cbc/obj/<i>.o` | one object per compdb entry `i` (CBC bitcode objects, native objects for `.S` and for `armcap.c`'s native part) |
| `cbc/asm/<i>.S`, `cbc/patched/armcap.c` | the rewritten sources of §4 |
| `cbc/res.json`, `cbc/res_retry.json` | results of a full run and of a retry run |
| `compile.log`, `native-build.log` | logs |
| `stublibs/libpthread.a` | the empty archive |
| `cjhome/` | `CANGJIE_HOME` for the link (contains `libcbcengine.so`) |
| `cbc/link.rsp`, `link.log`, `libkeels_cbc.so` | link input list, log, image |

### 3.5 The `native` stage: `build_android_arm64.sh`

The engine's native GN build is driven by a script that lives in two copies: `cbc-stdlib-tests/cjmp-engine/native-build/build_android_arm64.sh` (versioned here) and `$CJMP_ENGINE/build_android_arm64.sh` (untracked in the engine tree). Stage `native` uses the engine-tree copy when it exists and installs the repository copy only when it does not. The two copies differ today: **only the engine-tree copy knows `RUNTIMES_ROOT`**; the repository copy does not (an unchanged copy builds against the NDK's libc++). `RUNTIMES_ROOT` is not needed for the CBC image, whose compile commands come from this database but are rewritten by `compile.py` (the NDK `c++/v1` include path is dropped, §4). It is used by the like-for-like native reference build of `39-cjmp-engine-size.md`, which needs engine-tree changes (gn args `aosp_runtimes_root`, `aosp_runtimes_api`, `libcxx_compat.h`; E3a of `35-cjmp-engine-port.md`) that are uncommitted too. To make `RUNTIMES_ROOT` available from a fresh clone the repository copy has to be synchronized with the engine-tree copy (§11).

What the script does (both copies): finds the newest NDK, derives the NDK version string (`r28`, `r28c`, ...) and passes the NDK to `./build.sh --product-name keels --target-os android --gn-args build_target_cpu=arm64 aosp_ndk_root=... aosp_ndk_version=... aosp_ndk_major_version=... aosp_sdk_version=... aosp_sdk_build_tools_version=...`, after substituting what the official prebuilts download cannot supply: links `python3`, `ninja`, `node`, `npm` into `prebuilts/`, a stub `ohpm`, a private `NPM_CONFIG_USERCONFIG` (`.npmrc.build`), a `pipes` module shim for Python 3.13 (`.pyshims/`), the pre-seeded `libclang_rt.profile-aarch64-android.a` from the NDK; it refuses to run without the old GN and the androidx jars. Arguments are forwarded to the engine's `build.sh`. Outputs: `out/keels/aosp_clang_arm64_release/arkui/keels/libkeels_android.so` and `keels_android_adapter.jar`.

| Variable | Meaning | Default |
|---|---|---|
| `ANDROID_HOME` | Android SDK root | `/home/user/Android/Sdk` |
| `ANDROID_NDK_ROOT` | NDK directory (set by stage `native` to `ANDROID_NDK_HOME`) | newest in `$ANDROID_HOME/ndk` |
| `ANDROID_API`, `ANDROID_BUILD_TOOLS` | Java SDK platform and build-tools the engine compiles against | 34, 34.0.0 |
| `JAVA_HOME` | JDK 17 | `/home/user/.jdks/corretto-17.0.18` |
| `CJ_ENV` | `envsetup.sh` of the Cangjie SDK for the CJ-UI frontend (sourced if present) | `/home/user/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release/cjmp-tools/third_party/cangjie-android/envsetup.sh` |
| `USE_CUSTOM_LLVM=1`, `LLVM_ROOT` | compile with `clang`/`ld.lld`/`llvm-ar`/`llvm-strip` of this LLVM install (gn arg `clang_base_path`); `LLVM_ROOT` implies `USE_CUSTOM_LLVM` | `build-install-release` of this repository; without either, the engine's prebuilt clang 17.0.2 |
| `RUNTIMES_ROOT` (engine-tree copy only) | use libc++, libc++abi, libunwind and compiler-rt builtins of this toolchain prefix instead of the NDK's (gn arg `aosp_runtimes_root`); requires `libc++.a`, `libc++abi.a`, `libunwind.a` in `$RUNTIMES_ROOT/lib/aarch64-unknown-linux-android*/` (built by `./build.sh <mode> aarch64`) | unset |

For the CBC image the compilation database is the only thing needed from this stage; for it the NDK-clang build with default settings suffices. The engine must be built natively first, on the same machine and NDK, because the database holds absolute paths.

## 4. The compile stage: what `compile.py` does to the commands

`python3 compile.py JOBS [res.json]` (`JOBS` is required in practice; the default is 16). It reads `$KEELS_WORK/keels_compdb.json`, selects every entry whose command has a `--target=aarch64-linux-android*` option and whose file is `.c`, `.cc`, `.cpp` or `.S` (a leading `ccache` is skipped; a `clang++` command compiles as C++), rewrites the command, and runs it with the entry's working directory (timeout 900 s per unit). Reasons for each rule are in `35-cjmp-engine-port.md` (E4–E9, T-fixes).

For every C/C++ unit:

* target `aarch64-linux-android$API` (26: API 23 cannot compile nine files, E4), `--sysroot=<NDK sysroot>`, `-fcbc -fvisibility=default -w -Rpass=cbc-native-fallback`, then the extra flags of `$KEELS_EXTRA` (whitespace separated, for experiments), then the rewritten original flags, then `-o cbc/obj/<index>.o`. `-fvisibility=default` is needed because the driver adds `-fvisibility=hidden` to `-fcbc` compiles that name no visibility, and the image must export what the version script names; units that set hidden visibility themselves keep it.
* dropped from the original command: `-MMD`, `-MF <f>`, `-fcolor-diagnostics`, `-nostdinc++`, `-fdebug-info-for-profiling`, `-g1`, `-Wthread-safety`, `-flto=thin`, `-femulated-tls` (the CBC default), `-mllvm <x>`, `-Xclang -mllvm` and `-Xclang -instcombine-lower-dbg-declare=0`, `-o <f>`, `--target=`, `--sysroot=`, `-stdlib=`, `-fprofile*`, `-fcoverage*`, the NDK's `c++/v1` include path (`-isystem` in both spellings; the toolchain's libc++ headers are found by the driver), and `-DSKVM_JIT_WHEN_POSSIBLE` (the SkVM JIT would emit native code at run time);
* C++ only: `-include atomic mutex string fstream iterator cstdlib algorithm vector memory functional new cmath locale` before the other flags (E5: the engine relies on transitive includes of the NDK's libc++, which this repository's libc++ no longer provides);
* NEON intrinsics, `long double`, inline assembly and the like are not worked around in the sources: the functions become native code automatically (`-fcbc-fallback=native`, the default, `31-native-functions.md`). `-Rpass=cbc-native-fallback` reports each one as `remark: '<function>' compiled as native code: <reason>`; `res.json` lists them per unit (`native`; 60 units in the validated tree).

Special files:

* `.S` files (14: OpenSSL perlasm, ICU data): assembled natively by the toolchain's driver (no `-fcbc`), `-w`, with a copy written to `cbc/asm/<index>.S` in which every line-leading `.hidden` is rewritten to `.protected` (E7). Protected keeps the symbol exported and non-preemptible, so assembly-to-assembly branches stay direct (a conditional branch cannot reach a PLT entry). CBC code reaches native symbols through the native symbol table whatever their visibility (`30-native-inputs-and-asm.md`), so the rewrite serves the assembly's own branches; whether it is still needed is not re-verified.
* `third_party/openssl/crypto/armcap.c`: compiled with `-fcbc-default-mode=native` (the whole unit is native code) from a copy in `cbc/patched/armcap.c` in which the three data definitions `OPENSSL_armcap_P`, `OPENSSL_arm_midr`, `OPENSSL_armv8_rsa_neonized` (`unsigned int X = 0;`) are replaced by `extern` declarations; the data lives in `native_data.o` with protected visibility, because the OpenSSL assembly reads it (E9, `30-native-inputs-and-asm.md`).

Result file: `cbc/res.json`, a list of `{i, file, rc, err, dt, native}` (return code, `error:`/`LLVM ERROR`/`Stack dump` lines, seconds, native-fallback remarks). Given a `res.json` as second argument, only the entries with `rc != 0` are compiled again and the result goes to `cbc/res_retry.json` (the stage `compile` does not use that form; after fixing the cause run `python3 compile.py JOBS $KEELS_WORK/cbc/res.json`, with `KEELS_WORK`, `CBC_PREFIX`, `ANDROID_NDK_HOME` set).

Helper objects (stage `helpers`): `native_data.c` defines the three OpenSSL data symbols as protected native data; `dead_stubs.c` defines `abort()` bodies (as `__asm__` names, `f0 … f15`) for 16 symbols that the native build drops with `--gc-sections` but that the CBC link demands (E8); the empty `libpthread.a` exists because the native part carries a `pthread` dependent-library entry that Android cannot satisfy (X8, E10 of `35-cjmp-engine-port.md`).

## 5. The link and its options

`link.sh <args>` runs, in `$KEELS_WORK/cbc` with `CANGJIE_HOME=$KEELS_WORK/cjhome`:

```
clang++ --target=aarch64-linux-android26 --sysroot=<NDK sysroot> -fcbc -shared -fPIC @link.rsp -o libkeels_cbc.so \
        -lm -ldl -llog -landroid -lEGL -lGLESv2 -lnativewindow <args>
```

and prints `link rc=<n>` and the number of `error:` lines of `link.log` (stdout and stderr go to `link.log`). The `link` stage passes these arguments:

| Argument | Why |
|---|---|
| `-L$KEELS_WORK/stublibs` | the empty `libpthread.a` satisfies the `pthread` dependent-library entry (X8) |
| `-Wl,--version-script=$CJMP_ENGINE/foundation/arkui/ace_engine/adapter/android/build/libkeels_android.map` | exports exactly the engine's symbols (the native build does the same; 72 lines); without it system libraries bind to engine symbols. Semantics in `24-lld-integration.md` |
| `-Wl,--gc-sections` | drops unreferenced bytecode and native sections (`24-lld-integration.md`) |
| `-fcbc-mode-list=variadic-exports.modelist` | `HiLogPrint`, `snprintf_s`, `sprintf_s`, `sscanf_s` and `FfiOHOSAceFrameworkViewAbstractbindSheetParamV2` (exported variadic functions) are compiled native: native Cangjie code calls them with the host convention, a CBC variadic function takes a buffer (X19; `31-native-functions.md` for the mode-list file format) |
| `-Wl,--cbc-short-names` | compact method names in the image (`03-cbc-file-format.md`) |
| `-Wl,--icf=all` | identical-code folding (`24-lld-integration.md`) |
| `-Wl,--pack-dyn-relocs=android` | packs the relocations as the original library does (`DT_ANDROID_RELA`); RELR is not used, it needs API 30 at load time |

`CANGJIE_HOME` makes the driver link `-lcbcengine` from `runtime/lib/linux_android_aarch64_cjnative`; that is why stage `engine` copies the interpreter there. The image has a `DT_NEEDED` on `libcbcengine.so` (E12). The engine's own `-z relro` and its `--icf=all` are not passed. The link prints one warning per native input (`CBC: native input '...' lacks BTI; the product will not be BTI-guarded`); it is expected for this image (`-Wl,-z,force-bti` is not used).

Extra link experiments (maps, instruction dumps, `-cbc-save-module`) are run by calling `link.sh` directly with the same arguments plus the options; see Appendix A of `39-cjmp-engine-size.md`.

## 6. Installing and running it in the test app

Stage `install` (§3.3) puts the stripped image and interpreter into the SDK's `ui-engine/android/arm64-v8a/`, with the pristine SDK engine saved once in `ui-engine/android.original`. The engine's adapter jar is unchanged.

1. The app's packaging script must copy `libcbcengine.so` next to the engine (the SDK's own `build.sh` does not know it exists). `dbg/cjmp_sdk_test/build.sh` has, after the line that copies `libkeels_android.so`:
   ```
   if [[ -f "$ANDROID_ENGINE_PATH/arm64-v8a/libcbcengine.so" ]]; then
       cp "$ANDROID_ENGINE_PATH/arm64-v8a/libcbcengine.so" "$outputDir/arm64-v8a"
   fi
   ```
   This belongs in the SDK template or in `keels` (S3 of `35-cjmp-engine-port.md`). The dependency scan runs before the copy, which is why it cannot find the library on its own.
2. `export CJMP_SDK_HOME=<sdk>` (the app's build script exits with code 3 without it), then in the app directory:
   `$CJMP_SDK_HOME/cjmp-tools/bin/keels run -d <device> --force-install`
3. Expected: a blue rounded "Hello Keels" button on white; a tap logs `Hello Keels` from the Cangjie handler. `adb logcat` tags: `Ace`, `CJApp`, `cbc-engine` (engine assertions), `cbc-prof` (only if the profiler is on).

The control for comparisons is the native engine built from the same tree (`out/keels/.../libkeels_android.so`), not the SDK's own `android.original` library (`35-cjmp-engine-port.md`, verification section). A locked phone gives a black screenshot (`adb exec-out screencap -p`).

## 7. If something goes wrong

| Symptom | Cause / action |
|---|---|
| `check`: "stores a double as a float without converting" | toolchain older than T16: update this repository, `./build.sh release aarch64` (and `x86_64`) |
| `check`: "missing .../crt-cbc.bc" or a tool | the toolchain or its aarch64 flavour is not installed: `./build.sh release x86_64 && ./build.sh release aarch64` |
| `patches`: "neither applies nor is applied" | the engine checkout is not at the base of the patches (`patches/README.md`) |
| `compile`: some units fail | `$KEELS_WORK/cbc/res.json` has the first errors per unit; re-run only those with `python3 compile.py JOBS $KEELS_WORK/cbc/res.json` |
| link: `unable to find library from dependent library specifier: pthread` | the `stublibs` directory is missing from `-L` (stage `helpers`) |
| link: `<n> inputs, <m> missing objects` | units without an object: compile failed or `compile` was not run in this `KEELS_WORK`; the link goes on without them and reports undefined symbols |
| link: undefined symbol from a function the native build drops with `--gc-sections` | add an `abort()` body to `dead_stubs.c` (E8) |
| app start: `cannot locate symbol "HiLogIsLoggable" ...` | the units were compiled without `-fvisibility=default` |
| app start: `assertion failed: cbc standalone: CBC was entered on a stack the engine does not know` | an engine older than the cjthread stack lookup fix (E15 of `35-cjmp-engine-port.md`, `cbc-engine` commit 2afc0028) |
| app runs, grey gradient only | a toolchain without T16; or, generally, no layout: `adb shell setprop debug.cbc.opt 'cbc.profile.ms=5 cbc.profile.report.s=20'` with an engine built with the CMake option `CBC_PROFILER=ON` (default OFF, aarch64 only; E16; `build.py` has no flag for it, so the stage `engine` never enables it) and read the `cbc-prof` tag |
| crash with no message | `adb shell kill -6 <pid>` on the process, `adb logcat -b crash`, `llvm-symbolizer --obj=libcbcengine.so <pc>` |
| `native` stage: missing GN, androidx jars | prerequisites of §2; the script's own error names the missing prebuilt |

Failure signatures met while bringing up the first picture are listed in the behaviour section of `35-cjmp-engine-port.md`.

## 8. After rebasing `cbc-engine` onto a new master (checklist)

1. Rebase in a throwaway branch (`git config rerere.enabled true`); keep the old tip as a backup branch. Squash early commits that conflict with code master has since deleted. Expect conflicts in `engine.cpp` (per-file dependencies of `AddFile`d images, the resolver also when `cbc_only`), the frame layout (`MakeFrameLayout` takes `savedRegCount`, `cKind`; `MethodAbiKind::C` in `ForEachManagedArg`, `ManagedArgCount`), CMake (master's `cbcengine_static`/`cbcengine_shared` layout; `CBC_PROFILER`; `log` on Android) and `cmake/cbcengine.exports`.
2. Anything master adds that calls the Cangjie runtime must be checked for standalone mode (no runtime): `InitString` built string type info through `g_CJNativeInterfaceInstance` and every standalone binary segfaulted. `MetaInfo::HasCangjieRuntime()` guards it; the stubs in `test/mock`, `tools/dis`, `tools/isa-scan` need it too.
3. Regenerate `CBCOpcodes.h` from `isa_opcodes.h` and diff against the LLVM copy (identical on the v6 rebase).
4. Run the engine's debug unit tests (about 2137, of which 337 are skipped without the Cangjie assembler; the SDK assembler writes the old 57-byte header while the engine expects the 65-byte one (`03-cbc-file-format.md`), so `cbc` cannot load Cangjie-assembled CBC: known, predates the rebase), then `cbc-stdlib-tests/run.sh` (6600 checks expected, torture 6532/6532; counts from the v6 rebase, not re-verified). Run the stdlib tests right after the rebase: "all tests fail" means a standalone regression like item 2.
5. `./build.sh release x86_64 && ./build.sh release aarch64` here, then `build-keels-cbc.sh check compdb compile helpers engine link install` (the full compile is 5 303 units). `install` copies `libkeels_android.so` and `libcbcengine.so` into `<sdk>/ui-engine/android/arm64-v8a/`; save the old ones first (`ui-engine/android.original` keeps only the pristine SDK files; use a backup directory for intermediate builds).
6. Device check (§6). Verify the APK carries the same hashes as the SDK (`unzip -p app-debug.apk lib/arm64-v8a/<lib> | sha256sum`), the phone is awake and unlocked (a locked phone gives a black screenshot), tap the button and look for `Hello Keels` under tag `CJApp`.
7. The Cangjie runtime is not needed for C++-only CBC: the engine only looks up `CJ_CJThreadStackAddrGet` and `CJ_CJThreadStackBaseAddrGet` with `dlsym`, which the stock SDK runtime exports. The demo works with the stock `libcangjie-runtime.so`. Runtime interface v6 (`InitCJInterpreter` with `interpreter_bridge_init`) is only exercised when Cangjie-compiled CBC runs; nothing in the demo calls it.

## 9. Validation of the scripts

Validated on 2026-12-03 in an empty work directory (`KEELS_WORK=/tmp/kw JOBS=20`), against the already built native tree of the engine (stage `native` itself was not repeated):

| Stage | Result |
|---|---|
| `check` | passed on the fixed toolchain (the failing case, a toolchain with the T16 bug, was not exercised) |
| `patches` | the three patches reported "already applied" |
| `compdb` | 6 802 entries; link set 5 004 objects, 0 without a compile command |
| `compile` | 5 303 of 5 303 compiled, about 20 min |
| `helpers`, `engine` | built; `libcbcengine.so` release |
| `link` | `link rc=0`, 5 004 inputs, about 5 min (at that time without short names and ICF); 66.3 MB image |
| `install` + `keels run` | the image was installed in the SDK and run on the phone: blue "Hello Keels" button, a tap logs `Hello Keels` from the Cangjie handler |

The options `--cbc-short-names`, `--icf=all` and `--pack-dyn-relocs=android` were added to the `link` stage after this run; they are exercised by the size work of `39-cjmp-engine-size.md` (the current image is 26.3 MiB stripped); a clean-directory run of all stages with them, and the phone check of that image, were not repeated (not re-verified).

## 10. Files

`cbc-stdlib-tests/cjmp-engine/`:

| File | Job |
|---|---|
| `build-keels-cbc.sh` | the stages of §3 |
| `compile.py` | the compile stage (§4) |
| `link.sh` | the link (§5) |
| `make_linkset.py`, `linkset.json` | derives the link set from the native GN build; the validated list |
| `native_data.c`, `dead_stubs.c`, `variadic-exports.modelist` | helper objects (E9, E8) and the native mode list (X19) |
| `patches/` (`0001-dimension-raw-literal-operators.patch`, `0002-optional-get-to-value.patch`, `0003-aosp-ndk-clang-version.patch`, `README.md`) | E1–E3 |
| `native-build/build_android_arm64.sh` | the native GN build driver (§3.5; lacks `RUNTIMES_ROOT`) |
| `micro/`, `size_review.py`, `size_waterfall.py`, `insts_classify.py`, `insts_review.py`, `outline_estimate.cpp` | size and instruction analysis, documented in `39-cjmp-engine-size.md` (not part of the build) |

## 11. Limits and open items

* The engine must be built natively first, once, on the same machine and NDK (the compilation database holds absolute paths). The scripts carry the layout of the machine they were written on in their defaults (`~/dev/...`, `/home/user/Android/Sdk`, the JDK path); override them by environment.
* The two copies of `build_android_arm64.sh` differ (§3.5): synchronize `cbc-stdlib-tests/cjmp-engine/native-build/build_android_arm64.sh` with the engine-tree copy (`RUNTIMES_ROOT`) and commit the engine-tree changes it needs (E3a of `35-cjmp-engine-port.md`), or state that the native reference build is not reproducible from this repository.
* `link.sh` ignores `API` (fixed `aarch64-linux-android26`); make it follow `API` if another level is ever built.
* `make_linkset.py` differs from the validated `linkset.json` in the two `libxml2` variants; the committed list is authoritative.
* The first start after install interprets the 615 static initializers of the image (first frame about 0.9 s against 0.15 s native in the first CBC run; current numbers in `39-cjmp-engine-size.md`). Performance work (mode lists for Skia rasterization, text shaping, decoders) is described there.
* X8 (`pthread` stub), E5 (pre-includes instead of fixing the sources) and the `.hidden`→`.protected` rewrite are workarounds with known better solutions (`35-cjmp-engine-port.md`, open items).
* Only arm64 Android is built. x86-64 Android and the host (Linux) flavour of the engine were not tried.
