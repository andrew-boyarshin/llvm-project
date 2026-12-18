# 03 — The `.cbc` File and Image Format

Byte-exact specification of the `.cbc` image that ClangCBC produces and the CBC engine loads: header, string pool, terms, definitions, hash tables, index arrays, the way the writer names methods (real names or short tokens), shares code objects, lays out the data image and the pointer fix-up chain, and the per-field sizes that decide the image size. It is written from `llvm/lib/Target/CBC/CBCFileWriter.{h,cpp}` (the only producer in this repository) and from the engine's readers (`cbc-engine/src/engine/engine.cpp` `TryReadCbcFile`, `src/engine/decode/{reader,decoder}.cpp`, `src/engine/terms.cpp`, `src/engine/image/cbc_file.h`); where the two disagree, the engine wins. It does not specify instruction encodings (`02-isa-encoding.md`), what the link does with the image (`24-lld-integration.md`), the host ELF around it (`25-cbc-native-libraries.md`), or whole-image size measurements (`39-cjmp-engine-size.md`).

Related: `02-isa-encoding.md` (encodings of `call.c`, `ld.fnptr`, `initstr`, `lea.static`), `13-engine-changes.md` (E3, E8, E10, E12 header checks, E13 safepoint maps), `24-lld-integration.md` (short names, ICF, `-Map`, `--cbc-emit`), `25-cbc-native-libraries.md` (exports and trampolines), `30-native-inputs-and-asm.md` (the native table), `07-ir-passes.md` (data image, `__cbc_image_init`, pointer fix-ups), `39-cjmp-engine-size.md` (what the format costs), `01-cbc-platform-facts.md` (engine as a target, limits).

## 1. Overview and conventions

```
offset 0   ┌──────────────────────────────┐
           │ header (65 bytes)            │
offset 65  ├──────────────────────────────┤ ◀── poolOffset (must be 65)
           │ pool: strings, terms, AOT    │     all intra-file references are pool
           │ data, field defs, code       │     offsets (u32 / uleb) or table indices
           │ blocks, method defs, type    │     (uleb)
           │ defs                         │
           ├──────────────────────────────┤
           │ type index (hash table)      │ ◀── typeIndexOffset (absolute)
           │ 5 AOT tables (hash tables)   │ ◀── *AotTableOffset (absolute)
           │ method-ref offset array      │     (empty: ClangCBC writes no method references)
           │ field-ref offset array       │
           │ term offset array            │
           │ extension sequence           │ ◀── extensionOffset (absolute)
           │ (pad to 4)                   │
           │ region trailer               │ ◀── regionOffset (absolute)
           └──────────────────────────────┘
```

* All integers are little-endian. `uleb` / `sleb` are LEB128. A *pool offset* is relative to the start of the pool (file offset 65); an *absolute offset* is a file offset. The file is smaller than 4 GiB (all positions are `u32`).
* A **padded ULEB** is a ULEB with redundant continuation bytes so that its width is fixed before its value is known (`0x80|b0, …, bn`). The engine's `ReadULEB` accepts it. The writer uses it for the callee-name operand of `call.c` / `ld.fnptr` (§12.2).
* The pool is one untagged byte buffer: no per-object tag, section table or length prefix. The kind of an object comes only from the index or instruction that points at it. Every "section base" in the engine (`GetCodeSectionOffs()`, `GetStringSectionOffs()`, …) is the same `poolOffset`.
* One writer, one format, magic `CBC\x01`. The engine does no version check and has no compatibility mode: the only stale-image check is `poolOffset == 65` (§2), so breaking changes need no migration (§19 would add a dialect field).
* A C/C++ image has **one type** (`$cbc.ex:Entry.<hash>`, §8.4) holding every function as a static C-kind method (`01 §5`), at most one more type for the data image, and four atomic record types. There are no method references, no AOT data, no extensions.
* Tools: `cbc-engine/tools/cbc_stats.py` (labels every byte of an image; refuses a layout it does not know), `tools/extract_cbc.py` (pulls an image out of a host ELF; `HEADER_SIZE = POOL_OFFSET = 65`), `tools/dis/disasm` (type and method tables with the code of every method). `ld.lld --cbc --cbc-emit=<file>` writes the image next to the product; `-Map=<f>` writes `<f>.cbc` (§12.4).

## 2. Header

65 bytes, written by `buildCBCFile` (`Base = 65`):

| Offset | Size | Field | Value written for a C/C++ image |
|---|---|---|---|
| 0 | 4 | magic | `43 42 43 01` |
| 4 | 4 | `typeIndexOffset` u32 | absolute offset of the type index |
| 8 | 4 | `poolOffset` u32 | **65** |
| 12 | 4 | `directCallAotTableOffset` u32 | absolute (empty table) |
| 16 | 4 | `virtualCallAotTableOffset` u32 | absolute (empty table) |
| 20 | 4 | `interfaceCallAotTableOffset` u32 | absolute (empty table) |
| 24 | 4 | `staticFieldAotTableOffset` u32 | absolute (empty table) |
| 28 | 4 | `instanceFieldAotTableOffset` u32 | absolute (empty table) |
| 32 | 4 | `extensionOffset` u32 | absolute offset of the extension sequence |
| 36 | 4 | `regionOffset` u32 | absolute offset of the region trailer |
| 40 | 4 | `mainTypeName` s32 | pool offset of the entry type's name if the image has a method named `main`, else −1 |
| 44 | 4 | `cbcDeps` s32 | −1 (the engine reads it; nothing uses it) |
| 48 | 4 | `aotDeps` s32 | −1 |
| 52 | 4 | `foreignLibs` s32 | pool offset of a `':'`-separated string of the native libraries the link names (SONAMEs, then unresolved `-l` stems), or −1; see below |
| 56 | 1 | `coverageId` uleb | `00` |
| 57 | 4 | `nativeNames` s32 | pool offset of the native table's names, `name0\0name1\0…` in `ld.native #i` order, or −1 |
| 61 | 4 | `nativeCount` u32 | number of native names (0 with −1 above) |
| 65 | | pool starts | |

