# 28 — AArch64 flavour plan (Android first)

> **Superseded in part by C2 (2026-11-30, see `29-c2-calls.md`):** `sret` is `x8` (`IR9`), HFAs and `__int128` follow AAPCS64 (29 §1).


Status (2026-11-30): **P0-P3 implemented for C and C++ shared libraries, verified on one Android 12 arm64 device;
P4 and part of W2/W3/W6 open.** See "Status after C2" below; the older per-phase notes are kept as history.

Status of the original text: plan. Delivers the AArch64 CBC flavour (roadmap item F1 in
`11-testing-and-roadmap.md` §3) for **Android arm64 only**, cross-compiled from an x86-64 Linux
host. AArch64 Linux (glibc) is deferred (§7). Design background: `01` §3 (calling convention
facts), `04` §2 (triples), `06` (backend), `13` (engine changes), `21` (aggregate ABI), `24`
(lld), `14` §13 and `10` §8 (install layout, `cbc.<host triple>`).

## 0. Scope and terms

A CBC *flavour* is the host ABI the `.cbc` runs on (`04` §2).

| Name | Clang spelling | Engine | libc |
|---|---|---|---|
| x86-64 Linux (done) | `--target=x86_64-unknown-linux-gnu -fcbc` | x86-64 Linux | glibc |
| **AArch64 Android (this plan)** | `--target=aarch64-linux-android23 -fcbc` | Android arm64 (builds at API 26 today, D1) | bionic |
| AArch64 Linux (deferred) | `--target=aarch64-unknown-linux-gnu -fcbc` | AArch64 Linux | glibc |

* Compile host (where clang/lld run): x86-64 Linux. Every AArch64 build is a cross-compile; the
  target headers and libs come from the **NDK sysroot**, so no extra sysroot has to be sourced.
* Module shape: Android apps load shared libraries, so only the **DSO** wrap path is in scope
  (no PIE `main`, no `libcbc-main.a` on Android).
* Code generation is plain AAPCS64; the engine uses `src/arch_os/aarch64_linux` for Android too
  (`src/arch_os/CMakeLists.txt`). Nothing in code generation is Android-specific, which is
  why the deferred AArch64 Linux flavour reuses W1 as is.

## 0.1 P0 status (plumbing, implemented, not yet built or run)

* Driver: `getTargetDirName` gives `cbc.aarch64-unknown-linux-android` for Android and keeps
  `cbc.aarch64-unknown-linux-gnu` for the deferred glibc flavour; `Linux::Linux` accepts
  `aarch64` + Android (AArch64 glibc is still rejected); Android picks
  `linux_android_aarch64_cjnative`. Test: `clang/test/Driver/cbc-android.cpp`.
* compiler-rt: `get_compiler_rt_target` strips the Android API level from the directory name.
* `llvm/tools/cbc-ld/CMakeLists.txt`: `CBC_FLAVORS`, `CBC_ANDROID_API`, `ANDROID_NDK_ROOT`; one
  `cbc_add_flavor` per flavour; Android builds crt/stub only (no `libcbc-main`, no x86 headers).
  Enabling it before P1 fails at the first compile (backend rejects AArch64).
* Scripts: `configure.sh <mode> [x86_64 aarch64]`; `build.sh <mode> [x86_64|aarch64]` where
  `aarch64` is Android (NDK discovery, `CBC_SYSROOT`, `CBC_ANDROID_API`, default 23);
  `configure-runtimes.sh` passes `CMAKE_SYSROOT` and `aarch64-linux-android23`; `build.sh` checks
  the compiler build was configured for the flavour.
* Not done in P0 (later phases): NDK sysroot use in the driver (W2.3), per-flavour crt header
  split (W3.1), anything in the backend.

## 0.2 P1 status (compile-only, in progress)

Verified with a dev build (`llc`, `clang`, `lld` built; lit: `llvm/test/CodeGen/CBC/aarch64-abi.ll`,
`aarch64-aggregates.ll`, `clang/test/Driver/cbc-android.cpp`, all passing):

