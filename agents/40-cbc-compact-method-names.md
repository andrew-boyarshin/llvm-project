# 40 — Compact method names: short tokens for local methods, then call-by-definition

Status 2026-12-04: **phase A implemented** (`--cbc-short-names`; phase B is still a design). Measured on the keels image (scratch relink, x86 flavor of the toolchain, AArch64 Android image, `-Wl,--gc-sections -Wl,--cbc-short-names -Wl,--icf=all`): stripped 49.94 → **33.18 MiB**, deflate-6 13.03 → **10.91 MiB**. Phase A alone is 14.27 MiB of that (§9). It follows from the review of `39-cjmp-engine-size.md` (section 7), which confirmed that the 149 060 mangled method names are the largest single item that can leave the image (about 14.3 MiB of 49.94, 29 %), and refuted the way doc 39 proposed to remove them ("calls inside the image do not need the characters"). They do need them: a call names its callee. This document is the mechanism that works, in two phases that can ship separately. Paths are relative to `llvm-project-upstream` unless a `cbc-engine/` prefix says otherwise.

Contents: 1 What the names are used for · 2 Measurements · 3 Phase A: short tokens (writer only) · 4 Phase B: call by definition (ISA change) · 5 Symbolization · 6 Tests · 7 Size and risk · 8 Open questions · 9 Implementation of phase A.

---

## 1. What the names are used for

A CBC image has one type (`$cbc.ex:Entry.<hash>`) and every C/C++ function is a method of it, stored under its linkage name. The name is read in five places, and only the last two are about the outside world.

