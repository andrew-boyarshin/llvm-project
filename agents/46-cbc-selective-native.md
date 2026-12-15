# 46 — Selectively compiling functions to native code when that is smaller

Status 2026-12-15: **measured for C functions, not implemented as a feature, not run on a device; exception interop and the data rule designed (§5).** Toolchain at `51101aaacd42`, keels work tree `~/work/keels`, the image installed in the CJMP SDK as the baseline (33.18 MiB stripped). Sizes follow `39-cjmp-engine-size.md` §10.

Contents: 1 Mechanism · 2 Where the two forms cost bytes · 3 Estimate over all paired functions · 4 Experiment · 5 What blocks C++ · 6 Design · 7 Risks and tests.

## 1. Mechanism (exists)

`[[clang::cbc(native)]]` and `--cbc-mode-list` (`31-native-functions.md`) already compile chosen functions to AArch64 inside the product: the CBC link partitions the module, clones internal callees, shares globals through pointer slots and reaches natives through the native table (`34-native-symbol-table.md`). Selecting functions by size needs no new code to try: a mode list with `fun:<linkage name>` lines.

## 2. Where the two forms cost bytes

| Bytecode function | Native function |
|---|---|
| instructions in the image | AArch64 text (32-byte aligned section, host O2 pipeline) |
| code-object header about 10, definition 18, hash entry 6, token about 5 | native-table entry (name string and pointer) if bytecode calls it |
| stub 8 if address-taken or exported | a stub for every bytecode function it calls |
| pointers in its data: the image relocation blob (4 bytes each) | `.rela.dyn` RELA records, 24 bytes each, plus `.data.rel.ro` |
| identical code folded (doc 45) | clones of internal and `linkonce_odr` callees are duplicated |

## 3. Estimate over all paired functions

85 065 of 149 060 methods pair by normalised name with a symbol of the unstripped same-source native library (14.91 MiB of code bytes paired, 8.33 MiB unpaired). For each pair: saving = (bytecode bytes + 39) − (native size rounded to 4 + overhead), summed where positive.

| Overhead per function | Functions | Estimated saving |
|---|---:|---:|
| none | 74 049 | 5.06 MiB |
| 32 bytes | 53 917 | 3.04 MiB |
| 32 bytes + mangled name | 9 935 | 1.80 MiB |

At 32 bytes and a margin above 256 bytes: 2 303 functions, 1.57 MiB. These are **upper figures**: native sizes come from a different link (ThinLTO, `-Oz`, other inlining), the selection keeps only the favourable side of the noise, and many functions cannot be native (§5). The experiment below reached 40–55 % of the estimate.

## 4. Experiment (C source files only)

Candidates restricted to symbols defined by `.c` translation units (1 783 objects), link with the flags of `build-keels-cbc.sh`, 98 candidates of the first round rejected and dropped. Each link was run with plain RELA and with `-Wl,--pack-dyn-relocs=android`, which the original library uses (`DT_ANDROID_RELA`, no RELR).

| Stripped file, MiB (deflate-6) | baseline | margin > 32 (1 920 functions) | margin > 256 (490) |
|---|---:|---:|---:|
| plain `.rela.dyn` | 33.18 (10.91) | 32.91 (10.88) | 32.95 (10.89) |
| `--pack-dyn-relocs=android` | 33.17 (10.91) | **32.82 (10.87)** | |
| saving against the baseline with the same flag | | **0.35** | |
| predicted by §3 for the same 1 920 functions | | 0.53 | 0.40 for the 490 |

Balance for margin > 32 with packing (MiB): image and constants −1.61, `.text` +1.11, `.rela.dyn` +0.01 (it was +0.10 unpacked: 112 104 → 15 309 bytes), `.data.rel.ro` +0.12. The packing alone saves 8 KB on the all-bytecode baseline (`.rela.dyn` 8.8 KB → 0.9 KB) and 97 KB on the hybrid, because every native table entry and every pointer in native data is a relocation. The flag is now in `build-keels-cbc.sh`; the installed library was not relinked for 8 KB. RELR (`--pack-dyn-relocs=relr`) is not used: the original does not use it, and it needs API 30 or newer at load time.

