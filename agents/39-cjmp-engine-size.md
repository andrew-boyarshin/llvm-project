# 39 — Size of the CBC build of libkeels_android.so against the native one

Status 2026-12-16. All numbers were measured on that date or the day before, with the toolchain of this tree. Sizes are mebibytes (1 MiB = 1 048 576 bytes). This document states only what holds today; earlier revisions, including the section numbering that docs 40–45 cite (`39 §3.2`, `§7`, `A.2`), are in git history (`git show 1418389915f0:agents/39-cjmp-engine-size.md`).

Contents: 1 What is compared · 2 Headline · 3 Full breakdown, code and metadata · 4 Code by source component · 5 Function by function: every mismatch · 6 What the bytecode consists of · 7 Experiments · 8 What can still be gained · 9 What is not known · Appendix A reproducing.

## 1. What is compared

| Name here | What it is |
|---|---|
| **Original** | `libkeels_android.so` shipped in the CJMP SDK (`ui-engine/android.original/`) |
| **Native** | the same sources as the CBC build, compiled natively by this tree's clang 24 against this tree's libc++ 24, libc++abi and libunwind (doc 47 §9), `.gnu_debugdata` removed. The like-for-like reference. Unstripped copy: `~/dev/cbcclang-native-ref/` |
| **CBC installed** | the CBC library in the SDK today (`ui-engine/android/`); a relink of the current bitcode reproduces it (image 33 354 209 bytes) |
| **CBC internalized** | the same bitcode linked with `--cbc-internalize`, which is now the default (§7). Runs the CJMP demo app on a phone with a pixel-identical screen (doc 48 §11) |

`libcbcengine.so`, the interpreter, is a separate 0.67 MiB library and is not included in any number below.

## 2. Headline

| Library, stripped | MiB | × Native |
|---|---:|---:|
| Original | 21.90 | 0.96 |
| Native | 22.77 | 1.00 |
| CBC installed | 33.18 | 1.46 |
| CBC internalized | 29.54 | 1.30 |
| CBC internalized, `-inline-threshold=0` | 29.19 | 1.28 |

The metric is the raw file size. Supplementary: compressed with deflate -6, the same five files are 9.47, 9.45, 10.91, 10.20 and 10.11 MiB.

## 3. Full breakdown, code and metadata

Every byte of each file, in the same categories.

| Category | Native | CBC installed | CBC internalized | What it is on the CBC side |
|---|---:|---:|---:|---|
| Function code | 17.87 | 22.99 | 20.91 | instructions (22.00 / 20.27) and per-method code headers (0.99 / 0.64) |
| Stubs and native fallback code | — | 0.62 | 0.64 | 8-byte trampolines of address-taken functions (0.51 / 0.50), functions CBC cannot represent (0.11 / 0.14) |
| Exception / unwind tables | 0.17 | 0.24 | 0.16 | per-method exception tables |
| Safepoint and stack maps | — | 0.22 | 0.14 | used by the engine's stack walker |
| Method definitions | — | 2.56 | 1.71 | 18 bytes per method (149 060 / 99 825 methods) |
| Name → method hash | — | 0.85 | 0.57 | the type definition `call.c` resolves through |
| Name text | — | 0.79 | 0.55 | short tokens of local methods, full names of the 2 310 exports |
| Data | 4.10 | 4.69 | 4.63 | native: `.rodata` 2.37, `.data.rel.ro`+GOT 1.69, `.data` 0.04. CBC: data image and its relocation records (4.13 / 4.07), ICU data 0.56 |
| Dynamic relocations | 0.46 | 0.01 | 0.01 | CBC keeps data relocations inside the image; function pointers are stored by generated code (counted under function code) |
| Export tables (`.dynsym`, `.dynstr`, hash, versions) | 0.17 | 0.17 | 0.17 | same 2 315 exports |
| Headers, padding, rounding | 0.00 | 0.04 | 0.05 | |
| **File** | **22.77** | **33.18** | **29.54** | |
| `.bss` (memory only, not in the file) | 0.17 | 0.51 | 0.51 | |

