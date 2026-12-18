# 30 — Native inputs in a CBC link and the native symbol table

Specifies how host (ELF) code takes part in a CBC link and how CBC code and native code reach each other's symbols: assembly files, native objects and native archives as link inputs, the symbol-flow rules between the CBC composite module and those inputs, the deferred native link that receives them, and the product's *native symbol table* (`ld.native`, the longer image header, the host descriptor with the ABI in its magic) through which CBC code reaches every native symbol that the product itself defines. It does not specify the choice of which functions are compiled natively (`31`), the wrap/launcher and the native-to-CBC trampoline table (`25`), or the rest of the lld pipeline (`24`). Paths are relative to `llvm-project-upstream` unless they start with `cbc-engine/`.

Related: `24-lld-integration.md` (pipeline, options, version scripts, dead-code elimination), `25-cbc-native-libraries.md` (wrap, trampolines, native-to-CBC), `31-native-functions.md` (Level 1 and 2: generated native modules are native inputs of this document), `01-cbc-platform-facts.md` (C2 call contract, `call.c.indirect`), `13-engine-changes.md` (E9, the engine part of §5), `03-cbc-file-format.md` (image header), `35-cjmp-engine-port.md` (users of native inputs), `31-native-functions.md` (overview of the native escape hatches).

## 1. Problem and scope

### 1.1 Why native inputs

A CBC product is always a host ELF (DSO or PIE) that embeds the `.cbc` blob (`lld/CBC/CBCWrap.cpp`, `25`). The last step is a *deferred native link* (`lld/Common/DriverDispatcher.cpp`): `ld.lld -shared` re-entered in process, or the sibling host `clang -pie -lcbc-main` (§6). The product therefore always has host `.text`; the CBC-mode `ld.lld --cbc` itself links only LLVM bitcode, and forwards everything native to that last step.

Without native inputs the only native code a CBC product could use is an existing `.so` named with `-l` (recorded in `aotDeps`, becomes `DT_NEEDED`; `appendAotDeps` in `CBCWrap.cpp`). Native inputs make `.o` files and static archives first-class: this is what assembly files need, and what Level 1 needs to merge its generated native object into the product (`31`).

### 1.2 Goals and non-goals

Goals:

1. `clang -fcbc main.c fast.S vendor.o libnativeA.a -o a.out` and `-shared -o libx.so` work.
2. CBC code can call and take the address of native symbols defined in those inputs (assembly routines, vendor objects), and read and write native variables.
3. Native inputs can call CBC functions (through the N2C stubs, `29`, `25`).
4. Every failure mode has a diagnostic naming the symbol and both sides; nothing is dropped silently (except what §3.1 lists as intentionally dropped system inputs).
5. The same behaviour on x86-64 Linux and AArch64 Android.
6. The mechanism is shared by Level 1 (the partitioned native module is one more native input) and Level 2.

Non-goals:

* Native code reading CBC **data** by symbol name (R3, §4.2). Pointers are the interface; native-owned data (`31`) is the way to share a variable.
* Native code that runs before the CBC image is loaded and calls into CBC (§8).
* A native executable with CBC parts: the PIE wrap supplies `main` (`libcbc-main`); a native `main` is an error (R5).
* Separate (non-whole-program) CBC code generation.

## 2. Driver (clang)

### 2.1 Assembly inputs

`.s` / `.S` / `.sx` and `-x assembler[-with-cpp]` inputs go through `ClangAs` and produce ELF objects: assembling is not an LTO action, so `-fcbc` does not change it. `clang/test/Driver/cbc-asm.s` guards this (`-fcbc -c x.s` runs `-cc1as`, no `-flto`, no bitcode).

### 2.2 Native C/C++ files and PIC

* A `-fno-cbc` translation unit produces a native object (`CBCMode` is per invocation). Recipe for a native C file in a CBC build: `clang -fno-cbc -fPIC -c vendor.c`. `-fPIC` is needed because the product is a DSO or PIE and `Linux::isPICDefault()` returns false for `CBCMode`; with `-fno-cbc` the base default applies (non-PIC on plain Linux).
* The integrated assembler does not enforce PIC. A non-PIC `R_X86_64_32` in a DSO fails in the deferred link with lld's generic text; the deferred-link dispatcher (`lld/Common/DriverDispatcher.cpp`) captures that link's stderr and, when it contains `recompile with -fPIC`, appends `note: native input objects in a CBC product must be position independent`. Tested by `pic-hint` in `cbc-stdlib-tests/native/run.sh` (x86-64 only, `native/nonpic.S`).
* The linker job (`clang/lib/Driver/ToolChains/CBC.cpp`, `Linker::ConstructJob`) passes `.o` / `.a` through unchanged. Classification by magic number is lld's job (§3.1), robust against build systems that rename files. There is no `--cbc-native-hidden-ok` option: hidden symbols need no special treatment (R1).

## 3. lld ELF driver (`--cbc`)

### 3.1 Input classification

`lld/ELF/Driver.cpp`: `LinkerDriver::addFile`, `classifyCBCArchive`.

