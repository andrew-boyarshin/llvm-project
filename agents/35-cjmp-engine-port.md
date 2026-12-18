# 35 — The CJMP-Engine as one CBC image

The CJMP-Engine ("keels", the ArkUI/Rosen/Skia UI engine of the CJMP SDK) is the largest program that has been built with this toolchain: 5 303 translation units of C, C++ and assembly for Android arm64, about 100 000 methods, compiled with `clang -fcbc`, linked into **one CBC image** with `ld.lld --cbc`, and run by the CBC interpreter inside the CJMP test app in place of the native `libkeels_android.so`. With the image the test app shows the same screen as with the native engine (blue "Hello Keels" button on white, the Cangjie click handler runs, JNI round trip works, no crash).

This document is the catalogue of what that build needs and changed: the toolchain fixes the port forced (§3, T1–T16), the toolchain issues that are still open (§4, X1–X20), the changes to the CJMP-Engine tree, the `cbc-engine` interpreter and the SDK (§5), what is verified and how to reproduce it (§6), and the open items (§7). It does not hold the build procedure (`38-building-cjmp-engine-with-cbc.md`: stages, prerequisites, scripts, troubleshooting table), the size analysis (`39-cjmp-engine-size.md`: the bytes, the parity plan, run-time measurements) or the designs of the subsystems that the fixes belong to; each fix names the document that does.

Related: `38-building-cjmp-engine-with-cbc.md` (procedure), `39-cjmp-engine-size.md` (size, start-up, CPU), `24-lld-integration.md` (CBC link: version scripts, GC, linker options), `31-native-functions.md` (partition, aliases, native/bytecode symbol invariant), `30-native-inputs-and-asm.md` and `30 §5.1` (native inputs, native symbol table), `08-exceptions-and-sjlj.md` (setjmp), `13-engine-changes.md` (accepted engine changes E1–E9: a different numbering from the E-numbers here).

Numbering: T = toolchain fix (done), X = toolchain issue, E = change to an engine (E1–E13 CJMP-Engine tree and port scripts, E14–E16 `cbc-engine`), S = SDK and test-app integration. The E-numbers are this document's own.

## 1. Method and tools

Inputs: the compilation database of the engine's own GN build (`ninja -t compdb` in `CJMP-Engine/out/keels`, 6 802 entries, 5 303 of which compile or assemble an Android arm64 file) and the list of objects that go into `libkeels_android.so` (`linkset.json`: 5 004 objects after expanding the static libraries). Both come from one native build of the engine (`cbc-stdlib-tests/cjmp-engine/native-build/build_android_arm64.sh`, NDK r28, API 26); nothing in GN is changed for CBC.

Drivers, all in `cbc-stdlib-tests/cjmp-engine/` (`build-keels-cbc.sh` runs them in stages, `38 §3`):

| File | Job |
|---|---|
| `compile.py` | Rewrites every compile command of the database for `clang -fcbc --target=aarch64-linux-android26 --sysroot=<NDK sysroot>` with this repository's install (drops `-MMD/-MF`, LTO, profile and coverage flags, `-femulated-tls`, the NDK `c++/v1` include path, `-mllvm`, `-DSKVM_JIT_WHEN_POSSIBLE`; adds `-fcbc -fvisibility=default -w -Rpass=cbc-native-fallback` and, for C++, the pre-includes of E5), runs them with N jobs, writes `res.json` (return code, first errors, functions that fell back to native code). `.S` files are assembled as native objects (E7). |
| `link.sh` | Links the objects (+ `dead_stubs.o`, `native_data.o`) with `clang++ -fcbc -shared -fPIC`; takes the version script, `--gc-sections`, the mode list as arguments. |
| `make_linkset.py`, `linkset.json` | The link set (indexes into the compilation database); `linkset.json` is the validated list. |
| `dead_stubs.c`, `native_data.c` | The two helper objects (E8, E9). |
| `variadic-exports.modelist` | `-fcbc-mode-list` for the link: the five exported variadic functions are native (X19). |
| `patches/` | E1–E3 as `git apply` patches with a README. |
| `micro/`, `size_*.py`, `insts_*.py` | size and instruction analysis (doc 39). |

Debugging aids that were needed repeatedly:

* Compile time: `-Rpass=cbc-native-fallback` lists the functions that became native and why. Link time: `-Wl,--cbc-print-partition`, `-Wl,--cbc-print-exports`, `-Wl,--print-gc-sections=<file>`, and `-Wl,--cbc-save-native=<prefix>` (T15).
* Isolating a failing function from one object: `opt -passes='default<O2>' obj.o -o x.bc; llvm-extract -func=<f> x.bc -o f.bc; llc -march=cbc f.bc` runs CBC IR lowering and instruction selection on it; `llvm-reduce --test=<script grepping the message>` shrinks it. T3, T4 and T7 were found this way. Caution: bare `llc -march=cbc` runs only the passes of `CBCPassConfig::addIRPasses` (`llvm/lib/Target/CBC/CBCTargetMachine.cpp`), not the link pipeline; `llvm.copysign` and `llvm.minimum/maximum/minimumnum/maximumnum` stop with "CBC operand lowering is not implemented yet" under `llc` (re-verified) although they compile through `clang -fcbc` (not re-verified). Reduced `.ll` tests have to be driven through the same pipeline as the link or end to end with `clang -fcbc`.
* On the phone: `kill -6 <pid>` on a spinning or hung process gives a backtrace in `logcat -b crash` (the process's own `debuggerd` handler, no root); `llvm-symbolizer --obj=libcbcengine.so <pc>` names the interpreter frame. The sampling profiler E16 is the only way to see interpreted stacks. The troubleshooting table for the start of the app is `38 §7`.

---

## 2. Overview: what the engine needs from the toolchain

A program of this size and age exercises every corner of the toolchain at once. The requirements fall into five groups; §3 has the entries, §4 the open issues.

| Group | Entries | Subsystem document (original numbering) |
|---|---|---|
| Data image and static initialization | T1, T2, T5 (`CBCLowerGlobals`) | `07 §3`, `19` |
| Code generation | T6 (math libcalls), T7 and T14 (call and argument registers), T16 (FP narrowing stores), T3/T4 (`setjmp`) | `06 §4`–`§5`, `16`, `08 §8` |
| Native/bytecode partition and stubs | T9, T10, T12, T8 | `31`, `25 §8`, `30`, `34` |
| Link-time export control | T11 (version script), T12, GC (X1), ignored options | `24 §6`, `24 §7`, `37` |
| Image format and tooling | T13 (hash buckets), T15 (`--cbc-save-native`) | `03 §9`, `24` |

What the port does *not* need from the toolchain, because the engine side avoids it: `__start_/__stop_` section registration, RTTI in native classes, `long double` in bytecode (E1), C++ EH in functions that must be native (X3), exported CBC-defined variadic functions (X19, mode list).

---

## 3. What the engine build needs from the toolchain: the fixes T1–T16

Every entry: the problem (as it shows), the rule or fix as it exists now, where it lives, the test that guards it, and the document that holds the design of the surrounding subsystem. Paths are repository-relative. Entry `T<n>` is §3.<n>. "Seen to fail before" means the test was observed to fail without the fix; for the others the failing case was the engine itself (found with `llvm-reduce`, `--cbc-save-native`), so the shipped test is a regression test of the shape only. Appendix A has small reproductions (verified on x86-64 and on an arm64 device) for the entries where the shipped test does not reach the changed code.

### 3.1 T1 — `__attribute__((used))` variables

* Problem: `LLVM ERROR: CBC global is used outside a function` in `CBCLowerGlobals`. `@llvm.used` / `@llvm.compiler.used` are users of every `used` variable, and the pass rewrites each user of a placed global into image-relative address arithmetic, which a constant list is not. The engine has 3 185 such variables.
* Rule: `removeFromUsedLists` for all global variables before the items are collected (`llvm/lib/Target/CBC/CBCLowerGlobals.cpp`); the data image keeps every placed global anyway. The error now names the global and prints the offending user. The lists carry information that dead-code elimination needs (they are GC roots); the link uses them in `lld/CBC/CBCGC.cpp` before `CBCLowerGlobals` drops them (`24 §7`).
* `used` + `section("name")` loses its section: a CBC image has no sections. A use of `__start_<x>` / `__stop_<x>` is diagnosed by `-Wcbc-section-ignored` (`lld/CBC/CBCLink.cpp`, `lld/test/ELF/cbc-section-ignored.ll`); the loss of the section itself is not reported. The engine has no `__start_/__stop_` users.
* Test: `cbc-stdlib-tests/c/used-global.c` (seen to fail before).

### 3.2 T2 — constructor-list entries with associated data

* Problem: the same message, user printed as `{ i32 65535, ptr @__cxx_global_var_init.87, ptr @_ZN5Keels3Ace9SingletonI...E9instance_E }`. The static data member of a class template registers its initializer with the *variable* as third field of the `@llvm.global_ctors` entry.
* Rule: `CBCLowerGlobals.cpp` sets the third field to null in both lists. By then the link has decided what stays (the GC honours the tie, `24 §7`), and the sorted list is consumed by `CBCSynthesizeEntry`, which looks only at priority and function (`10 §5.1`, `07 §4`).
* Duplicates are not a problem: two TUs that instantiate `Holder<int>::inst_` run its constructor once, because the IR link merges the definitions (probe in A.1; native and CBC agree).
* Test: `cbc-stdlib-tests/cxx/ctor-assoc-data.cpp` (one TU; not seen to fail before, and it cannot detect double execution: the two-TU test of A.1 is not in the suite, §7).

### 3.3 T3 — `setjmp` after a call: the landing pad uses a value that does not dominate it

* Problem: `CBC setjmp lowering produced invalid IR: Instruction does not dominate all uses!` for a function that makes a call and then `setjmp(this->buf)`. Every call in a function with `setjmp` becomes an `invoke` with an unwind edge to one landing pad; the pad reloads the saved shadow stack through the `jmp_buf` pointer, and the GEP that computes it was defined after the first call.
* Rule (`llvm/lib/Target/CBC/CBCLowerSjLj.cpp`): the buffer pointer is stored into an entry-block stack slot (`sjlj.buf`) right before `__cbc_setjmp`, and the pad reloads it (`sjlj.buf.reload`). The pad takes the setjmp path only after a longjmp, which is after the store. Design of the transformation: `08 §8.3`.
* Test: `cbc-stdlib-tests/c/setjmp-after-call.c` (not seen to fail before; the engine's `JpegDecoder::DoSwDecode` was the reproduction). A.2 covers more shapes and matches native at x86-64 `-O0..-O3` and arm64 `-O1/-O2`.

### 3.4 T4 — `setjmp`: any value defined before the setjmp may stop dominating its uses

* Problem: the same message for a function whose `GEP this, 48` is defined before the `setjmp` and used after it. With an unwind edge from every call (also those before the `setjmp`) to the pad and from the pad to the `setjmp` continuation, SSA dominance is lost for everything defined between the entry and the `setjmp`.
* Rule (`CBCLowerSjLj.cpp`, after the rewrite): compute the dominator tree, `DemoteRegToStack` / `DemotePHIToStack` every instruction with a use it does not dominate, repeat until none is left (at most 16 rounds), then verify. This is what LLVM's SjLj EH preparation does for values live across an invoke. Cost: extra loads and stores, only in functions that contain `setjmp`.
* Semantics: only SSA values that lose dominance are demoted, and a demoted slot holds the value of *that SSA definition*; a variable the source updates in a loop is a PHI whose slot is written on the PHI's edges. A non-volatile local that is modified between `setjmp` and `longjmp` may therefore differ from a native `-O0` build (an update just before the `longjmp` can be lost). C leaves such a variable indeterminate unless it is `volatile`, and native `-O1` shows the same difference.
* Test: none that reaches it. `setjmp-after-call.c` covers T3 only; the shape that needs a value computed between the call and the `setjmp` and used afterwards is A.2 (§7).

### 3.5 T5 — native data address as a PHI operand

* Problem: `CBC setjmp lowering produced invalid IR: PHINode should have one entry for each predecessor` (misleading: the module was already invalid before the pass). `CBCLowerGlobals` replaces the address of a native-owned string or variable by a call of a `__cbc_dlsym__<name>` helper inserted *before the user*; for a PHI user that is before the PHI.
* Rule (`CBCLowerGlobals.cpp`, native-address loop): for a PHI user the call is created at the end of the incoming block of each matching operand.
* Test: `setjmp-after-call.c` returns string constants through a PHI, but those are CBC-owned and go through the older placed-global loop, not through the changed code. A native-owned address through a PHI (`&optind`, `&stdout`) is A.3 (§7).

### 3.6 T6 — transcendental math functions have no libcall rule

* Problem: `LLVM ERROR: CBC cannot select: f64 = fsin`; `pow(x, 2.5)` alone is enough (clang emits `llvm.pow` also without `-ffast-math`).
* Rule (`llvm/lib/Target/CBC/CBCISelLowering.cpp`): `LibCall` for `FSIN FCOS FTAN FASIN FACOS FATAN FATAN2 FSINH FCOSH FTANH FPOW FPOWI FEXP FEXP2 FEXP10 FLOG FLOG2 FLOG10 FLDEXP FCBRT` on f32 and f64. `FPOWI` needs `__powidf2` (compiler-rt), `FLDEXP` needs `ldexp`; both give correct results on x86-64 and on an arm64 device (94 IR probes of unary and binary math intrinsics, `powi`, `ldexp`, `frexp`, `sincos`, `modf`, `lround`, `lrint`, `frem`, three constrained intrinsics: all select; the only failures are the five `llc`-only ones of §1). Whether bionic at API 26 has `exp10` is not checked. See `06 §4.9`, `16`.
* Test: `cbc-stdlib-tests/c/fp-libcalls.c` (seen to fail before). It does not call `powi`, `ldexp`, `scalbn` or `exp10`.

### 3.7 T7 — incoming stack arguments read through a physical register

* Problem: `Found 11 machine code errors` in LiveIntervals, "Using an undefined physical register $ir10", for a function with 14 parameters (several on the stack). `LowerFormalArguments` loaded stack parameters with `LDRAW64 $ir10, off`, using the caller's stack-argument register (`TailReg`) directly. The register is live-in of the entry block only; when instruction selection splits the entry block (select diamonds), later blocks read an undefined register.
* Rule (`CBCISelLowering.cpp`, `LowerFormalArguments`): the register is copied once into a virtual register (`CopyFromReg` of a live-in) and every memory parameter, byval or not, uses that value. No other physical-register read of this kind remains in `CBCISelLowering.cpp` / `CBCISelDAGToDAG.cpp` (reviewed). See `06 §6.2`.
* The same machine-verifier message has three causes in this backend: `LowerCall` register arguments (T14), this one, and the T3-style IR problem above it. The eight "`$irz` is not a GPR" lines in such a dump are verifier noise.
* Test: none of its own (found by `ff_gmc_c`; `abi.c`, `byval.c` and the torture corpus pass). A.4 (14 integer arguments, a double, a 48-byte byval, a select in the callee) is the reduced case (§7).

### 3.8 T8 — native symbols with `STV_PROTECTED` visibility

* Problem: `CBC: native symbol 'OPENSSL_armcap_P' (native_data.o) is referenced from CBC code but is hidden`: only `STV_DEFAULT` was accepted for native definitions that CBC code reaches.
* State now: CBC code reaches native symbols through the host's native symbol table, not by `dlsym` of a name (`30 §5`), so `lld/CBC/CBCNative.cpp` accepts any visibility (comment at the check); `.protected` remains accepted. `protected` is still what native *assembly* needs for data it addresses with `adrp` / `ldr :lo12:` in a shared object (a default-visibility symbol is preemptible, which makes those relocations illegal), so `native_data.c` declares its data `protected` (E9) and `compile.py` still rewrites `.hidden` to `.protected` in the OpenSSL assembly (E7). Whether either is still necessary now that hidden is accepted is not re-checked (§7).
* Test: `native/run.sh` `hidden-called-from-native*` (hidden functions called from native code); protected data in a native object is covered only indirectly by the engine link (A.5).

### 3.9 T9 — vtables cloned into the native part: bytecode functions in their slots get no stub

* Problem: `ld.lld: error: undefined hidden symbol: std::__function::__base<...>::~__base()` in the final native link. `stubTargets()` collected the bytecode functions that native code calls or whose address native code takes from native functions, clones and native-owned data, but not from *cloned constants* (private/linkonce constants such as vtables are cloned into the native part). `addressTakenFromN` had the same gap. Found with `--cbc-save-native`.
* Rule (`lld/CBC/CBCPartition.cpp`): both functions also scan `CloneConst`. Only direct `Function` operands are seen; aliases are handled by T10. Design of the partition: `31 §5.1`, `31 §5.6`, `31 §5.8`.
* Test: `cbc-stdlib-tests/native/l1_vtable.cpp` (not seen to fail before; the test is still built `-fno-exceptions -fno-rtti` although RTTI with a native class now works, X6).

### 3.10 T10 — constructor/destructor aliases referenced from native code

* Problem: the image linked but `dlopen` failed: `cannot locate symbol "_ZN6SkPathC1Ev"`. C1/D1 are aliases of C2/D2; stubs and the partition work on functions, so a native reference to the alias name had no stub and became an undefined dynamic symbol (the shared-object link does not use `-z defs`). Separately, a `[[clang::cbc(native)]]` constructor crashed `ld.lld` (assertion in SROA on `__cbc_nat._ZN1SC2Ei`): the partitioner `deleteBody()`d the aliasee in C and left the alias pointing at a declaration, which is invalid IR that nothing verified.
* Rules as implemented (`CBCPartition.cpp`, `partitionComposite`), designed in `31 §5.7`:
  1. Every use of a function alias is replaced by its aliasee unless the aliasee is interposable; the alias stays as the exported name.
  2. An alias of a native function moves into N (`Keep`) next to its aliasee, is erased from C, and its remaining uses are redirected to the aliasee before the bodies are stripped. An alias with an offset aliasee, or an alias of native data, is a link error naming the alias.
  3. `verifyModule` runs on C and on N after partitioning; a failure is `error: CBC: internal error after partitioning`.
  4. Invariant: native code never names a bytecode symbol without a stub. A *referenced* declaration in N that C defines and that has no stub is a link error naming the user (unreferenced declarations are ignored, `CloneModule` declares every function of C in N).
  Not implemented: the second half of the invariant check, "undefined C++ symbols of the native part" (X9).
* Tests: `native/l1_alias.cpp`, `native/l1_alias_native.cpp` (-O0/-O1/-O2; native constructor, virtual destructor with `delete` through a base, called from bytecode and vice versa), `native/l1_alias_exported.cpp` (`dlsym` finds the exported alias `_ZN1SC1Ei`), all in `native/run.sh`; lit `lld/test/ELF/cbc-native-alias.ll` (the saved native part holds the alias next to `__cbc_nat._ZN1SC2Ei`). `l1_alias.cpp` was not seen to fail before at -O1/-O2.
* Full design and the remaining alias shapes (ifunc, alias to variable, alias of alias with interposable linkage): `31 §5.7`.

### 3.11 T11 — `--version-script`

* Problem: the first image exported 96 411 symbols (33 407 of them `std::__1::...`); on the phone `dlopen` crashed inside the system's `libhidlbase.so` at `__cbc_universal_c2i`, because that library, loaded as a dependency, looked up its libc++ functions in our image first. The native build avoids it with `libkeels_android.map` (`local: *`). The first CBC fix reimplemented lld's matching for one script shape only and over-exported silently for named nodes, `local:` patterns, and wildcard-vs-exact precedence.
* State now: lld's own matcher decides (`lld/ELF/VersionScriptMatcher.{h,cpp}`, `classify()`, shared with `SymbolTable::scanVersionScript`); the CBC link hides every default-visibility definition that classifies as local (`__cbc*` and `llvm.*` names are never hidden); the script is passed on to the deferred native link, so named nodes produce `.gnu.version_d`. Ignored options are reported. The full design is `24 §6`; the options table is `24 §5.5`.
* Tests: `cbc-stdlib-tests/native/vs_diff.sh` (native versus CBC link under ten scripts, exported sets must agree), `native/vs_lib.c` + `vs_lib.map`, `native/run.sh` `vs4-*`; lit `lld/test/ELF/cbc-version-script.ll`, `cbc-options.ll`.

### 3.12 T12 — the wrap exports every address-taken function by name

* Problem: with the version script `.dynsym` still had 81 444 entries (virtual functions, callbacks: all "address taken"). A stub was hidden only if `!(defaultVis || addressTaken)`.
* Rule (`lld/CBC/CBCWrap.cpp`, stub emission): hidden if `!defaultVis` (or always-hidden export). An address-taken function needs a stub, not a name: its address is a table entry, and image and native code are one link. With the engine's script `.dynsym` has 2 681 entries at the time (2 310 exports in the current image, `39 §4`). Stub rules: `25 §8`.
* Risk: a behaviour change for every CBC image. A host that looked up an address-taken, non-default function by `dlsym` fails (none is known); function-pointer identity across DSOs is not tested. A hidden address-taken comparator is absent from `.dynsym` and still works through `qsort` (A.6).
* Test: none of its own (§7); the suites pass with it.

### 3.13 T13 — the image writer used one hash bucket for all methods

* Problem: `dlopen` of the engine image did not return (100 % CPU, `Decode::skipUntilEqualKey<MethodDefinition>` in `libcbcengine.so`). `hashTable()` wrote a table with one bucket and left the real name hash unused; the engine scans a bucket linearly by name, so every lookup walked all 100 000+ methods, and the 615 static constructors needed hours.
* Rule (`llvm/lib/Target/CBC/CBCFileWriter.cpp`, `hashTable`): the method table gets `max(1, N/2) | 1` buckets keyed by the engine's hash (`h = 31*h + byte`, 32 bit, `% (bucketTableSize-1)`); tables with fewer than 16 entries or without keys stay single-bucket. Layout: `u32 buckets+1`, `u32 N`, bucket start indexes, entries by bucket; it matches `cbc-engine/src/engine/decode/decoder.cpp` (`Hash<string_view>`, `FindBucketRange`, `Reader::ReadIndex`). Format: `03 §9`. `dlopen` of the engine image then took 560 ms (measured with the first loadable image; current start-up numbers `39 §12`).
* Test: every image with 16 or more methods (the whole `run.sh` suite). Nothing reads the bucket layout back; the type index, field and AOT tables are still single-bucket (X16).

### 3.14 T14 — `LowerCall` register arguments

`CBCISelLowering.cpp` `LowerCall` lowers stack arguments before register arguments (commit 1dc657b8a894; `c/call-stack-select.c`). Listed because T7 is the third cause of the same machine-verifier message (§3.7). See `06 §6.3`.

### 3.15 T15 — `--cbc-save-native=<prefix>`

`lld/ELF/Options.td`, `lld/include/lld/CBC/CBCLink.h` (`saveNative`), `lld/CBC/CBCLink.cpp`: writes `<prefix>.ll` (the native module before code generation, 140 MB for the engine) and `<prefix>.o`. Before this option the temporary native object was deleted on a failed link, which made T9 impossible to analyse. Used by `lld/test/ELF/cbc-native-alias.ll` and `cbc-version-script.ll`. A failed open of the output file is silently ignored (the `raw_fd_ostream` error code is not checked): a warning is missing.

### 3.16 T16 — `double`→`float` stores stored the raw 64-bit register

* Problem: `*out = (float)a;` (also `struct P p = {(float)v, ...}`, `float arr[i] = d`) selected `st.raw.mem.f32 fr0, ...` directly on the *f64* register. The DAG combiner turns `fp_round` + `store` into a truncating store, and a target's truncating-store action defaults to **Legal**; the instruction stores the low 32 bits of the register, the low half of the double's mantissa, which is 0 for every "round" value (1316.0 became 0.0f). `return (float)x;` was fine (`cvt.ff`); only the fused store was wrong. Anything that stores a narrowed FP value was affected: libc++'s `<chrono>` and locale code, Skia, layout code.
* Rule (`CBCISelLowering.cpp`, constructor): `setTruncStoreAction` f64→f32, f64→f16, f32→f16 and `setLoadExtAction(EXTLOAD, ...)` for the same pairs are `Expand`; the legalizer then emits `cvt.ff` + `st.raw.mem.f32` (checked with `llc -march=cbc`: `cvt.ff fr0, fr0; st.raw.mem.f32 fr0, ir1, 0`). A toolchain older than commit `482224a2fb93` compiles the engine and draws nothing; `build-keels-cbc.sh check` detects it (`38 §2`).
* Test: `cbc-stdlib-tests/c/fptrunc-store.c` (pointer store, five stores to an array, a struct of floats built from doubles, widening back).
* How it showed: every layout size was 0. `Dimension::NormalizeToPx` builds `CalcDimensionParam param = { value_, vpScale, ... }` (a struct of five floats from doubles) and calls a `std::function` with it; the callee read `param.value == 0`, the 1316 × 2560 px root constraint became 0 × 0, nothing was recorded (`DrawCmdList::Playback` returns at once for `width_ <= 0`), and the compositor showed only the window background (§6.3).

### 3.17 Review conclusions that still apply

* None of T1–T7, T9, T12, T13, T16 is a hack. T8 was a stop-gap, now absorbed by the native symbol table (`34`). T10 and T11 were real fixes for one shape of a problem and were generalised (`24 §6`, `31 §5.7`). T11 and T12 are a pair: the script decides what is exported, T12 stops exporting the rest.
* A pre-fix compiler was never available, so "would the test have failed before" is unanswered for the entries marked above.
* The review found T3, T5, T7, T9, T12 and T13 correct beyond the shipped tests (reproductions A.2–A.6, writer layout against the engine's decoder), and T4 correct but narrower than first described (§3.4).

---

## 4. Toolchain issues X1–X20

Each issue was re-checked against the code. Fixed ones are listed first with where the fix lives; the open ones follow, in order of importance for the engine.

### 4.1 Fixed since the port

| ID | Issue | Fix |
|---|---|---|
| X1 | No dead-code elimination in the CBC link: image 89.6 MB against 24.8 MB native; 17 unreferenced C++ declarations had to be defined as stubs. | `--gc-sections` works in the CBC link (`lld/CBC/CBCGC.{h,cpp}`, `lld/test/ELF/cbc-gc.ll`, `native/gc_a.cpp`); unused declarations are removed before the "native C++ symbol is not supported" check (`24 §7`). 66.4 MB at the time of the first GC link. |
| X6 | `typeinfo` in native-owned data could not point at the shared `vtable for __cxxabiv1::...class_type_info`. | Verified gone: a program with RTTI, a `[[clang::cbc(native)]]` virtual override and `typeid(*b) == typeid(D)` links and runs under `-fcbc` (`31 §5.8`, shared globals). The engine is built `-fno-rtti` anyway; no test has RTTI in native classes. |
| X10 | Version script support partial. | T11 (§3.11). |
| X11 | `-soname` accepted and ignored (no `DT_SONAME`). | Forwarded to the native link (`24 §5.5.1`). |
| X12 | `-Bsymbolic`, `--no-dependent-libraries` had no effect on the deferred link. | Forwarded or reported per option (`24 §5.2`, `24 §5.5`); `--exclude-libs`, `--dynamic-list`, `--export-dynamic-symbol` per `24 §5.5.2`–`4.4`. |
| X13 | A conditional branch in native assembly to a preemptible symbol is out of range (`R_AARCH64_CONDBR19`; lld cannot thunk `b.cond`). | Not a toolchain bug: non-preemptible (`.protected`) symbols in the assembly avoid it (E7). Applies to any assembly input. |
| X20 | An engine assertion in an Android app was invisible (`Abort message` only "SIGABRT"). | E14. |

### 4.2 Open

| ID | Issue | Evidence | Workaround / direction |
|---|---|---|---|
| X2 | **`-fcbc` changes the default visibility to hidden** (`clang/lib/Driver/ToolChains/Linux.cpp`: `-fvisibility=hidden` unless `-fvisibility=` is given; deliberate, "dynsym APIs are opt-in"). A build that relies on default visibility plus a version script (the engine: 2 955 TUs without an explicit `-fvisibility=`) loses every export. | App log `cannot locate symbol "HiLogIsLoggable" referenced by libohos.hilog.so`. | `compile.py` passes `-fvisibility=default` first, so the 2 334 units with an explicit `-fvisibility=hidden` keep it (E4). A build system that expects native semantics has to know; the driver help should say it (`09`). |
| X3 | **The classifier runs before the inliner**, so a tiny `constexpr` helper whose only fault is a `long double` parameter stays a call and every caller becomes native; if a caller needs C++ exception handling the link fails with `native functions cannot contain C++ exception handling` (`CBCPartition.cpp`). | 255 functions of the first full run are native only because of fp128; `10.0_vp` made 30 static initializers native (E1). | Engine workaround E1. Direction: outlining (`31 §12.1`, not implemented) or inline-and-fold of signature-only functions with constant arguments before classifying. |
| X4 | R1, outlining of unsupported regions out of `main` and EH functions, is not implemented. | `31 §12.1`; no `-fcbc-outline-asm` in clang or lld. | — |
| X5 | A native function with a vector or fp128 *signature* forces its callers native; a caller with C++ EH is then an error (`'entry' would have to be native because it uses 'vec(...)' but contains C++ exception handling`, `CBCPartition.cpp`). | Small repro (NEON function taking `int32x4_t` called from a function with a `std::function`); not hit by the engine, whose NEON uses are inside functions with scalar signatures. | Same family as X3/X4. |
| X7 | Native assembly cannot read CBC data: CBC globals have no ELF address (`CBC: native object '...' references CBC data '...'`, `CBCNative.cpp`). The CBC-to-native half (hidden symbols) is solved by the native symbol table (`34`). | OpenSSL's assembly reading `OPENSSL_armcap_P`. | The native-owned data object `native_data.c` (E9). |
| X8 | The native part carries a `.deplibs` entry `pthread` and Android has no `libpthread`: `unable to find library from dependent library specifier: pthread`. Origin: `#pragma comment(lib, "pthread")` in `libcxxabi/src/cxa_thread_atexit.cpp`, `cxa_exception_storage.cpp`, `fallback_malloc.cpp`. In the CBC link host runtime libraries (`c m dl pthread rt gcc_s resolv`) are exempted (`cbcIsHostRuntimeLib`, `lld/ELF/InputFiles.cpp`, `24 §3.5`), but the deferred link still saw the entry in the engine link. | The `helpers` stage still creates the empty archive (`build-keels-cbc.sh`). | Empty `libpthread.a` on `-L` (E10). Whether it is still needed with the current toolchain is not re-verified; removing the pragma for Android in libc++abi is the clean fix. |
| X9 | **Undefined C++ symbols of the native part are not diagnosed by default.** The CBC side rejects `_Z` names; a native module may reference symbols no one defines, and the shared-object link accepts them, so the failure comes at `dlopen` (T9, T10 were found this way). | `llvm-nm -D --undefined-only libkeels_cbc.so \| grep '^U _Z'` must be empty (checked in §6.1). | `--no-undefined` / `-z defs` in the CBC link reports every used declaration that no CBC code, native input, shared library of the link or host library defines (`24 §5.5.7`); it is off by default and `link.sh` does not pass it. Not implemented: the same check for the native part's own undefined names. |
| X14 | Native functions that call bytecode inside loops: seven `-Wcbc-native-hot` warnings in the engine link (ICU `DecimalQuantity::toFractionLong`, OpenSSL `drbg_ctr_generate`, Skia `compute_quad/conic/cubic_extremas`, `SecWriteText*` with `mbtowc`/`wctomb`); native inputs lack BTI (14 warnings). | Link log of the first full link (not re-counted). | A mode-list entry (`-fcbc-mode-list`) can move these to native or bytecode; not tried. |
| X15 | Run-time cost: the interpreter makes start-up about 2.2 times slower and uses 4.1 times the CPU time of the native engine; frame time, scrolling, image decode and text layout are unmeasured. | `39 §12`. | Profile with E16; mode lists for hot code (§7). |
| X16 | Hash tables other than the method table (type index, field and AOT tables) are single-bucket. | `CBCFileWriter.cpp`: `hashTable(TypeDefs)`, `hashTable(AotEntryOffs)` without keys. | Fine while they are small; revisit with more types per image (`03 §9`). |
| X17 | Several regression tests of T1–T13 were never seen to fail before their fix, and the reduced tests proposed by the review (A.1 to A.6, T6 additions) do not exist yet (§7). `llvm/test/CodeGen/CBC` has no test for the port's backend fixes. | §3. | Add them end to end (`clang -fcbc`), not with bare `llc` (§1). |
| X18 | Few lit tests for the lld changes. Covered: T10 (`cbc-native-alias.ll`), T11 (`cbc-version-script.ll`, `cbc-options.ll`), GC (`cbc-gc.ll`), `-Wcbc-section-ignored`. Only in shell tests of `native/run.sh` or without a test: T8, T9, T12, T15. The lit environment has no `-lcbcengine`, so a lit test can check only what the link prints or saves before the deferred native link (`--cbc-print-exports`, `--cbc-save-native`, diagnostics). | — | Add `lld/test/ELF/cbc-*.ll` for T9 (saved native part names the stub) and T12 (`--cbc-print-exports`). |
| X19 | **A CBC-defined variadic function cannot be called from native code.** `ExpandVariadics` (`CBCTargetMachine.cpp`, `04 §10.1`, `07 §2.3`) turns `f(fixed..., ...)` into `f(fixed..., ptr %va)` with a buffer of the variable arguments; an N2C stub passes the native caller's registers as the fixed parameters, so `%va` is garbage. Seen as a `SIGSEGV` in `__android_log_vprint` when the Cangjie libraries called the exported `HiLogPrint`. Bytecode calling a native variadic function works. | A native function calling a CBC `logprint(5 fixed, ...)` crashes at once on x86-64 and arm64. No test in the repository for it. | `variadic-exports.modelist` makes the five exported variadic functions of the engine native (`HiLogPrint`, `snprintf_s`, `sprintf_s`, `sscanf_s`, `FfiOHOSAceFrameworkViewAbstractbindSheetParamV2`). Real fix: at link time every exported or native-referenced variadic bytecode function becomes native automatically, or the callee takes a host `va_list` and native callers get a generated wrapper. |

---

## 5. Changes to the CJMP-Engine, `cbc-engine` and the SDK

Working tree `/home/user/dev/CJMP-Engine` (branch `main`, base 61f4b1389c). E1–E3 are the only source changes the CBC image needs; they are stored as patches in `cbc-stdlib-tests/cjmp-engine/patches/` (with a README) so that they are versioned with the port, and the stage `patches` of `build-keels-cbc.sh` applies them. E4–E13 are build and packaging decisions of the port (`compile.py`, `link.sh`, helper objects), not changes of the engine repository. Nothing was pushed to the engine's remote.

### 5.1 CJMP-Engine source changes

**E1 — `foundation/arkui/ace_engine/frameworks/base/geometry/dimension.h`** (+65 −13; patch 0001). `operator""_vp/_px/_fp/_pct(long double)` became raw literal operator templates (`template<char... Cs> constexpr Dimension operator""_vp()`) that parse the decimal text at compile time (`DimensionLiteral::Parse`: mantissa digits as one integer, then one division or multiplication by an exact power of ten: correctly rounded for mantissas below 2^53 and exponents within ±22; checked against the compiler's own parse for 15 literals, not exhaustively for the tree). Why: `static const OffsetT<Dimension> X = OffsetT<Dimension>(17.0_vp, 15.0_vp);` runs a dynamic initializer, the call of the `long double` operator made 30 static initializers native (X3), and a native function with exception handling cannot be linked. Behaviour change: integer literals (`10_vp`) are accepted now; digit separators and hex floats are not supported. Still needed: a 9-line probe with the original operator is reported by `-Rpass=cbc-native-fallback` as native for `__cxx_global_var_init`, the user function and the operator ("long double / fp80 / fp128 operation"). It would go away if the toolchain lowered `long double` in bytecode or solved X3. No engine unit test exercises the literals.

**E2 — `recording/cmd_list.h`, `recording/draw_cmd_list.h`** (`foundation/graphic/graphic_2d/rosen/modules/2d_graphics/include/recording/`, two lines; patch 0002). `std::optional::__get()` is private to the NDK's libc++ and does not exist in this repository's libc++; replaced by the public `.value()`. Behaviour-neutral, upstreamable as is, needed by every libc++ that lacks `__get()`.

**E3 — `build/build_plugins/config/aosp/BUILD.gn`** (patch 0003). Native build only: the NDK's clang resource directory version was hard-coded to 18 and is derived from the NDK major version now (`aosp_ndk_major_version`, r27 → 18, r28 → 19; the old constant is kept below r27). Needed to build the native engine with NDK 28; unrelated to CBC, upstreamable.

**E3a — native reference build** (not part of the CBC image; not in `patches/`). The tree also carries changes that make the like-for-like *native* reference of `39 §1` buildable with this repository's libc++/libc++abi/libunwind/compiler-rt (`39 §1.1`): gn args `aosp_runtimes_root` and `aosp_runtimes_api` (`config.gni`, `BUILD.gn`), the force-included `build/build_plugins/config/aosp/libcxx_compat.h` (libc++ 24 no longer includes `<algorithm>`, `<functional>`, `<new>`, `<mutex>`, `<atomic>`, `<cmath>`, `<locale>`, `<iterator>`, ... transitively; about 300 TUs depend on it), and `#include <vector>` / `<string>` in `system_font_jni.h` and `download_manager_jni.h`. The tree is therefore not "E1–E3 only" any more.

### 5.2 Port decisions in the scripts

* **E4 — compile flags (`compile.py`).** Target `aarch64-linux-android26`, not 23 (the engine uses `mallopt`, `pthread_getname_np`, `getifaddrs`, `getgrgid_r`, `fopen64`: nine files failed at 23; the "API floor" of `26 §7`). `-fvisibility=default` first (X2). Dropped: `-DSKVM_JIT_WHEN_POSSIBLE` (Skia's SkVM JIT writes native code at run time; not tried with CBC), `-femulated-tls` (the CBC default), LTO, `-mllvm`, profile/coverage flags, `-fcolor-diagnostics`, the NDK libc++ include path. NEON is real (no `-DSKNX_NO_SIMD`).
* **E5 — C++ pre-includes.** `-include atomic mutex string fstream iterator cstdlib algorithm vector memory functional new cmath locale` for every C++ file: the engine relies on transitive includes of the NDK's libc++. The proper fix is to add the includes to the sources (the sources are not edited; the same hack lives in `libcxx_compat.h`, E3a). `-include stdlib.h -include stdio.h` for C files is not used (it broke ffmpeg's `error.c`).
* **E6 — link set.** `linkset.json`: the objects of `libkeels_android.so` plus the 49 that an earlier attempt could not build; the native link's `-lc++_static`, libunwind and builtins are replaced by the CBC runtime of the install. Not linked: `libvpx_assembly_arm.a` and other native prebuilts (not verified whether they were among the inputs; decode paths that need them are untested).
* **E7 — OpenSSL perlasm and the ICU data blob (14 `.S` files).** Assembled as native objects (`clang -c`, unaffected by `-fcbc`) and linked as native inputs. For the 13 OpenSSL files `compile.py` first writes a copy with every `.hidden` replaced by `.protected` and assembles that copy (T8, X7, X13).
* **E8 — `dead_stubs.c`.** `abort()` definitions for 17 symbols that the native build drops with `--gc-sections` but the first CBC link demanded (`Keels::Ace::ImageAnalyzerMgr::{UpdatePressOverlay, UpdateOverlayStatus, UpdateOverlayActiveStatus, UpdateAIButtonConfig}`, `FocusNode::{HandleFocusByTabIndex, HandleKeyEvent}`, `ImageObject::{GenerateCacheKey, BuildImageObject}`, `NG::PasteButtonModelNG::{GetInstance, CreateNode}`, `Rosen::Occlusion::Region::{OrSelf, SubSelf, AndSelf, Xor, Sub, Or}`, the vtable of `Framework::AnimatorModelNG`). They are defined in sources the Android GN target does not compile; if any is ever called the process aborts. With `--gc-sections` (X1) the unused declarations are dropped, so the file is probably removable; `link.sh` still links `dead_stubs.o` (not re-verified without it).
* **E9 — `native_data.c`.** `OPENSSL_armcap_P`, `OPENSSL_arm_midr`, `OPENSSL_armv8_rsa_neonized` are defined in a plain native object with `visibility("protected")`. `compile.py` compiles `third_party/openssl/crypto/armcap.c` from a patched copy that declares them `extern`, with `-fcbc-default-mode=native` (the file probes the CPU with `getauxval` and signals). The OpenSSL C code (bytecode) reads the same variables through the native symbol table.
* **E10 — empty `libpthread.a`** on a `-L` path of the link (X8); only in the link script.
* **E11 — link command.** `clang++ -fcbc -shared -fPIC @objects -lm -ldl -llog -landroid -lEGL -lGLESv2 -lnativewindow`, plus `-Wl,--version-script=libkeels_android.map`, `-Wl,--gc-sections` and `-fcbc-mode-list=variadic-exports.modelist` (`38 §5`). The engine's own `--icf=all`, `-z relro` etc. are not passed. `libcurl_shared`, `libxml2`, `libnghttp2_shared`, `libcrypto_openssl`, `libssl_openssl`, `libshared_libz`, which the GN build also produces, are separate native libraries; whether this app needs them at run time is not checked.
* **E12 — engine-visible behaviour of the image.** The exports are exactly those of `libkeels_android.map` (`JNI_OnLoad` and the rest; 2 681 symbols at the first GC link, 96 411 before T11/T12). The image has a `DT_NEEDED` on `libcbcengine.so` (the interpreter, runtime interface v6), which the native engine does not have (S2). Static initialization of the engine (615 constructors) runs in the interpreter when `System.loadLibrary("keels_android")` loads the library.
* **E13 — untracked files in the engine tree** that belong to the native build, not to the CBC image: `build_android_arm64.sh`, `.pyshims/`, `.npmrc.build`, `build_android_arm64.log` (the official `prebuilts_download.sh` needs a mirror that is unreachable here). The compilation database comes from that build.

### 5.3 `cbc-engine` changes made for the port

Branch `cbc` of `/home/user/dev/cbc-engine`, committed (the accepted engine changes of the format and the call contract are `13`).

* **E14 — assertion messages go to logcat on Android** (`src/utils/assertion.cpp`, `log` linked into `cbc_lib` on Android in `CMakeLists.txt`). `ReportFailure` printed to stderr only, which is nowhere in an app. It also calls `__android_log_print(ANDROID_LOG_FATAL, "cbc-engine", ...)`.
* **E15 — the cjthread stack lookup finds a runtime that is not in the global scope** (`src/runtimesupport/impl/standalone.cpp`). `engine_cxx_thread` accepts CBC entered on a cjthread stack by asking the Cangjie runtime for the stack range with `dlsym(RTLD_DEFAULT, "CJ_CJThreadStackAddrGet")`. In an Android app `libcangjie-runtime.so` is loaded after the engine image and is not in the global scope, so the lookup returned null (cached by a function-local `static`): `assertion failed: cbc standalone: CBC was entered on a stack the engine does not know`. The lookup now also tries `dlopen("libcangjie-runtime.so", RTLD_NOW | RTLD_NOLOAD)` and a miss is not cached. The mixed-process test of the standalone suite links the runtime directly, which is why it never saw this. Commit `2afc0028`.
* **E16 — sampling profiler for interpreted code** (diagnostics, build option `-DCBC_PROFILER=ON`, default OFF; aarch64 only). Files: `src/interpreter/profiler.{h,cpp}`, `interpretation_loop.cpp` (`engine_log_int_start/_end` call it), `src/arch_os/aarch64_linux/trampolines.S` (the start/end hooks of `perform_2i_call`, compiled also with `-DCBC_PROFILER`), `function_handle.{h,cpp}` (`DescribeMethod`: method name on demand), `src/engine/options.cpp` (`cbc.profile.ms`, `cbc.profile.report.s`), `src/runtimesupport/impl/entrypoint.cpp` (`engine_load` reads the Android system property `debug.cbc.opt` after `CBCOPT`).
  Use: build the engine with `cmake -DCBC_PROFILER=ON .` in `output/android_aarch64` (then `build.py build ...`), put it into the app, and **before the app starts** `adb shell setprop debug.cbc.opt 'cbc.profile.ms=5 cbc.profile.report.s=20'`. Every 20 s the logcat tag `cbc-prof` gets: per thread the CPU time and its two commonest interpreted stacks, the most called interpreted functions per second, the self and inclusive top lists. A thread is "inside interpreted code" when it is in a function of the image, also while that function is blocked in a native call. Do **not** set `cbc.debug.method.names=true`: it resolves the name of every function handle when it is created and the app does not get past start-up. The entry/exit hooks cost one call per interpreted function even when the profiler is off in a `CBC_PROFILER` build.
  *Call trace (idea, not in the repository).* A call trace was built on top of the profiler to find T16 and removed again. A system property named a substring of a mangled method name; every matching interpreted call was written to the app's cache directory with the first integer and FP argument registers (read from the `Ectype`: integer registers at offset 0, `x0..x7` in `iregs[1..8]`, FP registers at offset 120), the 64 bytes behind pointer arguments (`process_vm_readv`) and, at the exit hook, the return registers and the changed pointees (out-parameters). The hooks already receive the `Ectype`, so it is about 150 lines on top of `profiler.cpp`. It found a wrong value without rebuilding the image; a `gdb`/`lldb` breakpoint with `process_vm_readv` of the same registers does the same on a device with a debugger.

### 5.4 Integration into the CJMP SDK and the test app

| ID | Change | Where |
|---|---|---|
| S1 | The SDK engine is replaced by the CBC image: `ui-engine/android/arm64-v8a/libkeels_android.so`. The pristine files are in `ui-engine/android.original`. The adapter jar is unchanged. Stage `install` of `build-keels-cbc.sh` does this. | `/home/user/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release` |
| S2 | `libcbcengine.so` (the interpreter) is placed next to it. The image links against it, and the app's packaging scan (`analyze_dependencies` in the app's `build.sh`) runs *before* the engine is copied, so it would not find the dependency by itself. | same directory |
| S3 | The test app's `build.sh` copies `libcbcengine.so` from the engine directory into `android/app/libs/arm64-v8a` after the engine (present, line ~416). A real SDK needs this in the template or in `keels`. | `/home/user/dev/dbg/cjmp_sdk_test/build.sh` |
| S4 | `keels run` needs `CJMP_SDK_HOME` in the environment (the build script exits with code 3 otherwise). The second device (a Nexus 7) cannot run any CBC test. | environment (`38 §6`) |

---

## 6. Verification, numbers and behaviour of the running image

### 6.1 What is verified, and how to reproduce it

Verified by running it:

* All 5 303 units compile; the link of the 5 004 inputs succeeds (about 5 minutes, one process); the image has no undefined `_Z` dynamic symbols (`llvm-nm -D --undefined-only libkeels_cbc.so | grep '^U _Z'` is empty) and exports exactly the symbols of the version script.
* The image loads on the phone (`dlopen`, 615 static constructors, `JNI_OnLoad`); the test app builds with it, installs, starts, shows the blue "Hello Keels" button on white, and a tap runs the Cangjie handler and the JNI round trip (`logicTest`). The screen is pixel-identical to the unmodified app before and after the tap (`39 §14`).
* The toolchain suites pass with T1–T16 in place. Current counts are in `39 §14` and `11` (x86-64 `run.sh` 6 602 of 6 602 including torture 6 532 of 6 532; `llvm-lit` over `llvm/test/CodeGen/CBC` and `lld/test/ELF`; `native/run.sh` 78 and `native/flags.sh` 30 checks; `run-android.sh` on the device).

Reproduce:

| What | How |
|---|---|
| The whole image, from the engine's GN build to the installed SDK | `cbc-stdlib-tests/cjmp-engine/build-keels-cbc.sh` (stages `check patches native compdb compile helpers engine link install`), `38 §3`; the script was validated in a clean work directory, 5 303 of 5 303 units, `38 §9`. |
| The test app on the phone | `CJMP_SDK_HOME=<sdk> keels run -d <device> --force-install` in the app directory, screenshot with `adb exec-out screencap -p`, log with `adb logcat -d` (tags `Ace`, `CJApp`, `cbc-engine`, `cbc-prof`); `38 §6`. The control is the *native* engine built from the same tree (`out/keels/.../libkeels_android.so`); the SDK's own `ui-engine/android.original/.../libkeels_android.so` is not from this tree (fewer log lines at start-up) and is not a valid control. A locked phone gives a black screenshot. |
| The toolchain regression suites | `cbc-stdlib-tests/run.sh` (x86-64), `native/run.sh`, `native/flags.sh`, `ENGINE_LIB_DIR=<dir> ANDROID_SERIAL=<id> cbc-stdlib-tests/run-android.sh`, `llvm-lit` on `lld/test/ELF/cbc-*` (`~/dev/AGENTS.md`, `11`). |
| T16 | `cbc-stdlib-tests/c/fptrunc-store.c`; `build-keels-cbc.sh check` refuses a toolchain that stores a double as a float without converting. |
| Port-time reductions of T3–T7, T12 | Appendix A. |

Not verified:

* Frame time, scrolling, image decode, text layout under the interpreter (X15); memory beyond `39 §12`.
* Cross-DSO behaviour of T12 beyond the suites; hot reload; the hosted mode (`interpreter_bridge_init` through the Cangjie runtime) together with the engine image in one process (the demo uses the stock `libcangjie-runtime.so` and exercises only `CJ_CJThreadStackAddrGet` / `CJ_CJThreadStackBaseAddrGet`, `38 §11a`).
* Whether native prebuilts and the separate shared libraries (E6, E11) are needed at run time.
* x86-64 Android and the host (Linux) flavour of the engine were not built; only arm64 Android.
* Skia's SkVM JIT (`SKVM_JIT_WHEN_POSSIBLE`, dropped in E4) under CBC.

### 6.2 Numbers of the port

Sizes, per-component breakdown, parity plan and run-time comparison are in `39` and are not repeated; at the time of the port the first loadable image was 89.6 MB against 24.8 MB native (stripped, `--gc-sections`, `--icf=all`), 66.4 MB with the first GC link, and the current stripped image is 26.3 MiB (`39 §2`).

| What | Value |
|---|---|
| Translation units | 5 303 compile/assemble commands, all succeed; 5 004 link inputs |
| Functions compiled to native code (distinct, `-Rpass=cbc-native-fallback`) | 485 in the first full run: 255 fp128/`long double`, 13 inline asm, 8 half/bfloat, the rest mostly `llvm.aarch64.neon.*` intrinsics and signature-only cases (not re-counted, not tabulated further) |
| Compile time | about 20 minutes for 5 303 files with 18–20 jobs (24 cores) |
| Link time | about 5 minutes with `--gc-sections` (2 minutes before GC) |
| Exports | 2 681 with the engine's version script (96 411 before T11/T12) |
| `dlopen` of the first loadable image on the PLR-L29 | 560 ms (615 static constructors interpreted) |
| Start-up, CPU, memory of the current image | `39 §12` (start-up 633–655 ms against 298–325 ms native) |

### 6.3 Behaviour of the running image

What the app run taught, kept so that the next one does not repeat the search.

Failure signatures met on the way to the first picture, in the order they appeared (the general table of symptoms is `38 §7`):

| Symptom | Cause |
|---|---|
| `build.sh` exits 3 | `CJMP_SDK_HOME` not set (S4) |
| `load cj library failed: cannot locate symbol "HiLogIsLoggable" referenced by libohos.hilog.so` | units compiled without `-fvisibility=default` (X2, E4) |
| `assertion failed: cbc standalone: CBC was entered on a stack the engine does not know` | E15 missing (E14 made it visible; before it was an anonymous `SIGABRT`) |
| `SIGSEGV` in `vsnprintf` called from the engine's C-ABI adapter, fault address `0x72467463656a6e69` (the ASCII text "injectFr") | the Cangjie libraries called the exported CBC variadic `HiLogPrint` natively (X19) |
| App alive (42 threads, 236 MB resident), window background gradient only, also after minutes | T16: every layout size was 0 (§3.16) |

How the grey screen was found, as a method: the full `logcat` (not `--pid` filtered: the early lines are missing there) compared with the native run showed the same message sequence up to the first frames; the profiler (E16) showed all other threads idle in blocking waits, so the first frame was not slow but empty; the call trace (§5.3) showed that the Cangjie side built the page correctly, layout ran, `FrameNode::SyncGeometryNode` got `needSyncRsNode == false` for every child, `RSCanvasNode::BeginRecording(0, 0)` was called, and `LayoutProperty::CreateChildConstraint` returned a zero `maxSize` for a root of 1316 × 2560, because `CalcDimensionPx(const CalcDimensionParam&, double&)` received a parameter struct of zeros that the caller had just built from `value_ = 1316.0`; a 20-line reproduction on the phone and `llc -march=cbc` on three lines of IR gave T16.

Things that looked suspicious and are not defects of the port:

* The ANR watchdog thread `anr` uses 15.6 % of a core in the CBC run (2 % native): the task `CheckGcSignal` (`frameworks/core/common/watch_dog.cpp`) polls `sigtimedwait` and reposts itself every `GC_CHECK_PERIOD = 1` ms, about 630 events per second, each with a `std::function` clone, a `shared_ptr` lock, two `steady_clock::now`, a mutex pair and `operator new/delete` (9 000 `operator new`/s). A design choice of the engine made expensive by the interpreter; a mode-list entry moving that path to native would remove it.
* `RSVsyncClientAndroid need RequestNextVsync at first time` (a start-up race in `rs_vsync_client_android.cpp`, present in native code too), `RSNodeMap::GetNode: node id 9 failed` (the log prints a 64-bit id with `%u`), the second `surfaceCreated` (Android recreates the surface in both runs), `AddAppRes ... device=1` against `device=0` (different moments; not checked).
* A condition-variable timed wait does not return early on the phone (`wait_for(300ms)` takes 300 ms, `wait_until(steady+200ms)` 202 ms).

Remaining differences against the native run (not investigated): start-up to first frame about 0.9 s in the first CBC run against 0.15 s native, `Davey! duration=715ms` logged by HWUI for the first frame; the current start-up numbers are `39 §12`, where about 360 ms of the difference are unexplained because the app is not debuggable on that phone (`simpleperf` needs a profileable app).

---

## 7. Open items and potential improvements

| Item | Estimate / reason |
|---|---|
| Commit-ready regression tests that the review specified and that do not exist: two-TU template static member with counting constructor, expect 1 (A.1; `cxx/ctor-assoc-dedup.cpp` needs a multi-file rule in `run.sh`); `c/setjmp-live-values.c` (A.2: compare with a `-fno-cbc` build at run time, leave out the indeterminate `t4c`); `c/native-addr-phi.c` (A.3); `c/call-stack-select2.c` (A.4); T6 additions (`__builtin_powi`, `ldexp`, `scalbn`, `exp10` in `c/fp-libcalls.c`); T8 protected data/function (A.5); T12 hidden address-taken comparator absent from `.dynsym` (A.6); T13 read-back of the bucket layout (a `cbc-objdump --verify-index` or a writer unit test); lit tests for T9 and T12 (X17, X18) | each is small; the sources of A.1–A.6 were verified passing. Drive them end to end or through the link pipeline, not bare `llc` (§1). |
| `--cbc-save-native`: warn when `<prefix>.ll` or `<prefix>.o` cannot be written (§3.15) | trivial |
| X19: automatic native choice (or a generated wrapper) for exported and native-referenced variadic bytecode functions; then `variadic-exports.modelist` and its test-less workaround go away | link-time change in `lld/CBC` (classification at link time, `32`); medium |
| X3/X4/X5: outlining (`31 §12.1`) or inline-and-fold of signature-only functions before classification; then E1 (`dimension.h` raw literals) is no longer needed | large (R1); E1 stays until then |
| X8: remove the `pthread` dependent-library entry at its source (`#pragma comment(lib, "pthread")` in libc++abi for Android) and drop the empty `libpthread.a` (E10) | small; check that the deferred link then succeeds without the stub |
| X9: diagnose undefined `_Z` symbols of the native part at link time; enable `--no-undefined` in `link.sh` for the engine | `24 §5.5.7` has the CBC side; the native-part check is open |
| E8: drop `dead_stubs.c` now that `--gc-sections` removes unused declarations | link once without it; if a live reference remains the link names it |
| E7/E9/T8: with any visibility accepted for native symbols, check whether the `.hidden`→`.protected` rewrite and `protected` in `native_data.c` are still needed (`.protected` is also the answer to X13) | one engine link |
| E5/E3a: add the missing includes to the engine sources instead of pre-including headers | engine repository; about 300 TUs |
| Engine repository: upstream E1/E2/E3 (E2, E3 as they are), keep E4–E11 in a build script that belongs to the engine repository | process |
| SDK/`keels`: copy `libcbcengine.so` in the app template (S3) instead of editing `build.sh` | SDK |
| X15 and `39 §13`: measure frame time and scrolling, use mode lists (`-fcbc-mode-list`) to move hot code (Skia rasterization, text shaping, decoders, the `CheckGcSignal` polling) to native code; decide whether the whole engine should be bytecode at all (`26 §9`) | measurement work first |
| X14: try mode-list entries for the seven `-Wcbc-native-hot` functions | one link per experiment |
| X16: real hash buckets for the type index and the field/AOT tables | small; only worth it with many more types per image |
| E16: x86-64 version of the profiler; a call trace as a permanent option (§5.3) | small to medium |
| `-Wcbc-section-ignored` does not see `used` + `section("name")` itself (`24 §7`) | cheap: warn on a non-empty section of a `used` variable |

---

## Appendix A — Reproductions

Verified passing (x86-64 unless stated). Assume `PREFIX=/home/user/dev/llvm-project-upstream/build-install-release` and `source /home/user/dev/hotfix-sdk/cangjie/envsetup.sh` (`CANGJIE_HOME`). Device runs: `-fcbc --target=aarch64-linux-android26 --sysroot=<NDK sysroot> -fvisibility=default -shared -fPIC -Dmain=cbc_test_main`, run through `cbc-stdlib-tests/android/driver.c`. Compare with a `-fno-cbc` build of the same source.

### A.1 T2 de-duplication

```cpp
// a.cpp
int counter = 0;
struct Ctor { Ctor() { ++counter; } };
template <class T> struct Holder { static Ctor inst_; };
template <class T> Ctor Holder<T>::inst_ = Ctor();
int use_a() { return &Holder<int>::inst_ != nullptr; }
// b.cpp: the same three definitions with `extern int counter;`, int use_b(), and
// int main() { use_a(); use_b(); printf("%d\n", counter); }   // native and CBC (-O0, -O1): 1
```

### A.2 `setjmp` with live values (T3, T4)

```c
struct S { char pad[300]; jmp_buf jb, jb2; int state, state2; };
static __attribute__((noinline)) void note(const char *f, ...) { (void)f; }
static __attribute__((noinline)) void bail(jmp_buf jb, int v) { longjmp(jb, v); }
static __attribute__((noinline)) int ident(int x) { return x; }
static __attribute__((noinline)) int t4a(struct S *s, int mode) {       // values defined after a call, before setjmp
  note("x"); int *p = &s->state; int *q = &s->state2; int k = ident(mode) * 3;
  if (setjmp(s->jb)) { *p += 10; return *q + k; }
  *p = 1; *q = 5; if (mode) bail(s->jb, 1); return 0;
}
static __attribute__((noinline)) int t4b(struct S *s, int mode) {       // two setjmp sites, volatile local
  volatile int v = 0; int a = ident(4); note("y %d", a);
  if (setjmp(s->jb) == 0) { v = 1;
    if (setjmp(s->jb2) == 0) { v = 2; if (mode == 2) bail(s->jb2, 7); bail(s->jb, 9); }
    return 100 + v + a; }
  return 200 + v + a;
}
static __attribute__((noinline)) const char *t5(struct S *s, int mode) { // PHI-like value across setjmp
  note("z"); const char *r = mode ? "yes" : "no";
  if (setjmp(s->jb)) return r;
  if (mode == 2) bail(s->jb, 1); return mode ? "mode1" : "mode0";
}
// main prints t4a(1), t4a(0), t4b(2/1/0), t5(2), t5(0).
// Observed, native = CBC: t4a 8 0 · t4b 106 206 206 · t5 yes mode0, at -O0..-O3 on x86-64 and -O1/-O2 on arm64.
```

A non-volatile local updated between `setjmp` and `longjmp` (`t4c`) gave 5002 under CBC and under native `-O1`, 5003 under native `-O0`: indeterminate in C, not a test candidate.

### A.3 Native-owned address through a PHI (T5)

```c
extern int optind, opterr;                       // libc-owned data
static __attribute__((noinline)) void n1(void) { putchar('a'); }
static __attribute__((noinline)) void n2(void) { putchar('b'); }
static __attribute__((noinline)) int *pick(int c) { int *p; if (c) { n1(); p = &optind; } else { n2(); p = &opterr; } return p; }
static __attribute__((noinline)) FILE **pickf(int c) { FILE **p; if (c) { n1(); p = &stdout; } else { n2(); p = &stderr; } return p; }
// plus the same pick() followed by `if (setjmp(jb)) return p;`; main checks the returned addresses. OK at -O0..-O2.
```

### A.4 Stack arguments with a select in the callee (T7)

```c
struct Big { long a[6]; };
__attribute__((noinline)) long f(long a1,long a2,long a3,long a4,long a5,long a6,long a7,long a8,long a9,long a10,
                                 long a11,long a12,long a13,long a14, int c, double d, struct Big b) {
  long r = c ? a13 + a1 : a14 + a2;  r += c > 1 ? a12 : a11;
  r += (long)(d > 1.0 ? d : -d) + (c ? b.a[5] : b.a[0]);  return r; }
// f(1..14, 1, 2.5, {1,2,3,4,5,60}) == 87 ; f(1..14, 0, -3.5, same) == 31   (-O0..-O2)
```

### A.5 Protected native symbols (T8)

```c
// nat.c, built with -fno-cbc -fPIC -c
__attribute__((visibility("protected"))) int nat_var = 5;
__attribute__((visibility("protected"))) int nat_fn(int x) { return x + nat_var; }
// main.c: extern int nat_var; extern int nat_fn(int); main sets nat_var = 10 and expects nat_fn(1) == 11.
// clang -fcbc main.c nat.o  → 11.
```

### A.6 Hidden address-taken function (T12)

```c
static int cmp_hidden(const void *a, const void *b) { return *(const int*)a - *(const int*)b; }
int cmp_hidden_vis(const void *a, const void *b)    { return *(const int*)b - *(const int*)a; }   // default build: hidden visibility
__attribute__((visibility("default"))) int api_fn(void) {
  int v[5] = {5,3,1,4,2}, w[5] = {5,3,1,4,2};
  qsort(v, 5, sizeof(int), cmp_hidden); qsort(w, 5, sizeof(int), cmp_hidden_vis);  return v[0]*10 + w[0]; }   // 15
// clang -fcbc -shared -fPIC: llvm-nm -D lists api_fn only; dlopen + dlsym("api_fn")() == 15.
```
