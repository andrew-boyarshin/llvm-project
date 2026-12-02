# 30 — Native inputs in a CBC link: assembly files, native objects, native archives

Status: **implemented** except the optional extensions of §9 (see §12); remaining work is listed in
`33-native-escape-hatches-overview.md` §5. Foundation for `31-native-functions.md` (Level 1) and
`32-auto-native-fallback.md` (Level 2). Paths are relative to `llvm-project-upstream`.
Existing documents live in `agents/` (e.g. `agents/24-lld-integration.md`,
`agents/25-cbc-native-libraries.md`, `agents/26-cbc-as-native-flavor.md`,
`agents/29-c2-calls.md`) and are cited as `agents/NN`.

**Update (agents/34, 2026-12-02):** CBC no longer reaches the product's native symbols by `dlsym`. Rule R1 below is superseded: a native symbol that CBC uses is reached through the host ELF's native table (`ld.native #i`), whatever its visibility, so `.hidden` assembly symbols and `-fvisibility=hidden` natives work and the error "is referenced from CBC code but is hidden" is gone. The deferred link no longer passes `-u` or `--export-dynamic-symbol` for these symbols: the table's strong references pull archive members and the product exports only what its own symbol visibility says. Text below that speaks of `dlsym`, `exportDynamic`, `-u` and the hidden-symbol thunks (§9) describes the earlier design.

## 0. Problem and verified current behaviour

A CBC product is always a host ELF (DSO or PIE) that embeds the `.cbc` blob
(`lld/CBC/CBCWrap.cpp`, `agents/29` §3). The final step is a *deferred native link*
(`lld/Common/DriverDispatcher.cpp`): `ld.lld -shared` re-entered in-process, or the sibling
host `clang -pie -rdynamic -lcbc-main`. So the product already has host `.text`; the CBC-mode
`ld.lld` simply refuses to put anything of the user's in it.

Checked on the installed compiler (2026-12-01, `build-install-release/bin/clang`):

| Experiment | Result |
|---|---|
| `clang -fcbc -c asm.S -o asm.o` | works; `asm.o` is an ELF x86-64 relocatable (assembling is not affected by `-fcbc`) |
| `clang -fcbc useasm.o asm.o -o a.out` | `ld.lld: error: CBC links LLVM bitcode, not ELF objects: 'asm.o'` (`lld/ELF/Driver.cpp`, `addFile`, `case file_magic::elf_relocatable`) |
| ET_REL **archive members** | silently skipped in `--cbc` mode (`LinkerDriver::loadFiles`, "e.g. libc_nonshared.a") — a user's native `libfoo.a` loses all members without a diagnostic and its symbols become unresolved AOT calls |
| ET_REL reached through a linker script / `-l` | silently dropped (`fromScript \|\| withLOption`) |
| `-lfoo` with only a `.so` | works: recorded in `aotDeps`, becomes `DT_NEEDED` (`appendAotDeps`) |
| `-lfoo` with only a static native `libfoo.a` | ET_REL members dropped; `-lfoo` is still forwarded to the deferred link, so the final link *does* pull the archive, but nothing checks that CBC callers can find its symbols at run time (see §4 R1) |

So today the only supported native code is "an existing `.so` named with `-l`". This document
makes ET_REL objects and archives first-class inputs, which is what assembly files need and what
Level 1 needs to merge its generated native object into the product.

## 1. Goals / non-goals

Goals

1. `clang -fcbc main.c fast.S vendor.o -lnativeA.a -o a.out` and `-shared -o libx.so` work.
2. CBC code can call native symbols defined in those inputs (assembly routines, vendor objects).
3. Native inputs can call CBC functions (through the existing N2C stubs, `agents/29`).
4. Every failure mode has a diagnostic naming the symbol and both sides. No silent drops.
5. Same behaviour for x86-64 Linux and AArch64 Android.
6. The mechanism is reused unchanged by Level 1 (the partitioned native module is just one more
   native input) and Level 2.

Non-goals

* Native code reading CBC **data** by symbol name (§4 R3). Pointers are the interface.
* Native code that runs before the CBC image is loaded and calls into CBC (§7).
* A native executable with CBC parts (`main` in native code). The PIE wrap supplies `main`
  (`libcbc-main`); a native `main` is an error (§4 R5).
* Separate (non-whole-program) CBC code generation. Unchanged: postponed indefinitely.

## 2. Driver (clang)

### 2.1 What needs no change

