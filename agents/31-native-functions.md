# 31 — Native and bytecode functions in one product

A `-fcbc` product is a host ELF that carries a CBC image. This document specifies how individual functions of one program are compiled either to **bytecode** (the default) or to **host machine code** (x86-64, AArch64) inside the same product: the per-function mode (attribute, mode list, classifier), the unsupported-construct predicate and automatic fallback, the link-time partition into a bytecode module and a native module, calls, data, constructors and aliases across the boundary, the measured call costs, and the use of the mechanism to make a product smaller (selective native code). It does not specify how native *inputs* (`.S`, `.o`, native archives) enter the link or how bytecode finds native symbols (the native symbol table): that is `30-native-inputs-and-asm.md` (originally docs 30 and 34).

Level 1 is the explicit choice (`[[clang::cbc(native)]]`, `-fcbc-mode-list=`); Level 2 adds a classifier that chooses `native` for functions CBC cannot represent. Level 2 reuses all of Level 1; its only addition is *who decides*.

Related: `30 §4.2` (symbol-flow rules R1–R8 for native inputs) and `34` (native symbol table), `25` (wrap, trampoline table, N2C stubs), `29` (C2 call contract), `07 §3` (`CBCLowerGlobals`, image base), `08` (exceptions), `24` (lld CBC link), `39 §11` (small functions as native code, size).

Paths are relative to `llvm-project-upstream`. "N" is the native module, "C" the bytecode module of the partition (§5.1).

## 1. Overview

### 1.1 Goal and principle

> A construct CBC cannot represent is never a build failure by default. The function that contains it becomes host code; everything else stays bytecode.

Three requirements follow.

1. **Precise.** The function that contains the construct is marked, not its callers: no "infection" by inlining (§4.2).
2. **Predictable.** One predicate (`CBCUnsupported`, §3.3) decides both "fall back" and "reject"; the user can see and control the decision (§2.5, §7).
3. **Safe.** When fallback is impossible (§5.4) the error names the function, the construct or the call chain, and the fix.

Without the mechanism, inline assembly, target SIMD intrinsics, x87/quad `long double`, `_Float16`/`__bf16` arithmetic, ifunc, `naked` bodies and file-scope asm stop the build. The user-visible alternative to the mechanism is a separate native `.so` plus `-l`.

### 1.2 Decisions in one page (as built)

1. The product is already a host ELF with a deferred native link, so native code needs **no new artifact**: the native part is one more object in that link, placed before the native inputs (`30 §6`, §5.11).
2. Mode is a per-function property of the definition. Precedence: mode list > attribute > classification > TU default (§2.1).
3. The split into C and N happens **at link time, before optimization**: no inlining across the boundary by construction. The prelink inliner (clang `-c`) is kept out by `CBCTTIImpl::areInlineCompatible` plus `always_inline` propagation in the classifier (§4.2, §5.2). The classifier adds no `noinline`.
4. **Shared globals are reached from native code through pointer slots** `__cbc_shared.<g>`, filled by a synthesized constructor `__cbc_native_bind` (priority 0, first) with the image address of the variable (§5.8). There is no `__cbc_image_base + offset` scheme.
5. Constructors stay in the bytecode static-initialization sequence; a native constructor is a declaration there and is called by name (§5.9).
6. `CBCUnsupported.{h,cpp}` is the single predicate used by the classifier, by `CBCRejectUnsupportedIR` and by the Sema diagnostics (§3.3).
7. **`main` and `__cbc_*` are never marked native.** What they still contain after optimization is rejected, because the pre-optimization predicate would flag arithmetic that optimization folds away (§4.3).
8. **Vector parameters are fine between bytecode functions**; only calls to host-ABI declarations and native callees with vector/fp80/fp128/half signatures force a caller native (§5.3).
9. `-fcbc-fallback=native` and `-fcbc-simd=native` are the defaults on x86-64 and AArch64, justified by the measured call costs (§6.2).
10. A native-hint list (`[native-hint]`, §2.3) lets a tool propose functions; the link honours what the partition allows and withdraws the rest without error (§8.5).

## 2. Modes and how they are chosen

### 2.1 Semantics

A function has a **mode**:

| Mode | Meaning |
|---|---|
| `bytecode` | compiled to CBC. If the function contains something CBC cannot represent: **hard error** naming the construct (`CBC: unsupported IR in 'f': inline assembly`) |
| `native` | compiled by the host back end into the product's ELF `.text` |
| `auto` | decided by classification (Level 2, §4); **the default** |

Mode applies to a function *definition*: C++ member functions, lambda call operators and template instantiations included.

**Precedence (highest first):** mode list > `[[clang::cbc(…)]]` > Level 2 classification > TU default `-fcbc-default-mode={bytecode|native|auto}` (default `auto`). The list exists to override code that cannot be patched, including a wrong annotation. When the list overrides a conflicting attribute, `-Rcbc-native` reports it.

Calls and addresses use existing mechanisms (§6.1): bytecode → native by the native table (`34`), native → bytecode through the function's N2C stub (`29`).

### 2.2 Attribute

```c
[[clang::cbc(native)]]     void kernel(float *x, int n);   // C23 / C++11
__attribute__((cbc(native))) void kernel2(float *x, int n); // GNU
[[clang::cbc(bytecode)]]   void hot_scalar(void);
[[clang::cbc(auto)]]       void undo_a_broader_rule(void);
```

* One attribute with one keyword argument. `CBCMode` in `clang/include/clang/Basic/Attr.td` (`InheritableAttr`, `Subjects = [Function]`, `Spellings = [Clang<"cbc">]`, enum argument `native|bytecode|auto`), handler `handleCBCModeAttr` in `clang/lib/Sema/SemaDeclAttr.cpp`. `auto` is a keyword in C23/C++; `clang/lib/Parse/ParseDecl.cpp` accepts it as the argument by a special case.
* **Accepted and ignored without `-fcbc`** and on non-CBC targets, with no warning, so one source tree builds both ways and annotations can stay in the code (`clang/test/Sema/cbc-attr-nocbc.c`).
* Allowed on declarations and definitions. Redeclarations must agree (`err_cbc_mode_mismatch`; merge in `SemaDecl.cpp`, `mergeDeclAttributes`). On a declaration whose definition is in another TU the attribute is a **promise** checked at link time (§5.5).
* Block ranges: `#pragma clang attribute push([[clang::cbc(native)]], apply_to=function)` … `pop`. There is no dedicated pragma.
* `main` with `native` is `err_cbc_native_main` (`main` is the CBC entry; move the work to a helper). A call to a `cbc(native)` + `always_inline` function from a `cbc(bytecode)` function or from `main` is `err_cbc_always_inline_native` (an `always_inline` callee bypasses TTI, so the caller would have to become native; from any other caller the classifier makes the caller native, §4.2).
* Not allowed on variables and types (attribute subject). Sema does not reject `cbc(bytecode)` on a `naked` function or on an ifunc resolver: a `naked` body is rejected by `CBCRejectUnsupportedIR` at link; an ifunc resolver is made native by the partition regardless of its mode (§5.10).

### 2.3 Mode list

`-fcbc-mode-list=<file>` (repeatable; mirrors `-fsanitize-ignorelist=`) and `--cbc-mode-list=<file>` for lld. The driver forwards the compile-time files to the CBC link (`clang/lib/Driver/ToolChains/CBC.cpp`), so one list serves both stages.

Format: `llvm::SpecialCaseList` (globs, `#` comments, later lines win over earlier ones, files in command-line order). Sections are the modes:

```
# cbc-modes.txt
[native]
src:third_party/simd/*.c          # every function defined in these files
fun:*_avx2_*                      # IR (mangled) name glob
name:fastmath::*                  # qualified source name (demangled)
[bytecode]
fun:fastmath_scalar_fallback      # force bytecode inside a native-by-file region
[auto]
src:third_party/simd/portable.c
[native-hint]
fun:_Z3foov                       # see below
```