* `CBCTargetMachine` accepts AArch64; `CC_CBC_A64` (IR1..IR8, FR0..FR7), tail register IR10,
  callee-saved IR11..IR13 + FR8..FR15, per-flavour preserved mask; `sret` is a plain first
  integer argument in both flavours (the engine does not flag C methods, so the `IR9` rule of
  `06` §5.1 is not used); HFAs of three or four members are demoted to a hidden sret pointer.
* `clang --target=aarch64-linux-android23 -fcbc -c` produces AAPCS64 IR (sret, `[2 x i64]`
  coercion, HFA structs, unsigned `char`), NEON disabled; `llc -march=cbc` generates code for it.

Found, not done:
* `long double` (binary128 by D5): `CBCRejectUnsupportedIR` rejects `long double/fp80/fp128`
  signatures and Sema warns "long double operations are not available in CBC code", so D5 needs
  the soft-float path enabled (reject lists, legalization, split `i128` arguments in
  `rejectUnsupportedArgs`) before it works.
* Variadics (done at IR/codegen level): `ExpandVariadics` has a `CBCAArch64` ABI
  (`llvm/lib/Transforms/IPO/ExpandVariadics.cpp`). A call packs the variadic arguments into one
  buffer laid out like the AAPCS64 stack-argument area (8-byte slots, 16 for 16-byte aligned
  types, composites larger than 16 bytes other than HFAs by reference); the va_list
  `{ __stack = buffer, __gr_top = null, __vr_top = null, __gr_offs = 0, __vr_offs = 0 }` makes
  clang's inline `va_arg` always take the on-stack path. The pass now picks the flavour from the
  module triple (before this, an AArch64 module silently got the x86-64 layout). Declarations
  keep the native variadic convention (AAPCS64 non-Apple passes variadic arguments like named
  ones). Test: `llvm/test/Transforms/ExpandVariadics/cbc-aarch64.ll`; variadic C compiles to a
  CBC object (`llc -march=cbc -filetype=obj`). Not run on the engine yet (P2).
* `llc` text output (`-filetype=asm`) cannot print branches (`operand lowering is not
  implemented yet`), so any test with control flow needs `-filetype=obj` (requires a `main`).
* Link, crt and run: P2.

## 1. State of the tree

* `Triple` parses `cbc_aarch64` / `CBCSubArch_aarch64`; lld maps it to `EM_AARCH64`
  (`lld/ELF/InputFiles.cpp:1799`) and names the entry `…aarch64…` (`lld/CBC/CBCWrap.cpp:51`).
* The LLVM build contains the AArch64 backend (`configure.sh`: `X86;AArch64`).
* Driver paths and install layout are per flavour (`getTargetDirName`, `cbc.<host triple>`);
  scripts take `[x86_64|aarch64]` (`cbc-env.sh`, `configure-runtimes.sh`, `build.sh`).
  **Today `aarch64` maps to `aarch64-unknown-linux-gnu`; P0 retargets it to Android** (D1).
* The engine has AArch64 trampolines and `abi.inc`, and builds for Android
  (`cbc-engine/build.py --target-os=android --target-arch=aarch64`, NDK, API 26).
* **Blocked today:** `CBCTargetMachine.cpp:31` (`isSupportedCBCTriple`) rejects AArch64;
  `Linux::Linux` (`Linux.cpp:228`) accepts only `x86_64` + Linux; `cbc-ld`'s CMake builds
  crt/stub/`libcbc-main` for x86-64 only; the Cangjie runtime dir for AArch64 is
  `linux_aarch64_cjnative` (`CBC.cpp:70`), wrong for Android.

## 2. Streams

### W1 — Backend (`llvm/lib/Target/CBC`) — the F1 core
1. Make `isSupportedCBCTriple` accept `CBCSubArch_aarch64` and `Triple::aarch64`; data layout
   `e-m:e-p:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128` (`04` §2.1).
2. `CBCCallingConv.td` / `CBCCallInfo.h`: per-sub-arch tables. Integer args `IR1..IR8`
   (x0–x7), `sret` in `IR9` (x8), tail register `IR10`, floats `FR0..FR7`, callee-saved
   `IR11–IR13`, `FR8–FR15` (`01` §3.3). Allocation order and `usedNonVolIRegMask` follow.
