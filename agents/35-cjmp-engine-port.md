# 35 — The CJMP-Engine (keels) as one CBC image: toolchain fixes, open issues, engine changes

Status of this document: written on 2026-12-02 while the port was being brought up; updated 2026-12-03 (T16, section 8 "Resolution"): **the test app now shows the
same screen with the CBC engine as with the native one** (blue "Hello Keels" button on white, click handler runs, no crash). Section 7 says what has been verified
and what has not; anything not listed there as verified has not been run.

Goal: compile the complete CJMP-Engine for Android arm64 (`libkeels_android.so`, 5 004 link inputs of the GN build) with
`clang -fcbc`, link it into **one CBC image** with `ld.lld --cbc`, and run it inside the CJMP test app
(`/home/user/dev/dbg/cjmp_sdk_test`, started with `keels run`) in place of the native engine from the SDK
(`cjmp-sdk-mac-arm64-0.8.1-release/ui-engine/android/arm64-v8a/libkeels_android.so`).

An earlier attempt (2026-12-01, before docs 30–33) is described in `28-aarch64-flavour-plan.md` §9.1; it stopped at 49
objects that could not be produced and 20 undefined C++ symbols. This document is about the second attempt, which links and loads.

Contents

1. Method and tools
2. Toolchain deficiencies that were fixed (T1–T15)
3. Toolchain issues that remain (X1–X20)
4. CJMP-Engine changes (E1–E13) and CBC engine changes (E14–E16)
5. Integration into the CJMP SDK and the test app (S1–S4)
6. Numbers
7. Verified / not verified, and next steps
8. The test app run (what happened, in order)

---

## 1. Method and tools

Inputs: the compilation database of the engine's GN build (`ninja -t compdb` in `CJMP-Engine/out/keels`, 6 802 entries, 5 303 of them
compile or assemble an Android arm64 file) and the list of objects that go into `libkeels_android.so` (`linkset.json`: 4 955 objects
after expanding the 19 static libraries, plus the 49 objects the first attempt could not build). Both come from the existing native build
(`CJMP-Engine/build_android_arm64.sh`, NDK 28.2, API 26); nothing in GN was changed.

Drivers (in `cbc-stdlib-tests/cjmp-engine/`):

| File | Job |
|---|---|
| `compile.py` | Rewrites every compile command of the database for `clang -fcbc --target=aarch64-linux-android26 --sysroot=<NDK sysroot>` with the install of this repository (drops `-MMD/-MF`, LTO, profile and coverage flags, `-femulated-tls`, the NDK `c++/v1` include path, `-mllvm`; adds `-fcbc -fvisibility=default -w -Rpass=cbc-native-fallback` and, for C++, the pre-includes of E5), runs them with N jobs, writes `res.json` with the return code, the first errors and the list of functions that fell back to native code. `.S` files are assembled as native objects (E7). |
| `link.sh` | Links the objects (+ `dead_stubs.o`, `native_data.o`) with `clang++ -fcbc -shared -fPIC` and the engine's version script. |
| `dead_stubs.c`, `native_data.c` | Sources of the two small helper objects (E8, E9). |
| `linkset.json` | The link set (indexes into the compilation database). |
| `variadic-exports.modelist` | `-fcbc-mode-list` for the link: the five exported variadic functions are native (X19). |

Typical use (all paths are examples):

```
export KEELS_WORK=~/work/keels                       # contains keels_compdb.json
python3 compile.py 20                                 # 5303 TUs, about 20 minutes with 20 jobs
$NDK/.../aarch64-linux-android26-clang -fPIC -c native_data.c -o $KEELS_WORK/cbc/obj/native_data.o
$PREFIX/bin/clang --target=aarch64-linux-android26 --sysroot=$NDK/.../sysroot -fcbc -c dead_stubs.c -o $KEELS_WORK/cbc/obj/dead_stubs.o
mkdir stublibs && llvm-ar rcs stublibs/libpthread.a    # X8
CANGJIE_HOME=<any dir with runtime/lib/linux_android_aarch64_cjnative and tools/lib> \
  ./link.sh -L$PWD/stublibs -Wl,--version-script=$CJMP/foundation/arkui/ace_engine/adapter/android/build/libkeels_android.map \
  -fcbc-mode-list=variadic-exports.modelist
```

Debugging aids that were needed repeatedly and are worth keeping in mind:

* `-Rpass=cbc-native-fallback` at compile time; `-Wl,--cbc-print-partition`, `-Wl,--cbc-print-exports` at link time.
* `-Wl,--cbc-save-native=<prefix>` (new, T15): writes the native part as `<prefix>.ll` and `<prefix>.o`.
* A failing function can be isolated from a single object: `opt -passes='default<O2>' obj.o -o x.bc; llvm-extract -func=<f> x.bc -o f.bc;
  llc -march=cbc f.bc` runs the CBC IR lowering and instruction selection on it, `llvm-reduce --test=<script grepping the message>` shrinks
  it. Three of the bugs below were found this way.
* `kill -6 <pid>` on a spinning process on the phone gives a backtrace in `logcat -b crash` (no root needed for the process's own
  `debuggerd` handler); `llvm-symbolizer --obj=libcbcengine.so <pc>` names the frame.

---

## 2. Toolchain deficiencies that were fixed

Each entry: the symptom as it appeared, the cause, the change, the test. "Test" says whether the test was seen to fail before the fix.
All changes are in the working tree of this repository and uncommitted at the time of writing. Tests are in `cbc-stdlib-tests`.

### T1 — `__attribute__((used))` variables crash the link

* Symptom: `LLVM ERROR: CBC global is used outside a function` (abort in pass "CBC lower globals into one data image").
  A two-line file with one `used` static array is enough. The engine has 3 185 such variables.
* Cause: `@llvm.used` / `@llvm.compiler.used` are users of every `used` variable. `CBCLowerGlobals` rewrites each user of a placed
  global into image-relative address arithmetic; the list is a constant, not an instruction.
* Fix (`llvm/lib/Target/CBC/CBCLowerGlobals.cpp`): `removeFromUsedLists` for all global variables before the items are collected. The
  data image keeps every placed global anyway.
* Also: the error now names the global and prints the offending user (it used to print nothing but the sentence).
* Test: `c/used-global.c` — seen to fail before.

### T2 — ctor list entries with associated data

* Symptom: same message, user printed as `{ i32 65535, ptr @__cxx_global_var_init.87, ptr @_ZN5Keels3Ace9SingletonINS0_14ImageFileCacheEE9instance_E }`.
* Cause: the static data member of a class template has its initializer registered with the *variable* as third field of the
  `@llvm.global_ctors` entry (the constructor is dropped together with the variable by the linker).
* Fix (`CBCLowerGlobals.cpp`): the third field is set to null in both lists. The link has already decided what stays, and the sorted
  list is consumed later by `CBCSynthesizeEntry`, which only looks at priority and function.
* Test: `cxx/ctor-assoc-data.cpp` — passes; **it was not verified that it fails without the fix** (the first IR dump of the small file did
  not show the three-field form; the failing case was the engine itself).

### T3 — `setjmp` after a call: the landing pad uses a value that does not dominate it

* Symptom: `CBC setjmp lowering produced invalid IR: Instruction does not dominate all uses!` for `JpegDecoder::DoSwDecode`, which
  first constructs an `ImageTrace` (a call) and then calls `setjmp(jerr_.setjmp_buffer)`.