* **Why the pool must start at 65.** The AOT entries and the dependency strings are read with the constant `POOL_OFFSET_ADJUSTMENT = 65` (`cbc-engine/src/engine/image/cbc_file.h`, used by `decode/decoder.cpp` and `engine.cpp`) while everything else uses the header's `poolOffset`. `TryReadCbcFile` therefore rejects any other value with "pool offset N, expected 65: it was built by an older toolchain" (an image with the old 57-byte header, which had no native fields, fails here). Any other producer of images for this engine must write the same header.
* **`foreignLibs`.** For ClangCBC the link request's `aotDeps` list (`cbc.aotDeps` module metadata, `lld/CBC/CBCLink.cpp`) goes into this slot, not into `aotDeps`. At load (`Loader::Build`, unless `engine.cbc.only` is set) the engine opens every token as a shared object, as a SONAME first (`libncurses.so.6`), then as `lib<stem>.so`, silently; the current executable and libc are always searched first. `ResolveCSymbol` step 2 searches these objects for symbols the image does not define (`01 §11`, `24 §3.5`). The engine marks the mechanism for removal (`FIXME` in `Loader::Build`): a product's symbols come from its host ELF's `DT_NEEDED` closure through the resolver (`25 §-`).
* **Native table.** `nativeNames` / `nativeCount` carry the product's native symbols for `ld.native #i`. The image stores no hash of them; the engine derives it from the string with the exports' FNV-1a and compares it with the host descriptor. Protocol and descriptor: `30 §5.6`, `30-native-inputs-and-asm.md`.

## 3. Strings

```
uleb  length
u8[]  bytes        (no terminator, no encoding validation)
```

Referenced by pool offset: `u32` in definitions and field references, `uleb` in terms, method tags, `InitString` and the callee-name operand. The writer deduplicates identical strings (`addString`). Arbitrary binary blobs are legal strings: the data image (§14) and the native list (§2) are stored this way.

## 4. Terms

### 4.1 Term identifiers

A term id (`RefId<Term>`, `uleb`) is a builtin (0–20) or `21 + i`, where `i` indexes the term offset array (§10). `FirstTermId = 21` is `FIRST_NON_PRIMITIVE_TERM_ID` in the engine and in `CBCFileWriter.cpp`.

| Id | Builtin | Flat size | Id | Builtin | Flat size |
|---|---|---|---|---|---|
| 0 | `Nil` (no type, e.g. no super type) | — | 11 | `UChar32` | 4 |
| 1 | `Void` | 0 | 12 | `I64` | 8 |
| 2 | `Unit` | 0 | 13 | `U64` | 8 |
| 3 | `Nothing` | — | 14 | `IAddr` | 8 |
| 4 | `Bool` | 1 | 15 | `UAddr` | 8 |
| 5 | `I8` | 1 | 16 | `BString` | 8 |
| 6 | `U8` | 1 | 17 | `F16` | 2 |
| 7 | `I16` | 2 | 18 | `F32` | 4 |
| 8 | `U16` | 2 | 19 | `F64` | 8 |
| 9 | `I32` | 4 | 20 | variadic label | — |
| 10 | `U32` | 4 | | | |

The writer uses only `I8`/`I16`/`I32`/`I64` (the atomic records), `U64` (the data image) and the pool terms below.

### 4.2 Term encodings

Each pool term is `u8 tag` + payload; subterm references are `uleb` term ids. The engine decodes many more tags (`terms.cpp`: generics, type variables, boxes, nullables, Cangjie arrays, `AOT_REF`/`AOT_REC` 2/0xe, `C_POINTER` 6, enums 0x15–0x17) for the Cangjie producer; the C target produces these:

| Tag | Name | Payload | Used for |
|---|---|---|---|
| `0x01` | `REF` | `uleb nameStringOffset` | the owner type of field references and of the method signature: `$cbc.ex:Entry.<hash>`, `$cbc.ex:Data.<hash>` |
| `0x04` | `VARRAY` | `uleb length`, `uleb elem` | the data image, `VArray<U64, N>` |
| `0x0C` | `FUNCTIONAL` | `u8 paramCount`, `paramCount × uleb param`, `uleb ret` | the one signature of every method (below) |
| `0x0D` | `REC` | `uleb nameStringOffset` | the atomic access records `$cbc:A8..A64` |
| `0x12` | `TUPLE` | `uleb count`, `count × uleb elem` | `(U64, U64)`, the typed slot that `InitString` fills |
| `0x14` | `FST` | `uleb termId` | fixed-size wrapper of the `VARRAY` of the data image |

* `REF` / `REC` must agree with the definition's kind: a `REF` to a RECORD type, or a `REC` to a CLASS, fails resolution (`REF_REC_MISMATCH`).
* Keep every method's `arity` at 0: a non-zero arity adds hidden type-info parameters to the ABI.
* **The signature of a C method is not interpreted.** C-kind methods are called with the host register convention (`01 §5`); the engine does not read their signatures. Every method definition therefore points at the same term, `FUNCTIONAL(0 params; ret I64)` (bytes `0c 00 0c`, pool term 0, id 21).

The pool terms the writer emits, in order: `FUNCTIONAL(0; I64)`, `REF` Entry; with a data image `REF` Data, `VARRAY(N, U64)`, `FST`; with a blob or relocation list `TUPLE(U64, U64)`; then `REC` for `$cbc:A8`, `A16`, `A32`, `A64` (`N = max(1, ceil(imageBytes / 8))`).

## 5. References

### 5.1 Method references (read by the engine, not written by ClangCBC)

```
u32   nameStringOffset
u8    flags            SRET=0x01 HAS_OUTER_TI=0x02 HAS_FTVARS=0x04 abiKind=0x38 (3 bits, C=7) AOT=0x40
uleb  refTypeTermId
uleb  signatureTermId
[uleb tvarsTermId]     only if HAS_FTVARS
```

Calls between C functions name their callee in the instruction (`call.c @name`, §12.2), so the method-reference array is empty and the region trailer says 0. Method references, `FOREIGN` definitions and per-call AOT data (§7) were the old route for native calls, which the C2 contract removed (`01 §5`); the engine still reads them for images from other producers.

### 5.2 Field references

```
u8 tag
  0x00 SINGLE:      u32 nameStringOffset, uleb refTypeTermId, uleb fieldTypeTermId
  0x01 CONST_INDEX: u32 index,            uleb refTypeTermId, uleb fieldTypeTermId
  0x02 MULTI:       uleb count, count × uleb fieldRefIndex
  0x03 NONE:        uleb sigTermId
```

The C target writes `SINGLE` only, in this order (the index is the operand of the instruction):

| Index | refType | name | fieldType | Used by |
|---|---|---|---|---|
| 0 (only with a data image) | `REF $cbc.ex:Data.<hash>` | `image` | `FST(VARRAY(N, U64))` | `lea.static` (`LEA_IMAGE`, hard-coded index 0) |
| next 4 | `REC $cbc:A8`, `A16`, `A32`, `A64` | `v` | `I8`, `I16`, `I32`, `I64` | atomic access on a raw pointer (opcodes 0x65–0x6D) |

Without a data image the four atomic references start at index 0 (`CBCAsmPrinter.cpp` `moduleHasImage` decides the base). Native data symbols and native function addresses do not use field references: they are `ld.native` table entries (`30 §5`), and `ld.fnptr` takes a callee name (§12.2). The field-reference count is a full 32-bit value (E3).

## 6. Field definitions

