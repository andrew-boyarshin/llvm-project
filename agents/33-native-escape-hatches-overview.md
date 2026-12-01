# 33 — CBC native escape hatches: overview of docs 30–32, status and remaining work

Problem: with `-fcbc`, vector intrinsics, inline assembly, assembly files and exotic types
(`long double`, `__float128`, `_Float16`) used to stop the build. Docs 30–32 design the way out in two
levels on top of a linking foundation, and **all three are implemented** (x86-64 Linux verified in full,
arm64 Android verified on a device). Docs 01–29 describe the existing CBC implementation. §5 of this
document is the list of what is still open.

## 1. The documents

| Doc | Content | Status |
|---|---|---|
| [30-native-inputs-and-asm.md](30-native-inputs-and-asm.md) | Link `.S`/`.s`, native `.o`, native archives into a CBC product; symbol-flow rules R1–R8 between bytecode and native inputs; deferred-link argv; AArch64/Android notes | implemented (§12 of the doc); optional §9 extensions open |
| [31-native-functions.md](31-native-functions.md) | **Level 1.** `[[clang::cbc(native\|bytecode\|auto)]]`, mode list, link-time partition into bytecode and host modules, calls/addresses/data/ctors across the boundary, host code generation | implemented incl. shared globals (§14 of the doc) |
| [32-auto-native-fallback.md](32-auto-native-fallback.md) | **Level 2.** One predicate, classifier at `-c` and at link, headers un-stubbed, `-fcbc-fallback`, `-fcbc-simd`, module asm and ifunc, call-cost model | implemented (§14, §15 of the doc); outline-asm and some tests open |

## 2. Decisions in one page (as built)

1. The product is already a host ELF with a deferred native link, so native code needs **no new
   artifact**: the native part is one more object in that link, placed before the native inputs (30 §5, 31 §9).
2. ELF objects/archives on a `--cbc` link line become *native inputs*, forwarded in order; symbol
   interplay is analysed with `llvm::object`, never by mixing them into the CBC `elf::Ctx` (30 §3–§4).
   CBC reaches native symbols by `dlsym`, so each needs `-u` (archive members) and default visibility.
3. Mode is a per-function property: mode list > attribute > classification > TU default (31 §2).
4. The split into bytecode and native modules happens **before** optimization at link time; the
   prelink inliner is kept out by `CBCTTIImpl::areInlineCompatible` plus `always_inline` propagation in the
   classifier (31 §3.1, 32 §3). No `noinline` is added.
5. **Shared globals are reached from native code through pointer slots**, not `__cbc_image_base + offset`
   (the original design): module N defines `__cbc_shared.<g>`, a synthesized constructor `__cbc_native_bind`
   (priority 0, first) stores the image address into it (31 §14 "N2").
6. Constructors stay in the bytecode static-init sequence; a native constructor is a declaration there and is
   called by name (`CBCSynthesizeEntry`).
7. Level 2 is "Level 1 + a classifier"; `CBCUnsupported.{h,cpp}` is the single predicate used by the
   classifier and by `CBCRejectUnsupportedIR`.
8. **`main` and `__cbc_*` are never marked native.** What they still contain after optimization is rejected
   (the pre-optimization predicate would flag arithmetic that optimization folds away).
9. **Vector parameters are fine between bytecode functions**; only calls to host-ABI declarations and native
   callees with vector/fp80/fp128 signatures force a caller native (31 §4.1.1).
10. `-fcbc-fallback=native` and `-fcbc-simd=native` are the defaults on x86-64 **and** AArch64, justified by
    the measured call costs (32 §15).
11. Delivery order was 30 → 31 (N1, N2) → 32; Level 2 needed N2 for the common "cpuid helper writes a
    flag" case.

## 3. Facts established by running it

Before implementation (2026-12-01): `clang -fcbc -c x.S` gave an ELF object that the CBC link rejected;
`<immintrin.h>` was an empty stub while `__SSE2__` was defined; inline asm in a `static inline` helper was
reported against `main` because clang's prelink inliner had merged it; `_Float16`/`__bf16` arithmetic aborted
in ISel; `PassBuilder`'s constructor calls `TargetMachine::registerPassBuilderCallbacks` for clang and lld
alike; the inline cost model decides `always_inline` before target attribute compatibility.

Learned while implementing:

* Stack-argument native→CBC calls: **work on x86-64, crash on arm64** (>8 integer arguments, bus error).
* The x86 intrinsic headers lower many intrinsics to generic vector IR (scalarized by ISel); only
  `llvm.x86.*`/`llvm.aarch64.*` ones need native code. The always_inline wrappers must propagate (32 §3).
* An ifunc, module asm, `long double` data, fp128 arithmetic, `_Float16` conversions and x87 asm all work once
  the containing function is native; `long double`/fp128 *globals* can stay in the image as raw bytes.