| # | Reader | Where | What it needs |
|---|---|---|---|
| 1 | `call.c @name` | `CBCFileWriter.cpp` `emitCall`, and the `NameRelocs` loop of `buildCBCFile` (the five placeholder bytes of the operand become a padded ULEB of the **string-pool offset of the callee's name**); `cbc-engine/src/cbc/isa_rewriter.cpp` `CallC`, `CName`, `ResolveCSymbol` | the name as a string, looked up when the method is first rewritten |
| 2 | `ld.fnptr dst, @name` | same writer loop; `isa_rewriter.cpp` `LoadFuncPtr` | the same lookup |
| 3 | the method hash of the type | `CBCFileWriter.cpp` `hashTable(MDefs, MNames)`; `cbc-engine/src/engine/engine.cpp` `FindMethodInType`, `decode/decoder.cpp` `FindBucketRange` | a bucket is chosen by `nameHash(name)`, then each entry's **own name** is compared with the key |
| 4 | the export check | `lld/CBC/CBCWrap.cpp` `hashExports` and `cbc-engine/src/runtimesupport/impl/entrypoint.cpp` (the engine hashes the names of the EXPORTED methods and compares) | the same strings on both sides |
| 5 | the dynamic symbols | the version script and `dlsym` of the host ELF; `ResolveCSymbol` step 2 (`ForeignLibs().FindSymbol(name)`) for symbols the image does not define | real linkage names, for the exported set only |

`ResolveCSymbol` (step 1) finds a callee defined in the image with `FindMethodInType(type, name)`. It checks that the found method has the C ABI kind. It never compares the *text* of a name with anything but another name of the same image. A call into the image from outside goes through a trampoline (row 5), never through the method hash.

Consequences that doc 39 did not draw:

* Dropping the strings breaks every call. The strings are not dead data; they are the callee operand of every `call.c` and `ld.fnptr` of the image (the number of such sites has not been measured; §4 says how to get it).
* But **no reader needs these particular characters**. Rows 1–4 only need that the same string is used on both sides of the comparison and that it is unique in the image. Row 5 needs the real name for the 2 310 functions in `.dynsym` and `__cbc_lib_start`, and for nothing else.

## 2. Measurements

Taken on the installed image of doc 39 (`size_review.py`, doc 39 appendix B).

| Quantity | Value |
|---|---|
| methods | 149 060 |
| name strings of methods, with their ULEB length byte | 15.05 MiB (mangled names 14.67 MiB + the unmangled C names) |
| names that must stay (defined functions in `.dynsym`, `__cbc_lib_start`, `main`) | 2 310, 0.08 MiB |
| methods flagged EXPORTED (trampolines) | 66 275; only 2 310 of them have a dynamic symbol |
| names that start with `_ZNSt`, `_ZNKSt`, `_ZSt` (libc++) | 52 825 names, 8.49 MiB (Keels 3.62 MiB, everything else 2.56 MiB) |
| ABI-tag text `B11n240000qn17` inside names | 45 363 names, 0.69 MiB |
| deflate-6 of the names in file order | 1.70 MiB (the names are 11 % of the compressed image) |
| deflate-6 of the whole file, before and after the simulation of §7 | 13.03 → 12.26 MiB |

The 66 275 − 2 310 other exported methods are address-taken functions (doc 43). They are exported only so that they have a trampoline. Their names are not visible to anything.

## 3. Phase A: short tokens (writer only, no engine change)

### 3.1 Rule

In `buildCBCFile`, before the name strings are added, give every method a *pool name*:

* **real name** if the method is `__cbc_lib_start`, `main`/`__cbc_main`, or has `DefaultVis` (it is in the version-script set or the link has no script), or is `ForceExport` (`cbc-export`);
* otherwise a **token**: `.` followed by the method's index in base 62, three digits for up to 238 328 methods, four beyond that.

`.` is chosen because no front end produces a symbol that begins with it (local labels are `.L…` and never become methods; `foo.llvm.N` and `__cbc_image_init.N` begin with a letter). If a real name does begin with `.`, the writer reports an error naming it; it does not guess.

Names that are not defined in the image (`memcpy`, `strlen`, any foreign symbol) are not methods and are left alone: a `NameReloc` whose target is not a method keeps its string.

### 3.2 What changes in the code

| File | Change |
|---|---|
| `llvm/lib/Target/CBC/CBCFileWriter.cpp` `buildCBCFile` | compute `PoolName[I]` for every `Methods[I]`; build a `StringMap<uint32_t> Local` from the real name to its pool name; use `PoolName[I]` in `NameOffs`, in `MNames` (the hash key), and in `Exports`; resolve each `NameReloc` through `Local` before `addString`; `EntryHash` keeps hashing real names (it only has to be stable) |
| `llvm/lib/Target/CBC/CBCFileWriter.h` | `CBCExport` gets `ImageName` next to `Name`: `Name` stays the linkage name (the ELF stub symbol, visible in an unstripped `.symtab`), `ImageName` is what the image holds |
| `lld/CBC/CBCWrap.cpp` | `hashExports` hashes `ImageName`; stub symbols keep `Name` |
| `lld/CBC/CBCLink.cpp`, `lld/ELF/CBCOptions.cpp` | new option `--cbc-short-names` (clang: `-Wl,--cbc-short-names`), off by default; `-Map` writes the token next to the real name (§5) |
| `cbc-stdlib-tests/cjmp-engine/build-keels-cbc.sh` | stage `link` passes it |

The engine, the ISA, the image format and `cbc_stats.py` are unchanged. The hash table is built from the tokens, so lookups behave exactly as before (the number of entries per bucket is the same).

### 3.3 Why not "just drop the names"

The alternatives that look simpler do not work with the engine as it is:

* An empty or shared string for every local method makes `FindBucket` find several entries per bucket whose names are equal; `FindMethodInType` asserts `mcount <= 1`, and `call.c` would bind to the wrong function.
* Removing the name field from the method definition changes the record layout the decoder reads (`MethodDefinition::Content::nameOffset`, `TypeName()`), which is doc 41, not a writer change.

### 3.4 Interaction with other mechanisms

* **Version script / `--dynamic-list`**: unchanged. `DefaultVis` is computed on the composite module after the version script has made its local symbols hidden (`lld/CBC/CBCLink.cpp`, the loop over `isLocalByVersionScript`), so the kept set is the set of dynamic symbols, 2 315 functions in the installed image.
* **`-fcbc-mode-list`** (variadic exports): read before code generation, by real name.
* **Other images**: reach this image only through trampolines (`ResolveCSymbol` step 2 finds an ELF symbol) or the entry point. No path looks up a hidden method by name from outside.
* **Stack unwinding and exceptions** use `MethodDefinition::TypeName()` (`exception_handling.cpp`), the type, not the method.
* **Engine logs, `disasm`, `cbc_stats.py`** print tokens. Section 5.

## 4. Phase B: call by definition (later, with doc 41)

Phase A leaves 0.78 MiB of tokens and a 5-byte padded ULEB per `call.c` and `ld.fnptr`. Phase B removes both by making the operand the **definition** of the callee instead of a name:

```
CallCDef   uleb defIndex           ; call.c @def#i, index into the image's C-method table
LoadFuncPtrDef  dst, uleb defIndex ; ld.fnptr
```

It requires:

* the fixed-size C-method table of doc 41, so that the index of a method is known before any code is emitted (the writer assigns it, in `Methods` order, and every definition has the same size);
* the rewriter resolves `CallCDef` to the method's `DynamicFunctionHandle` without a hash lookup (`ResolveCSymbol` step 1 becomes an array access; step 2 only runs for `call.c` of a foreign name, which keeps the string operand);
* a compact operand: 3 bytes for 149 060 methods, against a 5-byte placeholder today;
* the padded placeholder can go. It exists because the pool offset of a name is not known while code is being emitted (the writer patches five bytes afterwards). A def index is known up front.

Changes: `cbc-engine/src/cbc/isa_opcodes.h` (two opcodes), `isa_parser.cpp`, `isa_disasm.cpp`, `isa_rewriter.cpp`, `tools/isa-scan/main.cpp`, `tools/cbc_stats.py`; in this repository `CBCISelDAGToDAG.cpp` / `CBCInstrInfo.td` (the pseudo for a call to a method of the image) and `CBCFileWriter.cpp`.

The number of call sites is **not known**, so Phase B has no size figure beyond the 0.78 MiB of tokens. Neither tool at hand can count them: `cbc_stats.py` (through `isa-scan`) reports string operands only for `initstr`, and `cbc-engine/output/linux_x86_64/tools/dis/disasm` prints the type and method tables but not method bodies. The cheap way is at link time: `buildCBCFile` already walks every `NameReloc`, so `-Map` can print `name relocs: N` and `fnptr relocs: M` in the `.cbc` header (a three-line change in `CBCImageMap`). Each site saves the difference between the 5-byte padded operand and the new 3-byte one, i.e. 2 bytes; the saving is `2 × N` and should be quoted only after that number exists.

## 5. Symbolization

Nothing may become undebuggable.

1. `-Map=<file>` writes `<file>.cbc` (doc 37 §11.1). Its method lines become `code-bytes  token  real-name  # demangled`.
2. The unstripped host ELF keeps stub symbols with real names (`Name`), so `llvm-symbolizer` still names every exported or address-taken function.
3. A small script `cbc-engine/tools/cbc_symbolize.py MAP TOKEN...` (or a filter on a log) turns tokens into names. The engine's own logs print the token; a developer who needs the name has the map of the link that produced the image.
4. `--cbc-short-names` is off by default, so every debug flow is unchanged. Release builds (`build-keels-cbc.sh`) turn it on together with `llvm-strip`.

## 6. Tests

| Test | Checks |
|---|---|
| `cbc-stdlib-tests/run.sh` with the option on | the whole stdlib suite passes when every local method has a token |
| link a library with a version script; `dlsym` each name in it and one name that is not in it | exports keep their names, the hidden one is not found |
| image with two functions whose real names differ only after the first 3 bytes, one address-taken and called through a pointer | tokens are unique; `ld.fnptr` and `call.c` agree |
| `__cbc_image_init.N` chunk calling `ld.fnptr` of a token | the relocation code (doc 44) still resolves |
| a symbol that begins with `.` | link error naming the symbol |
| `cbc_stats.py` on the result | string bytes of mangled names fall to the size of the 2 310 kept names; `Strings` total drops by the §7 figure |
| doc 39 `size_review.py tokens` against the real result | the estimate and the measurement agree within 0.1 MiB |

## 7. Size and risk

| Item | Raw MiB | Deflate-6 MiB |
|---|---:|---:|
| Method-name strings today | 15.05 | 1.70 (in file order) |
| After Phase A: 2 310 real names + 146 750 tokens of 5 bytes | 0.78 | about 0.6 (tokens are close to incompressible) |
| **Saving, Phase A** | **14.27** | **about 0.8** (simulated: the name payloads of a copy of the installed library were overwritten in place with the tokens, zero-padded, and the file compressed with zlib level 6: 13.03 → 12.26 MiB) |
| Phase B on top (tokens and the padded placeholders go) | 0.78 + the call-site saving of §4 | small |

Names are 29 % of the file and 11 % of its compressed size. Phase A is a large improvement of the installed size of an uncompressed `.so` and a small one of the download size. It does not change runtime memory much either: the name strings are cold, and only the pages that a lookup touches are faulted in.

Risks, in order of likelihood:

1. A consumer that reads a method name for something other than lookup (a log parser, a crash symbolizer, a test that greps the image for a function name). Mitigation: the option is explicit, and the map keeps the mapping.
2. A hidden dependency of an *exported* name on a *local* one: a default-visibility function whose name is looked up while rewriting another image. Covered by the `dlsym` test; there is no code path that does this today (§1).
3. `EntryHash` stability: it hashes real names, so an identical rebuild still produces the same `$cbc.ex:Entry.*` string.

## 8. Open questions

1. Should `-s` / `--strip-all` of the CBC link imply `--cbc-short-names`? Doc 37 lists `-s` as ignored for CBC; making it mean "no symbol names in the image" would fit its meaning, and `llvm-strip` cannot do it after the link because the names are inside the pool.
2. Is a token of four characters for every image better than the shortest one that fits (`.` + 3 digits up to 238 328 methods)? The fixed rule above gives 5 bytes per token for this image. Using a variable length (index order, so early indices are shorter) is about 0.05 MiB smaller and not worth a second rule.
3. Phase B needs the call-site count (§4). Do that measurement first; the doc 41 table layout does not depend on it.

## 9. Implementation of phase A

| Where | What |
|---|---|
| `llvm/lib/Target/CBC/CBCFileWriter.{h,cpp}` | `CBCImageInfo::ShortNames`; `buildCBCFile` computes `PoolNames` (`shortToken(I)` = `.` + 3 base-62 digits, 4 from 238 328 methods on; kept: `__cbc_lib_start`, `main`, `__cbc_main`, `DefaultVis`, `ForceExport`); the method hash, the definitions, `NameRelocs` and the prologue's `memcpy`/`__cbc_apply_image_relocs` go through `poolNameOf`; `CBCExport::ImageName`; `CBCFileBuildResult::ImageNames` (in the caller's method order). A real name that begins with `.` is a fatal error of the writer |
| `llvm/lib/Target/CBC/CBCAsmPrinter.cpp` | reads the module flag `cbc-short-names`, and `cbc-icf` of doc 45 |
| `lld/CBC/CBCLink.cpp`, `lld/include/lld/CBC/CBCLink.h` | `CBCLinkRequest::shortNames` sets the module flag on the composite; exports carry `imageName`; the map carries the tokens |
| `lld/CBC/CBCWrap.cpp` | `hashExports` hashes `imageName` (the engine hashes what the image holds); stub symbols keep the linkage name |
| `lld/ELF/{Options.td,Config.h,Driver.cpp}` | `--cbc-short-names`; `-Map=F` writes `F.cbc` with `name = token` per method |
| `cbc-stdlib-tests/cjmp-engine/build-keels-cbc.sh` | stage `link` passes `-Wl,--cbc-short-names` |

Differences from §3.2: the option is a plain lld flag (`--cbc-short-names`), not a clang driver option (pass it as `-Wl,--cbc-short-names`); `EntryHash` still hashes the real names.

Verification:

* `lld/test/ELF/cbc-short-names.ll`: tokens in the map, names of local methods absent from the emitted image, exported name present, the `.` error.
* `cbc-stdlib-tests/run.sh` with `CBC_FLAGS="-fcbc -Wl,--cbc-short-names -Wl,--icf=all"`: 6 600 passed, 0 failed (x86-64).
* The keels image links: 149 060 methods, 146 750 of them with tokens; `size_review.py image` decodes it; the `strings` category is 4.92 MiB (4.13 MiB of it the data blobs), with no mangled name left, where the method names alone were 15.05 MiB. The whole file fell by 16.76 MiB with docs 43 and 45 (§ doc 39 9), which is consistent with the 14.27 MiB of this phase.
* Not done: the image has not been run on a device, `cbc_symbolize.py` (§5.3) is not written, and the call-site counter of §4 (`name relocs`/`fnptr relocs` in `-Map`) is not added.