```
u32   nameStringOffset
u8    regionId = 0
uleb  fieldTypeTermId
u8    flags        access PUBLIC=1 PRIVATE=2 PROTECTED=3 (low 2 bits), STATIC=0x04 FINAL=0x08 AOT=0x20
u8    0            tag terminator (the engine asserts: constant values are not supported)
```

Written: `image` (`PUBLIC|STATIC` = 5, type `FST(VARRAY)`) in the Data type, and `v` (flags 1, builtin type) in each atomic record.

## 7. AOT data entries and tables

An AOT entry is a pool object `u32 referenceIndex` followed by, by table: direct call `u32 linkageNameStringOffset`; virtual call `u16 methodNum, u16 extDefNum`; interface call `u16 interfaceMethodNum`; static field `u32 linkageNameStringOffset`; instance field `u32 ordinal`. Each table is a hash table (§9) keyed by `referenceIndex` (identity hash) whose entries are pool offsets of such objects; the engine compares the `u32` at `entryOffset + 65` (`FindAotData`). ClangCBC writes **all five tables empty** (`u32 1, u32 0, u32 0`, 12 bytes each): native symbols are reached through `ld.native`, `call.c` and the resolver, not through AOT data.

## 8. Method code, definitions and types

### 8.1 Code block

A method's code block is a pool object (`codeBlock`, read by `Reader::Read<Code>`):

```
uleb   untypedSlotCount        8-byte frame slots (outgoing args first, then spills)
uleb   stackAllocSigsCount
uleb[] stackAllocSigs          term ids of the typed frame slots
uleb   0                       ohmSlotCount
u8     usedNonVolIRegMask      bit i = IR(8+i), i in 0..5 (bit 5 = IR13, an ordinary callee-saved register; E8)
u8     usedNonVolFRegMask      bit i = FR(8+i), i in 0..7
uleb   maxCalleeStackArgsCount
u8     mayHaveNativeCalls      the writer stores 1 when the method has state points
uleb   untypedMemSize          E8: byte size of the frame's untyped memory block, a multiple of 16, 0 if none
u8     usesAlloca              E8: 0 or 1
uleb   codeSize
uleb   0                       literalsOffset (unused)
u8[]   code                    codeSize bytes of CBC bytecode
uleb   sourceInfoBytes         0 (else pairs: uleb cbcPos, uleb sourceLine)
uleb   exTableBytes
  repeat: uleb start, uleb end, uleb target        positions in `code`
uleb   livenessBytes
  repeat: uleb cbcPos, u16 regMask, uleb nSlots, nSlots × uleb slot,
          uleb nPairs, nPairs × (uleb base, uleb derived)
uleb   stackPtrsBytes          0 (else: uleb cbcPos, uleb nResources, nResources × uleb resource)
```

The engine fails at load (`FATAL`) when `untypedMemSize` is not a multiple of 16 or `usesAlloca` is neither 0 nor 1 (`13 §5.1`).

For C/C++ methods:

* `stackAllocSigs` is empty except in the image-init method, which declares one `TUPLE(U64, U64)` slot per blob (§14.1).
* `untypedMemSize` is the static addressable frame (`04 §5.2`): allocas that survived `SROA`/`mem2reg`, byval copies, sret buffers, variadic buffers. It is a byte size, not a slot count. `usesAlloca` is 1 exactly when the bytecode contains `alloca`, `stacksave` or `stackrestore` (including the `stacksave` that a `setjmp` function emits).
* **Liveness map.** A method without typed slots has a zero-length map; the engine treats that as an empty record at every state point. A method with typed slots (only the image-init method) keeps one empty record `{pos, 0x0000, 0, 0}` per state point, because the engine scans always-live typed-slot references only when a record exists. A state point is the position right after a call. Records are sorted by position. The rule and the engine side: `01 §5.1`–`§2`, `01 §5.1`.
* Stack pointer info is always empty; source info is always empty.
* Exception table: one triple per protected call (`08 §5`). When the image prologue is prepended to a method (§14.1), the writer shifts its regions and state points by the prologue's size.

### 8.2 Method definitions

```
u32   nameStringOffset          the method's image name (§12)
u32   typeNameStringOffset      owner type name: the Entry type, the same for every method
u8    regionId = 0
uleb  signatureTermId           21 (the one signature, §4.2)
u16   flags
tags (u8 tag, payload), terminated by u8 0:
  0x01 code            uleb poolOffset of the code block
  0x02 sourceFullName  uleb stringOffset
  0x03 sourceFile      uleb stringOffset
  0x04 linkageName     uleb stringOffset
  0x05 arity           uleb
```

The C target emits only tag `0x01`. If a producer emits `sourceFile`, it emits `sourceFullName` too.

Flags (`u16`): bits 0–1 access `PUBLIC=1 PRIVATE=2 PROTECTED=3`; `FINAL=0x0008`, `FOREIGN=0x0010`, `ABSTRACT=0x0020`, `SRET=0x0040`, `VIRTUAL=0x0080`, `AOT=0x0100`, `PKG_INIT=0x0200`, `LIT_INIT=0x0400`, `HAS_OUTER_TI=0x0800`; bits 12–14 the ABI kind (`STATIC` 0, `HAS_THIS_TI` 1, `MUT` 2, `REC_RECEIVER` 3, `REF_RECEIVER` 4, `PRIM_RECEIVER` 5, `FPRIM_RECEIVER` 6, **`C` 7**); `EXPORTED=0x8000`. There is no `STATIC` bit; a static method is ABI kind 0.

Every C/C++ function is `PUBLIC | C` (`0x7001`), plus `EXPORTED` (`0xF001`) when it has a trampoline in the host ELF: `__cbc_lib_start`, default-visibility definitions, address-taken functions and functions that native code names (`cbc-export`), §15. The method name is the function's symbol name (C++: the mangled name; internal symbols got a unique suffix at link time) or, for a local method of a short-names image, a token (§12.3).

### 8.3 Type definitions

```
u32   nameStringOffset
u8    regionId = 0
u16   flags        PUBLIC=0x001 FINAL=0x002 ABSTRACT=0x004 SEALED=0x008 INTERFACE=0x010 LAMBDA=0x020
                   RECORD=0x040 AOT=0x080 PATCH=0x100 ENUM=0x200       (kind CLASS when no kind bit)
uleb  superOrEnumTermId        0 (Nil)
hash index of ALL methods      keyed by method name, values = method-def pool offsets
offset sequence                virtual methods in slot order (empty)
hash index of STATIC fields    keyed by field name, values = field-def pool offsets
offset sequence                instance fields in layout order
tags, terminated by u8 0:      0x01 interfaces (ref sequence), 0x05 arity (uleb), 0x06 union fields
                               (ref sequence), 0x07 OPTION0, 0x08 OPTION1, 0x09 PRIMITIVE (no payload)
```