`.s` / `.S` / `.sx` and `-x assembler[-with-cpp]` inputs keep going through `ClangAs` and produce
ELF objects, because assembling is not an LTO action. The driver must keep it that way and add
a regression test (`clang/test/Driver/cbc-asm.s`: `-fcbc -c x.s` emits an object, not bitcode,
and no `-flto` reaches `-cc1as`).

### 2.2 What changes

1. **`-fno-cbc` TUs produce native objects**, already true (`CBCMode` is per invocation). Document
   the recipe for a native C file in a CBC build: `clang -fno-cbc -fPIC -c vendor.c`. `-fPIC` is
   needed because the product is a DSO or PIE and `Linux::isPICDefault()` returns false for
   `CBCMode`; with `-fno-cbc` the base default applies (also non-PIC on plain Linux).
2. **Assembly PIC check.** The integrated assembler does not enforce PIC. A non-PIC
   `R_X86_64_32` in a DSO fails in the deferred link with lld's generic text. Add to the
   deferred-link wrapper (§5) a post-failure hint: if the output of the deferred link contains
   `recompile with -fPIC`, append `note: native input objects in a CBC product must be position
   independent (see agents/30)`.
3. **Linker job** (`clang/lib/Driver/ToolChains/CBC.cpp`, `Linker::ConstructJob`): no change.
   `AddLinkerInputs` already passes `.o`/`.a` through. Keep the driver dumb: classification by
   magic number is lld's job and is robust against build systems that rename files.
4. **`--cbc-native-hidden-ok`** is not added. See R1 for how hidden symbols are diagnosed.

## 3. lld ELF driver (`--cbc`)

### 3.1 Input classification (replaces `agents/24` §7)

| Magic | Origin | Today | New |
|---|---|---|---|
| bitcode | any | CBC input | unchanged |
| ELF ET_REL | positional `.o` or `--whole-archive` | error | **native input** (kept, ordered) |
| ELF ET_REL | archive member of a positional `.a` | skipped | **native archive** (forwarded whole, lazily extracted by the final link) |
| ELF ET_REL | archive found through `-lfoo` directly (not via a script) | skipped | **native archive** |
| ELF ET_REL | reached through a linker script (`libc.so` → `libc_nonshared.a`) | dropped | dropped (unchanged) |
| ELF ET_DYN | any | `SharedFile` → `aotDeps` | unchanged |
| archive with **both** bitcode and ET_REL members | any | bitcode members used, rest skipped | **error** `archive 'x.a' mixes bitcode and native members` (an archive is one kind; mixed ones cannot keep link order) |

`fromScript` already exists in `addFile`; use `!fromScript` to separate user archives from system
ones. A user `libfoo.a` found by `-lfoo` has `withLOption && !fromScript`. This is the one
behavioural risk: a system static archive reached by `-l` that is not a script and contains ET_REL
members would now be forwarded. Mitigation: only archives whose directory is not under the
sysroot/`ResourceDir`/CBC library dirs are forwarded; system archives keep being dropped. The
final link would extract lazily anyway, so a spurious forward costs only a larger search.

### 3.2 Data recorded

`lld/ELF/Config.h`/`Driver.h` get, next to `cbcNativeStems`:

```cpp
struct CBCNativeItem {            // order == command-line order
  enum Kind { Object, Archive, WholeArchive } kind;
  StringRef path;                  // saved in ctx.saver, file stays open (MemoryBufferRef kept)
  MemoryBufferRef mb;              // for symbol scanning
};
SmallVector<CBCNativeItem, 0> cbcNativeItems;
```

Nothing is added to the ELF symbol table: native objects are *not* `ObjFile`s here. Reason:
`agents/25` §14 requires the wrap link to be a **fresh** native link request; mixing ET_REL into the
CBC `elf::Ctx` is what that rule exists to prevent. Scanning (§4) uses `llvm::object` and is
independent of lld's ELF types, preserving the property stated in `lld/include/lld/CBC/CBCLink.h`
("does not include lld/ELF headers").

### 3.3 `CBCLinkRequest` / `CBCLinkResult`

```cpp
struct CBCNativeInput { enum Kind{Object, Archive, WholeArchive} kind; std::string path;
                        llvm::MemoryBufferRef mb; };
struct CBCLinkRequest { ...; llvm::ArrayRef<CBCNativeInput> nativeInputs; };
struct CBCLinkResult  { ...;
  llvm::SmallVector<std::string> nativeForward;   // ordered argv items for the deferred link
  llvm::SmallVector<std::string> exportDynamic;   // native symbols CBC must dlsym (R1)
  llvm::SmallVector<std::string> generatedObjects;// temp objects (Level 1 module N), removed afterwards
};
```

