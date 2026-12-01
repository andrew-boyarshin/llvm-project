# 32 — Level 2: automatic fallback to native code

Status: **S3, most of S4 and the call-cost model of S5 implemented** (see §14, §15); outline-asm is design. Builds on `31-native-functions.md` (partition, data, calls,
mode list) and `30-native-inputs-and-asm.md`. Level 2 only adds *who decides*: a classifier marks
functions CBC cannot represent as `native`, then Level 1's machinery does the rest. Paths relative
to `llvm-project-upstream`; `agents/NN` = `agents/NN-*.md`.

## 0. Goal and principle

> A construct CBC cannot represent must never be a build failure by default. The function that
> contains it becomes host code; everything else stays bytecode.

Three requirements follow:

1. **Precise** — mark the function that contains the construct, not its callers (§3: no
   "infection" by inlining).
2. **Predictable** — one shared predicate decides both "fall back" and "reject" (today
   `CBCRejectUnsupportedIR` plus Sema warnings plus ISel crashes disagree), and the user can see
   and control the decision (§7, §8).
3. **Safe** — when fallback is impossible (§5), the error names the chain and the fix.

## 1. The unsupported-construct catalogue

> State before implementation (2026-12-01); the "Today" column is historical. Two rows were **corrected by
> experiment** during implementation: U8 (vector parameters work between bytecode functions; only calls to
> *declarations*, i.e. host-ABI callees, and native callees force a caller native) and the handling of `main`
> (never marked; see §14).

Verified by experiment on 2026-12-01 (`-fcbc -O1`, link with the SDK) unless marked *(code)*, which
is read from `llvm/lib/Target/CBC/*.cpp`:

| # | Construct (IR form) | Today | Class |
|---|---|---|---|
| U1 | non-empty inline asm (`call asm "…"`); `naked` bodies | link: `CBCRejectUnsupportedIR` fatal | body |
| U2 | module-level asm (`M.getModuleInlineAsm()`) | link: obscure MC errors from the CBC asm parser; the reject pass is not reached first | module |
| U3 | target intrinsics `llvm.x86.*`, `llvm.aarch64.neon.*`, `llvm.aarch64.sve.*` | link: fatal | body |
| U4 | other target-specific intrinsics: `llvm.aarch64.*` (crc32, `ldxr/stxr`, `dmb/dsb/isb`, `hint`, `sysreg`), `llvm.read_register`, `llvm.write_register`, `llvm.x86.*` not matching U3 prefixes | *(code)* not rejected cleanly; fails in ISel (`CBC cannot select`) | body |
| U5 | `x86_fp80`, `fp128`, `ppc_fp128` as a value, operand, load/store type, global, `va_arg`, or in the function type | link: fatal | body or signature |
| U6 | `half`/`bfloat` arithmetic or conversion (`fp16_to_fp`, `bf16_to_fp`) | link: **`CBC cannot select`** — a `report_fatal_error` abort, no function name | body |
| U7 | `GlobalIFunc` | link: fatal `ifunc` | module/function |
| U8 | vector type in the **signature** (`__m128`, `__m256`, NEON `float32x4_t`, `<N x T>` params/returns) | *(code)* CC tables have no vector register classes; not diagnosed | signature |
| U9 | explicit `target(...)`/`target_clones`/`target_version` features beyond the module baseline | `-Wcbc-unsupported` at `-c`, then accepted and ignored (verified: `target("avx2")` function links) | advisory (see §2.4) |
| U10 | C++ `invoke/landingpad` combined with any of the above | n/a | forbids fallback (§5) |
| U11 | `__builtin_setjmp`, nested functions needing trampolines, `thread_local` shared across modes | setjmp/tls links today | not unsupported; see 31 §4.2 |

Constructs that currently compile and link and therefore are **not** in the catalogue (verified
compile+link only, not run): `__builtin_prefetch`, `__builtin_trap`, `__builtin_return_address`,
`__builtin_readcyclecounter`, `__builtin_cpu_supports`, `__int128`, `_BitInt(256)`, portable
`vector_size` operations (scalarized), generic-IR intrinsics from real x86 headers
(`_mm_add_ps`, `_mm_mul_ps`, `_mm_sqrt_ps` → `fadd/fmul/llvm.sqrt` on `<4 x float>`), 16-byte atomics
(`__atomic_*` libcalls), TLS, empty asm `asm("" ::: "memory")` (handled by `CBCLowerGlobals`).
Behavioural checks for these belong to the §9 test list; if any turns out to miscompile it moves
into the catalogue (a table row plus a predicate clause, nothing else).

