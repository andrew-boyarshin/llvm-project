# 09 — Clang Support

This document specifies what clang does for CBC: how `-fcbc` selects the target, what is host and what is overlaid
in the front end, the code-generation rules (ABI, per-function attributes, module flags, exceptions), the Sema
diagnostics, the driver defaults, the headers CBC installs, and the clang tests. Paths are relative to
`llvm-project-upstream/clang` unless they start with another top-level directory. It does not repeat the policy
documents: the user interface and the flavours are in `26-cbc-as-native-flavor.md`, the per-function native/bytecode
choice (the `cbc` attribute, `-fcbc-mode-list`, the classifier) in `31-native-functions.md`, the link command line
in `24-lld-integration.md`.

Related: `26-cbc-as-native-flavor.md` (host triple + `-fcbc`, flavours), `31-native-functions.md` (modes,
classifier, diagnostics), `24-lld-integration.md` (the link job), `25-cbc-native-libraries.md` (what a link
produces), `06-backend.md` (calling-convention tables, aggregate placement), `08-exceptions-and-sjlj.md`,
`10-linker-and-runtime.md` (crt, runtime layout), `14-libcxx.md`.

## 1. Selection and the target model

### 1.1 `-fcbc` on the host triple

CBC is not a clang architecture. The only spelling is `-fcbc` (`-fno-cbc` negates it) on the host triple
(`--target=x86_64-unknown-linux-gnu -fcbc`, `--target=aarch64-linux-android23 -fcbc`); `--target=cbc_*` is the error
`err_drv_cbc_not_an_arch` (`lib/Driver/Driver.cpp`, `getToolChain`). `LangOptions::CBC` (`LANGOPT(CBC …)`) is set by
`-fcbc` and carried into cc1 by `Linux::addClangTargetOptions` (§4.1). The supported combinations are `x86_64` +
Linux and `aarch64` + Android (`Linux::Linux`); anything else is `err_drv_cbc_unsupported_target`; `-fopenmp` is
`err_drv_cbc_fopenmp`. User interface, flavours and what each product is: `26 §1.1`, `26 §4`, `25 §1.1`.

### 1.2 Host `TargetInfo`, overlaid

There is no `CBCTargetInfo` (no file under `lib/Basic/Targets` is CBC specific). The compilation uses the host's
`X86_64TargetInfo`/`AArch64leTargetInfo` unchanged, so the type model, struct layouts, `va_list`, `long double`,
`__int128`, bit-field rules and the host-header macros are exactly the host's: that is what makes host headers and
native libraries usable (`26 §2.1`). Everything CBC-specific is keyed on `LangOpts.CBC` and lives in these places:

| Place | What it does under `-fcbc` |
|---|---|
| `lib/Basic/TargetInfo.cpp` (`adjust`) | caps `MaxAtomicPromoteWidth` and `MaxAtomicInlineWidth` at 64 (the engine's atomics are at most 64 bits; 16-byte atomics become compiler-rt `__atomic_*` calls even where the host advertises `cx16`) |
| `lib/Frontend/InitPreprocessor.cpp` | the CBC macros (§1.3), `-fcbc-simd=portable` undefinitions |
| `lib/CodeGen/BackendUtil.cpp` | always creates the CBC `TargetMachine` (found in the target registry by name, without rewriting the host triple), with an empty CPU and feature string, so that `-c` bitcode, TTI and any `-S` use CBC and never the host's backend |
| `lib/CodeGen/CodeGenFunction.cpp`, `CodeGenModule.cpp` | per-function attributes and module flags (§3.4) |
| `lib/Sema/SemaCBC.cpp` and the call sites in `SemaDecl.cpp`, `SemaExpr.cpp`, `SemaStmtAsm.cpp`, `SemaDeclAttr.cpp` | the `cbc` attribute and the diagnostics (§2) |
| `lib/Driver/ToolChains/Linux.cpp`, `CBC.cpp` | the driver (§4) |

`Triple::cbc` still exists in LLVM (`llvm/lib/Target/CBC` is registered under that name, `26 §1.3`), but a clang
compilation never has it as its triple.

### 1.3 Predefined macros

Always defined under `-fcbc`: `__CBC__`, `__cbc__`, `__CBC_ENGINE_ABI__`, `__CBC_SHADOW_STACK__` (the last two are not
tested anywhere in the tree). The host's macros stay: `__x86_64__`, `__SSE2__`, `__SIZEOF_LONG_DOUBLE__ 16`,
`__LDBL_MANT_DIG__ 64` (x87) on x86-64; on AArch64 Android `__CHAR_UNSIGNED__`, `__WCHAR_UNSIGNED__`,
`__LDBL_MANT_DIG__ 113` (fp128), `__ARM_NEON`. `-fcbc-simd=portable` (cc1 `-fcbc-simd-portable`) additionally
undefines the vector feature macros: on x86-64 SSE3 and above, AVX*, FMA, F16C, BMI*, POPCNT, LZCNT, PCLMUL, AES,
SHA, VAES, GFNI (the SSE2 baseline stays, the ABI and libc headers need it); on AArch64 `__ARM_NEON*`, the
`__ARM_FEATURE_*` vector/crypto/SVE macros, and the driver adds `-target-feature -neon`. The default is `native`
(keep the macros; functions that use SIMD become native, `31-native-functions.md`). `__CBC_HOST_*` macros do not exist.

## 2. `long double`, inline asm, target builtins: Sema

`long double` is the host's (80-bit x87 on x86-64, fp128 on AArch64); there is no format-string check and no renaming
of `*l` library calls. A function that computes with it, contains inline asm or a target builtin, or has an
unsupported signature is classified native (`26 §3`, `31-native-functions.md`); the policy, with the
use/declaration table, is not repeated here. What clang adds is diagnostics, all in `lib/Sema/SemaCBC.cpp`, group
`-Wcbc-unsupported`, and only when **`-fcbc-fallback=error`** is given (without it these constructs are fine: the
function goes native), never in system headers, never inside a function that resolves to native by attribute,
mode list or `-fcbc-default-mode`:

| Warning | Where raised |
|---|---|
| `warn_cbc_long_double` ("'long double' operations are not available in CBC code") | floating literal, variable definition, function definition whose type involves `long double` (also `_Complex long double`, pointers and arrays of it), `va_arg` |
| `warn_cbc_inline_asm` | `asm` statements (`SemaStmtAsm.cpp`) |
| `warn_cbc_target_builtin` | calls to target builtins |
| `warn_cbc_target_attr` | `__attribute__((target(...)))` |

Mode errors independent of the fallback option: `err_cbc_mode_mismatch` (conflicting `cbc(...)` on redeclarations),
`err_cbc_always_inline_native` (an `always_inline` function that is `cbc(native)` and would be inlined into bytecode
or the reverse), `err_cbc_native_main` (`main` is the entry and cannot be native). The attribute's parsing
(`cbc(auto)` although `auto` is a keyword), `-fcbc-mode-list=`, `-fcbc-default-mode=` and the remark
`-Rcbc-native` (`remark_cbc_native`) are specified in `31 §2.2`–`§2.3`, `31 §3.4`, `31 §7`.

## 3. Code generation

### 3.1 ABI: the host's, unchanged

Clang has **no CBC-specific `ABIInfo` or `TargetCodeGenInfo`**. Because the triple is the host triple, `createTargetCodeGenInfo`
builds the host's (`X86_64TargetCodeGenInfo` with `X86AVXABILevel::None` for the baseline feature set;
`AArch64TargetCodeGenInfo` with AAPCS). All coercion and classification (`{i64, i64}`, `{double, double}`,
`byval`, `sret`, HFAs, `[2 x i64]` blocks on AArch64, `__int128`) and `va_arg` against the host `va_list` are the
host's. The backend then places what clang produced (`CC_CBC_X64`/`CC_CBC_A64` and the two-register result
convention, `06-backend.md`; the C2 contract, `01 §3.5`), and a C2 call to native code is an ordinary host C call.
The consequence is a rule:

