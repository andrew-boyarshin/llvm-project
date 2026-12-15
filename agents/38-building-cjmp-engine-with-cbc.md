# 38 — Building the CJMP engine with the C++ CBC toolchain, from scratch

Status 2026-12-03. The scripts below were written from the commands that produced the image that runs on the phone (`35-cjmp-engine-port.md`); every stage except `native` was run in a clean work directory (§9). `native` (the GN build) and `install` were not re-run by the script: the native tree and the SDK already existed.
Why each step exists, and the history of every workaround, is in doc 35; this document is the procedure.

Result: `libkeels_android.so` (the engine as one CBC image) and `libcbcengine.so` (the interpreter) in a CJMP SDK, and the test app showing the same screen as with the native engine. The first installed image was 63.26 MiB unstripped. After `llvm-strip --strip-all` in the install stage and omitting empty safepoint maps it is 49.94 MiB; the native original is 21.90 MiB. The breakdown is `39-cjmp-engine-size.md`.

## 1. What is built, and with what

| Artifact | Built from | With |
|---|---|---|
| `libkeels_android.so` | the 5 303 Android arm64 translation units of the CJMP-Engine (keels) GN build | `clang -fcbc` (C++ CBC) and `ld.lld --cbc`; 14 assembly files and a few helper objects stay native |
| `libcbcengine.so` | the `cbc-engine` repository (the bytecode interpreter, runtime interface v6, with `ld.native`) | the Android NDK's ordinary clang (it is not CBC code) |
| the CBC toolchain | this repository | `./build.sh release x86_64` and `./build.sh release aarch64` (see `~/dev/AGENTS.md`) |

The engine's own GN build is run **once natively** only to get the compilation database (every compile command, flags and include paths of every unit) and the list of objects that make up the library. Nothing in GN is changed for CBC.

## 2. Prerequisites

* Linux x86-64 host, about 60 GB free disk, 32 GB RAM (the link needs about 5 GB; 20 compile jobs about 1 GB each at peak).
* The CBC toolchain installed in `build-install-release` of this repository with the aarch64 flavour, **from commit `482224a2fb93` (T16) or later**. Earlier toolchains compile everything but the engine draws nothing: `double`→`float` stores were wrong (doc 35, T16). The script checks this.
* Android NDK r28 (tested: 28.2.13676358) in `~/Android/Sdk/ndk`, JDK 17, `python3`, `ninja`.
* A `CJMP-Engine` checkout (tested base: `main` at 61f4b1389c) with its `prebuilts/` as `build_android_arm64.sh` expects them: the April-2024 GN in `prebuilts/build-tools/linux-x86/bin/gn` (newer GN rejects the tree), the androidx jars in `prebuilts/androidx`, and a Cangjie SDK for the frontend (`CJ_ENV`). The official prebuilts download needs a mirror that may be unreachable; the script `native-build/build_android_arm64.sh` (a copy, used by stage `native`) substitutes system tools (python3, ninja, node, a stub `ohpm`) and a shim for the `pipes` module of Python 3.13.
* A `cbc-engine` checkout (branch `cbc`).
* A CJMP SDK (tested: `cjmp-sdk-mac-arm64-0.8.1-release`) and a test app built with `keels` (tested: `dbg/cjmp_sdk_test`).
* An arm64 Android device with USB debugging for the final check (tested: API 33-ish, `3QK0225126007164`).

## 3. One command

```
cd llvm-project-upstream/cbc-stdlib-tests/cjmp-engine
CJMP_ENGINE=~/dev/CJMP-Engine CBC_ENGINE=~/dev/cbc-engine CJMP_SDK_HOME=~/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release \
KEELS_WORK=~/work/keels JOBS=20 ./build-keels-cbc.sh
```

or stage by stage: `./build-keels-cbc.sh check patches native compdb compile helpers engine link install`. All stages are restartable. Environment variables are listed at the top of the script.