3. Aggregates (`21`): AAPCS64 rules — ≤16 bytes in registers (two registers), >16 bytes
   indirect, HFAs of 2–4 floating members in `FR`s. Native calls that return a second
   register or an HFA stay unsupported (the engine copies back one integer and one float
   result, `01` §3.1); keep the link-time rejection and extend it to HFA returns.
4. Variadics: AAPCS64 `va_list` struct (`__stack, __gr_top, __vr_top, __gr_offs, __vr_offs`),
   `VariadicABIInfo`, `ExpandVariadics` integration (`04` §10). Variadic args are passed like
   named ones (no `al`; E7 does not apply).
5. `CBCFrameLowering`, `CBCLowerByVal`, `CBCLowerSjLj`/`CBCLowerEH`: audit for x86 assumptions
   (the sub-arch appears in only `CBCTargetMachine`, `CBCSubtarget.h`, `CBCOpcodes.h`,
   `CBCRejectUnsupportedIR.cpp`, so the surface is small).
6. `CBCRejectUnsupportedIR`: keep rejecting `llvm.aarch64.neon.*` / `sve.*`. Atomics ≤ 64 bit.
7. Tests: `llc` tests for every ABI case; an **IR-level ABI-parity corpus** for both flavours
   (risk R22).

### W2 — Clang (front end and driver)
1. `TargetInfo` for the CBC-on-AArch64 type model: `char` unsigned, `wchar_t` unsigned int,
   `__int128`, `va_list` kind, `__aarch64__`/`__LP64__`/`__ANDROID__` macros, `__ARM_NEON`
   **undefined**, atomics ≤ 64 (existing guard at `InitPreprocessor.cpp`). `long double`
   **follows native** (D5): binary128, size/align 16; the x86-64 flavour keeps its policy (`09` §2).
2. Driver (`Linux.cpp`): allow `aarch64` + the Android environment in the CBC branch;
   `getTargetDirName` derives from arch **and** environment, giving
   `cbc.aarch64-unknown-linux-android` for Android (API level not part of the name, D1).
3. **Sysroot:** CBC mode currently takes the build host's `/usr/include`. For Android the driver
   must use the NDK sysroot (`--sysroot=<ndk>/toolchains/llvm/prebuilt/linux-x86_64/sysroot`,
   headers in `usr/include` and `usr/include/aarch64-linux-android`), never the host's headers.
   Include order: CBC resource headers → `include/P/c++/v1` → `include/c++/v1` → sysroot. The NDK
   sysroot also ships `usr/include/c++/v1`; it must come after ours (add a test).
4. Android specifics: API-level macro (`__ANDROID_API__`), default API 23 (the Cangjie SDK
   Android targets are `android23`), reject API < 21 (NDK r28 minimum); pick
   `CANGJIE_HOME/runtime/lib/linux_android_aarch64_cjnative` instead of
   `linux_aarch64_cjnative` (`CBC.cpp:70`).
5. Lit tests: driver `-###` tests (paths, order, errors), preprocessor `-dM -E` tests,
   unsupported-target diagnostics.

### W3 — Linker and crt (`lld/CBC`, `llvm/tools/cbc-ld`)
1. `cbc-ld/CMakeLists.txt`: replace the single `CBC_HOST_TRIPLE` by a flavour list
   (`CBC_FLAVORS`, default `x86_64-unknown-linux-gnu`; the Android entry needs
   `ANDROID_NDK_ROOT`). Build and install `crt-cbc.bc` and `cbc_can_catch_stub.bc` per flavour
   into `lib/P`, plus the per-flavour compat headers into `include/P`. `libcbc-main.a` is not
   built for Android. `crt/include/` is x86-specific (`immintrin.h`, …); split into
   `crt/include/x86_64` and `crt/include/aarch64` (the AArch64 shadow `arm_neon.h` must keep
   winning over the now-generated resource one).
