# 26 — CBC as a flavour of the host target: `-fcbc`, x86-64 Linux, AArch64 Android

CBC is not a clang architecture. A CBC program is compiled for the **host triple** with the option `-fcbc`
(`--target=x86_64-unknown-linux-gnu -fcbc`, `--target=aarch64-linux-android23 -fcbc`). The IR keeps the host triple and the
host data layout; a module flag marks it as CBC; `ld.lld --cbc` builds the CBC image from it. This document specifies

* how the user selects CBC and what `-fcbc` changes in the driver and in clang (§1, §2),
* the `long double` / `__float128` / `_Float16` policy (§3),
* the two supported flavours, x86-64 Linux and AArch64 Android: what is common, what differs (§4), how they are built and
  installed (§5), the engine side (§6), what is verified where and how to run it (§7), and the deferred flavours (§8).

It does not specify the link (`24-lld-integration.md`), the wrap/launcher products and trampolines
(`25-cbc-native-libraries.md`), the per-function native/bytecode choice and the fallback predicate
(`31-native-functions.md`), the CBC calling convention itself (`01-cbc-platform-facts.md`) or the runtimes
(`10-linker-and-runtime.md`, `14-libcxx.md`).

Related: `04-architecture.md` §2 (targets), `09-clang.md` (clang support), `24 §2` (the link job),
`25 §1.1` (products), `31-native-functions.md` (native functions), `10 §6`
(runtime build), `13-engine-changes.md` (engine side).

## 1. Selecting CBC

### 1.1 User interface

```
clang   --target=x86_64-unknown-linux-gnu -fcbc -c foo.c -o foo.o          # host-triple bitcode, module flag "CBC"
clang   --target=x86_64-unknown-linux-gnu -fcbc foo.c -o a.out             # ld.lld --cbc: host PIE, CBC embedded
clang   --target=x86_64-unknown-linux-gnu -fcbc -shared -fPIC foo.c -o libfoo.so
clang++ --target=aarch64-linux-android23 -fcbc -shared -fPIC foo.cpp -o libfoo.so   # Android: shared libraries only
```

* The only spelling is `-fcbc` (`-fno-cbc` negates it) on the host triple. `--target=cbc_x86_64-…` / `cbc_aarch64-…` is
  rejected by the driver (`err_drv_cbc_not_an_arch`, `clang/lib/Driver/Driver.cpp`).
* Supported combinations (`Linux::Linux`, `clang/lib/Driver/ToolChains/Linux.cpp`): `x86_64` + Linux, and `aarch64` +
  Android. Anything else (`aarch64-unknown-linux-gnu`, Darwin, Windows, 32-bit) is `err_drv_cbc_unsupported_target`.
  `-fopenmp` with `-fcbc` is an error (no OpenMP runtime, also none for native functions).
* The product is chosen by the link, not by an option (`25 §1.1`): `-shared` gives an ELF DSO with the
  CBC image embedded, otherwise a host PIE that runs `main` through `libcbc-main`; `-o x.cbc` is an error. On Android a link
  without `-shared` is a driver error (`err_drv_cbc_android_shared_only`): apps cannot exec a program from their storage.
* `CANGJIE_HOME` is required at link time (`err_drv_cbc_missing_cangjie_home`): the link adds
  `$CANGJIE_HOME/tools/lib` and `$CANGJIE_HOME/runtime/lib/<dir>` to the library search path for `libcbcengine`, where `<dir>`
  is `linux_x86_64_cjnative` or `linux_android_aarch64_cjnative`.
* CMake and autotools see an ordinary `x86_64-linux-gnu` / `aarch64-linux-android` target; `-fcbc` is a compile and link
  flag. The libc++, libc++abi and compiler-rt runtimes are built the same way (`10 §6`).

### 1.2 What `-fcbc` does in the driver

Implemented in `Linux::addClangTargetOptions` and the neighbouring `Linux` overrides (the link job comes from the Linux tool
chain: `Linux::buildLinker` returns `tools::cbc::Linker`, `clang/lib/Driver/ToolChains/CBC.cpp`; there is no `CBCToolChain`).

| Aspect | Behaviour under `-fcbc` |
|---|---|
| cc1 | `-fcbc`, `-femulated-tls`, `-fno-common`, and `-fvisibility=hidden` unless the command line has a `-fvisibility=` (the exports of a DSO are opt-in, `__attribute__((visibility("default")))` or `-fvisibility=default`) |
| output of `-c` | LTO is always full: `-c` writes bitcode; `-fno-lto` is an error (`err_drv_unsupported_opt`: separate CBC code generation is not supported, `10 §Appendix A`) |
| PIC / PIE | not defaults (`isPICDefault`, `isPIEDefault` are false); the PIE of an executable is produced by the wrap; `-no-pie` (when not `-shared`), `-static` and `-static-pie` are errors, `-fuse-ld=` other than lld is an error |
| link job | `ld.lld --cbc` first on the line, `-shared` if given, `--crt <prefix>/lib/cbc.<triple>/crt-cbc.bc`, `--no-native-validation`, `-u __emutls_get_address`, `-L` for the CBC libraries, `-lc++ -lc++abi` (or `cbc_can_catch_stub.bc` for C), `libclang_rt.builtins.a` of the flavour; forwards `-z`, `--export-dynamic`, `-s`, `-u`, `-fcbc-fallback=`, `-fcbc-mode-list=` and the remark options (`24 §2`, `24 §2`) |
| C++ library | libc++ only (`-stdlib=` other than `libc++` is an error), headers from `include/<cbc.triple>/c++/v1` then `include/c++/v1` |
| headers | `include/<cbc.triple>` (CBC `unwind.h`, and `bits/floatn.h` on x86-64) in front of the resource and system headers |
| host builtins | on Android the driver adds `--cbc-host-builtins=<NDK libclang_rt.builtins-aarch64-android.a>` so that fp128 and atomic libcalls of native code resolve (`30 §3.3`) |