The gap to Native, installed: **+10.41**, of which function code +5.12, per-method metadata (definitions, hash, names, maps) +4.42, stubs +0.62, data including relocations +0.14, exception tables +0.07.

Data differs by 0.44 in the internalized image, and almost all of it is identical vtables that the native linker folds and the CBC link does not (doc 48 §5). The initialised globals of the CBC data image by kind: vtables 0.99, VTTs 0.09, typeinfo and type names 0.04, string and constant literals 0.96, other constants 1.90, mutable 0.04.

## 4. Code by source component

Native: `.text` bytes by the source file of each function (DWARF). CBC: bytes of each method (instructions, header, exception table, maps), attributed to the component of the native function with the same name; methods without one are attributed by namespace or prefix (4.6 MiB of the installed column, 0.3 MiB of the internalized one, so the installed split is less precise).

| Component | Native | CBC installed | CBC internalized |
|---|---:|---:|---:|
| ArkUI `ace_engine` | 7.53 | 9.00 | 8.26 |
| libc++ (including template instantiations) | 2.44 | 3.62 | 2.60 |
| Skia core | 1.48 | 1.76 | 1.64 |
| Rosen (`graphic_2d`) | 1.13 | 1.18 | 1.22 |
| ICU | 0.98 | 1.06 | 1.01 |
| Skia GPU | 0.78 | 0.90 | 0.87 |
| image_framework | 0.33 | 0.36 | 0.35 |
| ffmpeg | 0.31 | 0.51 | 0.49 |
| SkSL | 0.28 | 0.29 | 0.29 |
| FreeType | 0.27 | 0.34 | 0.34 |
| HarfBuzz | 0.27 | 0.38 | 0.29 |
| libxml2 | 0.23 | 0.22 | 0.23 |
| libjpeg-turbo | 0.20 | 0.26 | 0.25 |
| everything else, unattributed | 1.63 | 1.96 | 1.82 |
| generated `__cbc_image_init*` | — | 1.40 | 1.38 |
| **Total** | **17.86** | **23.24** | **21.04** |

## 5. Function by function: every mismatch

With the same clang and libc++, functions pair by mangled name (308 of 117 818 pairs need any normalisation).

### 5.1 The installed image: 149 060 methods against 90 376 native function addresses

| | Methods | MiB | How the cause is known |
|---|---:|---:|---|
| Paired with a native function | 117 818 (79.0 %) | 17.21 | |
| Out-of-line copies that internalization removes | 29 454 | 4.49 | experiment: these names are absent from the internalized image. The native ThinLTO link internalizes, inlines and deletes them; the CBC link only hides them |
| Generated data initialisation `__cbc_image_init*` | 161 | 1.39 | by construction; the native library uses relocations (doc 44) |
| Still a function after internalization, inlined away natively | 1 598 | 0.14 | the class is measured; that inlining is the cause is inferred, not checked per function |
| CBC runtime glue `__cbc_*` | 29 | 0.01 | by name |
| **All unpaired** | **31 242** | **6.03** | |

The other direction, native addresses with no CBC method of that name:

| | Addresses | MiB | |
|---|---:|---:|---|
| `OUTLINED_FUNCTION_*` | 5 200 | 0.11 | AArch64 machine outliner; no counterpart by construction |
| Application and third-party functions | 641 | 0.17 | inlined in the CBC link, or code the CBC build takes from elsewhere (libunwind, NEON assembly) |
| libc++ functions | 317 | 0.06 | the largest are `num_get` / `num_put` / `money_put`; not analysed one by one |
| Static initialisers and array destructors | 144 | 0.01 | emitted under different names |
| compiler-rt and unwinder helpers | 50 | 0.01 | `__multf3`, `__addtf3`, outline atomics, ... |
| **All** | **6 352** | **0.36** | |

### 5.2 The internalized image

99 825 methods, 97 536 paired (97.7 %). Unpaired: 2 289 methods, 1.72 MiB, of which 1.37 is `__cbc_image_init*`, 0.01 runtime glue and 0.34 functions that survive in CBC and were inlined natively.