`emitSharedWrap` / `emitExecutableWrap` insert, **after the wrap object and before `-L`/libs**:
`generatedObjects…`, then `nativeForward…` in original order, then
`--export-dynamic-symbol=<sym>` for each entry of `exportDynamic` (DSO case; the PIE already uses
`-rdynamic`). Temp-file cleanup uses the existing `setDeferredNativeLink(argv, tmpObjectToRemove)`
extended to a list.

Libraries for native code: when `nativeForward` or `generatedObjects` is non-empty also append
`-lc` (the launcher provides libc at run time, but a DSO link of native code must record it so
`--no-allow-shlib-undefined` style checks and `ldd` are honest) and a compiler runtime:
`-lgcc` (static) with fallback `-l:libclang_rt.builtins.a` from the host resource dir, because host
codegen of native code can emit `__udivti3`/`__atomic_*` libcalls that the CBC-side compiler-rt
(bitcode, in `lib/cbc.<triple>/`) does not provide to ELF code.

## 4. Symbol flow (the core of the design)

Done in `lld/CBC/CBCNative.cpp` (new) from `linkToMemory`, after IR-link and before O2.

### 4.1 Scanning

For each native input, via `object::ObjectFile`/`object::Archive` (symbol table):

* `Def(x)`: global/weak, defined symbols (sections ≠ `SHN_UNDEF`, `STT_FUNC`/`STT_OBJECT`/
  `STT_NOTYPE`/`STT_GNU_IFUNC`/`STT_TLS`).
* `Und(x)`: undefined symbols.
* visibility of each `Def` (`STV_*`).

For archives, use the same fixpoint as the existing bitcode lazy loop (`CBCLink.cpp`, 64 rounds):
start with `U = undefined(composite) ∪ Und(eager native objects)`; extract archive members that
define a symbol in `U`; add the member's `Und`; repeat. Result: the *closure set* of native
members, used **only for analysis**. The real extraction is done by the final `ld.lld`, which
applies the same rules; any difference is a bug in the analysis and is caught by R1/R2 failing at
run time, so add the test in §8 (archive member order).

### 4.2 Rules

| # | Situation | Action |
|---|---|---|
| **R1** | symbol used (declared and referenced) in the CBC composite, and in `∪Def(native)` | It is a **native symbol of the product**: marked `"cbc-native-slot"`, numbered by `CBCNativeTable` and reached with `ld.native #i` (`agents/34`). Any visibility works (`STV_HIDDEN` too). TLS symbols and Android ifuncs are still errors. *(Earlier design: `dlsym` by name, `STV_DEFAULT` required, `-u` and `--export-dynamic-symbol`.)* |
| **R2** | symbol in `∪Und(native)` and **defined as a CBC function** in the composite | Force an N2C stub export: set function attribute `"cbc-export"` on the definition. The writer (`CBCFileWriter`, today: `__cbc_lib_start`, default-visibility externals, address-taken) treats `"cbc-export"` as a fourth criterion. The stub's ELF symbol is `STV_HIDDEN` when the CBC function is not default-visibility (static resolution inside the product is enough), otherwise default. |
| **R3** | symbol in `∪Und(native)` and defined as a CBC **global variable** | **Error** `native object 'x.o' references CBC data 'g'; CBC globals have no ELF address. Pass a pointer, or define 'g' on the native side.` Level 1 (§31 §6) has an image-relative scheme for *compiled* native code; hand-written assembly cannot use it. |
| **R4** | symbol in `∪Und(native)`, no CBC definition | ordinary: resolved by the final link against `-l` libraries / libc. |
| **R5** | `Def(native)` and the composite *defines* the same name | **Error** `'x' is defined both as CBC code (a.c) and in native input b.o` with both locations. Special case: native `Def(main)` in a PIE → `a native 'main' is not supported; CBC provides main via libcbc-main`. Weak native definitions lose silently to a CBC definition; weak CBC definitions (not default-visible) are ignored in favour of native. |
| **R6** | native `STT_TLS` symbol referenced from CBC | **Error**: CBC TLS is emulated (`__emutls_*`); a native TLS symbol has no address CBC can use. |
| **R7** | native `STT_GNU_IFUNC` referenced from CBC | allowed: `dlsym` returns the resolved target (glibc). Add a test; Android's bionic: not supported → error on the aarch64 flavour. |
| **R8** | native input defines `.init_array`/`.ctors` entries | allowed, with the ordering caveat in §7 |