2. Native calls: `CBCNativeLibc.def` and the native-call legalizer (`10` §5.4) need a per-libc
   list. bionic differs from glibc (`__errno` vs `__errno_location`, ctype tables, no
   `__isoc99_*` aliases, stdio objects, `long double` `…l` renames, `qsort_r`, 64-bit `stat`
   names). Generate the bionic list from the NDK stubs (`llvm-nm -D` on
   `sysroot/usr/lib/aarch64-linux-android/23/libc.so`, `libm.so`, `libdl.so`) instead of
   hand-editing.
3. DSO wrap path only (`CBCWrap`, `.init_array`, `-shared`); entry type name suffix per
   flavour (`$cbc.<prog>.arm64:Entry`, `04` §2). Reject non-`-shared` links for Android
   with a clear diagnostic.

### W4 — Runtimes (compiler-rt builtins, libc++, libc++abi)
1. `configure-runtimes.sh`: for the Android flavour pass `CMAKE_SYSROOT` / `--sysroot=` from
   the NDK and `-D__ANDROID_API__`-equivalent triple (`aarch64-linux-android23`); the real
   compile triple stays host-style + `-fcbc`, and the `cbc.<triple>` directories already work.
2. compiler-rt builtins: CBC uses generic C sources plus the soft-`tf` sources
   (`builtins/CMakeLists.txt:396`). With binary128 `long double` (D5) `__addtf3`, `__multf3`,
   `__extenddftf2`, `__fixtfdi`, the comparisons, … must all be present, and no AArch64-asm
   file may leak in.
3. libc++/libc++abi: `__config_site` per flavour (no threads, no pthread API, localization per
   bionic's locale support). Check `_LIBCPP_HAS_*` for bionic (musl macro off, bionic locale
   and `wchar` quirks) and that the shared generic headers stay valid (guard rail in `build.sh`).
4. `build.sh <mode> <flavour>`: flavours `x86_64` and `aarch64` (= Android arm64, API 23);
   required-files list per flavour (no `libcbc-main.a` for Android); `ANDROID_NDK_ROOT`
   with latest-NDK discovery as in `CJMP-Engine/build_android_arm64.sh`.

### W5 — Engine verification (`cbc-engine`)
E1–E6 and E8 verified on the AArch64 engine (E7 is x86-64 only, `11` F1). Run the
differential encoder test, loader test, `cbc/engine-ext/` and `cbc/engine-probe/` on an Android
emulator or device via `adb`. Confirm the AArch64 trampolines under bionic (TLS, `dlsym`,
W^X policies, `libcangjie-runtime` location).

### W6 — Cangjie / app integration
* `CANGJIE_HOME/runtime/lib/<dir>` selection (W2.4).
* **Engine library placement (D4, resolved).** Link time: copy the Android `libcbcengine.so`
  (from `cbc-engine`, `output/android_aarch64/`) into
  `runtime/lib/linux_android_aarch64_cjnative/` of the hotfix SDK, as the SDK already does for
  `linux_x86_64_cjnative`; document it in `cjmp-hotfix-toolchain/build.md`.
* App packaging: the wrapped `.so` and `libcbcengine.so` go into the app's `lib/arm64-v8a`
  alongside the Cangjie runtime libraries. That is a packaging step of whatever builds the app,
  not part of this compiler work; CJMP-Engine (`libkeels_android.so`) is only a neighbour in the
  same app.

## 3. Phasing and exit criteria

| Phase | Content | Exit criterion | Effort (weeks) |
|---|---|---|---|
| P0 | Plumbing: flavour `aarch64` retargeted to Android (`cbc.aarch64-unknown-linux-android`), NDK sysroot option in scripts and CMake; no behaviour change for x86-64 | x86-64 build/tests unchanged; `-###` tests for the Android paths | 0.5 |
| P1 | W1 + W2.1/2.2/2.5, compile-only: C source → `.cbc` object for Android; `llc` and IR ABI-parity tests | all M2 code-gen tests pass for AArch64 (compile only) | 3 |
| P2 | W2.3/2.4, W3, W5, W6 for C: link a DSO, run on an Android arm64 device | M2–M3 suites green on device | 2–3 |
| P3 | W4: builtins, libc++, libc++abi; EH | M4 (C++) suites green on device; C++ sample runs inside the CJMP app | 2 |
| P4 | M5 quality on AArch64; CI (Android emulator job) | benchmarks and CI green | 2 |