In the other direction 21 117 native addresses (3.51 MiB) are then unpaired: the 6 352 above, plus 14 765 (3.15 MiB) that paired with an out-of-line copy before and are now inlined away on the CBC side too.

### 5.3 Is bytecode larger than AArch64 for the same function?

No, except for very small functions. Paired functions of the installed image (before internalization changes who is inlined into whom), one CBC method per native address; CBC bytes include the method's header and tables:

| Native size, bytes | Functions | Native KiB | CBC KiB | CBC / native |
|---|---:|---:|---:|---:|
| < 32 | 12 793 | 210 | 306 | 1.46 |
| 32–63 | 14 379 | 685 | 623 | 0.91 |
| 64–127 | 22 292 | 1 990 | 1 581 | 0.79 |
| 128–255 | 17 359 | 3 034 | 2 615 | 0.86 |
| 256–511 | 9 723 | 3 375 | 3 285 | 0.97 |
| 512–1023 | 4 619 | 3 171 | 3 235 | 1.02 |
| 1024–4095 | 2 295 | 3 954 | 3 494 | 0.88 |
| ≥ 4096 | 225 | 1 449 | 997 | 0.69 |
| **All** | **83 685** | **17 868** | **16 136** | **0.90** |

So most of the code gap is not encoding density. It is extra functions (§5.1) and, after internalization, different inlining. Outside `__cbc_image_init*` the internalized image has 1.03 MiB more instruction bytes than Native; four compiler changes take that to −0.07 (doc 48 §1, §6).

## 6. What the bytecode consists of

Opcode counts of the installed image, from `-mllvm -cbc-print-opcode-stats`. Counted at code generation, so it includes the copies that identical-code folding removes later and excludes branch widening and literal tables: 6.26 M instructions, 23.24 MiB, 3.89 bytes on average.

| Instruction | Count | MiB | Bytes each |
|---|---:|---:|---:|
| `call.c` | 429 382 | 2.87 | 7.00 |
| 64-bit load | 677 422 | 2.62 | 4.06 |
| 64-bit store | 517 938 | 2.30 | 4.66 |
| move immediate | 575 593 | 1.77 | 3.22 |
| frame address (`LEA_FRAME`) | 297 076 | 1.70 | 6.00 |
| register move | 850 225 | 1.62 | 2.00 |
| add immediate | 299 228 | 1.34 | 4.69 |
| 64-bit compare and branch | 298 955 | 1.14 | 4.00 |
| jump | 253 704 | 0.73 | 3.00 |
| stack-slot load | 225 674 | 0.65 | 3.00 |
| and immediate | 124 371 | 0.52 | 4.40 |
| `ld.fnptr` | 79 702 | 0.52 | 6.84 |

Two encodings stand out as wasteful:

* The callee operand of `call.c` and `ld.fnptr` is **always 5 bytes**: the asm printer reserves a fixed placeholder and the writer patches a padded ULEB into it (`appendNamePlaceholder`). 505 748 operands, 2.41 MiB, referring to 142 942 distinct names with a very skewed distribution (the most frequent name has 34 155 references).
* The displacement of `LEA_FRAME` is a fixed 4-byte integer.

## 7. Experiments

One relink of the same bitcode per row, stripped. `--cbc-internalize` is on by default (doc 47 §8); `--no-cbc-internalize` gives the installed behaviour. The `-mllvm -cbc-opt-level=N` and `-mllvm -cbc-merge-functions` options of this tree are off by default.

| Variant | MiB | Against internalized |
|---|---:|---|
| Installed (control; now `--no-cbc-internalize`) | 33.181 | +3.64 |
| `--cbc-internalize` | **29.543** | — |
| + `-mllvm -cbc-opt-level=1` | 29.700 | +0.16 |
| + `-mllvm -inline-threshold=0` | **29.187** | −0.36 |
| + `-inline-threshold=0`, unroll thresholds 0 | 29.187 | no further effect |
| + `-mllvm -cbc-opt-level=3` | 29.271 | −0.27 |
| + `-mllvm -cbc-merge-functions` | **28.462** | −1.08; 76 345 methods instead of 99 825 |

