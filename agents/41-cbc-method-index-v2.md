# 41 — Method index v2: removing the per-method bytes that every C method repeats

Status 2026-12-04: **design, not implemented.** It follows from the review of `39-cjmp-engine-size.md` (section 7). Doc 39 measured the per-method index correctly (4.70 MiB: 18-byte definition, 6-byte hash share, 9-byte prologue per method, 149 060 methods) and proposed two shrinks "without a new record layout". That part is wrong: both fields it removes are fixed fields of the record the engine decodes, so removing them *is* a new layout and needs an engine change. This document specifies the layout, in three steps that depend on each other as shown. Paths are relative to `llvm-project-upstream`; `cbc-engine/` marks the engine repository.

CBC is work in progress and breaking changes are free (`34-native-symbol-table.md`): there is no compatibility with older images. The header gets a dialect bit, and an engine rejects an image whose dialect it does not know.

Contents: 1 Layouts today · 2 Where the bytes are · 3 V2-A: no type name per method · 4 V2-C: compact code header · 5 V2-B: flat C-method table · 6 Engine and tool changes · 7 Size · 8 Tests and rollout · 9 Open questions.

---

## 1. Layouts today

All of this is read from `CBCFileWriter.cpp` (`buildCBCFile`, `codeBlock`, `hashTable`) and the decoder (`cbc-engine/src/engine/decode/reader.cpp`, `engine/image/cbc_file.h`), and checked against the walker of `cbc-engine/tools/cbc_stats.py` (`parse_method_def_at`).

### 1.1 Method definition (18 bytes on average)

| Field | Bytes | Value for a C method |
|---|---:|---|
| `nameOffset` (u32, string pool) | 4 | the linkage name (doc 40: a token for most) |
| `typeNameOffset` (u32) | 4 | `$cbc.ex:Entry.<hash>`, **the same for every method of the image** |
| region (u8) | 1 | 0 |
| signature (ULEB term id) | 1 | `FirstTermId`: "the engine does not read C signatures" |
| flags (u16) | 2 | `PUBLIC | abiKind C`, plus `EXPORTED` (0x8000) on 66 275 methods |
| tag `0x01` + code offset (ULEB) | 1 + 4 | pool offset of the code object (the pool is 48 MiB, so four bytes) |
| terminator `0` | 1 | |

Only the code offset, the EXPORTED bit and the name carry information. Total: 149 060 × 18 = 2.56 MiB.

### 1.2 Type method table (hash)

`hashTable(MDefs, MNames)`: `u32 buckets+1`, `u32 count`, `buckets+1` bucket starts, then the definition offsets grouped by bucket, about two entries per bucket. 6 bytes per method, 0.85 MiB. It is used only to find a method by name (`FindMethodInType`) and to enumerate all methods (`Decode::AllEntries`, which `entrypoint.cpp` uses to find the EXPORTED ones).

### 1.3 Code header

`codeBlock` writes, for every method, in this order: untyped slot count, typed slot count (+ terms), ohm slot count, `IMask`, `FMask`, max callee stack args, `mayHaveNativeCalls` (the writer fills it with "has state points"), untyped memory size, `usesAlloca`, code size, **literals = 0**, the code, **source info length = 0**, exception table, GC map length, **stack pointer map length = 0**. The reader (`Reader::Read<Code>`) reads exactly these fields.

Constant for every method except `__cbc_lib_start` and the image-init chunks: typed slot count (0), ohm slot count (0), literals (0), source info length (0), stack pointer map length (0), and, since the empty safepoint records were removed, the GC map length (0). Six bytes per method, 0.85 MiB. Two of the six are exactly the `gc maps` (0.14 MiB) and `stack maps` (0.14 MiB) rows of the stats table; the other four are inside the 1.29 MiB `prologue` row.

## 2. Where the bytes are

| Part | Raw MiB | Deflate-6 MiB | What is information |
|---|---:|---:|---|
| definitions | 2.56 | 0.74 | code offset (a sequence), EXPORTED bit, name offset |
| hash | 0.85 | 0.56 | a permutation of the definitions; none, once nothing looks a local method up by name |
| prologue | 1.29 | 0.14 | slot counts, masks, code size; four of the 9 bytes are constants |
| GC and stack-pointer maps | 0.28 | 0.00 | none (one zero byte per method each) |
| **Index** | **4.98** | **1.44** | |