Roughly 10–11 engineer-weeks. P1 is the F1 estimate (4–6) minus runtimes, which F1 did not
count. P2 and the start of P3 can overlap with two people.

## 4. Testing and CI

* Lit: `llvm/test/CodeGen/CBC/AArch64/…`, `clang/test/Driver/cbc-android*.c`,
  `lld/test/CBC/aarch64/…`; IR-level ABI-parity corpus for both flavours.
* Execution: Android emulator or device with `adb`. The cross-compile job on the x86-64 runner
  needs the NDK (pin the version, as the other prebuilts).
* `cbc-stdlib-tests/run.sh`: parametrise by flavour (`--target`, sysroot, runner command, `adb`
  push and run).

## 5. Risks

| Id | Risk | Mitigation |
|---|---|---|
| A1 | HFA / two-register aggregate returns of native callees lose the second register (`01` §3.1) | reject at link time (already the policy), add AArch64 cases to the unsupported list |
| A2 | `long double` follows native (binary128). Layout matches native headers, but the engine copies only `d0..d7` (64-bit) at native calls, so a native call that takes or returns `long double` (`sinl`, `strtold`, `printf("%Lf")`) cannot work | reject such native calls at link time (same mechanism as HFA returns); CBC-to-CBC calls use the CBC ABI; add `long double` rows to the ABI-parity corpus |
| A3 | bionic symbol set varies with API level (23 baseline, engine at 26) | generate the list from the API 23 stubs; symbols newer than 23 are rejected at link time |
| A4 | the NDK's own `include/c++/v1` shadows ours | include-order test (W2.3) |
| A5 | AArch64 flavour designed but never executed (R22) | IR-level parity corpus from P1, early device tests in P2 |
| A6 | Android DSO shape and app lifecycle (init order, `dlopen`, no `main`) | DSO-only (D3), device tests in P2 |
| A7 | generated resource `arm_neon.h` (now built because AArch64 is enabled) vs the crt shadow | per-flavour crt header dirs; shadow stays first in the include order |
| A8 | CBC compiled against API 23 but the engine requires API 26 today | the 23 baseline only guarantees symbol availability; lowering the engine is a separate task |

## 6. Decisions

* **D1** (resolved) Android API level 23, one directory `cbc.aarch64-unknown-linux-android`
  (no API level in the name). Headers and libc++ compile at API 23 (the Cangjie SDK Android
  targets are `android23`); the driver rejects API < 21 (NDK r28 floor). CJMP-Engine
  (`build/build_plugins/config/aosp/sdk.gni`, 26; 29 in fusion mode) and `cbc-engine`
  (`build.py`, `android-26`) build at 26, so the run-time floor stays 26 until the engine is
  built lower (A8).
* **D2** (dropped) No AArch64 Linux header sysroot is needed while AArch64 Linux is deferred;
  Android uses the NDK sysroot.
* **D3** (resolved) Android is DSO-only: apps load shared libraries and cannot exec a PIE `main`
  from app storage.
* **D4** (resolved: option (a)) The hotfix SDK already fixes the convention
  (`/home/user/dev/hotfix-sdk/cangjie`, procedure in `cjmp-hotfix-toolchain/build.md` step 4):
  `libcbcengine.so` is installed into `runtime/lib/<target>_cjnative/` (today
  `linux_x86_64_cjnative`), and `tools/lib/libcbcengine.so` is only a symlink to the host
  flavour's copy (`../../runtime/lib/linux_x86_64_cjnative/libcbcengine.so`; same for
  `libcbcengine-helper.so`). The Android build follows it: copy
  `cbc-engine/output/android_aarch64/libcbcengine.so` into
  `runtime/lib/linux_android_aarch64_cjnative/` (the directory the driver adds for Android,
  W2.4); no driver change and no new search path. Note `build.md` step 4 only documents the
  `linux_*` outputs, so the Android copy step (output name and target directory) must be added
  there. The two engines are unrelated products: `cbc-engine` is the bytecode interpreter and
  builds `libcbcengine.so` (`build.py --target-os=android --target-arch=aarch64`); CJMP-Engine
  (the UI engine) plays no part.