A *sequence* is `uleb totalBytes` followed by that many bytes of `uleb` values (pool offsets for offset sequences, term ids for ref sequences): `writeSequence`, `ReadOffsSeq` / `ReadRefSeq`. The field hash index holds static fields only; instance fields are reached through the ordered sequence.

### 8.4 Types emitted by the C target

| Name | Kind / flags | Members |
|---|---|---|
| `$cbc.ex:Entry.<hash>` | CLASS, `PUBLIC` | one static C method per function of the image (including `main` and `__cbc_lib_start`), no fields |
| `$cbc.ex:Data.<hash>` | CLASS, `PUBLIC`; only with a data image | one static field `image : FST(VARRAY(N, U64))` |
| `$cbc:A8`, `$cbc:A16`, `$cbc:A32`, `$cbc:A64` | RECORD (`0x041`) | one instance field `v : I8 / I16 / I32 / I64` at offset 0 |

`<hash>` is the FNV-1a (64-bit) of every method's real name and code size, in upper-case hex, so an identical rebuild gets the same name. The entry type is found by name across every image the process has loaded, so each image needs its own: two images that both defined `$cbc.ex:Entry` would resolve each other's methods in the first one. The `$cbc:A*` records are identical in every image and are shared by name. An image defines the `Data` type only when it has a data image; its single static field is at offset 0 of a 16-byte-aligned bundle (`01 §8`). Separately compiled programs with one data image each (`Data.<k>`, base-pointer mode) belong to the postponed phase-2 design (`10 §A.3`) and are not written.

## 9. Hash tables

Used for the type index, the per-type method and static-field indices and the AOT tables:

```
u32   bucketTableSize      = bucketCount + 1
u32   bucketsSize          = number of entries N
u32[] bucketTable          bucketTableSize entries; bucket b spans entries[bucketTable[b] .. bucketTable[b+1])
u32[] entries              N pool offsets, grouped by bucket
```

Lookup (`FindBucketRange`, `decoder.cpp`): N = 0 is an empty table (`u32 1, u32 0, u32 0`); otherwise `bucket = hash(key) % (bucketTableSize - 1)` and the engine compares the key with each entry's own name (names) or reference index (AOT). Name hash: `h = 0; for each byte b: h = h * 31 + b` (32-bit wrapping). AOT hash: the reference index.

The writer (`hashTable`):

* The **method table of the Entry type** is keyed by the image names of the methods (§12): for N ≥ 16, `B = (N / 2) | 1` buckets (about two entries per bucket), entries in method order inside a bucket. Cost: 4 bytes per entry plus one 4-byte bucket start per two, **6 bytes per method**.
* Every other table (the type index, static-field and atomic-type indices, the empty AOT tables) has no keys or fewer than 16 entries and is **one bucket**: `u32 2, u32 N, u32 0, u32 N, entries`. That is valid for any key (`hash % 1 == 0`); the engine scans all entries. Fine while a table has a handful of entries, which is the case for the six types of an image.
* The engine also enumerates a table completely (`Decode::AllEntries`): the type index to find the Entry type, the method table to collect the `EXPORTED` methods (§15).

`FindMethodInType` asserts at most one method per name in the bucket scan, so image names must be unique (§12.3).

## 10. Index arrays, extensions and the region trailer

After the hash tables:

```
u32[] methodRefOffsets    pool offsets; index i = method-ref id i              (ClangCBC: none)
u32[] fieldRefOffsets     pool offsets; index i = field-ref id i               (5 entries, 4 without a data image)
u32[] termOffsets         pool offsets; index i = term id 21 + i
uleb  0                   extension sequence (extensionOffset points here)
pad with zero bytes to a multiple of 4
region trailer (regionOffset points here):
  u16  0                  typeIdxSize (unused)
  u32  0                  typeIdxOffs (unused)
  uleb methodRefCount     (0)
  u32  absolute offset of methodRefOffsets
  uleb fieldRefCount
  u32  absolute offset of fieldRefOffsets
  uleb termCount
  u32  absolute offset of termOffsets
```

`Reader::ReadRegion` reads the counts as `uint32_t` (E3; an unpatched engine truncated them to 16 bits). With no method references the first and second array share an offset. The order of the file after the pool is: type index, the five AOT tables, the three arrays, extension, padding, trailer.

## 11. Pool layout of the writer

Every forward reference in the format is a table index (known when the entity is registered) or a pool offset. The writer lays the pool out so that an item precedes every item that needs its offset, which removes the need for a second pass:

1. strings registered on demand (`addString` returns the final offset): the helper names of the init prologue (`memcpy`, `__cbc_apply_image_relocs`, `__cbc_apply_chain`, `__cbc_lib_start`), the entry type name, the library string, the native list, then **every method name** in method order;
2. with a narrow callee-name operand (§12.2): every other name that a `call.c` / `ld.fnptr` operand refers to, so that the offsets fit the width;
3. terms, the Data type name and the `image` field name;
4. the data-image blob and the relocation list (strings), before any code so that the `InitString` offsets are known;
5. code blocks, in method order (with a 5-byte operand the name strings are added here, as the operands are patched);
6. method definitions, the Entry type definition, the `image` field definition and field reference, the Data type, then the atomic records (strings, `REC` terms, field definitions, type definitions, field references: appended after `Data.image` so that field reference 0 stays the image).

## 12. Method names

### 12.1 Who reads a method name

Every C/C++ function is a method of the one Entry type, stored under its linkage name, and the name is read in four places; only the last two concern the outside world.

| # | Reader | What it needs |
|---|---|---|
| 1 | `call.c @name` and `ld.fnptr dst, @name`: the writer patches the operand with the string-pool offset of the callee's name (`NameRelocs`, §12.2); the engine's `isa_rewriter.cpp` (`CallC`, `LoadFuncPtr`, `ResolveCSymbol`) looks the string up when the method is first rewritten: step 1 `FindMethodInType(type, name)` in the caller's own type (the found method must have ABI kind C), step 2 `ForeignLibs().FindSymbol(name)` for symbols the image does not define, with `RTSupport::Trampolines::Resolve` mapping a trampoline back to its method | the name as a string, found again by the same bytes |
| 2 | the method hash of the type (§9): bucket by `nameHash(name)`, then each entry's own name is compared | the same string as row 1, unique in the image |
| 3 | the export check: `hashExports` in `lld/CBC/CBCWrap.cpp` hashes the `imageName` of every export, the engine (`entrypoint.cpp`) hashes the names of the `EXPORTED` methods and compares | the same strings on both sides |
| 4 | the dynamic symbols: the version script / `dlsym` of the host ELF | real linkage names, for the exported set only |