R1/R5 need the composite's declaration/definition sets *before* O2. After O2, unused natives
disappear from the composite; the rules are applied once on the pre-O2 set, then **re-evaluated
post-O2 for R1 only** to shrink `exportDynamic`/`-l` lists (optional).

## 5. Deferred link argument assembly

Resulting final link (DSO), in order:

```
ld.lld -shared -o OUT  wrap.o  [N.o (Level 1)]  <native inputs, original order>
       -L<dirs> -z nodelete --no-as-needed -lcbcengine -lm -ldl -lc [-lgcc] aotDeps…
       --export-dynamic-symbol=<R1 symbols>
```

PIE: `clang -pie -rdynamic -o OUT wrap.o [N.o] <native inputs> -L… -lcbc-main …` (the host clang
driver adds libc and libgcc itself).

Archives: pass `--whole-archive/--no-whole-archive` through as given. `--start-group/--end-group`
and `--as-needed` positions in the original command line are not reproduced (the CBC-mode
`ld.lld` consumes them); document it; the native side is expected to be self-contained.

## 6. AArch64 / Android specifics

* The wrap module sets `branch-target-enforcement` (`CBCWrap.cpp`). A native object without the
  GNU BTI property note makes lld drop the DSO's BTI marking. Add a warning in the deferred link
  wrapper: `native input 'x.o' lacks BTI; the product will not be BTI-guarded`, and let users pass
  `-Wl,-z,force-bti` (forwarded through the clang driver to the deferred link).
* Assembly for Android is assembled with the NDK triple `aarch64-linux-android<api>`; nothing
  changes in the CBC driver (`Linux.cpp`: `CBCMode && Triple.isAndroid()` only affects sysroot
  discovery).
* R7 is unsupported on bionic.

## 7. Constructors and ordering

The wrap's own `.init_array` entry (`__cbc_embed_load`, priority 65535 per `agents/25` §7.3)
loads the CBC image. Native `.init_array` entries from inputs run **by priority** with it:

* before (lower number): must not call CBC (no N2C yet; the stub dereferences the engine);
* after: fine.

Rules: a native constructor that calls a CBC symbol (R2 stub) at default priority 65535 runs in
link order relative to `__cbc_embed_load`, which is not defined. Emit a warning at link time when
a native input both defines `.init_array` and has R2 imports: `native constructor in 'x.o' may run before the CBC image is loaded; give it init_priority > 65535`. Level 1/2 avoid
the problem entirely by never emitting native ctors (§31 §7).

## 8. Tests

`clang/test/Driver/cbc-asm.s` (driver). `lld/test/ELF/cbc-native-input-*.s` (use host `llvm-mc`
objects and `llvm-as` bitcode with the `CBC` module flag): R1 hidden error, R2 export attribute set
(`--cbc-emit` + check stub list via a debug flag `--cbc-print-exports`), R3, R5, mixed archive
error, archive order, script-dropped `libc_nonshared`. End-to-end in `cbc-stdlib-tests/native/`
(run on x86-64 and, with `run-android.sh`, on the arm64 device):

1. `asm_add.S` called from CBC C (`main`); PIE and `-shared` + launcher.
2. CBC function called back from asm through R2 (`call cbc_cb@PLT`), including > 6 arguments and a
   `double` argument (follows `abi-parity/` conventions).
3. Native `libfoo.a` positional and via `-lfoo -L.`.
4. R1 with `-fvisibility=hidden` default and `.hidden` asm: expect the error text.

## 9. Optional extensions (not in the first landing)

* **Hidden-symbol thunks.** For R1 with a hidden native function, synthesize in the wrap module a
  default-visibility `__cbc_native.<sym>` function whose body is a tail jump to `<sym>`, and
  declare the CBC call site against that name. Data symbols cannot use this (no thunk).
* **Native symbol table** instead of `dlsym` (engine change): the wrap emits
  `{name, address}` pairs and the engine resolves natives from it first. Removes the
  dynsym-pollution cost of `STV_DEFAULT` natives. Needs an engine change; list under
  `agents/13`-style accepted changes if wanted.

## 10. File-level change list