* **D5** (resolved) `long double` follows native (binary128) on AArch64; see A2.
* **D6** (resolved) Hosting the toolchain on AArch64 is out of scope.

## 7. Deferred: AArch64 Linux (glibc)

Reuses W1, W2.1, the AArch64 half of W3.1 and W4.2/4.3. It would add: AArch64 glibc headers as
`--sysroot` (Debian `libc6-dev-arm64-cross`, a user-provided `CBC_AARCH64_LINUX_SYSROOT`, or
bundled headers), a glibc native symbol list, the PIE path with `libcbc-main.a` for AArch64,
the `linux_aarch64_cjnative` runtime directory, a QEMU or AArch64 runner, and a directory
`cbc.aarch64-unknown-linux-gnu`. Roughly 2–3 extra weeks.


## 8. Status after C2 (2026-11-30)

Done and verified (x86-64 host build, one Android 12 arm64 device, BTI-capable): P0, P1, P2 and P3 for DSOs: C and
C++ examples (EH, `setjmp`, atomics), 1611 of 1628 GCC-torture libraries (the 17 others fail natively too or need
GCC-only features), the complete AAPCS64 calling convention (`byval`, `__int128`, HFAs, `sret` in `x8`, HFA results in
`d0..d3`, variadics) with the ABI-parity corpus `cbc-stdlib-tests/abi-parity/run-android.sh`, the embedded and remote
CBC scenarios, no Cangjie runtime in the process. A1 is obsolete (HFA results work). A4 holds (the NDK `c++/v1` never
precedes ours, lit test in `cbc-android.cpp`).

Gaps found by investigation:

| Gap | State |
|---|---|
| W2.3 NDK sysroot | was missing (host `/usr/include` was used); the driver now finds the NDK (`ANDROID_NDK_ROOT`, `ANDROID_NDK_HOME`, newest NDK under `ANDROID_HOME` / `~/Android/Sdk`) or errors; lit test added (this commit, driver rebuilt and the three new RUN lines checked by hand) |
| W3.3 non-`-shared` link | now a driver error ("shared libraries only") instead of a host-linker failure |
| W3.1 per-flavour crt headers | open: `crt/include` still has the x86 headers (only `arm_neon.h` is AArch64) |
| W3.2 bionic symbol list / A3 | open and not investigated: there is no `CBCNativeLibc.def`; an unavailable bionic symbol is reported as `unresolved C symbol` when its caller first runs; no link-time check (declined for D14) |
| D5 / A2 `long double` | open: rejected on AArch64 (binary128 not implemented); tests using it are skipped |
| W5 scripted device tests | only `abi-parity/run-android.sh` is committed; the example, torture and standalone device runs were ad-hoc `adb` loops (a runner is still to be written) |
| P4 (CI, benchmarks, M5) | open |
| W6 Cangjie integration | open: the SDK copy of `libcbcengine.so` is now the C2 engine build (engine branch `cbc`, see §9); C++ CBC inside the CJMP app, a process with the Cangjie runtime and C++ CBC at once, and the stack border on cjthread stacks (R1) are untested |
| A8 API floor | engine builds at API 26, CBC at 23 |
| BTI | the wrap emits `bti c` entries but no BTI property note (not enforced) |
| Limits | a `float` HFA that must go on the stack is a compile error; native callees with more than 4095 stack bytes cannot be called |


## 9. Status 2026-12-01 (gap investigation, second pass)

Closed since §8 (device: Android 12 arm64, BTI-capable; host: x86-64):