* A native function that GlobalOpt can evaluate is folded at `-c`; native constructors only run if they are
  still in `llvm.global_ctors` after the prelink pipeline.
* `CBCSynthesizeEntry` dropped declarations from the ctor list; native constructors needed an exception.
* Call costs (arm64 device / x86-64 here): bytecode→native 24 / 230 ns, native→bytecode 41 / 130 ns, native
  wins from one element of work (32 §15).
* GCC torture (x86-64): 6594 tests pass; 16 more execute tests run than before (x87 asm and 15 `long double`
  tests).

Still not verified: the run-time behaviour *in bytecode* of `__builtin_prefetch`,
`__builtin_readcyclecounter`, `__builtin_cpu_supports` outside an ifunc resolver (they compile and link;
nothing runs them), and anything on a second device, another NDK or another Linux distribution.

## 4. Tests and how to run them

| What | Command |
|---|---|
| x86-64: C/C++ examples + GCC torture (6594) | `cbc-stdlib-tests/run.sh` |
| native inputs, Level 1, Level 2 end to end (about 30 cases, x86-64) | `cbc-stdlib-tests/native/run.sh` |
| arm64 device: examples, native cases `nat_asm nat_obj nat_l1..nat_l5`, optional torture | `ENGINE_LIB_DIR=<dir> ANDROID_SERIAL=<id> [TORTURE=1] cbc-stdlib-tests/run-android.sh` |
| lit | `build-release/bin/llvm-lit clang/test/{Driver/cbc-*.c,Driver/cbc-android.cpp,Sema/cbc-attr*.c,CodeGen/cbc-*.c} lld/test/ELF/cbc-*` |
| call-cost benchmark | `cbc-stdlib-tests/native/bench_calls.c` (see 32 §15) |

Sources of the native cases: `cbc-stdlib-tests/native/` (`asm_add.S`, `l1_*.c`, `auto_*.c`, `bench_calls.c`).

## 5. What remains

IDs are stable names for this list. "Effort" is a rough size: S ≈ a day or less, M ≈ days, L ≈ a week or more.

| ID | Item | Doc | Effort | Priority |
|---|---|---|---|---|
| R1 | `-fcbc-outline-asm` / region outlining so `main` and entry code can use unsupported constructs | 32 §10.1, §3.1 | L | high |
| R2 | Native symbol table in the engine (no `dlsym`) | 30 §9 | M (engine change) | medium |
| R3 | arm64 native→bytecode calls with stack arguments | 30 §11, `remaining-issues.md` | M | medium |
| R4 | Hidden-symbol thunks | 30 §9 | S | excluded by decision |
| R5 | Mode consistency check across files | 31 §4.3 | S | medium |
| R6 | `"cbc-src"` so link-time `src:` sees header functions | 31 §13.2 | S | low |
| R7 | Sema reads the mode list | 31 §14 | S | low |
| R8 | `-fcbc-fallback-target-attr` | 32 §2.4 | S | low |
| R9 | Unit test, corpus test and header test for the predicate | 32 §9 | M | medium |
| R10 | `__attribute__((destructor))` never runs under `-fcbc` (pre-existing); TLS inside clones | 31 §14 | S | low |
| R11 | `-Rcbc-native-fallback` as a real remark group | 32 §7 | S | low |
| R12 | Verify the analysis closure against the final archive link | 30 §4.1 | S | low |
| R13 | Platform coverage: second device/NDK, other distribution, Mach-O | — | M | medium |
| R14 | `__builtin_setjmp` and `longjmp` across the boundary | 31 §4.2 | L | out of scope |

### R1 — outlining (`-fcbc-outline-asm` and region extraction)

*Problem.* `main`, `__cbc_*` entries and any function with C++ EH regions cannot be native. If one of them
contains inline asm, a target intrinsic, or `long double`/fp128/`_Float16` arithmetic, the link ends with
`unsupported IR in 'main': ...`. This is the reason for the torture tests still excluded in
`cbc-stdlib-tests/run.sh` (`pr121957`, `pr123625-3`, about 25 `long double` mains, the `_Float16`
`issignaling` test) and for the four Android expected failures (`stdarg-1/2`, `va-arg-5`, `cdivchkld`).

*Approach.* Two cases:

1. **One `asm` statement**: in the classifier, for a function that must stay bytecode, replace the asm
   `CallInst` by a call to a new internal function whose parameters are the call's operand types and whose body is
   the asm call (returning its result). Constraints that need the operand to be a constant (`i`, `n`, `K`…) keep the
   constant inside the outlined body; memory operands (`m`) are already pointers at IR level; tied
   operands stay tied inside the body. Not outlinable (keep function granularity): `asm goto`, flag outputs
   (`=@cc*`), x87 stack constraints (`t`, `u`), `%rsp`/frame-relative asm, asm whose correctness depends on
   code motion around it (memory clobbers relying on the surrounding code). The new function gets
   `"cbc-mode"="native"` and is `noinline`; callers keep it as a stub-free direct call (bytecode → native).