### 1.1 Single source of truth

New file `llvm/lib/Target/CBC/CBCUnsupported.{h,cpp}`:

```cpp
enum class CBCUnsupportedKind { InlineAsm, ModuleAsm, TargetIntrinsic, FPType, HalfArith,
                                IFunc, VectorSignature, FPSignature, TargetFeatures };
struct CBCUnsupportedReason { CBCUnsupportedKind Kind; const Instruction *I; std::string Detail; };
bool cbcFunctionNeedsNative(const Function &F, SmallVectorImpl<CBCUnsupportedReason> *Why = nullptr);
bool cbcSignatureLowerable(const FunctionType *FT);   // = !(U8 || signature part of U5)
```

`CBCRejectUnsupportedIR` becomes the *consumer* of the same predicate (it fails only for functions
that are still bytecode and still unsupported, i.e. `mode=bytecode`). U6 is added to the predicate
so the `CBC cannot select` abort for `half` disappears from normal use. The predicate has a unit test
that runs it over every IR function in `llvm/test/CodeGen/CBC` and over the ISel-failure
corpus gathered in §9, asserting "predicate says OK ⇒ ISel succeeds".

An optional later stage (**probe**): for functions where the predicate says OK, trial-select in a
scratch module and demote on failure. Rejected for v1: `report_fatal_error` in ISel
(`CBCISelDAGToDAG.cpp`, `CannotYetSelect`) is not recoverable without installing a fatal handler and
`CrashRecoveryContext`, and CBC passes are module-oriented. The catalogue approach plus the
corpus test is cheaper and deterministic.

## 2. Frontend: stop hiding the headers; stop warning

### 2.1 Delete the compat intrinsic stubs

Remove from the install: `immintrin.h x86intrin.h x86gprintrin.h mmintrin.h xmmintrin.h emmintrin.h
pmmintrin.h cpuid.h` (x86) and `arm_neon.h` (both flavours) — sources
`llvm/tools/cbc-ld/crt/include/`, rules in `llvm/tools/cbc-ld/CMakeLists.txt` (`WITH_X86_HEADERS`,
the `TARGET_DIR MATCHES "aarch64"` block). Keep `bits/floatn.h` (a separate `__float128`
prototype problem), `unwind.h` and the libc++ configuration. (Also delete the driver comment
"CBC empty-guard *intrin.h wrappers" in `Linux.cpp` `AddClangSystemIncludeArgs`; keep the include
path for the remaining headers.) This was already the decision of `agents/26` §4.3; it was never
carried out.

Why this is safe: with the stubs gone the real clang resource headers are used. Intrinsics that
lower to generic IR keep working in bytecode (`_mm_add_ps` → `fadd <4 x float>`, scalarized by
ISel); those that map to `llvm.x86.*` make *that function* native (U3). Code that only
`#include`d the header and used no intrinsic compiles exactly as before.

### 2.2 Macros

x86-64 already defines `__SSE2__`, `__MMX__`, `__SSE_MATH__` etc. (verified, `clang -fcbc -dM -E`);
only AArch64 undefines `__ARM_NEON*` in `InitPreprocessor.cpp` and passes `-target-feature -neon`
in `Linux.cpp`. With fallback in place the two flavours should follow one policy, selectable:

`-fcbc-simd=` | meaning
---|---
`native` | host SIMD macros stay defined; SIMD code paths are compiled and their functions fall back to native (Level 2) |
`portable` | undefine SIMD feature macros (the AArch64 list in `InitPreprocessor.cpp`, extended with the x86 `__MMX__ __SSE*__ __AVX*__ __FXSR__`-class macros where that is possible) so portable code takes scalar paths and nothing becomes native |

Defaults: x86-64 `native` (it cannot be anything else for the ABI: SysV needs SSE2 —
`agents/26` §4.3), and AArch64 `native` as well since the call-cost measurement (§15) justified switching
(it was `portable` until then). `-fcbc-simd=portable` on x86-64 only undefines macros; it never changes
`target-features`.