| Gap | Result |
|---|---|
| BTI | the wrap carries the GNU BTI property note (module flag `branch-target-enforcement`); the loader function `__cbc_embed_load` also carries the function attribute so that `bti c` is emitted for the constructor ld.so calls indirectly. Verified: BTI-enforced host ELF runs on the device. |
| W3.2 bionic symbols / A3 | `cbc-stdlib-tests/check-bionic-symbols.sh` lists the native symbols that libc++, libc++abi and the builtins reference but bionic (API 23 stubs) does not export; the only output is CBC-internal `__cbc_fcb`. Not a link-time check (D14 stays declined). |
| W5 scripted device tests | `cbc-stdlib-tests/run-android.sh` (standalone scenarios, mixed process, examples, `TORTURE=1` torture with `android/torture-expected-failures.txt`): all pass, torture 1611/1628 with the 17 known non-CBC failures. |
| R1 (C++ CBC on a cjthread stack) | fixed: the engine asks the Cangjie runtime (`CJ_CJThreadStackAddrGet`/`CJ_CJThreadStackBaseAddrGet`) for the cjthread stack when `sp` is not on the OS thread stack, per entry. Test `standalone/main_mixed.c` (OS thread and cjthread) passes on x86 and on the device with the SDK's Android runtime. |
| Threads in CBC libc++ | enabled (`LIBCXX_ENABLE_THREADS`, pthread API; CBC function pointers are real trampolines, so `pthread_create`/`pthread_key_create` callbacks work). `std::thread`, `mutex`, `condition_variable`, `call_once`, `async`, thread-safe statics: `cxx/threads.cpp`. |
| `thread_local` | emulated TLS: `Options.EmulatedTLS`, the IR pass `CBCStripThreadLocalAddress` rewrites every access into `__emutls_get_address(&__emutls_v.x)` (the generic `LowerEmuTLS` runs too early and only creates the control objects), `-u __emutls_get_address`. compiler-rt's `emutls.c` is now part of the CBC builtins (hidden export) and, for CBC, keeps the per-thread array alive for one extra pthread-key round; libc++abi's `cxa_thread_atexit.cpp` is now built for CBC and always uses its portable fallback (`__CBC__`): bionic's `__cxa_thread_atexit_impl` aborts on a `__dso_handle` that is not inside a loaded ELF ("Couldn't find soinfo by dso_handle"). `__cxa_thread_atexit` is a hidden export of the wrap so that host code does not bind to the CBC copy. Tests `cxx/threads.cpp`, `cxx/thread_local.cpp`; x86 6528 passed, device only expected failures. |
| W3.1 crt headers | `arm_neon.h` is installed for the AArch64 flavour; the other crt headers are x86-specific and not used by AArch64 builds. |
| W6 SDK engine copy | replaced (2026-12-01) by the C2 engine Android build (engine branch `cbc`): the SDK's Android runtime is now 1.2.1 with interface v4, so the v2 runtime adapter (`rt_interface_adapter.*`, `cbc.rt.minimal`) is dropped. Verified on the device: standalone mode (mixed process); not verified: hosted mode (engine initialized by the 1.2.1 runtime through `interpreter_bridge_init`) |

Still open: D5 `long double` (rejected on AArch64); A8 API floor (engine API 26, CBC 23: on API 23–25 the engine does not load, a decision); engine built with BTI would need `bti` in its hand-written asm (the engine is currently not BTI-marked, so its pages are not guarded: fine); P4 (CI, benchmarks); unit tests of the engine (no gtest here); building the CJMP engine with CBC — see below.

### 9.1 CJMP-Engine (keels, Android arm64) as one CBC image — 2026-12-02 (second attempt, with docs 30–33)

First attempt (2026-12-01, before the native escape hatches): 5240 of 5289 translation units compiled, 49 could not (NEON, perlasm
`.S`, the ICU data blob, 6 sources with unported code), the link stopped at 20 undefined C++ symbols, `-DSKNX_NO_SIMD` and a
NEON-free preprocessor were needed.

Second attempt, same inputs (the 5303 Android compile commands of the GN build, `-fcbc --target=aarch64-linux-android26`, the NDK 28.2
sysroot, our libc++, no SIMD workarounds): **everything compiles, assembles and links into one CBC image**, `libkeels_cbc.so`, 89.6 MB, which
loads on the PLR-L29 phone: `dlopen` returns in 560 ms, the 615 static initializers have run in the interpreter and `JNI_OnLoad`
is exported. Link time about 2 minutes.

