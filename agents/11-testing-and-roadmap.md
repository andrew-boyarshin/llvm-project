# 11 — Testing, Status, Risks and Open Issues

This document is the project-level view of the CBC toolchain: which test layers exist and how to run each (§2), what works and what does not by feature area (§3), the risk register (§4), and the open defects found by the code review of the first commit and re-verified against the tree (§5). Subsystem-specific test lists live with their subsystems; this document points to them. It does not repeat design (see the `Related:` documents).

Related: `01-cbc-platform-facts.md` (engine quirks the backend works around), `06-backend.md`, `13-engine-changes.md` (engine changes and the engine's own tests), `24-lld-integration.md`, `26-cbc-as-native-flavor.md` (verification of the two flavours), `31-native-functions.md`, `35-cjmp-engine-port.md`, `39-cjmp-engine-size.md`.

Commands assume the repository root `llvm-project-upstream` and the release install `build-install-release` (what `./build.sh release x86_64` installs). Programs that run CBC need the Cangjie SDK environment: `source <sdk>/cangjie/envsetup.sh` (sets `CANGJIE_HOME`; `libcbcengine.so` is taken from it), or `ENVSETUP=<file>` for the scripts.

## 1. Principles

* **The engine is the oracle.** A CBC program is correct when the engine loads it, rewrites every method it runs without `FATAL`, and the program's output equals the output of the same source compiled natively. Most suites below are differential: native versus CBC output, or the same C source built by both toolchains (GCC torture, ABI parity, `native/flags_diff.sh`, `native/gc_a.cpp`/`gc_b.cpp`, the numeric test of §2.8).
* **Every engine quirk the backend works around gets a regression test** that fails if the workaround is removed (quirk list: `01-cbc-platform-facts.md`; engine-side catalogue: `13-engine-changes.md`). Where the guard is only an end-to-end program (most are), §6 lists the missing lit tests.
* **The engine documentation is not trusted for numbers.** Opcode numbers come from the engine source: `llvm/lib/Target/CBC/MCTargetDesc/CBCOpcodes.h` is generated from `cbc-engine/src/cbc/isa_opcodes.h` by `cbc-engine/tools/gen_cbc_opcodes.py` and must be regenerated whenever the engine header changes (see `02-isa-encoding.md`).
* **A diagnostic is a test result.** Unsupported constructs must end in a clean `LLVM ERROR`/`error:` with exit status 1, never a crash (`report_fatal_error` with default arguments aborts and `ld.lld` then dies with a signal, §5.4 F-29).

## 2. Test layers and how to run them

### 2.1 Overview

| Layer | Location | Runs | Needs |
|---|---|---|---|
| lit, backend and IR passes | `llvm/test/CodeGen/CBC/`, `llvm/test/Transforms/ExpandVariadics/cbc-aarch64.ll` | `llc`, `FileCheck` on `-cbc-print-*` listings | built tree |
| lit, linker | `lld/test/ELF/cbc-*.{ll,s}` | `ld.lld --cbc` on bitcode, `llvm-readelf`/`llvm-nm` | built tree |
| lit, clang | `clang/test/{CodeGen,Driver,Preprocessor,Sema}/cbc-*` | attributes, classifier, driver, macros | built tree |
| end-to-end, x86-64 | `cbc-stdlib-tests/run.sh` (`c/`, `cxx/`, GCC torture) | compile with `-fcbc`, run the product | SDK engine |
| scenarios | `cbc-stdlib-tests/native/run.sh` (+ `flags.sh`, `flags_diff.sh`, `vs_diff.sh`), `standalone/run.sh`, `abi-parity/run.sh` | native inputs, native functions, link options, standalone products, ABI parity | SDK engine, `gcc` |
| device, AArch64 Android | `cbc-stdlib-tests/run-android.sh`, `abi-parity/run-android.sh` | the same programs as shared libraries on a device | NDK, adb device, Android `libcbcengine.so` |
| engine unit tests | `cbc-engine/test/*_test.cpp` (one binary, `cbc_test`) | frame layout, shadow stack, trampolines, host descriptor, native loader | engine checkout |
| port drivers | `cbc-stdlib-tests/cjmp-engine/` | build and size tools for the CJMP-Engine image | see `38`, `39` |

### 2.2 lit tests

Run from the repository root with the build's lit (about a second per directory):

```
build-release/bin/llvm-lit -sv llvm/test/CodeGen/CBC llvm/test/Transforms/ExpandVariadics/cbc-aarch64.ll
build-release/bin/llvm-lit -sv lld/test/ELF/cbc-*.ll lld/test/ELF/cbc-*.s
build-release/bin/llvm-lit -sv clang/test/CodeGen/cbc-*.c clang/test/Driver/cbc-* clang/test/Preprocessor/cbc-* clang/test/Sema/cbc-*
```

The CBC target is an experimental target (`-DLLVM_EXPERIMENTAL_TARGETS_TO_BUILD=CBC`, set by `configure.sh`); the CodeGen tests carry no `REQUIRES` and fail in a tree without it. The linker tests are `REQUIRES: x86` (one `aarch64`). All 38 tests (14 backend/IR, 14 linker, 10 clang) pass in the current tree.

The backend tests read the compiler's own listings: `llc -march=cbc -filetype=obj -cbc-print-instructions=<file>` (decoded instruction text), `-cbc-print-globals=<file>` (image layout and relocations), plus switches that turn a feature off to prove the on/off difference (`-cbc-mov-zero-reg=false`, `-cbc-fold-constants=false`). There is no byte-level encoding test in `llvm/test/MC` (there is no `llvm/test/MC/CBC`; the MC layer is minimal, `05-llvm-core-changes.md`).

| Area | Tests | What they pin |
|---|---|---|
| ABI, x86-64 and AArch64 | `aarch64-abi.ll`, `aarch64-aggregates.ll`, `aggregates-x64.ll`, `ExpandVariadics/cbc-aarch64.ll`, `lld/test/ELF/cbc-tramp-stride.s` | argument/result/tail registers per flavour, HFAs, `__int128` pairs, `byval`, `sret`, the AArch64 variadic buffer, trampoline stride 8 versus 16 |
| image and constants | `fold-constants.ll`, `image-chain.ll`, `poison-initializer.ll`, `frame-mem.ll` | merging of identical constants, the pointer fix-up chain, undef/poison initializers, frame memory |
| instruction quality | `identity-moves.ll`, `load-zext-known.ll`, `mov-zero-reg.ll`, `ret-no-fill.ll` | no-op moves emit nothing, zero-extension is known, `mov d, irz` for 0, `ret` names only live result registers |
| names | `unnamed-functions.ll`, `name-operand-width.ll` (+ `Inputs/long-callee-name.py`) | unnamed functions get names before codegen; the method-name operand is 3, 4 or 5 bytes by pool size |
| link | `cbc-options`, `cbc-internalize`, `cbc-gc`, `cbc-version-script`, `cbc-short-names`, `cbc-section-ignored`, `cbc-mode-decls`, `cbc-fallback`, `cbc-native-{alias,hint,hot,input,table}` | forwarded and ignored options, internalization, section GC, version scripts, compact names, the native partition and its table (`24`, `30`, `31`) |
| clang | `CodeGen/cbc-{classify,mode,remark}.c`, `Sema/cbc-attr*.c`, `Driver/cbc-{android.cpp,asm.s,simd.c}`, `Preprocessor/cbc-aarch64-no-neon.c` | the classifier (Level 2), `[[clang::cbc(...)]]` and the mode list, flavour install layout and NDK discovery, SIMD mode, no-LTO assembling, AArch64 macros under `-fcbc` |

### 2.3 End-to-end suite `cbc-stdlib-tests/run.sh`

```
PREFIX=build-install-release JOBS=8 ENVSETUP=<sdk>/cangjie/envsetup.sh cbc-stdlib-tests/run.sh
```

Builds with `clang --target=x86_64-unknown-linux-gnu -fcbc` (`CBC_FLAGS`, `TARGET`, `PREFIX`, `JOBS` are overridable) as a PIE executable and runs each program (timeout 180 s); exit status 0 is a pass.

* `c/*.c` (32 programs) and `cxx/*.cpp` (38, `-std=c++20`): standard-library and ABI behaviour: `abi`, `byval`, `call-stack-select`, `atomics`, `setjmp*`, `va-forward`, `image-fixups`, `fp-libcalls`, `div`/`divt`, `used-global`, libc string/stdio/stdlib/time/ctype; C++ containers, strings, `shared_ptr`/`unique_ptr`, `throw`/`catch_base`/`runtime_error`, `rtti`, `static_init`, `ctor-assoc-data`, `atexit`, `thread_local`, `threads`, `iostream`. A file may request flags with a first-line `// FLAGS: -O2`.
* **GCC torture**: `gcc-c-torture/execute/*.c` (1 614 sources) and `execute/ieee/*.c` (77), each at `-O0..-O3`, with the CFLAGS of the LLVM test-suite harness plus the `dg-options` of the file. `torture_excluded` in `run.sh` drops 58 sources, each with the reason in a comment: `__builtin_setjmp`, GNU nested functions, GCC-only builtins, Clang-rejected constructs, `scalar_storage_order`, compiler-rt `__divdc3` flushing, aggregate varargs layout, `signal()` with a bytecode handler, and the files whose `main` computes with `long double`/x87/`_FloatN` or contains non-empty asm (`main` must stay bytecode, outlining is not implemented, `31 §12.1`). Everything else with `long double` passes through the native fallback (`31`). PASS/FAIL lines go to `cbc-stdlib-tests/gcc-c-torture.log` (git-ignored). `gcc.dg/` holds four extra sources that `run.sh` does not run.
* A final inline test links a program that passes a bytecode comparator to `qsort` (works through the trampoline table, `25`).

The exit status is 1 if anything failed. A full run takes a long time (about 6 500 compiles and runs). To run one source, compile it by hand with `clang --target=x86_64-unknown-linux-gnu -fcbc <flags> -o out src` (torture flags: the `torture_flags` function of the script) and execute `out`.

### 2.4 Scenario scripts

* `native/run.sh` (about 50 `check` steps, `PASS`/`FAIL` per step, exit 1 on any failure) covers native inputs and functions: assembly and objects/archives in a CBC link (`30`), hidden natives through the native table, a stale or relinked table (clean error), Level 1 and Level 2 native functions (`l1_*`, `auto_*`: shared globals, vtables, constructor/destructor aliases, exported aliases, `cpuid`/SSE/NEON bodies, `main` in native code), `--version-script` and `--gc-sections` in a native-input link (`gc_a/gc_b`: constructors tied to template statics behave as in a native link), non-PIC assembly hint, compiler-runtime libcalls in native code. It also runs `vs_diff.sh` (version scripts, native versus CBC), `flags_diff.sh` (the same source linked natively and as CBC with the same options; ELF facts are compared: SONAME, RUNPATH, BIND_NOW, build-id, RELRO, stack flags, hash style, strip) and `flags.sh` (linker options one by one, including `--no-undefined`, `-z defs`, `--wrap`, `--defsym`; `24`).
* `standalone/run.sh` (6 steps): an embedded CBC library used by a native client without the Cangjie runtime; remote CBC (host ELF plus a separate `.cbc` registered at run time); a CBC executable calling a CBC library; no Cangjie runtime needed by a CBC executable; the unresolved C symbol is named at load; CBC in a process that hosts the Cangjie runtime (OS thread and cjthread). `25`.
* `abi-parity/run.sh` (`-O0`, `-O2`): `cbc_lib.c` (CBC, built as a shared library) and `parity_main.c` (native, via `gcc`) call each other in every direction over every case of `cases.h` (generated from `funcs.h`): 48 cases: up to 11 integer and 9–10 FP arguments, mixed int/FP, narrow integer types and their extension, small and large structs by value (5 to 24 bytes and larger), HFAs of 2 to 4 floats/doubles, a 16-byte-aligned struct, `__int128`, and the matching returns. This replaces the compile-time IR-signature corpus of the original plan; a mismatch is a link or run failure.
* `check-bionic-symbols.sh` (host only): lists native symbols the CBC runtimes reference that bionic does not export at the API level (default 23); the expected output is only compiler intrinsics.

### 2.5 Android device runs

```
PREFIX=<install> ENGINE_LIB_DIR=<dir with the Android libcbcengine.so> [ANDROID_SERIAL=<id>] \
  [CJ_ANDROID_RUNTIME=<dir with libcangjie-runtime.so>] [TORTURE=1] cbc-stdlib-tests/run-android.sh
ENGINE_LIB_DIR=<dir> ANDROID_SERIAL=<id> PREFIX=<install> cbc-stdlib-tests/abi-parity/run-android.sh
```

Needs the NDK (`ANDROID_NDK_HOME`, default: newest under `~/Android/Sdk/ndk`) and an adb device. Every program is built as a CBC shared library for `aarch64-linux-android23` with `main` renamed `cbc_test_main` (Android has no CBC executables) and called by the native `android/driver.c`. Sections: standalone scenarios, native inputs and functions, the NDK's own link line, all of `c/` and `cxx/` (`puts`, `stdio-file`, `iostream` write to `/tmp`, which Android lacks: expected exit status 1), and with `TORTURE=1` the whole torture corpus at `-O1` compared with `android/torture-expected-failures.txt` (21 entries: fail natively too, GCC-only, need `-fwrapv`, fp128 varargs). Details and what the device runs verified: `26`.

### 2.6 Engine unit tests

In `cbc-engine`: `python3 build.py build --target-os linux --target-arch x86_64 --build-type debug --run-tests -j 24` (never cmake/ninja directly there; `AGENTS.md` of the engine); one test: `output/linux_x86_64/test/cbc_test --gtest_filter='LdNative*'`. The tests that guard compiler-visible contracts are `FrameLayout.*`, `ShadowStack.*`, `TrampolinesTest.*`, `LdNativeTest.*`, `HostDescriptorTest.*`, `CbcTest.MethodWithoutGcMapHasEmptyRecordAtEveryStatePoint` (`13`). Tests that need the Cangjie assembler (`TEST_ASM`) are skipped without `cbc-asm`; that is expected. The engine is also exercised as the load/rewrite oracle by every program above.

### 2.7 Port drivers

`cbc-stdlib-tests/cjmp-engine/` is not a pass/fail suite. `build-keels-cbc.sh` (stages `check patches native compdb compile helpers engine link install`) and `link.sh` build the CJMP-Engine as one CBC image (`38`); `micro/compare.sh` compiles the 21 small functions of `micro/m.c` at `-Oz` for CBC and AArch64 and pairs the instructions; `size_*.py`, `insts_*.py`, `outline_estimate.cpp` and `linkset.json` are the size-analysis tools (`39`). The functional check of the port is running the app on a device (`35`).

### 2.8 Differential numeric test (recipe)

One C file of `noinline` functions reads `volatile` operands from a 34-value edge-case table (around every width boundary, ±1, ±2, powers of two, sign bits, 32/64-bit extremes) and a 22-value `double` table (±0, ±1, halves, 1e±300, infinities, NaN), and folds every result into an FNV-style hash per section: add/sub/mul/and/or/xor, the six compares, min, not, neg, div, rem, shifts and `__builtin_{add,sub,mul}_overflow` on `i8..u64`; clz/ctz/popcount/bswap/rotate/parity; `__int128` add/mul/shift/compare; `double`/`float` arithmetic, compares with NaN and infinity, conversions to and from 32/64-bit integers. Build once natively and once with `clang -fcbc` at `-O0` and `-O2`; compare the per-section hashes; for a differing section print every result and `diff`. When last run (about 65 000 results) everything matched except one result caused by undefined behaviour in the probe (`-INT32_MIN`). The file is not in the tree (§6).

### 2.9 CI and environment

There is no CI job for CBC: the tree's `.github/workflows` are upstream's, and nothing runs the suites above automatically. The scripts are run by hand against a fixed engine build. Consequences and mitigations:

* The `.cbc` format and the opcode numbers have no version negotiation beyond the image header's pool offset (65 bytes) and the host descriptor's ABI version (`CBC_INCOMPATIBLE_HOST`, `13`); an engine update can still change semantics silently. After every engine bump regenerate `CBCOpcodes.h`, run the lit suites, `run.sh`, `native/run.sh`, `standalone/run.sh` and `abi-parity/run.sh`, and the engine's `cbc_test`.
* Scripts contain machine-specific fallbacks (`/home/andrew/dev/hotfix-sdk`, `/home/user/dev/hotfix-sdk`, an NDK path in `cjmp-engine/link.sh`): set `ENVSETUP`, `CANGJIE_HOME`, `ANDROID_NDK_HOME` explicitly on any other machine (§5.4 F-29).
* Hosts: x86-64 Linux for everything; one Android 12 arm64 device (BTI-capable) for the AArch64 flavour. No emulator job, no benchmark job.

## 3. Status by feature area

"Done" means implemented and covered by at least one suite of §2; the owning document says how it works. Limitations are listed in §5 or in the owning document.

| Area | State | Notes and owner |
|---|---|---|
| Flavours | x86-64 Linux: done. AArch64 Android: done, verified on one device. AArch64 Linux (non-Android) and other hosts: deferred | host triple plus `-fcbc`; `26` |
| Driver and clang | done | `-fcbc`, `[[clang::cbc(...)]]`, mode lists, classifier, default `-fvisibility=hidden`, SIMD mode, NDK discovery; `09`, `26`, `31` |
| Backend: integer, FP, memory, calls | done | hand-written ISel, C2 calls with two result registers, `byval` internal convention, `__int128` in register pairs; `06`, `29` (`01`) |
| Atomics | done up to 64 bits | `$cbc:A*.v` field-ref atomics, cmpxchg through a custom inserter, fence; `c/atomics.c`; wider atomics are libcalls |
| Variadics | partial | direct calls to CBC variadic functions and calls to native variadic functions work; an **indirect call to a CBC variadic function crashes** (§5.2 F-03) |
| `long double`, `__int128`, `_Float16` | done | host `long double` (16 bytes; fp128 on AArch64); code touching x87/fp128 is classified native and falls back (`31`); `__int128` divide/remainder through compiler-rt builtins. A `main` that itself computes with `long double` is an error (outlining not implemented, `31 §12.1`) |
| Thread-local storage | done (emulated) | `-femulated-tls`, `__emutls_get_address` from compiler-rt; `cxx/thread_local.cpp` |
| C++ exceptions | partial | throw/catch, rethrow, cleanups, nested handlers, `catch(...)` work; **`std::exception_ptr`, `rethrow_exception` and `rethrow_if_nested` fail** (§5.2 F-04); an exception crossing a native frame is fatal; `08` |
| `setjmp`/`longjmp` | done within documented limits | `__builtin_setjmp` is rejected; `08` |
| Static initialization and shutdown | partial | constructors, `__cxa_atexit` destructors, image pointer fix-ups done; `__attribute__((destructor))` never runs (§5.3 F-08); `07`, `10` |
| libc++ / libc++abi / compiler-rt | done | threads on, `cxa_thread_atexit` compiled; `14` |
| Link (`ld.lld --cbc`) | done | whole-program O2 pipeline (`-cbc-opt-level`), internalization, GC, ICF, version scripts, option forwarding; unresolved symbols are detected only with `--no-undefined` (§5.3 F-07); `24` |
| Products | done | host ELF shared object or PIE with embedded image, trampoline table, native-to-CBC callbacks, lazy handles; standalone and hosted modes; `25` |
| Native inputs and native functions | done | assembly, objects, archives; Level 1 and Level 2 per-function native code, selective native for size; `30`, `31` |
| Engine changes | done | E1–E14 exist on the engine branch `cbc`; several are upstreamed; `13` |
| CJMP-Engine as one CBC image | done | 5 303 translation units, about 100 000 methods, runs on a device; open toolchain issues in `35`; size 26.3 MiB, parity plan in `39` |
| Size and speed | partial | compact names, method index v2, ICF, internalization, selective native code; the gap to native and the plan are in `39`; instruction flags are unmodelled (§5.3 F-15); no speed benchmarks exist |
| Reproducible output | partial | small C programs and C++ without `try` are byte-reproducible; C++ with exception handlers is not (§5.3 F-13) |
| Disassembler, `llvm-mc`, `llvm-objdump` | stubs | the disassembler decodes `mov`, `movi`, `ret` only; the asm parser accepts `mov`/`ret`; see `05`, `27` |
| Loop safepoints | not implemented | the compiler never emits `gcpoint`; matters only when the runtime requests safepoints (§5.4 F-30) |
| Literal budget (4 096 entries per method) | not implemented | the engine's limit stands; only `__cbc_image_init` is split (`06`, `07`) |
| Separate compilation (phase 2) | postponed | design in the appendix of `10` |
| Test infrastructure | partial | 38 lit tests, the suites of §2; no CI, no lit coverage for EH, atomics, calls, FP conversions (§6) |

## 4. Risk register

Re-evaluated against the tree. Resolved risks are not listed; the impact column states the consequence if the risk materializes.

| # | Risk | Impact | Mitigation / state |
|---|---|---|---|
| R1 | The engine behaves differently from what the compiler assumes (its reference documentation is partly stale) | wrong code | engine as oracle (§1), engine-side quirk catalogue (`13`, `01`), engine unit tests (§2.6), pinned engine build |
| R2 | The shadow-stack watermark is wrong: a dynamic `alloca` outlives its frame, or `stackrestore` unmaps a live segment | dangling pointers, crash on the next `alloca` under recursion or `longjmp` | `ShadowStack.*` unit tests, `c/setjmp*.c`, torture alloca/VLA cases; the missing engine tests are listed in `13` |
| R3 | A method needs more than 4 096 literals (large immediates, far branches, many `ld.fnptr`) | engine assertion in debug builds, silent corruption in release builds | **no `CBCLiteralBudget` exists**: only `__cbc_image_init` is chunked (`06`); automatic splitting is an open item (§6) |
| R4 | Interpretation overhead and call cost make C++ slow | adoption | whole-program optimization at link (`24`), native code for hot functions (`31`); no benchmark suite to measure it (§6) |
| R5 | Third-party code assumes x86-64 means SSE/inline asm | compile failures | `__CBC__`, the AArch64 no-NEON macros, the native fallback for asm and intrinsics (`31`) |
| R6 | Native code throwing C++ exceptions through CBC frames, or a CBC exception crossing a native frame | process abort | documented limit (`08`, `25`): such an exception is fatal; keep native entry points `noexcept` |
| R7 | Engine renumbers opcodes or changes the image header | every `.cbc` breaks | `CBCOpcodes.h` is generated from the engine header; header size/pool offset check (65) and the host ABI version reject mismatches cleanly; no automatic drift check (§6) |
| R8 | The GC or preemption of a hosted runtime waits for a CBC loop without calls | hang in a process that also runs Cangjie threads | none: no loop safepoints (§5.4 F-30); acceptable for single-threaded C programs and the standalone mode |
| R9 | First-call rewrite latency of huge functions | start-up stalls | no mitigation in the toolchain; start-up measurements in `35`, `39`; outlining or native code (`31`) are the levers |
| R10 | Marker exceptions (`nullcheck`) depend on the Cangjie runtime's helper library | EH or null-check traps unusable if absent | the helper library is required by the engine anyway; not probed at start-up (`__cbc_check_host` checks only the architecture) |
| R11 | Every link runs whole-program optimization and code generation | long link times for large programs | one partition, no parallel codegen; `-cbc-opt-level`; revisit separate compilation (`10` appendix) only if link time becomes the bottleneck. |
| R12 | Only one AArch64 device and one engine build are verified; no CI | latent device-specific errors (BTI, kernel, bionic versions) | `run-android.sh`, `check-bionic-symbols.sh`; add a CI job (§6) |
| R13 | The `cbc` engine branch diverges from upstream (rebases, upstreamed subsets) | merge cost, behaviour drift | engine changes are catalogued with their tests in `13` |
| R14 | Silent mis-compilation instead of a diagnostic in rarely exercised code (phi-of-landing-pad defaults, clause nulling, empty-asm tying) | wrong handler or value | §5.3 F-14, F-17: make them fail loudly |
| R15 | Over-aligned globals (alignment above 16) are aligned inside the image but not in memory | wrong results for SIMD or atomics on such data | open item in `07` (§5.3 F-17) |

## 5. Open issues

The issues below come from the review of the first commit of the toolchain (the findings `F-01`..`F-30` plus the informational `F-31`). Every finding was re-checked against the current tree (file and function named in each entry; reproductions were run with the release toolchain). Fixed findings are listed by ID in §5.5 and not described. The IDs are kept because other documents cite them.

### 5.1 Scale

| Severity | Meaning |
|---|---|
| High | silent wrong results, a crash in a common construct, or data loss |
| Medium | a feature fails or misbehaves in a narrower case; a correctness hazard that was not reproduced |
| Low | fragility, maintainability, performance, hygiene |

Confidence is stated per entry: **reproduced** (run today), **by reading** (code read, not executed), **hypothesis** (plausible cause, not confirmed).

### 5.2 High

* **F-03 Indirect call to a CBC variadic function crashes** (reproduced). Where: `llvm/lib/Transforms/IPO/ExpandVariadics.cpp`, `CBC::ignoreFunction` (`!F || F->isDeclaration()`, true for an indirect call) together with `runOnFunction`, which in `Lowering` mode erases the variadic wrapper and redirects all remaining uses of a defined variadic function to the fixed-arity `.valist` function. A direct call is expanded; an indirect call keeps the host variadic convention and reaches a function that expects a buffer. (The text of `07-ir-passes.md` that says the original name stays as a host-convention wrapper does not match the code.) Reproduction:
  ```c
  static int sum(int n, ...) { va_list a; va_start(a, n); int s = 0; for (int i = 0; i < n; i++) s += va_arg(a, int); va_end(a); return s; }
  int main(void) { int (*volatile fp)(int, ...) = sum; printf("%d\n", sum(3,1,2,3)); fflush(stdout); printf("%d\n", fp(3,1,2,3)); }
  ```
  Expected `6` and `6`; observed `6`, then SIGSEGV (`-O0` and `-O1`). A pointer to a *native* variadic function (`int (*pf)(const char*, ...) = printf`) works; that is why indirect calls are left alone. Impact: callbacks, handler tables and `printf`-style loggers that are CBC variadic functions called through a pointer. Remedy: either expand indirect variadic calls and give the address of every native variadic function a CBC wrapper that calls its `v*` variant (the design of `05-llvm-core-changes.md` §5, which needs a `v*` variant per native function), or keep a host-convention entry for address-taken variadic definitions, or at least turn the use into a diagnostic (an address-taken defined variadic function). Add a test to `c/` (`va-forward.c` covers only forwarding).
* **F-04 `std::exception_ptr`, `std::rethrow_exception`, `std::rethrow_if_nested` fail** (reproduced). Where: `libcxxabi/src/cbc_eh_select.cpp` (`header_from_unwind`, `thrown_object`, `__cbc_can_catch`, `__cbc_matches_filter`): the thrown object is assumed at `ue + 1` and the type read from a primary `__cxa_exception`; a rethrown exception is a `__cxa_dependent_exception` whose object is the primary exception's object. Reproduction (`-O0`, `-O1`, `-O2`):
  ```cpp
  struct D { int code; };
  int main() { try { std::exception_ptr ep; try { throw D{42}; } catch (...) { ep = std::current_exception(); }
                     std::rethrow_exception(ep); } catch (const D &d) { printf("code=%d\n", d.code); } }
  ```
  Expected `code=42`; observed a crash (the same with `make_exception_ptr(std::runtime_error("x"))`); `throw_with_nested` + `rethrow_if_nested` catches an `int` with garbage (`nested -1879316640`, expected `1`). No test in `cxx/` uses `exception_ptr` or nested exceptions, and `08-exceptions-and-sjlj.md` states they work. Remedy: resolve a dependent exception to its primary (check `exception_class` against the dependent class, use `primaryException`/`__cxa_get_exception_ptr`) before reading type and object in both functions; add `cxx/exception_ptr.cpp`.

### 5.3 Medium

* **F-07 No native-symbol validation by default** (reproduced; re-rated from High). Where: `lld/CBC/CBCLink.cpp` (undefined-declaration check) and `lld/ELF/Driver.cpp`; `--no-native-validation` is accepted and ignored. Without `--no-undefined`/`-z defs` an unknown name links and the program dies at load: `un.c` calling `missing_fn` links, and running it prints `assertion failed: cannot prepare method … unresolved C symbol 'missing_fn'` before any program output; with `-Wl,--no-undefined` the link fails with `CBC: undefined symbol: missing_fn`. An unrecognised `-lfoo` becomes a run-time dependency. Remedy: make the check the default for executables (PIE) and for shared products when all libraries are known; keep the opt-out. Documented limits of the check: `24`.
* **F-08 `__attribute__((destructor))` is dropped** (reproduced). Where: `CBCSynthesizeEntry.cpp`, `eraseCtorDtorLists` (erases `llvm.global_dtors` without running it). C++ static destructors are unaffected (registered through `__cxa_atexit`). A program with `__attribute__((destructor)) static void bye(void){puts("destructor ran");}` prints nothing after `main`. Remedy: from the synthesized entry, register each `llvm.global_dtors` entry that is not already covered through `__cxa_atexit` (in priority order), or run them from `__cbc_exit_handlers`; for a shared product also from the fini of the host ELF. Documented in `07`, `10`.
* **F-13 C++ output with exception handlers is not byte-reproducible** (reproduced; cause by reading). Where: `llvm/lib/Target/CBC/CBCAsmPrinter.cpp`, region emission in `runOnMachineFunction`: `for (const auto &LC : LastCall)` iterates a `DenseMap` keyed by `MachineBasicBlock *`, so the order of `M.Regions` follows pointer values. Reproduction: a C++ file with three `try` blocks built four times with `clang++ -fcbc -O1 -shared -fPIC -Wl,--cbc-emit=x.cbc` gives four different hashes; a C program and a C++ program without `try` give one. Impact: reproducible builds, build caches, diff-based tests. Remedy: iterate `Calls` (or key by MBB number), then re-check that no other pointer-ordered container reaches the output (`CBCLowerEH.cpp` also keeps `DenseMap<LandingPadInst *, …>`, used only for lookup).
* **F-14 Phi-of-landing-pad splitting defaults silently** (by reading; hypothesis, no failing program known). Where: `CBCLowerEH.cpp`, the `PadPhis` loop: an incoming value that is not directly a `landingpad` (a phi, `select`, `insertvalue` chain) gets `null`/`0` as exception pointer and selector, which would change which handler runs. The pass runs after the whole-program pipeline, where such shapes are common after inlining and merging. Remedy: handle phi-of-phi and the other producers, or `report_fatal_error` instead of defaulting.
* **F-15 Instruction flags are unmodelled** (verified in `build-release/lib/Target/CBC/CBCGenInstrInfo.inc`). Where: `CBCInstrInfo.td`: all instructions without patterns (`ADD64rr`, `MOV64ri`, `LEA_FRAME`, `LDRAW64`, `STRAW64`, `STU64`, …) carry `UnmodeledSideEffects | ExtraSrcRegAllocReq | ExtraDefRegAllocReq`; only some pseudos set `mayLoad`/`mayStore`/`hasSideEffects` explicitly. Machine CSE, sinking, LICM and dead-instruction elimination cannot touch them. A size/speed cost, not a correctness bug; not measured. Remedy: set the real flags per instruction (`mayLoad`/`mayStore` on memory forms, `hasSideEffects = 0` on arithmetic, `isReMaterializable` on `MOV64ri`/`LD_FNPTR`, see the open items of `06-backend.md`) and measure as in `39`.
* **F-17 `CBCLowerGlobals` hacks and unchecked limits** (by reading). Where: `llvm/lib/Target/CBC/CBCLowerGlobals.cpp`. (1) Landing-pad clause operands that reference placed globals are overwritten with `null` (the pass's landing-pad loop) to stop `SelectionDAGBuilder::findUnwindDestinations` from looping; a `catch ptr null` clause means catch-all, so a later pass that compares or merges pads would see unrelated pads as equal. Correctness depends on `CBCLowerEH` having recorded the real type infos in `cbc.lpad.clauses` first. (2) The image size is stored as an `i32` constant in `cbc.image` (`ConstantInt::get(Int32Ty, ImageSize)`): an image above 4 GiB truncates silently while relocation offsets are checked. (3) Empty inline asm with a tied output is "handled" by parsing the constraint string and falling back to argument 0; an output without a tie silently receives an input. (4) The data blob travels as an `MDString` in module metadata (a copy of the initialised data through IR metadata; fine below some hundreds of MiB, wasteful above). (5) Globals aligned above 16 are laid out at that alignment inside the image, but the image is only 16-byte aligned in memory (`07` open item; needs an aligned image allocation). Remedy: (1) record clauses in a side table instead of nulling operands, (2) `report_fatal_error` above `UINT32_MAX`, (3) require an exact tie or fail, (5) per `07`.
* **F-22 `crt-cbc.c`: argument handling** (reproduced; raised from Low). Where: `llvm/tools/cbc-ld/crt/crt-cbc.c`, `__cbc_args`, and `llvm/tools/cbc-ld/crt/cbc-main.c`. The host `main` of a PIE ignores its own `argc`/`argv` and the CBC side re-reads `/proc/self/cmdline`, dropping everything up to the last argument ending in `.cbc` or `.so` (meant for a launcher). A PIE run as `./prog x.so bar baz` receives `argc=2`, `argv[0]="bar"` (reproduced). The command line is read into a 4 095-byte stack buffer (silent truncation); the `malloc` of the vector is unchecked. Remedy: have `cbc-main.c` hand its `argc`/`argv` to the entry (a global set before `__cbc_entry`), and keep the `/proc/self/cmdline` path only for the shared-library case, with a growing buffer. Other crt items are Low (§5.4).

### 5.4 Low

* **F-18 `VASTART`, `VAEND`, `VACOPY` are silent no-ops** (by reading). `CBCISelDAGToDAG.cpp` (`Select`, the group with `LIFETIME_START`). Anything left after `ExpandVariadics` (an indirect call, F-03) becomes wrong code instead of an error. Remedy: `report_fatal_error` for these nodes (`GenCrashDiag=false`).
* **F-20 Fiber control block size and layout are duplicated by hand** (by reading). The engine allocates `calloc(1, 64)` (`cbc-engine/src/interpreter/shadow_stack.cpp`, struct `FcbHeader` holds only the magic); the layout is repeated in `struct __cbc_fcb` of `crt-cbc.c` (`8 + 32 + 8 + 16 = 64`) and `libcxxabi/src/cbc_exception_storage.cpp` ("Must match…"). One added field overruns the engine's block silently. Remedy: one shared header with the size constant and `static_assert`s on both sides.
* **F-21 Shadow stack** (engine, partly re-verified). Fixed since the review: the dead helper `LocalsBeforeSavedRegs` and the unused `shadowPad` are gone. Still: overflow is a process `FATAL` (`MapSegment`, `ShadowAlloc`: `kMaxRequest` = 1 GiB), not a guest-visible stack-overflow exception; segments are `mprotect`ed read-write in full without `MAP_NORESERVE`; malformed-input `FATAL`s in the rewriter (`untypedMemSize % 16`, `usesAlloca > 1`, `lea.frame` displacement) abort instead of failing the method (*not re-verified:* a loop crossing a segment boundary mapping and unmapping a segment per call). Missing engine tests: see `13`.
* **F-22 (rest)** `__cbc_check_host` (`crt-cbc.c`) hardcodes the `utsname` offset `65 * 4`, accepts only the flavour the crt was built for and exits with status 127 and no message; `__builtin_exit` and `__builtin_puts` exist in the production crt only for GCC torture built with `-Wno-implicit-function-declaration`; handlers registered while the exit handlers run are never executed (`cbc_exit_run` fixes its bound at entry).
* **F-24 Hand-duplicated encoder constants** (by reading). Opcode numbers are now generated into `CBCOpcodes.h` (§1), but `CBCFileWriter.cpp` still hardcodes the header size (`Base = 65`) and the term-id base, and `appendULEB`/`appendSLEB` are defined separately in `CBCAsmPrinter.cpp`, `CBCFileWriter.cpp` and `MCTargetDesc/CBCEncoding.cpp`. A change of the engine's header or `RegGroup` nibble assignment is not detected by any test. Remedy: one `CBCEncodingUtils.h`; a lit test that checks the header size against the writer; regenerate `CBCOpcodes.h` in CI and diff.
* **F-25 Disassembler and asm parser are stubs.** `Disassembler/CBCDisassembler.cpp` (`decodeCBCInst` handles `MOV64rr`, `MOV64ri`, `RET`), `AsmParser/CBCAsmParser.cpp`: `llvm-mc`, `llvm-objdump` and text round trips do not work for CBC. Remedy and cost: `27`, `05`.
* **F-26 Calling-convention scaffolding.** `CBC_Native = 128` and `CBC_Entry = 129` in `llvm/include/llvm/IR/CallingConv.h`, `AsmWriter.cpp`, `LLParser.cpp`, used by nothing in the backend (there is one preserved-register mask for every call by design, `06`). The IDs may collide with a future upstream assignment. Remedy: remove them.
* **F-27 `ExceptionHandling::Wasm` is borrowed for CBC.** `Triple::getDefaultExceptionHandling` (`llvm/lib/TargetParser/Triple.cpp`) and `CBCAsmInfo.cpp` (`ExceptionsType`); `getExceptionPointerRegister`/`getExceptionSelectorRegister` in `CBCISelLowering.cpp` are unused leftovers (the selector register `IR12` is callee-saved). A dedicated `ExceptionHandling::CBC` was proposed (`05` §4.3) and not done; the effects of the Wasm EH path were never examined.
* **F-28 `ExpandVariadics` is edited for every target.** Invoke expansion is enabled for all targets (`expansionApplicableToFunctionCall`, `expandCall`), and the register-save size 176 and x86-64 slot rules are hardcoded in the shared pass; the `if (ABI->hasRegisterSaveArea()) { … } else {` block leaves the old code unindented. Upstreaming would need these generalized or gated.
* **F-29 Hygiene.** (1) `report_fatal_error` with default arguments aborts, and `ld.lld` then ends in a signal with exit code `-2`: only `CBCISelDAGToDAG` ("cannot select") and `CBCRejectUnsupportedIR` pass `GenCrashDiag=false`; most of the other 45 `report_fatal_error` call sites in `llvm/lib/Target/CBC` use the default (not reproduced per site). (2) Machine-specific paths: `cbc-stdlib-tests/run.sh` falls back to `/home/andrew/dev/hotfix-sdk/...`; several scripts default to `/home/user/dev/...` (`abi-parity/run.sh`, `standalone/run.sh`, `native/run.sh`, `cjmp-engine/link.sh`). The review also found them in a `build_install.sh` of the engine that no longer exists.
* **F-30 No loop safepoints.** No pass inserts `gcpoint` (the opcode exists only in `CBCOpcodes.h`; see `01` §5.2). A loop without calls never reaches a safepoint, which matters only when the host runtime requests one. Remedy: insert `gcpoint` on back edges of call-free loops (`-cbc-loop-safepoints`, an IR pass, with an empty liveness entry), measured against code size.

### 5.5 Resolved since the review (not repeated)

F-01 (`__cbc_args` feeds `main`; only the crt limits remain, F-22), F-02 (C2 convention returns two registers; `ldiv`/`lldiv` return the right remainder), F-05 (the Cangjie encoder writes `untypedMemSize`/`usesAlloca`; only ClangCBC images are loadable by this engine, `13`), F-06 (atomics and fences, 8/16/32/64-bit), F-09 (host `long double`, native fallback), F-10 (128-bit divide/remainder and float conversions), F-11 (emulated TLS), F-12 (`__attribute__((used))`), F-16 (owned strings in the extraction loop of the lld CBC link; `cbc-ld` no longer exists), F-19 (function descriptors replaced by the trampoline table), F-23 (heuristics of `cbc-ld`; the pipeline level is `-cbc-opt-level`), and in F-29 the `build.sh` `PREFIX` handling, the stale torture log and the "AArch64 flavour not implemented" error. Informational finding F-31 (documented decisions) is §5.7.

### 5.6 Verified correct

Examined (mostly with a probe) and sound at the time of the review; the suites of §2 keep guarding them: x86-64 and AArch64 trampolines (all frame-exit sites save and restore the shadow-stack token; alignment holds); `byval` struct arguments (a callee modifying its copy does not change the caller's); CBC-to-CBC aggregate returns; source-level inline asm with constraints and empty-asm barriers; packed and 16-bit loads and stores (two byte accesses); over-aligned stack objects; C++ exceptions (nested try/catch, rethrow, `catch(...)`, cleanups, throwing destructor, `std::uncaught_exceptions`, hierarchies, in loops with `std::vector` locals) identical to native at `-O0` and `-O2` (apart from F-04); `setjmp`/`longjmp` lowering within its limits (fatal if the function also has a C++ handler; every call in such a function becomes an `invoke`, which costs size); the numeric differential test of §2.8; `RegGroup` selectors against the engine's enum, branch relaxation and displacement patching for the 16-bit, split-nibble and wide forms; floating-point condition codes for ordered and unordered predicates.

### 5.7 Accepted limitations (not defects)

Division by zero is checked only in sanitizer mode (otherwise undefined behaviour; a debug engine asserts); `__builtin_return_address` and `__builtin_frame_address` are limited (`06`); native callbacks across threads and `pthread_create` of bytecode functions are governed by `14`, `25`; an exception crossing a native frame is fatal; `__cbc_eh_check` aborts for engine-originated exceptions seen in a pad (the reporting model of `08`). The earlier engine decisions the review listed (code-record format change, `STORE_LONG_FRAME`, `hasTailReg`, 32-bit reference counts, `FATAL` on unknown opcodes, no version byte) are recorded in `13`.

### 5.8 Order of work

1. F-03 and F-04 (wrong code or crash in common C/C++ constructs), with tests in `c/` and `cxx/`.
2. F-22 (argument handling in PIEs), F-08, F-07 (default validation): turn silent or late failures into immediate ones.
3. F-13, F-14, F-17: determinism and silent defaults in lowering.
4. F-18, F-29(1): loud failures instead of no-ops and crashes.
5. F-15: instruction flags, then measure size.
6. F-20, F-24, F-26, F-27, F-28, F-30: maintenance.

## 6. Open items and potential improvements

Defects are in §5; this section collects test infrastructure and roadmap items. Estimates are engineer-days or -weeks for someone who knows the backend.

**Tests**

* **Lit coverage of the backend and passes** (S–M, 1–2 weeks for the core). Only 13 CodeGen tests exist; the following are guarded only by end-to-end programs: integer/FP selection and compares (all 16 FP predicates), FP conversions and libcalls, negative and large displacements (an engine quirk, `01`), stack-passed arguments and the tail register, `byval`, `sret` and two-register returns, function pointers (`ld.fnptr`, `call.c.indirect`), varargs buffers, atomics (`cmpxchg`, RMW expansion, fence), EH regions and landing-pad lowering (`CBCLowerEH`), `setjmp` lowering, dynamic `alloca` (`usesAlloca`), many untyped slots (> 512 and up to 65 535, and the error beyond), the native table. Use the existing `-cbc-print-instructions` listing or add `update_llc_test_checks.py` support for CBC.
* **Regression tests for the open issues**: `c/` for F-03 (indirect variadic call), F-22 (argument vector of a PIE called with a `.so` argument), `cxx/exception_ptr.cpp` for F-04, a destructor-attribute test for F-08, a determinism test for F-13 (build twice, compare `--cbc-emit` bytes).
* **Encoding oracle** (M, 1 week): link the engine's instruction parser/raw disassembler into a test that decodes every instruction form the writer emits and compares operand values; the writer is the only producer of the format, so a drift between `CBCOpcodes.h` and the engine is otherwise found only when a program fails. Starting points: `cbc-engine/test/cbc_disasm_test.cpp`, `cbc-engine/tools/dis`, `isa-scan`. A **loader check** in the same spirit (load a produced image, resolve every method, rewrite every method without executing) catches frame-layout, liveness and exception-region mistakes cheaply; engine-side verification notes are in `cbc-engine/agents/cbc_verification.md`.
* **Check the generated opcode table** (S): a script that regenerates `CBCOpcodes.h` from the engine header and fails on a diff.
* **The numeric differential test and a generator-based differential test** (csmith/YARPGen, native versus CBC at `-O0/-O2`) are not in the tree (S to add the numeric file of §2.8; M for a generator run with a stored seed list).
* **llvm-test-suite and libc++ tests** are not wired up. The GCC torture corpus (copied into `cbc-stdlib-tests/gcc-c-torture`) is the only imported suite. `SingleSource` programs, sqlite3/lua/minisat and a libc++ `test/std` subset are the next candidates; an expectation list of unsupported tests belongs in the tree if they are added (M).
* **Benchmarks** (M): no speed benchmark exists for CBC against native or against the Cangjie producer; size is measured in `39`, speed is not. A fixed set (a few `SingleSource/Benchmarks`, the 21 functions of `cjmp-engine/micro/m.c`) with a script that prints instructions per function and run time would make R4 of §4 measurable.
* **CI** (M): a job that builds the compiler, runs the lit suites and `run.sh` on x86-64 with a pinned engine, plus an optional device job for `run-android.sh`. Today every run is manual (§2.9).
* **Stale test material**: `clang/test/Driver/cbc-android.cpp` still says code generation for the flavour is not implemented; `cbc-stdlib-tests/remaining-issues.md` predates the native fallback and the removal of the `byval`/`__int128` rejections (the torture exclusions are explained in `run.sh` and `31`); the `cbc-stdlib-tests/gcc.dg` sources are not run.
* **Engine tests** listed in `13` as missing: `lea.frame` bounds, `usesAlloca = 0`, unwinding through an `alloca`'ing frame, the GC reproducer with a managed frame above a C frame.

**Roadmap items** (designed, not scheduled)

* **Literal budget** (M–L): count literals per method, hoist or share large immediates, split functions at the limit; today the engine's 4 096-entry limit stands (R3).
* **Loop safepoints** (S): F-30.
* **Instruction flags and size work** (S–M): F-15, then the parity plan of `39` (selective native, ICF, name and index compaction already done).
* **Outlining** of inline asm and `long double` code out of `main` so that the remaining torture exclusions can run (`31 §12.1`).
* **Disassembler** (M–L): `27`.
* **AArch64 Linux (non-Android) flavour** and other hosts: `26-cbc-as-native-flavor.md` (deferred flavours).
* **Separate compilation (phase 2)** (9 engineer-weeks, postponed indefinitely): ELF-based CBC objects with padded-LEB relocations, module-local `CBCLowerGlobals`, `lld/CBC` without whole-program optimization, image numbering, COMDAT selection, cross-image relocations; exit criterion: `-c -fno-lto` produces CBC code, link time under 1 s for 100 translation units, mixed bitcode/object links. Design in the appendix of `10`; revisit only if link time (R11) becomes the bottleneck. Its tests would be the same programs built with separate code generation: COMDAT data shared between objects has one address program-wide, `extern` data defined in another object, `extern` native data through image-of relocations, pointers between images in initializers, and over-aligned data shared between objects as a link error.