Options of the CBC feature (all with `-fcbc` only):

| Option | Values | Default | Meaning |
|---|---|---|---|
| `-fcbc-fallback=` | `native`, `error` | `native` | functions CBC cannot represent are compiled to host code, or rejected (also sets module flag `cbc-fallback-error`) |
| `-fcbc-simd=` | `native`, `portable` | `native` on both flavours | `portable` undefines the SIMD feature macros (§2.4) |
| `-fcbc-mode-list=<file>` | file | none | per-function mode assignments; `-fcbc-default-mode=` (`bytecode`, `native`, `auto`) sets the default |

The three options and the attribute `__attribute__((cbc(native|bytecode|auto)))` are specified in `31-native-functions.md`
(`31 §2.5`, `31 §2.2`); this document only records what they imply for the host target.

### 1.3 Why `llvm/lib/Target/CBC` stays

LLVM cannot attach a second ISA to `ArchType::x86_64` or `aarch64`: `TargetRegistry::lookupTarget(triple)` returns exactly one
backend per architecture, and CBC bytecode is a different ISA (a virtual register file that mirrors the host C ABI, not an X86
subtarget, code model or ABI). Hence

* the backend is registered as target `cbc` (`CBCTargetInfo.cpp`, `RegisterTarget<Triple::cbc>`) and is **constructed by
  name**: clang's `BackendUtil.cpp` (TTI at `-c`), lld (`findCBCTarget` in `lld/CBC/CBCLink.cpp`) and `llc -march=cbc` ask the
  registry for `"cbc"` and pass the **host** triple; `CBCTargetMachine` accepts `x86_64` / `aarch64` host triples and the
  private `cbc_x86_64` / `cbc_aarch64` ones (`isSupportedCBCTriple`) and forces the CBC object format internally
  (`makeCBCMachineTriple`) so that the AsmPrinter uses `CBCStreamer`;
* `Triple::cbc` (with `CBCSubArch_x86_64`, `CBCSubArch_aarch64`) and the `CBC` object format remain as private spellings for
  `llc` tests (`llc -mtriple=cbc_aarch64-unknown-linux-android`) and for the variadic lowering; clang never emits them and
  users never type them;
* the safety rail the old architecture provided (an ordinary `ld.lld` or `llc` cannot silently run X86 ISel on CBC IR) is the
  module flag (§2.2).

Rejected spellings, which someone would otherwise propose again: an object-format or environment suffix
(`x86_64-unknown-linux-gnu-cbc`, `…-gnucbc`: `llc`/clang still select X86 by architecture, and a fourth component breaks
`*-*-linux-gnu` matching in autotools); a driver that rewrites `-fcbc` to a private `cbc_*` triple and keeps a hand-copied
`TargetInfo` (the copy drifts from `X86_64ABIInfo`, and mixed native/bytecode functions in one TU would be two
architectures); CUDA-style double preprocessing (`__SSE2__` true only in native functions: it doubles compile time and
Sema already rejects the builtins inside bytecode functions).

## 2. The clang overlay on the host target

`-fcbc` is a `LangOptions` bit (`LANGOPT(CBC)`, plus `CBCSimdPortable`, `CBCFallbackError`), not an architecture. The host
`TargetInfo` (`X86_64TargetInfo`, `AArch64leTargetInfo`) and the host `ABIInfo` are used unmodified; there is no CBC copy of
the ABI to keep in sync. Everything below is a small overlay.

### 2.1 What is host and what is overlaid