(Doc 39 §3.3 calls the first three "Index", 4.70; the maps are listed separately there.) Compressed, definitions and hash are 1.30 MiB, which is 10 % of the whole compressed file: this work has a measurable effect on the download size too, unlike the names (doc 40) which compress to 1.70 MiB of 13.03.

## 3. V2-A: no type name in the definition

Smallest step; needs no change of the ISA or of how calls name callees.

* Remove `typeNameOffset` from the C-ABI definition: **−4 bytes × 149 060 = −0.57 MiB**.
* The decoder fills `MethodDefinition::Content::typeNameOffset` from the image's main type (the header already stores it: `GetMainTypeName()`), for definitions of the C dialect only.
* The dialect bit in the image header selects the layout; the Cangjie images the engine also loads keep the 18-byte-class layout.

Consumers of `MethodDefinition::TypeName()` (all read through the decoder, so unchanged): `isa_rewriter.cpp` `ResolveCSymbol`, `exception_handling.cpp`, `resolving_output.cpp`.

## 4. V2-C: compact code header

Independent of V2-A and V2-B.

* One flag byte replaces the six constants: bit 0 `noTypedSlots`, bit 1 `noOhm`, bit 2 `noLiterals`, bit 3 `noSourceInfo`, bit 4 `noStackPtrs`, bit 5 `noGcMap`, bit 6 `usesAlloca`, bit 7 `mayHaveNativeCalls`. When a bit is set the corresponding field is not in the stream. The old `usesAlloca` and `mayHaveNativeCalls` bytes move into it, so the net change is −6 + 1 − 2 = **−7 bytes** in the common case. A method that needs a field clears its bit and writes the field as today.
* The engine's `Reader::Read<Code>` reads the flag byte and then the fields whose bit is clear. The gc map reader (`Decode::GetLivenessInfo`) already handles a zero-length map.
* Saving: **0.99 MiB raw** (7 × 149 060). Compressed it is close to nothing (the prologue deflates to 0.14 MiB, the maps to zero), so this is an installed-size gain only.

It also removes the reason for the safepoint contract of doc 42 to be implicit: the flag `noGcMap` says "this method has no records, deliberately".

## 5. V2-B: a flat C-method table (needs doc 40, phase B)

Once no instruction names a callee by string and nothing looks a local method up by name, the per-method name field and the hash have no reader. What is left to store per method is its code offset and one bit.

### 5.1 Layout

A new region of the image, the **C-method table**, announced in the header by its start and its record count:

```
record (u32):  bit 31   EXPORTED
               bits 0..30  pool offset of the method's code object
```

149 060 records × 4 bytes = **0.57 MiB**, in method order. The index of a method in this table is its identity for the compiler: it is what `call.c.def` and `ld.fnptr.def` carry (doc 40 §4), assigned by the writer before any code is emitted, which is possible because the record size is fixed.

Names survive only where there is a reader (doc 40 §1 row 5): a small **name table** `(u32 recordIndex, u32 nameOffset)` for the 2 310 default-visibility exports, sorted by `recordIndex`, plus a normal name hash over those 2 310 entries. Together about 0.04 MiB. `FindMethodInType(name)` searches this table; a name that is not there is not a method of the image, and `ResolveCSymbol` falls through to the foreign-symbol step exactly as it does for an unknown name today.

### 5.2 Identity and decoding

`Identifier<MethodDefinition>` is a pool offset today and the engine passes it around (`Pack()`, sorting of exports). To keep every engine consumer working, `Reader::Read<MethodDefinition>(offset)` recognizes an offset inside the table region and builds the `MethodDefinition` from the record: name from the name table or the empty view, type name from the header, signature = the fixed C signature term, flags `PUBLIC | abiKind C | EXPORTED?`, code = the record's offset. The offset of record *i* is `tableStart + 4i`, so sorting identifiers still sorts methods in method order, which is the order in which the wrap numbers the trampolines (`entrypoint.cpp`: "the exports of the image in the order the wrap step numbered its trampolines").

Enumerating the exports (`entrypoint.cpp`) becomes a linear scan of the table for bit 31, with no hash and no sort.

### 5.3 What disappears

| Today | V2-B |
|---|---|
| 149 060 definitions, 18 B | 149 060 records, 4 B |
| type hash with 149 060 entries | name hash with 2 310 entries |
| 149 060 name strings (tokens or text) | 2 310 name strings |

## 6. Engine and tool changes