* Cause (`CBCLowerSjLj.cpp`): every call in a function with `setjmp` becomes an `invoke` with unwind edge to one landing pad; the pad
  reloads the saved shadow stack through the `jmp_buf` pointer (`GEP this, 1080`). That GEP was defined after the first call, so it did not
  dominate the pad.
* Fix: the buffer pointer is stored into an entry-block stack slot (`sjlj.buf`) right before `__cbc_setjmp`, and the pad reloads it. The pad
  only takes the setjmp path after a longjmp, which is after the store.
* Test: `c/setjmp-after-call.c` — **not verified to fail before**. The failure was found and reduced (`llvm-reduce`) from the engine's
  `JpegDecoder::DoSwDecode`; the reduced IR (one call, then `setjmp(this+1080)`) is the better regression test and should be added (X17).

### T4 — `setjmp`: any value defined before the setjmp may stop dominating its uses

* Symptom: the same message for `png_decoder.cpp` (`%pngStructPtr_ = GEP this, 48` defined before the setjmp, used after it).
* Cause: with an unwind edge from every call (also those before the setjmp) to the pad and from the pad to the setjmp continuation, SSA
  dominance is lost for everything defined between the entry and the setjmp.
* Fix (`CBCLowerSjLj.cpp`): after the rewrite, compute the dominator tree, `DemoteRegToStack` / `DemotePHIToStack` every instruction with a
  use it does not dominate, repeat until none is left (at most 16 rounds), then verify. This is what LLVM's own SjLj EH preparation does for
  values live across an invoke. Cost: extra loads and stores, only in functions that contain setjmp.
* Semantics: after a longjmp the variables hold what the last store wrote (C only guarantees that for `volatile`).
* Test: `c/setjmp-after-call.c` (same caveat as T3).

### T5 — native data address as a PHI operand

* Symptom: `CBC setjmp lowering produced invalid IR: PHINode should have one entry for each predecessor` for `JpegDecoder::StartDecompress`
  (a misleading message: the module was already invalid before the pass ran).
* Cause: `CBCLowerGlobals` replaces the address of a native-owned string/variable by a call of a `__cbc_dlsym__<name>` helper inserted
  *before the user*. For a PHI user that is before the PHI, which is not allowed.
* Fix (`CBCLowerGlobals.cpp`, native-address loop): for a PHI the call is created at the end of the incoming block of each matching operand.
* Test: `c/setjmp-after-call.c` returns string constants through a PHI — **not verified to fail before**.

### T6 — transcendental math functions have no libcall rule

* Symptom: `LLVM ERROR: CBC cannot select: t14: f64 = fsin t13` (`quaternion.cpp`). `pow(x, 2.5)` alone is enough; clang emits `llvm.pow`
  also without `-ffast-math`.
* Fix (`CBCISelLowering.cpp`): `LibCall` for `FSIN FCOS FTAN FASIN FACOS FATAN FATAN2 FSINH FCOSH FTANH FPOW FPOWI FEXP FEXP2 FEXP10 FLOG
  FLOG2 FLOG10 FLDEXP FCBRT` on f32 and f64.
* Test: `c/fp-libcalls.c` — seen to fail before (the small file reproduced it).
* Untested: `FPOWI` and `FLDEXP` need `__powidf2` (present in compiler-rt) and `ldexp`; the test does not call them.

### T7 — incoming stack arguments read through a physical register

* Symptom: `Found 11 machine code errors` in LiveIntervals: "Using an undefined physical register $ir10" in `ff_gmc_c` (14 parameters,
  several on the stack). The eight "`$irz` is not a GPR" lines in the same dump are noise of the verifier run, not a second bug.
* Cause: `LowerFormalArguments` loaded stack parameters with `LDRAW64 $ir10, off`, using the caller's stack-argument register
  (`TailReg`) directly. The register is live-in of the entry block only; when ISel splits the entry block (select diamonds), the later
  blocks read an undefined register. Same family as the `LowerCall` bug fixed in commit 1dc657b8a894.
* Fix (`CBCISelLowering.cpp`): the register is copied once into a virtual register (`CopyFromReg` of a live-in) and every memory
  parameter, byval or not, uses that value.
* Test: none of its own; found by `ff_gmc_c`. The existing `abi.c`/`byval.c` and the torture corpus pass.

### T8 — native symbols with `STV_PROTECTED` visibility are rejected

* Symptom: `CBC: native symbol 'OPENSSL_armcap_P' (native_data.o) is referenced from CBC code but is hidden`.
* Cause (`lld/CBC/CBCNative.cpp`): only `STV_DEFAULT` was accepted for native definitions that CBC code reaches through `dlsym`.
* Fix: `STV_PROTECTED` is accepted too (it is in `.dynsym`, so `dlsym` finds it). The message mentions `.protected`.
* Why it matters: native assembly that addresses a symbol with `adrp`/`ldr :lo12:` needs a non-preemptible symbol in a shared object, and
  CBC code needs the symbol exported. Protected is the only visibility that gives both (E8, E9).
* Test: indirectly, by the engine's OpenSSL link. No lit/shell test of its own yet.

### T9 — vtables cloned into the native part: bytecode functions in their slots get no stub

* Symptom: `ld.lld: error: undefined hidden symbol: std::__function::__base<void (SkRGBA4f const&, ...)>::~__base()` and `::target`,
  `::target_type` (final native link).
* Cause (`lld/CBC/CBCPartition.cpp`): `stubTargets()` collected the bytecode functions that native code calls or whose address native
  code takes from native functions, clones and *native-owned data*, but not from *cloned constants* (private/linkonce constants such as
  vtables are cloned into the native part). A cloned vtable names bytecode functions, which then stayed undefined. `addressTakenFromN`
  had the same gap.
* Found with `--cbc-save-native`, which showed the vtable of `std::function`'s `__func` with `ptr @..__base..D2Ev` in slot 2.
* Fix: both functions also scan `CloneConst`.
* Test: `native/l1_vtable.cpp` (needs `-fno-exceptions -fno-rtti`, see X5, X6) — **not verified to fail before** (the engine case was the
  reproduction).

### T10 — constructor/destructor aliases referenced from native code

* Symptom: the image linked but `dlopen` failed on the phone: `cannot locate symbol "_ZN6SkPathC1Ev"` (also `_ZN6SkPathD1Ev`, `_ZN16SkColor4fXformerC1E...`).
* Cause: C1/D1 are aliases of C2/D2. Stubs and the partition work on functions, so a native reference to the alias name had no stub and
  became an undefined dynamic symbol (the shared-object link does not use `-z defs`).
* Fix (`CBCPartition.cpp`, start of `partitionComposite`): every use of a function alias is replaced by its aliasee (unless interposable);
  the alias stays as the exported name.
* Test: `native/l1_alias.cpp` — **not verified to fail before** at -O1/-O2 (the engine reproduced it).
* Lesson that is not fixed anywhere: undefined C++ symbols are detected by lld only for the CBC side ("native C++ symbol ... not supported");
  a native module with unresolved symbols links silently (X9).

### T11 — `--version-script` is ignored by the CBC link