### 2.3 Sema warnings become remarks

`Sema::DiagnoseCBCInlineAsm`, `DiagnoseCBCTargetBuiltin`, `DiagnoseCBCTargetAttr`
(`clang/lib/Sema/SemaCBC.cpp`, call sites in `SemaStmtAsm.cpp`, `SemaChecking.cpp`,
`SemaDeclAttr.cpp`) and `DiagnoseCBCLongDouble*` stop firing while fallback is enabled
(`-fcbc-fallback=native`, the default). They remain, as warnings, for `-fcbc-fallback=error`
(§7), where they help locate the construct early. The long-double *format* check
(`'%Lf'` in `SemaChecking.cpp`) is unrelated and stays.

### 2.4 `target("…")` (U9)

A function with explicit target features that CBC does not model is not *unsupported* by itself
(it links today and the features are ignored). Policy: such a function stays bytecode unless it
contains U1–U8. Rationale: the author wrote portable code in an AVX2-tuned function; running it
interpreted is correct, just slower. `-fcbc-fallback-target-attr` (off by default) flips this: any
function with `target`/`target_clones`/`target_version` becomes native, because its purpose is
speed. `target_clones`/`target_version` generate an ifunc (U7) anyway, so multi-versioned functions
always go native.

## 3. The classification pass (clang `-c` and lld, same code)

`CBCNativeClassifyPass` (new, `llvm/lib/Target/CBC/CBCNativeClassify.cpp`), a module pass registered
by `CBCTargetMachine::registerPassBuilderCallbacks` at the **pipeline start** extension point
(`registerPipelineStartEPCallback`).

Both consumers get it for free, verified in this tree:
`PassBuilder::PassBuilder` calls `TM->registerPassBuilderCallbacks(*this)`
(`llvm/lib/Passes/PassBuilder.cpp:598`), clang builds its PassBuilder with the CBC TM at
`BackendUtil.cpp:918`, and lld's `linkToMemory` constructs `PassBuilder PB(TM.get())`. The start EP is
invoked by `buildPerModuleDefaultPipeline`, `buildThinLTOPreLinkDefaultPipeline` and
`buildO0DefaultPipeline` (`PassBuilderPipelines.cpp:1797,1899,2444`). `-fcbc -c` uses the
`FullLTOPreLink` flavour of the per-module pipeline, so the pass runs **before clang's inliner at
every optimization level, including `-O0`**.

Algorithm (one module, linear):

1. For each function definition `F` with `mode(F) ≠ bytecode` (attribute from 31 §2): compute
   `needsNative(F)` via `cbcFunctionNeedsNative`. `mode = native` ⇒ true.
2. **Propagate through forced inlining.** If `F` calls `G` with `alwaysinline` and
   `needsNative(G)`, then `needsNative(F)` (fixpoint over the module call graph restricted to
   `alwaysinline` edges). This is required because LLVM's inline cost evaluates `alwaysinline`
   before attribute compatibility (`llvm/lib/Analysis/InlineCost.cpp:3215` vs `3230`), so TTI
   cannot stop it, and the x86/NEON intrinsic wrappers in the resource headers are all
   `__always_inline__`. Without this step `_mm_movemask_ps` → `llvm.x86.sse.movmsk.ps` would land
   in whatever function called the wrapper and then in *its* callers' bodies after later inlining.
3. Set `"cbc-mode"="native"` and `"cbc-auto"="<kind>"` (reason, for remarks) on each
   `needsNative` function that has no explicit mode. If it is not `alwaysinline`, also add
   `noinline`; combined with the TTI hook (31 §3.1) this keeps the prelink inliner from merging a
   native function into bytecode callers. (Evidence that this matters: verified on 2026-12-01 —
   the link error for `static inline rdtsc()` named **`main`**, because clang's prelink inliner had
   already folded it into `main`.)
4. `signature` kinds (U8, U5-in-signature): additionally record `"cbc-sig-illegal"` so the link-time
   closure applies the upward forcing of 31 §4.1.1.
5. Module-level: if `getModuleInlineAsm()` is non-empty (U2): move it into module N at partition
   time (§4); at `-c` just record `!cbc.module.asm` presence (named metadata flag) so the link can
   diagnose before MC runs.