| File | Change |
|---|---|
| `lld/ELF/Driver.cpp` | classification (§3.1); record `cbcNativeItems`; stop silent drops except `fromScript` |
| `lld/ELF/Config.h`, `Driver.h` | `cbcNativeItems` |
| `lld/include/lld/CBC/CBCLink.h`, `lld/CBC/CBCLink.cpp` | request/result fields; call `analyzeNativeInputs` before O2 |
| `lld/CBC/CBCNative.cpp` (new), `lld/CBC/CMakeLists.txt` | scanning + rules R1–R8 |
| `lld/CBC/CBCWrap.cpp` | argv assembly (§5) |
| `lld/Common/DeferredNativeLink.*` | list of temp files to remove |
| `llvm/lib/Target/CBC/CBCFileWriter.cpp` | `"cbc-export"` attribute as export criterion |
| `clang/lib/Driver/ToolChains/CBC.cpp` | none required; PIC hint via deferred-link wrapper |
| `clang/test/Driver/cbc-asm.s`, `lld/test/ELF/cbc-native-input-*`, `cbc-stdlib-tests/native/` | tests |

## 11. Open questions

1. Is the `STV_DEFAULT` requirement for R1 acceptable, or should the thunk (§9) be mandatory? The
   thunk costs a few bytes per native function and removes the failure mode; recommended if the
   hidden-symbol error shows up in real asm.
2. ~~Does the C2I universal stub accept an R2 call with stack arguments?~~ **Answered (2026-12-02):**
   yes on x86-64 and on arm64 (`cbc-stdlib-tests/native/asm_add.S` calls a hidden CBC function with 10
   integer arguments; 4 resp. 2 of them are on the stack). An earlier "bus error on arm64" was a bug of the
   test assembly (outgoing arguments written over the saved frame record), not of the stub.

## 12. Implementation status

Implemented (x86-64 verified; `cbc-stdlib-tests/native/run.sh`, `clang/test/Driver/cbc-asm.s`):

* Classification (§3.1): positional/whole-archive ET_REL objects and user archives of ET_REL members
  (positional or `-l`) are recorded in `LinkerDriver::cbcNativeItems` (`lld/ELF/Driver.cpp`,
  `classifyCBCArchive`); archives mixing bitcode and ET_REL are an error; script-reached and
  launcher-host (`-lc`, `-lm`, …) or sysroot archives are still dropped.
* `lld/CBC/CBCNative.cpp`: scanning with `llvm::object`, archive closure fixpoint, rules R1 (hidden
  error), R2 (`"cbc-export"` function attribute; `CBCCompiledMethod::ForceExport` makes the writer
  emit an N2C stub, hidden unless default-visible), R3, R5 (strong/strong error, native `main`,
  weak CBC definition replaced by the native one), R6, R7 (Android only), R8 (warning).
* Deferred link argv: `nativeForward` right after the wrap object, original order, with
  `--whole-archive` markers; each R1 symbol adds `-u sym` (CBC reaches natives by `dlsym`, so no ELF
  relocation would pull an archive member) and, for the DSO, `--export-dynamic-symbol`.
* Verified by run: `asm_call_cb` calls a hidden CBC function with 10 integer arguments (stack arguments on
  both targets), so **open question 2 is answered: stack-argument N2C works** on x86-64 and arm64.

Also implemented in the second pass:

* `-lc` (not on Android) and the host compiler runtime (`clang --print-libgcc-file-name` of the
  sibling clang, only if the file exists) appended to the deferred DSO link when native inputs exist;
  the PIE link gets both from the clang driver.
* AArch64: warning when an extracted native member lacks the BTI GNU property
  (`-Wl,-z,force-bti` is passed through by the driver).
* PIC hint: the deferred DSO link's stderr is captured; on `recompile with -fPIC` a note is added.
* `--cbc-print-exports` (lists every N2C stub candidate); R1 re-evaluated after O2 so only still
  referenced native symbols produce `-u`/`--export-dynamic-symbol`.
* Tests: `lld/test/ELF/cbc-native-input.s` (R1, R3, R2 export listing), `cbc-stdlib-tests/native/run.sh`
  (PIC hint, `__int128` libcall in native C, shared builtins), and a native-inputs section in
  `run-android.sh` (arm64 device: assembly with an N2C callback, native object).

Android note: a first version of the AArch64 test assembly passed stack arguments at `[sp]` of a frame
whose saved `x29`/`x30` were stored at `[sp]` too; the callback then returned into garbage (`pc = 0xa`,
`x29 = 9`) and looked like an engine bug. With the frame record at the top of the frame and the outgoing
arguments below it, 10-argument callbacks work (`asm_add.S`, `run-android.sh`).

Not done: hidden-symbol thunks (§9), by decision.