> **The IR clang emits for a `-fcbc` compile must be byte-identical to the IR it emits for the same host triple
> without `-fcbc`** in everything that concerns calling conventions (types of parameters and results, `sret`,
> `byval`, coercions). Native code, CBC code and the engine's trampolines all assume the host classification; a CBC
> overlay of the ABI would silently break every native call that passes or returns a struct.

### 3.2 Native struct returns (`div_t`, `lldiv_t`)

The rule matters because a target without its own `ABIInfo` gets clang's `DefaultABIInfo`, which returns every
aggregate through a hidden `sret` pointer; `div(7, 3)` was once miscompiled that way. glibc's `div` returns
the 8-byte `div_t` (one INTEGER eightbyte: `quot` in the low half, `rem` in the high half) in `rax` and never writes
the slot, so the caller read garbage. With the host ABI the call is `i64 @div(i32, i32)`; `quot` is a truncate and
`rem` a shift of 32, operations the backend already selects. The same classification covers arguments (a native
function taking a `div_t` receives it in a register), CBC-to-CBC calls (one `ABIInfo` for both), and every other host
function returning a small aggregate (`ldiv`, `lldiv`: two eightbytes in `rax:rdx` = `IR1:IR2`; `struct timespec`
and larger stay `sret`/`byval` as on the host). Do not special-case `div` in the backend. On AArch64 Android a 16-byte
`{long, long}` is `[2 x i64]`.

Guards: `cbc-stdlib-tests/c/divt.c` (`div(7, 3)`, `div(-7, 3)`) and `cbc-stdlib-tests/abi-parity/run.sh`
(`run-android.sh`): about forty signatures (`S8` = `div_t`-shaped, `S16` = `lldiv`-shaped, HFAs, `__int128`, `byval`
aggregates, mixed int/float) called natively→CBC, CBC→native and CBC→CBC at `-O0` and `-O2` (`06-backend.md`, tests;
`01 §5.3`).

### 3.3 Exceptions and `unwind.h`

Personality functions stay `__gxx_personality_v0`/`__gcc_personality_v0`; clang emits ordinary
`invoke`/`landingpad`/`resume`, which `CBCLowerEH` interprets (`08-exceptions-and-sjlj.md` §5.5). `-fexceptions` and
`-fcxx-exceptions` keep their usual defaults; `-funwind-tables` is passed and irrelevant. `getSizeOfUnwindException`
is not overridden: the LP64 default of 32 bytes is what libc++abi's `cxa_exception.h` computes with the CBC
`unwind.h` (`llvm/tools/cbc-ld/crt/unwind.h`, installed to `include/cbc.<triple>/`, §5); that header must win over
the host's, which the driver ensures by adding the directory first (§4.1).

### 3.4 Per-function attributes, module flags, TU-wide flags

* Every function definition gets the attribute `"cbc"` and `"no-jump-tables"="true"` (`CodeGenFunction.cpp`): the
  backend refuses indirect branches. No `-fno-jump-tables` is passed TU-wide.
* Stack protector attributes (`ssp*`) are omitted (`CodeGenModule::StackProtectorAttribute`): the backend has no
  lowering. An explicit `-fstack-protector*` is accepted and has no effect.
* Each function gets `"cbc-mode"` (`bytecode`/`native`/`auto`) and `"cbc-mode-origin"` from the resolver
  (`clang/lib/AST/CBCModeResolver.cpp`); declarations without a body are listed in the named metadata
  `cbc.mode.decls` (`31 §2.4`).
* Module flag `!{i32 1, !"CBC", i32 1}` (merge behaviour Error) marks bitcode compiled with `-fcbc`; the flavour is the
  module triple (`26 §2.2`). With `-fcbc-fallback=error` there is also `"cbc-fallback-error"` (Max).
* TU-wide cc1 options added by the driver: `-femulated-tls` (TLS through `__emutls_get_address`, `10-linker-and-runtime.md`),
  `-fno-common`, and `-fvisibility=hidden` unless the command line has a `-fvisibility=` (§4.1).

### 3.5 Inline assembly and asm labels