| Stage | What it does | Time (20 cores) | Output |
|---|---|---|---|
| `check` | the toolchain, NDK, checkouts and SDK exist; the toolchain converts `double`→`float` before storing (T16) | seconds | |
| `patches` | applies `patches/0001..0003` to the engine tree if not applied (doc 35 E1–E3: `dimension.h` raw literals, `optional::__get`, NDK clang version) | seconds | engine tree edited |
| `native` | `build_android_arm64.sh`: the engine's own GN + ninja build for Android arm64 | long (hours on a first run: Skia, ICU, ffmpeg, ...) | `out/keels/...`, `libkeels_android.so` (native, 24 MB) |
| `compdb` | `ninja -t compdb` and `make_linkset.py` | 1 min | `$KEELS_WORK/keels_compdb.json`, `linkset.json` |
| `compile` | `compile.py`: every compile command rewritten for `clang -fcbc --target=aarch64-linux-android26`; `.S` files are assembled natively | ≈ 20 min | `$KEELS_WORK/cbc/obj/<index>.o`, `res.json` (return codes, errors, functions that fell back to native) |
| `helpers` | `native_data.o`, `dead_stubs.o`, the empty `libpthread.a` | seconds | |
| `engine` | `cbc-engine` for Android arm64, release | few min | `libcbcengine.so`, copied to `$KEELS_WORK/cjhome/...` for the link |
| `link` | `link.sh`: `clang++ -fcbc -shared` of all objects with the engine's version script, `--gc-sections`, the mode list for the five variadic exports | ≈ 5 min | `$KEELS_WORK/cbc/libkeels_cbc.so` (66 MB) |
| `install` | backs up the SDK's `ui-engine/android` to `android.original` once, copies the image as `libkeels_android.so` and the interpreter as `libcbcengine.so` | seconds | the SDK |

## 4. Running it in the test app

1. The app's packaging script must copy `libcbcengine.so` next to the engine (the SDK's own `build.sh` does not know it exists). In `dbg/cjmp_sdk_test/build.sh`, after the line that copies `libkeels_android.so`:
   ```
   if [[ -f "$ANDROID_ENGINE_PATH/arm64-v8a/libcbcengine.so" ]]; then
       cp "$ANDROID_ENGINE_PATH/arm64-v8a/libcbcengine.so" "$outputDir/arm64-v8a"
   fi
   ```
   This belongs in the SDK template or in `keels` (doc 35 S3). The dependency scan runs before the copy, which is why it cannot find the library on its own.