| Concern | Under `-fcbc` |
|---|---|
| ABI, type sizes and alignments, `va_list`, `max_align_t`, record layout, data layout string | host, unmodified (the calling convention of CBC *functions* is a backend matter, §4.2) |
| Host identity macros (`__x86_64__`, `__aarch64__`, `__linux__`, `__ANDROID__`, `__SSE2__`, `__ARM_NEON`, …) | host, unmodified; with `-fcbc-simd=portable` the feature macros of §2.4 are removed |
| `__CBC__`, `__cbc__`, `__CBC_ENGINE_ABI__`, `__CBC_SHADOW_STACK__` | defined in `InitializePredefinedMacros` (`clang/lib/Frontend/InitPreprocessor.cpp`) |
| Atomics | `MaxAtomicPromoteWidth` and `MaxAtomicInlineWidth` are capped at 64 bits (`clang/lib/Basic/TargetInfo.cpp`): the engine has no 16-byte atomics, so those become `__atomic_*` libcalls (compiler-rt) |
| Inline asm, target builtins, `target("…")` attributes | host rules; a function that uses them is classified native (§2.5, `31-native-functions.md`) |
| Stack protector | the `ssp*` attributes are not emitted (`CodeGenModule::StackProtectorAttribute`), whatever `-fstack-protector*` says |
| Jump tables, vectorizers | per function, via the function attributes of §2.3 |
| `-fopenmp` | error |
| `-femulated-tls`, `-fno-common`, default hidden visibility | the driver passes them (§1.2). `thread_local` accesses are lowered to `__emutls_get_address` by the CBC pipeline (`CBCStripThreadLocalAddress`, `Options.EmulatedTLS` of the lld-constructed target machine), `07-ir-passes.md`; `-fno-common` because commons are not addressable in the image before link |
| `_FORTIFY_SOURCE` | not touched: the platform default applies. A `__memcpy_chk` etc. is an ordinary native call |

### 2.2 The module flag `"CBC"`

Every module compiled with `-fcbc` carries `!{i32 1, !"CBC", i32 1}` (merge behaviour `Error`,
`llvm::CBCModuleFlagKey`, `llvm/include/llvm/TargetParser/CBCABI.h`; `clang/lib/CodeGen/CodeGenModule.cpp`). The **presence**
of the key marks CBC bitcode; the value carries nothing. The ABI flavour is the **module target triple** (the host triple),
which is not rewritten. With `-fcbc-fallback=error` the module also carries `"cbc-fallback-error"` (behaviour `Max`).

| Consumer | Behaviour |
|---|---|
| `ld.lld --cbc` | every bitcode input must have the key, else `'<file>' was not compiled with -fcbc (missing CBC module flag)`; all inputs must have the same triple (`bitcode triple mismatch`), so the flavour of a link is the triple of its inputs; the composite module is seeded with the key (`lld/CBC/CBCLink.cpp`) |
| `ld.lld` without `--cbc` | an input with the key is an error: `CBC bitcode '<file>' cannot be linked without --cbc` (`lld/ELF/Driver.cpp`) |
| `llc` | CBC-flagged bitcode without `-march=cbc` is an error (`llvm/tools/llc/lib/llcdriver.cpp`); with `-march=cbc` the CBC target machine is built from the module's host triple |
| `opt` | ordinary IR; the flag is ignored |
| `ExpandVariadics` | selects the CBC `va_list` lowering from the flag (or a leftover `Triple::cbc`), and the AArch64 or x86-64 variant from the triple arch |

A TU compiled without `-fcbc` and pulled into a CBC link is therefore an error at link time, not a silently native object.
Behaviour `Error` is sufficient (a `Require` merge with an ABI string was considered): lld checks the key on every input
itself, and the triple check covers the flavour.

### 2.3 Per-function attributes

`CodeGenFunction` marks every function of an `-fcbc` TU with the attribute `"cbc"` and `"no-jump-tables"="true"`
(`clang/lib/CodeGen/CodeGenFunction.cpp`); these replace the old TU-wide `-fno-jump-tables`.

* `"cbc"` makes `LoopVectorize` and `SLPVectorizer` skip the function (`llvm/lib/Transforms/Vectorize/`), so that the
  host TTI at `clang -c -O2` does not plant `<4 x float>` code in bytecode functions. `-fno-vectorize` is **not** passed, because native functions of the same TU should be vectorized.
* At link the partition (`31-native-functions.md`) splits the module into the bytecode part C and the native part N
  **before** the O2 pipelines; on N the attributes `"cbc"` and `"no-jump-tables"` are removed (`lld/CBC/CBCPartition.cpp`),
  so native functions get host defaults (jump tables, vectorization); C is optimized with the CBC target machine.
* Portable `vector_size` code stays legal in bytecode functions: ISel scalarizes generic vector IR; target intrinsics do not
  (they make the function native).

### 2.4 SIMD headers and macros

The real `<immintrin.h>`, `<arm_neon.h>`, `<cpuid.h>` are visible; there are no `#error` wrappers. Using their intrinsics
in a function makes that function native (Level 2 fallback, `31-native-functions.md`); it is not a compile error unless
`-fcbc-fallback=error`.

* `-fcbc-simd=native` (default on both flavours): the host SIMD macros stay defined, so SIMD code paths compile and their
  functions fall back to host code. Measured on the device, a NEON helper as a native function is about 20x faster than the
  interpreted scalar fallback (`31 §6.2`).
* `-fcbc-simd=portable`: x86-64 undefines `__SSE3__` … `__AVX512*__`, `__FMA__`, `__BMI*__`, `__AES__`, … (the SysV baseline
  MMX/SSE/SSE2 stays: the ABI and libc headers need it; `-mno-sse2` is never passed); AArch64 undefines `__ARM_NEON`,
  `__ARM_NEON_FP`, `__ARM_FEATURE_*` and additionally passes `-target-feature -neon`. Portable code (Skia, libjpeg-turbo)
  then selects its scalar paths. Both effects are macro-only on x86-64 (`target-features` are not changed).