| Where | V2-A | V2-C | V2-B |
|---|:-:|:-:|:-:|
| `cbc-engine/src/engine/image/cbc_file.h`, `cbc_file.cpp` (header dialect bit, table region) | ✓ | ✓ | ✓ |
| `cbc-engine/src/engine/decode/reader.cpp` (`Read<MethodDefinition>`, `Read<Code>`) | ✓ | ✓ | ✓ |
| `cbc-engine/src/engine/engine.cpp` (`FindMethodInType`) | | | ✓ |
| `cbc-engine/src/runtimesupport/impl/entrypoint.cpp` (exports) | | | ✓ |
| `cbc-engine/src/cbc/isa_*.{h,cpp}`, `isa-scan` (two opcodes) | | | ✓ |
| `cbc-engine/tools/cbc_stats.py`, `extract_cbc.py` (new walkers) | ✓ | ✓ | ✓ |
| `llvm/lib/Target/CBC/CBCFileWriter.cpp` | ✓ | ✓ | ✓ |
| `llvm/lib/Target/CBC/CBCISelDAGToDAG.cpp`, `CBCInstrInfo.td` | | | ✓ |
| `lld/CBC/CBCWrap.cpp` (export order is unchanged) | | | check |

`cbc_stats.py` must be extended in the same commit as each layout: it is the tool that proves the image is fully labelled (doc 39 A.2), and it refuses a layout it does not know.

## 7. Size

Raw MiB of the installed image. Arithmetic on measured quantities (149 060 methods; definitions 2.56, hash 0.85, prologue 1.29, maps 0.28).

| Change | Index before | Saves | Index after |
|---|---:|---:|---:|
| V2-A alone: no type name (4 B per method) | 4.98 | 0.57 | 4.41 |
| V2-C alone: compact code header (7 B per method: 4 inside the prologue row, 1 in each map row, net of the flag byte) | 4.98 | 0.99 | 3.99 |
| V2-B alone: 4-byte table + name table (0.57 + 0.04) instead of definitions + hash (3.41) | 4.98 | 2.80 | 2.18 |
| **V2-B + V2-C** (V2-A is inside V2-B) | 4.98 | **3.79** | **1.19** |

With V2-B and V2-C the index is 0.57 (table) + 0.04 (names) + 0.58 (prologue without its constants) = 1.19 MiB. That is the size class of the "about 8 bytes per method all in" (149 060 × 8 = 1.14 MiB) that doc 39 §3.3 mentioned as a format change not in its running total; it is reached by the steps above, not by dropping two fields of the old record.

Compressed (deflate-6): definitions and hash are 1.30 MiB today; the table would be about 0.4 MiB (the code offsets increase, so they compress; the EXPORTED bit does not), so **−0.8 to −0.9 MiB** of the download. The compressed figures are estimates; no image with these layouts exists to measure.

## 8. Tests and rollout

Order: V2-C (independent, simplest), V2-A, then V2-B together with doc 40 phase B.

| Test | Checks |
|---|---|
| `cbc-stdlib-tests/run.sh` after each step | every C/C++ test passes with the new dialect |
| `cbc_stats.py` on the keels image | the whole image is labelled (and the 274 holes of doc 39 A.2 are explained or gone); the rows `method definitions`, `type definitions`, `prologue`, `gc maps`, `stack maps` match §7 |
| engine unit test: `Read<Code>` with each flag combination | a method that needs a typed slot, one with a source info block and one with none decode to the same `Code` |
| engine unit test: decode a table record | `Name()`, `TypeName()`, `GetFlags()`, `MethodCode()` as in §5.2; sorting of identifiers equals method order |
| link a library with an exported function and an address-taken one | the wrap pairs trampolines with the EXPORTED records in order; `dlsym` and the function pointer both reach the right body |
| old image on the new engine and the reverse | clean error, no crash |
| run the keels engine on the device | the screen is the same as with the native engine (doc 38 §9) |

## 9. Open questions

1. V2-B makes a method identifiable only by its index. Debug tools that print `Type.name` (`resolving_output.cpp`) need the `-Map` of doc 40 §5 to be useful. Is a `--cbc-debug-names` that keeps the old layout worth having, or is the map enough?
2. Should the 4-byte record keep `bit 31` for EXPORTED, or should the exported methods be a separate sorted list (one bit saved per method, a list of 66 275 entries added)? The bit is simpler and costs nothing.
3. The compact code header changes the interpreter's decode hot path (`Reader::Read<Code>` runs once per method at first call, not per call). Confirm with a profile of the engine start that it does not matter.
