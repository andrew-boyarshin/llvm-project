# 34. Native symbol table: CBC reaches product-defined native symbols by index

Status: **S1 and S2 implemented** (2026-12-02): engine opcode, 65-byte header, new descriptor and bind check; marking, `CBCNativeTable`, `ld.native`, the data helper, writer, wrap and the `__cbc_natives` table. **S3 and S4 are implemented too** (`-u` and `--export-dynamic-symbol` are gone; `__cbc_nat.*` and the slots are hidden). Verified on x86-64 (all suites, the engine's unit tests) and on the arm64 phone (`run-android.sh`). The text below is the design; deviations are in §6.1, answers to the open questions in §9. It replaces R2 of
`33-native-escape-hatches-overview.md` §5 (which proposed a `{name, address}` table) and makes R4 (hidden-symbol thunks)
unnecessary. It needs one engine change (E9): one new instruction, a longer image header, and a new host descriptor.

Numbering: "E9" in this document is the engine change of `13-engine-changes.md`; the E-series of `35-cjmp-engine-port.md` (E9 there is `native_data.c`) is a different list.

CBC is work in progress and **breaking changes are free**: there is no compatibility with older images or older host ELFs. The engine
rejects what it does not understand, and everything is rebuilt.

Decisions taken in review (they are fixed, the rest of this document follows from them):

1. The table is an **array of addresses** in the host ELF; the bytecode loads **item *i*** with a new instruction.
2. **Only symbols that the product itself defines** go through the table: native inputs, assembly, and the natives the partition
   generates. Everything else (libc, libm, libc++, any `DT_NEEDED` library, the application's own symbols) keeps today's by-name path.
3. **No `call.native`.** A call is `ld.native` followed by `call.c.indirect`; the engine's range check is cheap.
4. **`cbcDeps` is not reused.** The image header grows (§3.5).
5. **No compatibility with old images or old hosts.** One format, one descriptor layout; the ABI version is part of the descriptor magic (§3.6).

## 0. Summary

| # | Decision |
|---|---|
| D1 | The *table symbols* are the external names a CBC image uses that the link resolved against **native parts of the same product**: symbols of native inputs (`.o`, `.a`, `.S`), the partition's generated `__cbc_nat.<fn>` functions, and native-owned data (`__cbc_shared.*` slots, data in native inputs). They are marked by the link before codegen. |
| D2 | The host ELF holds `__cbc_natives[N]`, a read-only array of `N` pointers filled by the ELF linker. Table symbols may be `hidden`; nothing of them enters `.dynsym`. |
| D3 | One new instruction, `ld.native dst, #i`: `dst` = address of table entry *i* (function or data). A call to a table function is `ld.native rX, #i` + `call.c.indirect rX`. |
| D4 | The engine reads the table when it rewrites a method and folds the address into the code as an immediate (`MovImm`), as it does with the `dlsym` result today. No new run-time work. |
| D5 | The CBC image carries the native list as one string (NUL-separated names in index order) and a count, in the header. The engine derives the hash from it and compares it with the host descriptor, as it does for the exports. |
| D6 | A mismatch (descriptor magic, count, hash, or no table) is `CBC_INCOMPATIBLE_HOST`. There is no by-name fallback: a table symbol is defined in the ELF and may be hidden, so a name lookup could not find it anyway. |
| D7 | Every other external name is unchanged: `call.c @name`, `ld.fnptr @name`, the in-engine resolver for functions and the `__cbc_dlsym_*` helpers for data. |

What does **not** change, and therefore what this design does not risk: symbol search order for libc/libm/libc++, weak
references, `DT_NEEDED` handling, eager relocations for library symbols, and archive extraction for system libraries.

## 1. How it works today

### 1.1 CBC to native

Backend (`llvm/lib/Target/CBC/CBCAsmPrinter.cpp`, `encodeCall`): a call whose callee is a declaration becomes `call.c @name, stackWords`,
with `name` a string-pool offset patched by the file writer (`CBCFileWriter.cpp`, `NameRelocs`; 5-byte padded ULEB). An address-taken
function is `ld.fnptr @name` (`LD_FNPTR`, `CBCISelLowering.cpp`).

Engine (`cbc-engine/src/cbc/isa_rewriter.cpp`, `ResolveCSymbol`, once per call site when a method is rewritten): a definition of the
image wins; otherwise the image's resolver (`dlsym(host, name)` for a host-bound image); an address that is another image's trampoline
(`Trampolines::Resolve`) is interpreted, anything else is native.

Data: `CBCLowerGlobals.cpp` replaces every external variable by a call to a generated function `__cbc_dlsym_<name>` that calls `dlsym(NULL, name)` once
and caches the result in `__cbc_dlcache_<name>`.

### 1.2 What the link does to make `dlsym` work for product symbols

`CBCWrap.cpp` (`emitSharedWrap`): for each name in `CBCLinkResult::nativeSymbols` (symbols the link resolved against native inputs,
`CBCNative.cpp`) it passes `-u <sym>` and `--export-dynamic-symbol=<sym>`. The partition's natives are exported as `__cbc_nat.<name>`, the
shared-variable slots as `__cbc_shared.<name>` (31 §5). After O2 the `erase_if` over `out.nativeSymbols` in `CBCLink.cpp` (about line 377) prunes it of names that CBC code no longer references.

### 1.3 Native to CBC (for contrast, unchanged)

`.cbc.tramp`, `__cbc_exported_handles`, descriptor `__cbc_host` (`CBCWrap.cpp`, `trampolines.h`): positional table in the ELF, validated by count
and hash (`HashExports`). This design is its mirror image.

## 2. What is wrong with it (for product symbols only)

| Symptom | Cause |
|---|---|
| A `.hidden` / `-fvisibility=hidden` native function or variable, or an assembly symbol with `.hidden`, cannot be used from CBC (30 R1) | `dlsym` sees `.dynsym` only |
| `.dynsym` grows with names only the product uses: every native-input symbol CBC calls, `__cbc_nat.*`, `__cbc_shared.*` | same |
| Another image's or the executable's default-visibility symbol of the same name can interpose a product-internal function | name lookup |
| `-u` and `--export-dynamic-symbol` per symbol on the final link line | needed only because of the lookup |
| A name per call site (7 bytes) for symbols the link already knows exactly | names, not numbers |

None of this applies to libc and friends, which really are looked up by name in other libraries; that is why they stay as they are.

## 3. Design

### 3.1 Picture

```
CBC link (clang -c bitcode → ld.lld --cbc → partition / native inputs → O2 → CBC codegen)
   │  marks every CBC-side declaration that the link resolved to a native part of the product:  "cbc-native-slot"
   ├─ CBCNativeTable (codegen, after O2): sorts the marked, still-used declarations; !cbc.natives = !{!"__cbc_nat.f", !"asm_add", ...}
   ├─ ISel: use of a marked function/variable → LD_NATIVE #i;  call → LD_NATIVE + CALL_INDIRECT
   └─ image header: nativeNames (string), nativeCount
                                  │
Wrap module (CBCWrap.cpp) ────────┘  CBCLinkResult::natives (same order)
   @__cbc_natives = hidden constant [N x ptr] [ptr @__cbc_nat.f, ptr @asm_add, ...]      (strong references)
   @__cbc_host    = { magic 'CBH'+1, ..., natives, native_count, natives_hash }          (new descriptor layout)
                                  │
ld.lld -shared / -pie ────────────┘  strong references pull archive members; hidden definitions bind with R_*_RELATIVE
Engine bind (BindBuffer): check the magic, native_count and natives_hash against the image; keep host->natives
Rewriter: ld.native → MovImm dst, host->natives[i];  call.c.indirect → range check at run time (trampoline or native)
```

### 3.2 What is a table symbol

| In the table | Not in the table |
|---|---|
| declared functions and variables that the link resolved against a native input (`CBCNative.cpp`), whatever their visibility | libc, libm, libc++, any symbol of a `DT_NEEDED` library, symbols the application provides |
| partition outputs the CBC side calls: `__cbc_nat.<fn>` | functions and variables **defined** in the image (`call.c @name`, `ld.fnptr @name`) |
| native-owned data the CBC side addresses: `__cbc_shared.<g>` slots, data defined in native inputs | `llvm.*` intrinsics and the builtins the backend expands |
| | thread-local variables (still rejected, R10) |

The marking is done by the link, which is the only stage that knows (it already tracks this set: `nativeSymbols` plus the partition's renames). It sets
the attribute `"cbc-native-slot"` on the declaration (a function attribute, or a global-variable attribute) before codegen, like the existing
`"cbc"`, `"cbc-mode"` and `"cbc-export"` attributes. Names the link resolved against a library given by `-l` are **not** marked.

The list is built after O2 by a codegen pass, so inlining and dead-code elimination have already decided which symbols are used; the old pruning step
(the `erase_if` over `nativeSymbols` in `CBCLink.cpp`) goes away. Order: **sorted by name** (byte order), so the numbering and the hash depend only on the set of names.

### 3.3 The instruction

`ld.native` goes through the generated opcode table: the engine's `src/cbc/isa_opcodes.h` is edited and
`llvm/lib/Target/CBC/MCTargetDesc/CBCOpcodes.h` is regenerated from it.

| Instruction | Encoding | Meaning |
|---|---|---|
| `ld.native dst, #i` | `RegSymGroup [sel:dst] uleb(i)`; the selector `LoadNative` takes the unused slot `Unused2` (opcode numbers are generated, never hard-coded) | `dst` = address of table entry *i* |

It has the shape of `ld.fnptr dst, @name`, which is why the parser case is a copy of `LoadFuncPtr`. The two differ only in the operand and the source of the address:

| | `ld.fnptr @name` | `ld.native #i` |
|---|---|---|
| Operand | pool offset of a name | index into the native list |
| Address of | a function: the trampoline of an exported function of the image, or the resolver's value for a foreign one | a function **or a variable** of the product's native parts |
| Source | `ResolveCSymbol` (the image, then `dlsym`) | `host->natives[i]` |
| Fails when | no trampoline, or name unresolved | `i >= native_count` (bind-time error) |

A call to a table function:

```
ld.native   IR5, #3            ; address of __cbc_nat.f
call.c.indirect IR5, 0         ; trampoline of another image → interpreted, otherwise native
```

The target register is any integer register except `IRZ`, `IR_ACC` and the call's argument registers; LLVM already guarantees that for every indirect call
(`c2_calls.md` §4.2). The engine decides interpreted-or-native by the range check on every such call (a subtract, a compare and a shift per image, §6.5 there).
Direct `call.c @name` keeps its rewrite-time decision for all other callees.

Disassembly shows the name from the image's list: `ld.native IR5, #3 ; __cbc_nat.f`.

### 3.4 Rewriter semantics (engine)

`ld.native` emits `MovImm W64, dst, host->natives[i]`, exactly what `ld.fnptr` of a foreign function emits today. The table is final when the rewriter reads it: ld.so has
processed all relocations of the ELF before `dlopen` returns and `.data.rel.ro` is RELRO; binding happens at `engine_load()`, before any rewrite. An entry
that is 0 cannot occur (all references are strong, so the link fails first); the rewriter still fails with a message naming the entry if it sees one.

### 3.5 Image format: longer header

The 57-byte header has no free field that can carry the native list, so it grows by 8 bytes for **all** images. There is a single format and the image version stays 1 (breaking
changes are free). A stale image is still caught: the engine already reads `poolOffset` and now requires 65, so an image with the old 57-byte header is rejected with a clear message.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `'C''B''C'` + version `0x01` (**unchanged**) |
| 4–55 | | unchanged |
| 56 | 1 | `coverageId` (ULEB `0`) |
| 57 | 4 | `nativeNames`: s32 pool offset of a string, `name0\0name1\0…`; −1 = none |
| 61 | 4 | `nativeCount`: u32 |
| 65 | | pool starts (`poolOffset` = **65**) |

With no old images to read, the change is a constant, not a per-file value:

| Place | Change |
|---|---|
| `src/engine/image/cbc_file.h:938` `POOL_OFFSET_ADJUSTMENT` (used through `OFFSET_ADJUSTMENT` in `src/engine/decode/decoder.cpp:16` and directly at `src/engine/engine.cpp:261`; re-grep for `OFFSET_ADJUSTMENT` and `poolOffset` when implementing) | 57 → 65 |
| `src/engine/engine.cpp` `TryReadCbcFile` | magic `CBC\x01` as today; read the two new fields after `coverageId`; reject a file whose `poolOffset` is not 65 (a stale image) |
| `tools/extract_cbc.py` (`HEADER_SIZE`, `POOL_OFFSET`), `tools/cbc_stats.py` (`HEADER_SIZE`) | 65 |
| `llvm/lib/Target/CBC/CBCFileWriter.cpp` | `Base = 65`, `Header(65)`, `putU32(8, 65)`, write the two fields; the magic stays `CBC\x01` |
| any CBC reader in LLVM (`llvm-objdump` CBC support, doc 27; `cbc-ld`) | same constants; check when implementing |

Any other producer of `.cbc` files (the Cangjie compiler) must write the same header; that is outside this repository and outside this design.

The engine derives the hash from the string with `HashExports`'s FNV-1a (entries each followed by NUL), so the image stores no hash field. When the list is
empty `nativeNames = -1`, `nativeCount = 0`.

A cheaper variant exists (appending the two fields to the region trailer at the end of the file, which would shift no offsets), but the decision is the header (A).

### 3.6 Host ELF

`CBCWrap.cpp` adds, next to `__cbc_exported_handles`:

```llvm
@__cbc_natives = hidden constant [N x ptr] [ptr @__cbc_nat.f, ptr @asm_add, ptr @tbl, ...], section ".data.rel.ro", align 8
```

and the descriptor `__cbc_host` (the engine's `HostDescriptor`) gets a new layout. The **ABI version is part of the magic**; the separate `abi` field is
removed:

```c
typedef struct CbcHostDescriptor {   /* 56 bytes, no padding, on both architectures */
    uint32_t magic;                  /* bytes 'C' 'B' 'H' 0x01: "CBH" + host ABI version, which stays 1 (was 'CBCH' + a separate abi field) */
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

Any other magic value (an older or newer host ABI, or not a descriptor) is `CBC_INCOMPATIBLE_HOST`. The version stays 1 (breaking changes are free); a stale host is still rejected because its first word is the old `'CBCH'`. The next incompatible change to the layout bumps the last magic byte. `CBC_HOST_MAGIC` in
`src/interpreter/trampolines.h` and `HostMagic` in `CBCWrap.cpp` change together, and so does the struct on both sides. The executable wrap (`emitExecutableWrap`) emits the same descriptor and table.

Linking:

* every entry is a **strong** reference to a symbol defined in the product, so a missing one is an `ld.lld` error and an archive member that defines one is extracted without
  `-u`;
* `hidden` definitions bind with `R_*_RELATIVE`; the partition's `__cbc_nat.*` and the slots can be made `hidden` and are no longer passed to `--export-dynamic-symbol`;
* symbols the product exports for other reasons stay default-visibility.
* **Which table symbols stay in `.dynsym` (S3).** None are added: the deferred link passes no `--export-dynamic-symbol` and no `-u` for table symbols. A native symbol that the product exports is exported because its own object says so (default visibility in a shared product, `-rdynamic` for the executable wrap, which the wrap always passes). The deferred link sees the version script since doc 36 D1 step 4 (2026-12-03: a regenerated copy with `__cbc_host` and `__cbc_lib_start` added), so a script that makes a native input's symbol local does hide it.
* the final link line keeps `--no-as-needed`, the library list and `-z nodelete` (they exist for the by-name path and the trampoline table).

### 3.7 Backend and link

| Stage | Change |
|---|---|
| `CBCNative.cpp`, `CBCPartition.cpp` (link) | remove the "is referenced from CBC code but is hidden" error (`CBCNative.cpp`, 30 R1) and the `.protected` workaround that T8 accepts (`STV_PROTECTED` stays accepted, it is just no longer needed); set `"cbc-native-slot"` on every CBC-side declaration resolved against a native part; make the generated natives `hidden`; keep reporting the set (now `CBCLinkResult::natives` is produced from codegen, §below) |
| new `CBCNativeTable` pass (`llvm/lib/Target/CBC/CBCNativeTable.cpp`), before `CBCLowerGlobals` | collect marked, used declarations, sort, write `!cbc.natives` |
| `CBCLowerGlobals.cpp` | an external variable with the attribute becomes `call i64 @llvm.cbc.native.addr(i32 idx)` (new target intrinsic; there is no `IntrinsicsCBC.td` today); unmarked variables keep the `__cbc_dlsym_*` helper |
| `CBCISelLowering.cpp` | the intrinsic and `GlobalAddress` of a marked function select `LD_NATIVE idx`; a call to a marked function becomes `LD_NATIVE` + `CALL_INDIRECT`; unmarked callees keep `CALL` / `LD_FNPTR` |
| `CBCAsmPrinter.cpp`, `CBCFileWriter.cpp` | encode `LoadNative`; write the 65-byte header and the native list string; return `CBCFileBuildResult::natives` in index order |
| `CBCLink.cpp` / `CBCLink.h` | `CBCLinkResult::natives` replaces `nativeSymbols`; the `erase_if` pruning of `nativeSymbols` in `CBCLink.cpp` is no longer needed |
| `CBCWrap.cpp` | emit `__cbc_natives` and the new descriptor fields; drop `-u` and `--export-dynamic-symbol` for these symbols |

### 3.8 Engine (E9)

| File | Change |
|---|---|
| `src/cbc/isa_opcodes.h`, `isa_parser.cpp/.h`, `isa_disasm.*`, `isa-scan`, mock parsers | `LoadNative(IReg, uint32_t)` (the list `c2_calls.md` §4.4 gives for `call.c`) |
| `src/cbc/isa_rewriter.cpp` | `LoadNative` → `MovImm` of `host->natives[i]` |
| `src/engine/engine.cpp`, `image/cbc_file.*`, `decode/decoder.cpp` | longer header (§3.5) |
| `src/interpreter/trampolines.h`, `src/runtimesupport/impl/entrypoint.cpp` (`BindBuffer`) | the new descriptor (§3.6); check magic, `count`, `native_count` and both hashes; `CBC_INCOMPATIBLE_HOST` on any mismatch, or when the image has natives and the host has no table |
| `agents/13-engine-changes.md` (this directory) | new section **E9** |

## 4. What changes for users

| Topic | Before | After |
|---|---|---|
| Hidden native symbol (`.hidden` assembly, `-fvisibility=hidden` C, generated natives) | cannot be reached | reachable |
| `.dynsym` | lists `__cbc_nat.*`, `__cbc_shared.*`, native-input symbols CBC calls | lists them only if the product exports them for another reason |
| libc / libm / libc++ symbols | by name (`call.c @name`, `dlsym`) | **unchanged** |
| Product-internal name clash with another image | possible interposition | none for table symbols |
| Remote CBC (`--cbc-host-only` ELF) | pairs by exports | pairs by exports **and** the native list; a different list, or a host with another descriptor magic, is `CBC_INCOMPATIBLE_HOST` |
| Old `.cbc` images and old host ELFs | | not loadable; rebuild (breaking changes are free) |
| Call to a table function | `call.c @name` (decided at rewrite) | `ld.native` + `call.c.indirect` (range check on each call) |
| Image size | `call.c @name`: 7 bytes per call | `ld.native` 3 bytes + `call.c.indirect` 3 bytes, but the load is shared: 500 calls of one native function took 4 bytes less per call (18 225 against 20 225 bytes), because the address stays in a register; names appear once in the header list |
| Cost per call | resolved at rewrite time | no measurable difference: a native leaf called 20 million times took 230 ns per call both ways (x86-64, debug engine) |

### 4.1 What this design does not change

* **Native code reading CBC data.** Assembly that reads a C global (`OPENSSL_armcap_P`, doc 35 X7) still fails with "references CBC data ...; CBC globals have no ELF address". The table goes CBC → native only; the native-owned data object of doc 35 (E9) remains the way.
* Everything in doc 35 X1 (dead-code elimination) and X2 (default visibility). The table needs neither.

## 5. Alternatives considered

| Alternative | Why not |
|---|---|
| Every external symbol through the table (first version of this document) | needs weak/strong rules, changes symbol search order for libc and preloaded allocators, makes library relocations eager, and a by-name fallback; none of that is needed to reach hidden symbols |
| `{name, address}` pairs (original R2) | a name search at rewrite time, names twice in the product |
| Hidden-symbol thunks (R4) | a second symbol and a jump per call, data impossible, `.dynsym` grows |
| Dedicated `call.native` | the range check of `call.c.indirect` is cheap (decision 3) |
| Reuse `cbcDeps`, or encode the fingerprint in a marker method | rejected in review; the header grows |
| Support old images and old hosts side by side (per-file pool offset, abi field, by-name fallback) | not needed: CBC is work in progress and breaking changes are free |
| Names only in the ELF, no image data | a relink that reorders the table would call a wrong function without a diagnostic |
| Fingerprint appended to the region trailer | no pool shift, but the decision is the header |

## 6. Delivery order

**S1 and S2 land together:** the engine of S1 rejects every image and host ELF of the old layout (poolOffset 57, descriptor magic `CBCH`), so the suites are red between installing S1 and having S2. S1 is built and unit-tested alone, but installed into the SDK together with S2. After S2, each step builds and passes `cbc-stdlib-tests/run.sh`, `native/run.sh`, `standalone/run.sh`, `abi-parity/run.sh` and `run-android.sh`.

| Step | What | Engine | Result |
|---|---|---|---|
| S1 | **Done.** E9 engine part: header constant 65 (and the `poolOffset` check), `LoadNative`, the new descriptor, bind check. Test with a hand-made image and a hand-made table. | yes | the engine runs `ld.native` |
| S2 | **Done.** Backend, writer and wrap: marking, `CBCNativeTable`, `LD_NATIVE`, new header, intrinsic for data, new descriptor, table. Every existing test image is regenerated. | no | product natives go through the table; hidden natives work |
| S3 | Drop `-u` / `--export-dynamic-symbol` for these symbols; make `__cbc_nat.*` and the slots `hidden`. | no | `.dynsym` shrinks. **Done.** |
| S4 | **Done.** Documentation: 29, 30 (R1/R2), 31 §5, 33, `13` E9, `cbc-engine/agents/c2_calls.md`, `cbc_file_format.md`. | no | |

### 6.1 What the implementation did differently

* **Data through a function.** There is no `llvm.cbc.native.addr` intrinsic. `CBCLowerGlobals` gives a marked variable the same helper as before (`__cbc_native_addr_<name>`), but the helper returns the address of a nameless function declaration `__cbc_native_slot.<name>` that carries `cbc-native-idx`; ISel loads it with `ld.native #i` like a function address. Opaque pointers make the type difference irrelevant.
* **Numbering by attribute.** `CBCNativeTable` writes `!cbc.natives` and sets `"cbc-native-idx"="i"` on every used marked declaration; ISel and the AsmPrinter read the attribute, not the metadata. Calls to a marked function are `LD_FNPTR` (printed as `ld.native`) plus `CALL_INDIRECT`.
* **No new machine instruction.** `LD_FNPTR` is encoded as `ld.native` when its function has `cbc-native-idx`.
* **Marking.** `CBCLink.cpp` marks `nativeSymbols`, and every declaration named `__cbc_nat.*` or `__cbc_shared.*`, before codegen; `CBCLinkResult::natives` is read back from `!cbc.natives` after codegen.
* **The wrap fails cleanly.** `__cbc_embed_load` now checks the status of `engine_load()` and aborts with a message (`dprintf`); it used to call the unbound trampoline and crash.
* **Interposition.** A table entry for a *default-visibility* native symbol of a shared product is a dynamic `R_*_64` relocation against a preemptible symbol, so another library or the executable that defines the same name would win. Hidden symbols and the partition's `__cbc_nat.*`/slots (hidden since S3) are not affected. Before this change `dlsym` of the host handle found the product's own symbol first.
* **ifunc.** A native ifunc used from CBC is now bound through an `IRELATIVE` relocation: its resolver runs when relocations are processed (as in a native link), not at the first `dlsym`. `auto_ifunc.c` needed `__builtin_cpu_init()` in its resolver for that reason; the same source fails when built natively.
* **S3.** The wrap passes no `-u` and no `--export-dynamic-symbol` for table symbols (the executable wrap too); `CBCLink.cpp` no longer prunes `nativeSymbols` after O2 (the table lists only used symbols), and `nativeSymbols` is only the list of names to mark. `CBCPartition.cpp` makes the `__cbc_nat.*` functions, the renamed ifuncs and the slots hidden. `--cbc-print-natives` prints the table (`cbc-native: #i name`), which is what `lld/test/ELF/cbc-native-table.ll` checks.
* **A latent bug found by the lit test.** `CBCLowerGlobals` returned early in a module that defines no variable, before it replaced the uses of external variables (a minimal IR module crashed in ISel). The replacement now also runs in that case.
* **No `llvm/test/CodeGen/CBC/native-table.ll`.** Bare `llc` aborts in ISel on any function address or call of a marked function (non-ELF triple, `shouldAssumeDSOLocal`; the X17 caveat of doc 36). The table is tested through the real link instead: `lld/test/ELF/cbc-native-table.ll`.
* **Tests that changed.** The "hidden native symbol" error is gone (`native/run.sh` `hidden-native-*`, `lld/test/ELF/cbc-native-input.s`); `native/hidden_table.{S,c}` covers hidden functions and data, address-taken calls, `-O0/-O1/-O2`, no name in `.dynsym`, `ld.native` in the image, and the four clean-error cases (old host magic, bad `natives_hash`, bad `native_count`, old 57-byte image). `run-android.sh` runs `hidden_table` on the phone. `standalone/run.sh` and `abi-parity/run.sh` had a stale default prefix.
* **Unit tests.** `cbc-engine/test/ld_native_test.cpp` (disassembly of `ld.native`, the descriptor layout) compiles but was **not run**: the engine's test binary is built only by `build.py --run-tests`, which `cbc-engine/AGENTS.md` forbids calling directly.

## 7. Tests

| Test | Checks |
|---|---|
| `native/hidden_asm.S`: `.hidden` assembly function and variable used from CBC | the headline case (30 R1 was an error) |
| `-fvisibility=hidden` native C input; a Level 1 product | same for compiled and generated natives |
| `readelf --dyn-syms` of a Level 1 product has no `__cbc_nat.*` | D2 |
| a native input function called, its address passed to `qsort`, a native variable read and written | `ld.native` for code and data |
| an archive member needed only by a hidden native | strong reference pulls it without `-u` |
| libc, libm, libc++ calls and data (`stdout`, `environ`) | unchanged path; no regression |
| remote CBC with a relinked ELF whose table is reordered | `CBC_INCOMPATIBLE_HOST` |
| a stale image (57-byte header, `poolOffset` 57) and a stale host (old descriptor magic) | clean error, `CBC_INCOMPATIBLE_HOST` |
| `extract_cbc.py` / `cbc_stats.py` on a new image | tools updated |
| `standalone/run.sh`, `abi-parity/run.sh`, `run-android.sh` | regression |
| lit: `lld/test/ELF/cbc-native-table.ll` (`llvm/test/CodeGen/CBC/native-table.ll` is not possible with bare `llc`, §6.1) | marking, numbering (sorted, only used symbols), partition names, no table without natives |

Every row of this table is implemented in `cbc-stdlib-tests` (`native/run.sh`, `standalone`, `abi-parity`, `run-android.sh`) or in `lld/test/ELF`, and the engine's `test/ld_native_test.cpp`; the size row is measured in §4.
| size of an image with native inputs before and after | measure the claim in §4 |

## 8. Risks

| Risk | Mitigation |
|---|---|
| Header growth touches the engine's file reader and every consumer of the constant 57 | one constant and a few uses (§3.5), found by grep; every image in the tests is regenerated by S2; done first (S1) |
| Two ways to call native code (`call.c @name` for libraries, `ld.native` + indirect for product symbols) | the split is exactly "defined in the product" versus "found by name"; the marking is made in one place (the link) |
| `call.c.indirect` is slower than a folded direct call | measured cost model: the range check is a subtract, a compare, a shift; verify with the existing `run-android.sh` call benchmarks |
| PIE executable wrap with `__cbc_natives` referencing hidden symbols of the executable | ordinary relative relocations; test on both architectures |
| A symbol is marked but the native part does not define it after all | strong reference: `ld.lld` error at the final link |

## 9. Open questions

| # | Question | Leaning |
|---|---|---|
| Q3 | Should `ld.fnptr @name` also accept table symbols by name (keeping one load instruction)? | no: the name is not in the pool of a product symbol that is hidden. **Decided: no.** |
| Q1 | Can `__cbc_shared.<g>` slots be `hidden`? They are filled by `__cbc_native_bind`, a priority-0 constructor of the product, and referenced by the ELF linker | yes. **Answered (S3):** they are hidden; `l1_shared*` pass, `.dynsym` has none |
| Q2 | Native-owned data that is written by CBC and read by native code, with copy relocations in a PIE | table entry is the address, so copy relocations do not matter; test. **Answered:** `native/table_main.c` in a PIE executable (native writes, CBC reads and writes, native reads), default and hidden visibility |

## 10. Effect on other documents

| Document | Change |
|---|---|
| `33-native-escape-hatches-overview.md` | R2 points here; R4 closes ("unnecessary once 34 is done") |
| `30-native-inputs-and-asm.md` §9 R1/R2 | "must be default visibility" lifted when 34 lands |
| `31-native-functions.md` §5 | `__cbc_nat.*` / `__cbc_shared.*` export rules |
| `29-c2-calls.md` §2 | add `ld.native` |
| `13-engine-changes.md` | E9 |
| `cbc-engine/agents/c2_calls.md` §4, §6.1, §6.2, §10 | instruction, resolution, descriptor (magic carries the ABI), header |
| `cbc-engine/agents/cbc_file_format.md` §2 | 65-byte header, magic version unchanged |
| `cbc-stdlib-tests/remaining-issues.md` | nothing to remove: it lists no hidden-symbol limitation |