2. **Arithmetic on unsupported types** (`long double`, fp128, `half`): use `CodeExtractor`
   (`llvm/Transforms/Utils/CodeExtractor.h`) on the single-entry regions that contain such instructions,
   passing values through memory (`AggregateArgs`) so the extracted function's signature stays legal (no fp80
   by value). Outputs come back through the argument block.

*Where.* `llvm/lib/Target/CBC/CBCUnsupported.cpp` (a new `cbcOutlineUnsupported(Function&)` run from
`cbcClassifyModule` for the forbidden-name functions), `-fcbc-outline-asm` option plumbing as for `-fcbc-fallback`.
Control: default on for `main` only at first.

*Risks.* Volatile and atomic ordering around the outlined region; `setjmp` functions; variadic calls inside the
region; allocas live across the boundary (must be passed by pointer, which `CodeExtractor` does); debug info.

*Tests.* Re-enable `pr121957`, `pr123625-3` and the `long double` mains; the Android expected-failure lines
for `stdarg-1/2`, `va-arg-5`, `cdivchkld` go away; add `auto_main_asm.c` (today it asserts the error).

### R2 — native symbol table instead of `dlsym`

*Problem.* The engine resolves a CBC call to a native function by `dlsym` on the wrap library handle
(`engine_preset_in_host_library_resolver`, `cbc-engine/src/runtimesupport/impl/presets.cpp`), so every native symbol
CBC calls must be a default-visibility `.dynsym` entry: hidden native assembly symbols are an error (30 R1),
`__cbc_nat.*` and `__cbc_shared.*` names are exported, and the product's `.dynsym` grows.

*Approach.* The wrap emits a table `{name, address}` for the native symbols the link already knows
(`CBCLinkResult::nativeSymbols`, the `__cbc_nat.*` names, the shared-variable slots); the engine consults it before
`dlsym`. Needs a new numbered change in `agents/13-engine-changes.md` (E9) and a wrap entry (`__cbc_native_table`,
hidden). Removes the hidden-symbol limit, so R4 becomes unnecessary, and shrinks `.dynsym`.

*Risks.* Engine change (the engine is otherwise fixed); table must be relocatable in a DSO (use R_*_RELATIVE
pointers); interaction with `RTLD_LOCAL` opens.

*Tests.* Hidden `.hidden` asm symbol called from CBC; `-fvisibility=hidden` assembly; check `.dynsym` no longer
contains `__cbc_nat.*`.

### R3 — arm64 native→bytecode calls with stack arguments

*Problem.* On the device, a native caller of a bytecode function with more than 8 integer arguments crashes with a
bus error; 8 register arguments work (`m4_10` experiment in 30 §12). x86-64 works. It is the existing item in
`cbc-stdlib-tests/remaining-issues.md` ("Stack-arg N2C (`cpStackSize != 0`)"). It limits Level 1/2 on Android to
callbacks with ≤ 8 integer and ≤ 8 FP arguments.