2. `export CJMP_SDK_HOME=<sdk>` (the app's build script exits with code 3 without it), then in the app directory:
   `$CJMP_SDK_HOME/cjmp-tools/bin/keels run -d <device> --force-install`
3. Expected: a blue rounded "Hello Keels" button on white; a tap logs `Hello Keels` from the Cangjie handler. `adb logcat` tags: `Ace`, `CJApp`, `cbc-engine` (engine assertions), `cbc-prof` (only if the profiler is on).

## 5. What the compile stage does to the commands (the short version)

Details and reasons are doc 35 §1, E4–E7. For every `aarch64-linux-android` entry of the database:

* target `aarch64-linux-android26` (API 23 cannot compile nine files), the NDK sysroot, `-fcbc -fvisibility=default` (the image must export what the version script names; units that set hidden visibility keep it), `-w`, `-Rpass=cbc-native-fallback`;
* dropped: dependency-file, LTO, profile/coverage, `-femulated-tls` (the CBC default), the NDK's `c++/v1` include path, `-mllvm`, `-nostdinc++`;
* C++: `-include atomic mutex string ... cmath locale` (the engine relies on transitive includes of the NDK's libc++);
* `.S` files: assembled by the CBC toolchain's driver (native), `.hidden` rewritten to `.protected` (hidden native symbols cannot be reached by CBC code, doc 34 will make this unnecessary);
* `third_party/openssl/crypto/armcap.c`: compiled as a whole as native code with its three data definitions replaced by `extern` declarations; the data lives in `native_data.o` with protected visibility.

Functions the compiler cannot make bytecode (NEON intrinsics, `long double`, inline assembly, ...) become native code automatically (`-fcbc-fallback=native`, default). `res.json` lists them per unit.

## 6. The link, and why it has the options it has

`link.sh` runs `clang++ --target=aarch64-linux-android26 -fcbc -shared -fPIC @link.rsp -o libkeels_cbc.so -lm -ldl -llog -landroid -lEGL -lGLESv2 -lnativewindow` plus the arguments from the build script:

* `-Wl,--version-script=libkeels_android.map`: exports exactly the engine's 2 681 symbols (the native build does the same); without it system libraries bind to engine symbols.
* `-Wl,--gc-sections`: drops unreferenced bytecode (89.5 → 66.4 MB).
* `-fcbc-mode-list=variadic-exports.modelist`: `HiLogPrint`, `snprintf_s`, `sprintf_s`, `sscanf_s` and one more exported variadic function are compiled native, because native Cangjie code calls them and CBC variadic functions use a different convention (doc 35 X19).
* `-L$KEELS_WORK/stublibs` with an empty `libpthread.a`: the native part still carries a `pthread` dependent-library entry that Android cannot satisfy (doc 35 X8, open).
* `CANGJIE_HOME=$KEELS_WORK/cjhome` with `libcbcengine.so`: the driver links `-lcbcengine` from `runtime/lib/linux_android_aarch64_cjnative`.

## 7. If something goes wrong

| Symptom | Cause / action |
|---|---|
| `check`: "stores a double as a float without converting" | toolchain older than T16: `git pull`, `./build.sh release aarch64` (and `x86_64`) |
| `compile`: some units fail | `$KEELS_WORK/cbc/res.json` has the first errors per unit; re-run only those with `python3 compile.py JOBS $KEELS_WORK/cbc/res.json` |
| link: `unable to find library from dependent library specifier: pthread` | the `stublibs` directory is missing from `-L` (stage `helpers`) |
| link: `native symbol '...' is referenced from CBC code but is hidden` | a new `.S` file with `.hidden` symbols or hidden data that assembly reads: protected visibility, or compile that unit native (`-fcbc-default-mode=native`) |
| app start: `cannot locate symbol "HiLogIsLoggable" ...` | the units were compiled without `-fvisibility=default` |
| app start: `assertion failed: cbc standalone: CBC was entered on a stack the engine does not know` | an engine older than the cjthread stack lookup fix (`cbc-engine` commit 2afc0028) |
| app runs, grey gradient only | a toolchain without T16; or, generally, no layout: set `adb shell setprop debug.cbc.opt 'cbc.profile.ms=5 cbc.profile.report.s=20'` with an engine built with `-DCBC_PROFILER=ON` and read the `cbc-prof` tag (doc 35 E16) |
| crash with no message | `adb shell kill -6 <pid>` on the process, `adb logcat -b crash`, `llvm-symbolizer --obj=libcbcengine.so <pc>` |

## 8. Known limits

* `make_linkset.py` reproduces the link set of the hand-made one except for the two `libxml2` objects that exist in two variants (`dict.o`, `hash.o`); the committed `linkset.json` is the validated list and is used if the script's output is missing. The image linked from the generated set runs (§9).
* The engine must be built natively first, once, on the same machine and NDK (the compilation database holds absolute paths).
* The first start after install interprets the 615 static initializers of the image; first frame about 0.9 s versus 0.15 s native. Performance work (mode lists for Skia rasterization, text shaping, decoders) has not started.
* X8 (`pthread`), E5 (pre-includes instead of fixing the sources) and the `.hidden`→`.protected` rewrite are workarounds with known better solutions (doc 35 §3).
* Only arm64 Android was built. x86-64 Android and the host (Linux) flavour of the engine were not tried.

## 8a. After rebasing `cbc-engine` onto a new master (checklist, learned on the v6 rebase)

1. Rebase in a throwaway branch (`git config rerere.enabled true`); keep the old tip as a backup branch. Squash the early C1 commits if they conflict with code master has since deleted. Expect conflicts in `engine.cpp` (per-file dependencies of `AddFile`d images, resolver also when `cbc_only`), the frame layout (`MakeFrameLayout` takes `savedRegCount`, `cKind`; `MethodAbiKind::C` in `ForEachManagedArg`, `ManagedArgCount`), CMake (master's `cbcengine_static`/`cbcengine_shared` layout; `CBC_PROFILER`; `log` on Android) and `cmake/cbcengine.exports`.
2. Anything master adds that calls the Cangjie runtime must be checked for standalone mode (no runtime): after the rebase `InitString` built string type info through `g_CJNativeInterfaceInstance` and every standalone binary segfaulted. `MetaInfo::HasCangjieRuntime()` guards it; the stubs in `test/mock`, `tools/dis`, `tools/isa-scan` need it too.
3. Regenerate `CBCOpcodes.h` from `isa_opcodes.h` and diff against the LLVM copy (it was identical on the v6 rebase).
4. Debug unit tests (≈2137, 337 skipped without the Cangjie assembler; the SDK assembler writes the old 57-byte header, so `cbc` cannot load Cangjie-assembled CBC: known, predates the rebase), then `cbc-stdlib-tests/run.sh` (6600 expected, torture 6532/6532). Run the stdlib tests right after the rebase: "all tests fail" means a standalone regression like item 2.
5. `./build.sh release x86_64 && ./build.sh release aarch64` here, then `build-keels-cbc.sh check compdb compile helpers engine link install` (the full compile is 5303 units). `install` copies `libkeels_android.so` and `libcbcengine.so` into `<sdk>/ui-engine/android/arm64-v8a/`; save the old ones first.
6. Device check (§4). Verify the APK carries the same hashes as the SDK (`unzip -p app-debug.apk lib/arm64-v8a/<lib> | sha256sum`), the phone is awake and unlocked (a locked phone gives a black screenshot), tap at the button and look for `Hello Keels` under tag `CJApp`.
7. The Cangjie runtime is not needed for C++-only CBC: the engine only looks up `CJ_CJThreadStackAddrGet` and `CJ_CJThreadStackBaseAddrGet` with `dlsym`, which the stock SDK runtime exports. The demo works with the stock `libcangjie-runtime.so`. Runtime interface v6 (`InitCJInterpreter` with `interpreter_bridge_init`) is only exercised when Cangjie-compiled CBC runs; nothing in the demo calls it.

## 9. Validation of the scripts

Run on 2026-12-03 in an empty work directory (`KEELS_WORK=/tmp/kw JOBS=20`), against the already built native tree of the engine (stage `native` itself was not repeated):

| Stage | Result |
|---|---|
| `check` | passed (it detects the T16 bug: it was run against the fixed toolchain only) |
| `patches` | the three patches reported "already applied" |
| `compdb` | 6 802 entries; link set 5 004 objects, 0 without a compile command (the hand-made one had the same count) |
| `compile` | 5 303 of 5 303 compiled, about 20 min |
| `helpers`, `engine` | built; `libcbcengine.so` release |
| `link` | `link rc=0`, 5 004 inputs, 5 min, `libkeels_cbc.so` 66 335 984 bytes (the hand-made link: 66 356 912, the difference is the two `libxml2` variants of §8) |
| `install` + `keels run` | the image from this directory was installed in the SDK and run on the phone: blue "Hello Keels" button, a tap logs `Hello Keels` from the Cangjie handler |

One bug found by the run and fixed: `link.sh` ended with `grep -c 'error:' link.log`, whose exit status is 1 when the count is 0, so the script reported failure after a successful link.


## 10. Files

`cbc-stdlib-tests/cjmp-engine/`: `build-keels-cbc.sh` (stages), `compile.py`, `link.sh`, `make_linkset.py`, `linkset.json` (validated link set), `native_data.c`, `dead_stubs.c`, `variadic-exports.modelist`, `patches/` (E1–E3, with README), `native-build/build_android_arm64.sh` (the native GN build driver).