### 2.5 Diagnostics

With the default `-fcbc-fallback=native` there is no front-end diagnostic for constructs CBC cannot represent: the function
is compiled as host code, and `-Rpass=cbc-native-fallback` / `-Rcbc-native` name each one (`31 §7`).
With `-fcbc-fallback=error`, Sema warns (group `CBCUnsupported`, `clang/lib/Sema/SemaCBC.cpp`) in user code that is not
in a system header and not in a native-mode function: `long double` operations, inline assembly, target builtins, `target`
attributes (`warn_cbc_long_double`, `warn_cbc_inline_asm`, `warn_cbc_target_builtin`, `warn_cbc_target_attr`), and lld then
rejects the function at link. The backend predicate `cbcFunctionNeedsNative` is the hard gate (it sees what Sema did not,
e.g. code from templates or macros). Attribute errors: `err_cbc_native_main` (`main` cannot be native),
`err_cbc_mode_mismatch`, `err_cbc_always_inline_native`.

## 3. `long double`, `__float128`, `_Float16`

### 3.1 Policy as implemented

**The type is the host's.** `long double` is not remapped to `double`; `sizeof(long double)`, `alignof`, `LDBL_MANT_DIG`,
`max_align_t`, `va_list` layout and the mangling are those of the host `TargetInfo`, so CBC code agrees with every native
library of the process (`printf("%Lf")`, `strtold`, `numeric_limits<long double>` of native C++ code). There is no
`long double` rename table (`sinl` is an ordinary native call whose argument is passed in the host ABI by whoever can pass
it) and no `-mlong-double-64`: it would restore a second ABI that only looks convenient because the ISA has `f32`/`f64` only.

**CBC bytecode cannot compute with `x86_fp80`, `fp128`, `ppc_fp128`, `half` or `bfloat`.** The bytecode ISA has `f32`/`f64`
(`02-isa-encoding.md`). What happens to code that needs them:

| Construct | Result |
|---|---|
| a function with an instruction whose type or operand is `fp80`/`fp128`/`half`/`bfloat` (arithmetic, conversion, load/store of the value), or with such a type in its own signature | the function is compiled as **host code** (Level 2 fallback, `FPType` / `HalfType` / `FPSignature` in `llvm/lib/Target/CBC/CBCUnsupported.cpp`); `-Rpass=cbc-native-fallback` names the reason |
| a bytecode call of a *declaration* whose signature passes or returns such a type (`sinl`, `strtold`) | the caller becomes native too (`31 §5.10`); a bytecode function that is not allowed to be native (`main`, `__cbc_*`) is a link error naming the construct |
| `long double`/fp128 **globals**, struct members, `sizeof`, `alignof`, `_Generic`, header declarations of `sinl`, `numeric_limits<long double>` | fine: data are plain bytes in the image, only operations matter (`CBCRejectUnsupportedIR`, `CBCLowerGlobals`) |
| `__float128` and `_Float16` | the same as above: operations make the function native; `cbc-stdlib-tests/native/auto_fp.c` covers `long double`, `_Float16` helpers on both flavours and `__float128` on x86-64 |
| a bytecode function that still has such an operation after optimization and cannot be made native | link error `unsupported …` naming the construct; constant `long double` arithmetic is usually folded before this |
| `-fcbc-fallback=error` | Sema warnings (§2.5) and a link error instead of the fallback |

`bits/floatn.h` (x86-64 flavour only, `llvm/tools/cbc-ld/crt/include/bits/floatn.h`, installed in `include/cbc.<triple>/bits`)
switches `__HAVE_FLOAT128` off for glibc, so that the system headers do not declare `_Float128` functions in terms of a
machine mode the CBC backend rejects; `__float128` as a type stays available to native functions.

### 3.2 The host's `long double` per flavour

| Flavour | `long double` | `LDBL_MANT_DIG` | Bytecode |
|---|---|---|---|
| x86-64 Linux | x87 80-bit in 16 bytes, alignment 16 | 64 | functions that compute with it are native |
| AArch64 Android | IEEE binary128, 16 bytes, alignment 16 | 113 | same |
| a host where `long double` is bit-identical to `double` (AArch64 Darwin, MSVC) | `double` in IR | 53 | would need no fallback: `Sema::cbcForbidsLongDouble` compares width and `fltSemantics` with `double`, not an OS list. Not a supported `-fcbc` target today (§8) |

Binary128 operations on AArch64 are implemented as compiler-rt soft-float calls (`__addtf3`, …) in the **native** part: the
NDK's `libclang_rt.builtins-aarch64-android.a` is linked by `--cbc-host-builtins`. The CBC builtins archive contains the
generic and `tf` soft-float sources, but no bytecode function computes with binary128 (§9, open item 1).

### 3.3 Library consequences

* libc++ is built with `-DLIBCXX_ENABLE_LONG_DOUBLE=OFF` (`configure-runtimes.sh`, `14 §5.4`) so that the archive carries no
  `long double` operating symbols, and the `long double` overloads of `istream`, `ostream`, `money_get/put`, `num_get/put`
  are `#ifndef __CBC__` in the headers. A user TU that instantiates a `long double` overload simply gets a native function.
