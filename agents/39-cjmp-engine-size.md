# 39 — Why the CBC build of libkeels_android.so is larger than the native one

Status 2026-12-04. Measured on the image produced by doc 38 after two size changes that are now in the tree: the install stage runs `llvm-strip --strip-all`, and `CBCFileWriter` omits empty safepoint records (commit `5ed89f3bf63c`, toolchain rebuilt with `./build.sh release x86_64`, engine relinked from the existing bitcode in `/tmp/kw` and installed). Sizes are mebibytes (1 MiB = 1 048 576 bytes). The byte count is in parentheses when a figure is worth checking exactly.

**Reviewed the same day (section 7).** Every measurement was re-run; most reproduce exactly. Several conclusions do not, and a defect in an already committed change turned up. Passages that were wrong are corrected in place and marked *(corrected)*; section 7 is the verdict on each conclusion, section 5 and section 8 are the revised budget and the options, and the designs are `40`–`45` in this directory.

The native original is the stripped library shipped in the CJMP SDK. The CBC library is the one the install stage wrote over it. A same-source native build of this CJMP-Engine tree is included so the comparison is not only against a binary built elsewhere.

| Library | Where | MiB |
|---|---|---:|
| Original `libkeels_android.so` | `ui-engine/android.original/arm64-v8a/` | 21.90 (22 960 824) |
| Same-source native build | `CJMP-Engine/out/keels/.../libkeels_android.so` | 23.64 (24 789 872) |
| CBC `libkeels_android.so`, stripped, current | `ui-engine/android/arm64-v8a/` | 49.94 (52 362 304) |
| CBC image before strip, current link | `/tmp/kw/cbc/libkeels_cbc.so` | 60.45 (63 389 000) |
| `libcbcengine.so`, stripped | next to the CBC library | 0.89 (930 792) |

The first CBC image, before either size change, was 63.26 MiB (66 335 984) and 52.75 MiB (55 309 408) after stripping. Empty safepoint records were 2.81 MiB of that. The interpreter was 13.34 MiB unstripped; almost all of that was DWARF.

The same-source native file is 1.74 MiB above the SDK original because it still carries a `.gnu_debugdata` of 1.69 MiB. Without that section it is 21.96 MiB, in line with the original.

## 1. What is being compared

Both `libkeels_android.so` files are the keels UI engine for Android arm64, built from the same 5 303 translation units (doc 38). The native link is the engine's own GN build: `-Oz` on most units, `-flto=thin`, `-ffunction-sections`, and a version script. The CBC link is `clang -fcbc` to bitcode per unit, then one `ld.lld --cbc` of the 5 004 objects that the native link kept, with `--gc-sections` and the same version script. Fourteen assembly files and a few helpers stay native machine code. `compile.py` drops `-flto=thin` and `-g1`, and adds `-fvisibility=default`.

Code generation of the bytecode happens at link time, in the host compiler. Rebuilding the toolchain and relinking is enough to pick up a `CBCFileWriter` change; the bitcode objects do not need to be compiled again.

`libcbcengine.so` is a separate Android shared library, the interpreter. It is not inside `libkeels_android.so`. A stripped ship set is 49.94 + 0.89 = 50.83 MiB against the original 21.90 MiB.

## 2. ELF sections

Loadable sections of 4 KiB and up. `.bss` is not in the file.

| Section | CBC, stripped (MiB) | Original (MiB) |
|---|---:|---:|
| `.rodata` | 48.62 | 2.34 |
| `.text` | 0.11 | 17.10 |
| `.cbc.tramp` | 1.01 | — |
| `.data.rel.ro` | — | 1.60 |
| `.rela.dyn` | 0.01 | 0.41 |
| `.eh_frame` + `.eh_frame_hdr` + `.gcc_except_table` | — | 0.18 |
| `.data` | — | 0.04 |
| `.dynsym` + `.dynstr` | 0.14 | 0.15 |
| `.bss` (memory only) | 0.51 | 0.18 |

The CBC `.text` is the native fallback, 331 functions: NEON intrinsics, `long double`, and a little inline assembly (`res.json`). The native-symbol table has 342 entries. That code is not the growth.

`.cbc.tramp` is 66 275 stubs of 16 bytes *(corrected: 1 060 400 ÷ 16; the first version said 68 588, which is 1.05 MiB, not the 1.01 MiB of the section)*. Each export of the image gets one (`CBCWrap.cpp`, `buildTableAsm`). A function is exported when it is `__cbc_lib_start`, has default visibility, or has its address taken (`CBCFileWriter.cpp`). The dynamic symbol table still exports only what the version script names: 2 315 defined functions, against 2 313 in the original *(corrected: the first version said 2 339 against 2 747; the export sets are the same size)*. Of the 66 275 stubs, 64 312 are hidden locals in the unstripped link output. They are the stubs of **address-taken** functions (vtable entries, callbacks), which need a stub whatever their visibility (§4, doc 43). They stay in the file.

Stripping removes `.symtab`, `.strtab` and the DWARF sections. On the current unstripped image that is 10.52 MiB (60.45 → 49.94). The original SDK library is already stripped, so this is required for an honest comparison and is now what the install stage does. It does not touch `.rodata`.

## 3. Inside the CBC image

`.rodata` is the CBC image plus a little ELF padding. `cbc_stats.py --dialect e8` walks the image (appendix A). The logical image is 48.06 MiB (50 393 085), which is the whole embedded blob. The walk labels every byte except 274 holes totalling 0.02 MiB (23 724); the first hole is 7 bytes at the start of the pool. Those holes look like short strings nothing in the image points at. The tool exits on the first hole; the table below is that walk with the holes counted as unlabeled.

| Image contents | MiB |
|---|---:|
| Instructions | 23.56 |
| Prologue (frame header of each method) | 1.29 |
| Exception tables | 0.30 |
| Safepoint maps | 0.14 |
| Stack maps | 0.14 |
| **Method code** | **25.44** |
| Mangled names | 14.67 |
| Binary blobs classified as strings *(corrected from 4.65)* | 4.13 |
| Other text | 0.20 |
| **Strings** | **19.19** |
| Method-definition records | 2.56 |
| Type hash (name → method) | 0.85 |
| Unlabeled holes | 0.02 |
| Header, indices, field and AOT tables | ~0 |