Prefixes: `src:` (the file containing the **definition**; a header function matches the header), `mainfile:` (the TU's main file), `fun:` (IR/mangled name), `name:` (qualified source name, demangled). Implementation: `class CBCModeList : SpecialCaseList` (`llvm/include/llvm/Support/CBCModeList.h`, `llvm/lib/Support/CBCModeList.cpp`), shared by clang and lld. The entry with the greatest (file index, line) wins, the `NoSanitizeList::containsPrefix` rule. A `[native]` entry for a function with no unsupported construct is legal (it just runs natively).

**`[native-hint]`.** A function listed here becomes native when the partition allows it and stays bytecode, without an error, when it does not. The link withdraws the hint and partitions again for a function that contains C++ exception handling (an error in `[native]`, §5.4), is part of the CBC runtime or entry, has a signature that cannot cross the boundary, forces a caller that cannot be native (`cbc(bytecode)`, runtime name, exception handling), or uses a thread-local variable that bytecode shares. A hint never overrides a source attribute or an earlier `[native]`/`[bytecode]` decision, and the compiler ignores it (it is applied by the link only, `cbc::applyModeList`). `--cbc-native-remarks` reports each withdrawal (`stays bytecode (native hint withdrawn: …)`). It exists for lists made by a tool, for instance one that chooses functions by size (§8.5).

Where each form of match is resolved:

| Binding time | Component | Sees |
|---|---|---|
| compile | `CBCModeResolver` (`clang/include/clang/AST/CBCModeResolver.h`), shared by `CodeGenModule` (`CodeGenModule.cpp`, next to the `cbc` function attribute) and Sema (`Sema::shouldDiagnoseCBCUnsupported`) | source file of the definition (`SourceManager`), qualified and mangled names, attribute, `-fcbc-default-mode` |
| link | `cbc::applyModeList` (`lld/CBC/CBCPartition.cpp`), per module **before** `linkInModule` (`lld/CBC/CBCLink.cpp`) | `Module::getSourceFileName()` and IR names (`name:` via `llvm::demangle`); bitcode from earlier compiles (prebuilt `.a`) can be re-moded without recompiling |

At link time `src:` and `mainfile:` both match the module's source file name **as written on the compile command line** (`m.c`, not `*/m.c`), not the headers; the link has no per-function include information. A link-only list with `src:*/k.h` therefore finds nothing for a header-defined function and the function stays bytecode, silently; use `fun:` or `name:` at link time (the open question of recording the file per function is §12.2). `-fcbc-default-mode` is a compile-time option only: its effect is baked into the IR attributes.

### 2.4 IR encoding

| Attribute / metadata | Meaning |
|---|---|
| `"cbc"` (function) | compiled under `-fcbc` |
| `"cbc-mode"="native"\|"bytecode"` | explicit mode (absent = `auto`) |
| `"cbc-mode-origin"="…"` | where the mode came from (attribute, `mode list file:line`, `-fcbc-default-mode`), for remarks |
| `"cbc-native-hint"` | the native mode came from `[native-hint]` (link only) |
| `"cbc-auto"="<reason>"` | set by the classifier: why the function is native |
| `"cbc-export"`, `"cbc-addr-taken"` | set by the partition on bytecode functions that native code calls / takes the address of (N2C stub, `25`) |
| `"cbc-native-slot"` | set on the declaration of a native function that bytecode calls: reached through the native table (`34`) |
| `!cbc.mode.decls` | one node `!{name, mode, source file}` per annotated declaration in the TU, for the declaration check (§5.5) |
| module flag `"cbc-fallback-error"` | the TU was compiled with `-fcbc-fallback=error`: the classifier does nothing |

Declarations carry `"cbc-mode"` too.

### 2.5 Policy options

| Option | Values | Default | Meaning |
|---|---|---|---|
| `-fcbc-fallback=` (lld `--cbc-fallback=`) | `native`, `error` | `native` | `error`: the classifier is off, the Sema warnings return (§3.4), `CBCRejectUnsupportedIR` reports with function and construct named |
| `-fcbc-default-mode=` | `auto`, `bytecode`, `native` | `auto` | TU default; compile time only. `bytecode` means "classify but never fall back" for that TU |
| `-fcbc-simd=` | `native`, `portable` | `native` (both flavours) | SIMD macro policy (§3.4) |
| `--cbc-native-clone=` (lld only; pass it with `-Wl,`; there is no clang spelling) | `internal`, `none` | `internal` | §5.3 |
| `-fcbc-mode-list=` / `--cbc-mode-list=` | file | | §2.3 |
| `-Rpass=cbc-native-fallback` | remark | off | classifier: which function, why, where (§7) |
| `-Rcbc-native` (lld `--cbc-native-remarks`) | remark group | off | which functions are native, clones, native→bytecode edges |
| `--cbc-print-partition` | flag, prints to stdout | off | partition result (§7) |
| `-Wno-cbc-native-hot` (lld `--no-cbc-warn-native-hot`) | warning | on | native loop calling bytecode (§6.3) |
| `--cbc-save-native=<prefix>` | | | write the native part as `<prefix>.ll` and `<prefix>.o` (debugging; used by `lld/test/ELF/cbc-native-alias.ll`) |
| `--cbc-host-builtins=<archive>` | | driver finds the NDK compiler-rt on Android | host compiler-rt builtins linked with native code, so fp128/atomic libcalls resolve |

Everything is also settable per function (attribute) and per path/name (mode list).

## 3. What CBC cannot represent: the predicate (Level 2)

### 3.1 Catalogue

One predicate decides which functions need host code. `llvm/lib/Target/CBC/CBCUnsupported.cpp` implements it as `CBCUnsupportedKind` values; the table gives the construct, the kind, and what happens when the function is bytecode (`mode=bytecode`, `main`, or `-fcbc-fallback=error`).

| Construct (IR form) | Kind | If it stays bytecode |
|---|---|---|
| non-empty inline asm (`call asm "…"`), `naked` bodies | `InlineAsm` | link: `CBC: unsupported IR in 'f': inline assembly` (`CBCRejectUnsupportedIR`). Empty asm (`asm("" ::: "memory")`) is a barrier expanded by `CBCLowerGlobals` and is not flagged |
| target intrinsics `llvm.x86.*`, `llvm.aarch64.*`, `llvm.arm.*`, `llvm.read_register`, `llvm.write_register` | `TargetIntrinsic` | same, naming the intrinsic |
| `x86_fp80`, `fp128`, `ppc_fp128` as a value, operand, load/store type, in aggregates/vectors | `FPType` | same |
| `half`, `bfloat` value or operand (arithmetic, `fp16_to_fp`, `bf16_to_fp`) | `HalfType` | same (without the predicate this was an anonymous `CBC cannot select` abort) |
| a call to a **declaration** (host ABI) whose type passes or returns a vector, fp80/fp128, half/bfloat | `VectorSignature` / `FPSignature` | same |
| the function's own signature contains fp80/fp128/half/bfloat | `FPSignature` | same |
| module-level asm (`getModuleInlineAsm()`) | not a function kind | `CBCRejectUnsupportedIR` fails with `<module>: module-level inline assembly`; with fallback it moves to N (§5.10) |
| `GlobalIFunc` | not a function kind | `CBCRejectUnsupportedIR` fails with `ifunc`; with fallback the ifunc and its resolver move to N (§5.10) |

Explicit `target("…")`/`target_clones`/`target_version` features beyond the module baseline are advisory (§3.4), not part of the predicate. C++ `invoke`/`landingpad` combined with any construct above forbids fallback (§5.4). `__builtin_setjmp`, nested-function trampolines and `thread_local` shared across modes are not unsupported by themselves (§5.4).

A **vector in the function's own signature** is *not* unsupported: the CBC calling convention splits vector parameters, and several GCC torture tests pass vectors across non-inlined bytecode calls. Vectors matter only at the host-ABI boundary: a call to a declaration, or a native callee with such a signature, forces the caller native (§5.3).

### 3.2 Constructs that are not unsupported

These compile and link and are therefore not in the catalogue: `__builtin_prefetch`, `__builtin_trap`, `__builtin_return_address`, `__builtin_readcyclecounter`, `__builtin_cpu_supports`, `__int128`, `_BitInt(256)`, portable `vector_size` operations (scalarized by ISel), generic-IR intrinsics from the real x86 headers (`_mm_add_ps`, `_mm_mul_ps`, `_mm_sqrt_ps` become `fadd`/`fmul`/`llvm.sqrt` on `<4 x float>`; `_mm_movemask_ps` becomes `llvm.x86.sse.movmsk.ps`, which is native), 16-byte atomics (`__atomic_*` libcalls), TLS (emutls). Whether the first group *runs* correctly in bytecode is not verified (§9); if one turns out to miscompile it moves into the catalogue: a table row plus a predicate clause, nothing else.

`-c` under `-fcbc` runs `buildPerModuleDefaultPipeline(FullLTOPreLink)` with the **CBC** target machine, whose TTI has no vector registers, so nothing is vectorized in bytecode and no per-function vectorizer gate is needed. Native functions are vectorized at link time with host TTI, which is why N has its own host pipeline (§5.11).

### 3.3 API and consumers

`llvm/lib/Target/CBC/CBCUnsupported.{h,cpp}`:

```cpp
enum class CBCUnsupportedKind { InlineAsm, TargetIntrinsic, FPType, HalfType, VectorSignature, FPSignature };
struct CBCUnsupportedReason { CBCUnsupportedKind Kind; const Instruction *I; std::string Detail; std::string str() const; };
bool cbcSignatureLowerable(const FunctionType *FT);   // false: vector, fp80/fp128, half/bfloat (also nested in aggregates)
bool cbcFunctionNeedsNative(const Function &F, CBCUnsupportedReason *Why = nullptr, bool IgnoreSignature = false);
bool cbcClassifyModule(Module &M);                    // the classifier (§4)
class CBCNativeClassifyPass;                          // new-PM wrapper
```

* `cbcFunctionNeedsNative` returns the first reason (instruction and detail). `IgnoreSignature` is used for `always_inline` functions, which never survive as call targets.
* `CBCRejectUnsupportedIR` (`llvm/lib/Target/CBC/CBCRejectUnsupportedIR.cpp`) consumes the same predicate: it fails only for functions that are still bytecode and still unsupported, naming function and construct, and for module asm and ifunc.
* The partition uses `cbcSignatureLowerable` as `sigLegal` (§5.3); the Sema warnings use the mode resolver (§3.4).
* Not done: a probe stage that trial-selects functions the predicate accepts and demotes on ISel failure. ISel failures (`CannotYetSelect` in `CBCISelDAGToDAG.cpp`) are `report_fatal_error`, not recoverable without a fatal-error handler and `CrashRecoveryContext`, and CBC passes are module-oriented. The catalogue plus a corpus test (§12.4) is cheaper and deterministic.

### 3.4 Frontend

**Headers.** The compat stubs for `<immintrin.h>`, `<arm_neon.h>`, `<cpuid.h>` and friends are gone; the real clang resource headers are used (`llvm/tools/cbc-ld/crt/include/` keeps only `bits/` and the libc++ configuration). Intrinsics that lower to generic IR keep working in bytecode; those that map to `llvm.x86.*`/`llvm.aarch64.*` make *that function* native.

**SIMD macros: `-fcbc-simd=`.**

| Value | Meaning |
|---|---|
| `native` (default, both flavours) | host SIMD macros stay defined; SIMD code paths compile and their functions fall back to native |
| `portable` | undefine the SIMD feature macros so portable code takes scalar paths and nothing becomes native: on x86-64 `__SSE3__`…`__AVX512*__`, `__FMA__`, `__BMI*__`, `__AES__`, … (the SSE2/MMX baseline stays, SysV needs it); on AArch64 `__ARM_NEON*` and the crypto/SVE feature macros, plus `-target-feature -neon` |

`-fcbc-simd=portable` on x86-64 only undefines macros (`clang/lib/Frontend/InitPreprocessor.cpp`); it never changes `target-features`. The driver logic is in `Linux::addClangTargetOptions` (`clang/lib/Driver/ToolChains/Linux.cpp`); tests `clang/test/Driver/cbc-simd.c`, `clang/test/Preprocessor/cbc-aarch64-no-neon.c`. AArch64 defaults to `native` because the measured call costs favour it: real NEON helpers become native functions, about 20x faster than the interpreted scalar fallback (§6.2).

**Sema warnings.** `-Wcbc-unsupported` (inline asm, target builtins, target attributes) and the long-double diagnostics (`DiagnoseCBCInlineAsm`, `DiagnoseCBCTargetBuiltin`, `DiagnoseCBCTargetAttr`, `DiagnoseCBCLongDouble*` in `clang/lib/Sema/SemaCBC.cpp`) fire **only with `-fcbc-fallback=error`**, and not inside a function that is native by attribute, list or default mode (`Sema::shouldDiagnoseCBCUnsupported`, test `clang/test/Sema/cbc-attr-list.c`), nor in system headers. The `'%Lf'` format check is unrelated and stays.

**`target("…")`.** A function with explicit target features CBC does not model is not unsupported by itself (the features are ignored; it links). It stays bytecode unless it contains something in §3.1: the author wrote portable code in an AVX2-tuned function and interpreting it is correct, only slower. `target_clones`/`target_version` generate an ifunc and therefore go native (§5.10). A flag `-fcbc-fallback-target-attr` that makes every such function native is not implemented (§12.3).

## 4. The classifier

### 4.1 Where it runs

`CBCNativeClassifyPass` is a module pass registered by `CBCTargetMachine::registerPassBuilderCallbacks` (`llvm/lib/Target/CBC/CBCTargetMachine.cpp`) at the **pipeline-start** extension point. `PassBuilder`'s constructor calls the target's `registerPassBuilderCallbacks`; clang builds its `PassBuilder` with the CBC target machine, and the start EP is invoked by the per-module, ThinLTO-prelink and `O0` pipelines. Since `-fcbc -c` uses the `FullLTOPreLink` flavour of the per-module pipeline, the pass runs **before clang's inliner at every optimization level, including `-O0`**.

At link, `linkToMemory` calls `cbcClassifyModule` directly on the composite before the partition (§5.1), unless `--cbc-fallback=error`. The second run is idempotent; it marks bitcode produced before the feature existed and respects `--cbc-mode-list` overrides. Running at both ends is what makes the prelink protection effective and the link's decision authoritative. The pass does nothing for modules without the `CBC` module flag or with `cbc-fallback-error`. A TU compiled with `-fno-cbc` gets none of it (it is native).

### 4.2 Algorithm

Linear over one module:

1. For each function definition without an explicit mode, compute `cbcFunctionNeedsNative`. A function with `cbc-mode=native` is native; one with `cbc-mode=bytecode` is skipped (a violation reported later by the reject pass). `main` and `__cbc_*` are skipped (§4.3).
2. Set `"cbc-mode"="native"` and `"cbc-auto"="<reason>"` on each function that needs native code. `always_inline` functions are checked with `IgnoreSignature`.
3. **Propagate through forced inlining.** If a native function is `always_inline`, every caller without an explicit mode becomes native too (reason `inlines always_inline 'g', which needs native code`), transitively. LLVM's inline cost evaluates `always_inline` before attribute compatibility (`llvm/lib/Analysis/InlineCost.cpp`: the `AlwaysInline` check precedes `functionsHaveCompatibleAttributes`), so TTI cannot stop it, and all x86/NEON intrinsic wrappers in the resource headers are `__always_inline__`. Without this step `_mm_movemask_ps` → `llvm.x86.sse.movmsk.ps` would land in the wrapper's caller and, after later inlining, in *its* callers.
4. Emit an `OptimizationRemark("cbc-native-fallback")` per marked function with the reason and the `DebugLoc` of the first offending instruction (`-Rpass=cbc-native-fallback`, §7).

No `noinline` is added: the TTI hook (§5.2) already stops the prelink inliner, and `noinline` would also block native-into-native inlining later. Upward forcing for illegal signatures is not done in the classifier; the partition does it from the final signatures (§5.3).

### 4.3 `main` and entry points

`main` and every `__cbc_*` function are never marked: the pre-optimization predicate flags things optimization folds away (constant `long double` arithmetic, for one). What they still contain after O2 is rejected by `CBCRejectUnsupportedIR` as `unsupported IR in 'main': inline assembly`, the same text an explicit `cbc(bytecode)` or `--cbc-fallback=error` gets. The way out for a program whose `main` really contains such a construct is to move the code into a helper (which then becomes native), or outlining (§12.1, not implemented). This is why the GCC torture tests with non-empty asm in `main` (`pr121957`, `pr123625-3`) and about 25 with `long double` arithmetic in `main` stay excluded in `cbc-stdlib-tests/run.sh`.

## 5. The partition at link time

### 5.1 Pipeline

Everything happens in `lld/CBC/CBCLink.cpp::linkToMemory` and `lld/CBC/CBCPartition.cpp`, between "IR-link all modules and archives" and "construct the CBC target machine / O2":

```
1. IR-link everything; apply --cbc-mode-list to each module before linkInModule
2. cbcClassifyModule on the composite (Level 2; skipped for --cbc-fallback=error)
3. partitionComposite: mode seeds, hint demotion, upward forcing, clones, data placement,
   renames, stubs, CloneModule split → module C (bytecode) and module N (native)   ← before any optimization
4. O2 + CBC pipeline on C with the CBC target machine
5. compileNativeModule: host O2 pipeline + host code generation of N → temp .o
6. wrap: blob + stubs + N.o + native inputs (30) → deferred link
```

Splitting before O2 gives the rule "no inlining across the mode boundary" by construction: inlining a bytecode body into native code would drag `llvm.cbc.*`/emutls into host ISel, and the reverse reintroduces unsupported constructs.

### 5.2 Keeping the prelink inliner out

At `-c`, clang's own inliner *can* cross the boundary. `CBCTTIImpl::areInlineCompatible` (`llvm/lib/Target/CBC/CBCTargetTransformInfo.h`) returns `isNative(Caller) == isNative(Callee)`: `auto` and `bytecode` are inline-compatible with each other, `native` only with `native`. Callees that are `always_inline` bypass it, which is the reason for the classifier propagation (§4.2) and for `err_cbc_always_inline_native` (§2.2). Evidence that this matters: before the fix, the link error for a `static inline rdtsc()` named `main`, because the prelink inliner had folded the helper into it.

### 5.3 Seeds, upward forcing, clones

`seed()`: `N0` = functions with `cbc-mode=native` (attribute, list, default mode, classifier), plus the resolvers of ifuncs (§5.10).

1. **Upward forcing (signature legality).** A native function whose signature the CBC calling convention cannot represent (`sigLegal = cbcSignatureLowerable`: any vector, fp80, fp128, half, bfloat, or an aggregate containing one) cannot be called from bytecode. Every direct caller and every address-taker of it is forced native, transitively. If the chain reaches `main`, a `cbc(bytecode)` function, a runtime entry (`__cbc_*`), or a function with C++ EH, the link reports the chain:
   ```
   error: CBC: 'main' would have to be native because it calls 'dot4(__m128, __m128)'; 'dot4' is native and its signature cannot cross the bytecode/native boundary: wrap the vector code in a function taking pointers/scalars, or mark both 'native'
   ```
   There is no downward forcing: a bytecode function with such a signature is unsupported *by itself* (its definition cannot be lowered), which the classifier reports as `needsNative`.
2. **Mode conflicts.** `bytecode` and forced native is an error with the chain; `bytecode` and `needsNative` is an error with the construct (from `CBCRejectUnsupportedIR`).
3. **Callee cloning (stay-native closure).** For each native function, each *direct callee* `c` defined in the composite and not native:
   * `c` has `internal`/`private` linkage, or is `linkonce_odr`/`weak_odr`/`available_externally` (C++ templates, `static inline`): **clone** `c` into N as `internal`, recursively. The clone is not a mode change; the original stays bytecode if bytecode uses it (`LiveClones`). Not cloned: functions with EH, runtime names, and any function that touches a thread-local variable (conservative: even a variable only native code uses; §12.5).
   * otherwise (external definition): call through its N2C stub (`cbc-export`).
   `--cbc-native-clone=none` makes every non-native callee a stub call (slower, no code duplication, smaller native part); `internal` is the default. A native function that calls an internal NEON helper fails under `none` (the helper's vector signature cannot cross the boundary, §8.5).
4. **Declarations.** A native function that is only declared in the composite (defined in a native input or library) needs nothing: it is already a native symbol (`30 §4.2`, R1).

### 5.4 What may not be native; when fallback is impossible

| Case | Behaviour |
|---|---|
| function with `invoke`/`landingpad`/`resume`/funclet returns, or a call to `__cxa_*`/`_Unwind_*` | `error: CBC: 'f': native functions cannot contain C++ exception handling; use -fno-exceptions for this function or isolate the native code in a leaf function` (a hint is withdrawn instead). CBC exceptions are engine regions (`08`); host EH tables and `__gxx_personality_v0` do not interoperate with them, and the product hides the C++ ABI stubs. A construct that needs native code inside such a function has the same error plus the advice to isolate it. Exceptions must not propagate across the boundary; interop is a design (§8.6) |
| `main`, `__cbc_main`, `__cbc_*` runtime entries, functions the synthesized entry calls | `error: CBC: 'f' is part of the CBC runtime or entry and cannot be native` (with the construct, when it came from the classifier) |
| upward forcing reaches `main`, a `cbc(bytecode)` function or an EH function | error with the chain (§5.3) |
| thread-local used by both sides (CBC TLS is emutls on the fiber block, native TLS is `%fs`/`TPIDR`) | `error: CBC: thread-local 'x' is used by native and bytecode code; CBC TLS is emulated and native TLS is not, so it cannot be shared` (a hint is withdrawn). Used only by native code and not by a clone: native TLS, allowed |
| native `setjmp` caller | allowed; `longjmp` across the boundary is unsupported (§12.9) |
| function in `llvm.global_ctors` | allowed (§5.9) |
| a bytecode function called from native code whose signature cannot cross | `error: CBC: native code uses bytecode function 'g' whose signature cannot cross the boundary; mark it native` (the reverse case, a native function with such a signature, forces its callers native, §5.3) |
| ifunc on Android | `error: CBC: ifunc 'f' is not supported on Android CBC` (bionic) |
| alias of native data, or alias with an offset aliasee to a native function | `error: CBC: alias 'a' of native data 'v' is not supported` / `... has an offset aliasee, which is not supported` |
| `-fopenmp` | already a driver error |
| `--cbc-fallback=error` | no fallback: the legacy hard error from the shared predicate, naming function and construct |
| host back end not linked into lld | not applicable: x86 and AArch64 are always linked (`InitializeAllTargets()` in `lld/ELF/Driver.cpp`) |

### 5.5 Declaration consistency

`checkModeDecls` (`CBCPartition.cpp`) compares every `!cbc.mode.decls` entry with the linked definition:

* declared native, defined without a mode or as bytecode: `error: CBC: 'f' is declared native in a.c but defined as bytecode (not marked native)`;
* declared bytecode, defined native (attribute, list or automatic): `... declared bytecode in b.c but defined as native`;
* declared `cbc(bytecode)` and not defined in the link (it would be a native call): `... has no bytecode definition in this link`.

Declarations of functions defined in native inputs or libraries are native by definition and need no check. Tests: `lld/test/ELF/cbc-mode-decls.ll` (four cases), `cbc-stdlib-tests/native/l1_mode_decl_{a,b,b_native}.c`.

### 5.6 Names, visibility and linkage

N is `CloneModule(C, VMap, Keep)`, where `Keep` selects the native functions, clones, native-owned data, cloned constants, native aliases and ifuncs; C is the original with the native definitions turned into declarations (`Function::deleteBody`, keeping `"cbc-mode"="native"`). `llvm/lib/Transforms/Utils/SplitModule.cpp` was the reference for linkage fix-ups, but `splitModule` itself is not used: its partitioning is by size, ours by mode.

| Item | Treatment |
|---|---|
| native function `f` called from C | CBC-facing symbol: `f` itself when it has external linkage and default visibility and is not a `_Z` name (the product's API, reached by name), else renamed `__cbc_nat.f`: external linkage in N, **hidden** visibility, reached through the native table (`34`: not in `.dynsym`, no `dlsym`); the declaration in C is renamed. Every native function that bytecode calls gets `cbc-native-slot`, whatever its name |
| bytecode function `g` called from N | declaration in N; the wrap defines the stub under the **same name** (hidden ELF visibility unless `g` is default-visible). `g` gets `"cbc-export"` and, when its address escapes, `"cbc-addr-taken"`; an internal/weak `g` is first made external hidden |
| address of `g` in N | the stub address; `g` is `addressTaken`, so a function pointer in the image also stores the stub (`25 §8`) |
| address of native `f` in C | its host address through the native table |
| Itanium ABI, `operator new`, … | native code references them as stubs to the CBC definitions (the product's single C++ runtime); these stubs are hidden so as not to interpose host libstdc++ |
| clones and cloned constants | `internal` in N, private to it |

`-fvisibility=hidden` is the CBC default (`Linux.cpp`), so default visibility is applied only to names the product exposes; hidden `__cbc_nat.*` names do not pollute `.dynsym`.

### 5.7 Aliases and the stub invariant

**Invariant: native code never names a bytecode symbol that has no stub.** Every symbol that native code references is defined in N, defined by a native input or library, or has a stub (or is a shared-variable slot, §5.8). Violations used to surface at `dlopen` or as an unrelated crash; two checks now make them deterministic.

Constructors and destructors have two names (`_ZN1SC1Ei` is an alias of `_ZN1SC2Ei`). The partitioner handles aliases once, before partitioning and bodies being stripped (`partitionComposite`):

1. Every alias whose aliasee (after `stripPointerCasts`) is a non-interposable function has its uses redirected to the function (`replaceAllUsesWith`); the partition, stubs and native references work on functions.
2. An alias of a **native** function moves into N (`Keep`), next to its aliasee, and is erased from C, with its remaining uses redirected to the aliasee: the native link defines the exported name (so `dlsym` finds `_ZN1SC1Ei`), and C reaches the function as `__cbc_nat.<name>`. An alias with an offset aliasee, or an alias of native-owned data, is a link error. An alias of a bytecode function stays in C.
3. After the split, `verifyModule` runs on C and on N; a failure is `error: CBC: internal error after partitioning (bytecode|native module): …`. (Without this, an alias left pointing at a body-less aliasee made `LazyCallGraph` run the inliner pipeline on a declaration: `Assertion '!NodePtr->isKnownSentinel()'` in `SROAPass`.)
4. **Stub check.** After N exists, for every *referenced* declaration in N that C defines (function or variable) and that is neither in the stub set nor a slot: `error: CBC: native code references the bytecode function 'X' (used by 'f'), which has no stub; this is a partitioner bug`. Unreferenced declarations are ignored (`CloneModule` declares every function of C in N).

Not implemented (§12.6): the second branch, "an undefined `_Z…` symbol of N must be defined by a native input or a `DT_NEEDED` library".

Tests: `lld/test/ELF/cbc-native-alias.ll` (checks the saved native part, `--cbc-save-native`: the alias is in N next to `__cbc_nat._ZN1SC2Ei`), `cbc-stdlib-tests/native/l1_alias_native.cpp` (`-O0/-O1/-O2`, output matches the native build; native and bytecode callers of native and bytecode constructors, destructors and virtual destructors), `l1_alias_exported.cpp` (an exported alias: `dlsym` finds it and calls it), `l1_alias.cpp`, `l1_vtable.cpp`.

### 5.8 Data

Native code cannot name a CBC global through ELF relocations (the data image is addressed through `llvm.cbc.image.base`, `07 §3`). Placement per global definition `G`, by its users **after** partition and cloning (`classifyData`):

| Users | Placement |
|---|---|
| bytecode only | image (unchanged) |
| native only (functions and clones) | **native-owned**: defined in N (`.data/.rodata/.bss`), moved out of C. A variable the native code reaches through its initializer is pulled in the same way |
| private/internal/`unnamed_addr`/`linkonce_odr` **constant** used by native | **cloned** into N (no identity requirement) |
| both sides | **shared**: stays in the image of C; N reaches it through a pointer slot |
| initializer names a shared variable (vtables, `typeinfo`, VTT, construction vtables) | **shared itself**, in the same fixpoint: static native data cannot hold an address that only exists at run time, so native code reaches the vtable or typeinfo through a slot. Cost: 8 bytes, a fill at start-up and one indirection per promoted variable |

**Slots (N2).** For each shared variable `g`, N defines `ptr @__cbc_shared.g = null` (hidden; CBC reaches the slot through the native table, `34`) and every use of `g` in N becomes `load ptr, @__cbc_shared.g` (constant-expression users are expanded first with `convertUsersOfConstantsToInstructions`). C declares the slot as native data and a synthesized internal function `__cbc_native_bind` stores `&g` into it; it is entered **first** in `llvm.global_ctors` (priority 0), so it runs after image initialization and before every other constructor, native constructors included. This covers `static` locals of cloned helpers, function-local tables shared with bytecode, and `volatile`/atomic flags written by native code (cpuid-style feature flags) and read by bytecode: the case that makes Level 2 usable.

A typical auto-fallback site:

```c
static unsigned cpu_features;                      // image global (bytecode reads it)
static void init_cpu(void) {                        // contains inline asm → native
    unsigned a,b,c,d; __asm__("cpuid" : "=a"(a),"=b"(b),"=c"(c),"=d"(d) : "0"(1));
    cpu_features = c;                               // native writes shared data
}
int main(void){ init_cpu(); return cpu_features & 1; }   // bytecode reads it
```

Without shared data the classifier would reject this program, which is the failure it exists to remove.

**Errors.** A thread-local used by both sides (a hint is withdrawn instead). Not supported: a native function reading a CBC global *by symbol name* from assembly (`30 §4.2`, R3); 16-byte atomics on shared data with different lock-free assumptions (CBC caps inline atomics at 64 bits in `TargetInfo.cpp`; N is compiled with the same `MaxAtomicInlineWidth`, since the cap is applied in clang before bitcode is emitted). `long double`/fp128 *globals* may stay in the image (the layout writes raw bytes) even though code touching them is native.

Tests: `native/l1_shared.c` (both directions, internal variable, `volatile` flag, constant table, static local of a helper called from both sides, address identity; `-O0` and `-O1`, and on the arm64 device), `l1_shared_init.c` (native-owned data holding a shared address is shared), `l1_shared_tls.c` (error), `l1_vtable.cpp`, `lld/test/ELF/cbc-native-hint.ll` (`d.ll`: `@vt` names `@shared`).

### 5.9 Constructors and destructors

`llvm.global_ctors` entries stay in C **even when the function is native**: the entry references the declaration, and the CBC static-initialization sequence calls it through the native table (`CBCSynthesizeEntry` keeps declarations of native constructors in its list). N never carries `.init_array` entries, so no native code runs before `__cbc_image_init`, and `19` ordering applies uniformly. Dynamic initialization of a native-owned global is just a constructor function in the same list. A native function that GlobalOpt can evaluate is folded at `-c`; native constructors only run if still in `llvm.global_ctors` after the prelink pipeline.

`__attribute__((destructor))` does not run under `-fcbc`, for bytecode or native functions (`CBCSynthesizeEntry::eraseCtorDtorLists` deletes `llvm.global_dtors`); C++ static destructors are unaffected (`__cxa_atexit`). This is a gap independent of native functions (§12.5).

### 5.10 Module asm and ifunc

* **Module-level asm** (`asm("…")` at file scope): the asm is removed from C and stays in the module asm of N (`CloneModule` copies it; N is created even when no function is native). Symbols it defines that bytecode declares are native symbols: after N is compiled the link scans the object's defined global symbols into `nativeSymbols`, so bytecode reaches them through the native table. Whether module asm defining `.hidden` symbols works is not re-verified (the table itself allows hidden symbols, `34`).
* **ifunc.** The ifunc and its resolver (and, by cloning, what the resolver calls) move to N. A resolver is native whatever its mode. Names the bytecode side uses (non-default-visibility, `_Z` names) are renamed `__cbc_nat.<name>` and hidden like native functions; in C the ifunc is replaced by a declaration of an ordinary native function, so `dlsym`/the native table return the address the resolver picked (glibc resolves through the resolver). Not supported on Android (§5.4). `target_clones`/`target_version` functions go this route.

Tests: `native/auto_modasm.c`, `native/auto_ifunc.c`.

### 5.11 Host code generation of N

`compileNativeModule` (`CBCPartition.cpp`):

* `TargetRegistry::lookupTarget(hostTriple)`, `createTargetMachine(Host, CPU="", Features="", Reloc::PIC_, CodeModel::Small, O2)`. Per-function `target-cpu`/`target-features` attributes from clang (including `target("avx2")`) decide the ISA, as in ordinary LTO; the default CPU is `generic` (as for the wrap module).
* Pipeline: `PassBuilder PB(HostTM)`; `buildPerModuleDefaultPipeline(O2)`, vectorizers on (the point of native kernels), then host code generation to an object file.
* Emulated TLS is **not** forced on N (`Options.EmulatedTLS` is set only on the CBC target machine): native TLS stays native.
* The object goes to a temp `.o` (`generatedObjects`), forwarded by the wrap **before** the native inputs of `30`, and removed after the link. It is a separate object from the wrap module so that the module asm of the trampoline table stays out of N.
* AArch64: module flags (`branch-target-enforcement`, `sign-return-address`) travel with `CloneModule` into N; whether BTI/PAC native code works on a BTI-enforcing device is not tested (§12.8).

Before compiling, a native function or clone loses a personality routine it still names (it has no exception handling), which otherwise dragged `__gxx_personality_v0` into N and failed the link ("has no stub").

## 6. Calls across the boundary

### 6.1 Mechanisms

| Edge | Mechanism |
|---|---|
| bytecode → native | call through the **native table** (`ld.native #i`, `34`); the engine adapter performs a host call |
| native → bytecode | call to the function's **N2C stub** (`29`, `25`); attaches the thread and enters the interpreter. Stack arguments work on x86-64 and arm64 (10 integer arguments, `native/asm_add.S`) |
| `&native_fn` in bytecode | the real host address of the native function, obtained through the native table |
| `&bytecode_fn` in native code | the stub address; the function becomes `addressTaken`, so its identity everywhere is the stub (`25 §8`) |

Performance contract: a bytecode→native call is a native call through the engine adapter; a native→bytecode call attaches the thread and enters the interpreter. Put loops *inside* native functions; do not call bytecode from a native inner loop. `-Rcbc-native` prints each native→bytecode edge so the cliff is visible, and `-Wcbc-native-hot` warns when such a call is inside a loop (§6.3).

### 6.2 Measured costs

`cbc-stdlib-tests/native/bench_calls.c` (build with `-fcbc -O1`; on Android as a library, `-Dmain=cbc_test_main`) prints the cost of each kind of call and the break-even of a small kernel. Measured 2026-12-02:

| | arm64 device (Android) | x86-64 (the development machine's engine) |
|---|---|---|
| bytecode → bytecode call | 41 ns | 270 ns |
| bytecode → native call | 24 ns | 230 ns |
| native → bytecode call (stub) | 41 ns | 130 ns |
| native → native call | 2 ns | 0.2 ns |
| bytecode loop iteration (hash-like kernel) | ~21 ns | ~330 ns |
| the same loop native | ~1 ns | ~0.7 ns |
| kernel, one call over m elements: native wins from | m = 1 | m = 1 |

The x86-64 engine is about 8x slower than the device for bytecode; treat its absolute numbers as an upper bound, the ratios matter.

### 6.3 Consequences

* Crossing the boundary costs about **one bytecode call in either direction**, so a native function pays for its entry as soon as it does more than a few operations. There is no minimum size below which "stay bytecode" is the better answer for *speed*.
* A native loop that calls bytecode on every iteration costs 41 ns per iteration on the device, about two interpreted loop iterations. `-Wcbc-native-hot` reports it: in the partition, a native function or clone whose loop (`LoopInfo`) calls a bytecode function that needs a stub gets `warning: CBC: native function 'f' calls bytecode function 'g' inside a loop; every call crosses from native to bytecode code; move the callee into native code or batch the work [-Wcbc-native-hot]`. `-Wno-cbc-native-hot` (driver) / `--no-cbc-warn-native-hot` (lld) silence it; the lit test is `lld/test/ELF/cbc-native-hot.ll`.
* Hence `-fcbc-simd=native` on AArch64: with the real NEON header, SIMD helpers become native functions, 20x faster than the interpreted scalar fallback and one cheap transition per call (`auto_neon.c`, the GCC torture corpus on the device).
* Cloning internal callees stays the default: a stub edge is one transition (41 ns on the device) against ~1 ns of native work per loop iteration. `--cbc-native-clone=none` is kept for code-size experiments. No SIMD kernel with helpers has been measured end to end.
* The performance contract also governs selection for size (§8.8): a native function that calls bytecode on a hot edge is slower than bytecode.

## 7. Diagnostics and observability

| Facility | Where | Output |
|---|---|---|
| `-Rcbc-native` at `-c` | `CodeGenModule`, `remark_cbc_native` | `'f' compiled as native code (attribute \| mode list file:line [(overrides the attribute)] \| -fcbc-default-mode)` for definitions |
| `-Rcbc-native` at link (`--cbc-native-remarks`, which the driver passes for `-Rcbc-native`) | `CBCPartition.cpp` | `'f' compiled as native code (<reason>)` per native function, `cloned 'h' into native code` per clone, `native function 'f' calls bytecode function 'g' through a stub (slow path)` per edge, `'f' stays bytecode (native hint withdrawn: …)` |
| `-Rpass=cbc-native-fallback` | classifier (`OptimizationRemark`) | `'f' compiled as native code: inline assembly` / `target intrinsic 'llvm.x86.sse41.dpps'` with the `DebugLoc` of the first offending instruction. It is an optimization-remark pass name, not a `-Rcbc-…` group (§12.7) |
| `--cbc-print-partition` | `Partitioner::print` | stdout lines `cbc-partition: <demangled> native (<reason>)`, `… cloned into native`, `cbc-partition: global <g> native-owned`, `… shared (image variable, native access through a slot)`; reasons are `attribute`, `mode list <file:line>`, `automatic: <construct>`, `calls <f> whose signature cannot cross the boundary`, `resolver of ifunc <name>`. Stable text for tests (`cbc-fallback.ll`, `cbc-native-hint.ll`); no file argument |
| `-Wcbc-native-hot` | partition | §6.3 |
| `--cbc-save-native=<prefix>` | `CBCLink.cpp` | writes N as `<prefix>.ll` and `<prefix>.o` |
| Sema | | `err_cbc_mode_mismatch`, `err_cbc_native_main`, `err_cbc_always_inline_native`; `-Wcbc-unsupported`/long-double warnings only with `-fcbc-fallback=error` (§3.4) |

Link-time errors name the function and the mode origin. Example of the Level 2 chain error:

```
error: CBC: 'main' would have to be native because it calls 'dot4(__m128, __m128)'; 'dot4' is native and its signature cannot cross the bytecode/native boundary: wrap the vector code in a function taking pointers/scalars, or mark both 'native'
```

## 8. Selective native code for size

A function can be smaller as AArch64 code than as bytecode, because a bytecode method pays about 40 bytes of metadata before its first instruction (`39 §11`). This section records what the mechanism of §2–§5 can do for the size of a product and what was measured. Sizes follow `39` (stripped, raw file size, MiB = 1 048 576 bytes).

### 8.1 Mechanism

No new code is needed to try it: `[[clang::cbc(native)]]` and a mode list with `fun:<linkage name>` lines (or `[native-hint]`, §2.3) compile chosen functions to the host ISA inside the product. The link partitions the module, clones internal callees, shares globals through pointer slots and reaches natives through the native table (`34`).

### 8.2 Where the two forms cost bytes

| Bytecode function | Native function |
|---|---|
| instructions in the image | AArch64 text (32-byte aligned section, host O2 pipeline) |
| code-object header about 10, definition 18, hash entry 6, token about 5 | native-table entry (name string and pointer) if bytecode calls it |
| stub 8 if address-taken or exported | a stub for every bytecode function it calls |
| pointers in its data: the image relocation blob (4 bytes each) | `.rela.dyn` RELA records, 24 bytes each, plus `.data.rel.ro` |
| identical code folded (`45`) | clones of internal and `linkonce_odr` callees are duplicated |

### 8.3 Estimate over all paired functions

On the earlier, larger build of the CJMP keels library that the experiments used (33.18 MiB stripped; today's size is in `39 §2`), 85 065 of 149 060 methods paired by normalised name with a symbol of the unstripped same-source native library (14.91 MiB of code bytes paired, 8.33 MiB unpaired). For each pair: saving = (bytecode bytes + 39) − (native size rounded to 4 + overhead), summed where positive.

| Overhead per function | Functions | Estimated saving |
|---|---:|---:|
| none | 74 049 | 5.06 MiB |
| 32 bytes | 53 917 | 3.04 MiB |
| 32 bytes + mangled name | 9 935 | 1.80 MiB |

At 32 bytes and a margin above 256 bytes: 2 303 functions, 1.57 MiB. These are **upper figures**: native sizes come from a different link (ThinLTO, `-Oz`, other inlining), the selection keeps only the favourable side of the noise, and many functions cannot be native (§8.6). The experiment below reached 40–55 % of the estimate.

### 8.4 Experiment: C source files only

Candidates restricted to symbols defined by `.c` translation units (1 783 objects), linked with the flags of `build-keels-cbc.sh`; 98 candidates of the first round were rejected and dropped. Each link was run with plain RELA and with `-Wl,--pack-dyn-relocs=android`, which the original library uses (`DT_ANDROID_RELA`, no RELR).

| Stripped file, MiB (deflate-6) | baseline | margin > 32 (1 920 functions) | margin > 256 (490) |
|---|---:|---:|---:|
| plain `.rela.dyn` | 33.18 (10.91) | 32.91 (10.88) | 32.95 (10.89) |
| `--pack-dyn-relocs=android` | 33.17 (10.91) | **32.82 (10.87)** | |
| saving against the baseline with the same flag | | **0.35** | |
| predicted by §8.3 for the same 1 920 functions | | 0.53 | 0.40 for the 490 |

Balance for margin > 32 with packing (MiB): image and constants −1.61, `.text` +1.11, `.rela.dyn` +0.01 (it was +0.10 unpacked: 112 104 → 15 309 bytes), `.data.rel.ro` +0.12. Packing alone saves 8 KB on the all-bytecode baseline (`.rela.dyn` 8.8 KB → 0.9 KB) and 97 KB on the hybrid, because every native-table entry and every pointer in native data is a relocation. RELR (`--pack-dyn-relocs=relr`) is not used: the original does not use it, and it needs API 30 or newer at load time.

The native text is close to the prediction (1.00 MiB of native sizes for the 1 920 functions; the `.text` growth of 1.11 MiB includes cloned callees); what the estimate missed was the relocation and relro data that moved with the functions. 490 functions give 85 % of the saving of 1 920, so only large margins are worth it.

### 8.5 Demotion and the all-language experiment

`[native-hint]` (§2.3) lets a tool propose functions without knowing what the partition can honour: the link withdraws a hint for the causes listed there and partitions again, so no iteration is needed outside the linker.

All 2 308 candidates of the margin > 256 set, all languages, as hints, with `--pack-dyn-relocs=android`: the link succeeds on the first run, 307 hints are withdrawn (172 signatures, 134 exception handling, 1 thread-local), 2 453 functions are compiled natively with their clones. Result: the stripped file is **33.93 MiB (deflate 11.38), larger than the all-bytecode 33.17 (10.91)**. The image shrank by 2.1 MiB (31.81 → about 29.7) but `.text` grew to 3.39 MiB, `.data.rel.ro` to 0.25 MiB and the native table to 2 869 entries. The native text is 0.8 MiB over the 2.55 MiB the static estimate gave for the same functions; the difference is clones (callees duplicated into N) and functions whose AArch64 body is larger than the bytecode estimate. So **the §8.3 estimate does not hold for C++ with cloning: do not select by it.** `--cbc-native-clone=none` does not help: a native function that calls an internal NEON helper then fails ("native code uses bytecode function 'vdup_n_u8' whose signature cannot cross the boundary").

The two experiments say: the C-only selection is a real gain (0.35 MiB for 1 920 functions); the all-language selection by static estimate is a loss. A useful selection has to account for clones, which only the linker knows. Selection designs (not implemented, §12.13): a script that reads the `-Map` of a CBC link and the symbol sizes of a native build and writes a `[native-hint]` list (the experiment's `hybrid.py` is not in the repository); a linker that compiles a candidate both ways and counts clones (no native reference build needed, costs link time); selection restricted to functions without cloneable callees; exclusion of functions on hot native↔bytecode edges (§6.3).

### 8.6 What blocks C++

Trying the margin > 256 set over all languages (2 303 functions, 1.57 MiB predicted), the link rejected 230 of them in three groups before demotion existed:

| Blocker | Rejected | Predicted saving of those | State |
|---|---:|---:|---|
| C++ exception handling in the function (`invoke`, `landingpad`) | 130 | 0.10 MiB of 1.57 (6 %) | demoted to bytecode (§8.5); interop is a design (§8.7) |
| native data whose initializer takes the address of a variable shared with bytecode (vtables, typeinfo, VTT, construction vtables) | about 100 | not measured | solved by the data rule (§5.8): such a variable becomes shared itself |
| thread-local used on both sides | 1 | negligible | stays an error; for a hint it is withdrawn |

Only the data rule limited the size result; exception handling is a small part of the saving (do not expect more than about 0.1 MiB from interop at this threshold). It matters more for the correctness of automatic selection (the partitioner has to know what to skip).

### 8.7 Exception interop (design, not implemented)

Today a native function has no landing pad. One without a landing pad is fine on the unwinding path: it has nothing to clean up, and the engine's unwinder knows native frames (`ClassifyFrame` in `cbc-engine/src/runtimesupport/impl/entrypoint.cpp` separates interpreted, I2N and C2I frames; `N2IGetUnwind` reads the saved frame of an N2I stub), so it can step over them. **To verify first:** that an exception thrown in bytecode called by a native function without cleanups, called by bytecode that catches it, really arrives at the catch. No test of that exists for CBC (the stdlib tests run all-bytecode or all-native); it is the precondition of every option below and decides whether even today's native functions are safe when something below them throws.

A function with a landing pad has to run code when an exception passes it, so the engine must give control to native code. Options, cheapest first:

| # | Option | Needs | Verdict |
|---|---|---|---|
| 0 | EH functions stay bytecode; the partitioner demotes them instead of failing | done (hint withdrawal) | current behaviour; 6 % of the saving unclaimed |
| 1 | **Marker with a pending flag** (below) | lowering pass for N; engine change at the N2I boundary and after every I2N call; one load and a branch after each call that can throw | recommended |
| 2 | Real host unwinding: native frames get `.eh_frame` and a personality, the engine converts exceptions at the boundary | `.eh_frame`/`.gcc_except_table` (the original has 0.18 MiB of them, which the saving is meant to avoid), a second personality that talks to CBC's type matching, host `_Unwind_*` from a library the product does not have | rejected: costs bytes and needs two exception runtimes |
| 3 | Isolate: a pass outlines the throwing/catching region into a bytecode function | an outliner that preserves control flow out of the region; complex for cleanups, trivial for a `try` whose body is a leaf call | possible for cases option 1 does not cover |

Option 1. CBC exceptions are a marker: the throw sets `fcb->eh.kind = 1` and the payload, then `__cbc_raise` makes the engine unwind interpreted frames (`08`, §3–§4); the payload never lives in an engine object, so a native frame need not touch one.

1. **Unwinding reaches a native caller.** When the unwinder, walking bytecode frames, meets an N2I stub whose native caller is "unwind-aware" (a flag in the stub that the partitioner emits only for native functions with landing pads), it does not step over the native frames; it returns from the stub into native code with a *pending* flag set in the fiber control block (`fcb->eh.pending = 1`).
2. **Native code lowered.** A pass over N (next to `compileNativeModule`) turns each `invoke` into `call` followed by `if (pending) goto lpad`. In the pad `pending` is cleared and the pad calls the same runtime routines as bytecode (`__cbc_eh_landing`, `__cbc_eh_select`, clause tables of `CBCLowerEH`), which are bytecode functions reached through stubs, so type matching and `__cxa_begin_catch` stay in one place. `resume` sets `pending` and returns a zero value. A call to `__cbc_eh_select` or `__cbc_eh_resume` is itself checked, because `__cbc_continue_unwinding` re-raises.
3. **Native returns with `pending` set** to its bytecode caller. After an I2N call the engine tests `pending` and, if set, raises the marker in the calling frame (`nullcheck`-style, `__cbc_raise`), so the bytecode caller's regions apply. Only unwind-aware functions need the test.
4. **Plain `call` sites** in native code (no `invoke`) are as in C++: the callee must not throw. A `noexcept` native function gets clang's terminate pad and works unchanged.
5. **Where `pending` lives.** Reachable from native code without `ld.fcb`: a thread-local of the engine (set per fiber switch; simpler, correct as long as a fiber does not migrate between OS threads while native frames of an unwind-aware function are live, which the stackful I2N design already forbids), or the fcb pointer passed to native code in a callee-saved register that the I2N adapter reserves.

Size effect: each `invoke` becomes a compare and a branch, a few AArch64 instructions, so most EH functions stay below their bytecode size. This unlocks the 130 functions (0.10 MiB at 256 bytes of margin, more at smaller margins) and every C++ function with `try` or a destructor on a path where a call can throw, which is the typical C++ function; at the margin > 32 threshold the C++ candidates are several times more numerous than the 1 920 C functions (their EH share was not measured). Tests needed: all-bytecode and mixed images where a bytecode `throw` crosses a native function with a destructor, a native `catch` of a bytecode throw, a native `throw` caught in bytecode, `noexcept` in native, rethrow through two native frames, nested `std::exception_ptr`, each at the three thresholds of the partitioner. Estimated work: option 1 is a medium project touching the engine in two places and the partitioner, and needs the verification first.

### 8.8 Current assessment, risks

* **Small functions** (`39 §11`). The argument is right (a method costs 40 bytes before its first instruction and small methods are most methods), but the measured boundary cost exceeds the saving with the boundary as implemented: moving 7 950 leaf methods of at most 16 bytes (no globals, no calls) as `[native-hint]` made the 26.6 MiB library **1.547 MiB larger** (leaves ≤ 32 bytes: +1.652). The 1.547 splits into −0.29 saved (definitions, names, headers, stubs that disappear) and +1.84 for the boundary: native table with full mangled names and a slot per function +0.67, one 24-byte `RELA` per slot +0.26, `.eh_frame` for functions that cannot throw +0.17, callee operands of the other 70 504 methods growing from 3 to 4 bytes because the native names in the pool push offsets past 2 MiB +0.37, function pointers to moved functions leaving the relocation chain (`44`) +0.34, AArch64 code +0.07. Two of those are defects of the experiment, fixable in the compiler (callee names first in the pool and native names after; a function pointer to a native-hint function chained as an index into the native table), the others are names, unpacked relocations and unwind tables that are not needed. With all five fixed the same selection would **save about 0.22 MiB** (0.8 % of the file). That is the ceiling for this class of functions; the same 40 bytes per method are recovered for all methods by the format work (`39 §13`), after which a small method has little left to gain from being native. **Recommendation: do not pursue small-function selection for size before the format work.**
* **C-only selection of large functions** (§8.4: −0.35 MiB, 1.1 % of the then 33.18 MiB library) is the only measured gain; it was not re-measured on today's library or after the format work, so treat it as an upper figure.
* **Speed and correctness** of the experimental images were not measured: they link, but were not installed or run. Native code is faster than interpreted code, but each native→bytecode call goes through a stub (§6). Before adoption: run the keels app on a device with the list, `cbc-stdlib-tests/run-android.sh` with a list, and compare start-up time.

## 9. Facts established by running it

* Stack-argument native→CBC calls work on x86-64 and arm64. (A once-reported arm64 crash was a bug of the test assembly, which overwrote its own saved `x29`/`x30`; `asm_add.S` has the frame record above the outgoing area.)
* The x86 intrinsic headers lower many intrinsics to generic vector IR (scalarized by ISel); only `llvm.x86.*`/`llvm.aarch64.*` ones need native code. `always_inline` wrappers must propagate (§4.2).
* An ifunc, module asm, `long double` data, fp128 arithmetic, `_Float16` conversions and x87 asm all work once the containing function is native. `long double`/fp128 *globals* can stay in the image as raw bytes.
* `PassBuilder`'s constructor calls `TargetMachine::registerPassBuilderCallbacks` for clang and lld alike; the inline cost model decides `always_inline` before target attribute compatibility (§4.1, §4.2).
* GCC torture: with fallback, `990413-2` (x87 asm) and 15 `long double` files (`20040709-1/2/3`, `memcpy-2`, `memset-1/2/3`, `strcmp-1`, `strcpy-1`, `strlen-1`, `strncmp-1`, `complex-6`, `conversion`, `copysign1/2`) pass at `-O0..-O3`. The rest stay excluded in `cbc-stdlib-tests/run.sh` because `main` computes with `long double`, calls a function with a `long double`/`_Float16` signature, or contains inline asm (needs outlining, §12.1), or because clang lacks the `_FloatN` builtins; `built-in-setjmp` and `pr84521` stay excluded for `__builtin_setjmp` (§12.9).
* The four Android expected failures `stdarg-1/2`, `va-arg-5`, `cdivchkld` (`cbc-stdlib-tests/android/torture-expected-failures.txt`): the test's `main` is renamed and native, and passes fp128 varargs to bytecode variadics.
* Not verified: the run-time behaviour *in bytecode* of `__builtin_prefetch`, `__builtin_readcyclecounter`, `__builtin_cpu_supports` outside an ifunc resolver (they compile and link; nothing runs them); anything on a second device, another NDK or another Linux distribution (§12.8). Whether a hidden-versioned alias resolves on bionic is not tested (none is generated; ifunc is rejected on Android); plain default-visibility native names resolve on the arm64 device (`nat_l1`..`nat_l5`).

## 10. Tests and how to run them

| What | Command |
|---|---|
| x86-64: C/C++ examples + GCC torture | `cbc-stdlib-tests/run.sh` |
| native inputs, Level 1, Level 2 end to end (x86-64) | `cbc-stdlib-tests/native/run.sh` |
| arm64 device: examples, native cases `nat_asm nat_obj nat_hidden nat_l1..nat_l5`, optional torture | `ENGINE_LIB_DIR=<dir> ANDROID_SERIAL=<id> [TORTURE=1] cbc-stdlib-tests/run-android.sh` |
| lit | `build-release/bin/llvm-lit clang/test/{Sema/cbc-attr*.c,CodeGen/cbc-*.c,Driver/cbc-*.c,Driver/cbc-android.cpp,Preprocessor/cbc-aarch64-no-neon.c} lld/test/ELF/cbc-*` |
| call-cost benchmark | `cbc-stdlib-tests/native/bench_calls.c` (§6.2) |

Native cases in `cbc-stdlib-tests/native/`:

| Files | What they check |
|---|---|
| `l1_native.c` | Level 1: native functions with inline asm, callbacks native→bytecode (comparator), function pointers both ways; `-O1` and `-O2` |
| `l1_modelist.c` + `l1_modelist.txt` | native-ness from the mode list (`[native] fun:listed_add`), and the same source without the list |
| `l1_main_native.c`, `l1_eh.cpp`, `l1_shared_tls.c` | negative: native `main`, EH in a native function, shared TLS |
| `l1_shared.c`, `l1_shared_init.c`, `l1_vtable.cpp` | shared globals and the data rule (§5.8) |
| `l1_alias*.cpp` | aliases (§5.7) |
| `l1_mode_decl_{a,b,b_native}.c` | declaration/definition mode consistency (§5.5) |
| `auto_cpuid.c`, `auto_fp.c`, `auto_sse.c`, `auto_neon.c` | Level 2: inline-asm helper writing a shared flag; `long double`/`__float128`/`_Float16` helpers; real `<immintrin.h>`/`<arm_neon.h>` |
| `auto_ifunc.c`, `auto_modasm.c` | ifunc with resolver, file-scope asm defining a function (§5.10) |
| `auto_bytecode_asm.c`, `auto_main_asm.c`, `auto_sig_main.c` | negative: `cbc(bytecode)` with asm, asm in `main` (the error `unsupported IR in 'main': inline assembly` is asserted until outlining exists), vector-signature chain to `main` |
| `bench_calls.c` | §6.2 |

`native/run.sh` also asserts `--cbc-fallback=error` (`l2-fallback-error`) and the diagnostics above. Lit: `cbc-fallback.ll` (partition result for inline asm, intrinsic via `always_inline` wrapper, vector-signature chain to `main`, `--cbc-fallback=error`), `cbc-native-hint.ll`, `cbc-native-hot.ll`, `cbc-mode-decls.ll`, `cbc-native-alias.ll`, `clang/test/CodeGen/cbc-classify.c` (`-O0..-O3`: attributes, the `static inline rdtsc()` is not inlined into `main`), `cbc-mode.c`, `cbc-remark.c`, `clang/test/Sema/cbc-attr.c`, `cbc-attr-list.c`, `cbc-attr-nocbc.c`, `clang/test/Driver/cbc-simd.c`.

## 11. Source map

| Area | Files |
|---|---|
| attribute | `clang/include/clang/Basic/Attr.td` (`CBCMode`), `AttrDocs.td`, `clang/lib/Sema/SemaDeclAttr.cpp` (`handleCBCModeAttr`), `SemaDecl.cpp` (merge), `clang/lib/Parse/ParseDecl.cpp` (`auto`), `DiagnosticSemaKinds.td` |
| mode list | `llvm/include/llvm/Support/CBCModeList.h`, `llvm/lib/Support/CBCModeList.cpp`; `clang/include/clang/AST/CBCModeResolver.h`, `clang/lib/AST/CBCModeResolver.cpp`; options in `clang/include/clang/Options/Options.td`, `LangOptions.h` |
| codegen | `clang/lib/CodeGen/CodeGenModule.cpp` (`setCBCModeAttr`, `!cbc.mode.decls`, `cbc-fallback-error` flag) |
| driver | `clang/lib/Driver/ToolChains/CBC.cpp` (forwards mode lists, `--cbc-fallback=`, remarks), `Linux.cpp` (`-fcbc-simd`, `-fcbc-fallback`) |
| Sema | `clang/lib/Sema/SemaCBC.cpp` (`shouldDiagnoseCBCUnsupported`, warnings) |
| predicate, classifier | `llvm/lib/Target/CBC/CBCUnsupported.{h,cpp}`, `CBCTargetMachine.cpp` (`registerPassBuilderCallbacks`), `CBCRejectUnsupportedIR.cpp`, `CBCTargetTransformInfo.h` (`areInlineCompatible`) |
| link | `lld/CBC/CBCLink.cpp` (order of steps, mode list application), `lld/CBC/CBCPartition.{h,cpp}`, `lld/ELF/Options.td` and `Driver.cpp` (options) |
| wrap | `lld/CBC/CBCWrap.cpp` (N2C stubs, native object forwarding) |
| ctor/entry | `llvm/lib/Target/CBC/CBCSynthesizeEntry.cpp` |

## 12. Open items and potential improvements

IDs are stable names. Effort: S ≈ a day or less, M ≈ days, L ≈ a week or more.

### 12.1 Outlining (`-fcbc-outline-asm` and region extraction) — L, high

*Problem.* `main`, `__cbc_*` entries and functions with C++ EH cannot be native (§4.3, §5.4). If one contains inline asm, a target intrinsic or `long double`/fp128/`_Float16` arithmetic, the link ends with `unsupported IR in 'main': …`. This is why the torture tests above stay excluded and why the four Android failures exist. Not implemented (`auto_main_asm.c` asserts the error).

*Approach, two cases.*

1. **One `asm` statement**: in the classifier, for a function that must stay bytecode, replace the asm `CallInst` by a call to a new internal function whose parameters are the call's operand types and whose body is the asm call (returning its result). Constraints that need a constant (`i`, `n`, `K`…) keep the constant inside the body; memory operands (`m`) are pointers at IR level; tied operands stay tied inside. Not outlinable (function granularity stays): `asm goto`, flag outputs (`=@cc*`), x87 stack constraints (`t`, `u`), `%rsp`/frame-relative asm, asm whose correctness depends on code motion around it. The new function gets `"cbc-mode"="native"` and is `noinline`; callers keep a stub-free direct call (bytecode → native).
2. **Arithmetic on unsupported types** (`long double`, fp128, `half`): `CodeExtractor` (`llvm/Transforms/Utils/CodeExtractor.h`) on single-entry regions that contain such instructions, passing values through memory (`AggregateArgs`) so the extracted signature stays legal; outputs come back through the argument block.

*Where.* A new `cbcOutlineUnsupported(Function&)` in `CBCUnsupported.cpp`, run from `cbcClassifyModule` for the forbidden-name functions; `-fcbc-outline-asm` plumbed like `-fcbc-fallback`; default on for `main` only at first. *Risks:* volatile/atomic ordering around the region; `setjmp` functions; variadic calls inside the region; allocas live across the boundary (passed by pointer, which `CodeExtractor` does); debug info. *Tests:* re-enable `pr121957`, `pr123625-3` and the `long double` mains; the four Android expected failures go away; `auto_main_asm.c` becomes a positive test. The reject message for `main` carries no advice today; it could suggest moving the code into a helper or name the flag.

### 12.2 `"cbc-src"` — S, low–medium

A link-only mode list cannot match header-defined functions (§2.3): the compiler would have to store the definition's file in a function attribute `"cbc-src"="/path/k.h"` and `applyModeList` would pass it as the `src:` identity. It pays off only for bitcode compiled **without** a list (prebuilt libraries, third-party code that cannot be rebuilt, wanted rule "everything from this header"); with a compile-time list the rule has already been applied. Variants: (a) emit it for every function defined outside the main file (one string attribute per header-defined function); (b) do nothing and document `fun:`/`name:` at link time (the current state). With `-g` the `DISubprogram` already has the file and the link could read it without a new attribute.

### 12.3 `-fcbc-fallback-target-attr` — S, low

Not implemented. Would make functions with `target("…")`/`target_clones`/`target_version` native because their purpose is speed (§3.4). Approach: in `CodeGenModule`, when set, add a `"cbc-target-attr"` attribute for functions whose declaration has `TargetAttr`/`TargetClonesAttr`/`TargetVersionAttr`; the classifier marks them native.

### 12.4 Predicate tests — M, medium

Not present: a unit test of `cbcFunctionNeedsNative` over hand-written IR per kind (`llvm/unittests/Target/CBC/UnsupportedTest.cpp`), a **corpus test** (for every intrinsic in `clang/test/CodeGen/X86/*-builtins.c` and `clang/test/CodeGen/AArch64/neon-intrinsics.c`: compile with `-fcbc -O0`, classify, run CBC code generation on the functions that stayed bytecode; any ISel failure is a missing predicate clause: the only systematic check of "predicate says OK ⇒ ISel succeeds"), and `clang/test/Headers/cbc-intrin.c` (`#include` every x86 intrinsic header under `-fcbc`, and `<arm_neon.h>` for the Android flavour). Current coverage is `cbc-fallback.ll`, `cbc-classify.c` and the end-to-end `auto_*.c`.

### 12.5 Destructors and thread-locals in clones — S, low

* `__attribute__((destructor))` never runs under `-fcbc` (§5.9). Approach: in `__cbc_lib_start`, register each entry of `llvm.global_dtors` (sorted by priority, reverse order) with `atexit`; for native entries the registered function is the declaration, called by name. Test: a native and a bytecode destructor both print at exit.
* `cloneable()` rejects any callee that uses a thread-local, even one used only by native code. Allow it when the variable is native-owned (then native TLS is correct).

### 12.6 Undefined C++ symbols of the native part — M, medium

The second branch of the stub invariant (§5.7): an undefined `_Z…` name in N must be defined by a native input or by a `DT_NEEDED` library on the link line, else a link error instead of a `dlopen` failure. Needs the names defined by native inputs (`analyzeNativeInputs`, `lld/CBC/CBCNative.cpp`) and the `.dynsym` of each `-l` library; or `-z defs` in the deferred link (`CBCWrap.cpp`), which requires all system libraries on the line (acceptable on Android). `--no-undefined`/`-z defs` already checks what CBC code uses (`CBCLink.cpp`); whether it covers N's undefined names is not re-verified. A false positive of the stub check (§5.7 item 4) on the full engine link (5 303 objects) was never run (`35`).

### 12.7 `-Rcbc-native-fallback` — S, low

The classifier's remarks use `OptimizationRemark("cbc-native-fallback")` and are enabled with `-Rpass=cbc-native-fallback`. Add a driver alias `-Rcbc-native-fallback` and a `DiagGroup` entry.

### 12.8 Platform coverage — M, medium

Everything was verified on x86-64 Linux (glibc) and one arm64 Android device with the newest installed NDK. Not covered: other devices and NDK versions (BTI/PAC: the BTI warning for native inputs is untested on a BTI-enforcing device), musl, 32-bit ARM, Mach-O (the shared CBC link code in `lld/CBC` is OS-independent but the native-input classification is ELF-only).

### 12.9 `setjmp`/`longjmp` across the boundary — L, out of scope

`longjmp` is an engine mechanism for CBC code (`08`); a `longjmp` from native code into bytecode, or the reverse, is undefined. `__builtin_setjmp` is still rejected by the backend (torture excludes `built-in-setjmp`, `pr84521`). Not planned.

### 12.10 Closure verification of native archives — S, low

`analyzeNativeInputs` decides which archive members the final link extracts; a mismatch shows only at run time. Approach: a `--cbc-verify-native-closure` debug option that links with `-Map` and compares the extracted members with the analysis; test with an archive whose members reference each other out of order (`30 §4`). Not implemented.

### 12.11 Smaller items

* **Run-time check of listed bytecode builtins** (§9): run `__builtin_prefetch`, `__builtin_readcyclecounter`, `__builtin_cpu_supports` in bytecode; any miscompile becomes a catalogue row.
* **End-to-end SIMD kernel with helpers**, to decide the clone default with data (§6.3).
* **Remark volume** at `-c`: remarks fire for header functions in every TU (every includer of `<cpuid.h>`); they are off by default; a user-code-only filter (system headers excluded) is the answer if the volume becomes a problem.
* **Native-ABI vectors in the CBC calling convention**: `<4 x float>` as four FR registers for CBC-to-CBC calls only; not needed while vector signatures are rare.
* **Probe-based classification** (§3.3): trial selection with demotion; rejected for v1, revisit only if the catalogue keeps missing constructs.
* **Diagnostics gaps** (S): Sema does not reject `cbc(bytecode)` on an ifunc resolver (the partition makes it native anyway) or on a `naked` function (rejected at link by the reject pass); `--cbc-print-partition` has no file argument; `--cbc-native-clone` has no clang spelling; the comment in `InitPreprocessor.cpp` above the `CBCSimdPortable` block still says CBC's `<arm_neon.h>` is empty.

### 12.12 Exception interop for native functions — M, medium

§8.7: verify first that a bytecode throw crosses a native function without cleanups; then the pending-flag marker (option 1).

### 12.13 Selection for size — M

§8.5, §8.8: a selection tool or linker mode that accounts for clones; re-measure the C-only gain on today's library; run the experimental images on a device (start-up, `run-android.sh` with a list). Do not pursue small-function selection before the format work (`39 §13`); after the five boundary defects of §8.8 are fixed the ceiling is about 0.22 MiB.