A call into the image from outside goes through a trampoline (`25-cbc-native-libraries.md`), never through the method hash. So the strings are not dead data (they are the callee operand of every `call.c` and `ld.fnptr`), but **no reader needs these particular characters**: rows 1–3 only need that the same string is used on both sides and is unique; row 4 needs real names for the default-visibility functions only.

Two obvious shortcuts do not work with this engine: an empty or shared name for every local method makes a bucket hold several entries with equal names (`FindMethodInType` asserts `mcount <= 1`, and `call.c` would bind to the wrong function); and removing the name field from the method definition changes the record layout the decoder reads, which is a format change (§19.3), not a writer option.

### 12.2 The callee-name operand

`call.c` is `opcode, padded ULEB name offset, ULEB stackWords`; `ld.fnptr` is `RegSymGroup`+selector, then the same operand (`02-isa-encoding.md`). The placeholder is a padded ULEB of fixed width `W` that the writer patches in place after the pool is laid out, so the code size does not depend on the pool. `W` is 3, 4 or 5 bytes for string-pool offsets below 2 MiB, 256 MiB or 32 GiB (a 5-byte operand covers every `u32` offset).

`CBCAsmPrinter::nameBytes` picks the narrowest width that fits before it encodes the first method, from an upper bound of the pool prefix that holds every referenced name (`poolPrefixBound`: every function name that can be in the prefix, a token counting 8 bytes, plus margins, the native list and a fixed amount for names that only the lowering knows). With `W < 5` the writer puts all method names and all referenced names at the front of the pool (§11 step 2); a value that still does not fit is a fatal error that names `-mllvm -cbc-name-operand-bytes=5`. The option (hidden, `0` = automatic, 1–5 forces a width) is described in `06-backend.md` and `24-lld-integration.md`; the test is `llvm/test/CodeGen/CBC/name-operand-width.ll`. A large image today uses `W = 3`, so a `call.c` is 5 bytes.

### 12.3 Short names: `--cbc-short-names`

With the option, `buildCBCFile` gives every method a *pool name* before it adds any string:

* the **real name** if the method is `__cbc_lib_start`, `main` / `__cbc_main`, has default visibility (it is in the version-script set, or the link has no script) or is `cbc-export` (native code references it);
* otherwise a **token**: `.` and the method's index in base 62 (digits `0-9A-Za-z`), three digits below 62³ = 238 328 methods, four beyond (a fatal error from 62⁴ on). A token is 5 bytes in the pool (length byte + 4 characters).

`.` is chosen because no front end produces a symbol that begins with it (`foo.llvm.N` and `__cbc_image_init.N` begin with a letter); a real name that does begin with `.` is a fatal error of the writer naming it. Names that are not defined in the image (`memcpy`, any foreign symbol) are not methods and keep their string: a `NameReloc` whose target is not a method is left alone.

The pool name is used in the method definition's `nameOffset`, in the method hash keys, in every name operand (`poolNameOf`), in the init prologue's `memcpy` / `__cbc_apply_*` operands, and in `CBCExport::ImageName`. `CBCExport::Name` stays the linkage name: the ELF stub symbol keeps it and shows in an unstripped `.symtab`, while `hashExports` hashes `ImageName` because the engine hashes what the image holds. `EntryHash` (§8.4) still hashes real names. `CBCFileBuildResult::ImageNames` returns the token of each method in the caller's order (empty for a kept name).

Wiring: `lld/ELF/Options.td` `--cbc-short-names` (a plain lld flag, off by default, passed from clang as `-Wl,--cbc-short-names`; `build-keels-cbc.sh` passes it), `CBCLinkRequest::shortNames` sets the module flag `cbc-short-names` on the composite module, `CBCAsmPrinter.cpp` reads it into `CBCImageInfo::ShortNames`.

Interaction with other mechanisms:

* **Version script / `--dynamic-list`:** unchanged. `DefaultVis` is computed on the composite module after the version script has made its local symbols hidden (`lld/CBC/CBCLink.cpp`, the loop over `isLocalByVersionScript`), so the kept set is the set of dynamic symbols (2 315 functions in the Keels image).
* **`-fcbc-mode-list`** (variadic exports) is read before code generation, by real name.
* **Other images** reach this image only through trampolines (`ResolveCSymbol` step 2 finds an ELF symbol) or the entry point; no path looks up a hidden method by name from outside.
* **Unwinding and exceptions** use `MethodDefinition::TypeName()` (the type, not the method).
* **Engine logs, `disasm`, `cbc_stats.py`** print tokens (§12.4).

Effect, measured on the Keels image of 149 060 methods before internalization (stripped, `--gc-sections --icf=all`): the name strings were 15.05 MiB (29 % of the 49.94 MiB image, 11 % of its deflate-6 size); 2 310 names stay (0.08 MiB) and 146 750 tokens cost 0.73 MiB, so the option saves **14.27 MiB** raw and about 0.8 MiB deflate-6 (tokens are close to incompressible). With ICF (§13) the image fell from 49.94 to 33.18 MiB (deflate-6 13.03 to 10.91). Runtime memory changes little: the strings are cold. The current image's name text is 0.549 MiB (`39 §4`). Remaining risk: a consumer that reads a method name for something other than lookup (a log parser, a test that greps the image for a function name).

Tests: `lld/test/ELF/cbc-short-names.ll` (tokens in the map, names of local methods absent from the emitted image, the exported name present, a smaller image); `cbc-stdlib-tests/run.sh` with `CBC_FLAGS="-fcbc -Wl,--cbc-short-names -Wl,--icf=all"` passes the whole suite on x86-64; the Keels image links and `size_review.py image` decodes it (`39-cjmp-engine-size.md`, appendix on reproducing).

### 12.4 Map and symbolization

`-Map=<file>` writes `<file>.cbc` (`24 §5.5.7`): per method `code-bytes  name`, with `= token` after the name when short names are on, and the header lines `# short names: …` and `# icf: N methods folded, B bytes`. The unstripped host ELF keeps the stub symbols with real names, so `llvm-symbolizer` names every exported or address-taken function. The engine's logs print tokens; the map of the link that produced the image translates them. A script `cbc-engine/tools/cbc_symbolize.py MAP TOKEN…` is not written (§19.4).

## 13. Identical code folding

With `--icf=all` or `--icf=safe` (the two mean the same here) `CBCLinkRequest::icf` sets the module flag `cbc-icf` and `CBCImageInfo::FoldIdentical`. `buildCBCFile` hashes every code block (`xxh3_64bits`) and compares the bytes with the objects already in the pool that have the same hash (`DenseMap<uint64_t, SmallVector<uint32_t, 1>>`, so no second copy of the pool is kept); a hit makes the method definition point at the existing object. The block compared includes the exception table, the liveness map and the patched name operands, so state points and callees are part of the identity.

