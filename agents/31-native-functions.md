# 31 — Level 1: functions compiled as host machine code (`[[clang::cbc(native)]]`)

Status: **N1 and N2 implemented** (see §14); remaining work is listed in
`33-native-escape-hatches-overview.md` §5. Supersedes `agents/26-cbc-as-native-flavor.md` §6
(`cbc_native`): same idea, with a concrete attribute, a mode list file, a data model that does not
forbid shared globals, and the current wrap pipeline (no standalone `.cbc` output exists any more,
so the "link error for `.cbc`" rule of 26 §6.3 is moot). Depends on `30-native-inputs-and-asm.md`
(the generated native object is one more native input). Level 2 (`32-auto-native-fallback.md`)
reuses everything here; its only addition is *who decides* a function is native.

## 0. Problem

> The table below describes the state **before** docs 30–32 were implemented (2026-12-01). Today
> inline asm, intrinsics, `long double`, `_Float16` and ifunc no longer stop the build; see doc 32 §14.

Anything CBC bytecode cannot represent stops the build: inline assembly, target SIMD intrinsics,
x87/quad `long double`, `_Float16`/`__bf16` arithmetic, ifunc, `naked`, … Verified on the installed
compiler (2026-12-01, `-fcbc -O1`, link with the SDK):

| Construct | Result |
|---|---|
| non-empty inline asm | `-Wcbc-unsupported` at `-c`; `LLVM ERROR: CBC: unsupported IR in 'main': inline assembly` at link (the *caller* is named: clang's prelink inliner already merged the static `rdtsc()` into `main`) |
| `<immintrin.h>` and friends | compile **error** at `-c`: `use of undeclared identifier '__m128'`, because the installed headers are empty stubs (`llvm/tools/cbc-ld/crt/include/*intrin.h`, `cpuid.h`, `arm_neon.h`, installed by `llvm/tools/cbc-ld/CMakeLists.txt`), while `__SSE2__` *is* defined, so `#ifdef __SSE2__` code includes them |
| `__float128`, `long double` x87 | link: `unsupported IR … x86_fp80 / fp128 operation` (`CBCRejectUnsupportedIR`) |
| `_Float16`, `__bf16` arithmetic | link: `CBC cannot select: f32 = fp16_to_fp` (hard abort, not a diagnostic) |
| `ifunc` | link: `unsupported IR in 'f': ifunc` |
| `naked` function (asm body) | link: `inline assembly` |
| file-scope `asm("…")` | confusing MC errors (`unknown CBC instruction`), not the clean reject |
| `__builtin_prefetch`, `__builtin_trap`, `__builtin_return_address`, `__builtin_readcyclecounter`, `__builtin_cpu_supports`, `target("avx2")`, `__builtin_setjmp`, `__int128`, `_BitInt(256)`, portable `vector_size` ops, TLS | compile and link (whether they *run* correctly was not tested) |
| generic vector IR from real intrinsics | `_mm_add_ps`/`_mm_mul_ps`/`_mm_sqrt_ps` lower to `fadd/fmul <4 x float>`/`llvm.sqrt.v4f32` (generic, scalarized by CBC ISel); `_mm_movemask_ps` becomes `llvm.x86.sse.movmsk.ps` (rejected) |
| vectorization at `-c` | none (checked: no `<4 x` in a simple loop at `-O2`). `-c` under `-fcbc` runs `buildPerModuleDefaultPipeline(FullLTOPreLink)` with the **CBC** TargetMachine (`BackendUtil.cpp`), whose TTI has no vector registers — so `agents/26` §4.4's per-function vectorizer gate is not needed. It *is* needed in the other direction: native functions must be vectorized with host TTI at link time (§9), which is why they are optimized in a separate host pipeline |

The user-visible workaround today is a separate native `.so` plus `-l`. Level 1 lets the author say
"this function is host code" inside the same source, or say so from outside the source.

## 1. Semantics

A function has a **mode**:

| Mode | Meaning |
|---|---|
| `bytecode` | compiled to CBC. If the function contains something CBC cannot represent: **hard error** naming the construct and, if the mode came from the list file, the file and line |
| `native` | compiled by the host back end into the product's ELF `.text` |
| `auto` | decided by classification (Level 2). Until Level 2 lands, `auto` behaves as `bytecode` |

`auto` is the default. Mode is a property of a function *definition* (including C++ member
functions, lambdas' call operators, template instantiations).

Calls and addresses (all existing mechanisms, §5):

* bytecode → native: AOT call by linkage name (`dlsym`), the same path as `memcpy`.
* native → bytecode: call to the function's **N2C stub** (`agents/29`).
* `&native_fn` in bytecode: real host address (`ld.fnptr` of an AOT reference). `&bytecode_fn` in
  native code: the stub address; that function becomes `addressTaken` in `CBCExport`, so its
  identity everywhere is the stub (`agents/25` §6).

Performance contract (must be in the user docs): a bytecode→native call is a native call through
the engine adapter; a native→bytecode call attaches the thread and enters the interpreter. Put
loops *inside* native functions; do not call bytecode from a native inner loop. `-Rcbc-native`
(§8) prints each native→bytecode edge so the cliff is visible.

## 2. Surface syntax

### 2.1 Attribute

```c
[[clang::cbc(native)]]     void kernel(float *x, int n);   // C23 / C++11
__attribute__((cbc(native))) void kernel2(float *x, int n); // GNU
[[clang::cbc(bytecode)]]   void hot_scalar(void);
[[clang::cbc(auto)]]       void undo_a_broader_rule(void);
```

* One attribute, one keyword argument (`native | bytecode | auto`); `Spellings = [Clang<"cbc">]`
  plus `GCC<"cbc">` in `clang/include/clang/Basic/Attr.td`, `InheritableAttr`, `Subjects =
  [Function]`, `Args = [EnumArgument<"Mode","CBCModeKind",/*is_string=*/false, ["native","bytecode","auto"],
  ["Native","Bytecode","Auto"]>]`. No `native` shorthand spelling is added; `agents/26`'s
  `cbc_native` is withdrawn.
* **Accepted and ignored without `-fcbc`** (and on non-CBC targets), no warning, so one source
  tree builds both ways and annotations can stay in the code forever.
* Allowed on declarations and definitions; redeclarations must agree (`err_cbc_mode_mismatch`).
  On a declaration whose definition lives in another TU it is a **promise** checked at link time
  (§4.3).
* Block ranges: use the existing `#pragma clang attribute push([[clang::cbc(native)]],
  apply_to=function)` … `pop`. No new pragma.
* Not allowed on: variables, types, `main` with `native` (`err_cbc_native_main`: `main` is the CBC
  entry; move the work to a helper), `[[gnu::ifunc]]` resolvers with `bytecode`, functions with
  `__attribute__((naked))` and mode `bytecode` (always an error).

### 2.2 Mode list file (change a mode without touching the source)

`-fcbc-mode-list=<file>` (repeatable; mirrors `-fsanitize-ignorelist=`), and the same option for
lld, `--cbc-mode-list=<file>`. `clang::Driver` forwards the compile-time files to the CBC link
(`Linker::ConstructJob`) so one list serves both stages.

Format = `llvm::SpecialCaseList` (the engine behind sanitizer lists; globs, `#` comments, later
lines win over earlier ones, files in command-line order). Sections are the modes:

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
```

Prefixes: `src:` (the file containing the **definition**; header functions match the header),
`mainfile:` (the TU's main file), `fun:` (IR/mangled name), `name:` (qualified source name).
Implementation: `class CBCModeList : SpecialCaseList` in `llvm/include/llvm/Support/CBCModeList.h`
(so clang and lld share one parser), query = `inSectionBlame` per mode section; the match with the
greatest (file index, line) wins, exactly the `NoSanitizeList::containsPrefix` rule. A list entry in
`[native]` for a function containing no unsupported construct is legal (it just runs natively).

**`[native-hint]`.** A function listed here is made native when the partition allows it and stays
bytecode, without an error, when it does not. The link withdraws the hint and partitions again for a
function that contains C++ exception handling (`err_cbc_native_eh` in `[native]`), is part of the CBC
runtime or entry, has a signature that cannot cross the boundary, forces a caller that cannot be native
(`cbc(bytecode)`, runtime name, exception handling) or uses a thread-local variable that bytecode
shares. A hint never overrides a source attribute or an earlier `[native]`/`[bytecode]` decision, and
the compiler ignores it (it is applied by the link only). `--cbc-native-remarks` reports each
withdrawal (`stays bytecode (native hint withdrawn: …)`). It exists for lists made by a tool, for
instance one that chooses functions by size (`46-cbc-selective-native.md`).

**Data.** A variable that native code uses and bytecode also uses stays in the image and native code
reaches it through a slot (N2). Static data cannot hold the address of such a variable, so a variable
or constant whose initializer names a shared variable (vtables, `typeinfo`, VTT) is shared itself;
the rule repeats until nothing changes. Only a thread-local variable used on both sides remains an
error (for a hint: the hint is withdrawn).

**Precedence (highest first):** mode list > `[[clang::cbc(…)]]` > Level 2 classification > TU
default `-fcbc-default-mode={bytecode|native|auto}` (default `auto`). Rationale: the list exists to
override code you cannot patch, including a wrong annotation. When the list overrides a conflicting
attribute, `-Rcbc-native` reports it.

Where each form of match is resolved:

| Binding time | Component | Sees |
|---|---|---|
| compile | `CodeGenModule` when setting function attributes (next to `Fn->addFnAttr("cbc")`, `CodeGenFunction.cpp`) | source file of the definition (`SourceManager`), qualified and mangled names |
| link | `CBCLink.cpp`, per module **before** `linkInModule` | `Module::getSourceFileName()`, IR names (`name:` via `llvm::demangle`) — so bitcode from earlier compiles (prebuilt `.a`) can be re-moded without recompiling |

`src:` at link time matches the module source path, not headers (the link has no per-function
include information). Document: use `fun:`/`name:` for header-defined functions at link time.

### 2.3 IR encoding

One function attribute: `"cbc-mode"="native"|"bytecode"` (absent = `auto`). The existing
unconditional `Fn->addFnAttr("cbc")` stays (it marks "compiled under -fcbc"). Declarations carry
the attribute too; additionally a module-level list is emitted for the §4.3 check:

```llvm
!cbc.mode.decls = !{!0}          ; one node per declaration annotated in this TU
!0 = !{!"kernel", !"native"}
```

## 3. Where the decision becomes a partition

Everything happens in `lld/CBC/CBCLink.cpp::linkToMemory`, between "IR-link all modules + archives"
and "construct CBC TM / O2" (today: right after the `HasNativeCxx` check). Current order is
IR-link → (CBC TM) → O2 → reject check → CBC codegen. New order:

```
1. IR-link everything (as now), apply --cbc-mode-list to each module before linkInModule
2. CBCNativeClassify (Level 2 pass; with Level 1 only: read attributes, run validation §4)
3. closure + legality (§4)
4. split:  Module C (bytecode)   Module N (native)           ← before any optimization
5. O2 + CBC pipeline on C with CBCTargetMachine              (as today)
6. data rewrite of N (§6), then O2 + host codegen of N with the host TargetMachine
7. wrap: blob + stubs + N.o + native inputs (§30) → deferred link
```

Splitting before O2 keeps the rule of `agents/26` §6.4: no inlining across the mode boundary by
construction (inlining a bytecode body into native code would drag `llvm.cbc.*`/emutls into X86
ISel; the reverse reintroduces unsupported constructs). At `-c` (prelink) time, clang's own inliner
*can* cross the boundary; prevent it with TTI (§3.1).

### 3.1 Keeping the prelink inliner out

`CBCTTIImpl` (`llvm/lib/Target/CBC/CBCTargetTransformInfo.h`) gets:

```cpp
bool areInlineCompatible(const Function *Caller, const Function *Callee) const override {
  return Caller->getFnAttribute("cbc-mode").getValueAsString() ==
         Callee->getFnAttribute("cbc-mode").getValueAsString();   // "" == auto == bytecode
}
```

(`auto` and `bytecode` are inline-compatible; `native` only with `native`.) `always_inline`
callees bypass TTI in LLVM's inline cost (they are decided before `functionsHaveCompatibleAttributes`),
so a `native` callee that is also `always_inline` marks its callers native — that propagation is
Level 2's job (§32 §3); Level 1 diagnoses it as `err_cbc_always_inline_native` at the call, with the
fix "remove always_inline or mark the caller native".

## 4. Classification output, closure and legality

Inputs: per-function mode (attribute/list), `needsNative(F)` (Level 2; for Level 1 only
"has attribute").

### 4.1 Seeds and propagation

`N0 = { F : mode(F) = native }`. Then:

1. **Upward forcing (signature legality).** A native function whose signature the CBC calling
   convention cannot represent (`sigLegal(F) = false`: any parameter/return type that is a vector,
   `x86_fp80`, `fp128`, `half`, `bfloat`, or an aggregate containing one — the same predicate the CC
   tables use; implement as `CBCTargetLowering::isCallSignatureLowerable(FunctionType*)` and have
   `CBCRejectUnsupportedIR` share it) cannot be called from bytecode. Every **direct caller** and
   every **address-taking** function of it is forced native, transitively. If the chain reaches
   `main`, an exported/default-visibility function that must remain bytecode (`mode = bytecode`),
   or an entry synthesized by the runtime, report the chain:
   ```
   error: 'main' would have to be native because it calls 'dot4(__m128, __m128)'
   note: 'dot4' is native and its signature cannot cross the bytecode/native boundary
   note: wrap the vector code in a function taking pointers/scalars, or mark both 'native'
   ```
   There is no downward forcing: a bytecode function with such a signature is unsupported *by
   itself* (its definition cannot be lowered), which Level 2 reports as `needsNative`.
2. **Mode conflicts.** `bytecode` ∧ forced native → error with the chain. `bytecode` ∧
   `needsNative` → error with the construct (Level 2's detector).
3. **Callee cloning (stay-native closure).** For each native function `n`, each *direct callee*
   `c` defined in the composite and not native:
   * `c` has `internal`/`private` linkage, or is `linkonce_odr`/`weak_odr`/`available_externally`
     (C++ templates, `static inline`): **clone** into N as `internal`. Recurse into `c`'s callees by
     the same rule. The clone runs native; it is not a mode change of the original (the original
     stays bytecode if bytecode code uses it).
   * otherwise (external definition): **call through its N2C stub** (add `"cbc-export"`).
   `-fcbc-native-clone={none,internal}` (lld: `--cbc-native-clone=`) selects; default `internal`;
   `none` makes every non-native callee a stub call (slower, no code duplication, smaller native
   part).
   Cloned functions that reference globals use §6 like any native code.
4. **Declarations.** A native function that only has a declaration in the composite (defined in a
   native input or library) needs nothing: it already is a native symbol (`agents/30` R1).

### 4.2 What may not be native

| Case | Diagnostic |
|---|---|
| function containing `invoke`/`landingpad`/`resume` (C++ EH regions) or calling `__cxa_*`/`_Unwind_*` | `err_cbc_native_eh`: `native functions cannot contain C++ exception handling; use -fno-exceptions for this function or isolate the native code in a leaf function`. Reason: CBC exceptions are engine regions (`agents/08`); host EH tables and the host `__gxx_personality_v0` do not interoperate with them, and the product hides the C++ ABI stubs (`isItaniumExceptionAbi` in `CBCWrap.cpp`). Exceptions must not propagate across the boundary; a `noexcept`-style barrier at native entry is a later option. |
| `setjmp`-calling function | native allowed; `longjmp` across the boundary is not supported (CBC `longjmp` is an engine mechanism, `agents/08`) |
| `thread_local` shared by native and bytecode | `err_cbc_shared_tls` (CBC TLS is emutls on the fiber block; native TLS is `%fs`/`TPIDR`). Used only by native: allowed, native TLS. |
| function in `llvm.global_ctors`/`dtors` | allowed (§7) |
| `main`, `__cbc_*` runtime entries, functions the synthesized entry calls | forbidden as native |
| `-fopenmp` | already a driver error |

### 4.3 Declaration consistency

After IR-link, for every `!cbc.mode.decls` entry `(name, mode)`: if `name` is defined in the
composite its definition's mode must equal `mode`, else error
`'kernel' is declared native in a.c but defined as bytecode in b.c`; if undefined it must not be
`bytecode`-declared. Declarations of functions defined in native inputs/libraries are always native
(no check needed).

## 5. Names, visibility, linkage between the two modules

N is a `Module` with `CloneModule(M, VMap, ShouldCloneDefinition)` where the predicate selects the
native set plus clones (§4.1.3); C is the original with native definitions replaced by declarations
(`Function::deleteBody`, keeping `"cbc-mode"="native"`). Reference implementation of linkage
fix-ups: `llvm/lib/Transforms/Utils/SplitModule.cpp` (it promotes internal symbols that cross
partitions with a hash suffix); do not call `splitModule` itself: its partitioning is by size, ours is by mode.

| Item | Treatment |
|---|---|
| native function `f` called from C | CBC-facing symbol: `f` if its visibility is default (public API, reached by name), else `__cbc_nat.f` defined in N with **hidden** visibility and reached through the host's native table (`agents/34`: `ld.native`, no `dlsym`, not in `.dynsym`); the declaration in C is renamed accordingly. Internal functions get a module-unique suffix (the IR linker already uniques colliding internals as `f.N`) |
| CBC function `g` called from N | declaration in N; the wrap defines the stub under the **same name** (hidden ELF visibility unless `g` is default-visible). `"cbc-export"` set on `g`. |
| address of `g` in N | the stub address; `g` marked `addressTaken` so `FNPTR64` in the image also stores the stub (existing mechanism) |
| address of native `f` in C | `ld.fnptr` of the AOT name above |
| Itanium ABI/`operator new` etc. | native code references them as stubs to the CBC definitions (the product's single C++ runtime). `agents/remaining-issues` records those stubs are hidden to avoid interposing host libstdc++; unchanged |

`dlsym` needs the native function in `.dynsym`: `-fvisibility=hidden` is the CBC default
(`Linux.cpp`), so default visibility is applied **only to the CBC-facing alias**; real definitions
stay hidden/internal. Pollution is limited to functions that bytecode actually calls.

## 6. Data

> **Implemented differently:** shared variables are reached through pointer slots filled by a synthesized
> constructor, not through `__cbc_image_base + offset`; see §14 "N2". The text below is the original design.

The data image is a single block laid out by `CBCLowerGlobals` and addressed through
`llvm.cbc.image.base` (`agents/07` §3). Native code cannot name a CBC global through ELF
relocations. Policy per global definition `G`, using users **after** partition and cloning:

| Users | Placement |
|---|---|
| bytecode only | image (unchanged) |
| native only, and initializer closure ⊆ {constants, other native-owned globals, native functions, stub addresses of exported CBC functions} | **native-owned**: defined in N (`.data/.rodata/.bss`), visibility hidden |
| both, or native-only with an initializer that points into the image | **shared**: lives in the image; N accesses it through the image base |
| private/internal `unnamed_addr constant` (string literals, tables) used by native | **cloned** into N (no identity requirement) |

Shared access in N: N declares `@__cbc_image_base = external hidden global ptr` (defined in the wrap
object, zero-initialized, `STV_HIDDEN`). `CBCLowerGlobals` offsets are needed, so the order is:
CBC codegen of C records `{symbol → offset}` (side channel like `CBCTakeExportsFromTargetMachine`),
then an IR pass `CBCNativeImageRewrite` on N replaces every use of a shared `@g` with
`getelementptr inbounds i8, ptr (load ptr, ptr @__cbc_image_base, !invariant.load), i64 off`
(constant-expression users are expanded with `convertUsersOfConstantsToInstructions` first), then
host O2/codegen. The image's `__cbc_image_init` (generated in the C module) starts with
`store i64 <image address>, ptr @__cbc_image_base` — expressed as a store to a native data symbol,
which `CBCLowerGlobals` already supports (`llvm.cbc.native.addr`, `agents/07` §3.4). Thus any
native code that runs after `__cbc_image_init` begins sees the base.

This also covers `static` locals of cloned helpers, function-local `static` tables shared with
bytecode, and `volatile`/atomic flags written by native code (cpuid-style feature flags) and read by
bytecode — the case that makes Level 2 usable (`32` §6).

Delivery stages: **N1** (first landing) = native-owned and cloned-constant only; any shared
global → `err_cbc_shared_global` pointing at the global and both users. **N2** = image-relative
access. Level 2 requires N2.

Not supported in either stage: `thread_local` shared (§4.2), a native function reading a CBC global
by *symbol name* from assembly (`30` R3), 16-byte atomics on shared data from native code with
different lock-free assumptions than CBC (CBC caps inline atomics at 64 bits via
`TargetInfo.cpp`; native N must be compiled with the same `MaxAtomicInlineWidth` — it is, since the
cap is applied in clang before bitcode is emitted).

## 7. Constructors, destructors, `atexit`

`llvm.global_ctors`/`dtors` entries stay in C **even when the function is native** (the entry then
references the declaration, and the CBC static-initialization sequence calls it through an AOT
call). N never carries `.init_array` entries, so no native code runs before `__cbc_image_init`,
and `agents/19` ordering applies uniformly. Dynamic initialization of a native-owned global, which
requires its constructor, is just a function in the same list.

## 8. Diagnostics and observability

* `-Rcbc-native` (clang remark group `cbc-native`): per function, `'f' compiled as native (attribute | mode list a.txt:12 | …)`; `'f' calls bytecode 'g' through a stub` (each native→bytecode edge); `cloned 'h' into native`.
* `lld --cbc-print-partition[=file]`: final table `function, mode, reason, #native→bytecode calls, shared globals touched`.
* `-Wcbc-native-hot`: warning when a native function contains a loop calling a stub (heuristic, via `LoopInfo` in the classification pass).
* Sema (attribute): `err_cbc_mode_mismatch`, `err_cbc_native_main`, `warn_cbc_attr_without_cbc` (off by default).
* Link-time errors always name the function, its source file if debug info is present, and the
  mode origin.

## 9. Host code generation of module N

* `TargetRegistry::lookupTarget(hostTriple)` + `createTargetMachine(Host, CPU="", Features="",
  Reloc::PIC_, CodeModel::Small, O2)`; per-function `target-cpu`/`target-features` IR attributes
  from clang (including `target("avx2")`) decide ISA, exactly as in ordinary LTO. The TM default CPU
  is `generic` (as the wrap module, `codegenWrapObject`).
* New pipeline: `PassBuilder PB(HostTM)`; `buildPerModuleDefaultPipeline(O2)` — vectorizers on, since
  those are the point of native kernels. The data rewrite (§6) runs before it.
* Emulated TLS is **not** forced on N: `Options.EmulatedTLS` is set only on the CBC TM
  (`CBCLink.cpp` already does that); native TLS stays native.
* Output goes to a temp `.o` (`writeTempObject`) added to `generatedObjects` (`30` §3.3). A
  separate object from the wrap module keeps module asm of the trampoline table (`buildTableAsm`)
  out of N.
* AArch64: carry the module flags `branch-target-enforcement`, `sign-return-address` from the
  composite to N; `CBCWrap` already marks the wrap object.

## 10. Interaction with other work

* **Compat headers** (`llvm/tools/cbc-ld/crt/include/*`): must go for Level 1/2 to be useful; see
  `32` §2. Without that, a `[[clang::cbc(native)]]` function cannot even include
  `<immintrin.h>`.
* **`long double`**: `agents/26` §5 plans to treat x87 `long double` as unsupported in bytecode
  rather than remap it; Level 1 is the escape hatch (`native` functions use real `long double`). The
  boundary rule (§4.1.1) means a native function taking/returning `long double` forces its callers
  native. Today the `-Wcbc-long-double` warnings and `TargetInfo.cpp`'s width cap are unrelated.
* **`#pragma clang attribute`** and `-fcbc-mode-list` give per-region control for third-party
  headers.

## 11. File-level change list

| Area | File | Change |
|---|---|---|
| attribute | `clang/include/clang/Basic/Attr.td`, `AttrDocs.td`, `SemaDeclAttr.cpp` (`handleCBCAttr`), `DiagnosticSemaKinds.td` | `cbc(mode)`; redeclaration merge in `SemaDecl.cpp` (`mergeDeclAttributes`) |
| mode list | `llvm/include/llvm/Support/CBCModeList.h`, `llvm/lib/Support/CBCModeList.cpp`; clang `Options.td` (`-fcbc-mode-list=`, `-fcbc-default-mode=`), `CompilerInvocation.cpp`, `LangOptions`/`CodeGenOptions` | parse, query |
| codegen | `clang/lib/CodeGen/CodeGenFunction.cpp` (near `addFnAttr("cbc")`) | emit `"cbc-mode"`; module `!cbc.mode.decls` |
| driver | `clang/lib/Driver/ToolChains/CBC.cpp` | forward mode lists to lld |
| lld | `lld/ELF/Options.td` (`--cbc-mode-list`, `--cbc-native-clone`, `--cbc-print-partition`), `Driver.cpp` | options |
| link | `lld/CBC/CBCLink.cpp`, new `lld/CBC/CBCPartition.cpp` (+header) | steps 2–6 of §3 |
| backend | `llvm/lib/Target/CBC/CBCTargetTransformInfo.*` (inline compat), `CBCFileWriter.cpp` (`cbc-export`), `CBCLowerGlobals.cpp` (offset side channel, `__cbc_image_init` base store), `CBCRejectUnsupportedIR.cpp` (shared legality predicate) | |
| pass | `llvm/lib/Target/CBC/CBCNativeImageRewrite.cpp` | §6 |
| wrap | `lld/CBC/CBCWrap.cpp` | define `__cbc_image_base`; add `generatedObjects` |
| tests | `clang/test/Sema/cbc-attr.c`, `clang/test/CodeGen/cbc-mode.c`, `lld/test/ELF/cbc-partition-*.ll`, `llvm/test/CodeGen/CBC/image-rewrite.ll`, `cbc-stdlib-tests/native/*.c` | |

## 12. Test plan (end to end)

All run with `cbc-stdlib-tests/run.sh` (x86-64) and `run-android.sh` (device), as `native-*.c`:

1. `[[clang::cbc(native)]]` function using `<immintrin.h>` (x86) / `<arm_neon.h>` (aarch64), called
   from bytecode with pointers; result compared to a scalar reference.
2. Native function with inline asm (`rdtsc`/`cpuid`; `mrs` on aarch64) returning a scalar.
3. Native→bytecode callback (`qsort` comparator in bytecode called from a native sort), nested
   twice; with > 8 integer args and a `double` argument.
4. Function pointers both ways, equality of `&bytecode_fn` taken in native and in bytecode.
5. Shared global (N2): native writes `g`, bytecode reads, and the reverse; static-local in a cloned
   helper; string literal constants.
6. Mode list: file-wide `[native]` plus `[bytecode]` override; list overriding a conflicting attribute
   (expects the remark).
7. Negative: `native` on `main`; EH in native; shared TLS; always_inline native into bytecode;
   upward-forcing chain reaching `main`; declaration/definition mode mismatch across TUs.
8. Constructors: `__attribute__((constructor))` native function runs once, after image init.

## 13. Open questions

1. Is cloning internal callees the right default, or should native→bytecode edges always be stubs
   (simplest, slowest)? The flag makes it switchable. **Partly answered:** a stub edge costs one native→bytecode
   transition (41 ns on the arm64 device, doc 32 §15) against ~1 ns of native work per loop iteration, so
   cloning stays the default; `--cbc-native-clone=none` is kept for code-size experiments. No SIMD kernel with
   helpers has been measured end to end.
2. `src:` at link time cannot see header-defined functions (no per-function origin). Emit
   `"cbc-src"="<path>"` per function in clang when a mode list is in use? Costs a string per
   function; recommend only when `-fcbc-mode-list` is given at compile time.
3. **(Resolved)** `areInlineCompatible` is bypassed for `always_inline` callees: verified in this tree
   (`llvm/lib/Analysis/InlineCost.cpp`: the `AlwaysInline` check at line ~3215 precedes
   `functionsHaveCompatibleAttributes` at ~3230). Hence Level 2's explicit propagation (§32 §3).
4. **(Answered for functions)** The CBC-facing names are plain default-visibility functions
   (`__cbc_nat.<name>`), not aliases, and resolve on the arm64 device (`nat_l1`..`nat_l5`). Not tested: a
   hidden-versioned alias (none is generated) and ifunc, which is rejected on Android by design. Original
   question: bionic's `dlsym` on a DSO handle for hidden-versioned symbols — verify the CBC-facing
   aliases resolve with `RTLD_LOCAL` (the engine opens the host library with
   `dlopen(dli_fname, RTLD_LAZY|RTLD_LOCAL)`, `cbc-engine/src/runtimesupport/impl/presets.cpp`).

## 14. Implementation status (N1)

Implemented and verified on x86-64 and on an arm64 Android device (`cbc-stdlib-tests/native/l1_*.c`,
`run-android.sh`, `clang/test/{Sema,CodeGen}/cbc-*.c`, `lld/test/ELF/cbc-native-input.s`):

* Attribute `[[clang::cbc(native|bytecode|auto)]]` / `__attribute__((cbc(...)))` (`Attr.td`, `SemaDeclAttr.cpp`;
  `auto` is a keyword, accepted by a special case in `ParseDecl.cpp`), ignored without `-fcbc`;
  redeclaration mismatch and `main` errors; `-Wcbc-unsupported` is not issued inside native functions.
* `-fcbc-mode-list=` / `--cbc-mode-list=` (`llvm/Support/CBCModeList`), `-fcbc-default-mode=`; IR attribute
  `"cbc-mode"` plus `"cbc-mode-origin"`, `!cbc.mode.decls`. Link-time list applies per module before
  `linkInModule` (`src:`/`mainfile:` both match the module source file).
* `CBCTTIImpl::areInlineCompatible`.
* `lld/CBC/CBCPartition.cpp`: seeds, EH/runtime-name errors, upward forcing for illegal signatures,
  cloning of internal/linkonce callees (`--cbc-native-clone=none` disables), data placement N1 (native-owned
  variables, cloned constants, **shared variable = error**), stubs for bytecode functions called from N
  (`"cbc-export"`, `"cbc-addr-taken"` when the address escapes), `__cbc_nat.<name>` for natives called from
  bytecode that are not default-visibility externals (and all `_Z` names), split by `CloneModule`, host O2
  pipeline and object code (`compileNativeModule`), `--cbc-print-partition`.
* The generated object is forwarded by the wrap before the native inputs of doc 30, temp files removed afterwards.
* `CBCSynthesizeEntry`: a native constructor is a declaration in the bytecode module and is still called.

Differences from the text above: no `"cbc-src"`, the `-fcbc-mode-list` entries are not consulted by Sema (so asm in a list-native function
still gets `-Wcbc-unsupported`), `__attribute__((destructor))` does not run under `-fcbc` at all (pre-existing, see doc 33 R10), the TLS-in-clone check is
conservative, `isCallSignatureLowerable` is not shared with `CBCRejectUnsupportedIR` yet.
Not done: N2 (image-relative shared globals, `CBCNativeImageRewrite`), declaration/definition mode consistency
across TUs (§4.3, metadata is emitted but not checked).

### N2 (implemented): shared globals through pointer slots

§6 proposed image base + offsets from the CBC layout, which needs the data layout of module C before
module N can be finished. The implementation uses a simpler scheme with the same effect and no side
channel from code generation:

* A variable used by both sides stays in the image of C (`P.Shared` in `CBCPartition.cpp`).
* Module N defines, for each shared variable `g`, a default-visibility slot
  `ptr @__cbc_shared.g = null` (hidden visibility; CBC reaches the slot through the native table, `agents/34`); every use of `g` in N becomes
  `load ptr, @__cbc_shared.g`.
* Module C declares the slot as native data (the existing `llvm.cbc.native.addr` path) and a synthesized
  internal function `__cbc_native_bind` stores `&g` into it. It is entered **first** in `llvm.global_ctors`
  (priority 0), so it runs after the image initialization and before every other constructor, native
  constructors included.
* Errors: a thread-local used by both sides (emutls vs native TLS), and static data in N (native-owned
  variable or cloned constant) whose initializer takes the address of a shared variable.
* Verified: `cbc-stdlib-tests/native/l1_shared.c` (both directions, internal variable, `volatile` flag,
  constant table, static local of a helper called from both sides, address identity) on x86-64 (`-O0`, `-O1`)
  and the arm64 device.

### Diagnostics added later

* `err_cbc_always_inline_native` (Sema, `BuildResolvedCallExpr`): a call to a `cbc(native)` + `always_inline`
  function from a `cbc(bytecode)` function or from `main`. From any other caller there is no error: the
  caller becomes native automatically (doc 32 §3 step 2).
* `-Rcbc-native`: at `-c` the remark `'f' compiled as native code (attribute | mode list file:line (overrides
  the attribute) | -fcbc-default-mode)` for definitions (`remark_cbc_native`, from `CodeGenModule`); at link
  (`--cbc-native-remarks`, which the driver passes for `-Rcbc-native`) one remark per native function, per
  clone (`cloned 'h' into native code`) and per native -> bytecode call (`calls bytecode function 'g'
  through a stub (slow path)`).
* `-Wcbc-native-hot`: see doc 32 §15.