*Approach.* Check the AArch64 side of `__cbc_universal_c2i` (the asm in `lld/CBC/CBCWrap.cpp`: it loads the
handle via `x9`/`x10` and branches to the adapter) and the engine's C2I adapter: the adapter must copy the caller's
stack arguments (they start at the caller's `sp` on entry) before it pushes its own frame; the stub's `adr x9`/`b`
sequence must not disturb `sp`. Find where `x8` (IR9 in the CBC mapping, `agents/04`) interacts.

*Tests.* Add the >8-argument case back to `asm_add.S` for aarch64 and to `run-android.sh`.

### R4 — hidden-symbol thunks

Excluded by decision. Design in 30 §9: synthesize a default-visibility `__cbc_native.<sym>` function in the wrap
module that tail-jumps to `<sym>`, and rename the CBC declaration. Data symbols cannot use it. Superseded by R2.

### R5 — mode consistency check across files (31 §4.3)

*Problem.* `[[clang::cbc(native)]] void f();` in one file and a bytecode definition in another is accepted; the call
sites then assume the wrong ABI-free mode (it works, but contradicts the promise the annotation makes).
*State.* `!cbc.mode.decls` is emitted per module (`CodeGenModule::Release`) and merged by the IR linker, but nothing
reads it. *Approach.* In `CBCPartition.cpp`, before seeding, walk the merged `cbc.mode.decls` and compare each
`(name, mode)` with the definition's `"cbc-mode"`: error `'f' is declared native in a.c but defined as bytecode`;
an undefined name declared bytecode is an error too. *Test.* A two-file case in `native/run.sh` and an lld lit test.

### R6 — `"cbc-src"` (31 §13.2)

At link time `src:` entries only match the module's source file, not the header a function came from.
Emit `"cbc-src"="<path of the definition>"` per function when `-fcbc-mode-list` is given at compile time, and use it in
`applyModeList`. Cost: one string attribute per function. Test: a `src:*.h` entry that natives a header function.

### R7 — Sema reads the mode list

The list is loaded in `CodeGenModule`; Sema does not see it, so a function made native only by the list still gets
`-Wcbc-unsupported` under `-fcbc-fallback=error` (and the "native" suppression of Sema warnings does not apply).
*Approach.* Load the list once per `CompilerInstance` (a shared holder in `ASTContext` or `CodeGenOptions`) and ask it
in `Sema::shouldDiagnoseCBCUnsupported`. Low value; only matters for `error` mode.

### R8 — `-fcbc-fallback-target-attr` (32 §2.4)

Off by default: functions with `target("...")`/`target_clones`/`target_version` stay bytecode unless they contain a
real construct. The flag makes them native (their purpose is speed). *Approach.* In `CodeGenModule`, when the flag is
set, add `"cbc-target-attr"` for functions whose declaration has a `TargetAttr`/`TargetClonesAttr`/
`TargetVersionAttr`; the classifier marks them native. `target_clones` already produces an ifunc and goes native.

### R9 — predicate tests (32 §9)

* `llvm/unittests/Target/CBC/UnsupportedTest.cpp`: hand-written IR per kind (asm, `llvm.x86.*`, `llvm.aarch64.*`,
  fp80, fp128, half, bfloat, vector signature of a declaration).
* Corpus test: for every intrinsic in `clang/test/CodeGen/X86/*-builtins.c` and
  `clang/test/CodeGen/AArch64/neon-intrinsics.c`, compile with `-fcbc -O0`, classify, run CBC code generation on the
  functions that stayed bytecode; any ISel failure is a missing predicate clause. This is the check for "predicate
  says OK ⇒ ISel succeeds" and the only systematic one.
* `clang/test/Headers/cbc-intrin.c`: `#include` every x86 intrinsic header under `-fcbc`, and `<arm_neon.h>` for the
  Android flavour.

### R10 — destructors and TLS in clones

* `__attribute__((destructor))` **never runs under `-fcbc`, neither for bytecode nor for native functions**
  (checked 2026-12-02: a C `destructor` function prints nothing at exit, while the same program built with
  `-fno-cbc` prints it). `CBCSynthesizeEntry::eraseCtorDtorLists` deletes `llvm.global_dtors`; C++ static
  destructors are unaffected because clang registers them with `__cxa_atexit`. This is a pre-existing gap, not caused
  by the native work. *Approach:* in `__cbc_lib_start`, register each entry of `llvm.global_dtors` (sorted by priority,
  reverse order) with `atexit`; for native entries the registered function is the declaration, called by name.
  *Test:* a native and a bytecode destructor both print at exit.
* `cloneable()` rejects any callee that uses a thread-local, even one used only by native code. Allow it when the
  variable is native-owned (then native TLS is correct).

### R11 — `-Rcbc-native-fallback`

The automatic remarks of the classifier use `OptimizationRemark("cbc-native-fallback")`, enabled with
`-Rpass=cbc-native-fallback`. Add a driver alias `-Rcbc-native-fallback` → `-Rpass=cbc-native-fallback` (and a
`DiagGroup` entry for `-Wno-` style listing).

### R12 — closure verification

`analyzeNativeInputs` decides which archive members the final link extracts. A mismatch shows up only at run time
(`dlopen` cannot find a symbol, or a CBC data reference). *Approach.* A `--cbc-verify-native-closure` debug option that
links with `-Map` and compares the extracted members with the analysis; test with an archive whose members reference each
other out of order (30 §8).

### R13 — platform coverage

Everything was verified on x86-64 Linux (glibc, this machine's engine) and one arm64 device (`3QK0225126007164`,
the newest installed NDK). Not covered: other devices and NDK versions (BTI/PAC differences: the BTI warning for native inputs is
untested on a BTI-enforcing device), musl, 32-bit ARM (the second device was unusable), and Mach-O (the shared CBC link
code in `lld/CBC` is OS-independent but the native-input classification is ELF-only).

### R14 — setjmp/longjmp across the boundary (out of scope)

`longjmp` is an engine mechanism for CBC code (`agents/08`); a `longjmp` from native code into bytecode, or the reverse,
is undefined. `__builtin_setjmp` is still rejected by the backend (torture excludes `built-in-setjmp`, `pr84521`).
Not planned.

## 6. Reading order for a newcomer

`33` (this file) → `32` §14–§15 and §3 (how the classifier works) → `31` §14 and §5–§6 (partition, names, data) → `30`
§4 (symbol rules) → the test sources in `cbc-stdlib-tests/native/`.