The last two need backend fixes that are part of this tree (stack-passed `float` HFAs, unnamed functions). With `--cbc-internalize`, O3 and MergeFunctions all on (and `-fvisibility=hidden`), `cbc-stdlib-tests/run.sh` passes completely on x86_64. That run also needs the fix for branches to empty basic blocks: internalization turns switch defaults into `unreachable`, which is one way such a block appears.

## 8. What can still be gained

Doc 48 has the byte-exact account of the gap and the path to parity. The short form, raw MiB:

| Step | Library | Basis |
|---|---:|---|
| `--cbc-internalize` | 29.54 | measured |
| + five hidden compiler options (3-byte callee operands, constant folding, no return-register fill, two small encodings) | **27.82** | measured, doc 48 §6 |
| + `-inline-threshold=0 -inline-instr-cost=8` | **27.43** | measured, doc 48 §7; trades speed |
| pointer fixups as a chain through the slots instead of code | −1.19 | computed, doc 44 |
| variable-length `LEA_FRAME` displacement | −0.75 | computed, doc 48 §4; engine change |
| format v2: calls by index, 4-byte method records, compact code headers | −2.8 | estimated, doc 48 §10; engine change |
| new opcodes, fewer entry stubs | −0.86 | computed and estimated, doc 48 §10; engine change |
| Native, for comparison | **22.77** | measured |

Without engine changes CBC gets to about 26.3 MiB. Parity needs the format change. `-mllvm -cbc-merge-functions` (−1.08, measured) is on top of this.

## 9. What is not known

* How the libraries behave beyond the demo app. The internalized ones, including the one with all five options, start, render its screen identically and run its button handler; nothing larger has been tried on a device.
* The speed cost of anything here, including the inliner settings and MergeFunctions.
* Start-up time and resident memory against Native. Only file sizes and `.bss` were compared.
* Why Native is 0.87 MiB larger than Original. 0.8 MiB of `.text` appears when going from NDK 30's clang 21 to clang 24 (doc 47 §9); it was not isolated further.

## Appendix A — reproducing

Paths are those of the measurement machine. `KEELS_WORK` is a tree built by `build-keels-cbc.sh` (doc 38).

```bash
# relink without touching the installed library; append the variant's options
cd ~/dev/llvm-project-upstream/cbc-stdlib-tests/cjmp-engine
KEELS_WORK=<work> KEELS_LINKSET=<work>/linkset.json bash link.sh -L<work>/stublibs \
  -Wl,--version-script=$HOME/dev/CJMP-Engine/foundation/arkui/ace_engine/adapter/android/build/libkeels_android.map \
  -fcbc-mode-list=$PWD/variadic-exports.modelist -Wl,--gc-sections -Wl,--cbc-short-names -Wl,--icf=all \
  -Wl,-Map=<work>/cbc/keels.map          # internalization is the default; --no-cbc-internalize turns it off
llvm-strip --strip-all <work>/cbc/libkeels_cbc.so        # the size to compare
```

* Image categories (§3): `CBC_ENGINE=~/dev/cbc-engine python3 -I size_review.py image <lib>`; ELF sections: `llvm-readelf -S -W <lib>`.
* Opcode counts and callee reference counts (§6): add `-Wl,-mllvm=-cbc-print-opcode-stats=<file>`.
* Globals of the data image (§3): add `-Wl,-mllvm=-cbc-print-globals=<file>`.
* Native reference (§1): `RUNTIMES_ROOT=<prefix> LLVM_ROOT=<prefix> ./build_android_arm64.sh` in CJMP-Engine (doc 47 §9), then `llvm-objcopy --remove-section .gnu_debugdata`.
* Component attribution (§4): `llvm-symbolizer --obj=<native unstripped> --functions=none --no-inlines` over the text symbol addresses of `llvm-nm`, joined by name with the methods of `<map>.cbc`. Pairing rules are in doc 47 §1. These joins were done with one-off scripts that are not in the tree.