6. Emit `-Rcbc-native-fallback` remarks per marked function with the reason and `SourceLocation`
   of the first offending instruction (`DebugLoc`).

At link (lld) the same pass runs again on the composite at the start of `linkToMemory`
(idempotent; marks anything from bitcode produced before this feature, and from `--cbc-mode-list`
overrides), then 31 §3–§4 partitions. Running it at both ends is what makes the pre-link `noinline`
effective and the final decision authoritative.

### 3.1 `main` and entry points

> **Changed:** `main` and `__cbc_*` are never marked by the classifier; what they still contain after
> optimization is rejected by `CBCRejectUnsupportedIR` (§14). Outlining (§10 item 1) is the way out.

`needsNative(main)` is an error (31 §4.2) unless the construct can be isolated: Level 2 prints
`note: move the code that needs '<construct>' into a separate function; the compiler can do that
automatically for single statements with -fcbc-outline-asm (see §10)`.

## 4. Partition interplay

Unchanged from 31 §3–§6 except for module asm (U2): file-scope `asm("…")` and its symbols are moved
into N as module asm (`N->appendModuleInlineAsm`); undefined-in-C references to symbols it defines
become native symbols automatically (they are declarations), subject to `30` R1 (default
visibility) — module asm that defines `.hidden` symbols is diagnosed with the same text.
ifunc (U7): `GlobalIFunc`, its resolver, and everything the resolver calls (cloned, 31 §4.1.3)
move to N; CBC callers reach the ifunc symbol with `dlsym`, which glibc resolves through the
resolver. Not supported on bionic (error `ifunc is not supported on Android CBC`).

## 5. When fallback is impossible

| Situation | Behaviour |
|---|---|
| construct inside a function with C++ EH regions (31 §4.2) | error naming both; suggest isolating the construct in a leaf function (and, later, `-fcbc-outline-asm`) |
| upward forcing reaches `main` or a `mode=bytecode` function | error with the chain (31 §4.1.1) |
| native function needs a shared `thread_local` | error (31 §4.2) |
| shared global | **Supported since N2** (31 §14). Still an error: a thread-local used by both sides, and native data whose initializer takes the address of a shared variable |
| `-fcbc-fallback=error` | no fallback: the legacy hard error, but from the shared predicate, naming function, construct, and source line (replaces `LLVM ERROR` aborts, which currently give no source location and sometimes no function: U6) |
| fallback on a target whose host back end is not linked into the toolchain | not applicable (x86 and AArch64 are always linked into `ld.lld`: `InitializeAllTargets()` in `lld/ELF/Driver.cpp`) |

## 6. Why data sharing makes or breaks Level 2

A typical auto-fallback site:

```c
static unsigned cpu_features;                      // image global (bytecode reads it)
static void init_cpu(void) {                        // contains inline asm → native
    unsigned a,b,c,d; __asm__("cpuid" : "=a"(a),"=b"(b),"=c"(c),"=d"(d) : "0"(1));
    cpu_features = c;                               // native writes shared data
}
int main(void){ init_cpu(); return cpu_features & 1; }   // bytecode reads it
```

`init_cpu` is native; `cpu_features` has both users → *shared* → image-relative access
(31 §6). Without that the classifier would reject the program, which is the exact failure we are
removing. Hence the delivery order in §11: Level 1 N1 → Level 1 N2 → Level 2.

## 7. Policy knobs

| Option | Values | Default | Meaning |
|---|---|---|---|
| `-fcbc-fallback=` (lld `--cbc-fallback=`) | `native`, `error` | `native` | `error` = today's behaviour with better diagnostics |
| `-fcbc-fallback-target-attr` | flag | off | §2.4 |
| `-fcbc-default-mode=` | `auto`, `bytecode`, `native` | `auto` | TU default (31 §2.2); `bytecode` equals "classify but never fall back" for that TU |
| `-fcbc-simd=` | `native`, `portable` | per flavour (§2.2) | macro policy |
| `-fcbc-native-clone=` | `internal`, `none` | `internal` | 31 §4.1.3 |
| `-Rcbc-native-fallback`, `-Rcbc-native` | remark groups | off | which function, why, where |
| `--cbc-print-partition[=file]` | | off | final table (31 §8) |
| `-Werror=cbc-native-hot` | warning | on (warning) | native function loops over bytecode stub calls |