What the native escape hatches did for the port:
- NEON sources (libjpeg-turbo, libwebp, zlib SIMD, Skia) compile unchanged; 485 distinct functions fall back to native code
  (`-Rpass=cbc-native-fallback`): 255 `long double`/fp128 operations (mostly libc++ headers), the `llvm.aarch64.neon.*` intrinsics, 13 inline
  asm, 8 half/bfloat.
- The 14 `.S` files (OpenSSL perlasm, the ICU data blob) are native inputs of the link.
- API 26 is the engine's real floor (`mallopt`, `pthread_getname_np`, `getifaddrs`, ...); the first run at API 23 failed on 9 files, which
  is the A8 decision of this plan seen from the other side.

What had to change in the engine (CJMP-Engine working tree, uncommitted): `dimension.h` literal operators become raw templates (no `long
double` in dynamic initializers: a native initializer with exception handling is rejected, R1); `-DSKVM_JIT_WHEN_POSSIBLE` stays off; the
OpenSSL `.S` files get `.protected` instead of `.hidden` and the three data symbols they read (`OPENSSL_armcap_P`, ...) live in a plain native
object (`armcap.c` declares them `extern`); 17 C++ symbols that the native link drops with `--gc-sections` are stubbed; an empty `libpthread.a`
satisfies the `.deplibs` entry of the native part (Android has no libpthread); the link uses `libkeels_android.map` as `--version-script`.

What had to change in the toolchain (found by this port, each has a regression test in `cbc-stdlib-tests`):

| Bug / gap | Where | Test |
|---|---|---|
| `__attribute__((used))` variables: "CBC global is used outside a function" | `CBCLowerGlobals` (`llvm.used` lists) | `c/used-global.c` |
| template static data member: ctor list entry with associated data | `CBCLowerGlobals` | `cxx/ctor-assoc-data.cpp` |
| `setjmp` after a call: landing pad uses a value that no longer dominates; values defined before the setjmp | `CBCLowerSjLj` (buffer slot, demotion to stack) | `c/setjmp-after-call.c` |
| string/native address as PHI operand: helper call placed before the PHI | `CBCLowerGlobals` | `c/setjmp-after-call.c` |
| `sin`, `pow`, `exp`, `log`, ... nodes without a libcall rule ("cannot select fsin") | `CBCISelLowering` | `c/fp-libcalls.c` |
| incoming stack-argument pointer read from a physical register after the entry block was split | `CBCISelLowering` (`LowerFormalArguments`) | `c/call-stack-select.c` |
| native symbol with `STV_PROTECTED` visibility rejected as "hidden" | `lld/CBC/CBCNative.cpp` | the OpenSSL data case |
| vtables cloned into native code name bytecode functions without stubs | `CBCPartition` (`stubTargets`) | `native/l1_vtable.cpp` |
| constructor/destructor aliases (C1 -> C2) referenced from native code: undefined symbol at `dlopen` | `CBCPartition` | `native/l1_alias.cpp` |
| `--version-script` ignored: 96 000 exports, system libraries (`libhidlbase`) bound to our libc++ stubs and crashed | `CBCLink` (`local: *` hides the rest), `CBCWrap` (address-taken stubs are no longer exported by name) | `native/vs_lib.c` |
| the image writer put all methods in one hash bucket: every lookup scanned the whole method table, `dlopen` did not return in hours | `CBCFileWriter` (real buckets, the engine's name hash) | every image with 16 or more methods |
| debugging aid: `--cbc-save-native=<prefix>` writes the native part as `.ll` and `.o` | lld | |

Numbers: image 89.6 MB against 24.8 MB for the stripped native `libkeels_android.so` (no `--gc-sections` in the CBC link: every function of
every input is in the image; `.rodata` carries about 75 MB of bytecode and data); 2 681 exported symbols with the engine's version script.

Not done: running the engine (a CJMP app that loads this image and draws), frame time and start-up under the interpreter, native
prebuilts that this link did not include (`libvpx_assembly_arm.a`, ...), `--gc-sections` for the CBC link (smaller image, fewer functions to translate), the
`libcurl`/`libssl`/... shared libraries (still separate native libraries; the image reaches them by `dlsym`, they must be `DT_NEEDED`).