* Symptom: the image exported 96 411 symbols (33 407 of them `std::__1::...`). On the phone `dlopen` crashed inside the system's own
  `libhidlbase.so` at `__cbc_universal_c2i`: that library, loaded as a dependency, looked up its libc++ functions in our image first.
  The native build avoids it with `libkeels_android.map` (`local: *`).
* Fix: `lld/ELF/Driver.cpp` forwards the global patterns and "has `local: *`" of lld's own script parser in the request
  (`lld/include/lld/CBC/CBCLink.h`); `lld/CBC/CBCLink.cpp` makes every definition with default visibility that matches no pattern hidden.
  `__cbc*` and `llvm.*` names are never hidden; patterns match the mangled name, the demangled name, and the demangled name without the
  parameter list; `extern "C++"` and wildcards are supported.
* Test: `native/vs_lib.c` + `vs_lib.map` — checks that only the listed symbol is in `.dynsym`; **not verified to fail before**.
* Limits: see X10.

### T12 — the wrap exports every address-taken function by name

* Symptom: after T11 `.dynsym` still had 81 444 entries (virtual functions, callbacks: all "address taken").
* Cause (`lld/CBC/CBCWrap.cpp`): a stub is hidden only if `!(defaultVis || addressTaken)`.
* Fix: hidden if `!defaultVis`. An address-taken function needs a stub, not a name: its address is a table entry, and the image and native code
  are one link. Result with the version script: 2 681 exports.
* Risk: it is a behaviour change for every CBC image. A host that looked up an address-taken, non-default function by `dlsym` would fail
  (none is known). The x86-64 suite (6 598), the native suite (40 cases) and the device suite with torture passed with it. Cross-DSO function
  pointer identity is not tested.

### T13 — the image writer uses one hash bucket for all methods

* Symptom: `dlopen` of the engine image did not return (100 % CPU on one thread for more than 5 minutes). Backtrace of the spinning process:
  `Decode::skipUntilEqualKey<MethodDefinition>` in `libcbcengine.so`.
* Cause (`llvm/lib/Target/CBC/CBCFileWriter.cpp`): `hashTable()` wrote a table with one bucket ("hash % 1 == 0, valid for any key") and left the
  real `nameHash` unused. The engine scans a bucket linearly by name, so every lookup walked all 100 000+ methods; the 615 static
  constructors needed hours.
* Fix: the method table gets `max(1, N/2) | 1` buckets keyed by the engine's hash (`h = 31*h + byte` in 32 bits, `% (bucketTableSize-1)`); tables
  with fewer than 16 entries or without keys stay single-bucket. Layout: `u32 buckets+1`, `u32 N`, bucket start indexes, entries by bucket.
* Result: `dlopen` of the engine image takes 560 ms on the phone.
* Test: every image with 16 or more methods (the whole `run.sh` suite, torture included). No test that checks the bucket layout directly.
* Open: other tables (type index, fields) are still single-bucket; they are small today.

### T14 — related earlier fix: `LowerCall` register arguments

`CBCISelLowering.cpp` `LowerCall` lowers stack arguments before register arguments (commit 1dc657b8a894, 2026-12-02, before this port;
`c/call-stack-select.c`). It is listed because the same machine-verifier message ("Using an undefined physical register") has three
causes in this backend, and T7 is the third.

### T15 — debugging option `--cbc-save-native=<prefix>`

`lld/ELF/Options.td`, `Config.h`, `Driver.cpp`, `lld/include/lld/CBC/CBCLink.h`, `lld/CBC/CBCLink.cpp`: writes `<prefix>.ll` (the native module before
code generation, 140 MB for the engine) and `<prefix>.o`. Before this option the temporary native object was deleted on a failed link, which made
T9 impossible to analyse. No test.

### T16 — `double`→`float` stores stored the raw 64-bit register (the bug that kept the engine from drawing)

`llvm/lib/Target/CBC/CBCISelLowering.cpp`. `*out = (float)a;` (also `struct P p = {(float)v, ...}`, `float arr[i] = d`) selected `st.raw.mem.f32 fr0, ...` directly on the *f64* register: the DAG combiner
turns `fp_round` + `store` into a truncating store `store<trunc to f32>`, and a target's truncating-store action defaults to **Legal**. The instruction stores the low 32 bits of the register, i.e. the low half of the double's
mantissa, which is 0 for every "round" value (1316.0 → 0.0f). `return (float)x;` was fine (`cvt.ff`), only the fused store was wrong. The same defect exists for the reverse (`extload` f32→f64) in principle; the
suite did not show it, the table now says Expand for both, and for the f16 pairs.

Fix: `setTruncStoreAction(f64/f32 → f32/f16, Expand)` and `setLoadExtAction(EXTLOAD, ..., Expand)`; the legalizer then emits `cvt.ff` + `st.raw.mem.f32` (checked with `llc -march=cbc`).
Test: `cbc-stdlib-tests/c/fptrunc-store.c` (pointer store, five stores to an array, struct of floats built from doubles, widening back).
Verified on x86-64 with the fixed toolchain: `run.sh` 6 600 passed, 0 failed (6 532 torture runs, 1 633 unique programs, `fptrunc-store.c` included). aarch64 (`run-android.sh`) and `native/run.sh` were not re-run; the engine image itself runs on the phone.

How it was found: nothing was drawn because **every layout size was 0**. `Dimension::NormalizeToPx` builds `CalcDimensionParam param = { value_, vpScale, ... }` (a struct of five `float`s from `double`s) and calls a `std::function` with it:
the callee read `param.value == 0`, returned `true` with `result = 0`, so the 1316 px × 2560 px root constraint became 0 × 0, `needSyncRsNode` stayed false for every child (the frame size "did not change"), `BeginRecording(0, 0)` produced a
`DrawCmdList` of width 0, and `DrawCmdList::Playback` returns immediately for `width_ <= 0`. The compositor showed the window background (the gradient). Details of the search are in section 8.

Reproduced with a 20-line program on the phone (`-O0` and `-O2`, `f5(double, float*)`), which is the test above. Anything that stores a narrowed FP value was affected: all of libc++'s `<chrono>`/locale float code, Skia, Yoga-like layout code. The image
that runs now was linked with the fixed backend (libc++/compiler-rt runtimes rebuilt with it).

---

## 3. Toolchain issues that remain

Ordered by importance for the engine port. "Workaround" is what the port does today.

