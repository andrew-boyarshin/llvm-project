# 24 — The CBC link in lld

Specifies how a CBC program is linked: `ld.lld --cbc` (a mode of the ELF driver) resolves the inputs, the shared emit library `lld/CBC` links the bitcode, optimizes it as a whole program and writes the `.cbc` image, and the wrap turns the image into a host ELF (shared library or PIE executable). Covers input classification, libraries and search paths, linker-script handling, the verdict for every linker option and how options reach the deferred native link, version scripts, dead-code elimination, internalization, identical-code folding, the clang link job and the tests. It does not specify the wrap itself, the trampolines and the engine-side loading (`25`), the per-function native/bytecode choice (`31`), native inputs and the native symbol table (`30`), the `.cbc` format (`03`), nor the postponed phase-2 relocatable design (`10` §Appendix A).

Related: `25-cbc-native-libraries.md` (the wrap), `30-native-inputs-and-asm.md` (native inputs, symbol flow), `31-native-functions.md` (partition, mode lists), `26-cbc-as-native-flavor.md` (host triple plus `-fcbc`), `09-clang.md` (driver), `39-cjmp-engine-size.md` (size effect of the link options), `10-linker-and-runtime.md` (runtime libraries, startup).

## 1. Overview

### 1.1 What `ld.lld --cbc` produces

The user-visible command is `clang --target=<host triple> -fcbc -o <product> …` (`26`). Clang runs `ld.lld --cbc` (§2). The result is **always a host ELF**:

* `-shared` (or an output name ending in `.so`, with a warning): a shared library that embeds the CBC image and registers it when loaded;
* otherwise a PIE executable, which requires a `main` function (`error: CBC: executable output requires a main function; use -shared for a library`). On Android only shared products are accepted (clang: `err_drv_cbc_android_shared_only`).

A standalone `.cbc` output (`-o x.cbc`) is an error (`CBC: standalone .cbc output is not supported`); `--cbc-emit=<file>` writes the image next to the product for inspection, and `--cbc-host-only` (shared products) leaves the image out of the ELF so that the application registers it (`engine_add_cbc_buffer`, `25`). There is no `cbc-ld` binary and no `.cbc`-writing link mode; `llvm/tools/cbc-ld/` only builds and installs the runtime bitcode (`crt-cbc.bc`, `cbc_can_catch_stub.bc`, the compat headers, the native `libcbc-main.a`) per flavour (`14` §9.1).

A CBC product is made by **two links**. `ld.lld --cbc` reads bitcode, builds the image and generates the wrap object (plus the natively compiled part of the program, `31`); the **deferred native link** then links the wrap object, the native part and the native inputs into the ELF (`lld/CBC/CBCWrap.cpp`, `emitSharedWrap` / `emitExecutableWrap`). `lld/Common/DriverDispatcher.cpp` runs it after the CBC link's context is destroyed: a shared product re-enters the ordinary ELF driver in-process with a hand-assembled `ld.lld -shared …` command line (`lld/Common/DeferredNativeLink.cpp`); an executable runs the host `clang` that sits next to `ld.lld` (`-pie … -lcbc-main`). Temporary objects (wrap object, generated native objects, version script) are removed afterwards. A failed link of native input objects that are not position independent prints a note (`30`).

### 1.2 Two layers: ELF resolves, `lld/CBC` emits

Native-library lookup is not a common lld service: GNU `INPUT()` scripts live in ELF, Darwin `.tbd`/`.dylib` re-exports in Mach-O, `lld/Common` is only diagnostics, memory and flavour dispatch. CBC therefore splits in two:

```
  ld.lld --cbc                       ELF driver: -L/-l, INPUT/GROUP scripts, SharedFile,
      │                              BitcodeFile, option parsing, verdict table
      │  CBCLinkRequest (bitcode buffers, opaque aotDeps tokens, option-derived fields)
      ▼
  lld/CBC (library lldCBC)           IR link, whole-program pipeline, partition, CBC codegen
      │  CBCLinkResult (image bytes, exports, native symbols, deferred-link inputs)
      ▼
  wrap + deferred native link        host ELF
```

* **Why a mode of the ELF driver and not a fifth flavour.** The parser that implements `INPUT()`, `GROUP()`, `AS_NEEDED()`, `INCLUDE()`, `SEARCH_DIR()` is `lld/ELF/ScriptParser.cpp`, and the dispatch that treats a file of unknown magic as a script is `LinkerDriver::addFile`. `LinkerScript.h` is not a reusable library (it includes `Config.h`, `InputSection.h`, `Writer.h`; every method takes `lld::elf::Ctx &`). A flavour on the wasm-ld precedent would have to duplicate the script graph or include ELF headers and become ELF lld in all but name. Linux CBC is therefore selected by `--cbc` and runs inside `lld::elf::link`; the process is `ld.lld`.
* **`lld/CBC` is a static library** (`lldCBC`, linked into the ELF driver), not a flavour and not part of `lld/Common` (which would link the CBC target into COFF and wasm). It does not include `lld/ELF` headers; the API is `CBCLinkRequest` in `lld/include/lld/CBC/CBCLink.h`. Diagnostics go through the Common `ErrorHandler`.
* **No triple is baked in.** The request carries the triple of the first bitcode module; every module must agree (`error: bitcode triple mismatch`). The CBC target is looked up by name (`TargetRegistry` target `"cbc"`) and **never** from the module triple: the module triple is a host triple (`x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-android`, `26`), which would select the native backend.
* **Mach-O / iOS is out of scope.** A Darwin driver would be a separate mode of `ld64.lld` with its own option (`.tbd`/`.dylib` re-exports play the role of `INPUT(-ltinfo)`), the same `CBCLinkRequest`, and its own policy for which dylibs are launcher-provided. No ELF `LinkerScript` is involved and no Mach-O parser on Linux.

### 1.3 Source map

| File | Role |
|---|---|
| `lld/ELF/Options.td`, `Config.h` | `--cbc` and the `--cbc-*` options (§5.1); `ctx.arg.cbc*` |
| `lld/ELF/Driver.cpp` | classification of inputs (`addFile`, `classifyCBCArchive`, `loadFiles`), `makeCBCRequest`, the per-option loop, the CBC branch of `LinkerDriver::link` (before `compileBitcodeFiles` and `Writer`), `-Map` of the image, the `--no-undefined` data |
| `lld/ELF/DriverUtils.cpp` | `searchLibraryBaseName`: `.so` before `.a` even with `-Bstatic` in CBC mode |
| `lld/ELF/CBCOptions.{h,cpp}` | the verdict table (§5.2) |
| `lld/ELF/VersionScriptMatcher.{h,cpp}` | lld's version-script classifier as a library, `emitVersionScript` (§6) |
| `lld/ELF/InputFiles.cpp` | dependent libraries (§3.5) |
| `lld/CBC/CBCLink.cpp` | the emit pipeline (§4) |
| `lld/CBC/CBCGC.{h,cpp}` | dead-code elimination (§7) |
| `lld/CBC/CBCPartition.cpp`, `CBCNative.{h,cpp}` | native/bytecode partition, native inputs (`31`, `30`) |
| `lld/CBC/CBCWrap.cpp`, `lld/Common/DeferredNativeLink.cpp`, `DriverDispatcher.cpp` | wrap, deferred link (§5.3) |
| `clang/lib/Driver/ToolChains/CBC.cpp` | the link job (§2) |
| `llvm/lib/Target/CBC/CBCFileWriter.cpp` | image writer, identical-code folding (§9) |

## 2. The clang driver

With `-fcbc` the `Linux` toolchain builds `tools::cbc::Linker` (`clang/lib/Driver/ToolChains/CBC.cpp`, `Linker::ConstructJob`) and `getDefaultLinker()` is `ld.lld`. The job is a **short explicit argv**. It does not call `gnutools::Linker::ConstructJob`: that injects `crt1.o`, `crti.o`, `-dynamic-linker`, `-z relro`, `-lc` and libgcc, which are ELF-executable concerns and would trip §3.4. If a later clang change starts injecting GNU flags, drop them in `ConstructJob`; CBC mode does not learn to honour them.

Order of the argv:

1. `--cbc` first (so the ELF option parser selects CBC mode), `-shared` if requested, `-o <output>`.
2. Android only: `--cbc-host-builtins=<NDK libclang_rt.builtins-aarch64-android.a>` (the compiler runtime for natively compiled code, `30`; on glibc the host link finds libgcc itself).
3. `-Rcbc-native` → `--cbc-native-remarks`, `-Wno-cbc-native-hot` → `--no-cbc-warn-native-hot`, `-fcbc-fallback=` → `--cbc-fallback=`, `-fcbc-mode-list=` → `--cbc-mode-list=` (`31`).
4. `--crt <prefix>/lib/cbc.<host triple>/crt-cbc.bc` (linked whole, first), `--no-native-validation`, and `-u __emutls_get_address` (emulated TLS calls appear in code generation, after the archive members were chosen).
5. `-L <prefix>/lib/cbc.<host triple>` (**first**: `-lc++` must find the bitcode `libc++.a` before any host `libc++.so`), `-L …/native` (`libcbc-main.a` for the executable wrap's host link; never `-lcbc-main` on the `--cbc` argv, that would look for bitcode), `-L $CANGJIE_HOME/tools/lib`, `-L $CANGJIE_HOME/runtime/lib/<linux_x86_64_cjnative | linux_aarch64_cjnative | linux_android_aarch64_cjnative>` (the SDK's `libcbcengine.so` wins over a user `-L`), then the user's `-L`, then the toolchain's host paths (`AddFilePathLibArgs`: `/usr/lib`, multiarch, sysroot), so that `-lncurses` finds the host `libncurses.so`. A missing `CANGJIE_HOME` is a driver error.
6. Linker options that the clang driver owns (rule: an option that has a verdict F/FI/I is forwarded and claimed so that clang does not warn "argument unused"): `-z <kw>` as is, `-rdynamic` as `--export-dynamic`, `-s`, `-u <sym>`. `-Wl,…` and `-Xlinker` values arrive through `AddLinkerInputs` as before.
7. Inputs (`AddLinkerInputs`), then `-lc++ -lc++abi` (or the `cbc_can_catch_stub.bc` when no C++ standard library is linked), then `<resource-dir>/lib/cbc.<host triple>/libclang_rt.builtins.a`. It does **not** add `-lc -lm -ldl`: those are provided by the host ELF that carries the image (§3.6).

Driver rules for options that cannot work:

| clang option | Behaviour |
|---|---|
| `-static`, `-static-pie` | error `unsupported option` (a CBC product is dynamic: the engine is a shared library) |
| `-fuse-ld=<x>` | error unless `<x>` is `lld`/`ld.lld` (the CBC link is `ld.lld`) |
| `-no-pie` | executable: `unsupported option` (the wrap is always PIE); `-pie` is accepted silently. Shared product: both keep clang's "argument unused" warning |
| `-nostdlib`, `-nodefaultlibs` | no change needed: the driver already leaves out libc++/libc++abi and still adds the crt and the builtins it must have |
| `-fvisibility=*`, `-ffunction-sections`, `-fdata-sections` | compile options. GC of the native part needs `-ffunction-sections` on the *native* inputs |

The remaining unrecognized `ld.lld` flags from `-Wl,` go through the verdict table (§5.2).

## 3. Resolving inputs (ELF side)

### 3.1 Classification

`LinkerDriver::addFile` branches on `identify_magic`; CBC mode tightens the branches:

| Magic / shape | CBC mode |
|---|---|
| bitcode | `BitcodeFile`; this is the program. Must carry the `!"CBC"` module flag (else `was not compiled with -fcbc`); without `--cbc`, CBC-flagged bitcode is refused (`CBC bitcode '…' cannot be linked without --cbc`) |
| archive | members that are bitcode become lazy `BitcodeFile`s; ELF members of such an archive are skipped silently. An archive whose members are all host ELF objects is a **native input** (`classifyCBCArchive`, `30` §3.1) unless a script brought it in (`libc_nonshared.a`: dropped) or it is a system static library reached by `-l` (`libc.a`, …, anything under `--sysroot`: dropped); an archive that mixes bitcode and ELF members is an error |
| `elf_shared_object` | `SharedFile`: native provider for `aotDeps`; never IR-linked |
| unknown | linker script (§3.3) |
| `elf_relocatable` | a positional user `.o` is a **native input** (forwarded to the deferred link in command-line order, `30`); one that a script or `-l` drags in is dropped silently (§3.4) |
| `--format=binary` | error (`CBC links LLVM bitcode, not binary inputs`) |

All bitcode triples must agree; the link does not special-case a particular host.

### 3.2 Libraries and search order

`searchLibraryBaseName` tries `libNAME.so` before `libNAME.a` in each search directory, and in CBC mode **`-Bstatic`/`-static` does not disable the `.so` search**: native libraries are always DSOs (or scripts pointing to them). The first `-Bstatic`/`-Bdynamic`/`-static` warns once (`-static/-Bstatic ignored in --cbc mode`). Consequences:

* the CBC library directory is first on the line, so `-lc++` binds the bitcode `libc++.a` (that directory has no `libc++.so`); do not invert the `.so`/`.a` preference globally;
* `-lncurses` finds nothing in the CBC directory and binds the host `libncurses.so` (a script, §3.3);
* `-lm` binds the host `libm.so` (a script naming `libm.so.6`), whose SONAME stem `m` is a launcher library and is omitted from `aotDeps` (§3.6);
* `-l:libfoo.so.6` searches the file name as given (unchanged);
* an extra `-L` placed before the CBC directories can make `-lfoo` bind a host DSO although a CBC `.a` exists later on the path (the same footgun as GNU ld).

A `-l` that is not found at all is not an error: its bare name becomes an `aotDeps` token (§3.6), unless the launcher provides it (`c m pthread dl rt gcc gcc_s resolv`).

### 3.3 Linker scripts

On glibc Debian/Ubuntu the libraries C programs pass are scripts:

| User flag | File found | Contents |
|---|---|---|
| `-lncurses` | `libncurses.so` | `INPUT(libncurses.so.6 -ltinfo)` |
| `-lm` | `libm.so` | `OUTPUT_FORMAT(…)` + `GROUP ( libm.so.6 AS_NEEDED ( libmvec.so.1 ) )` |
| `-lc` | `libc.so` | `GROUP ( libc.so.6 libc_nonshared.a AS_NEEDED ( ld-linux-x86-64.so.2 ) )` |

`dlopen("libncurses.so")` fails on such a file, so the link must expand the script to the real DSOs and record their SONAMEs. ELF lld already does this: `libncurses.so.6` becomes a `SharedFile` with its `DT_SONAME`, `-ltinfo` is resolved through `addLibrary` to `libtinfo.so` (script or DSO) and a second `SharedFile`. CBC mode reuses that path unchanged and then does not write an ELF output; both SONAMEs end up in `aotDeps` (§3.6).

The full `readLinkerScriptStmt` runs; CBC mode has no second parser and no new dialect.

| Command | Action |
|---|---|
| `INPUT`, `GROUP`, `AS_NEEDED`, `INCLUDE`, `SEARCH_DIR` | required: pull files, group ids, `isNeeded` (§3.6), nested scripts, search paths |
| `OUTPUT_FORMAT`, `OUTPUT_ARCH`, `TARGET`, `OUTPUT` | parsed, ignored (`-o` is always given) |
| `ENTRY`, `EXTERN` | ignored (the entry is synthesized in IR) |
| `SECTIONS`, `MEMORY`, `PHDRS`, `INSERT`, `OVERWRITE_SECTIONS`, `REGION_ALIAS`, `VERSION`, `NOCROSSREFS`, assignments | parsed into `ctx.script`, never evaluated; no error |

`-T`/`--script` as an option is a W verdict (§5.6). Do not add `--oformat=cbc` or guess CBC mode from a `.cbc` output name: `--oformat` already means ELF vs binary and collides with `OUTPUT_FORMAT(elf64-x86-64)` inside DSO scripts, and a mistaken native link with `-o foo.cbc` must not silently change mode.

### 3.4 Host relocatable files that scripts drag in

`libc_nonshared.a` (from `libc.so`'s `GROUP`) is an archive of **ELF `ET_REL`** objects. A native link needs them; the CBC link must not ingest them. `LinkerDriver::fromScript` (set around `ScriptParser::addFile`/`addLibrary`) and `withLOption` mark such files, and `loadFiles` for `LoadJob::Archive` instantiates only bitcode members in CBC mode (skipping ELF members silently, the opposite polarity of ELF lld's "neither ET_REL nor bitcode" warning). The dynamic linker (`ld-linux-*.so.2`) becomes a `SharedFile` and is not recorded (§3.6).