The native text is close to the prediction (1.00 MiB of native sizes for the 1 920 functions; the `.text` growth of 1.11 MiB includes cloned callees); what the estimate missed was the relocation and relro data that moved with the functions. 490 functions give 85 % of the saving of 1 920, so only large margins are worth it.

## 5. What blocks C++, and what to do about it

Trying the margin > 256 set over all languages (2 303 functions, 1.57 MiB predicted) the link rejected 230 of them, in three groups.

| Blocker | Rejected | Predicted saving of those | Fix |
|---|---:|---:|---|
| C++ exception handling in the function (`invoke`, `landingpad`) | 130 functions | 0.10 MiB of 1.57 (6 %) | §5.2 |
| Native data whose initializer takes the address of a variable shared with bytecode (vtables, typeinfo, VTT, construction vtables) | about 100 errors, with `--cbc-native-clone=none` too | not measured | §5.1, small |
| Thread-local variable used on both sides | 1 | negligible | none needed |

Of the three, only the data rule limits the size result. Exception handling is a small part of the saving; do not expect more than about 0.1 MiB from interop at this threshold. It matters more for correctness of automatic selection (§6): without it the partitioner has to know which functions to skip.

### 5.1 The data rule (a few lines in the partitioner)

`classifyData` (`lld/CBC/CBCPartition.cpp`) puts variables used by native code in N (native data) or clones constants into N, and keeps variables used by both sides in the image, reached by a pointer slot. Then `checkInit` reports an error if the initializer of a variable in N or of a cloned constant contains the address of a Shared variable, because native static data cannot hold an address that only exists at run time. Instead of the error, the variable should become Shared itself: remove it from `NativeData` or `CloneConst`, add it to `Shared`, and repeat until nothing changes (the same loop as the one that moves variables used from both sides). Native code then reaches the vtable or typeinfo through a slot like any other shared variable. The price is one slot (8 bytes plus a fill at start-up) per promoted variable; the native code that loads a vtable address gets one indirection. Thread-local variables stay an error.

### 5.2 Exception interop

Today a native function must have no landing pad. A native function that has none is fine on the unwinding path: it has nothing to clean up, and the engine's unwinder knows native frames (`ClassifyFrame` in `cbc-engine/src/runtimesupport/impl/entrypoint.cpp` separates interpreted, I2N and C2I frames and `N2IGetUnwind` reads the saved frame of an N2I stub), so it can step over them. **To verify first:** that an exception thrown in bytecode called by a native function without cleanups, called by bytecode that catches it, really arrives at the catch. No test of that exists for CBC (the 6 600 stdlib tests run all-bytecode or all-native); it is the precondition of every option below, and it decides whether even today's native functions are safe when something below them throws.

A function with a landing pad has to run code when an exception passes it, so the engine must give control to native code. Options, cheapest first:

| # | Option | What it needs | Cost | Verdict |
|---|---|---|---|---|
| 0 | Keep as is: EH functions stay bytecode; the partitioner demotes them instead of failing | partitioner only (the `hasEH` result already exists) | none; 6 % of the saving stays unclaimed | do this now |
| 1 | **Marker with a pending flag** (below) | lowering pass for native modules; engine change at the N2I boundary and after every I2N call | one load and a branch after each call that can throw | the recommended design |
| 2 | Real host unwinding: native frames get `.eh_frame` and a personality, the engine converts exceptions at the boundary | `.eh_frame` and `.gcc_except_table` (the original has 0.18 MiB of them, which this saving is meant to avoid), a second personality routine that talks to CBC's type matching, the host `_Unwind_*` from a library the product does not have | large | rejected: it costs bytes and needs two exception runtimes |
| 3 | Isolate: the pass outlines the throwing/catching region into a bytecode function | an outliner that preserves control flow out of the region | complex for cleanups, trivial for a `try` whose body is a leaf call | possible later for the cases where §1 is not enough |