* **Every method keeps its own definition** (name, `EXPORTED` flag, stub, function handle): two folded functions still have different addresses, which is stricter than `--icf=all` in a native link; the interpreter takes a method's identity from its function handle, which is per definition, not from the code. Nothing observable changes.
* `__cbc_lib_start` and `__cbc_image_init[.N]` are unique by construction (they carry the image's own offsets) and never match.
* `CBCFileBuildResult::FoldedMethods` / `FoldedBytes` appear in the map (`# icf:`); `cbc_stats.py` queues a shared code object once, so its overlap check does not fire.
* Both options are also forwarded to the deferred native link, so a host whose default linker has no `--icf` (GNU ld) rejects the link: put `ld.lld` first in `PATH` or use `-fuse-ld=lld`.
* Level 2 (folding through calls, so that callers of folded callees fold too) and an engine-side cache of rewritten code by identity are not implemented (`24 §11`).

Tests: `lld/test/ELF/cbc-short-names.ll` (the `# icf:` line, a smaller image), `cbc-stdlib-tests/run.sh` with `--icf=all`.

## 14. The data image

### 14.1 The image and its initialization

All C/C++ globals live in one *data image*, laid out by `CBCLowerGlobals` (`07 §3`) and passed to the writer as the named metadata `cbc.image` = `{ i32 size, string initialContents, string relocationList }`. A non-zero `size` makes the writer emit the `Data` type with its static field `image : FST(VARRAY(N, U64))` and field reference 0 (§5.2, §8.4); the engine allocates the static in a 16-byte-aligned bundle (`01 §8`) and `lea.static` yields its address.

The initial contents and the relocation list are pool *strings* (§3). The writer prepends an **init prologue** to the method `__cbc_image_init` (`NeedsImagePrologue`) when the image has either:

1. contents: `initstr` the blob into typed slot 0 (a `TUPLE(U64, U64)`, `01 §9`); load the string's payload address (slot pointer + 16); `lea.static` the image; `mov` the size; `call.c @memcpy`;
2. a pointer chain (§14.2): `call.c @__cbc_apply_chain(image, first, tramp, ref, refIdx)`;
3. a relocation list: `initstr` it into the next typed slot; `call.c @__cbc_apply_image_relocs(image, offsets, count, base)`, which adds the image base to the 64-bit word at each listed `u32` slot offset. It holds the image-relative pointers that cannot join the chain (slot not 8-aligned, or target outside the signed 32-bit range).

The pointers the chain and the list do not cover (function pointers when the module has no wrap, addresses of native data) are stored by ordinary code in `__cbc_image_init` (chunked into `__cbc_image_init.N` methods when there are many; `07 §5.1`). Each `call.c` of the prologue is a state point, which is why this method (and only this one) carries typed slots and liveness records (§8.1). `memcpy`, `__cbc_apply_image_relocs` and `__cbc_apply_chain` are runtime functions of `crt-cbc.c` (`10 §4`); the writer names them through `poolNameOf`, so with short names they are tokens.

### 14.2 The pointer fix-up chain

Most pointers inside the data image (vtables, tables of handlers, linked structures) are fixed up by walking a **chain through the slots themselves**, which needs no per-fixup table. `CBCLowerGlobals` collects every pointer slot that is 8-byte aligned and either an image pointer whose target offset fits 32 signed bits, or (when the module has a wrap) a pointer to a defined function; the function gets the attribute `cbc-addr-taken` so it keeps its stub. The slots go to the writer as `cbc.image.chain` = `{ string records, string names }`: 8 bytes per slot (`u32 slotAndKind` with bit 0 set for a function pointer, `u32 payload` = the signed image offset, or the index into the NUL-terminated `names`), sorted by slot. `-mllvm -cbc-image-chain=false` turns the collection off.

The writer replaces each slot's word in the blob by

```
bit 0        0: the target is an offset in the image, 1: the target is the stub of an export
bits 1..32   the offset (signed 32 bit), or the export index
bits 33..63  the distance in words to the next slot of the chain; 0 for the last
```

and passes the offset of the first slot. `__cbc_apply_chain` (`llvm/tools/cbc-ld/crt/crt-cbc.c`, 92 bytes of CBC code) walks it: an image target becomes `image + offset`; a function target becomes `tramp + stride * index`, where `tramp` is the address of the stub of export 0 (`ld.fnptr @__cbc_lib_start`), `ref` that of the stub of one function with export index `refIdx`, and `stride = (ref - tramp) / refIdx`. The stubs of a product are laid out with a fixed stride (8 or 16 bytes, BTI), so the loader needs no knowledge of the host's stub layout and the engine needs no change. With no function entries the three values are 0.

Writer checks (fatal errors): a slot outside the image or out of order; a function without a stub (not an export); function entries without `__cbc_lib_start` as export 0. The export index is the position in the export order of §15.

Effect on the Keels image: 1.196 MiB smaller (the 159 `__cbc_image_init.N` methods are gone, `__cbc_apply_chain` is new) and about 90–100 ms (12 %) less start-up on the phone (`07 §5`). Tests: `llvm/test/CodeGen/CBC/image-chain.ll` (what joins the chain, what falls back, `cbc-addr-taken`, the option), `cbc-stdlib-tests/c/image-fixups.c` (tables of functions that only the table names, data pointers with and without an offset, lists through data and function pointers, packed slots, a native function pointer, a comparator called by `qsort`; run by `run.sh` at -O0 to -O3).

## 15. Method order and exports

The methods are defined in the order of the writer's input with `__cbc_lib_start` moved to index 0 (a swap; required when the link wraps the image, `RequireLibStart`). A method is an **export** (flag `EXPORTED`, one stub in the host ELF) when it is `__cbc_lib_start`, a default-visibility definition, address-taken, or `cbc-export`; all other methods are entered through function handles. `CBCFileBuildResult::Exports` lists the exports in definition order with the pool offset of each definition, its linkage name and its image name; `lld/CBC/CBCWrap.cpp` numbers the trampolines in that order. The engine (`BindBuffer`, `entrypoint.cpp`) finds the exports by enumerating the method table for `EXPORTED` and sorting by definition offset, which equals the writer's order; the two orders must agree, and the hash over the image names checks it (`25-cbc-native-libraries.md`). The chain's export index (§14.2) is the same number. The host side of exports and descriptors: `25 §-`; the header checks: `13 §8.3`.

## 16. Limits

| Item | Limit | Reason |
|---|---|---|
| file | < 4 GiB | `u32` positions |
| method / field references | 2³² − 1 (E3: `13 §3.3`; an unpatched engine truncated to 65 535) | `uint32_t` count; ClangCBC writes no method reference and at most 5 field references |
| methods in a short-names image | < 62⁴ | token width (§12.3) |
| callee-name operand | pool prefix < 2 MiB / 256 MiB / 32 GiB for 3 / 4 / 5 bytes | §12.2 |
| untyped slots per method | 65 535 (E1: `13 §3.1`) | `u16` slot index |
| untyped memory block | multiple of 16 that fits the `u32` frame size | E8 (`13 §5.1`); not counted in slots |
| literal-consuming instructions per method | about 3 500 | 4 096-entry runtime literal table (`01 §12`, `02 §8`; not re-verified against the engine today) |
| chain | slot offsets < 4 GiB − 8; image targets within signed 32 bits (else relocation list); gap < 2³¹ words | §14.2 |
| native symbols | `u32` count | header |
| parameters per `FUNCTIONAL` | 255 | `u8` count (the writer uses 0) |

## 17. Per-field sizes

What a C/C++ method costs in the image, besides its instructions (whole-image totals and the comparison with ELF: `39 §4`):

| Field | Bytes | Notes |
|---|---:|---|
| method definition | 18 | name offset 4, owner type name 4 (the same for every method), region 1, signature 1, flags 2, tag `0x01` + code offset 1 + 4 (a ULEB of a pool offset above 2 MiB), terminator 1 |
| entry in the method hash | 6 | 4 for the entry, about 2 for the bucket starts (§9) |
| name text | 5 for a token; ULEB length + characters for a real name | §12.3 |
| code block around the code | about 15–16 | ten slot, mask and size fields, `literals` and four length fields (§8.1); six of them are constant `0` in the common case: typed-slot count, ohm count, literals, source info, stack-pointer length and, for methods without typed slots, liveness length |
| name operand per `call.c` / `ld.fnptr` | 3 | §12.2 (`call.c` = 1 + 3 + 1) |
| entry stub in the host ELF (exports only) | 8 | `25-cbc-native-libraries.md` |

A method therefore costs about 40 bytes before its first instruction (definition 18, hash 6, name 6, header 9 as `39 §4` counts it) and 8 more when its address is taken. The whole format overhead of the Keels image (99 659 methods, 73 316 code objects after ICF) is 4.267 MiB, 16.2 % of the file (`39 §4`).

## 18. Example

`int main(void){return 42;}` built with `clang -fcbc -O1 -shared -Wl,--cbc-emit=t.cbc` on this tree (the native link then fails for lack of `libcbcengine`; the image is complete) is a 4 369-byte image of 25 methods (the runtime's helpers, `__cbc_lib_start` first, `main`) with a 27-word data image. Header (hex, offsets in decimal):

```
00000000: 4342 4301 5910 0000 4100 0000 8110 0000   magic; typeIndexOffset 4185; poolOffset 65; direct-call AOT table 4225
00000010: 8d10 0000 9910 0000 a510 0000 b110 0000   the other four AOT tables, 12 bytes apart
00000020: f910 0000 fc10 0000 0700 0000 ffff ffff   extensionOffset 4345; regionOffset 4348; mainTypeName 7 (the string after "memcpy"); cbcDeps -1
00000030: ffff ffff ffff ffff 00ff ffff ff00 0000   aotDeps -1; foreignLibs -1; coverageId 00; nativeNames -1; nativeCount (3 of 4 bytes)
00000040: 00                                        nativeCount (last byte); the pool starts at 0x41
```

The pool is 4 120 bytes (65..4185). It is followed by the type index (`02 00 00 00, 06 00 00 00, 00 00 00 00, 06 00 00 00` and six offsets: one bucket, six types), the five empty AOT tables, five field references (`image` and the four atomics), ten terms (signature, Entry `REF`, Data `REF`, `VARRAY(27, U64)`, `FST`, `TUPLE`, four `REC`), the extension `00` plus two padding bytes, and the trailer `00 00 | 00 00 00 00 | 00 | bd 10 00 00 | 05 | bd 10 00 00 | 0a | d1 10 00 00` (no method references; field references and terms at 0x10bd and 0x10d1). 4 348 + 21 = 4 369. `__cbc_lib_start` begins `ld.fcb IR1; call.c @…; call.c @…`; a `call.c` is 5 bytes (opcode, 3-byte name operand, stack-word count).

## 19. Open items and potential improvements

The Keels image carries 4.27 MiB of per-method metadata (§17). `39 §13.2` counts it as the part of the gap to the native library that only a format change closes: steps 2 to 4 there, the items 19.1 to 19.3 below, are worth about 3.3 MiB and are one new image dialect ("V2"); each step can ship alone unless noted. Every step needs: a dialect marker in the header (the engine ignores the version byte today, §1) that an engine rejects when it does not know it; `cbc_stats.py` extended in the same commit (it proves that an image is fully labelled and refuses unknown layouts); a clean error for an old image on a new engine and the reverse; `cbc-stdlib-tests/run.sh` after each step; engine unit tests for the new decoders.

### 19.1 V2-C: compact code header

One flag byte replaces the six constant fields: bit 0 `noTypedSlots`, 1 `noOhm`, 2 `noLiterals`, 3 `noSourceInfo`, 4 `noStackPtrs`, 5 `noGcMap`, 6 `usesAlloca`, 7 `mayHaveNativeCalls`; a set bit means the field is not in the stream. The old `usesAlloca` and `mayHaveNativeCalls` bytes move into it: −6 + 1 − 2 = **−7 bytes** per code object in the common case. `Reader::Read<Code>` reads the flag byte, then the fields whose bit is clear; `Decode::GetLivenessInfo` already handles a zero-length map; `noGcMap` makes the "no safepoint records, deliberately" contract of `01 §5.1` explicit. Saving: 7 × 73 316 code objects = **0.49 MiB** raw (`39 §13.2` estimates 0.42), about nothing compressed. Independent of the other steps; do it first.

### 19.2 V2-A: no owner type name in the definition

Remove `typeNameOffset` from the C-ABI definition: **−4 bytes per method**, 0.38 MiB at 99 659 methods. The decoder fills `MethodDefinition::Content::typeNameOffset` from the image's main type (`GetMainTypeName()`) for C-dialect definitions; the consumers of `TypeName()` (`ResolveCSymbol`, `exception_handling.cpp`, `resolving_output.cpp`) read through the decoder and do not change. Subsumed by 19.3.

### 19.3 V2-B: flat C-method table, and calls by definition

When no instruction names a callee by string and nothing looks a local method up by name, the name field and the hash have no reader. Design:

* **C-method table**, announced in the header by start and record count: one `u32` per method, in method order: bit 31 `EXPORTED`, bits 0–30 the pool offset of the code object. The index of a method is its identity for the compiler.
* **Name table** `(u32 recordIndex, u32 nameOffset)`, sorted, plus a name hash, for the default-visibility exports only (about 2 300 entries, 0.04 MiB). `FindMethodInType(name)` searches only it; a name that is not there is not a method of the image and `ResolveCSymbol` falls through to the foreign-symbol step, as for an unknown name today.
* `Reader::Read<MethodDefinition>(offset)` recognizes an offset inside the table and builds the definition from the record (name from the name table or empty, owner from the header, the fixed C signature, flags `PUBLIC | C | EXPORTED?`). Record *i* is at `tableStart + 4i`, so sorting identifiers still sorts methods in method order, the order of the trampolines (§15). Enumerating the exports becomes a linear scan for bit 31.
* **Call by definition:** `CallCDef uleb defIndex` and `LoadFuncPtrDef dst, uleb defIndex` replace the string operand; the rewriter resolves them to the method's `DynamicFunctionHandle` by array access instead of the hash lookup (`ResolveCSymbol` step 1); `call.c` with a name stays for foreign symbols. The writer assigns indices before emitting code, possible because every record has the same size. Touches `cbc-engine/src/cbc/isa_opcodes.h`, `isa_parser.cpp`, `isa_disasm.cpp`, `isa_rewriter.cpp`, `tools/isa-scan/main.cpp`, `cbc_stats.py`, `extract_cbc.py`, `src/engine/image/cbc_file.{h,cpp}`, `decode/reader.cpp`, `engine.cpp` (`FindMethodInType`), `runtimesupport/impl/entrypoint.cpp` (exports); here `CBCISelDAGToDAG.cpp`, `CBCInstrInfo.td` (the pseudo for a call to a method of the image) and `CBCFileWriter.cpp`; `lld/CBC/CBCWrap.cpp` keeps its export order (check).

**Saving.** The 18-byte definition, 6-byte hash entry and 6-byte name become a 4-byte record and a number in the call: **about 2.4 MiB** at 99 659 methods (`39 §13.2` steps 2 and 3: 1.05 + 1.33 MiB). On the pre-internalization image (149 060 methods) the per-method index falls from 4.98 MiB (definitions 2.56, hash 0.85, code headers 1.29, maps 0.28) to 1.19 MiB with V2-C (table 0.57 + names 0.04 + headers without constants 0.58). Deflate-6: definitions and hash are 1.30 MiB of that file, the table would be about 0.4 MiB (code offsets increase, so they compress; the bit does not): an estimated 0.8 to 0.9 MiB less download (no image with this layout exists to measure).

**The call operand.** The name operand is already 3 bytes (§12.2), so a definition index of up to 99 659 methods (a 3-byte ULEB) saves nothing per site. The gain is **numbering the callees by use count**, so that the index is a ULEB of 1, 2 or 3 bytes: of the 379 369 operands (41 393 distinct callees), 163 330 need one byte, 174 606 two and 41 433 three, 0.607 MiB instead of 1.085, **0.478 MiB less** (`39 §7.7`; the 128 most used callees account for 43 % of the operands, the 16 384 most used for 89 %).

Open questions: V2-B makes a method identifiable only by its index, so tools that print `Type.name` (`resolving_output.cpp`) need the `-Map` (§12.4); is a `--cbc-debug-names` that keeps the old layout worth having? Should the record keep bit 31, or the exports be a separate sorted list (one bit per method saved, a list of 66 020 entries added)? The bit is simpler and costs nothing. `Read<Code>` and `Read<MethodDefinition>` run once per method at first call; confirm with a profile of the engine start that the compact decode does not matter. Extra tests: a library with an exported and an address-taken function (the wrap pairs trampolines with the `EXPORTED` records in order; `dlsym` and the function pointer reach the right body); the Keels engine on the device (`38 §9`).

### 19.4 Smaller items

* **`-s` / `--strip-all` implies short names.** `-s` is only forwarded to the native link today and strips the ELF symbols (`24 §5.5.5`); "no symbol names in the image" would fit its meaning too, and `llvm-strip` cannot do it after the link because the names are inside the pool.
* **`cbc-engine/tools/cbc_symbolize.py MAP TOKEN…`** (or a log filter) that turns tokens into names with the `-Map` of the producing link (§12.4). Small; debugging works without it while short names are off (the default).
* A variable token length (index order, so early indices are shorter) is about 0.05 MiB smaller than the fixed rule of §12.3; not worth a second rule.
* `-Map` could print the number of name relocations and function-pointer relocations in its `.cbc` header (`CBCImageMap`, three lines); `39 §7.7` obtained the counts with other tools.
* Fields a new dialect can drop: `cbcDeps`, `aotDeps`, `foreignLibs` (the engine marks the dependency mechanism for removal), the five empty AOT tables (60 bytes), `typeIdxSize` / `typeIdxOffs`, the method-reference array, and the `regionId` byte of every definition (1 byte per method; the `ohm`, literals and source-info bytes are in 19.1).
* The type index and the field and AOT tables are single-bucket (§9); revisit if an image ever has many types.

## Appendix A — Differences from the fork-era layout

The Cangjie fork of the engine and its Scala producer (`CbcFileEncoder.scala`) used an earlier layout. The layout above is the master dialect that `CBCFileWriter.cpp` writes and the engine reads today; a producer written against the fork-era layout differs in:

| Item | Fork era | Master dialect (today) |
|---|---|---|
| header | 57 bytes, `poolOffset` 57 | 65 bytes (`nativeNames`, `nativeCount` after `coverageId`), `poolOffset` 65; `POOL_OFFSET_ADJUSTMENT` 65 |
| predefined terms | ids 0–19, pool term `i` = `20 + i` | ids 0–20 (20 = variadic label), pool term `i` = `21 + i` |
| method-reference flags | `SRET 1, HAS_THIS_TI 2, HAS_OUTER_TI 4, MUT 8, HAS_FTVARS 0x10, AOT 0x20, REC_RECEIVER 0x40, REF_RECEIVER 0x80` | `SRET 1, HAS_OUTER_TI 2, HAS_FTVARS 4`, ABI kind in `0x38`, `AOT 0x40` |
| method-definition flags | `STATIC 0x04`, `MUT 0x40`, `SRET 0x800`, `HAS_THIS_TI 0x1000`, `HAS_OUTER_TI 0x2000`, `REC_RECEIVER 0x4000`, `REF_RECEIVER 0x8000` | no `STATIC`; `SRET 0x40`, `HAS_OUTER_TI 0x800`, ABI kind in `0x7000` (`C` = 7), `EXPORTED 0x8000` |
| method code | no `untypedMemSize` / `usesAlloca`, no source-info length | both after `mayHaveNativeCalls` (E8: the Cangjie encoder writes `0` and `0`), `sourceInfoBytes` after the code |
| ABI of ClangCBC methods | per-signature, method references and FOREIGN definitions for C calls | every method ABI kind C (`01 §5`); no method references, no signature lowering |
| native references | AOT entries with linkage names | `ld.native` table in the header (§2) and `call.c` by name |
| opcode numbers and several operand formats | fixed | generated from the ISA description, never hard-coded (`13 §4.1`) |