| ID | Issue | Evidence | Workaround / direction |
|---|---|---|---|
| X1 | **Fixed 2026-12-03 (doc 36 D3): `--gc-sections` works in the CBC link (`lld/CBC/CBCGC.cpp`); the original report follows.** **No dead-code elimination in the CBC link.** `--gc-sections` is ignored; the image contains every function and variable of every input; unreferenced C++ declarations are rejected ("native C++ symbol ... is not supported on CBC") **before** anything is removed. | Image 89.6 MB against 24.8 MB native (stripped, gc'd); 17 C++ symbols that the native link drops (`ImageAnalyzerMgr::*`, `FocusNode::*`, `PasteButtonModelNG::*`, `Region::OrSelf`, ...) had to be defined as stubs (E8). | GlobalDCE with the exported symbols (version script, `__cbc*`, ctors) as roots before the check; the version script of T11 is the natural source of roots (`VersionScriptMatcher::classify`, doc 36 D1/D3). Doc 34 builds its native table after O2, so it needs nothing from this. |
| X2 | **`-fcbc` changes the default visibility to hidden** (all `cbc-stdlib-tests` pass `-fvisibility=default`). The engine's build relies on default visibility plus a version script. Without a flag every symbol of the 2 955 translation units without an explicit `-fvisibility=` was hidden, and the Cangjie libraries could not find `HiLogIsLoggable`. | App log: `cannot locate symbol "HiLogIsLoggable" referenced by libohos.hilog.so`. | `compile.py` adds `-fvisibility=default` (E4). A build system that wants native semantics needs to know; consider documenting it in the driver help or making it follow `-fvisibility` of the target default. |
| X3 | **The classifier runs before the inliner**, so a tiny `constexpr` helper whose only fault is a `long double` parameter stays a call, and every caller becomes native. If a caller needs exception handling it fails: `native functions cannot contain C++ exception handling`. | 255 functions are native only because of fp128; `10.0_vp` made 30 static initializers native (E1). | R1 of doc 33 (outlining), or inline-and-fold of signature-only functions with constant arguments before classifying. Engine workaround E1. |
| X4 | R1 (outlining of unsupported regions in `main`, EH functions) is still not implemented. | doc 33 §5 R1. | — |
| X5 | A native function with a vector or fp128 *signature* forces its callers native; a caller with C++ EH is then an error (`'entry' would have to be native because it uses 'vec(...)' but contains C++ exception handling`). | Small repro in session notes: NEON function taking `int32x4_t` called from a function with a `std::function`. Not hit by the engine so far, because the engine's NEON uses are inside functions with scalar signatures. | Same family as X3/X4. |
| X6 | `typeinfo` in native-owned data cannot point at the shared `vtable for __cxxabiv1::...class_type_info`: `the initializer of native data 'typeinfo for Derived' takes the address of 'vtable for __cxxabiv1::__si_class_type_info', which is shared with bytecode code`. | `native/l1_vtable.cpp` first version. The engine is built `-fno-rtti`, so it does not occur. | RTTI in native classes needs the shared-global mechanism of doc 31 N2 for initializers (not available for static data). |
| X7 | Native assembly cannot reference CBC data, and CBC reaches native symbols only by `dlsym`: `.hidden` in assembly is an error; assembly that reads a C global (`OPENSSL_armcap_P`) fails to link. | Messages "references CBC data ...; CBC globals have no ELF address", "is referenced from CBC code but is hidden". | `.protected` in the assembly (E7) and native-owned data object (this document's E9). Doc 34 (native symbol table: `ld.native` followed by `call.c.indirect`, no `call.native`) fixed the CBC-to-native half (hidden symbols) on 2026-12-02; it does **not** let native code read CBC data, so the native-owned data object stays. |
| X8 | **The native part carries a `.deplibs` entry `pthread`** (found in the temporary object: `llvm-readelf -p .deplibs`) and Android has no `libpthread`: `unable to find library from dependent library specifier: pthread`. Where it comes from is **not understood**: no `llvm.dependent-libraries` or `llvm.linker.options` in the merged IR of the inputs (`-pthread` appears in 1 662 compile commands). `-Wl,--no-dependent-libraries` did not help, because the deferred native link does not receive it. | Stage: final native link after the CBC link. | An empty `libpthread.a` on `-L` (E10). Find the origin (candidates: the host code generator of the native module, or a driver default on this triple) and drop it, or forward linker options to the deferred link. | **Still present on 2026-12-03** with the toolchain of doc 37 (P4 should have exempted `pthread` as a host runtime library): the same error for `/tmp/cbc-native-*.o` unless the empty `libpthread.a` is on `-L`. |
| X9 | **Undefined C++ symbols of the native part are not diagnosed.** The CBC side rejects `_Z` names; the native object may contain references no one defines, and the shared-object link accepts them. Failure comes at `dlopen` time. | T9 (reported by lld only because the symbols were hidden), T10 (not reported at all). | `-Wl,-z,defs` for the deferred link, or a check of the undefined set of the product against `DT_NEEDED` libraries. Today: `llvm-nm -D --undefined-only libkeels_cbc.so \| grep '^U _Z'` must be empty. |
| X10 | **Fixed (doc 36 D1, 2026-12-02 and 2026-12-03): named nodes, `local:` patterns and the deferred link now follow lld; `--exclude-libs`, `--dynamic-list`, `--export-dynamic-symbol` are reported as ignored. The original report follows.** **Version script support is partial.** Handled: global patterns (exact, wildcard, `extern "C++"` demangled), `local: *`. Not handled / not checked: named version nodes (their symbols are treated as global), `local:` patterns other than `*`, `--exclude-libs`, `--dynamic-list`, `--export-dynamic-symbol`, symbol versioning in the output. | `lld/ELF/Driver.cpp` request building. | Implement per need; `--exclude-libs` matters for static libc++ in other products. |
| X11 | **Fixed 2026-12-03 (doc 37).** *(Original report:)* `-Wl,-soname=...` is accepted and ignored: the image has no `DT_SONAME` (the native engine has `libkeels_android.so`). Loading by path works. | `llvm-readelf -d`. | Honour it in the wrap, or document. |
| X12 | **Fixed 2026-12-03 (doc 37).** *(Original report:)* `-Wl,-Bsymbolic` and `--no-dependent-libraries` have no visible effect on the deferred native link (only `-L` and `-l` are forwarded as far as observed). Not checked in the source. | See X8, and the `OPENSSL_armcap_P` relocations (solved by T8 instead). | Document which options reach the second link. |
| X13 | A conditional branch in native assembly to a preemptible symbol is out of range: `R_AARCH64_CONDBR19 out of range: 1562252` (lld cannot make a range thunk for `b.cond`, and a preemptible target goes through the far `.plt`). | `poly1305_emit_neon` → `poly1305_emit` when the symbols were default visibility. | Solved by `.protected` (E7); applies to any assembly input. |
| X14 | Native functions that call bytecode inside loops: 7 `-Wcbc-native-hot` warnings (ICU `DecimalQuantity::toFractionLong`, OpenSSL `drbg_ctr_generate`, Skia `compute_quad/conic/cubic_extremas`, `SecWriteText*` with `mbtowc`/`wctomb`). Native inputs lack BTI (14 warnings). | Link log. | Mode list entries (`-fcbc-mode-list`) can move these to native or bytecode; not tried. |
| X15 | **Run-time cost is unknown.** Only `dlopen` is measured: 560 ms for 615 static initializers in the interpreter on the PLR-L29. Frame time, scrolling, image decode, text layout under the interpreter are unmeasured. | — | Profile once the app draws (section 7). |
| X16 | Hash tables other than the method table (type index, AOT tables) are still single-bucket. | `CBCFileWriter.cpp`. | Fine while they are tiny; revisit with more types per image. |
| X17 | Regression tests added for T1–T13 were not all checked to fail before their fixes (marked above). Several are indirect (engine link). | — | Add reduced IR tests (`llvm/test/CodeGen/CBC/*.ll`) from the `llvm-reduce` outputs. |
| X18 | Few lit tests for the lld changes. Now covered by lit (`lld/test/ELF/cbc-version-script.ll`, `cbc-native-alias.ll`, `cbc-ignored-options.ll`): T10 (alias of a native function), T11 (version scripts), the ignored-option warnings. Still only in the shell tests of `cbc-stdlib-tests/native/run.sh`: T8, T9, T12, T15. The lit environment has no `-lcbcengine`, so a lit test can only check what the link prints or saves before the deferred native link (`--cbc-print-exports`, `--cbc-save-native`, diagnostics). | — | Add `lld/test/ELF/cbc-*.ll`. |
| X19 | **A CBC-defined variadic function cannot be called from native code.** `ExpandVariadics` turns `f(fixed..., ...)` into `f(fixed..., ptr %va)` with a buffer of the variable arguments (doc 04 §10.1); an N2C stub passes the native caller's registers as the fixed parameters, so `%va` is garbage. Seen as a `SIGSEGV` inside `__android_log_vprint` when the Cangjie libraries called the exported `HiLogPrint`. | `native/`-style repro: native function calling a CBC `logprint(5 fixed, ...)` crashes at once on x86-64 (`%s` argument) and arm64 (even without variable arguments). Test files from the session: `vaf_native.c` (fails), `vaf2.c`/`vaf3.c`/`vaf4.c` (bytecode calling a native variadic function: pass, also with the callee selected by a link-time mode list and in another TU). | Workaround: `variadic-exports.modelist` makes the five exported variadic functions of the engine native (`HiLogPrint`, `snprintf_s`, `sprintf_s`, `sscanf_s`, `FfiOHOSAceFrameworkViewAbstractbindSheetParamV2`). Real fix: at link time, every exported (or native-referenced) variadic bytecode function becomes native automatically, or the callee takes a host `va_list` and native callers get a generated wrapper. |
| X20 | A link-time debugging gap for the engine: stderr of an Android app goes nowhere, so an engine assertion (`FATAL`, `ASSERT`) was invisible (`Abort message` only said "SIGABRT"). | Changed in `cbc-engine` (E14). | — |

---

## 4. CJMP-Engine changes

Working tree `/home/user/dev/CJMP-Engine` (branch `main`, base 61f4b1389c, 47 commits behind `origin/main`), uncommitted there. The three source changes E1–E3 are the **only** edits to tracked engine files; they are stored as patches in `cbc-stdlib-tests/cjmp-engine/patches/` (with a README) so that they are versioned with the port, and nothing was pushed to the engine's own remote. Items E1–E3 are source changes in the engine tree; E4–E13 are
build or packaging decisions of this port (in `compile.py`/`link.sh`, not in the engine repository). The E-numbers are this document's own; the engine change "E9" of doc 34 (`13-engine-changes.md`) is unrelated to E9 here.

### E1 — `dimension.h`: raw literal operators instead of `long double` ones

File `foundation/arkui/ace_engine/frameworks/base/geometry/dimension.h` (+65 −13).
`operator""_vp/_px/_fp/_pct(long double)` became raw literal operator templates (`template<char... Cs> constexpr Dimension operator""_vp()`) that
parse the decimal text at compile time (`DimensionLiteral::Parse`: mantissa digits as one integer, then one division or multiplication by an exact
power of ten, so mantissas below 2^53 and exponents within ±22 give the correctly rounded double; checked against the compiler's own parse for 15
literals).
Why: `static const OffsetT<Dimension> X = OffsetT<Dimension>(17.0_vp, 15.0_vp);` runs a dynamic initializer, the call of the `long double` operator made
30 static initializers native (X3), and a native function with exception handling cannot be linked.
Behaviour changes: integer literals (`10_vp`) are accepted now; digit separators and hex floats are not supported by the parser. The generated
values are identical for all literals in the tree that were checked, **not for all of them** (the tree was not scanned exhaustively).
Benefit for the native build as well: the literals are usable in constant expressions without relying on `long double` folding.
Status 2026-12-03: **still needed.** Re-tested with the current toolchain on a 9-line program (`ld.cpp`: the original `long double` operator and `static const Off k = Off(17.0_vp, 15.0_vp);`):
`-Rpass=cbc-native-fallback` reports `__cxx_global_var_init`, the user function and the operator itself as native ("long double / fp80 / fp128 operation", "unsupported floating-point type in a function signature"). It would stop being
needed if the toolchain lowered `long double` (fp128 on aarch64) in bytecode (X-list). Not re-tested on the whole engine (that needs all 5 303 units recompiled). Risks: the parser's rounding is exact only for mantissas below 2^53 and
exponents within ±22; integer literals now compile; `'` separators are untested. No engine unit test exercises the literals.

### E2 — `recording/cmd_list.h`, `recording/draw_cmd_list.h`: `std::optional::__get()` → `.value()`

Two lines in `foundation/graphic/graphic_2d/rosen/modules/2d_graphics/include/recording/`. `__get()` is private to the NDK's libc++ and does not exist in the
libc++ of this repository. This edit predates the second attempt (first attempt, 2026-12-01).
Status: needed by every libc++ that lacks `__get()` (NDK r28, the CBC runtime); behaviour-neutral (`.value()` is the public equivalent; the surrounding `#ifdef CROSS_PLATFORM` branch and its `#else` branch now do the same). Upstreamable as is.

### E3 — `build/build_plugins/config/aosp/BUILD.gn`

Native-build fix only (not needed by the CBC port): the NDK's clang resource directory version was hard-coded to 18 and is now derived from the NDK
major version (r27 → 18, r28 → 19). Needed to build the native engine with NDK 28.
Status: `aosp_ndk_major_version` is defined in `sdk.gni` (default 27; the build script passes the real value); for NDK < 27 the old constant 18 is kept. Upstreamable as is; unrelated to CBC.

### E4 — compile flags (`compile.py`)

* Target `aarch64-linux-android26`, not 23: the engine uses `mallopt`, `pthread_getname_np`, `getifaddrs`, `getgrgid_r`, `fopen64` (nine files failed at 23). This is
  the "API floor" decision A8 of plan 28 seen from the engine.
* `-fvisibility=default` first, so that explicit `-fvisibility=hidden` of the 2 334 units that carry it still wins (X2).
* Dropped: `-DSKVM_JIT_WHEN_POSSIBLE` (Skia's SkVM JIT writes native code at run time; **not tried with CBC**), `-femulated-tls` (the CBC default), LTO, `-mllvm`,
  profile/coverage flags, `-fcolor-diagnostics`, the NDK libc++ include path. `-DSKNX_NO_SIMD` and the NEON-free preprocessor of the first attempt are gone: NEON is real now.

### E5 — C++ pre-includes

`-include atomic mutex string fstream iterator cstdlib algorithm vector memory functional new cmath locale` for every C++ file. The engine relies on transitive includes of
the NDK's libc++ (`<cmath>` for `pow`, `<locale>` for `std::wstring_convert`, `<atomic>` ...). The proper fix is to add the includes to the sources; they were not edited. A
second hack of the first attempt (`-include stdlib.h -include stdio.h` for C files) was removed: it broke ffmpeg's `error.c` (`strerror_r` declaration) and was only needed at API 23.

### E6 — link set

`linkset.json`: the objects of `libkeels_android.so` plus the 49 that the first attempt could not build; the `-lc++_static` / `libunwind` / builtins of the native link are replaced by the
CBC runtime of the install. Not linked: `libvpx_assembly_arm.a` and other native prebuilts (not verified whether they were in the 4 955 inputs; decode paths that need them are untested).

### E7 — OpenSSL perlasm and the ICU data blob (14 `.S` files)

Assembled as native objects (`clang -c`, unaffected by `-fcbc`) and linked as native inputs. For the 13 OpenSSL files `compile.py` first writes a copy with every `.hidden` directive
replaced by `.protected` (T8, X7, X13) and compiles that copy.

### E8 — `dead_stubs.c`

Definitions (`abort()`) for 17 symbols that the native build drops with `--gc-sections` but the CBC link demands (X1): `Keels::Ace::ImageAnalyzerMgr::{UpdatePressOverlay, UpdateOverlayStatus,
UpdateOverlayActiveStatus, UpdateAIButtonConfig}`, `FocusNode::{HandleFocusByTabIndex, HandleKeyEvent}`, `ImageObject::{GenerateCacheKey, BuildImageObject}`,
`NG::PasteButtonModelNG::{GetInstance, CreateNode}`, `Rosen::Occlusion::Region::{OrSelf, SubSelf, AndSelf, Xor, Sub, Or}`, and the vtable of `Framework::AnimatorModelNG`. They are defined in
sources that the Android GN target does not compile (preview/unit-test variants). If any of them is ever called the process aborts. Names come from the link errors of the run; a changed engine
needs the list regenerated (the link log lists them).

### E9 — `native_data.c`: the data that OpenSSL's assembly reads

`OPENSSL_armcap_P`, `OPENSSL_arm_midr`, `OPENSSL_armv8_rsa_neonized` are defined in a plain native object with `visibility("protected")` (T8). `compile.py` compiles `third_party/openssl/crypto/armcap.c`
from a patched copy that declares them `extern` instead of defining them, with `-fcbc-default-mode=native` (the file probes the CPU with `getauxval`/signals). The OpenSSL C code
(bytecode) reads the same variables through `dlsym`.

### E10 — `libpthread.a` stub

An empty archive named `libpthread.a` on a `-L` path of the link, because of X8. Only in the link script, nothing in the engine.

### E11 — link command

`clang++ -fcbc -shared -fPIC @objects -lm -ldl -llog -landroid -lEGL -lGLESv2 -lnativewindow -Wl,--version-script=libkeels_android.map`. The engine's own flags
(`--icf=all`, `--gc-sections`, `-z relro`, ...) are not passed; the native flags that matter for the CBC link are none. The libraries `libcurl_shared`, `libxml2`, `libnghttp2_shared`,
`libcrypto_openssl`, `libssl_openssl`, `libshared_libz` that the GN build also produces are separate native libraries; whether this app needs them at run time is not checked.

### E12 — engine-visible behaviour that the CBC image changes

* `JNI_OnLoad` and the other exports of `libkeels_android.map` are present (`llvm-nm -D`), plus nothing else: 2 681 symbols; before T11/T12 the number was 96 411.
* The image has a `DT_NEEDED` on `libcbcengine.so` (the CBC interpreter, 12.4 MB, built from `cbc-engine` branch `cbc`, runtime interface v4 only), which the native engine does not have (S2).
* Static initialization of the engine runs in the interpreter when `System.loadLibrary("keels_android")` loads the library.

### E13 — files in the engine tree that belong to this effort but are not changes to the engine

`build_android_arm64.sh`, `.pyshims/`, `.npmrc.build`, `build_android_arm64.log`: untracked helpers of the native build (the official `prebuilts_download.sh` needs a mirror that is
unreachable here). Unrelated to the CBC image except that the compilation database comes from that build.

### E14 — `cbc-engine`: assertion messages go to logcat on Android

`src/utils/assertion.cpp` (+13), `CMakeLists.txt` (+4, `log` linked into `cbc_lib` on Android). `ReportFailure` printed to stderr only; for an app that is nowhere. It now also calls
`__android_log_print(ANDROID_LOG_FATAL, "cbc-engine", ...)`. Without this the first app failure (below) was an anonymous `SIGABRT`. Branch `cbc` of `/home/user/dev/cbc-engine`, uncommitted.

### E15 — `cbc-engine`: the cjthread stack lookup must find a runtime that is not in the global scope

`src/runtimesupport/impl/standalone.cpp` (+25 −5). `engine_cxx_thread` accepts CBC entered on a cjthread stack by asking the Cangjie runtime for the stack range with
`dlsym(RTLD_DEFAULT, "CJ_CJThreadStackAddrGet")`. In an Android app `libcangjie-runtime.so` is loaded by the Cangjie environment after the engine image, not in the global scope, so the lookup
returned null (and the null was cached by the function-local `static`): `assertion failed: cbc standalone: CBC was entered on a stack the engine does not know`. It now also tries
`dlopen("libcangjie-runtime.so", RTLD_NOW | RTLD_NOLOAD)`, and a miss is not cached. The mixed-process test of the standalone suite links the runtime directly, which is why it never saw this.

### E16 — `cbc-engine`: a sampling profiler for interpreted code (diagnostics, build option `CBC_PROFILER`)

Files: `src/interpreter/profiler.{h,cpp}` (new), `src/interpreter/interpretation_loop.cpp` (`engine_log_int_start/_end` call it), `src/arch_os/aarch64_linux/trampolines.S` (the start/end hooks of `perform_2i_call` were
compiled only without `NDEBUG`; now also with `-DCBC_PROFILER`), `src/interpreter/function_handle.{h,cpp}` (`DescribeMethod`: method name on demand), `src/engine/options.cpp` (options), `src/runtimesupport/impl/entrypoint.cpp`
(`engine_load` reads the Android system property `debug.cbc.opt` after `CBCOPT`), `CMakeLists.txt` (`-DCBC_PROFILER=ON`, default OFF; aarch64 asm only; x86-64 not done).

Use: build the engine with `-DCBC_PROFILER=ON` (`cmake -DCBC_PROFILER=ON .` in `output/android_aarch64`, then `build.py build ...`), put it into the app, and **before the app starts**
`adb shell setprop debug.cbc.opt 'cbc.profile.ms=5 cbc.profile.report.s=20'`. Every 20 s logcat tag `cbc-prof` gets: per thread CPU time and its two commonest interpreted stacks, the most called interpreted functions per second, the
self and inclusive top lists. A thread "inside interpreted code" is one that is in a function of the image (also while that function is blocked in a native call). Do **not** set `cbc.debug.method.names=true`: it resolves the name of every
function handle when it is created and the app does not get past start-up (names are built on demand now). Entry/exit hooks cost one call per interpreted function even when the profiler is off in a `CBC_PROFILER` build.

**Call trace (dropped).** On 2026-12-03 a call trace was added on top of the profiler to find T16 and then removed again; it is not in the engine repository. What it did, in case it is wanted again: a system property named
a substring of a mangled method name; every interpreted call matching it was written to the app's cache directory with the first integer and FP argument registers (read from the `Ectype`: integer registers at offset 0, `x0..x7` in
`iregs[1..8]`; FP registers at offset 120), the 64 bytes behind the first pointer arguments (via `process_vm_readv`) and, at the exit hook, the return registers and the changed pointees (out-parameters, `double& result`). The hooks
(`engine_log_int_start/_end`) already receive the `Ectype`, so it is about 150 lines on top of `profiler.cpp`. It found a wrong value in a few steps without rebuilding the image; a `gdb`/`lldb` breakpoint with `process_vm_readv` of the same registers would do the same job on a device with a debugger.


---

## 5. Integration into the CJMP SDK and the test app

| ID | Change | Where |
|---|---|---|
| S1 | The SDK engine is replaced by the CBC image: `ui-engine/android/arm64-v8a/libkeels_android.so` (89.6 MB). The pristine files are in `ui-engine/android.original` (the user's backup). The adapter jar is unchanged. | `/home/user/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release` |
| S2 | `libcbcengine.so` (v4 interpreter) is placed next to it. The image links against it, and the app's packaging scan (`analyze_dependencies` in the app's `build.sh`) runs *before* the engine is copied, so it would not find the dependency by itself. | same directory |
| S3 | The test app's `build.sh` copies `libcbcengine.so` from the engine directory into `android/app/libs/arm64-v8a` after the engine. Three lines; the original is saved as `app_build.sh.orig` in the session scratchpad. A real SDK needs this in the template or in `keels`. | `/home/user/dev/dbg/cjmp_sdk_test/build.sh` |
| S4 | `keels run` needs `CJMP_SDK_HOME` in the environment (the build script exits with code 3 otherwise); it is not set by `~/.bashrc` here. Command: `CJMP_SDK_HOME=/home/user/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release keels run -d 3QK0225126007164 --force-install` from the app directory. The second device (`00ecd3a8`, Nexus 7) cannot run any CBC test. | environment |

The failures met on the way are in section 8.

---

## 6. Numbers

| What | Value |
|---|---|
| Translation units | 5 303 compile/assemble commands; all succeed |
| Functions compiled to native code (distinct, `-Rpass=cbc-native-fallback`) | 485 in the first full run: 255 fp128/`long double`, 13 inline asm, 8 half/bfloat, the rest mostly `llvm.aarch64.neon.*` intrinsics and signature-only cases (the breakdown was not tabulated further) |
| Link | about 2 minutes, one process |
| Image (first loadable link) | 89 622 576 bytes; `.rodata` about 75 MB (bytecode and data), `.cbc.tramp` 1.5 MB (stubs), `.dynsym` 2 681 entries |
| Native engine for comparison | 24 789 872 bytes, stripped, `--gc-sections`, `--icf=all` |
| `dlopen` on the PLR-L29 | 560 ms (615 static constructors interpreted) |
| Compile time | about 20 minutes for 5 303 files with 18–20 jobs (24 cores) |
| Toolchain suites after T1–T13 | x86-64 `run.sh`: 6 598 passed, 0 failed (torture 6 532/6 532, 58 skipped); `native/run.sh`: all 40 cases; device `run-android.sh` with torture: only the expected failures |

---

## 7. Verified / not verified, next steps

Verified (by running it):

* All 5 303 units compile; the link succeeds; the image has no undefined `_Z` dynamic symbols; the exports are the 2 681 of the version script.
* The image loads on the phone (`dlopen`, constructors, `JNI_OnLoad` present) in a minimal loader process.
* The toolchain suites above pass with all fixes T1–T13 and T15 in place (the visibility change of E4 is on the engine side and does not touch the toolchain).
* The test app builds with the CBC engine, installs, starts, and loads the library (logcat shows the `libohos.hilog.so` symbol failure that led to X2).

Not verified:

* **The engine renders, after T16** (section 8, "Resolution"): the screen is identical to the native engine's, a tap on the button runs the Cangjie handler and the JNI round trip (`logicTest`). Before T16 no frame had content.
* Frame time, start-up time, memory (X15); the image maps about 90 MB read-only and runs the 615 initializers in the interpreter on every process start.
* Cross-DSO behaviour of T12 beyond the suites; hot reload; the hosted mode (`interpreter_bridge_init` through the Cangjie runtime 1.2.1) together with the engine image in one process.
* Tests marked "not verified to fail before" in section 2.
* Whether native prebuilts and the separate shared libraries (E6, E11) are needed.

Next steps, in order:

1. ~~Find why nothing is drawn~~ (T16, done). Then X19 properly; X1 (GC) exists now (`--gc-sections`, doc 37): the image is 66.4 MB instead of 89.5 MB.
2. Commit the toolchain changes with their tests (T1–T15), add reduced IR tests (X17) and lit tests for the lld changes (X18).
3. Decide for the engine: upstream the E1/E2 changes; keep E4–E10 in a build script that belongs to the engine repository; remove E8's stubs by implementing X1 (GC with version-script roots).
4. Measure (X15); use mode lists (`-fcbc-mode-list`) to move hot code (Skia rasterization, text shaping, decoders) to native code where the measurements say so; consider whether
   the whole engine should be bytecode at all (doc 28 §9.1 question 1).
5. Remove X8 (`pthread` dependent library) and X9 (undefined native symbols) at their source.

---

## 8. The test app run (what happened, in order)

Procedure: SDK `ui-engine/android/arm64-v8a/libkeels_android.so` = CBC image, `libcbcengine.so` beside it (S1–S3), then
`CJMP_SDK_HOME=<sdk> keels run -d 3QK0225126007164 --force-install` in `/home/user/dev/dbg/cjmp_sdk_test`, screenshot with `adb exec-out screencap -p`, logs with `adb logcat -d`.

**Control.** The same app with the native engine built from the same source tree (`CJMP-Engine/out/keels/.../libkeels_android.so`, 24.8 MB) draws a blue rounded button with the text
"Hello Keels" on white. Note that `ui-engine/android.original/.../libkeels_android.so` (the SDK's own engine) is *not* from this tree (fewer log lines at start-up); use the native build of the tree as the control.

| Step | Result |
|---|---|
| 1. `keels run` | `build.sh` exits 3: `CJMP_SDK_HOME is not set` in the shell used here. Set it (S4). |
| 2. First start | App starts, `System.loadLibrary` loads the image, `load cj library failed: cannot locate symbol "HiLogIsLoggable" referenced by libohos.hilog.so`: default visibility (X2, E4). |
| 3. After E4 | `assertion failed: cbc standalone: CBC was entered on a stack the engine does not know (sp=0x79..., thread stack [0x79b0...])` (E14 made this visible; before, only `SIGABRT`). Cause: E15. |
| 4. After E15 | `SIGSEGV` in `vsnprintf` called from the engine's C-ABI adapter, fault address `0x72467463656a6e69` = the ASCII text "injectFr": the Cangjie libraries called the exported **CBC** variadic `HiLogPrint` natively (X19). Workaround: `variadic-exports.modelist`. |
| 5. After the mode list | The app stays alive (no crash, no assertion, 42 threads, 236 MB resident). Foreground activity is the app's. **No UI is drawn**: the screen shows the window background gradient only, also after minutes. |

### Resolution (2026-12-03)

The stall below was not a stall: **every layout size was zero** (toolchain bug T16, `double`→`float` stores), so no content was ever recorded. Order of the search, because the tools matter more than the answer:

1. With the new toolchain of docs 34/36/37 (`--gc-sections`, native table, version script forwarded) the image relinks from the same 5 305 objects (66.4 MB, link 5 min) and runs; the new `libcbcengine.so` (v4, `ld.native`) is required. Still the same grey screen.
2. Full `logcat` (not `--pid` filtered: the early lines are missing there) compared with the native run showed the *same* sequence of messages up to the first frames; the earlier "18 vs 1 691 `CJApp` lines" was an artefact of the filtered log. What differed: `ProcessCommands size: 3` never happened.
3. The temporary call trace (E16, dropped) showed that the Cangjie side built the page correctly (`FfiOHOSAceFrameworkRowCreate...`, `ColumnCreate...`, `ButtonCreateWithLabel`, `ViewAbstractSetHeight`), that layout ran (`CreateLayoutTask`, `TextLayoutAlgorithm::MeasureContent`, Skia shaping), that
   `FrameNode::SyncGeometryNode` got `needSyncRsNode == false` for every child, that `RSCanvasNode::BeginRecording(0, 0)` was called, and that `DrawCmdList::Playback` has no children (`if (width_ <= 0 || height_ <= 0) return;`).
4. Its argument/return dumps: `LayoutProperty::CreateChildConstraint` returned a zero `maxSize` for a root with `maxSize` 1316 × 2560; `CalcLength::NormalizeToPx` returned `true` with `result == 0`; `CalcDimensionPx(const CalcDimensionParam&, double&)` was called with a parameter struct of all zeros
   although the caller had just built it from `value_ = 1316.0` and `vpScale = 3.5`. The caller is `CalcDimensionParam param = { value_, vpScale, fpScale, lpxScale, parentLength };` (floats from doubles).
5. A 20-line reproduction on the phone and `llc -march=cbc` on three lines of IR gave the answer (T16).

Things that looked suspicious and were not: the ANR watchdog's 15 % CPU (below), `RSVsyncClientAndroid need RequestNextVsync at first time` (a startup race in `rs_vsync_client_android.cpp`: `RequestNextVsync` before `grapher_` is set sets `needVsyncOnce_`
after the thread already checked it; present in native code too and harmless here because the next request goes through), `RSNodeMap::GetNode: node id 9 failed` (the log prints a 64-bit id with `%u`: it is the low half of a real id), the second `surfaceCreated`
(Android recreates the surface in both runs).

Remaining differences against the native run (not investigated): the SDK's own `libkeels_android.so` is not used; the interpreter costs about 15 % of a core for the 1 ms ANR polling (below); start-up time to first frame is about 0.9 s in the CBC run
(first `DrawFrame` to last `onVsync`) against 0.15 s native; `Davey! duration=715ms` is logged by HWUI for the first frame.

### The stall analysis before T16 (kept because the profiler findings are still correct)

What the engine does in step 5 (from logcat, tag `Ace`): JNI load, `JniEnvironment created`, stage application, `Window::Create`, root node, `PipelineContext` first frame, focus handling, `RosenWindow onVsync`, and
the Cangjie side runs (`MyAbilityStage onCreated`, `MainAbility onWindowStageCreate`). The `Ace` lines of both runs are nearly identical (295 native, 316 CBC; the 12 native-only ones are
`MeasureContent[id:6]` (text layout), `start OnAreaChangedFunc`, `hide all menus enter`, ... i.e. everything after layout). The CBC run lacks the **layout/measure of the text node** and everything after it.

What is different and unexplained:

* `CJApp`-tagged lines: 1 691 in the native run, 18 in the CBC run, all 18 of level `I` and from Cangjie. The missing ones are `D`/`E` messages that come from engine code (image plugin registration, `RSUIDirector::Create`,
  `RSRenderThread start`, `RenderContext Creating EGLContext`, ...). Direct tests say the logging path itself works: a native program calling `HiLogPrint` / `HiLogIsLoggable` of the image prints every level;
  a small CBC library built from the real `hilog*.o`/`log_wrapper.o` objects with a bytecode caller prints `D` and `E`. So either the calling code does not run, or it is stuck before.
* The Rosen threads exist (`RSRenderThread` x3, `RSVsyncClientAn` x2, `hwuiTask`, `gpu-work-*`) and have used almost no CPU.
* **The busy thread is the ANR watchdog, and it is not stuck** (profiler, `cbc-prof`). Thread `anr` (15.6 % of a core in the CBC run, 2 % in the native run) executes the event loop
  `EventRunnerImpl::Run` → `EventQueue::GetEvent` → `WaitUntilLocked` → `NoneIoWaiter::WaitFor` → `condition_variable::wait_until`, 95 % of its samples in the timed wait. The task it runs is
  `Keels::Ace::{anon}::CheckGcSignal` (`frameworks/core/common/watch_dog.cpp:54`), which polls `sigtimedwait` for the GC signal and **reposts itself every `GC_CHECK_PERIOD = 1` ms**
  (`AnrThread::PostTaskToTaskRunner(CheckGcSignal, 1, ...)`): about 630 events per second, each with a `std::function` clone/destroy, a `shared_ptr<EventHandler>` lock/release, two `steady_clock::now`, a mutex pair, string copies and `operator new/delete`
  (`most called` list: 9 000 `operator new`/s, 8 900 `__release_shared`/s, 6 600 `steady_clock::now`/s, 2 700 mutex lock/unlock per second). That is the whole 15 %: a design choice of the engine (1 ms polling) made expensive by the interpreter, not a defect of the port.
  A condition_variable test on the phone (`wait_for(300ms)` takes 300 ms, `wait_until(steady+200ms)` 202 ms) rules out a timed wait that returns early.
* **Every other thread is idle in a blocking wait**: `ace.bg.1..4` in `condition_variable::wait`, the Skia thread pools in `SkSemaphore::OSSemaphore::wait`, `RSVsyncClientAndroid::VsyncThreadMain` blocked in a native call, the Rosen event runner in a
  timed wait, the Android main thread outside interpreted code. Nothing computes: the first frame is **waiting for something that never arrives** (a lost wake-up, a task never posted, a callback that is not called), not slow.
* The log line `AddAppRes ... device=1, colorMode=-N` of the native run reads `device=0, colorMode=1` in the CBC run; the two runs may call it at different moments, not checked.

Open questions at that point (all answered by T16; kept for the record):

1. What does the UI wait for? After `ArkUI flush first frame messages` and focus handling there are 3 `RosenWindow onVsync` and then nothing; the native run needs the same few vsyncs and then lays out the text (`MeasureContent[id:6]`). The vsync source is the Android
   choreographer/`RSVsyncClientAndroid`; `VsyncThreadMain` is parked in a native call. Check with the profiler's call counts whether the vsync callback (`RSVsyncClientAndroid::...`, `RosenWindow::OnVsync`) is called again, and who should post the next request
   (`RequestNextVsync`).
2. Callbacks that native code (the NDK) calls into the image: `AChoreographer`, `ALooper` fd callbacks, `pthread_create` entry functions (the threads do start: the `__thread_proxy` stacks are in the profile) are CBC function pointers with N2C stubs. The first
   few calls work; if a later one fails silently it would look exactly like this.
3. The missing `CJApp` `D`/`E` lines of the engine code (previous list) are most likely the same stall seen from the logging side: those paths are after the point where the native run continues.
4. Mode-list experiment: `[native]` for `Keels::Rosen::*` and `RSVsyncClientAndroid` (X19 mechanism) to see whether the stall depends on the bytecode path.

Tools used (so they can be repeated): `adb logcat -d` + the diff script idea (unique messages per tag and level per pid), `adb exec-out screencap -p`, `simpleperf` as above,
`/proc/<pid>/task/*/stat` for per-thread CPU, `kill -6 <pid>` for a backtrace, `llvm-symbolizer --obj=libcbcengine.so`, and the profiler of E16 (the only way to see *interpreted* stacks).