Option 1 in detail. CBC exceptions are a marker: the throw sets `fcb->eh.kind = 1` and the payload, then `__cbc_raise` makes the engine unwind interpreted frames (`08-exceptions-and-sjlj.md` §2–§4). The payload never lives in an engine object, so a native frame does not need to touch one.

1. **Unwinding reaches a native caller.** When the engine's unwinder, walking bytecode frames, meets an N2I stub whose native caller declared itself "unwind-aware" (a flag in the stub that the partitioner emits only for native functions that have landing pads), the engine does not step over the native frames; it returns from the stub into native code with a *pending* flag set in the fiber control block (`fcb->eh.pending = 1`).
2. **Native code lowered.** A new pass over the native module (next to `compileNativeModule`) turns each `invoke` into `call` followed by `if (pending) goto lpad`. In the landing pad `pending` is cleared and the pad calls the same runtime routines as bytecode does (`__cbc_eh_landing`, `__cbc_eh_select`, clause tables of `CBCLowerEH`); they are bytecode functions reached through stubs, so type matching and `__cxa_begin_catch` stay in one place. `resume` becomes: set `pending`, return a zero value. A call to `__cbc_eh_select` or `__cbc_eh_resume` is itself checked, because `__cbc_continue_unwinding` re-raises.
3. **Native returns with `pending` set** to its bytecode caller. After an I2N call the engine tests `pending` and, if set, raises the marker in the calling frame (`nullcheck`-style, `__cbc_raise`), so the bytecode caller's regions apply. Only functions that have the "unwind-aware" flag need this test; it can be skipped for all others.
4. **Plain `call` sites** in native code (no `invoke`) are exactly as in C++: the callee must not throw. A native function that is `noexcept` gets the terminate pad of clang and works unchanged.
5. **Where `pending` lives.** It has to be reachable from native code without the `ld.fcb` instruction. Candidates: a thread-local of the engine (set per fiber switch), or the fcb pointer passed to native code through a callee-saved register that the I2N adapter reserves. The first is simpler; its correctness depends on a fiber not migrating between OS threads while native frames of an unwind-aware function are live, which the stackful I2N design already forbids for native frames.

Size effect: the pass turns each `invoke` into a compare and a branch, a few instructions on AArch64, so most EH functions stay below their bytecode size. This unlocks the 130 functions (0.10 MiB at 256 bytes of margin, more at smaller margins) and, more importantly, every C++ function that has `try` or a destructor on a path where a call can throw, which is the typical C++ function. At the margin > 32 threshold of the C-only experiment the C++ candidates are several times more numerous than the 1 920 C functions; the EH share there was not measured.

Tests needed: an all-bytecode and a mixed image where a bytecode `throw` crosses a native function with a destructor, a native `catch` of a bytecode throw, a native `throw` caught in bytecode, `noexcept` in native, rethrow through two native frames, nested `std::exception_ptr`; each at the three thresholds of the partitioner. Estimated work: the data rule half a day; Option 0 half a day; Option 1 is a medium project that touches the engine (two places) and the partitioner and needs the verification first.

## 6. Design, if adopted

1. The list is an input of the link, not of the source: a script (`hybrid.py` of the experiment, to be moved next to `size_review.py`) reads the `-Map` of a CBC link and the symbol sizes of a native build and writes a mode list with a margin (start at 256 bytes).
2. The linker reports rejected candidates and demotes them instead of failing (`--cbc-mode-list` entries marked as hints), which removes the iteration.
3. Better later: the linker decides itself, compiling a candidate both ways. It needs no native reference build but costs link time.
4. Exclude functions on hot native↔bytecode edges (`-Wcbc-native-hot`).
5. Order of work: the data rule (§5.1) and demotion (step 2) first, which turn the experiment into a repeatable link of C and of most C++ functions; then the verification of §5.2 and, if the numbers justify it, option 1 of §5.2.

## 7. Risks and tests

Native code is faster than interpreted code, but each native→bytecode call goes through a stub. Neither speed nor correctness of the experimental images was measured: they link, and were not installed or run. Before adoption: run the keels app on a device with the list, `cbc-stdlib-tests/run-android.sh` with a list, and compare start-up time.