Inline asm is not rejected by clang under `-fcbc`: the function that contains it is compiled to host code
(`31-native-functions.md`), or with `-fcbc-fallback=error` diagnosed (§2). Symbol renaming through asm labels
(`extern int stat(...) __asm__("stat64")`, used by glibc headers) is not inline asm and changes only the IR symbol name.

## 4. Driver

### 4.1 The Linux tool chain under `-fcbc`

There is no separate CBC tool chain class: `Linux` (`lib/Driver/ToolChains/Linux.cpp`) has a `CBCMode` flag, and the
link job is `tools::cbc::Linker` (`ToolChains/CBC.cpp`, program `ld.lld`), returned by `Linux::buildLinker`. What it
changes:

| Aspect | Behaviour under `-fcbc` (as implemented) |
|---|---|
| cc1 options (`addClangTargetOptions`) | `-fcbc`; every `-fcbc-mode-list=` and `-fcbc-default-mode=`; `-femulated-tls`; `-fno-common`; `-fvisibility=hidden` **unless** the command line contains `-fvisibility=` (a DSO's exports are opt-in with `visibility("default")`, for shared libraries and PIE alike); `-fcbc-simd-portable` (+ `-target-feature -neon` on AArch64) for `-fcbc-simd=portable` (default `native`); `-fcbc-fallback-error` for `-fcbc-fallback=error` |
| LTO | always full: `-c` writes bitcode (`-flto=full -flto-unit` in cc1); `-fno-lto` is `err_drv_unsupported_opt` ("separate CBC code generation is not supported", `10 §Appendix A`) |
| PIC / PIE | `isPICDefault`, `isPIEDefault` are false; the PIE of an executable is built by the wrap (`25 §1.1`) |
| C++ library | libc++ only (`-stdlib=` anything else is an error); headers `include/cbc.<triple>/c++/v1` then `include/c++/v1` (`__config_site`) |
| C headers | `<prefix>/include/cbc.<triple>` is added as a system include in front of the resource directory and the system headers (§5) |
| sysroot (Android) | with no `--sysroot`, the NDK sysroot of `ANDROID_NDK_ROOT`/`ANDROID_NDK_HOME`, else the newest NDK under `ANDROID_HOME`/`ANDROID_SDK_ROOT`/`~/Android/Sdk`; none found is `err_drv_cbc_android_no_ndk` (never the host's `/usr/include`) |
| default linker | `ld.lld`; `-fuse-ld=` naming another linker is an error |
| assembler inputs | `-fcbc -c x.s` is an ordinary `-cc1as` object, not an LTO action (`30 §2.1`) |

### 4.2 The link job

`Linker::ConstructJob` builds the `ld.lld --cbc …` command line (crt, library search paths per flavour,
`-lc++ -lc++abi` or the stub, compiler-rt builtins, `-u __emutls_get_address`, forwarding of `-z`, `-rdynamic`, `-s`,
`-u`, `-fcbc-fallback=`, `-fcbc-mode-list=`, `-Rcbc-native`, `-Wno-cbc-native-hot`): specified in
`24 §2`. Driver-level checks that it makes: `CANGJIE_HOME` must be set
(`err_drv_cbc_missing_cangjie_home`; it supplies `$CANGJIE_HOME/tools/lib` and the Cangjie runtime directory for the
flavour); on Android a link without `-shared` is `err_drv_cbc_android_shared_only`; `-static`, `-static-pie` and (for
executables) `-no-pie` are unsupported-option errors; on Android the NDK's `libclang_rt.builtins-aarch64-android.a` is
passed as `--cbc-host-builtins=` (`30 §3.3`). A C link (no libc++) adds `cbc_can_catch_stub.bc`
(`08-exceptions-and-sjlj.md` §5.5).

### 4.3 What the driver does not do

The driver does not run programs: a CBC product is a host ELF (a PIE executable or a shared object with the engine
loading the embedded image) that is run like any other program, with `libcbcengine.so` on the loader path
(`25 §1.1`). It does not define or undefine `_FORTIFY_SOURCE`, does not pass `-fno-signed-char` (the AArch64 Android host
ABI already has unsigned `char`), and has no CBC-specific handling of `-g` or frame-pointer options (what the backend keeps of debug information is not re-verified).

## 5. Headers

CBC installs, per flavour, `<prefix>/include/cbc.<triple>/` (`llvm/tools/cbc-ld/CMakeLists.txt`):

| File | Purpose |
|---|---|
| `unwind.h` | the 32-byte LP64 `_Unwind_Exception` and enums that `cxa_exception.h` includes (`08-exceptions-and-sjlj.md` §5); both flavours |
| `bits/floatn.h` | x86-64 only: glibc's version turns `__HAVE_FLOAT128` on because the target defines `__x86_64__` and then uses a machine mode the backend rejects; this one sets `__HAVE_FLOAT128`/`__HAVE_DISTINCT_FLOAT128` to 0 and includes `bits/floatn-common.h` (`26 §3.3`) |
| `c++/v1/__config_site`, `module.modulemap` | libc++'s per-flavour configuration (`14-libcxx.md`) |

SIMD intrinsic headers are the real ones (the SIMD policy is `-fcbc-simd`, `26 §2.4`); there are no wrappers for
`setjmp.h`, `pthread.h`, `stdlib.h`, `signal.h` or `stdc-predef.h`, and no `__CBC_STRICT_LIBC__` mode. Unsupported libc
behaviour is handled by the link (`10-linker-and-runtime.md`, `25-cbc-native-libraries.md`), not by headers.

## 6. Tests (`clang/test`)

| Test | Checks |
|---|---|
| `Driver/cbc-android.cpp` | `-###` only: link line per flavour (crt, `-L` directories, `--cbc`, `-shared`), the C++ include order, `--sysroot`/NDK discovery and the NDK errors, the shared-only error, `aarch64-unknown-linux-gnu` rejected, x86-64 link line (its header comment about "code generation not implemented" is stale) |
| `Driver/cbc-simd.c` | `-fcbc-simd=` native/portable: `-fcbc-simd-portable`, `-neon` |
| `Driver/cbc-asm.s` | an assembly input with `-fcbc` is `-cc1as`, no `-flto`, no bitcode |
| `Preprocessor/cbc-aarch64-no-neon.c` | the AArch64 vector macros are undefined with `-fcbc-simd=portable`, defined natively |
| `Sema/cbc-attr.c`, `cbc-attr-list.c`, `cbc-attr-nocbc.c` | the `cbc` attribute, the mode list and `-fcbc-fallback-error` diagnostics (`31-native-functions.md`) |
| `CodeGen/cbc-mode.c`, `cbc-classify.c`, `cbc-remark.c` | `cbc-mode` attributes, the level-2 classifier at `-O0`/`-O2`, `-Rcbc-native` |

End to end: `cbc-stdlib-tests/run.sh` (C, C++, GCC torture), `abi-parity/` (§3.2), `native/`, `standalone/`
(`11-testing-and-roadmap.md`).

## 7. Open items and potential improvements

| Item | Estimate / reason |
|---|---|
| Driver tests for the defaults of §4.1 that no test pins: `-fvisibility=hidden` unless given, `-femulated-tls`, `-fno-common`, `-fno-lto` / `-static` / `-no-pie` / `-fuse-ld=` errors, include-directory order, `-fcbc-default-mode=` forwarding | small (`-###` + FileCheck) |
| A `CodeGen` test that pins §3.1: the IR of `div_t`/`lldiv_t`/`S16` returns and parameters is identical with and without `-fcbc` | small |
| Explicit `-fcommon` together with `-fcbc` (the driver appends `-fno-common`; whether the user's flag wins or conflicts is not diagnosed) | not re-verified; small |
| `-g` under `-fcbc`: what debug information survives is not documented | not re-verified |
| `__CBC_ENGINE_ABI__` and `__CBC_SHADOW_STACK__` are defined and have no consumer | remove or document a consumer |
| AArch64 Linux (glibc), Darwin, 32-bit, Windows: `err_drv_cbc_unsupported_target` | out of scope (`26 §8`) |