### 3.5 Dependent libraries

`#pragma comment(lib, "z")` and `.deplibs` sections are honoured: each dependent library goes through `addLibrary` like a command-line `-l` and becomes a bitcode archive, a native stem or a `DT_NEEDED` entry. Exceptions and switches:

* the host runtime libraries (`cbcIsHostRuntimeLib`: `c m dl pthread rt gcc gcc_s resolv`) are skipped (`InputFiles.cpp`): the toolchain's own `libc++abi.a` carries `#pragma comment(lib, "pthread")`, the wrap satisfies libc/libm/libdl itself, and Android has no libpthread (without the exception the link fails with "unable to find library from dependent library specifier: pthread");
* `--no-dependent-libraries` turns the mechanism off (the option has verdict I).

### 3.6 `aotDeps`: the native libraries of the product

The engine reads the header field `aotDeps`, a pool string of `:`-separated tokens (`ReadDependencies`, `cbc-engine/src/engine/engine.cpp`). For each token it `dlopen`s the token **as a SONAME** (as is), and if that fails the **platform-decorated stem** (`lib` + token + `.so`/`.dylib`/`.dll`); there is no `.so.N` version guessing. The launcher executable is searched first, so libc, libm and libpthread symbols resolve without being listed. Stem tokens remain accepted so that older `.cbc` files load, but a stem opens a script-named library only when an ELF or symlink of that name exists; a SONAME opens it always, which is why the Linux link writes SONAMEs.

`makeCBCRequest` fills `CBCLinkRequest::aotDeps` (opaque to the emit layer) and `aotDepPaths`:

1. every `SharedFile` of `ctx.sharedFiles` that **`isNeeded`** (library under `AS_NEEDED` that nothing used stays out: no `libmvec` from `libm.so`), in first-seen (INPUT) order, deduplicated by SONAME;
2. the token is the `DT_SONAME` (the file's basename if empty), recorded **verbatim** (`libSDL2-2.0.so.0`, `libLLVM.so.21.1`, `libtinfo.so.6`);
3. a classifier derives a stem only to filter: strip a leading `lib`, strip `.so` and trailing `.<digits>` components; a name that does not match `lib*.so[.N]*` (the dynamic linker, any non-`lib*` DSO) is not recorded, and neither is a stem in the launcher set `c m pthread dl rt gcc gcc_s resolv`;
4. then the unresolved `-l` stems (`cbcNativeStems`), with an empty path.

`-lncurses` therefore yields `libncurses.so.6:libtinfo.so.6`; bitcode `-l` archives never appear. The tokens are joined with `:` into the named metadata `cbc.aotDeps` of the composite module and written by `CBCAsmPrinter` as the header string; an empty list omits the metadata (header `aotDeps = -1`). `aotDepPaths` holds, per token, the path of the shared library it came from: the **deferred link names the file** (`appendAotDeps`: path if known, else `-l:<soname>` for `lib*.so*` names, else `-l <stem>`), because a library's SONAME need not be its file name (`libsa.so` with `DT_SONAME libsa_t.so.7`); `DT_NEEDED` of the product records the SONAME.

The soname of an input CBC library matters downstream: a CBC library that is linked into another CBC product must have the soname its consumers record (§5.5.1).

## 4. The emit pipeline (`lld/CBC`)

### 4.1 Request and result

`lld::cbc::linkToMemory(const CBCLinkRequest &, CBCLinkResult &)` is the entry (`lld/include/lld/CBC/CBCLink.h`). The ELF driver fills the request in the CBC branch of `LinkerDriver::link`, after `createFiles`/`parseFiles` and **before** `compileBitcodeFiles`; `addReservedSymbols`, `scanVersionScript`, ELF LTO, `Writer`, ICF, thunks, `MarkLive` and `MapFile` never run on this path. Request fields: the whole modules (the crt first, then positional and `--whole-archive` bitcode), the bitcode archives for lazy extraction, `aotDeps` / `aotDepPaths`, the native inputs (`30`), the mode lists (`31` §2.3), and the option-derived fields named in the sections below (`isLocalByVersionScript`, `deferredVersionScript`, `deferredArgs`, `excludeLibs`, `isDynamicListed`, `wrapNames`, `defsyms`, `isKnownExternal`, `gcSections`/`gcRoots`/`printGcSections`, `internalize`/`internalizePreserve`, `icf`, `shortNames`, `forceBti`, and the native-part switches). The result carries the image bytes, the export list (stub candidates, index 0 is `__cbc_lib_start`), the native symbols and the product's native symbol table (`34`), the generated native objects, the ordered native inputs for the deferred link, the version script text, the forwarded options and the data for `-Map`.

### 4.2 Pipeline

| Step | What | Notes |
|---|---|---|
| 1 | Parse and IR-link every whole module (`llvm::Linker::linkInModule`) | each module must carry the CBC flag and the common triple; per module before it is linked: the mode list is applied (`31`), `hideDefinitions` for `--exclude-libs` (§5.5.2), `applyWrap` for `--wrap` (§5.5.7) |
| 2 | Lazy bitcode archives (§4.3) | members are extracted into the same composite |
| 3 | `-u` symbols that no CBC code defines are remembered for the deferred link (§5.5.6); `--defsym` naming a CBC definition is an error | |
| 4 | Version script: hide the definitions it makes local (§6) | |
| 5 | Warn for `__start_<x>` / `__stop_<x>` declarations in use (`-Wcbc-section-ignored`, §7) | a CBC image has no sections |
| 6 | Collect what native inputs reference and define (`collectNativeUndefs`), then `--gc-sections` (§7), then internalization (§8) | in that order |
| 7 | `-Bsymbolic` with `--dynamic-list`: warn for a listed CBC definition (§5.5.3) | |
| 8 | **Native C++ check**: a used declaration whose name starts with `_Z` is `error: native C++ symbol '…' is not supported on CBC`, all of them reported | before the optimizer runs, so without `--gc-sections` a `_Z` declaration that only dead code uses still fails the link; GC removes unused declarations first |
| 9 | Level 2: `cbcClassifyModule` (functions CBC cannot represent become native; skipped with `--cbc-fallback=error`, where the construct is named by `CBCRejectUnsupportedIR`), then level 1: `partitionComposite` splits the natively compiled functions off before any optimization, so nothing is inlined across the boundary; the native module is compiled to a temporary object (`32`, `31`) | the names the native object defines and CBC declares (module-level assembly) join `nativeSymbols` |
| 10 | `analyzeNativeInputs` (`30` §4): symbol flow between CBC code and native inputs; BTI marking (`stubsNeedBti`, `43`) | |
| 11 | `--no-undefined` / `-z defs` check (§5.5.7) | |
| 12 | Module flags `cbc-whole-program`, `cbc-wrap` (all products are wraps), `cbc-short-names`, `cbc-icf`; `cbc.aotDeps` metadata (§3.6); `nounwind` is removed from `__cbc_raise`, `__cbc_nullcheck`, `_Unwind_RaiseException`, `_Unwind_Resume`, `_Unwind_Resume_or_Rethrow` and their call sites (the crt is C, clang marks it `nounwind`, and a C++ `throw` must stay may-unwind or the landing pad is deleted) | |
| 13 | CBC `TargetMachine` (`Reloc::Static`, `CodeModel::Small`, emulated TLS: `thread_local` is `__emutls_get_address`, a CBC image has no TLS segment), data layout from it | built **before** the optimizer so that `TargetIRAnalysis` sees CBC TTI (no vector registers) |
| 14 | `PassBuilder::buildPerModuleDefaultPipeline` at O2 (§4.5) | not `lto::LTO`; the CBC target's pass-builder callbacks append the whole-program passes of `07` at the end |
| 15 | Mark declarations resolved against the product's native part with `cbc-native-slot` (native inputs, `__cbc_nat.*`, `__cbc_shared.*`); the backend numbers the ones still in use (`CBCNativeTable`) | |
| 16 | `pthread_atfork` is rejected (fork handlers are not attached to the N2C stubs) | the other libc names that the older link rejected (`qsort`, `pthread_create`, …) are legal: callbacks go through N2C stubs (`25`) |
| 17 | Code generation to an in-memory object: `addPassesToEmitFile(ObjectFile)`; the CBC object format is the `.cbc` image (`05` §4). Exports, `hasMain` and the image map come back from the target machine | `main` is renamed `__cbc_main` by `SynthesizeEntry` in the emit pipeline |

### 4.3 Bitcode collection and lazy archives

* Positional bitcode, `--whole-archive` members and the crt are linked whole; the crt is first (the ELF driver adds `--crt` through `addFile`, the emit layer does not know the flag).
* **Lazy archives** use a hand-written loop in `lld/CBC` (`Archive` API, not ELF lazy `BitcodeFile`s): collect the used names that are `isDeclarationForLinker` (an `available_externally` function still needs a real definition), extract the members that define them (`Archive::findSym`), link them, repeat until no progress (at most 64 rounds, then `archive extraction did not converge`). Because it runs on IR names, the members extracted after code generation introduces calls (emutls, libcalls) are exactly why the driver passes `-u __emutls_get_address`. Do not change these semantics to ELF's lazy-symbol rule without a side-by-side link of the test suites. The loop uses owned strings: `linkInModule` can erase declarations and invalidate `StringRef`s into the composite.
* DSO contents never enter `llvm::Linker`.
* Empty bitcode input (only DSOs) is `error: no bitcode input`.

### 4.4 Checks, and why link-time validation matters

The engine resolves references lazily, when a method is first prepared, and treats any failure as fatal for the process: a misspelled native symbol in a rarely executed function would crash the program long after start-up. The link therefore front-loads what it can:

* module flag, triple and native C++ checks above; unsupported constructs (`CBCRejectUnsupportedIR`);
* `--no-undefined` / `-z defs`: every used declaration that no CBC code, native input, shared library of the link or host library defines is `error: CBC: undefined symbol: <name>` (§5.5.7); without the option an unknown name is left to the engine's `dlsym` at run time. `--no-native-validation` (which the driver passes) is accepted and ignored, and the dynamic-symbol walk of a general native validation against `aotDeps` libraries is not done by default;
* the structural rules the engine does not verify (signature terms match definitions, liveness entries for all state points, exception-region bounds are boundaries, every `RECORD` typed slot has a flat size, every `ld.fnptr` names a CBC method or a native symbol, and the per-method limits of `01` §12 / `06` §12) belong to the backend and the image writer (`06`, `03`; engine-side counterpart: `cbc_verification.md` of the engine repository) (not re-verified here). Untyped-slot stores at index 512 and above are valid with E1.

### 4.5 Whole-program optimization and `-mllvm` knobs

The optimizer is the stock per-module default pipeline on the merged module, O2 by default. lld's `-mllvm <opt>` / `-mllvm=<opt>` (clang: `-Wl,-mllvm=<opt>`) reaches LLVM `cl::opt`s in the link process; the table lists the ones that exist (all `cl::Hidden`; the effect of the first three on size is measured in `39` §10).

| Option | Default | Meaning |
|---|---|---|
| `-cbc-opt-level=<1\|2\|3>` | 2 | optimization level of the whole-program pipeline (`OptimizationLevel::O1/O2/O3`) |
| `-cbc-merge-functions` | off | run LLVM `MergeFunctions` in the pipeline (`PipelineTuningOptions::MergeFunctions`). It changes function address identity |
| `-cbc-save-module=<file>` | off | write the merged module after the pipeline and before CBC code generation as textual IR |
| `-inline-threshold=<n>`, `-inline-instr-cost=<n>` (stock LLVM) | LLVM's | inliner settings; the whole-program link inlines more than native ThinLTO (`39` §10) |
| `-cbc-mov-zero-reg` | on | `mov d, 0` as a move from the zero register (2 bytes instead of 3) |
| `-cbc-fold-constants` | on | one copy in the data image for local or hidden `unnamed_addr` constants with identical initializers |
| `-cbc-image-chain` | on | fix up the data image's pointers by walking a chain through their slots instead of storing every function address from code (`44`) |
| `-cbc-init-group-targets` | off | order the stores of `__cbc_image_init` by target function so that one `ld.fnptr` serves every slot with the same function |
| `-cbc-ret-no-fill` | on | do not zero the result registers that carry nothing before a return (`RET` names the registers it returns) |
| `-cbc-name-operand-bytes=<3\|4\|5>` | 0 | width of the callee-name operand of `call.c` / `ld.fnptr`; 0 picks the narrowest width that fits the image |
| `-cbc-print-globals=<file>`, `-cbc-print-instructions=<file>`, `-cbc-print-opcode-stats=<file>` | off | dumps for the size reviews (`39` Appendix A) |

`-mllvm` itself has verdict N (it is not forwarded to the deferred link, §5.2); a knob applies to the CBC link only.

## 5. Options

### 5.1 CBC-specific options of `ld.lld --cbc`

| Option | Default | Meaning |
|---|---|---|
| `--cbc` | — | CBC mode. Must come first on the clang-built line; `--crt` and `--no-native-validation` without it are errors |
| `--crt=<file>` | — | bitcode runtime, linked whole, first |
| `--no-native-validation` | accepted, ignored | kept because the driver passes it (§4.4) |
| `-shared` / none | executable | the product kind (§1.1) |
| `--cbc-host-only` | off | shared products: do not embed the image (`25`) |
| `--cbc-emit=<file>` | off | also write the image to `<file>` |
| `--cbc-mode-list=<file>` (repeatable) | none | assign native / bytecode / auto mode to functions (`31` §2.3) |
| `--cbc-fallback=native\|error` | `native` | functions CBC cannot represent: compile natively, or reject (`32`) |
| `--cbc-native-clone=none\|internal` | `internal` | clone internal callees of native functions into the native part (`31`) |
| `--cbc-host-builtins=<archive>` | host clang's, searched next to `ld.lld` | compiler-rt builtins linked with natively compiled code |
| `--cbc-print-partition`, `--cbc-native-remarks`, `--no-cbc-warn-native-hot` | off / off / warn | diagnostics of the partition (`31`) |
| `--cbc-short-names` | off | local methods get short tokens as names in the image; exported names are kept (`40`) |
| `--cbc-internalize` / `--no-cbc-internalize` | on | §8 |
| `--cbc-print-exports`, `--cbc-print-natives`, `--cbc-print-deferred-link` | off | print the stub candidates (`cbc-export: <name> default|hidden [address-taken]`), the native symbol table (`34`), the argv of the deferred link |
| `--cbc-save-native=<prefix>` | off | write the native part as `<prefix>.ll` and `<prefix>.o` |
| `--cbc-check-options` | — | list the lld options that have no verdict (§5.2); a lit test requires the list to be empty |

The `--cbc-*`, `lto*`, `thinlto*`, `plugin*`, `opt-remarks*` and `bp-*` families are silent in the verdict table. `--gc-sections`, `--icf=`, `-Map`, `--version-script` and the rest are the ordinary lld options with the meanings of §5.5–§9.

### 5.2 One verdict per option

Every option of `lld/ELF/Options.td` has a verdict in CBC mode, in one table (`lld/ELF/CBCOptions.cpp`). An option that is not listed is a warning, so **no option is silently dropped** unless its verdict is N, and `--cbc-check-options` plus `cbc-options.ll` fail when a new lld option has none.

| Verdict | Meaning | Diagnostic |
|---|---|---|
| **F** forward | passed unchanged to the deferred native link | none |
| **I** image | consumed by the CBC link (a request field) | none |
| **B** both | consumed by the CBC link and forwarded | none |
| **N** not applicable | no meaning for a CBC product (other targets, ELF LTO, tooling) | silent |
| **W** unsupported, warn | has a meaning we do not provide | `warning: --cbc: <opt> is not supported (<reason>)` |
| **X** unsupported, error | the product would be wrong | `error: --cbc: <opt> cannot be used (<reason>)` |

`--fatal-warnings` turns W into errors. The verdicts are per option in `CBCOptions.cpp`; the driver loop makes two special cases: `-soname` for an executable warns (`has no meaning for an executable`), `-z delete` is not forwarded (the host ELF must stay loaded; warning).

### 5.3 Forwarding and the deferred link

The driver walks `args` once, in order. For every `Arg` with verdict F or B it renders the original spelling (`arg->render`) into `CBCLinkRequest::deferredArgs`; rebuilding options from the ~100 `ctx.arg` fields would be lossy (`-z` values, `-Bsymbolic*` kinds, `--build-id=` styles). The canonical spellings are those of `render` (`--soname libx.so.1`, `--strip-all`, `--build-id=sha1`).

The wrap assembles the deferred command line by hand:

| Part | Source |
|---|---|
| `-shared` (or `clang -pie` plus `-rdynamic` / explicit `--export-dynamic-symbol=__cbc_host`, `…=__cbc_lib_start`), `-o`, the wrap object | fixed |
| the forwarded options (`deferredArgs`), then `-u <sym>` for the `-u` symbols no CBC code defines | §5.3, §5.5.6 |
| `--version-script=<generated>`, `--undefined-version` | when the user gave a script (§6) |
| generated native objects, then native inputs and archives in their original order with `--whole-archive` markers (`nativeForward`) | `30` |
| `-L <dir>` | the search paths of the CBC link |
| `-z nodelete --no-as-needed -lcbcengine -lm -ldl`, then the `aotDeps` (§3.6), then `-lc`, then the host builtins when native code exists | the wrap's own requirements |

Properties of the mechanism:

* The forwarded options come **after** the wrap object and **before** the wrap's own tail, so the wrap's requirements come last and win where options are order-dependent (`--no-as-needed`; `-z nodelete` is idempotent). For the executable wrap every token is passed as `-Xlinker <token>`.
* Everything forwarded is position-insensitive. Position-sensitive options (`--whole-archive`, `-l`, archives, `-Bstatic`/`-Bdynamic`, `--as-needed`) stay in the wrap's own ordering (verdict N or I).
* Never forwarded verbatim: `-o`, `--cbc*`, `-shared`/`-pie`, `--version-script` (regenerated), `-u` (§5.5.6), input files, `-l`/`-L`.
* `-lc` is always linked: the wrap calls `abort` and `dprintf` on a failed engine load, and without libc the NDK's default `--no-undefined` fails.
* The product has `libcbcengine.so`, `libm`, `libdl` in `DT_NEEDED` and `NODELETE` that a native build of the same sources does not; the differential test filters them (§10).
* `--cbc-print-deferred-link` prints the argv (`cbc-deferred-link: ld.lld -shared …`); lit tests check forwarding through it because the engine libraries are not available to them.

### 5.4 What a forwarded option may not break

| User option | Conflict | Resolution |
|---|---|---|
| `-z lazy` / `-z now`, `-z relro`, `-z norelro`, `-z separate-code`, `-z max-page-size` | none: the descriptor and the trampoline table are not written at run time (`__cbc_exported_handles` is `.bss`) | forward |
| `-z nodelete` / `-z delete` | the table must never be unmapped | the wrap's `-z nodelete` is last; `-z delete` warns and is not forwarded |
| `--as-needed` | would drop `libcbcengine.so` if the ELF references nothing from it | verdict N: the wrap's `--no-as-needed` is first-class |
| `--no-undefined` / `-z defs` | the native part's undefined symbols: this is the check that is wanted | forward (and §5.5.7) |
| `--gc-sections` | roots are `__cbc_host`, `__cbc_lib_start`, `.init_array`; the table and trampolines hang off them | forward; the whole suite passes with it on every link (§10) |
| `-s` / `--strip-all` | the engine finds `__cbc_host` through `.dynsym`, which is not stripped | forward |
| `--icf=all` | trampoline entries are in one section (`.cbc.tramp`), so they are not merged; function-pointer identity of native inputs is the user's concern | forward (§9) |

### 5.5 The options one by one

Where an option can act: in the **image** (IR level: definitions, visibility, roots, which libraries are bitcode), in the **native link** (the wrap object, the partition's native part, native inputs, stubs, `DT_NEEDED`, ELF headers) or at **run time** (how a CBC call finds its callee). Two properties of CBC code decide many answers:

1. **CBC to CBC calls are always symbolic.** `ResolveCSymbol` (engine `isa_rewriter.cpp`) looks a name up in the image first; another library's same-named function can never interpose it. An image behaves as if linked with `-Bsymbolic` for its own definitions: `-Bno-symbolic`, or a dynamic list asking for interposition of a CBC function, cannot be honoured.
2. **A CBC function's export is a stub.** A default-visibility CBC definition gets an ELF stub in the wrap; everything the native link does to symbols (`--exclude-libs`, versioning, `-z nodelete`) applies to the stub. The *decision* what is exported is made in the CBC link, by IR visibility (§6 hides what a version script makes local).

#### 5.5.1 `-soname`

Forward (`--soname`), shared products only (an executable warns). The image has none: the engine names the image by the path of the host ELF. It matters because `makeCBCRequest` records an input shared library's soname as `DT_NEEDED` (§3.6), so a CBC library linked into another CBC product must have the soname its consumers expect (versioned `libfoo.so.1` libraries on Linux and Android). Tests: `soname` in `flags_diff.sh`, `soname-chain` in `flags.sh`.

#### 5.5.2 `--exclude-libs`

lld gives the symbols of the named archives (or `ALL`) that the output would export `STV_HIDDEN`. Verdict B: native archives get the forwarded option in the deferred link; for **bitcode archives** the CBC link knows which archive a member comes from because it links the member itself, and `hideDefinitions` gives every external definition with default visibility `hidden` before `linkInModule` (skipping `llvm.*` and `__cbc*`; whole-archive members use `BitcodeFile::archiveName`). Matching is lld's: `ALL` or the archive's file name. It composes with the version-script step (hidden stays hidden). Tests: `exclude-libs-*` in `flags.sh`.

#### 5.5.3 `-Bsymbolic`, `-Bsymbolic-functions`, `-Bsymbolic-non-weak(-functions)`, `-Bno-symbolic`

Forward all five: they change the relocations of the native part and of the native table entries (with `-Bsymbolic` a table entry for a default-visibility native symbol is `R_*_RELATIVE` instead of a preemptible `R_*_64`, so another library's same-named symbol cannot hijack it; this is the remedy for the interposition caveat of `34`). `-Bsymbolic` as the default for table entries was rejected: it changes the native part's semantics for everyone. The image needs nothing (property 1). `-Bsymbolic` combined with a `--dynamic-list` entry that names a CBC definition warns (`'<f>' is listed in --dynamic-list but a CBC definition is always bound symbolically; it cannot be interposed`). Unchanged: `isHostAbiInterposer` (replaceable `operator new/delete`, the Itanium EH ABI and `__emutls_get_address` stubs are hidden on purpose so that the ELF does not interpose libc++/libstdc++ names). Test: `bsymbolic-table-entry`, `bsymbolic-dynamic-list-warning`.

#### 5.5.4 `--dynamic-list`, `--export-dynamic-symbol(-list)`, `--export-dynamic` / `-rdynamic`

lld's semantics: a dynamic list names the symbols that are interposable (with `-Bsymbolic`) and exported from an executable; it never makes a hidden or version-script-local symbol visible (the version script wins). `--export-dynamic-symbol=<glob>` is the same list with one entry.

* Native link: the three list options are forwarded.
* Image: a CBC definition that matches the list is a **root** of dead-code elimination and is never internalized; matching uses `VersionScriptMatcher` over `ctx.arg.dynamicList` (`isDynamicListed`). It does not change IR visibility.
* `--export-dynamic` / `-rdynamic` (verdict I, `request.exportDynamic`): the **executable wrap passes `-rdynamic` only with it**; otherwise it exports exactly `__cbc_host` and `__cbc_lib_start` (the engine resolves both with `dlsym` in an executable) plus the forwarded dynamic list. Safe because every symbol that CBC reaches **by name** from the product itself goes through the native table (`34`): partition natives with plain names (`cbc-native-slot`) and symbols defined by the native part and declared by CBC (module-level assembly, read from the compiled native object); only libc, libm and other libraries are looked up by name. Tests that `dlsym` a symbol of an executable pass `-Wl,--export-dynamic` (`l1_alias_exported.cpp`).
* Test: `dynlist`.

#### 5.5.5 Output-file properties

Forwarded, with no image-level meaning: `-soname`, `-rpath`, `--enable-new-dtags`/`--disable-new-dtags`, `-z relro|norelro|now|lazy|noexecstack|execstack|text|notext|max-page-size=|common-page-size=|separate-code|force-bti|pac-plt|keep-text-section-prefix|origin`, `--build-id[=style]`, `--hash-style=`, `-s`/`--strip-all`, `-S`/`--strip-debug`, `--compress-debug-sections=`, `--pack-dyn-relocs=` (`none|android|relr|android+relr`; applies to the relocations of the host ELF: the wrap table, stubs and native part; the NDK link line uses `relr`, the engine port `android`, `39`), `--use-android-relr-tags`, `--rosegment`, `--relax`, `-Map`, `--print-map`, `--trace*`, `--warn-*`, `--fatal-warnings`, `--sysroot`, `-rpath-link`, `--undefined-version`/`--no-undefined-version`, `--init`/`--fini`, `--gdb-index`, `--retain-symbols-file`, `--discard-*`, `--no-gnu-unique`, and the rest of the F rows of `CBCOptions.cpp`. `-z force-bti` is also consumed by the CBC link (`forceBti`): the product is BTI-guarded whatever its inputs say, so the trampolines keep `bti c` (`43`; the BTI warning of the native-input analysis tells the user to pass it).

`-Map=<file>`: the map of the native link is the deferred link's (the CBC image is one object in it). The CBC link also writes `<file>.cbc`: image size, data image, native-table entries, the `# icf:` line (§9), and every method with its code bytes, largest first (demangled in a comment; short-name tokens after `=`). The sizes come from the AsmPrinter through the target machine (`CBCImageMap`).

#### 5.5.6 `--gc-sections`, `--icf`, `-u`

* `--gc-sections` is B: the CBC link collects the image (§7); the deferred link collects the native part (native inputs compiled with `-ffunction-sections`, the partition's natives). Roots there: `__cbc_host` / `__cbc_lib_start` (the version-script extras), `.init_array`, everything the table references. `--no-gc-sections` is B too.
* `--icf=all|safe` is B (§9); `--icf=none` is forwarded.
* `-u <sym>` (clang `-u`, or `-Wl,-u,<sym>`): an image root (§7) and never internalized. It is forwarded to the deferred link only if **no bitcode defines it** (`forwardUndefined`): clang's `-u __emutls_get_address` names a symbol that only the image defines, and forwarding it would make the native link demand it.

#### 5.5.7 Undefined symbols, `--wrap`, `--defsym`

* `--no-undefined`, `-z defs`, `--allow-shlib-undefined`, `--unresolved-symbols`, `--warn-unresolved-symbols`: forwarded to the deferred link (an undefined symbol of the native part is a link error instead of a `dlopen` failure; needs all libraries on the line, true for the NDK) **and** checked in the CBC link. `Driver.cpp` reads the dynamic symbols of the host libraries (`c m dl pthread rt gcc_s resolv cbcengine`, found in the search paths; glibc's `libc.so` script is followed to the files it names) and the symbols of the link's shared libraries; `CBCLink.cpp` reports every used declaration that nothing defines. `--warn-unresolved-symbols` makes it a warning; `--unresolved-symbols=ignore-all` and `-z undefs` switch it off; if libc or libcbcengine is not found the check is skipped with a warning. Limits: it trusts the host libraries found at link time (a symbol that exists only on an older device is not noticed), and a symbol that only the Cangjie runtime or the application provides must be given on the link line or the check switched off. Tests: `no-undefined-*` in `flags.sh`.
* `--wrap=<sym>` (B): `applyWrap` renames, per module before it is linked, an undefined `sym` to `__wrap_sym` and `__real_sym` to `sym` (as lld does for undefined references; a module that defines `sym` keeps its direct references); the native objects' undefined symbols are mapped the same way before the native-input analysis. A symbol used on both sides applies to both. Data symbols work the same (`wrap-data-symbol`).
* `--defsym` is B; one naming a CBC definition on either side is an error (native references would bind to the stub, CBC calls to the original).

### 5.6 Not applicable, unsupported, refused

| Verdict | Options | Why |
|---|---|---|
| N (silent) | `--be8`, `--fix-cortex-*`, `--toc-optimize`, `--power10-stubs`, `--mips-got-size`, `--cmse-implib`, `--target1/2`, `-EB/-EL`, `--merge-exidx-entries`, … | other architectures |
| N (silent) | `--lto-*`, `--thinlto-*`, `--plugin*`, `--opt-remarks-*`, `--load-pass-plugin`, `--save-temps`, `-mllvm`, `-O`, `--threads`, `--color-diagnostics`, `--reproduce`, `--verbose`, `--version`, … | the CBC link does not use ELF LTO; tooling of the CBC link itself |
| N (silent) | `--as-needed`, `--no-as-needed`, `-Bdynamic`, `-Bstatic`, `-push-state`, `-pop-state`, `-pie`, `-no-pie` | the wrap controls them |
| W | `--emit-relocs`, `--orphan-handling`, `--section-start`, `-Ttext/-Tdata/-Tbss`, `--image-base`, `-T`/`--script`, `--sort-section`, `--oformat`, `--format`, `-n/-N`, `--just-symbols`, `--unique`, `--nostdlib`, `-e`/`--entry`, `--dynamic-linker`, `--undefined-glob`, `--start-lib`/`--end-lib` | no meaning in a CBC image; for the native part they would break the wrap (the entry of a CBC product is its image start function) |
| X | `-r`/`--relocatable` | no CBC relocatable output |

`-static` is rejected by clang (§2); `ld.lld --cbc -static` warns once and is ignored (§3.2).

## 6. Version scripts

`--version-script` (verdict I) has two effects: it decides which CBC definitions the product exports, and it governs the native part.

**The answer is lld's own.** `lld/ELF/VersionScriptMatcher.{h,cpp}` factors the classifier out of `SymbolTable::scanVersionScript`: `VersionScriptMatcher::classify(mangledName)` returns `VER_NDX_LOCAL`, `VER_NDX_GLOBAL` or a named version id. It owns the exact-name map (keyed by mangled name, and by demangled name for `extern "C++"`) and the ordered wildcard list built by `buildVersionWildcards`, the same builder `scanVersionScript` uses, so there is one implementation: exact patterns first (local and non-local), then wildcards in reverse definition order with `*` lowest, first match wins, `extern "C++"` patterns matched on `demangleForVersion(name)` and naming one signature. Demangling happens only when an `extern "C++"` exact pattern exists.

The driver builds the matcher when `ctx.arg.versionDefinitions` has patterns and hands the CBC link a predicate (`isLocalByVersionScript`). The CBC link makes every non-local definition with default visibility that the predicate calls local `hidden` (exempt: `__cbc*`, `llvm.*`), before GC and internalization, so hidden definitions are not roots and a hidden stub is neither exported nor bound by system libraries. This is the guard against over-export (system libraries binding to our symbols). The matching rules differ from a naive implementation in these ways, each of which a differential test pins:

| Script | lld exports | A naive matcher |
|---|---|---|
| `{ global: foo*; local: foobar; *; }` | `foo_a foo_b` (an exact `local:` beats a wildcard `global:`) | also `foobar` |
| `{ local: bar; }` | everything except `bar` | everything |
| `V1 { global: foo_a; local: *; }; V2 { global: baz_*; } V1;` | `foo_a baz_x baz_y` (named nodes count) | everything |
| `{ global: foo_?; local: foo*; bar; }` | `foo_a foo_b` + the non-`foo*` names | extra `bar foobar` |

**The native part gets the script too.** `emitVersionScript` writes the parsed script back as text with the same structure (anonymous or named nodes, `local:` per node, `extern "C++"` blocks, exact names quoted) and adds `__cbc_host` and `__cbc_lib_start` to the first global list (the engine finds both with `dlsym`). The wrap writes it to a temporary file and passes `--version-script=` and `--undefined-version` to the deferred link, so it governs the native inputs' symbols, the partition's natives and the stubs, and the product has the `.gnu.version_d` entries of named nodes. In the `extern "C++"` syntax a name is a quoted string: `extern "C++" { "ns::f(int)"; }`.

Tests: `native/vs_diff.sh` links `vs_diff.cpp` natively and as CBC under ten scripts (the four rows above, a named-node `local: *` in the last node, `extern "C++"` exact, wildcard and `local:`, an empty script) and compares `llvm-nm -D --defined-only`; `lld/test/ELF/cbc-version-script.ll` (five scripts, checked with `--cbc-print-exports`); `native/run.sh` `vs4-*` (a native input's `local:` symbol is not exported, the host symbols are, `V1` is in `llvm-readelf -V`, the library loads and runs, an executable with a script runs).

## 7. Dead-code elimination (`--gc-sections`)

`--gc-sections` works in the CBC link (`lld/CBC/CBCGC.{h,cpp}`, `gcComposite`), off unless given, as in a native link. It runs after the version script has hidden what it makes local and before internalization and the native C++ check, so unused declarations (a `_Z` declaration that only dead code used) disappear before they can fail the link. `--print-gc-sections=<file>` lists the removed definitions (`removing unused definition <name>`).

**Algorithm.** A mark and sweep of the composite, not LLVM's `GlobalDCE` (which treats every external definition as live and does not know tied constructors). Roots:

* `main`;
* every default-visibility, non-local definition (it is exported; an executable wrap with `--export-dynamic` passes `-rdynamic`);
* the names the backend or the entry synthesizer introduces: `__cbc*`, `__emutls*`, `__gcc_*`, `__gxx_*`, `__cxa_*`, `_Unwind_*`, and everything `TargetLibraryInfo` or `RuntimeLibcallsInfo` knows (what LTO keeps too: instruction selection introduces calls to `__divti3` & co. after the optimizer);
* functions marked `cbc-export`;
* `llvm.used` and `llvm.compiler.used` members;
* the constructors and destructors of `llvm.global_ctors` / `llvm.global_dtors`;
* `-u` symbols and `--dynamic-list` / `--export-dynamic-symbol(-list)` names (`isDynamicListed`);
* the symbols native inputs reference: the undefined symbols of the objects and of the archive members that would be extracted (`collectNativeUndefs`).

**Constructors tied to variables.** The third field of an `llvm.global_ctors` entry says "run this constructor only if that variable survived". The rule is the native one: for a variable **in a comdat** the ELF lowering puts the constructor into the comdat group, where `.init_array` is a root, so the constructor always runs (clang puts explicit instantiations in `llvm.used`, too); only a tied variable **without a comdat** gets `SHF_LINK_ORDER`, i.e. the constructor is live exactly when the variable is. `CBCGC.cpp` implements exactly that. Guard: `native/gc_a.cpp` compares the CBC result with a native `--gc-sections` link (a `weak_odr` template static member with a counting constructor that nothing references: `unused=1 used=1 both=1`), and `lld/test/ELF/cbc-gc.ll` covers a tied non-comdat variable (removed with its constructor when unreferenced, kept when referenced), a comdat one (kept), `llvm.used`, `-u`, native references, libcall names and a version script.

**Invariant.** `CBCLowerGlobals` removes `llvm.used`, `llvm.compiler.used` and the tied-variable field of the constructor entries; the comments there say that the link has used the information before. Any elimination or internalization of definitions must therefore run in the link, before partitioning and before `CBCLowerGlobals`, not after.

**`-Wcbc-section-ignored`.** A used declaration named `__start_<x>` or `__stop_<x>` makes the link warn that a CBC image has no sections (a native link defines those symbols); the engine does not use such registration. The loss of the section itself by `used` + `section("name")` is not reported: it is invisible unless something enumerates the section.

**Validation.** The full suite (`run.sh`, `native`, `standalone`, `abi-parity`) passes with `-Wl,--gc-sections` added to every link through a wrapper prefix, and the phone run too. The gain on a libc++ program is a few kilobytes; the engine's gain comes from hidden definitions that nothing reaches (`39`).

Not done: `--gc-sections` of the native part's own functions is the deferred link's job (the flag is forwarded).

## 8. Internalization

`--cbc-internalize` is on by default (`--no-cbc-internalize` turns it off; the last of the two wins). As in an LTO link, a hidden **function** definition that nothing outside the whole-program optimization can name is given internal linkage (and loses its comdat, and gets default visibility) before the optimizer, so that the inliner can inline the last call and delete the out-of-line copy. Only hidden definitions are affected, so a build without `-fvisibility=hidden` and without a version script links as before. The effect on size is at the end of this section.

The preserve set (`CBCLink.cpp`); everything else that is hidden becomes internal. Names are matched after `--wrap` has renamed references:

| Kept external | Why |
|---|---|
| names that native inputs (objects, and the archive members the link would extract) reference | native code calls the stub of the function; internal linkage would drop the stub or leave the native link with an undefined symbol |
| names those native inputs define | a native strong definition replaces a weak or linkonce CBC one (`30` §4.2, rule R5); the rule needs the CBC one external |
| `-u` symbols, `--dynamic-list` / `--export-dynamic-symbol` names, `main`, `llvm.*`, `__cbc*` | roots of the image |
| `llvm.used` and `llvm.compiler.used` members | kept on purpose, possibly looked up by name |
| aliasees of external aliases, ifunc resolvers | reachable under another name |
| functions with a `cbc-mode` attribute (native-mode list) or an explicit section | the partitioner and the section rules name them |
| weak and other interposable definitions that are not `linkonce_odr` | interposable |
| the `--init` and `--fini` symbols | passed by the driver (`internalizePreserve`); `-e` is rejected (W) |

The native-reference row is computed once, together with the roots of `--gc-sections` (`collectNativeUndefs`), because the internalization must know what native code calls before it runs. Test: `lld/test/ELF/cbc-internalize.ll` (the default, both spellings of the option, native references, `--wrap`, `llvm.used`, an alias, `-u`). Verification of the suite with and without `-fvisibility=hidden`, the keels relink and the device run are in `39 §14`.

**Why it is needed.** `lld/CBC/CBCLink.cpp` applies the version script by giving the definitions it makes local *hidden visibility*, then garbage-collects and runs `default<O2>` over the merged module. A hidden external definition cannot be deleted by the optimizer even after every call is inlined, and it does not get the inliner's bonus for the last call of a local function. The native link is a ThinLTO link with the same version script: lld internalizes what the script makes local, so the same function is inlined and deleted, or never emitted. Without internalization the CBC link kept 29 072 out-of-line copies of 4.69 MiB that natively do not exist: functions of the application and of libc++ whose calls were all inlined, or that are used once.

**A vtable slot that the optimizer proved dead** can be `undef` or `poison` in a global initializer after internalization; `writeConstant` in `llvm/lib/Target/CBC/CBCLowerGlobals.cpp` treats it as zero (the image is zero-filled).

**Tests.** `cbc-stdlib-tests/native/run.sh` has `hidden-called-from-native` (a hidden CBC function that native code calls keeps its stub) and `hidden-called-from-native-no-internalize`; `cbc-stdlib-tests/run.sh` passes completely with `-fvisibility=hidden` and with default flags, with no linker option.

**Effect on size** (CJMP engine, `libkeels_android.so`, two links of the same bitcode with the flags of the installed image; measured before the pointer-fixup chain, `07 §5`):

| | without | with internalization |
|---|---:|---:|
| methods | 149 060 | **99 825** |
| code bytes (link map) | 23.24 MiB | 21.04 MiB |
| stripped library | 33.17 MiB | **29.54 MiB** |
| deflate-6 | 10.91 MiB | **10.20 MiB** |
| methods folded by ICF (§9) | 34 278 | 26 298 |

−3.64 MiB raw and −0.7 MiB deflated with no format or engine change: the largest single saving measured. Linking with the option as a default and no flag gave 29.535 MiB and 99 816 methods, nine more than the experiment, which did not yet preserve the hidden functions that native code references (the first row of the table above). The current size of the library is in `39 §2`.

## 9. Identical code folding (`--icf`)

**What is folded.** With `--icf=all` or `--icf=safe` (the two mean the same here, see below) identical **code objects** of the image are stored once. A code object is everything `codeBlock` writes for a method: header, instructions, exception table, GC map. Two methods fold only if all of it is byte-identical; the instruction bytes include the callee operands of `call.c` / `ld.fnptr`, which are string-pool offsets of the callee names (strings are interned), so two calls to the same callee have the same operand. `--icf=none` and the default keep one code object per method.

**Why folding bytes is safe.**

* The interpreter executes the code object and nothing else; the method's identity comes from the function handle (`DynamicFunctionHandle`), which is per definition, not per code. Identical bytes with identical operands do the same thing.
* **Function pointers**: every definition keeps its own export entry and stub (`43`), so two folded functions still have **different addresses**. This is stricter than `--icf=all` in a native link, which lets them share one, and nothing observable changes; one level covers `all` and `safe`. (If a stricter product wants distinct code for address-taken functions, `safe` could skip them at level 2 only.)
* State points and exception regions are positions inside the code and part of the compared bytes.
* `__cbc_lib_start` and `__cbc_image_init.N` are unique by construction (they carry the image's own offsets) and never match.

**Implementation (level 1).** `lld`: `--icf=all|safe` set `CBCLinkRequest::icf` and the module flag `cbc-icf` (`ctx.arg.icf != None`); the options have verdict B, so they are also forwarded to the deferred native link, and a host whose default linker has no `--icf` (GNU ld) rejects that link: put `ld.lld` first in `PATH` or use `-fuse-ld=lld` for the executable wrap's host link. In `buildCBCFile` (`llvm/lib/Target/CBC/CBCFileWriter.cpp`), with `CBCImageInfo::FoldIdentical` the code block of every method is hashed (`xxh3_64bits`) and compared byte by byte with the objects already in the pool that have the same hash (`DenseMap<uint64_t, SmallVector<uint32_t,1>>`: no second copy of the code is kept); the method definition's code offset points at the shared object, and nothing else in the writer depends on code offsets being unique. `-Map` reports `# icf: N methods folded, B bytes` in the `.cbc` header. The engine needs nothing: a function handle is per definition and the rewritten form lives in it. Tools: `cbc-engine/tools/cbc_stats.py` queues a shared code object once (`pending_code_nodes`), so its overlap check does not fire; `extract_cbc.py`/`disasm` should print both names for a shared offset (not re-verified). The engine-build script of `38` passes `-Wl,--icf=all`, as the native build does.

**Size.** On the CJMP-engine image before internalization: 34 278 of 149 060 methods (23 %) were byte-identical copies, 1.98 MiB of 25.43 MiB raw code objects (deflate-6: 8.80 → 8.51 MiB, −0.29), matching the roughly 1.9 MiB that the native `--icf=all` folds in `.text`; the largest groups are 921 × 240 B, 1 035 × 100 B, 2 928 × 33 B, 3 175 × 22 B, 162 × 345 B, and 26 170 duplicates are code objects shorter than 64 bytes (accessors, thunks, empty bodies; not inspected). Raw it is the largest single instruction-side saving, compressed it is small because deflate already removes copies that sit near each other. With internalization the figures are smaller (26 343 methods, 1.18 MiB, `39 §10.3`; the effect of internalization itself is in §8). Because both native and CBC fold about the same, ICF is a precondition for any comparison of "instructions against native text" (`39` §3).

## 10. Tests

| Test | Covers |
|---|---|
| `lld/test/ELF/cbc-options.ll` | the verdict table: forwarding order on the deferred command line (`--cbc-print-deferred-link`), N is silent, W warns with its reason, `--fatal-warnings` makes W an error, `--cbc-check-options` lists nothing, `--no-undefined` policies |
| `cbc-version-script.ll` | §6, through `--cbc-print-exports` |
| `cbc-gc.ll`, `cbc-section-ignored.ll` | §7 |
| `cbc-internalize.ll` | §8 |
| `cbc-short-names.ll` | `--cbc-short-names` and `--icf` under `--cbc` (the map line, a smaller image) |
| `cbc-fallback.ll`, `cbc-mode-decls.ll`, `cbc-native-alias.ll`, `cbc-native-hint.ll`, `cbc-native-hot.ll` | partition and fallback (`31`, `32`) |
| `cbc-native-input.s`, `cbc-native-table.ll`, `cbc-tramp-stride.s` | native inputs, the native table, trampoline stride and `-z force-bti` (`30`, `34`, `43`) |
| `cbc-stdlib-tests/native/flags_diff.sh` | **differential of ELF properties**: one native-only source linked natively (`-fno-cbc`) and as a CBC product with the same flags; compares `SONAME`, `RUNPATH`/`RPATH`, `FLAGS`/`FLAGS_1` (`NOW`), `GNU_RELRO`, `GNU_STACK` flags, `GNU_HASH`, build-id note, `.symtab`, and the strip. One row per option of §5.5.5; the expected differences (§5.3) are filtered, the rest must be equal. It is the test that finds "the build succeeds and the product is not what the build system asked for" |
| `native/flags.sh` | per-option checks: `exclude-libs-*` (bitcode and native archive), `bsymbolic-*`, `soname-chain` (library A with a soname, product B's `DT_NEEDED` is that soname), `dependent-libraries` (with the pragma `libz` is `NEEDED`, with `--no-dependent-libraries` it is not), `wrap-data-symbol`, `no-undefined-*`, `map-of-the-cbc-image`, `clang-pie-and-no-pie` |
| `native/vs_diff.sh`, `native/run.sh` `vs4-*`, `native/gc_a.cpp` | §6, §7 against a native link |
| `cbc-stdlib-tests/run.sh` | the whole suite; also run with `--icf=all`, `-fvisibility=hidden`, and a wrapper prefix that adds `-Wl,--gc-sections` to every link |
| `cbc-stdlib-tests/run-android.sh` | on the phone, with the NDK link line (`--build-id=sha1 --no-rosegment -z noexecstack -z relro -z now --no-undefined --fatal-warnings --pack-dyn-relocs=relr`) added: the product loads and the facts above hold |

Run the lit tests with `build-release/bin/llvm-lit` on `lld/test/ELF/cbc-*`; the shell suites take `PREFIX` (default `build-install-release`) and need `CANGJIE_HOME` for `libcbcengine.so`.

## 11. Open items and potential improvements

| Item | Estimate / reason |
|---|---|
| ICF level 2 (fold through calls): when `a` and `b` are folded, redirect `call.c` operands of `b` to `a` (not `ld.fnptr`: it identifies `b`'s stub), recompute the hash with callee operands replaced by their representative, iterate to a fixed point. The writer has the operand positions (`NameRelocs`, patched before `codeBlock`); with call-by-definition (`03` §19.3) the operand is a definition index and the same canonicalization applies | not measured (level 1 is a lower bound); the first number comes from running it |
| ICF: run-time test that two identical functions whose addresses are compared stay distinct (the design test; not added); stack-trace note (a crash in a folded function names one of the group, as in a native `--icf=all` link) | small |
| ICF: engine cache of rewritten code by code identity, so 23 % fewer methods are rewritten and kept in memory at run time | optional, engine side |
| ICF: check that nothing keys on the code offset being unique (a debugger table of the Cangjie tooling); the engine does not | before the first run on a shared image |
| Internalization does not consult the runtime-libcall name list that `--gc-sections` uses as roots; a hidden definition of a libcall that only code generation will call could be internalized and deleted if nothing references it before the optimizer | check with a hidden `__divti3`-style definition; archive members are extracted only on a prior reference, which makes it unlikely (not re-verified) |
| Internalization covers functions only; hidden global variables are untouched | potential size item |
| Native dynamic-symbol validation of `aotDeps` libraries (flip the meaning of `--no-native-validation`): `SharedFile` already parses the dynamic symbols | the `--no-undefined` check (§5.5.7) covers the useful part; general version optional |
| `-z defs` for libraries the Cangjie runtime or the application provides needs a way to name them (today: put them on the link line or switch the check off) | small |
| Replace `llvm::Linker` + the fixed per-module O2 pipeline by `lto::LTO` (internalization except entry, `getRuntimeLibcallSymbols`) | behaviour change; gate on tests |
| Splitting a program into several `.cbc` files (`--cbc-split`: entry file with `Entry`/`Data`, partition files `Prog.<k>`, cross-partition references by type name, one descriptor per function across partitions because the descriptor map is keyed by the handle, `13` §7.2): not implemented. With E3 the per-file reference tables no longer limit program size, so it is only a build-system convenience | not planned |
| A Mach-O `--cbc` (`ld64.lld`): same `CBCLinkRequest`, `.tbd`/`.dylib` re-export resolution, a Darwin driver job, its own launcher-library policy | out of scope until iOS is in scope (`04` §2) |
| `--cbc-program-name`, `--cbc-loop-safepoints`, `--cbc-emit-asm` of the early design do not exist (the image is inspected with `--cbc-emit`, `-Map`, `-mllvm -cbc-print-*`) | only if needed |
| `-pie`/`-no-pie` on a shared product keep clang's "argument unused" warning | cosmetic |
| Source comments still name the retired design (`cbc-ld`, "P12", "S3", "64-round loop of cbc-ld") in `lld/include/lld/CBC/CBCLink.h` and `lld/ELF/Driver.cpp` | cleanup |