149 060 methods, 149 071 strings, no duplicate method name. The link map of the same bitcode (`-Map`, taken one link before the safepoint change; instruction bytes did not change) reports the same method count, a data image of 4.19 MiB (4 394 920) and 342 native-table entries. Sum of per-method code bytes there is 23.24 MiB (24 368 216), which is the instruction stream without the ULEB length prefixes that `cbc_stats` counts under "instructions".

The two binary blobs are the data image (4 219 528 bytes, 4.02 MiB) and its relocation records (115 132 bytes, 28 783 offsets). `cbc_stats` calls them strings because a length-prefixed blob that runs exactly to the next pool object decodes as a string. *(Corrected.)* The first version quoted 4.65 MiB for them and explained the difference to the linker's 4.19 MiB data image as a classification effect. The 4.65 came from re-encoding the walker's text: it decodes with `errors="replace"`, so every invalid byte of a binary blob becomes a three-byte replacement character when the text is encoded again. The spans of the walk give 4.13 MiB, and the table now adds up: 14.67 + 4.13 + 0.20 MiB plus 0.19 MiB of length prefixes is the 19.19 MiB of the Strings row (the first version's parts added to 19.52). The blob is 0.17 MiB shorter than the linker's data image; the difference was not investigated. The native counterpart of the data is `.rodata` + `.data.rel.ro` + `.data` + `.rela.dyn` = 2.34 + 1.60 + 0.04 + 0.41 = 4.39 MiB. Both libraries also contain the 0.56 MiB ICU data object `icudt72_dat`, which stays native in the CBC library (it is the unexplained 0.56 MiB between the 48.06 MiB image and the 48.62 MiB `.rodata`); without it the native side is 3.83 MiB against 4.13 here. The constant data is within 0.3 MiB. It is not where the gap comes from.

### 3.1 Names

14.67 MiB is Itanium-mangled method names, one string per method, about 110 bytes on average (15.05 MiB with the length prefixes and the unmangled C names). Split by the prefix a name **starts** with (`size_review.py image`):

| Prefix | Names | MiB |
|---|---:|---:|
| libc++ (`_ZNSt`, `_ZNKSt`, `_ZSt`) | 52 825 | 8.49 |
| Keels (`_ZN5Keels`) | 50 844 | 3.62 |
| Skia (`_ZN2Sk`, `_ZN4Sk`) | 1 291 | 0.07 |
| other mangled | 35 458 | 2.49 |

*(Corrected: the first version had 8.85 / 3.96 / 0.06 / 1.80 MiB and a third column that mixed two numbers. The rule was not stated; it cannot be reproduced, and the split moves by up to 0.7 MiB between plausible rules. The total is the same. The 52 825 libc++ methods hold 3.38 MiB of instruction bytes; the first version said 52 890 and 3.57.)* The libc++ names are larger than the libc++ bytecode they name.

The ABI tag `B11n240000qn17` is in 45 363 CBC names (0.69 MiB of text). *(Corrected.)* The first version said that the native library's libc++ symbols do not carry the tag, "so a join on symbol name misses every one of them". The native symbols indeed carry none, but stripping the tag pairs **no** additional name. The reason is the inline namespace: the NDK's libc++ is `std::__ndk1` (48 967 native symbols, none with `__1`), the CBC libc++ is `std::__1` (63 757 CBC names, none with `__ndk1`). With the tag, the namespace and the ThinLTO `.llvm.N` suffix normalised, the number of methods that pair by name rises from 70 354 to 85 065 (§3.2).

The names exist because every method is stored in one type's hash table, keyed by name (`CBCFileWriter.cpp`, the single type def).

*(Corrected.)* The first version continued: "Calls inside the image do not need the characters: a method definition already points at its code by pool offset. Keeping names for those [the dynamic exports] and dropping the rest removes 14.67 MiB." That is wrong. **A call names its callee**: the operand of `call.c` and of `ld.fnptr` is the string-pool offset of the callee's name (the `NameRelocs` loop of `buildCBCFile`), and the engine resolves it at rewrite time with `ResolveCSymbol` → `FindMethodInType`, a hash lookup by name that compares the names stored in the definitions (`cbc-engine/src/cbc/isa_rewriter.cpp`, `engine/engine.cpp`). The pointer runs code → name → definition, not definition → code. Dropping the strings breaks every call.

What is true is narrower: no reader needs *these characters*, only strings that are unique in the image; and only 2 310 names (the dynamic exports and `__cbc_lib_start`) need their real text. So the names can be replaced by short tokens in the writer alone, with no engine change: the method-name strings go from 15.05 to 0.78 MiB, **−14.27 MiB** (not 14.67). A later ISA change can remove the tokens too. Design: `40-cbc-compact-method-names.md`.

### 3.2 Instructions, compared with native text

Original `.text` is 17.10 MiB. CBC instructions are 23.56 MiB, 6.46 MiB more, for 149 060 methods against 153 332 text symbols (125 321 distinct names) in the unstripped same-source native library.

*(Corrected.)* The first version paired methods by exact name (70 350 pairs), reported a weighted ratio of 0.98, a median of 0.93 and a 90th percentile of 1.40, and concluded that "bytecode for a function that survives on both sides is already about the size of its `-Oz` AArch64 body", "the ISA is already dense enough; the missing piece is the same whole-program selection the native link does". Re-measured with `size_review.py pairs` on the map and symbol sizes of the same links:

| Pairing | Pairs | Weighted CBC/native | Median | 90th percentile |
|---|---:|---:|---:|---:|
| exact name | 70 354 | 0.98 | 1.04 | 2.00 |
| ABI tag, `__ndk1`/`__1` and `.llvm.N` normalised | 85 065 | 0.985 | 1.04 | 2.08 |

The weighted ratio reproduces. The median and the 90th percentile do not (0.93 and 1.40 were not obtained by any pairing tried). The weighted ratio also hides a dependence on size:

| Native size (bytes) | Pairs | Mean CBC | Mean native | Ratio |
|---|---:|---:|---:|---:|
| under 32 | 24 798 | 20.6 | 10.8 | 1.91 |
| 32–64 | 13 437 | 47.3 | 44.2 | 1.07 |
| 64–128 | 17 192 | 85.9 | 91.4 | 0.94 |
| 128–256 | 15 127 | 173.4 | 180.8 | 0.96 |
| 256–1 k | 12 230 | 496.1 | 468.2 | 1.06 |
| 1 k and over | 2 281 | 1 892 | 2 183 | 0.87 |

Small functions (accessors, thunks) are about 10 bytes larger as bytecode, large ones are smaller, and the sum over the paired functions is almost the same on both sides. So the gap is not in the paired functions. It is in what is not paired: 63 995 CBC methods with 8.33 MiB of code bytes, and 40 014 native names with 3.33 MiB. By family (code bytes by unique name; the native sums count every alias at full size):

| Family | CBC methods / MiB | Native symbols / MiB |
|---|---:|---:|
| Keels | 47 650 / 8.21 | 40 692 / 6.92 |
| libc++ | 63 757 / 6.45 | 48 967 / 5.62 |
| other C++ | 29 011 / 4.45 | 26 093 / 3.65 |
| C | 8 481 / 2.73 | 9 569 / 2.31 |
| `__cbc_image_init.N` | 161 / 1.39 | none |

Two items explain a large part of the 6.46 MiB, and neither is what the first version proposed:

1. **`__cbc_image_init.N`, 1.39 MiB**: generated start-up code that stores about 159 500 function pointers (vtable slots and handler tables) into the data image one by one. The native library does the same with packed relocation records (`.rela.dyn`, 0.41 MiB). `07-ir-passes.md` §3.5; design of a table instead: `44-cbc-image-function-pointer-relocations.md`.
2. **No identical code folding.** The native link has `-Wl,--icf=all`; the CBC link accepts the flag and ignores it. 34 278 CBC methods (23 %) are byte-identical to another one, and folding them removes 1.98 MiB of code objects, which is about the 1.88 MiB by which the native symbol sum (18.98 MiB) exceeds its `.text` (17.10 MiB). `45-cbc-identical-code-folding.md`.

The remainder, about 3 MiB, is spread evenly over the families (CBC is 15–22 % larger in each) rather than concentrated in functions that the native link inlined away. It has no explanation yet; §8 lists the experiments. The libc++ difference is not the hardening mode: the CBC runtimes are configured with `LIBCXX_HARDENING_MODE=none` (`build-cbc-runtimes-aarch64-release/CMakeCache.txt`), as the NDK's is.

*(Corrected.)* The first version ended this section: "`-flto=thin` is in `compile.py`'s drop list, and `-fvisibility=default` makes every external definition a GC root, so `--gc-sections` cannot drop what the native link drops. Both have to change before the 6.46 MiB can be expected to go away." The second half is wrong (§4): the CBC link applies the version script before the GC, and the GC removes 96 132 definitions. The first half is incomplete: the CBC link already runs the whole-program `default<O2>` pipeline on the merged module (`lld/CBC/CBCLink.cpp`, `buildPerModuleDefaultPipeline`), so cross-module inlining and dead-function elimination do happen. What the native link has beyond that (`--icf=all`, `-flto=thin` itself, `-Oz` at link time) is not reproduced; the functions keep the `minsize`/`optsize` attributes of their per-unit `-Oz`, which restrains the O2 inliner, but that has not been measured (§8, E2).

### 3.3 The per-method index

These have no counterpart in the native `.text`. They scale with the method count.

| Record | MiB | Per method |
|---|---:|---:|
| Prologue (slot counts, register masks, code-size ULEB, the flags around them) | 1.29 | 9 bytes |
| Method definition (two name offsets, signature, flags, code offset) | 2.56 | 18 bytes |
| Type hash of all 149 060 names | 0.85 | |
| **Index** | **4.70** | |

*(Corrected.)* The first version continued: "Once names are gone, the hash exists only to look methods up by name. Two fields can shrink without a new record layout." Neither half holds. If the names are gone, nothing can look a method up by name, but calls do exactly that (§3.1), so the hash cannot go until calls stop naming callees. And the two fields are fixed fields of the record that the engine decodes (`MethodDefinition::Content::nameOffset` and `typeNameOffset`, `reader.cpp`), so removing them *is* a new record layout and an engine change. The second one is not a method name at all: it is the type name, the same for every method. The arithmetic of the table below is right; the way to reach it is `41-cbc-method-index-v2.md`.

| What changes | From | To |
|---|---:|---:|
| Definition loses its two name offsets (8 of 18 bytes) | 2.56 | 1.42 |
| Name hash becomes an array of 149 060 code offsets | 0.85 | 0.57 |
| Prologue, unchanged | 1.29 | 1.29 |
| **Index** | **4.70** | **3.28** |

That is 1.42 MiB off the file, and only after the names themselves are gone, because these records are what point at the strings. Folding the prologue into the same record, so a method costs about 8 bytes all in, would take the index to about 1.14 MiB (149 060 × 8). That is a format change, not a consequence of dropping the name fields. Doc 41 specifies three steps (no type name, a compact code header, a flat table of 4-byte records) that take the index and the GC and stack maps from 4.98 to about 1.19 MiB.

### 3.4 Safepoint maps

The writer used to emit one record per state point: a ULEB position, a zero register mask, and two zero counts. For 149 060 methods that was 2.95 MiB, and every record said "nothing is live".

The engine accepts a missing record. `Reader::Read<Code>` (`cbc-engine/src/engine/decode/reader.cpp`) treats a zero-length GC blob as an empty list. At a collection, `VisitGCFrameRoots` (`gc_support.cpp`) logs an error and scans no roots for a state point that has no record. It scans the always-live references of typed slots only when a record for that point exists, because that walk sits after the "no record" return.

C++ methods have no typed slots. The one method that does is `__cbc_lib_start`: its prologue keeps a tuple slot live across the copy of the data image (`imagePrologue`). The writer now emits the empty record only for methods with typed slots, and a zero-length map for every other method (`CBCFileWriter.cpp`, `codeBlock`). The image's safepoint maps fell from 2.95 MiB to 0.14 MiB. Stack maps were already one zero byte per method (0.14 MiB) and were left alone.

A collection of a C++ frame now logs `cannot find info for position` and skips the frame. For these frames the skipped scan is the empty one the old records described, plus the typed-slot walk, which has nothing to walk. The log is the behaviour the engine has today for a missing record; this change did not add a fatal check.

*(Corrected.)* The saving is real: the maps fell by 2.81 MiB (the 2.95 MiB above is their size before the change, of which 0.14 MiB remains). The statement that the engine accepts a missing record, and that the skipped scan is "the empty one the old records described", is incomplete. `VisitGCFrameRoots` returns at the missing record **before** it reaches `regsLocationTable->UpdateRegLocations(savedRegsMap, …)`, the step that tells the frames above where this frame saved the non-volatile registers; every frame needs it whether or not it has references. Before the change every C/C++ state point had a record, so the update always ran; now it is skipped for every C/C++ frame during a collection and during a stack expansion. The engine's own comment in `stack_expansion.cpp` states the contract: "GC info, however, is required at every state point"; `CalculatePositionalGCInfo` also drops the parameter slots of a state point that has no record; and each C/C++ frame logs an error-level line per collection. The defect matters only if an interpreted frame with a live reference in a non-volatile register sits above a C/C++ frame, which the keels image as built does not have (its C++ frames sit above native Cangjie code); it has not been reproduced. The fix (synthesize the empty entries at rewrite time, no format change) is implemented in the engine (`CalculatePositionalGCInfo`, `isa_rewriter.cpp`; 2026-12-04): a method with an empty liveness blob and no typed slots gets an empty record at every state point. The engine unit tests pass (1 668 passed, 338 skipped without the assembler, 0 failed); the regression test and the mixed-image reproducer have not run (see doc 42 §9). Details and the tests: `42-cbc-safepoint-map-absence.md`.

## 4. Visibility: what it does and does not do

*(Corrected; the first version of this section was titled "Visibility, and why it matters twice".)* It argued that forcing `-fvisibility=default` makes every external function a GC root, a name in the pool and a 16-byte trampoline, and that hidden visibility is "the change that lets `--gc-sections` and a real whole-program opt remove the 6.46 MiB of instructions … and it is what shrinks `.cbc.tramp`". The link code and the image say otherwise.

The Android GN default (`build/config/BUILDCONFIG.gn`, `is_android`) adds `-fvisibility-inlines-hidden` only. On the arm64 compilation database (5 310 Android commands), counted **per command**:

| Flags on the command | Commands |
|---|---:|
| `-fvisibility-inlines-hidden` and `-fvisibility=hidden` | 2 169 |
| `-fvisibility-inlines-hidden` only | 1 038 |
| `-fvisibility=hidden` only | 165 |
| neither | 1 938 |

*(The first version listed 5 827 and 2 334 under "Commands": those are counts of flag occurrences, which is why 5 827 is more than the 5 310 commands. 3 207 commands carry `-fvisibility-inlines-hidden`, 2 334 carry `-fvisibility=hidden`.)* The 1 938 commands without either flag stay at the compiler default, which is default visibility.

What the CBC link does with that:

1. **The version script is applied before the GC.** `lld/CBC/CBCLink.cpp` gives `HiddenVisibility` to every definition that `isLocalByVersionScript` makes local ("a definition the script makes local is hidden, so the wrap neither exports it nor lets a system library bind to it"), before `gcComposite` runs. The keels script ends with `local: *;`. Compile-time visibility is overwritten for everything it does not list.
2. **The GC roots are what is still default-visibility afterwards** (`lld/CBC/CBCGC.cpp`), plus runtime names and `-u` roots: the 2 315 dynamic functions. A re-link of the installed objects with `-Wl,--print-gc-sections=<file>` reports 96 132 definitions removed (the link output was the same size, 63 389 000 bytes, as the installed one; the bytes differ and the cause was not investigated).
3. **Address-taken functions are exported whatever their visibility**: `IsExport = … || M.DefaultVis || M.AddressTaken || M.ForceExport`, and the wrap marks a stub `.hidden` unless the function has default visibility, with the comment "An address-taken function needs a stub, but not an exported name". In the unstripped link output 64 312 stubs are `LOCAL HIDDEN`; they exist for that reason.

So the compile-time flag matters in one case only: a symbol that the version script **lists** but that a component compiled with `-fvisibility=hidden` would hide. That is what `-fvisibility=default` in `compile.py` is for. Removing it would not remove a stub or an instruction and could hide an exported symbol. The levers for the stubs and for the instructions are elsewhere: `43-cbc-trampoline-table.md`, `45-cbc-identical-code-folding.md`, §8.

## 5. What it takes to match 21.90 MiB (revised)

*(Corrected.)* The first version of this section had a table that ended at 26.4 MiB ("the floor from the field changes"), or about 24.3 MiB with the prologue folded in. Its arithmetic was right, its premises were not (section 7): the names cannot simply be dropped, the 6.46 MiB of instructions does not come from visibility or from missing GC, the index fields cannot go without a new format, and its last row counted trampolines for "real exports and address-taken functions" as 2 339 × 16 bytes, which leaves out the address-taken ones that the row names (64 312 stubs).

Each row is the file after that step and the ones above it. The raw column is arithmetic on measured quantities. The deflate column is an estimate except where marked: only the name simulation was measured (the name payloads of a copy of the installed library were overwritten with tokens and the file compressed); the rest takes the compressed size of the part that goes.

| Step | Design | File (MiB) | Deflate-6 (MiB) |
|---|---|---:|---:|
| Now: stripped, empty safepoint maps omitted | | 49.94 | 13.03 |
| **Tier 1: writer and wrap only, no engine change, no new format** | | | |
| Short tokens for the 146 750 local method names (−14.27) | 40 A | 35.67 | 12.26 (simulated) |
| 8-byte stubs when the product is not BTI-guarded (−0.50) | 43 T1 | 35.17 | 12.26 |
| Function-pointer relocations as a table, helper in the wrap (−1.24) | 44 | 33.93 | about 12.06 |
| Identical code folding, level 1 (−1.98) | 45 | **31.95** | about 11.77 |
| **Tier 2: image format v2, two opcodes, engine change** | | | |
| Flat table of 4-byte method records; names only for the 2 310 exports; calls by definition index; tokens go (−2.80, −0.70) | 40 B, 41 V2-B | 28.45 | |
| Compact code header (7 bytes per distinct code object, −0.77) | 41 V2-C | **27.68** | about 10.3 |

(The 5-byte padded operand of `call.c` and `ld.fnptr` becomes 3 bytes with call-by-definition; the number of sites is not known, so this saving is left out. Step order matters for the last row: after folding there are 114 782 distinct code objects, not 149 060.)

After Tier 2 the file is about **27.7 MiB**, 26 % above the original's 21.90, and the deflated file about 10.3 MiB, 9 % above the original's 9.47. Section 8.1 accounts for the remaining 5.5–5.8 MiB.

## 6. What already changed

| Change | Where | Effect on this image |
|---|---|---|
| `llvm-strip --strip-all` of both installed libraries | `cbc-stdlib-tests/cjmp-engine/build-keels-cbc.sh`, stage `install` | −10.52 MiB. The copies in `$KEELS_WORK` stay unstripped |
| No empty safepoint record unless the method has typed slots | `llvm/lib/Target/CBC/CBCFileWriter.cpp` | safepoint maps 2.95 → 0.14 MiB. Requires a toolchain rebuild and a relink |

## 7. Review of the conclusions (2026-12-04)

How it was done. Every table was re-measured on the installed libraries and the build tree of doc 38, with `size_review.py` (appendix B) and the tools the document already used (`llvm-readelf`, `llvm-nm`, `cbc_stats.py`). The engine and compiler sources were read for every claim about behaviour (`CBCFileWriter.cpp`, `lld/CBC/*`, `cbc-engine/src/{cbc,engine,runtimesupport}`). One experiment was run: the installed bitcode objects were re-linked into a scratch directory with `-Wl,--print-gc-sections` and `-Wl,-Map` (4.6 minutes, nothing installed was touched); it produced a 63 389 000-byte image, the size of the installed one. Nothing was run on a device.

| # | Conclusion as written | Verdict | Where |
|---|---|---|---|
| 1 | File sizes; section table; unstripped/stripped/first-image numbers; `.gnu_debugdata` accounting | **Correct.** Reproduced to the byte | §1, §2 |
| 2 | `.cbc.tramp` is 68 588 stubs | **Incorrect number**: 66 275 | §2 |
| 3 | 2 339 dynamic functions against 2 747 in the original | **Incorrect**: 2 315 against 2 313 | §2 |
| 4 | The image breakdown: method code 25.44, strings 19.19, definitions 2.56, type hash 0.85; 149 060 methods; 274 holes of 23 724 bytes | **Correct.** Reproduced exactly | §3 |
| 5 | Binary blobs 4.65 MiB | **Incorrect**: 4.13 (an artifact of re-encoding), and the "classification, not a second copy" explanation was built on it | §3 |
| 6 | The names are 14.67 MiB, 29 % of the file | **Correct** | §3.1 |
| 7 | Name split by prefix; "ABI tag is why libc++ names do not pair" | **Not reproducible / half right**: the rule was not stated; the cause is the `__ndk1` namespace, the tag alone pairs nothing | §3.1 |
| 8 | "Calls do not need the characters; keeping the export names removes 14.67 MiB" | **Incorrect mechanism, right order of magnitude.** `call.c` names its callee. Tokens in the writer remove 14.27 MiB | §3.1, doc 40 |
| 9 | Paired functions: ratio 0.98, median 0.93, p90 1.40; "the ISA is dense enough" | **Partly.** Weighted ratio holds; median is 1.04, p90 2.0; small functions are 1.9× | §3.2 |
| 10 | The 6.46 MiB is "names inlined, renamed or dropped by thin LTO"; visibility and `-flto=thin` have to change | **Unsupported / incorrect.** 1.39 MiB is image-init code, 1.98 MiB is identical code that `--icf=all` folds in the native link, about 3 MiB unexplained | §3.2, §4, docs 44, 45 |
| 11 | Index 4.70 MiB: 18-byte definition, 9-byte prologue, 6-byte hash share | **Correct** | §3.3 |
| 12 | Two fields can go "without a new record layout"; "once names are gone the hash only looks methods up" | **Incorrect.** A layout change and an engine change; calls look up by name | §3.3, doc 41 |
| 13 | Empty safepoint records: −2.81 MiB | **Correct** (measured) | §3.4 |
| 14 | "The engine accepts a missing record"; the skipped scan is the old empty one | **Incorrect / incomplete.** The early return also skips the register-location update; the engine's own comment says GC info is required at every state point | §3.4, doc 42 |
| 15 | Visibility table, "commands" | **Incorrect labels**: flag occurrences, not commands | §4 |
| 16 | `-fvisibility=default` makes every function a GC root; hidden visibility shrinks the stubs and the instructions | **Incorrect.** The version script is applied before the GC; 96 132 definitions are removed; 64 312 stubs are for address-taken functions | §4, doc 43 |
| 17 | Strip: −10.52 MiB; the install stage strips | **Correct** | §2, §6 |
| 18 | The budget of §5 (35.27 → 28.81 → 27.39 → 26.4; 24.3 with the prologue) | **Arithmetic correct, premises not** (rows 2, 3, 5 above) | §5 |
| 19 | The reproduction commands of appendix A | **Correct**; `cbc_stats.py` still exits on the first hole, so the tables here come from its walker with the hole error swallowed (`size_review.py`) | appendix A, B |

## 8. Why it is hard to match 21.90 MiB, and the options

### 8.1 Where the remaining 5.5 MiB is (about)

After every step of §5 (Tier 1 and Tier 2), the library would be about 27.7 MiB. By component (estimates; the components sum to about 27.3, the subtraction in §5 gives 27.7):

| Component | After Tier 2 | Original | Difference |
|---|---:|---:|---:|
| instructions: 23.56 − 1.39 (image init) − 1.83 (folded) | 20.34 | `.text` 17.10 | **+3.24** |
| code headers, exception tables | 0.69 | `.eh_frame` + `.gcc_except_table` 0.18 | +0.51 |
| method table and the 2 310 names | 0.65 | none | +0.65 |
| data (blob 4.13 + relocation table 0.15) | 4.28 | 3.83 without ICU data | +0.45 |
| trampolines (8-byte stubs) | 0.51 | none | +0.51 |
| native fallback `.text` | 0.11 | none | +0.11 |
| ICU data, dynamic symbols | 0.70 | 0.71 | 0 |
| **Total** | about 27.3 | 21.90 | **about +5.5** |

Two thirds of what is left is the instructions. The rest is structure that the native library does not have: a method table, headers, a stub per address-taken function.

### 8.2 What "match" should mean

The file size is the right number when the library is stored uncompressed in the APK (`extractNativeLibs=false`, the default for new projects) and the size on the device is what counts. The size of the download is the compressed one. They differ a lot here:

| | CBC now | Original | CBC / original |
|---|---:|---:|---:|
| raw | 49.94 | 21.90 | 2.28 |
| deflate-6 | 13.03 | 9.47 | 1.38 |
| after Tier 1 (estimate) | 31.95 / 11.77 | | 1.46 / 1.24 |
| after Tier 2 (estimate) | 27.68 / 10.3 | | 1.26 / 1.09 |

In compressed terms the bytecode is nearly equal to the machine code (instructions 8.53 MiB against `.text` 8.33 MiB: bytecode compresses to 0.36 of its size, AArch64 to 0.49), and 84 % of the 3.56 MiB compressed gap is names and per-method records (names 1.70, definitions and hash 1.30), which Tier 1 and Tier 2 target. The raw gap is mostly instructions, which compress well. Whichever is the goal should be stated before the next round of work: with "download size" the case is nearly closed by Tier 2; with "installed size" it cannot be, without the options below.

### 8.3 Experiments that decide the open items

| # | Experiment | What it answers | Cost |
|---|---|---|---|
| E1 | Implement doc 45 level 1, then level 2; read the numbers from `-Map` | how much of the 3 MiB the iterative fold removes | small, writer only |
| E2 | In `lld/CBC/CBCLink.cpp` change the composite pipeline from `OptimizationLevel::O2` to `Oz`; `./build.sh release x86_64`; re-link into a scratch directory as the review did; compare the sum of code bytes in `-Map` | whether the link-time pipeline, which the first version assumed absent, is part of the +15–22 % | one toolchain rebuild, one 5-minute link |
| E3 | Run LLVM's `MergeFunctions` on the composite (it folds functions that are equivalent but not byte-identical, e.g. differing only in a callee that is itself folded) | whether it beats the byte-level fold | one pass added to the pipeline |
| E4 | Compare the same libc++ instantiation (`std::__ndk1::basic_string::append`, `__split_buffer`) in the NDK's libc++ and the CBC one: version, `_LIBCPP_*` configuration, and bytecode against AArch64 | the +0.83 MiB of libc++ (hardening mode is excluded: both `none`) | read-only |
| E5 | Dump the bytecode of the ten most common functions under 32 bytes (about 25 000 pairs, 20.6 against 10.8 bytes) | whether there is a removable fixed cost in a leaf function (frame set-up, return sequence), and what the ISA could encode shorter | read-only; the gain is bounded: 24 800 × 10 B = 0.24 MiB for the pairs, more for the unpaired |
| E6 | Count `call.c`/`ld.fnptr` sites with a `-Map` header line (doc 40 §4) | the saving of calls by definition index (2 bytes per site) | three lines in the writer |
| E7 | Trace the engine start of the keels app (entry and exit of `__cbc_image_init`, count of handles created in `BindBuffer`) | the start-up share of docs 43 §5 and 44 §3, which the size work also moves | one run on the device |

### 8.4 Options beyond Tier 2

* **Instruction density.** Calls carry a 5-byte padded operand today (doc 40 §4), and small functions are 1.9 times their AArch64 size; both are properties of the encoding, not of the optimizer. E5 says how much a leaf function pays. A denser encoding of the most frequent sequences is an ISA change in the engine and the backend; its size is bounded by what E5 shows and cannot be quoted before.
* **Compress the code objects in the file** (per-chunk LZ4/zstd, decompressed when a method is first rewritten). It is the only way to approach the raw size of the original, since the instructions deflate to 8.5 MiB. The cost is anonymous memory instead of file-backed pages, the loss of page sharing between processes, and start-up work; the interpreter already rewrites every method before it runs, so the decompression is one more step in a path that exists. Last resort, and a product decision.
* **Reduce what is shipped**: the 331 native fallback functions, `__cbc_natives`, the ICU data (0.56 MiB, identical in both libraries) are not CBC's cost.
* **Accept the gap** and report the compressed size (§8.2) as the figure of merit.

### 8.5 Order

1. Engine fix of doc 42 (correctness of the change that is already in the tree).
2. Doc 45 level 1: the largest raw saving of the writer-only items, a dozen lines, no engine change.
3. Doc 40 phase A: 14.27 MiB raw, 0.8 MiB compressed, writer only.
4. Doc 44 and doc 43 T1: 1.24 and 0.50 MiB raw, wrap and pass changes.
5. E2, E5, E6, E7, then Tier 2 (docs 41, 40 phase B), which needs the engine.

## 9. Implemented: Tier 1 without doc 44 (2026-12-04)

Docs 40 phase A, 43 T1 and 45 level 1 are implemented and were measured on the keels image (a scratch relink with `-Wl,--gc-sections -Wl,--cbc-short-names -Wl,--icf=all`, stripped with `llvm-strip --strip-all`):

| Step | Stripped file (MiB) | Deflate-6 (MiB) |
|---|---:|---:|
| Before (§5 "Now") | 49.94 | 13.03 |
| After docs 40 A, 43 T1, 45 L1 | **33.18** | **10.91** |
| §5 estimate for the same three steps | 33.19 | about 11.8 |

The raw figure agrees with the arithmetic of §5 (49.94 − 14.27 − 0.50 − 1.98 = 33.19). The deflated figure is 0.9 MiB better than estimated: the tokens and the folded code compress better than the simulation assumed. Measured components: `.cbc.tramp` 1 060 400 → 530 200 bytes; 34 278 methods folded, 2 076 431 bytes; code objects 23.45 MiB; the strings category 4.92 MiB with no mangled name. Remaining in Tier 1: doc 44 (−1.24 MiB raw). Then the file would be about 31.9 MiB, and about 27.7 MiB after Tier 2.

Verified: `lld/test/ELF` (2 071 tests, none failed), `cbc-stdlib-tests/run.sh` with `CBC_FLAGS="-fcbc -Wl,--cbc-short-names -Wl,--icf=all"` (6 600 passed, 0 failed, x86-64), the AArch64 stub layout in `lld/test/ELF/cbc-tramp-stride.s`. Then the aarch64 toolchain and `libcbcengine.so` (Android release, with the engine fix of doc 42) were rebuilt, the image was relinked by `build-keels-cbc.sh check engine link install` and installed in the CJMP SDK (`libkeels_android.so` 34 793 216 bytes = 33.18 MiB, `libcbcengine.so` 930 872 bytes), and the test app was run on the phone (PLR-L29, arm64): it shows the blue "Hello Keels" button, a tap logs `Hello Keels` from the Cangjie handler, `logcat -b crash` is empty and there is no `cannot find info` or `gc info not found` line. That covers 8-byte stubs, tokens, folded code and the GC fix on a real device for this one screen; start-up time, memory and a collection under load were not measured.

## 10. Current figures and what remains (2026-12-14)

This section replaces the budget of §5 and the "remaining" statements of §8 and §9. Measured on the installed libraries after the cbc-engine rebase and the toolchain rebuild; the image is unchanged from §9, the interpreter is smaller.

| | CBC | original | gap |
|---|---:|---:|---:|
| `libkeels_android.so`, MiB | 33.18 | 21.90 | +11.28 |
| deflate-6, MiB | 10.91 | 9.47 | +1.44 |
| `libcbcengine.so`, MiB | 0.67 (was 0.89) | none | +0.67 |

| Part of the CBC library | MiB | deflate-6 |
|---|---:|---:|
| instructions | 22.00 | 8.16 |
| data blobs | 4.13 | 0.73 |
| method definitions | 2.56 | 0.69 |
| code-object headers ("prologue") | 0.99 | 0.13 |
| type definition (method hash) | 0.85 | 0.33 |
| strings (names and tokens) | 0.78 | 0.33 |
| `.cbc.tramp` | 0.51 | 0.09 |
| exceptions, GC maps, stack maps | 0.47 | 0.02 |

Done: stripping, empty safepoint maps, short names (40 A), 8-byte stubs (43 T1), identical code folding level 1 (45).

What remains:

| Opportunity | MiB (raw) | Kind of number |
|---|---:|---|
| 41 V2-B with 40 B: flat method table, calls by definition index (includes V2-A and the tokens) | about 3.5 | estimate from measured parts; engine and format change |
| 44: function-pointer relocations as a table (`__cbc_image_init*`, still 161 methods, 1.39 MiB of code) | about 1.2 | estimate; writer and wrap only |
| 41 V2-C: compact code header | about 0.8 | estimate; format change |
| 46: functions compiled natively when smaller | 0.27 for C functions; perhaps 0.5–1 more for C++ | **measured** for C; C++ is a guess, blocked today |
| 43 T2: no stub for functions native code cannot reach | at most 0.5 | research |
| 45 level 2: folding through calls | unknown | not measured |
| denser instruction encoding | unknown | experiments E1–E7 of §8.3; overlaps with 46 |

Doc 44, format v2 and native C functions together give about 27.4 MiB, 25 % above the original. Closing more needs the instruction side (22.00 MiB against 17.10 MiB of native `.text`).

## Appendix A — reproducing the numbers

Paths are the machine this was measured on. Doc 38 is the build. The CBC library must be the one installed after commit `5ed89f3bf63c`; an older image still has the 2.95 MiB of empty safepoint records.

### A.1 File and section sizes

```bash
SDK=~/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release
CBC=$SDK/ui-engine/android/arm64-v8a/libkeels_android.so
ORIG=$SDK/ui-engine/android.original/arm64-v8a/libkeels_android.so
NATIVE=~/dev/CJMP-Engine/out/keels/aosp_clang_arm64_release/arkui/keels/libkeels_android.so
ls -l "$CBC" "$ORIG" "$NATIVE" \
  "$SDK/ui-engine/android/arm64-v8a/libcbcengine.so" \
  /tmp/kw/cbc/libkeels_cbc.so
readelf -S -W "$CBC"
readelf -S -W "$ORIG"
```

MiB is the byte size divided by 1 048 576. The SDK original is a backup the install stage makes once, the first time it runs.

### A.2 The image, with cbc_stats.py

`cbc-engine/tools/cbc_stats.py` attributes every byte of a `.cbc` image. On this file it used to be quadratic: `RangeMap.add` scanned every span already recorded, and each method rebuilt the set of all known pool offsets. Both are gone. `add` only appends; overlaps are one sort and a sweep at the end (`RangeMap.finish`). A method-code candidate is checked against the other pool starts with a binary search once, in `finalize_method_codes`, not once per method. The walk of this 48 MiB image takes about 6 seconds and then reports the hole below.

```bash
python3 ~/dev/cbc-engine/tools/cbc_stats.py \
  --isa-scan ~/dev/cbc-engine/output/linux_x86_64/tools/isa-scan/isa-scan \
  --dialect e8 -n 30 \
  ~/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release/ui-engine/android/arm64-v8a/libkeels_android.so
```

`--dialect e8` is required: the file is the LLVM writer's dialect (doc 03, the `untypedMemSize` / `usesAlloca` layout), and a file this size should not spend the walk discovering that. As of this measurement the command exits 1:

```
unlabeled hole [65,72) (7 bytes); covered=50369361 total=50393085
```

The coverage check refuses to print the tree while any byte is unlabeled. There are 274 such holes, 23 724 bytes together. The category table in §3 is the same walk with those ranges labelled unlabeled, so the total matches the logical image. The name split in §3.1 is `string_cache` after that walk: a string is a mangled name when it starts with `_Z` or `_R`, a binary blob when it is longer than 8 000 bytes or contains a NUL, and other text otherwise.

### A.3 Per-method code bytes

`-Map` writes `<map>.cbc` as well as the native map (doc 37 §11.1): image size, data-image size, native-table count, and every method's code bytes, largest first.

```bash
# from a KEELS_WORK that already has cbc/obj and keels_compdb.json (doc 38)
cd ~/dev/llvm-project-upstream/cbc-stdlib-tests/cjmp-engine
KEELS_WORK=/tmp/kw ./build-keels-cbc.sh link
# or, to keep the installed library and also get the map, add to the link:
#   -Wl,-Map=/tmp/kw/cbc/keels.map -o /tmp/kw/cbc/libkeels_map.so
```

The map used for §3.2 was `/tmp/kw/cbc/keels.map.cbc` from the link immediately before the safepoint-map change. Its header is `image file: 53340177 bytes; data image: 4394920 bytes; native table: 342 entries; methods: 149060`. Instruction sizes in that file are still the right ones: the writer change does not touch `CBCCompiledMethod::Code`.

Native symbol sizes, from the unstripped same-source library:

```bash
llvm-nm -S --defined-only \
  ~/dev/CJMP-Engine/out/keels/aosp_clang_arm64_release/lib.unstripped/aosp_clang_arm64_release/arkui/keels/libkeels_android.so
```

Text symbols (`T`/`t`/`W`/`w`) sum to 19.00 MiB across 153 332 symbols. The `.text` section is the number to compare against, 17.10 MiB in the SDK original and 17.11 MiB in the same-source build; the symbol sum counts aliases and overlaps the section.

### A.4 Visibility flags

```bash
python3 - <<'PY'
import json
from collections import Counter
d = json.load(open("/tmp/kw/keels_compdb.json"))
c = Counter()
n = 0
for e in d:
    cmd = e.get("command") or ""
    if "aarch64-linux-android" not in cmd:
        continue
    n += 1
    vis = [t for t in cmd.split() if t.startswith("-fvisibility")]
    if not vis:
        c["(none)"] += 1
    for t in vis:
        c[t] += 1
print(n, c)
PY
```

### A.5 Rebuilding so the safepoint change is in the image

```bash
cd ~/dev/llvm-project-upstream
./build.sh release x86_64
cd cbc-stdlib-tests/cjmp-engine
CJMP_ENGINE=~/dev/CJMP-Engine CBC_ENGINE=~/dev/cbc-engine \
CJMP_SDK_HOME=~/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release \
KEELS_WORK=/tmp/kw ./build-keels-cbc.sh link install
```

`./build.sh release aarch64` is not required for this change: both flavours share the host compiler in `build-release`, and the file writer runs there. `link` is enough when `KEELS_WORK/cbc/obj` already holds the bitcode. `install` strips. Expect `link rc=0`, a stripped `libkeels_android.so` of 49.94 MiB, and safepoint maps of 0.14 MiB in the `cbc_stats` walk.

## Appendix B — reproducing the review

`cbc-stdlib-tests/cjmp-engine/size_review.py` holds the measurements of sections 7 and 8; run it as `python3 -I size_review.py <command>` with `CBC_ENGINE=~/dev/cbc-engine` (and `LLVM_BIN` if the toolchain is not in `build-install-release`). Paths are those of appendix A.

```bash
cd ~/dev/llvm-project-upstream/cbc-stdlib-tests/cjmp-engine
export CBC_ENGINE=~/dev/cbc-engine
SDK=~/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release
CBC=$SDK/ui-engine/android/arm64-v8a/libkeels_android.so
ORIG=$SDK/ui-engine/android.original/arm64-v8a/libkeels_android.so
NATIVE_UNSTRIPPED=~/dev/CJMP-Engine/out/keels/aosp_clang_arm64_release/lib.unstripped/aosp_clang_arm64_release/arkui/keels/libkeels_android.so

python3 -I size_review.py sections $CBC $ORIG        # §2: sections
python3 -I size_review.py image $CBC                 # §3: categories, name families, blobs, EXPORTED count, .dynsym count
python3 -I size_review.py tokens $CBC                # doc 40: what short tokens save
python3 -I size_review.py pairs /tmp/kw/cbc/keels.map.cbc $NATIVE_UNSTRIPPED   # §3.2
python3 -I size_review.py icf $CBC                   # doc 45: byte-identical code objects
python3 -I size_review.py compress $CBC $ORIG        # §8.2: deflate-6 by part, in file order
python3 -I size_review.py visibility /tmp/kw/keels_compdb.json   # §4, per command
```

Other numbers of the review and where they come from:

| Number | Command |
|---|---|
| 64 312 hidden stubs, 4 630 global defined functions | `llvm-readelf -s -W /tmp/kw/cbc/libkeels_cbc.so`, count `FUNC` by binding and visibility |
| 96 132 definitions removed by the GC | the link of `link.sh` into a scratch `KEELS_WORK` (symlinks to `cbc/obj`, `keels_compdb.json`, `cjhome`, `stublibs`) with `-Wl,--print-gc-sections=<file> -Wl,-Map=<file> -o <scratch>/x.so` appended, as in A.3; count the lines |
| native link flags (`--icf=all`, `--gc-sections`, `-flto=thin`) | the `ldflags` line of `CJMP-Engine/out/keels/aosp_clang_arm64_release/obj/foundation/arkui/ace_engine/adapter/android/build/libkeels_android.ninja` |
| defined functions in a sample of the bitcode with a non-call use (doc 43) | `llvm-dis` on 60 random objects of `/tmp/kw/cbc/obj`, `@name` occurrences that are not the callee of `call`/`invoke` |
| `icudt72_dat`, 589 840 bytes in `.rodata` | `llvm-readelf -s` of the unstripped output, `OBJECT` symbols by size |
| 159 001–160 000 pointer stores | 160 chunks `__cbc_image_init.N` of exactly 1 000 (`CBCLowerGlobals.cpp`, `FnPtrCap`) in `keels.map.cbc` |
| the name simulation (13.03 → 12.26 MiB) | overwrite every mangled name payload of the installed library that is not in `.dynsym` with `.` + three base-62 digits, zero padded, and compress the file with zlib level 6 |