* compiler-rt builtins: only generic C sources and the soft-`tf` sources are built for CBC; no x87 or AArch64-asm file is
  pulled into bytecode.
* Test programs that print or parse `long double` run, but their `long double` code is native; the 4 Android torture tests
  that pass fp128 varargs from the (renamed, native) `main` to bytecode variadics are listed as expected failures in
  `cbc-stdlib-tests/android/torture-expected-failures.txt` (reason: `31 §12.1`).

## 4. The flavours

A *flavour* is the host ABI the bytecode mirrors: the CBC calling convention, `va_list`, type model and engine trampolines
are those of the host. Two flavours are implemented.

| | x86-64 Linux | AArch64 Android |
|---|---|---|
| clang spelling | `--target=x86_64-unknown-linux-gnu -fcbc` | `--target=aarch64-linux-android<API> -fcbc` (scripts: API 23) |
| libc, headers | glibc, build host's `/usr/include` | bionic, **NDK sysroot** (§4.4) |
| products | host PIE (`libcbc-main`) or DSO | DSO only; no `libcbc-main` |
| runtime directory | `lib/cbc.x86_64-unknown-linux-gnu` | `lib/cbc.aarch64-unknown-linux-android` (no API level in the name) |
| Cangjie runtime directory | `runtime/lib/linux_x86_64_cjnative` | `runtime/lib/linux_android_aarch64_cjnative` |
| `char` | signed | unsigned (`__CHAR_UNSIGNED__`) |
| `long double` | x87 80-bit (`LDBL_MANT_DIG` 64) | binary128 (113) |
| `va_list` | `[1 x { i32, i32, ptr, ptr }]` | `{ ptr, ptr, ptr, i32, i32 }` |
| SIMD | SSE2 baseline; `-fcbc-simd=portable` removes the rest | NEON; `portable` removes it and disables the feature |
| integer argument registers | `IR1..IR6` (rdi, rsi, rdx, rcx, r8, r9) | `IR1..IR8` (x0..x7) |
| FP argument registers | `FR0..FR7` | `FR0..FR7` (d0..d7) |
| indirect-result (`sret`) pointer | first integer argument (`IR1`) | `IR9` (x8) |
| register holding the caller's stack-argument area (tail register) | `IR7` | `IR10` |
| results | `IR1, IR2`, `FR0, FR1` | `IR1, IR2`, `FR0..FR3` (HFAs of up to four members) |
| callee-saved | `IR8..IR13`, `FR8..FR15` | `IR11..IR13`, `FR8..FR15` (volatile: `IR1..IR10`) |
| variadic native calls | `al` = upper bound of vector registers (E7, `13 §4.4`) | none: AAPCS64 passes variadic arguments like named ones |
| trampoline stride | 16 | 8 without BTI, 16 with (`43`) |
| branch protection | `endbr64` in stubs | `bti c` in stubs and loader, GNU BTI property note |
| engine sources | `src/arch_os/x86_64_linux` | `src/arch_os/aarch64_linux` (also used for Android) |
| `ifunc` in a CBC link | allowed (native `ifunc` through the table) | error: `ifunc … is not supported on Android CBC` (`lld/CBC/CBCPartition.cpp`) |

Everything else is identical: the module flag, the link pipeline, the wrap, native functions, exceptions, `setjmp`, the
shadow stack and emulated TLS. The backend is OS-neutral; the flavour is only `CBCSubtarget::isAArch64()` (from the module
triple), which selects the calling-convention tables, the tail register and the callee-saved set (`CBCCallingConv.td`,
`CBCSubtarget.cpp`, `CBCRegisterInfo.cpp`, `CBCISelLowering.cpp`). The type model, including the data layout string, comes from
the host clang `TargetInfo`; the CBC backend has no data layout of its own.

### 4.1 AArch64 calling convention of CBC functions

The tables mirror the engine's `PlatformTraits` (`02`, `01-cbc-platform-facts.md` §3.5; the engine only passes registers and stack words
through, so these tables are the whole ABI).

* Integer arguments `IR1..IR8`, FP arguments `FR0..FR7`, further arguments in untyped 8-byte stack slots that the callee reads
  through `IR10`; 16-byte aligned values start at an even slot. `byval` is passed in 8-byte units.
* `sret` is `IR9`. Results are `IR1, IR2` / `FR0..FR3`; an aggregate that does not fit is demoted to a hidden `sret` pointer
  (`CanLowerReturn`).
* `__int128` takes an even/odd register pair, or both halves go to the stack at 16-byte alignment (and no later integer
  argument uses a register).
* AAPCS64 composites arrive as arrays of scalars: all members in consecutive registers of their class (HFAs of 2–4
  `float`/`double` members in `FR`s, up to 16 bytes of integers in `IR`s, even register for 16-byte alignment) or the whole
  block on the stack. A `float` HFA on the stack keeps its memory layout, two members to a slot.