Everything is also settable per function (attribute) and per path/name (mode list), with the
precedence of 31 §2.2: list > attribute > classification > TU default.

## 8. Diagnostics (examples)

```
a.c:12:5: remark: 'rdtsc' compiled as native code: inline assembly [-Rcbc-native-fallback]
a.c:30:9: remark: 'dot4' compiled as native code: target intrinsic 'llvm.x86.sse41.dpps' [-Rcbc-native-fallback]
a.c:44:3: remark: 'frame' calls bytecode 'draw' through an N2C stub (slow path) [-Rcbc-native]
error: 'main' would have to be native because it calls 'dot4(__m128, __m128)'
note: 'dot4' is native: signature uses a vector type, which cannot cross the bytecode/native boundary
note: call chain: main -> mix -> dot4
```

`--cbc-print-partition` output is stable text (`function<TAB>mode<TAB>origin<TAB>reason`) for
tests.

## 9. Tests

* `llvm/unittests/Target/CBC/UnsupportedTest.cpp`: predicate on hand-written IR for each U row.
* **Corpus test** (`llvm/test/CodeGen/CBC/classify-corpus/`): for every `*intrin.h` intrinsic of
  `clang/test/CodeGen/X86/*-builtins.c` and `clang/test/CodeGen/AArch64/neon-intrinsics.c`
  (already in-tree), compile with `-fcbc -O0` to bitcode, run classification, then CBC codegen on
  the functions classified bytecode; any ISel failure is a missing predicate clause.
* `clang/test/CodeGen/cbc-classify.c`: `-O0..-O3`; asserts attributes and `noinline`; asserts
  `static inline rdtsc()` is not inlined into `main` (the failure observed on 2026-12-01).
* `clang/test/Headers/cbc-intrin.c`: `#include <immintrin.h>` compiles under `-fcbc` for every
  header (x86); `<arm_neon.h>` for the Android flavour with `-fcbc-simd=native`.
* `lld/test/ELF/cbc-fallback-*.ll`: partition result for inline asm, intrinsic via always_inline
  wrapper, vector signature chain to `main` (error), ifunc, module asm, EH + asm (error).
* End to end `cbc-stdlib-tests/native/auto-*.c`: cpuid/rdtsc helper with shared global;
  SSE `_mm_movemask_ps` helper; AArch64 NEON helper on the device; `__float128` accumulate helper;
  `_Float16` conversion helper; ifunc'd `memcpy` replacement; file-scope asm defining a function.
* GCC torture: re-enable entries currently in `torture_excluded` that are fallback-fixable
  (non-empty inline asm `pr121957`, `pr123625-3`; x87 `990413-2`; `long double` families of
  `remaining-issues.md` §1; `_FloatN`/`__bf16`) and compare expected output.

## 10. Later refinements (explicitly not v1)

1. **`-fcbc-outline-asm`**: move a single `asm` statement with simple operands (`r`, `m`, `i`, tied)
   into its own native leaf function so a big function that contains one `cpuid` stays bytecode.
   Not possible for `asm goto`, flag outputs (`=@cc*`), x87 constraints, `%rsp`/frame-relative
   asm, memory-clobbers that rely on surrounding code motion; those keep function granularity.
2. **Call-cost model**: measure bytecode→native and native→bytecode call latency (engine adapter,
   N2C attach) on x86-64 and the arm64 device, then decide `-fcbc-simd` default for AArch64 and a
   threshold for `-Wcbc-native-hot`.
3. **Native-ABI vectors in the CBC CC**: allow `<4 x float>` as four FR registers *only for
   CBC-to-CBC* calls; not needed if signatures are rare.
4. **Probe-based classification** (§1.1).

## 11. Delivery order

> Status 2026-12-02: S0, S1, S2, S3 done; S4 done except `-fcbc-fallback-target-attr` and the unit/corpus tests;
> S5: the call-cost model is done (§15), outline-asm is not.