| Input | Treatment |
|---|---|
| bitcode | CBC input |
| ELF ET_REL, positional or inside `--whole-archive` | **native input**: kept, in command-line order |
| ELF ET_REL reached through `-l` or a linker script | dropped (e.g. `libc_nonshared.a` behind `libc.so`) |
| archive with ET_REL members only, positional or found by `-lfoo` | **native archive**: forwarded whole, extracted lazily by the final link |
| archive with **both** bitcode and ET_REL members | error `CBC: archive 'x.a' mixes bitcode and native members` (one archive is one kind; mixed ones cannot keep link order) |
| archive with bitcode members only | CBC archive (lazy bitcode loading, `24`) |
| archive reached through a linker script | not classified as native (dropped with the rest of the script's ET_REL) |
| archive found by `-l` whose stem is a launcher-host library (`c`, `m`, `pthread`, `dl`, `rt`, `gcc`, `gcc_s`, `resolv`) or that lies under the sysroot | dropped: the product's host ELF provides these |
| ELF ET_DYN | `SharedFile` → `aotDeps` (`DT_NEEDED`) |

In CBC mode, lld's own archive expansion keeps bitcode members only; ET_REL members of an archive that was not classified as native are skipped.

### 3.2 Data recorded

`lld/ELF/Config.h` holds, next to `cbcNativeStems`, `SmallVector<CBCNativeItem> cbcNativeItems` (`kind` = `Object` / `Archive` / `WholeArchive`, `path`, the open `MemoryBufferRef`), in command-line order. Nothing is added to the ELF symbol table: native objects are not `ObjFile`s here. The wrap link must be a **fresh** native link request (`25`); mixing ET_REL into the CBC `elf::Ctx` is what that rule prevents. Scanning (§4.1) uses `llvm::object` only, so `lld/include/lld/CBC/CBCLink.h` still includes no lld ELF headers.

### 3.3 `CBCLinkRequest` and `CBCLinkResult`

`CBCLinkRequest::nativeInputs` is the list of `CBCNativeInput {kind, path, mb}`. `CBCLinkResult` carries back:

| Field | Meaning |
|---|---|
| `nativeForward` | argv items for the deferred link, original order, with `--whole-archive` / `--no-whole-archive` markers |
| `nativeSymbols` | internal: names that CBC code uses and the native parts define; the link marks them (§5.4) |
| `natives` | the product's native symbol table in index order, read back from `!cbc.natives` after codegen; the wrap emits `__cbc_natives` from it (§5.7) |
| `generatedObjects` | temporary native objects (Level 1 module), removed after the deferred link |
| `hostBuiltins` | optional host compiler-rt path (see §6) |
| `unmarkedBTI`, `stubsNeedBti` | AArch64 BTI state (§7) |

## 4. Symbol flow

`lld/CBC/CBCNative.cpp`: `analyzeNativeInputs`, called from `linkToMemory` (`lld/CBC/CBCLink.cpp`) after the IR link and the Level 1 partition and before O2. `collectNativeUndefs` runs the same closure earlier to give the dead-code elimination and internalization their roots (what native code references; `24`).

### 4.1 Scanning

For each native input, via `object::ObjectFile` / `object::Archive`:

* `Def(x)`: global or weak, defined symbols, with type (`STT_FUNC`, `STT_OBJECT`, `STT_NOTYPE`, `STT_GNU_IFUNC`, `STT_TLS`), visibility and weakness.
* `Und(x)`: undefined symbols. With `--wrap=sym`, an undefined `sym` counts as `__wrap_sym` and an undefined `__real_sym` as `sym`.
* per member: whether it has `.init_array` / `.ctors` sections, and on AArch64 whether `.note.gnu.property` carries the BTI bit.

Archives use the same fixpoint as the lazy bitcode loop: start with `U = used declarations of the composite ∪ Und(eager native objects and whole-archive members)`; extract members that define a symbol in `U`; add their `Und`; repeat. The result is the *closure set* of native members, used **only for analysis**. The real extraction is done by the final `ld.lld`, which applies the same rules; a difference is a bug in the analysis and shows up as R1/R2 failing at run time (archive-member order is tested by `table_archive.c`, §9).

### 4.2 Rules

The rules are applied once, on the pre-O2 composite (declarations and definitions as the IR link left them).

| # | Situation | Action |
|---|---|---|
| **R1** | a symbol is declared **and used** in the composite and defined by the closure set of the native inputs | A **native symbol of the product**: the link marks the declaration `"cbc-native-slot"`; the backend numbers it and CBC code reaches it with `ld.native #i` (§5). Any visibility works, `STV_HIDDEN` included. Native `STT_TLS` is an error (R6); a native ifunc on Android is an error (R7). |
| **R2** | a symbol in `∪Und(native)` is **defined as a CBC function** in the composite | N2C stub export: the function gets the attribute `"cbc-export"`; `CBCAsmPrinter` records it as `ForceExport` and `CBCFileWriter` treats it as an export criterion next to `__cbc_lib_start`, default visibility and address-taken. The stub's ELF symbol is `STV_HIDDEN` when the CBC function is not default-visibility (static resolution inside the product suffices), otherwise default. `--cbc-print-exports` lists every stub candidate. |
| **R3** | a symbol in `∪Und(native)` is defined as a CBC **global variable or alias** | **Error** `CBC: native object 'x.o' references CBC data 'g'; CBC globals have no ELF address. Pass a pointer, or define 'g' on the native side.` Level 1 has an image-relative scheme for *compiled* native code (`31`); hand-written assembly cannot use it. |
| **R4** | a symbol in `∪Und(native)` has no CBC definition | ordinary: resolved by the final link against `-l` libraries and libc. |
| **R5** | `Def(native)` and the composite *defines* the same name | **Error** `CBC: 'x' is defined both as CBC code and in native input b.o`. Native `Def(main)`: `CBC: a native 'main' ('x.o') is not supported; CBC provides main via libcbc-main`. A weak native definition loses silently to the CBC definition; a weak-for-linker CBC definition (weak, linkonce) loses to a strong native one: its body or initializer is removed and it becomes a declaration (R1 then applies). |
| **R6** | native `STT_TLS` symbol used from CBC | **Error**: CBC TLS is emulated (`__emutls_*`); a native TLS symbol has no address CBC can use. |
| **R7** | native `STT_GNU_IFUNC` used from CBC | allowed (the table entry is bound by an `IRELATIVE` relocation, §5.9); on the Android flavour an **error** (bionic is not supported). |
| **R8** | a native input defines `.init_array` / `.ctors` entries and R2 imports exist | allowed, with a warning: `CBC: native constructor in 'x.o' may run before the CBC image is loaded; ...`. See §8. |

## 5. The native symbol table

CBC code reaches **every native symbol that the product itself defines** by index through an address table in the host ELF, not by name. A function or variable in a native input may therefore be `hidden`, assembly symbols may be `.hidden`, `-fvisibility=hidden` natives work, and nothing of them has to enter `.dynsym`.

### 5.1 Decisions

1. The table is an **array of addresses** (`__cbc_natives`) in the host ELF; the bytecode loads **item *i*** with the instruction `ld.native`.
2. **Only symbols that the product itself defines** go through the table (§5.3). Everything else (libc, libm, libc++, any `DT_NEEDED` library, the application's own symbols) keeps the by-name path (§5.2).
3. **No `call.native`.** A call is `ld.native` followed by `call.c.indirect`; the engine's range check is cheap (§5.5).
4. The image header grows to carry the native list (§5.6); `cbcDeps` is not reused.
5. **No compatibility with older images or hosts.** One header layout, one descriptor layout; the host ABI version is part of the descriptor magic (§5.7). The engine rejects what it does not understand (`CBC_INCOMPATIBLE_HOST`).
6. The engine folds the table address into the code as an immediate (`MovImm`) when it rewrites a method: no run-time cost beyond what a by-name symbol has.
7. A mismatch (descriptor magic, count, hash, or no table) is `CBC_INCOMPATIBLE_HOST`. There is no by-name fallback: a table symbol may be hidden, so a name lookup could not find it anyway.

### 5.2 The two paths

| Path | Used for | Mechanism |
|---|---|---|
| by name | libc, libm, libc++, `DT_NEEDED` libraries, symbols of the application | function: `call.c @name, stackWords` (name = string-pool offset patched by `CBCFileWriter`, `NameRelocs`, 5-byte padded ULEB; emitted by `encodeCall` in `CBCAsmPrinter.cpp`); address-taken: `ld.fnptr @name`. Engine: `ResolveCSymbol` (`cbc-engine/src/cbc/isa_rewriter.cpp`) once per call site at rewrite: a definition of the image wins; otherwise the image's resolver (`dlsym(host, name)` for a host-bound image); an address that is another image's trampoline (`Trampolines::Resolve`) is interpreted, anything else is native. Data: `CBCLowerGlobals` replaces an external variable by a call to the generated `__cbc_dlsym_<name>`, which calls `dlsym(NULL, name)` once and caches the result in `__cbc_dlcache_<name>`. |
| table | symbols the product defines in native inputs, the partition's generated natives, native-owned data | `ld.native #i` (+ `call.c.indirect`), §5.5 |

The by-name path is unchanged by the table: symbol search order for libc/libm/libc++, weak references, `DT_NEEDED` handling, eager relocations for library symbols and archive extraction for system libraries are as without it. The by-name path would have the wrong properties for product symbols: `dlsym` sees `.dynsym` only (no hidden symbols), `.dynsym` would grow with names only the product uses, another image's or the executable's default-visibility symbol of the same name could interpose a product-internal function, every symbol would need `-u` and `--export-dynamic-symbol` on the final link line, and each call site pays a 7-byte name for a symbol the link already knows exactly.

Native-to-CBC calls use the mirror image of the table: `.cbc.tramp`, `__cbc_exported_handles` and the descriptor `__cbc_host` (positional table in the ELF, validated by count and hash; `25`).

### 5.3 What is a table symbol

| In the table | Not in the table |
|---|---|
| declared functions and variables that the link resolved against a native input (`CBCNative.cpp`, R1), whatever their visibility | libc, libm, libc++, any symbol of a `DT_NEEDED` library, symbols the application provides |
| partition outputs the CBC side calls: `__cbc_nat.<fn>` | functions and variables **defined** in the image (`call.c @name`, `ld.fnptr @name`) |
| native-owned data the CBC side addresses: `__cbc_shared.<g>` slots, data defined in native inputs | `llvm.*` intrinsics and the builtins the backend expands |
| | thread-local variables (rejected, R6 and `31`) |
| | names resolved against a library given by `-l` (not marked) |

### 5.4 Marking and numbering

* **Marking (link).** `lld/CBC/CBCLink.cpp` sets the attribute `"cbc-native-slot"` on every declaration named in `CBCLinkResult::nativeSymbols` (R1, plus symbols the generated native object defines, e.g. through module-level assembly) and on every declaration named `__cbc_nat.*` or `__cbc_shared.*`, before codegen, like the existing `"cbc"`, `"cbc-mode"` and `"cbc-export"` attributes (function attribute, or global-variable attribute). The link is the only stage that knows which names the product defines natively. `CBCPartition.cpp` makes the `__cbc_nat.*` functions, the renamed ifuncs and the `__cbc_shared.*` slots `hidden`.
* **Numbering (codegen, after O2).** `CBCNativeTable` (`llvm/lib/Target/CBC/CBCNativeTable.cpp`, a module pass before `CBCLowerGlobals`) collects the marked declarations that are still *used* (inlining and dead-code elimination have decided by then), sorts them **by name** (byte order, so numbering and hash depend only on the set of names), writes `!cbc.natives` and sets `"cbc-native-idx"="i"` on each. ISel and the AsmPrinter read the attribute, not the metadata. `CBCLinkResult::natives` is read back from `!cbc.natives` after codegen.
* **Functions.** A call to a function with `cbc-native-idx` is `LD_FNPTR` (printed `ld.native`, encoded by `CBCAsmPrinter` with selector `SymLoadNative`) followed by `CALL_INDIRECT`; a use of its address is the `LD_FNPTR` alone. There is no separate machine instruction: `LD_FNPTR` is encoded as `ld.native` when its function carries the attribute. Unmarked callees keep `CALL` / `LD_FNPTR @name`.
* **Variables.** There is no `llvm.cbc.native.addr` intrinsic. `CBCLowerGlobals` gives a marked variable the same helper shape as a by-name one (`__cbc_native_addr_<name>`), but the helper returns the address of a nameless function declaration `__cbc_native_slot.<name>` that carries `cbc-native-idx`; ISel loads it with `ld.native #i` like a function address. Opaque pointers make the type difference irrelevant. Unmarked variables keep `__cbc_dlsym_*`. `CBCLowerGlobals` replaces the uses of external variables also in a module that defines no variable (a minimal IR module once crashed in ISel there).
* Bare `llc` cannot test any of this (non-ELF triple, `shouldAssumeDSOLocal`: it aborts in ISel on a function address or call of a marked function), so there is no `llvm/test/CodeGen/CBC/native-table.ll`; the table is tested through the real link (`lld/test/ELF/cbc-native-table.ll`, §9). `--cbc-print-natives` prints the table (`cbc-native: #i name`).

### 5.5 The instruction `ld.native`

`ld.native` goes through the generated opcode table: the engine's `cbc-engine/src/cbc/isa_opcodes.h` is the source and `llvm/lib/Target/CBC/MCTargetDesc/CBCOpcodes.h` is regenerated from it.

| Instruction | Encoding | Meaning |
|---|---|---|
| `ld.native dst, #i` | `RegSymGroup [sel:dst] uleb(i)`; selector `LoadNative` (5) | `dst` = address of table entry *i* (function or variable) |

Same shape as `ld.fnptr dst, @name`, differing in operand and source of the address:

| | `ld.fnptr @name` | `ld.native #i` |
|---|---|---|
| Operand | pool offset of a name | index into the native list |
| Address of | a function: the trampoline of an exported function of the image, or the resolver's value for a foreign one | a function **or a variable** of the product's native parts |
| Source | `ResolveCSymbol` (the image, then `dlsym`) | `host->natives[i]` |
| Fails when | no trampoline, or name unresolved | `i >= native_count`, or entry is null (rewrite-time error naming the entry) |

A call to a table function:

```
ld.native   IR5, #3            ; address of __cbc_nat.f
call.c.indirect IR5, 0         ; trampoline of another image → interpreted, otherwise native
```

The target register is any integer register except `IRZ`, `IR_ACC` and the call's argument registers; LLVM guarantees that for every indirect call (`29`, `cbc-engine/agents/c2_calls.md` §4.2). The engine decides interpreted-or-native by the range check on every indirect call (a subtract, a compare and a shift per image, `c2_calls.md` §6.5); a direct `call.c @name` keeps its rewrite-time decision for all other callees. Disassembly shows the name from the image's list: `ld.native IR5, #3 ; __cbc_nat.f`. Cost: an extra instruction pair, no measurable run-time difference (a native leaf called 20 million times took 230 ns per call both ways, x86-64, debug engine); image size is slightly smaller with repeated calls, since the loaded address stays in a register (500 calls of one native function: 18 225 against 20 225 bytes with `call.c @name`, which spends 7 bytes per call, while `ld.native` + `call.c.indirect` is 3 + 3 bytes and the names appear once in the header list).

Engine rewrite (`isa_rewriter.cpp`, `LoadNative`): `MovImm W64, dst, host->natives[i]`, what `ld.fnptr` of a foreign function emits. The table is final when the rewriter reads it: ld.so has processed all relocations before `dlopen` returns, `.data.rel.ro` is RELRO, and binding happens at `engine_load()`, before any rewrite. All entries are strong references, so a 0 entry cannot occur; the rewriter still fails naming the entry if it sees one.

### 5.6 Image header

The header is **65 bytes**, one format for all images, image version unchanged (`CBC\x01`):

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `'C''B''C'` + version `0x01` |
| 4–55 | | unchanged (`03`) |
| 56 | 1 | `coverageId` (ULEB `0`) |
| 57 | 4 | `nativeNames`: s32 pool offset of a string `name0\0name1\0…` (names in `ld.native` index order); −1 = none |
| 61 | 4 | `nativeCount`: u32 |
| 65 | | pool starts (`poolOffset` = **65**) |

The engine requires `poolOffset == 65` (`cbc-engine/src/engine/engine.cpp`, `TryReadCbcFile`) and so rejects a stale 57-byte image with a clear message. The constants live in `cbc-engine/src/engine/image/cbc_file.h` (`POOL_OFFSET_ADJUSTMENT`, used by `decode/decoder.cpp` and `engine.cpp`), `llvm/lib/Target/CBC/CBCFileWriter.cpp` (`Base = 65`), and the tools `cbc-engine/tools/extract_cbc.py`, `tools/cbc_stats.py`. Any other producer of `.cbc` files (the Cangjie compiler) must write the same header; that is outside this repository. The image stores no hash: the engine derives it from the string with the exports' FNV-1a (`HashNames`, each entry followed by NUL). With no natives, `nativeNames = -1`, `nativeCount = 0`. (A cheaper variant, two fields appended to the region trailer, would shift no offsets; the header was chosen.)

### 5.7 Host ELF and descriptor

`CBCWrap.cpp` (`buildWrapModule`) adds, next to `__cbc_exported_handles`:

```llvm
@__cbc_natives = internal constant [N x ptr] [ptr @__cbc_nat.f, ptr @asm_add, ptr @tbl, ...], section ".data.rel.ro", align 8
```

(entries in `CBCLinkResult::natives` order) and the descriptor `__cbc_host`, which the engine reads as `HostDescriptor` (`cbc-engine/src/interpreter/trampolines.h`, `CbcHostDescriptor` in `cbc-engine/agents/c2_calls.md` §6.2):

```c
typedef struct CbcHostDescriptor {   /* 56 bytes, no padding, on both architectures */
    uint32_t magic;                  /* bytes 'C' 'B' 'H' 0x01: "CBH" + host ABI version */
    uint32_t stride;                 /* bytes per trampoline, a power of two */
    const void* trampolines;         /* first trampoline, aligned to stride */
    void* const* handles;            /* `count` slots, written by the engine, read by the universal stub */
    void* const* natives;            /* `native_count` pointers, read-only after load; NULL when native_count == 0 */
    uint32_t count;                  /* trampolines == exports */
    uint32_t native_count;
    uint64_t exports_hash;           /* ordered export names, FNV-1a; 0 = unchecked */
    uint64_t natives_hash;           /* ordered native names, FNV-1a; 0 = unchecked */
} CbcHostDescriptor;
```

The **host ABI version is the last byte of the magic** (`CBC_HOST_MAGIC` = `0x01484243`, `HostMagic` in `CBCWrap.cpp`; the two change together, and so does the struct on both sides). Any other magic is `CBC_INCOMPATIBLE_HOST`; the next incompatible layout change bumps the last byte. The executable wrap (`emitExecutableWrap`) emits the same descriptor and table.

Link properties of the table:

* every entry is a **strong** reference to a symbol defined in the product, so a missing definition is an `ld.lld` error and an archive member that defines one is extracted without `-u`;
* `hidden` definitions bind with `R_*_RELATIVE`; table symbols need no `.dynsym` entry;
* the deferred link passes **no** `-u` and **no** `--export-dynamic-symbol` for table symbols. A native symbol that the product exports is exported because its own object says so (default visibility in a shared product; for the executable wrap only with `--export-dynamic`/`-rdynamic`, otherwise just `__cbc_host` and `__cbc_lib_start`). The deferred link receives the user's version script (a regenerated copy with `__cbc_host` and `__cbc_lib_start` added; `24`), so a script that makes a native input's symbol local does hide it (`vs4-*` checks);
* the final link line keeps `--no-as-needed`, the library list and `-z nodelete`: they exist for the by-name path and the trampoline table.

If `engine_load()` fails (stale image or host, relinked table), `__cbc_embed_load` prints `cbc: engine_load failed with status N: the CBC image does not match its host ELF (...)` and aborts instead of calling an unbound trampoline.

### 5.8 Engine (change E9)

The engine change is listed as E9 in `13-engine-changes.md` §4.5.

| File (`cbc-engine/`) | Change |
|---|---|
| `src/cbc/isa_opcodes.h`, `isa_parser.cpp/.h`, `isa_disasm.cpp`, `tools/isa-scan`, mock parsers | `LoadNative(IReg, uint32_t)` |
| `src/cbc/isa_rewriter.cpp` | `LoadNative` → `MovImm` of `host->natives[i]` |
| `src/engine/engine.cpp`, `image/cbc_file.*`, `decode/decoder.cpp` | 65-byte header (§5.6) |
| `src/interpreter/trampolines.h`, `src/runtimesupport/impl/entrypoint.cpp` (`BindBuffer`) | the descriptor (§5.7); checks magic, `count`, `native_count`, both hashes, that the image's list length equals `nativeCount`, and that a host has a table when the image has natives; `CBC_INCOMPATIBLE_HOST` on any mismatch |

Engine-side format notes: `cbc-engine/agents/c2_calls.md` (§4.3a instruction, §6.1 resolution, §6.2 descriptor) and `cbc_file_format.md` §2 (header).

### 5.9 Behaviour and limits

| Topic | Behaviour |
|---|---|
| hidden native symbol (`.hidden` assembly, `-fvisibility=hidden` C, generated natives) | reachable |
| `.dynsym` | lists `__cbc_nat.*`, `__cbc_shared.*` and native-input symbols only if the product exports them for another reason (a Level 1 product exports neither `__cbc_nat.*` nor slots) |
| libc / libm / libc++ symbols and data (`stdout`, `environ`) | by name, unchanged |
| remote CBC (`--cbc-host-only` ELF, `25`) | pairs by exports **and** the native list; a different list, or another descriptor magic, is `CBC_INCOMPATIBLE_HOST` |
| old `.cbc` images and old host ELFs | not loadable; rebuild |
| `__cbc_shared.<g>` slots | hidden; filled by `__cbc_native_bind`, a priority-0 constructor of the native module |
| native-owned data written by CBC and read by native code, in a PIE with copy relocations | the table entry is the address, copy relocations do not matter (`native/table_main.c`) |
| interposition | the entry of a *default-visibility* native symbol of a **shared** product is a dynamic `R_*_64` relocation against a preemptible symbol, so another library or the executable that defines the same name wins, as in a native link. Hidden symbols, `__cbc_nat.*` and slots are not affected |
| ifunc | a native ifunc used from CBC is bound through an `IRELATIVE` relocation: its resolver runs when relocations are processed, not at first use. A resolver must therefore not depend on lazy initialization (`auto_ifunc.c` calls `__builtin_cpu_init()` in its resolver; the same source fails when built natively) |

What the table does **not** change:

* Native code reading CBC data. Assembly that reads a C global (`OPENSSL_armcap_P`, `35`) still fails with R3. The table goes CBC → native only; native-owned data (`31`) is the way to share a variable.
* Dead-code elimination and default visibility (`35`, `24`): the table needs neither.

### 5.10 Alternatives rejected

| Alternative | Why not |
|---|---|
| every external symbol through the table | needs weak/strong rules, changes symbol search order for libc and preloaded allocators, makes library relocations eager, and a by-name fallback; none of that is needed to reach hidden symbols |
| `{name, address}` pairs | a name search at rewrite time, names twice in the product |
| hidden-symbol thunks (a default-visibility `__cbc_native.<sym>` wrapper that tail-jumps to the hidden function) | a second symbol and a jump per call, data impossible, `.dynsym` grows |
| a dedicated `call.native` | the range check of `call.c.indirect` is cheap |
| `ld.fnptr @name` also accepting table symbols by name | the name is not in the pool of a hidden product symbol |
| reuse `cbcDeps`, or a fingerprint in a marker method or in the region trailer | the header grows instead |
| old images and hosts side by side (per-file pool offset, abi field, by-name fallback) | breaking changes are free |
| names only in the ELF, no image data | a relink that reorders the table would call a wrong function without a diagnostic |

## 6. Deferred link argument assembly

`emitSharedWrap` / `emitExecutableWrap` (`lld/CBC/CBCWrap.cpp`) build the final link. DSO, in order:

```
ld.lld -shared -o OUT  wrap.o  <deferredArgs> [-u sym…] [--version-script=… --undefined-version]
       [generatedObjects…]  <nativeForward, original order>
       -L<dirs>  -z nodelete --no-as-needed -lcbcengine -lm -ldl  aotDeps…  -lc  [host builtins]
```

PIE:

```
clang -pie  (-rdynamic if --export-dynamic, else -Wl,--export-dynamic-symbol= for __cbc_host and __cbc_lib_start)
      -o OUT  wrap.o  <deferredArgs as -Xlinker>  [generatedObjects…]  <nativeForward; "--" items as -Wl,…>
      -L<dirs>  -lcbc-main -Wl,-z,nodelete -Wl,--no-as-needed -lcbcengine -lm -ldl  aotDeps…
```

The host clang driver adds libc and the compiler runtime itself. `deferredArgs` are the user's linker options (`24`).

* Native inputs follow the wrap object (and the generated Level 1 object) in original order; `--whole-archive` / `--no-whole-archive` are passed as given. `--start-group` / `--end-group` and `--as-needed` positions of the original command line are not reproduced (the CBC-mode `ld.lld` consumes them): the native side is expected to be self-contained.
* There is no `-u` and no `--export-dynamic-symbol` for native symbols (§5.7).
* `-lc` is always appended (the wrap itself calls `abort` and `dprintf` after a failed `engine_load`; without it `--no-undefined`, the NDK default, fails).
* When native inputs or generated objects exist, a host compiler runtime is appended for the DSO: `result.hostBuiltins` if given, else the file named by `--print-libgcc-file-name` of the clang next to `ld.lld` (only if it exists). Host code generation of native code can emit `__udivti3` / `__atomic_*` libcalls that the CBC-side compiler-rt (bitcode, in `lib/cbc.<triple>/`) does not provide to ELF code. Tests: `native-runtime-libcall` (`__int128` division in native C) and `shared-builtins`.
* `--cbc-print-deferred-link` prints the final command line, one token per word.
* Temporary files (the wrap object, `generatedObjects`, the version script) are removed after the link: `setDeferredNativeLink(argv, newline-separated temp files)`.

## 7. AArch64 / Android

* The wrap module sets `branch-target-enforcement` on `__cbc_embed_load` (ld.so calls it through `.init_array`), and the trampolines start with `bti c`. A native input without the GNU BTI property note makes lld drop the DSO's BTI marking. `analyzeNativeInputs` warns for every extracted member without it (`CBC: native input 'x.o' lacks BTI; the product will not be BTI-guarded (pass -Wl,-z,force-bti to force it)`) and sets `unmarkedBTI`; the product is then unmarked and the trampoline stubs shrink to 8 bytes (no `bti c`) unless `-z force-bti` is given (`stubsNeedBti = !unmarkedBTI || forceBti`, `25`). `-Wl,-z,force-bti` is forwarded by the driver to the deferred link.
* Assembly for Android is assembled with the NDK triple `aarch64-linux-android<api>`; the CBC driver does not change (`Linux.cpp`: `CBCMode && Triple.isAndroid()` only affects sysroot discovery).
* A native ifunc used from CBC is not supported on bionic (R7).
* AArch64 assembly that calls a CBC function with stack arguments must keep the frame record (`x29`/`x30`) at the top of the frame and the outgoing arguments below it; `asm_add.S` does (10 integer arguments, 2 on the stack on arm64, 4 on x86-64). The N2C universal stub supports stack arguments on both targets.

## 8. Constructors and ordering

The wrap's own `__cbc_embed_load` loads the CBC image. In a **shared** product it is registered by a plain `.init_array` entry of the wrap object; in a **PIE** the wrap has no `.init_array` entry, and `libcbc-main` calls `__cbc_embed_load` explicitly after `InitCJRuntime`, so every native constructor of an executable runs before the image is loaded.

A native constructor that calls CBC code (an R2 stub) before the image is loaded calls into an unbound trampoline (no N2C yet: the stub dereferences the engine). R8 therefore warns when a native input defines `.init_array` / `.ctors` entries and R2 imports exist. The warning text suggests `init_priority > 65535`; lld orders `.init_array` entries by priority and puts unprioritized ones last (as 65536), in link order, with the wrap object first in the deferred link, so a plain native constructor of a shared product normally runs after the wrap's entry, and a prioritized one before it (ordering by lld's rules, not re-verified by a run). The Level 1 native module adds one constructor of its own, `__cbc_native_bind` (priority 0; it fills the `__cbc_shared.*` slots and calls no CBC code; `31`).

## 9. Tests

| Test | Checks |
|---|---|
| `clang/test/Driver/cbc-asm.s` | §2.1 |
| `lld/test/ELF/cbc-native-input.s` | R1 (a hidden native symbol links without error), R3, R2 export listing (`--cbc-print-exports`) |
| `lld/test/ELF/cbc-native-table.ll` | marking and numbering (sorted, only used symbols, partition names such as `__cbc_nat.priv`, no table without natives, no `-u`/`--export-dynamic-symbol`), via `--cbc-print-natives` |
| `cbc-stdlib-tests/native/run.sh` (x86-64) | the rest, below |
| `cbc-stdlib-tests/run-android.sh` (arm64 device, section "native inputs") | assembly with an N2C callback (`asm_add.S`, 10 arguments), `hidden_table`, a native object, Level 1 natives |

`native/run.sh` checks, by name: `asm-pie` and `asm-shared-links` (`asm_add.S` called from CBC `main`, and a CBC function called back from assembly with more than 6 arguments, including `double`, following the `abi-parity/` conventions; PIE and `-shared`); `native-object`, `native-archive`, `native-archive-l` (`vendor.c`, positional archive and `-lfoo -L.`); `hidden-native-*` (`hidden.S`: links, runs, name not in `.dynsym`); `hidden-table-*` (`hidden_table.{S,c}`: hidden functions and data, address-taken calls, `-O0/-O1/-O2`, no name in `.dynsym`, `ld.native` in the disassembled image); `stale-{oldhost,badhash,nocount,oldimage}-clean-error` (old descriptor magic, bad `natives_hash`, bad `native_count`, old 57-byte image: clean error, not a crash); `table-*` (`table_main.c`, `table_native.c`, `table_archive.c`: a native comparator through `qsort`, native data written by both sides, an archive member pulled only by the table's strong reference, default and hidden visibility, `-O0`/`-O2`, PIE executable); `level1-no-internal-dynsyms`; `table-remote-*` (`table_remote_a/b.c`: a host ELF whose table differs from the image's is `CBC_INCOMPATIBLE_HOST`); `vs4-*` (version script reaches the deferred link); `cbc-data-error` (R3), `duplicate-main-error` (R5); `pic-hint`; `native-runtime-libcall`; `shared-builtins`; `hidden-called-from-native` (a hidden CBC function that native code calls keeps its stub, also with `--no-cbc-internalize`); and the Level 1 / Level 2 checks of `31`. `cbc-engine/test/ld_native_test.cpp` covers the disassembly of `ld.native` and the descriptor layout (it compiles; the engine's test binary is built only by `build.py --run-tests`, which `cbc-engine/AGENTS.md` forbids calling directly, so it is not run routinely).

## 10. Source map

| File | Content |
|---|---|
| `lld/ELF/Driver.cpp`, `Config.h`, `Driver.h` | classification (§3.1), `cbcNativeItems`; options `--cbc-print-exports`, `--cbc-print-natives`, `--cbc-print-deferred-link` (`Options.td`) |
| `lld/include/lld/CBC/CBCLink.h`, `lld/CBC/CBCLink.cpp` | request/result fields; `analyzeNativeInputs` before O2; marking `"cbc-native-slot"`; `natives` read back from `!cbc.natives` |
| `lld/CBC/CBCNative.cpp`, `CBCNative.h` | scanning, closure, R1–R8, BTI warning |
| `lld/CBC/CBCPartition.cpp` | `__cbc_nat.*`, slots, `__cbc_native_bind` (Level 1, `31`) |
| `lld/CBC/CBCWrap.cpp` | `__cbc_natives`, `__cbc_host`, deferred link argv (§6), `findHostBuiltins` |
| `lld/Common/DriverDispatcher.cpp`, `DeferredNativeLink.*` | deferred link, PIC hint, temp-file cleanup |
| `llvm/lib/Target/CBC/CBCNativeTable.cpp` | numbering, `!cbc.natives` |
| `llvm/lib/Target/CBC/CBCLowerGlobals.cpp`, `CBCISelLowering.cpp`, `CBCAsmPrinter.cpp`, `CBCFileWriter.cpp` | variables via slot functions, `ld.native` selection and encoding, `"cbc-export"` / `ForceExport`, the 65-byte header and native list |
| `cbc-engine/src/cbc/isa_*`, `src/engine`, `src/interpreter/trampolines.h`, `src/runtimesupport/impl/entrypoint.cpp` | §5.8 |
| `clang/lib/Driver/ToolChains/CBC.cpp` | none needed for native inputs |

## 11. Open items and potential improvements

* **R8 warning text.** It tells the user to give the constructor `init_priority > 65535`, which `__attribute__((init_priority))` cannot express (101–65535); the ordering that holds is described in §8. The text should say what actually helps (do not call CBC from a constructor of a native input; or call it lazily). Trivial change in `lld/CBC/CBCNative.cpp`.
* **Native `.init_array` of a PIE executable** always runs before the CBC image is loaded; a diagnostic that names this case (instead of the generic R8 warning, which appears only when R2 imports exist) is possible.
* **Start/end groups and `--as-needed`** of the original command line are not reproduced in the deferred link (§6). Needed only if a native archive set has circular dependencies.
* **Native code reading CBC data** by name stays an error (R3). Pointer passing or native-owned data (`31`) is the interface; an image-relative scheme for hand-written assembly is not planned.
* **Default-visibility table symbols of a shared product can be interposed** (§5.9). Making them non-preemptible (for example `-Bsymbolic` for the table references or hiding them in the wrap) would remove the case; not done because no product needs it.
* **Other `.cbc` producers.** The Cangjie compiler must write the 65-byte header if it produces images for this engine (outside this repository).