* Native callees use the host ABI through the same machinery (`call.c`); HFA results (`d0..d3`) and two-register results are
  supported. The engine rejects a native call whose outgoing stack arguments exceed 4095 bytes (`src/cbc/isa_rewriter.cpp`).

### 4.2 Variadic functions

A call to a CBC variadic function packs all variadic arguments into one buffer laid out like the stack-argument area of the
host ABI; `ExpandVariadics` (`llvm/lib/Transforms/IPO/ExpandVariadics.cpp`) has one ABI object per flavour (`CBC`, `CBCAArch64`).

* AArch64: the `va_list` is `{ __stack = buffer, __gr_top = null, __vr_top = null, __gr_offs = 0, __vr_offs = 0 }`, so
  clang's inline `va_arg` always takes its "on the stack" path: 8-byte slots, 16 for 16-byte aligned types, composites
  larger than 16 bytes other than HFAs by reference.
* x86-64: `gp_offset` and `fp_offset` are set past the register save area, with the same effect.
* Declarations (native variadic callees) keep the host's native variadic convention (`04 §10`).

### 4.3 BTI and the wrap on AArch64

The wrap module carries the module flag `branch-target-enforcement` (so the ELF has the GNU BTI property note) when every
native input is BTI-marked; the trampoline entries and `__cbc_universal_c2i` start with `bti c`, and `__cbc_embed_load`, which
`ld.so` calls indirectly, carries the function attribute. One unmarked native input drops the marking and shrinks the
trampoline stride to 8 (`lld/CBC/CBCWrap.cpp`, `lld/CBC/CBCNative.cpp`; `43`, `30 §7`). The engine library itself is not
BTI-marked (its hand-written assembly has no `bti`), which is allowed.

### 4.4 Android specifics

* **NDK sysroot.** An Android `-fcbc` compile never uses the build host's `/usr/include`. The sysroot is `--sysroot=`, else
  the NDK found by `ANDROID_NDK_ROOT`, `ANDROID_NDK_HOME`, or the newest `ndk/*` under `ANDROID_HOME`, `ANDROID_SDK_ROOT`
  or `~/Android/Sdk` (`toolchains/llvm/prebuilt/*/sysroot`); none found is `err_drv_cbc_android_no_ndk`
  (`tools::cbc::findAndroidNdkSysRoot`). Include order: the CBC headers (`include/cbc.<triple>`), the resource directory,
  CBC libc++ (`include/cbc.<triple>/c++/v1`, `include/c++/v1`), then the sysroot; the NDK's own `usr/include/c++/v1` never
  precedes ours (lit test `clang/test/Driver/cbc-android.cpp`).
* **API level.** It is part of the `--target` (`aarch64-linux-android23`; `__ANDROID_API__` follows). The scripts default to 23
  (`CBC_ANDROID_API`, at least 21), the same level as the Cangjie SDK's Android targets; the directory names do not contain
  it. The *run-time* floor is the engine's: `cbc-engine` builds with `android-26` (`build.py`), and so does CJMP-Engine
  (`mallopt`, `pthread_getname_np`, `getifaddrs` need 26). On API 23–25 the engine does not load (§9, item 3).
* **bionic.** `check-bionic-symbols.sh` lists the native symbols that libc++, libc++abi and the builtins reference but the
  API 23 stubs of `libc`, `libm`, `libdl` do not export; the expected output is the single CBC-internal `__cbc_fcb`. There is
  no link-time check of an application's native symbols against bionic: the driver passes `--no-native-validation`; an
  unavailable symbol is reported when the first method that references it is rewritten, or at link with `--no-undefined`
  (`25-cbc-native-libraries.md`, `24 §5.5.7`).
* **Threads and TLS.** libc++/libc++abi are built with threads (pthread API; CBC function pointers are real trampolines, so
  `pthread_create`/`pthread_key_create` callbacks work). `thread_local` is emulated TLS with compiler-rt's `emutls.c` (hidden
  export, keeps the per-thread array alive for one extra pthread-key round on CBC). libc++abi's `cxa_thread_atexit.cpp` always
  uses its portable fallback under `__CBC__`, because bionic's `__cxa_thread_atexit_impl` aborts on a `__dso_handle` that is
  not inside a loaded ELF; `__cxa_thread_atexit` is a hidden export of the wrap so that host code does not bind to the CBC
  copy (`14 §2.4`, `14 §8`).
* **Cjthreads.** When `sp` is not on the OS thread stack, the engine asks the Cangjie runtime
  (`CJ_CJThreadStackAddrGet`, `CJ_CJThreadStackBaseAddrGet`) for the cjthread stack at each entry, so that CBC runs on an OS
  thread and on a cjthread (`standalone/main_mixed.c`).

## 5. Building and installing a flavour

The procedure is in `10 §6` and `AGENTS.md`; what is flavour-specific:

| Step | Command | Notes |
|---|---|---|
| configure | `LLVM_ENABLE_ASSERTIONS=ON ./configure.sh release x86_64 aarch64` | LLVM targets `X86;AArch64`; `aarch64` needs an NDK (`cbc-env.sh` finds it as in §4.4; `CBC_ANDROID_API` default 23, at least 21) and passes `ANDROID_NDK_ROOT`, `CBC_ANDROID_API` to the compiler build |
| build + install | `./build.sh release x86_64` / `./build.sh release aarch64` | installs compiler, crt and the CBC runtimes into `lib/cbc.<triple>`; checks that the compiler build was configured for the flavour |