| Step | Content | Doc |
|---|---|---|
| S0 | Native inputs (`.S`, `.o`, native archives) | 30 |
| S1 | Attribute + mode list + partition, N1 data (no shared globals), `cbc-export` | 31 |
| S2 | N2: image-relative shared data, `__cbc_image_base` | 31 §6 |
| S3 | `CBCUnsupported` predicate + classifier pass + remarks; drop compat intrinsic stubs and Sema warnings | 32 |
| S4 | `-fcbc-simd`, `-fcbc-fallback=error` diagnostics polish, torture re-enable | 32 |
| S5 | outline-asm, cost model | 32 §10 |

S3 must not land before S2 (see §6).

## 12. File-level change list (this document only)

| File | Change |
|---|---|
| `llvm/lib/Target/CBC/CBCUnsupported.{h,cpp}` (new) | predicate (§1.1) |
| `llvm/lib/Target/CBC/CBCNativeClassify.cpp` (new), `CBCTargetMachine.cpp` | pass + `registerPassBuilderCallbacks` |
| `llvm/lib/Target/CBC/CBCRejectUnsupportedIR.cpp` | consume predicate; clean errors for U2, U6 |
| `llvm/tools/cbc-ld/CMakeLists.txt`, `crt/include/*intrin.h`, `cpuid.h`, `arm_neon.h` | delete stubs and install rules |
| `clang/lib/Driver/ToolChains/Linux.cpp`, `clang/lib/Frontend/InitPreprocessor.cpp` | `-fcbc-simd`; stop forcing `-neon` when `native` |
| `clang/lib/Sema/SemaCBC.cpp`, `SemaStmtAsm.cpp`, `SemaChecking.cpp`, `SemaDeclAttr.cpp` | warnings gated on `-fcbc-fallback=error` |
| `clang/include/clang/Basic/DiagnosticGroups.td`, `DiagnosticFrontendKinds.td`, `Options.td` | remark groups and options |
| `lld/CBC/CBCLink.cpp`, `lld/ELF/Options.td` | run classifier; `--cbc-fallback` |

## 13. Open questions

1. **(Resolved: `native` on both.)** Should `-fcbc-fallback` default to `native` for AArch64 Android on day
   one? The device path was exercised with `nat_l1`..`nat_l5` and the GCC torture corpus on the device
   (doc 31 §14, doc 32 §14–§15); the known gap is native→bytecode calls with stack arguments on arm64
   (`33` §5 item 3).
2. Remarks at `-c` fire for header functions in every TU (e.g. every includer of `<cpuid.h>`).
   Default remarks off; add `-Rcbc-native-fallback` filtering by `-fcbc-remark-user-code-only`
   (system headers excluded) if the volume is a problem.
3. The classifier runs under the CBC TM's pass pipeline, so a user who passes `-fno-cbc` for a TU
   gets none of it (correct: that TU is native). Mixed TU flag sets (`-fcbc` with `-fno-lto -c`)
   remain an error as today.

## 14. Implementation status

Implemented (x86-64 verified in `cbc-stdlib-tests/native/auto_*.c`, `clang/test/CodeGen/cbc-classify.c`,
`lld/test/ELF/cbc-fallback.ll`; arm64 device: `auto_cpuid.c`, `auto_fp.c` incl. `long double` = fp128):

* `llvm/lib/Target/CBC/CBCUnsupported.{h,cpp}`: `cbcFunctionNeedsNative`, `cbcSignatureLowerable`,
  `cbcClassifyModule`, `CBCNativeClassifyPass` registered at the pipeline start of the CBC target machine
  (`registerPassBuilderCallbacks`), so it runs in clang's prelink pipeline at every `-O` level and is called
  directly at the start of the link (`CBCLink.cpp`). `CBCRejectUnsupportedIR` consumes the same predicate; its
  messages now name function and construct and cover `half`/`bfloat`.
* Marks `"cbc-mode"="native"` + `"cbc-auto"="<reason>"`; propagates through `always_inline` callers. No
  `noinline` is added (the TTI hook of doc 31 already stops the prelink inliner and `noinline` would also
  block native-into-native inlining later). Remarks: `-Rpass=cbc-native-fallback` (not a `-Rcbc-...` group).
* Compat stubs removed (`arm_neon.h`, `immintrin.h`, `cpuid.h`, … under `llvm/tools/cbc-ld/crt/include`);
  real resource headers are used. `-fcbc-simd=native|portable` (default portable on AArch64, native on x86-64;
  portable also hides x86 SSE3+/AVX macros), `-fcbc-fallback=native|error` (`--cbc-fallback=`); under `error`
  the classifier is off, the Sema warnings return, and the reject pass reports.