* `llvm/tools/cbc-ld/CMakeLists.txt` (`CBC_FLAVORS`, one `cbc_add_flavor` per flavour) builds `crt-cbc.bc` and
  `cbc_can_catch_stub.bc` per flavour, installs `unwind.h`, and for x86-64 only `libcbc-main.a` and `bits/floatn.h`.
* `configure-runtimes.sh <prefix> <dir> [x86_64|aarch64]` compiles libc++, libc++abi and compiler-rt builtins with
  `--target=aarch64-linux-android<API> -fcbc` and `CMAKE_SYSROOT` = the NDK sysroot (`build.sh` passes it); the generic headers
  stay valid for both flavours (guard rails in `build.sh`).
* For `aarch64`, `build.sh` also builds the **native** Android runtimes (compiler-rt builtins, libunwind, libc++abi, libc++)
  from the same tree with the fresh clang (`configure-native-runtimes.sh`, installed in `lib/aarch64-unknown-linux-android<API>`
  and `include/aarch64-unknown-linux-android<API>`), so that native parts of CBC products use the same compiler and library
  sources as the CBC runtimes.

## 6. Engine side

The engine is `cbc-engine` (branch `cbc`; accepted changes `13-engine-changes.md`). The AArch64 engine has its own
trampolines and `abi.inc` (`src/arch_os/aarch64_linux`); the changes of that document apply to both flavours, except E7 (`al` before native calls), which is x86-64 only.
Android build: `python3 build.py build --target-os android --target-arch aarch64` (needs `ANDROID_NDK_HOME`; platform
`android-26`), output `output/android_aarch64/libcbcengine.so`.

**Placement.** The hotfix SDK convention is `libcbcengine.so` in `runtime/lib/<target>_cjnative/` (x86-64:
`linux_x86_64_cjnative`; `tools/lib/libcbcengine.so` is a symlink to the host flavour's copy). For Android the copy goes to
`runtime/lib/linux_android_aarch64_cjnative/`, the directory the driver adds to `-L` (§1.1): no driver change and no new search
path (`run-android.sh` builds such a directory in a temporary `CANGJIE_HOME`). `cjmp-hotfix-toolchain/build.md` step 4 documents
only the `linux_*` outputs; the Android copy step is not written there (not re-verified). At packaging time the wrapped
`.so` and `libcbcengine.so` go into the app's `lib/arm64-v8a` beside the Cangjie runtime libraries: that is a step of whatever
builds the app. `cbc-engine` (the bytecode interpreter, `libcbcengine.so`) and CJMP-Engine (the UI engine, `libkeels_*.so`)
are unrelated products; CJMP-Engine as one CBC image is `35-cjmp-engine-port.md` and `39-cjmp-engine-size.md`.

## 7. Verification

Verified on **one Android 12 arm64 device (BTI-capable)** with the NDK-built native side, and on the x86-64 Linux host.
Hosting the toolchain on AArch64 is out of scope.

| What | How to run | Covers |
|---|---|---|
| driver (lit) | `clang/test/Driver/cbc-android.cpp` (`-###`), `cbc-simd.c`, `cbc-asm.s` | flavour directory and library paths, NDK discovery and its error, include order, shared-only error, unsupported targets |
| preprocessor (lit) | `clang/test/Preprocessor/cbc-aarch64-no-neon.c` | AArch64 macros under `-fcbc` (stale, §9 item 9) |
| backend (lit) | `llvm/test/CodeGen/CBC/aarch64-abi.ll`, `aarch64-aggregates.ll` | AAPCS64 argument/result placement, HFAs, `__int128`, `sret`, tail register |
| variadics (lit) | `llvm/test/Transforms/ExpandVariadics/cbc-aarch64.ll` | AArch64 buffer and `va_list` |
| linker (lit) | `lld/test/ELF/cbc-tramp-stride.s` | stride 8 vs 16 |
| ABI parity | `ANDROID_SERIAL=<id> ENGINE_LIB_DIR=<dir> cbc-stdlib-tests/abi-parity/run-android.sh` (`-O0` and `-O2`; `run.sh` on x86-64) | every call direction, every ABI case of `cases.h` between CBC (aarch64-linux-android) and NDK-built native code |
| device suite | `PREFIX=<install> ENGINE_LIB_DIR=<dir with the Android libcbcengine.so> [ANDROID_SERIAL=<id>] [CJ_ANDROID_RUNTIME=<dir>] [TORTURE=1] cbc-stdlib-tests/run-android.sh` | see below |
| bionic symbols | `PREFIX=<install> cbc-stdlib-tests/check-bionic-symbols.sh` (host only) | §4.4 |

`run-android.sh` builds every program as a CBC **shared library** for `aarch64-linux-android23` (the test's `main` is renamed
`cbc_test_main`; Android has no CBC executables) and calls it from the native `android/driver.c` over `adb`. Sections:
standalone scenarios (an embedded CBC library loaded by a native client; remote CBC with `--cbc-host-only` and a separate
`.cbc`; with `CJ_ANDROID_RUNTIME` also a process that hosts the Cangjie runtime and runs CBC from an OS thread and from a
cjthread), native inputs (assembly, native object, hidden table; `30-native-inputs-and-asm.md`), native functions
(`l1_*`, `auto_cpuid/fp/neon`), the NDK's own link line (`-Wl,--build-id=sha1,-z,relro,-z,now,--gc-sections,-soname,…`,
checked with `llvm-readelf`), and all examples of `c/` and `cxx/` (`puts`, `stdio-file`, `iostream` write to `/tmp`, which
Android lacks: expected rc 1). With `TORTURE=1` the GCC torture corpus (`-O1`) runs and is compared with
`android/torture-expected-failures.txt` (21 entries: tests that also fail natively, GCC-only builtins, tests that need
`-fwrapv`, and the four fp128-vararg cases of §3.3). The mixed-process scenario passes with the SDK's Android runtime.
Last full device runs passed (not re-run for this document). The x86-64 counterpart of the examples is `cbc-stdlib-tests/run.sh`
(`10 §6`).

Not covered: the engine's unit tests on the device (no gtest there), a CI job (emulator or device), benchmarks on AArch64, and the
hosted mode (engine initialized by the Cangjie runtime through `interpreter_bridge_init`) together with CBC in one process
(`35-cjmp-engine-port.md`).

## 8. Deferred and rejected flavours

* **AArch64 Linux (glibc).** Rejected by the driver today (`err_drv_cbc_unsupported_target`), but little is missing: the
  backend and ABI work are shared, `getTargetDirName` already names `cbc.aarch64-unknown-linux-gnu`, and the Cangjie
  directory name `linux_aarch64_cjnative` is already chosen. Needed: allow `aarch64` + glibc in `Linux::Linux`; a glibc
  sysroot (a distribution cross package, a user-provided path, or bundled headers); the PIE path (`libcbc-main` built for
  AArch64: `WITH_MAIN` is false in the CMake flavour list) or DSO-only; a per-flavour `bits/floatn.h` check; a QEMU or AArch64
  runner for `run.sh`. Estimate 2–3 weeks.
* **Apple (Darwin arm64, iOS), Windows.** Not supported by the driver, lld (no `ld64.lld --cbc`, no Mach-O wrap) or the
  engine port. The only design decision that exists is the `long double` rule of §3.2, which is derived from the host
  `TargetInfo` and would make a Darwin arm64 flavour a full `long double` platform.
* **32-bit targets, big-endian**: not planned (the ISA is 64-bit little-endian).

## 9. Open items and potential improvements

1. **Binary128 in bytecode on AArch64 (L).** Every function that touches `long double` or fp128 is native; in the CJMP-Engine
   port 255 of 485 native-fallback functions were `long double`/fp128 users, mostly libc++ header templates. The CBC builtins
   already contain the soft-float `tf` routines (`__addtf3`, `__multf3`, `__extenddftf2`, `__fixtfdi`, comparisons); missing
   are an fp128 value representation (two `IR` registers per value, AAPCS64 passes it in a vector register), a calling
   convention for it, ISel libcalls, and the exclusion from `cbcFunctionNeedsNative`. A native call that takes or returns
   `long double` would still need the host ABI (the engine's native-call copies `d0..d7` only).
2. **x87 `long double` in bytecode on x86-64:** not planned: the x87 helpers of compiler-rt are x86-specific sources, and the native fallback is the answer.
3. **API floor.** CBC compiles at API 23 and the engine needs 26; lowering the engine (or documenting 26 as the floor) is a
   decision, not code.
4. **CI and benchmarks on AArch64** (an Android emulator or device job running `run-android.sh`, `abi-parity/run-android.sh`
   and the torture comparison): about 2 weeks.
5. **Hosted mode on the device:** engine initialized by the Cangjie runtime (`interpreter_bridge_init`) together with C++ CBC
   in one process; the stand-alone mixed process is tested.
6. **Engine BTI marking:** a BTI-marked `libcbcengine.so` needs `bti` in its hand-written assembly (low priority).
7. **Link-time check of native symbols against the target libc** (bionic API level): declined; `--no-undefined` catches the
   symbols that no input defines, and `check-bionic-symbols.sh` guards the runtimes.
8. **Native call with more than 4095 bytes of outgoing stack arguments** is rejected by the engine's rewriter.
9. **Stale lit test:** `clang/test/Preprocessor/cbc-aarch64-no-neon.c` expects the NEON macros to be absent under plain
   `-fcbc`, but the default is `-fcbc-simd=native`; it passes only because its `CHECK-NOT` lines follow the last `CHECK` in the
   `-dM` output. It should run `-fcbc-simd=portable` and check order-independently, plus a default-mode check that
   `__ARM_NEON` is defined.
10. **Per-flavour crt headers:** `crt/include` holds only the x86-64 `bits/floatn.h` (installed for x86-64 only); an AArch64
    Linux flavour has to decide whether glibc's AArch64 `floatn.h` needs the same treatment.