* Sema `-Wcbc-unsupported` warnings fire only with `-fcbc-fallback=error`.
* Module asm and ifunc: module asm moves to the native module; an ifunc and its resolver move to the
  native module and the bytecode side sees a native function (`dlsym` returns the resolved address; error on
  Android). Globals of `long double`/fp128 type may live in the image (the layout writes raw bytes).
* `--cbc-host-builtins=` (driver finds the NDK compiler-rt on Android) so native fp128/atomic libcalls link.

Corrections to the design above, found by running it:

* **Vector parameters are fine between bytecode functions** (several torture tests pass vectors across
  non-inlined calls). U8 therefore applies only to calls to *declarations* (host ABI); a native function with a
  vector/fp80/fp128 signature still forces its callers native (doc 31 §4.1.1).
* **`main` is never marked.** The pre-optimization predicate flags constant `long double` arithmetic that
  optimization folds away; `main` stays bytecode and whatever survives is rejected after O2 by
  `CBCRejectUnsupportedIR` (also what `--cbc-fallback=error` and explicit `cbc(bytecode)` get, so the wording
  is `unsupported IR in 'f': inline assembly`, not the longer text of §8).

Torture: `990413-2` (x87 asm) and 15 `long double` files (`20040709-1/2/3`, `memcpy-2`, `memset-1/2/3`, `strcmp-1`, `strcpy-1`, `strlen-1`, `strncmp-1`, `complex-6`, `conversion`, `copysign1/2`) now pass at
`-O0..-O3` and were removed from `torture_excluded`; the rest stay excluded because `main` computes with
`long double`, calls a function with a `long double`/`_Float16` signature, or has inline asm (needs
outlining, §10 item 1), or because Clang lacks the `_FloatN` builtins.

Not done: `-fcbc-fallback-target-attr`, the unit test over
every IR function and the corpus/Headers tests of §9, per-statement outlining and the call-cost model (S5),
`__builtin_setjmp`.

## 15. Call-cost model (measured)

`cbc-stdlib-tests/native/bench_calls.c` (build with `-fcbc -O1`; on Android as a library, `-Dmain=cbc_test_main`)
prints the cost of each kind of call and the break-even of a small kernel. Results, 2026-12-02:

| | arm64 device (Android) | x86-64 (this machine's engine) |
|---|---|---|
| bytecode -> bytecode call | 41 ns | 270 ns |
| bytecode -> native call | 24 ns | 230 ns |
| native -> bytecode call (stub) | 41 ns | 130 ns |
| native -> native call | 2 ns | 0.2 ns |
| bytecode loop iteration (hash-like kernel) | ~21 ns | ~330 ns |
| the same loop native | ~1 ns | ~0.7 ns |
| kernel, one call over m elements: native wins from | m = 1 | m = 1 |

(The x86-64 engine here is about 8x slower than the device for bytecode; treat its absolute numbers as an upper
bound. The ratios matter.)

What follows:

* Crossing the boundary costs about **one bytecode call in both directions**, so a native function pays for its
  entry as soon as it does more than a few operations; there is no minimum size below which "stay bytecode" is
  the better answer.
* A native loop that calls bytecode on every iteration costs 41 ns (device) per iteration, i.e. about two
  interpreted loop iterations: that is what `-Wcbc-native-hot` reports. It is implemented in the partition
  (`lld/CBC/CBCPartition.cpp`): a native function or clone whose loop calls a bytecode function that needs a
  stub gets `warning: CBC: native function 'f' calls bytecode function 'g' inside a loop ...
  [-Wcbc-native-hot]`; `-Wno-cbc-native-hot` (driver) / `--no-cbc-warn-native-hot` (lld) silence it.
* **The AArch64 default of `-fcbc-simd` is now `native`**: with the NEON header real, SIMD helpers become native
  functions, which is 20x faster than the interpreted scalar fallback and costs one cheap transition per call.
  Verified on the device: `auto_neon.c` and the GCC torture corpus (the four new failures — fp128 varargs passed
  by a *native* renamed `main` to bytecode variadics — are in `android/torture-expected-failures.txt`).
  `-fcbc-simd=portable` remains for code that should take its scalar paths.
