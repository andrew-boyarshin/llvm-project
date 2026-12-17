# 39 — CBC against native: the size of libkeels_android.so, the whole gap, and the way to parity

Status 2026-12-17. Everything here was measured on that date with the toolchain of this tree, on the CJMP keels library (`libkeels_android.so`), stripped, raw file size; MiB = 1 048 576 bytes. The document states only what holds today. Earlier revisions are in git history: the section numbering that docs 40–45 cite (`39 §3.2`, `§7`, `A.2`) is that of `git show 1418389915f0:agents/39-cjmp-engine-size.md`, and the separate document 48 (the byte-exact comparison, instruction analysis and parity path) was merged into this one and is `git show 2118413077c0:agents/48-cbc-native-parity.md`.

Contents: 1 What is compared · 2 Headline · 3 The gap, byte for byte · 4 What the CBC file format costs · 5 Code by source component · 6 Function by function · 7 Instructions · 8 Data, symbol by symbol · 9 Pointer fixups · 10 Inlining and other link-time settings · 11 Small functions as native code · 12 Run time: start-up, CPU, memory · 13 The way to parity and beyond · 14 Verification · 15 What is not known · Appendix A reproducing.

---

## 1. What is compared

| Name here | What it is |
|---|---|
| **Original** | `libkeels_android.so` shipped in the CJMP SDK (`ui-engine/android.original/`) |
| **Native** | the same sources as the CBC build, compiled natively by this tree's clang 24 against this tree's libc++ 24, libc++abi and libunwind (doc 47 §9), `.gnu_debugdata` removed. The like-for-like reference. Unstripped copy: `~/dev/cbcclang-native-ref/` |
| **CBC installed** | the CBC library in the SDK (`ui-engine/android/`), built before the work of section 2; image 33 354 209 bytes |
| **CBC today** | the current bitcode linked by this tree's toolchain with no option: internalization, callee-operand width chosen per image, no zero-fill of result registers, zero-register moves, identical constants folded, pointer fixups as a chain through the slots |

`libcbcengine.so`, the interpreter, is a separate 0.67 MiB library (700 968 bytes) and is not in any number below.

Original and Native differ by 0.87 MiB (section 2).

## 2. Headline

| Library, stripped | Bytes | MiB | × Native |
|---|---:|---:|---:|
| Original | 22 960 824 | 21.90 | 0.96 |
| Native | 23 875 096 | 22.77 | 1.00 |
| CBC installed | 34 793 216 | 33.18 | 1.46 |
| **CBC today** | **27 909 248** | **26.62** | **1.17** |
| CBC today, `-inline-threshold=0 -inline-instr-cost=8` | 27 499 696 | 26.23 | 1.15 |
| CBC today, that and `-cbc-opt-level=3 -cbc-merge-functions` (section 10.3) | 26 167 568 | 24.96 | 1.10 |

The metric is the raw file size. Supplementary: compressed with deflate -6 the files are 9.47 (Original), 9.45 (Native), 10.91 (installed) and 9.72 MiB (today).

**How today's figure was reached**, one relink of the same bitcode per row:

| Step | MiB | Change |
|---|---:|---:|
| CBC installed (already has the short method names of doc 40, 8-byte stubs of doc 43 and identical-code folding of doc 45) | 33.18 | |
| `--cbc-internalize`, now the default (doc 47 §8) | 29.54 | −3.64 |
| callee-operand width chosen per image (5 → 3 bytes), identical constants folded, no zero-fill of result registers, zero-register moves | 27.81 | −1.73 |
| pointer fixups as a chain through the slots (doc 44) | **26.62** | −1.20 |

The Original is 0.87 MiB smaller than Native, which is a property of the compiler and library versions: this source built with the NDK r30 toolchain (clang 21) is 21.88 MiB, 0.02 MiB from the shipped library, and clang 24 with libc++ 24 makes it 0.89 MiB bigger. By section the difference to the shipped library is `.text` +0.795 (17.105 → 17.867), relocations +0.04, `.data.rel.ro` +0.04, exception tables +0.007. Of the 66 000 functions that pair by name between the r30 build and this one 60 254 are bigger, by 4.4 % weighted (+0.542 MiB in application-named functions, +0.120 in libc++-named), uniformly about 4 % per function, so it is the compiler and not one library; it was not isolated further. Against the Original the gap of CBC today is 4.72 MiB, against Native 3.85.

## 3. The gap, byte for byte

Every byte of each file, in the same categories (`size_waterfall.py`); the rows add up to the file sizes.

| Category | Native | CBC installed | CBC today | Gap today |
|---|---:|---:|---:|---:|
| Instructions of functions | 17.867 | 20.61 | 17.799 | **−0.068** |
| Code object headers | 0 | 0.99 | 0.634 | +0.634 |
| Method definitions | 0 | 2.56 | 1.711 | **+1.711** |
| Method name lookup table | 0 | 0.85 | 0.570 | +0.570 |
| Method name text | 0 | 0.79 | 0.549 | +0.549 |
| Native-to-CBC entry stubs | 0 | 0.51 | 0.504 | +0.504 |
| Native glue code linked in | 0 | 0.11 | 0.135 | +0.135 |
| GC maps and stack maps | 0 | 0.22 | 0.140 | +0.140 |
| Load-time pointer fixups: `.rela.*` natively; generated code in CBC | 0.464 | 1.39 | 0.001 | **−0.463** |
| Data | 4.094 | 4.69 | 4.198 | +0.104 |
| Unwinding and exception tables | 0.169 | 0.24 | 0.165 | −0.004 |
| Dynamic symbol and export tables | 0.172 | 0.17 | 0.175 | +0.003 |
| Dynamic relocations of the glue | | 0.01 | 0.010 | +0.010 |
| Headers, padding | 0.003 | 0.04 | 0.026 | +0.023 |
| **File** | **22.769** | **33.18** | **26.616** | **+3.847** |
| `.bss` (memory only, not in the file) | 0.17 | 0.51 | 0.50 | |

The installed column is in the categories of the old measurement (its instruction row is the 22.00 MiB of instructions minus the 1.39 of generated fixup code; its gap to Native was +10.41 MiB: function code +5.12, per-method metadata (definitions, hash, names, maps) +4.42, stubs +0.62, data including relocations +0.14, exception tables +0.07). Native data is `.rodata` 2.37, `.data.rel.ro` and GOT 1.65, `.data` 0.04; CBC data is the data image with its relocation records and the ICU data (0.56). "Instructions" is `.text` + `.plt` natively and instruction bytes outside `__cbc_image_init*` in CBC, both after identical-code folding. The `.bss` of CBC is `__cbc_exported_handles`, 8 bytes for each of the 66 020 entry stubs.

In one paragraph: **the bytecode itself is not the problem.** Instructions are already 0.07 MiB smaller than the AArch64 code, data is within 0.10, and the pointer fixups, which cost 1.0 MiB more than natively before the chain, now cost nothing. What remains is the file format: 4.28 MiB of per-method metadata, stubs and glue (section 4) against a native library that carries 0.46 MiB of relocations and none of that.

Two caveats, one each way. Native `.text` contains 166 365 `bti`/`paciasp`/`autiasp` instructions, 0.63 MiB of branch protection that bytecode does not need. And native uses APS2 for its relocations; with RELR it would be 0.42 MiB smaller (doc 44 §3).

## 4. What the CBC file format costs

Everything in the file that exists because the code is in a CBC image and has no counterpart in an ELF library.

| Item | MiB | Per unit | What it is for | What ELF does instead |
|---|---:|---|---|---|
| Method definitions | 1.711 | 18 B × 99 659 methods | name offset, owner, signature, flags, code offset | nothing: a local function is an address |
| Code object headers | 0.634 | ≈ 9 B × 73 316 code objects | frame size, register masks, slot lists, lengths | prologue instructions (already counted as code) |
| Name lookup table | 0.570 | ≈ 6 B per method | `call.c` and `ld.fnptr` find their target by name | the static linker resolves calls |
| Name text | 0.549 | ≈ 5.8 B per method | the names being looked up (short tokens for local methods, full names for the 2 310 exports) | stripped |
| Entry stubs | 0.504 | 8 B × 66 020 | a native-callable address for every exported or address-taken method | the function's own address |
| Native glue | 0.135 | | loader, entry code, 735 functions CBC cannot represent or keeps native (below) | nothing |
| GC and stack maps | 0.140 | | the engine's stack walker | nothing |
| Headers, padding, relocations of the glue | 0.035 | | | |
| **Without any ELF counterpart** | **4.275** | | **16.1 % of the file** | |

Native pays 0.464 for relocations, which CBC does not (the fixup information sits in the data image itself, section 9), so the net overhead is 3.81 MiB. Exception tables (0.165) and dynamic symbol tables (0.175) are the same size as in ELF (0.169, 0.172) and are not in the list.

A method costs about **40 bytes before its first instruction** (definition 18, lookup 6, name 6, header 9) and 8 more if its address is taken. The median method has 47 bytes of instructions (mean 194): 25.7 % of the methods are 16 bytes or shorter, 39.2 % 32 or shorter, 58.5 % 64 or shorter.

The native glue, 141 252 bytes: 335 `__cbc_nat.*` functions of 96 952 bytes (NEON assembly and intrinsics that bytecode has no instructions for), 367 other functions kept native, 40 672 bytes (the largest `sscanf_s`, `SkPath::transform`, `SkEdgeClipper::*`, `baseline::clut`), the compiler-rt long-double helpers of 3 488 bytes, and 140 bytes of start-up glue.

The stubs are for pointers in data: of 63 543 distinct address-taken functions 59 405 are only stored in data slots (vtables, tables of handlers; 54 038 of them in exactly one slot), 3 923 only through `ld.fnptr`, and 2 315 are exported by name (doc 43).

## 5. Code by source component

Native: `.text` bytes by the source file of each function (DWARF), after identical-code folding. CBC: instruction bytes of each method (headers, exception tables and maps are not in this table), attributed to the component of the native function with the same name; methods without one are attributed by namespace or prefix (0.3 MiB; in the installed column 4.6 MiB, so that split was less precise). The installed column is the old measurement and includes headers, exception tables and maps, so it is not comparable with today's; it is kept for history.

| Component | Native | CBC today | Δ | CBC installed (old basis) |
|---|---:|---:|---:|---:|
| ArkUI `ace_engine` | 7.526 | 7.766 | +0.240 | 9.00 |
| libc++ (including template instantiations) | 2.437 | 2.386 | −0.051 | 3.62 |
| Skia core | 1.483 | 1.547 | +0.065 | 1.76 |
| Rosen (`graphic_2d`) | 1.132 | 1.131 | −0.001 | 1.18 |
| ICU | 0.976 | 0.947 | −0.030 | 1.06 |
| Skia GPU | 0.783 | 0.819 | +0.036 | 0.90 |
| image_framework | 0.332 | 0.332 | 0.000 | 0.36 |
| ffmpeg | 0.312 | 0.478 | +0.166 | 0.51 |
| SkSL | 0.275 | 0.273 | −0.002 | 0.29 |
| FreeType | 0.274 | 0.329 | +0.055 | 0.34 |
| HarfBuzz | 0.273 | 0.274 | +0.001 | 0.38 |
| libxml2 | 0.228 | 0.215 | −0.013 | 0.22 |
| libjpeg-turbo | 0.196 | 0.249 | +0.054 | 0.26 |
| no source file known | 0.346 | 0.394 | +0.048 | |
| everything else, unattributed | 1.288 | 1.294 | +0.006 | 1.96 (with the row above and native's 1.63) |
| generated `__cbc_image_init*` | — | 0.001 | +0.001 | 1.40 |
| **Total** | **17.861** | **18.435** | **+0.574** | 23.24 |

The CBC total is before identical-code folding (which removes 0.636 MiB; the file has 17.799, section 3). Headers (0.634) are separate. FFmpeg, FreeType and libjpeg-turbo have the largest relative excess (53 %, 20 %, 27 %); why has not been analysed per function (section 15). The excess of ArkUI (0.240) and Skia is probably the inlining difference of section 10 (not checked per function).

## 6. Function by function

With the same clang and libc++, functions pair by mangled name (normalisation of the ABI tag, `__ndk1`/`__1` and `.llvm.N` is needed for 308 of 117 818 pairs; pairing rules in doc 47 §1).

### 6.1 Today

99 659 methods, 97 537 paired with a native function (97.9 %). Unpaired: 2 122 methods, 0.321 MiB, of which 2 088 (0.314) are application and library functions that survive as separate methods in CBC and are inlined natively and 34 (0.007) CBC runtime and generated functions.

The other direction: 90 376 native function addresses, 69 260 paired, **21 116 unpaired (3.51 MiB)**. 6 352 (0.361 MiB) have no counterpart even in the installed image, 14 764 (3.151 MiB) are inlined away on the CBC side since internalization:

| Native addresses with no CBC method of that name, in the installed image | Addresses | MiB | |
|---|---:|---:|---|
| `OUTLINED_FUNCTION_*` | 5 200 | 0.11 | AArch64 machine outliner; no counterpart by construction |
| Application and third-party functions | 641 | 0.17 | inlined in the CBC link, or code the CBC build takes from elsewhere (libunwind, NEON assembly) |
| libc++ functions | 317 | 0.06 | the largest are `num_get` / `num_put` / `money_put`; not analysed one by one |
| Static initialisers and array destructors | 144 | 0.01 | emitted under different names |
| compiler-rt and unwinder helpers | 50 | 0.01 | `__multf3`, `__addtf3`, outline atomics, ... |
| **All** | **6 352** | **0.36** | |

### 6.2 The installed image, before internalization

149 060 methods against 90 376 native function addresses:

| | Methods | MiB | How the cause is known |
|---|---:|---:|---|
| Paired with a native function | 117 818 (79.0 %) | 17.21 | |
| Out-of-line copies that internalization removes | 29 454 | 4.49 | experiment: these names are absent from the internalized image. The native ThinLTO link internalizes, inlines and deletes them; the CBC link only hid them |
| Generated data initialisation `__cbc_image_init*` | 161 | 1.39 | by construction; the native library uses relocations (doc 44) |
| Still a function after internalization, inlined away natively | 1 598 | 0.14 | the class is measured; that inlining is the cause is inferred, not checked per function |
| CBC runtime glue `__cbc_*` | 29 | 0.01 | by name |
| **All unpaired** | **31 242** | **6.03** | |

### 6.3 Is bytecode larger than AArch64 for the same function?

Not per instruction. Paired functions of the installed image (before internalization changed who is inlined into whom and before the size options), one CBC method per native address; CBC bytes include the method's header and tables:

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

The same pairing on today's image (68 898 pairs, CBC instruction bytes only, the method header not included):

| Native size, bytes | Functions | Native KiB | CBC KiB | CBC / native | with the 9-byte header |
|---|---:|---:|---:|---:|---:|
| < 32 | 11 301 | 181 | 490 | 2.70 | 3.10 |
| 32–63 | 11 954 | 568 | 589 | 1.04 | 1.17 |
| 64–127 | 17 897 | 1 602 | 1 496 | 0.93 | 1.01 |
| 128–255 | 14 060 | 2 466 | 2 583 | 1.05 | 1.08 |
| 256–511 | 7 887 | 2 743 | 3 216 | 1.17 | 1.19 |
| 512–1023 | 3 726 | 2 558 | 3 196 | 1.25 | 1.26 |
| 1024–4095 | 1 881 | 3 246 | 4 280 | 1.32 | 1.32 |
| ≥ 4096 | 192 | 1 265 | 1 670 | 1.32 | 1.32 |
| **All** | **68 898** | **14 632** | **17 524** | **1.20** | **1.23** |

The two tables differ because internalization changed what is inlined into what, so the same name no longer means the same code: the whole-program link inlines more than native ThinLTO does (section 10), a CBC method then contains callees that are separate functions natively, and the larger the function the more of them it contains (the 21 116 unpaired native functions, 3.51 MiB, are what it absorbed; this is the likely cause, not checked per function). Use the first table for the density of the encoding (0.90, and 0.79–0.91 in the middle of the range) and this one only to see where inlining moved the code. Short functions are where the format costs: below 32 bytes CBC is 2.7 times native, because a function of that size is mostly the bytecode's fixed parts (`call.c` is 5 bytes, `ret` 2) against a native prologue it no longer needs, and the 9-byte code header on top makes it 3.1.

### 6.4 The same function, both ways

21 small C functions (`cbc-stdlib-tests/cjmp-engine/micro/m.c`: `struct S { long a, b; int i; unsigned char c; _Bool f; double d; }`, external `sink`, `use`, a 400 000-byte global) compiled with the current compiler at `-Oz` for CBC and for AArch64 Android (the native code carries `bti`/`paciasp`); bytes of code, CBC without the 9-byte header:

| Function | CBC | native |
|---|---:|---:|
| call, then add 1 | 11 | 32 |
| call in tail position | 7 | 8 |
| address of a local passed to a call | 15 | 44 |
| address of a local passed, then a field of it loaded | 19 | 44 |
| store into a local, pass its address | 19 | 44 |
| load a field through a pointer | 6 | 12 |
| address of a field | 6 | 12 |
| indexed store into a global array, load of another global | 26 | 68 |
| address of a global | 9 | 16 |
| address of a function passed to a call | 12 | 16 |
| test a `bool` field, call or return a constant | 28 | 52 |
| load a byte, zero-extend | 6 | 12 |
| call, zero-extend the 32-bit result | 15 | 32 |
| return 0.0 | 12 | 12 |
| return 1.5f | 8 | 12 |
| compare two doubles, call or return | 18 | 28 |
| multiply by a 64-bit constant | 14 | 28 |
| 32-bit add of a constant | 6 | 12 |
| store zero to two fields | 12 | 12 |
| copy 16 bytes | 18 | 16 |
| test one bit, call or return | 25 | 24 |
| **All 21** | **292** | **536** |

```
return sink(x) + 1;                    CBC, 11 bytes             native -Oz, 32 bytes
                                        5  call.c sink            paciasp
                                        4  add.w64 ir1, ir1, 1    stp  x29, x30, [sp, #-16]!
                                        2  ret                    mov  x29, sp
                                                                  bl   sink
                                                                  add  x0, x0, #1
                                                                  ldp  x29, x30, [sp], #16
                                                                  autiasp
                                                                  ret

struct S s; s.b = v; use(&s);          CBC, 19 bytes             native -Oz, 44 bytes
                                        6  lea.frame ir2, 0       paciasp
                                        4  st.64 ir1, [ir2 + 8]   sub  sp, sp, #48
                                        2  mov   ir1, ir2         str  x0, [sp, #8]
                                        5  call.c use             mov  x0, sp
                                        2  ret                    stp  x29, x30, [sp, #32]
                                                                  add  x29, sp, #32
                                                                  bl   use
                                                                  ldp  x29, x30, [sp, #32]
                                                                  add  sp, sp, #48
                                                                  autiasp
                                                                  ret

if (x & 0x40000) return sink(1);       CBC, 25 bytes             native -Oz, 24 bytes
return 2;                               2  mov   ir2, ir1         bti  c
                                        3  mov   ir1, 2           tbnz w0, #18, L
                                        6  and   ir2, ir2, 0x40000 mov  w0, #2
                                        4  bne   ir2, irz, L       ret
                                        3  mov   ir1, 1         L: mov  w0, #1
                                        5  call.c sink            b    sink
                                        2  ret
```

CBC has no prologue, epilogue or frame set-up, which is why most functions are smaller. It loses on bit tests (the `and` + `bne` pair against `tbnz`), on 16-byte copies (`ldp`/`stp` against two loads and two stores) and on the moves marked in section 7.5: in the "test a `bool` field" function the 28 bytes contain a `mov ir1, ir1` that does nothing. Before the size options the first function was 16 bytes, the second 26, because every return zeroed the result registers that carry nothing.

## 7. Instructions

Counts are of the instructions as generated (`-mllvm -cbc-print-instructions`, one line per instruction): 5 230 620 instructions, 18.435 MiB, 3.70 bytes on average, **before** identical-code folding, which removes 0.636 MiB of them from the file (the 17.799 of section 3). Native sequences are what this tree's clang emits at `-Oz` for the same C, compiled both ways. `__cbc_image_init*` (0.001 MiB) is included.

### 7.1 What the bytecode consists of

| Instruction | Count | MiB | Bytes each |
|---|---:|---:|---:|
| 64-bit load | 584 406 | 2.276 | 4.08 |
| `call.c` | 370 850 | 1.768 | 5.00 |
| frame address (`LEA_FRAME`) | 265 864 | 1.521 | 6.00 |
| 64-bit store | 329 841 | 1.281 | 4.07 |
| add immediate (64-bit) | 276 647 | 1.244 | 4.72 |
| register move | 616 160 | 1.175 | 2.00 |
| move immediate | 396 297 | 1.130 | 2.99 |
| 64-bit compare and branch | 276 026 | 1.053 | 4.00 |
| stack-slot load | 249 370 | 0.714 | 3.00 |
| jump | 241 005 | 0.690 | 3.00 |
| 32-bit compare and branch | 130 793 | 0.499 | 4.00 |
| stack-slot store | 147 886 | 0.423 | 3.00 |
| and immediate (64-bit) | 95 537 | 0.410 | 4.50 |
| indirect call | 99 278 | 0.284 | 3.00 |
| `ld.fnptr` | 8 515 | 0.035 | 4.29 |

Four encodings were wasteful and have been fixed: the callee operand of `call.c` and `ld.fnptr` was always 5 bytes (a padded ULEB of the name offset; now 3, 4 or 5 per image, so calls are 5 bytes and `ld.fnptr` 4.29 instead of 7.00 and 6.84), every `return` zeroed the result registers that carry nothing (3 to 5 bytes, 0.30 MiB), `mov d, 0` was 3 bytes (now a 2-byte move from the zero register, 0.11 MiB), and `LEA_FRAME`'s displacement is still a fixed 4-byte integer (7.4).

### 7.2 Every opcode that averages more than 4 bytes

Each use of each such opcode was classified by a per-function dataflow over registers and spill slots (`insts_classify.py`).

| Opcode | Count | MiB | Avg | Main reason it is over 4 | Native for the same | What would help | Saving, MiB |
|---|---:|---:|---:|---|---|---|---:|
| `ld.raw.mem.64` | 584 406 | 2.276 | 4.08 | globals: 6 bytes (offset from the image base beyond 128 KiB) | `adrp`+`ldr`, 8 | already smaller than native; short displacement form (7.8) | in 0.99 |
| `call.c` | 370 850 | 1.768 | 5.00 | callee operand, 3 bytes | `bl`, 4 | callees numbered by use (7.7); tail-call opcode | 0.48; 0.09 |
| `lea.frame` | 265 864 | 1.521 | 6.00 | displacement is a fixed 32-bit field | `add x, sp, #i`, 4, or 0 when folded into `ldr`/`str` | variable-length displacement (7.4) | 0.75 |
| `st.raw.mem.64` | 329 841 | 1.281 | 4.07 | as loads | `adrp`+`str`, 8 | as loads | in 0.99 |
| `add.w64 #imm` | 276 647 | 1.244 | 4.72 | addresses of globals are 6 bytes | `adrp`+`add`, 8 | already smaller; order globals by use (7.6) | 0.05 |
| `and.w64 #imm` | 95 537 | 0.410 | 4.50 | masks before a branch, or after a load that already zero-extends; 8 bytes for `0xffffffff` | `tbz` 4 for mask+branch; 0 after `ldrb`; `mov w, w` 4 | drop the masks that follow a load (7.5); bit-test branch (7.9) | 0.09; 0.19 |
| `ld.raw.mem.8` | 103 525 | 0.409 | 4.14 | globals, 6 bytes | `adrp`+`ldrb`, 8 | already smaller | in 0.99 |
| `ld.raw.mem.32` | 81 877 | 0.328 | 4.20 | globals, 6 bytes | `adrp`+`ldr`, 8 | already smaller | in 0.99 |
| `st.raw.mem.8` | 77 226 | 0.301 | 4.08 | globals, 6 bytes | `adrp`+`strb`, 8 | already smaller | in 0.99 |
| `st.raw.mem.32` | 71 031 | 0.276 | 4.07 | globals, 6 bytes | `adrp`+`str`, 8 | already smaller | in 0.99 |
| `ld.raw.mem.f32` | 31 864 | 0.123 | 4.05 | globals, fields beyond 1 KiB | as integer loads | already at parity | in 0.99 |
| `and.w32 #imm` | 24 938 | 0.105 | 4.42 | masks wider than 8 bits | `and w, w, #mask`, 4; `tbz` for single bits | bit-test branch, as above | in the above |
| `st.raw.mem.f32` | 25 381 | 0.097 | 4.02 | as above | 4 or 8 | at parity | in 0.99 |
| `fmov.w64 #imm` | 9 174 | 0.087 | 10.00 | raw 64-bit immediate, also for 0.0 | `movi d, #0` 4; `fmov d, #1.5` 4; else literal load 8 + 8 | short forms for 0 and imm8 | 0.03 |
| `add.w32 #imm` | 22 540 | 0.090 | 4.20 | large constants | `add w`, 4, or `mov`+`add`, 8 | already smaller | in 0.21 |
| `fmov.w32 #imm` | 14 161 | 0.081 | 6.00 | raw 32-bit immediate, also for 0.0f | `movi` / `fmov s, #imm`, 4 | short forms for 0 and imm8 | 0.03 |
| float compare-and-branch | 15 868 | 0.076 | 5.00 | — | `fcmp` + `b.cond`, 8 | already smaller | — |
| `ld.fnptr` | 8 515 | 0.035 | 4.29 | 3- to 5-byte name operand | `adrp`+`add`, 8 | numbered by use | in 0.48 |
| `ld.raw.mem.f64` | 9 108 | 0.035 | 4.07 | as loads | 4 or 8 | at parity | in 0.99 |
| `st.raw.mem.f64` | 6 648 | 0.026 | 4.08 | as stores | 4 or 8 | at parity | in 0.99 |
| `mul.w64 #imm` | 5 007 | 0.023 | 4.72 | hash multipliers, 12 bytes | `mov`+3×`movk`+`mul`, 20 | already smaller | — |
| `mul.w32 #imm` | 1 772 | 0.008 | 4.56 | large constants | `mov`(+`movk`)+`mul`, 8–12 | already smaller | — |

So there are four kinds: **operands that are padded or fixed-width** (`call.c`, `ld.fnptr`, `lea.frame`, `fmov`), **work that native gets for free** (masks), **opcodes that are over 4 and still smaller than native** (everything that touches a global, float branches, big multiplies), and **opcodes at 4.0x** that are at parity (loads and stores through pointers).

### 7.3 Usage patterns, per opcode

Shares are of the opcode's bytes; patterns under 2 % are left out.

**`call.c`**

| Pattern | Share | CBC | Native |
|---|---:|---|---|
| ordinary call, arguments in registers | 81.9 % | `call.c f` = 5 | `bl f` = 4 |
| call in tail position | 12.9 % | `call.c f` + `ret` = 7 | `b f` = 4 |
| call of `memcpy`, `memset`, `strlen`, … | 4.0 % | 5 | `bl` = 4, or inline code |
| call of a CBC runtime helper | 1.1 % | 5 | no call, or `bl` |

A tail-call opcode would save the `ret` at 47 768 sites (0.09 MiB). Argument set-up moves before calls are another 0.56 MiB, the same `mov`s native has.

**`lea.frame`** (address of a stack object)

| Pattern | Share | CBC | Native |
|---|---:|---|---|
| passed to a call, and used again | 32.2 % | 6, then loads/stores of 4 | `add x0, sp, #i` = 4, then `ldr [sp, #i]` = 4 |
| passed to a call only | 27.3 % | 6 | `add x0, sp, #i` = 4 |
| base of one load or store | 22.5 % | 6 + 4 = 10 | `ldr x0, [sp, #i]` = 4 |
| base of several loads or stores | 8.4 % | 6 + 4n | 4n |
| other | 8.9 % | 6 | 4 |

**`ld.raw.mem.64`**

| Pattern | Share | CBC | Native |
|---|---:|---|---|
| field of an object reached through a loaded pointer | 35.7 % | 4 | `ldr x, [x, #i]` = 4 |
| field of a pointer parameter | 24.6 % | 4 | 4 |
| stack object, base from `lea.frame` | 14.5 % | 4 (+ the `lea.frame`) | `ldr x, [sp, #i]` = 4 |
| computed pointer | 5.8 % | 4 | 4 |
| field address computed before | 5.2 % | 4 | 4 |
| global variable beyond 128 KiB of the image | 4.4 % | 6 (+ 3 once per function for the image base) | `adrp` + `ldr` = 8 |
| field of a call result | 2.9 % | 4 | 4 |
| pointer merged from several paths | 2.6 % | 4 | 4 |
| field beyond 1 KiB of an object | 2.4 % | 5 | 4 |

Native merges neighbours into `ldp`: 18 783 pairs of CBC loads could be one instruction.

**`st.raw.mem.64`**

| Pattern | Share | CBC | Native |
|---|---:|---|---|
| stack object, base from `lea.frame` | 48.0 % | 4 (+ the `lea.frame`) | `str x, [sp, #i]` = 4 |
| field of a pointer parameter | 20.9 % | 4 | 4 |
| field of a call result (constructors after `new`) | 14.8 % | 4 | 4 |
| computed pointer | 3.6 % | 4 | 4 |
| field of an object reached through a loaded pointer | 3.3 % | 4 | 4 |
| global variable | 2.7 % | 6 | `adrp` + `str` = 8 |
| field beyond 1 KiB of an object | 3.3 % | 5 | 4 |

Native merges neighbours into `stp`: 42 379 pairs of CBC stores (many of them two zero stores) could be one instruction. A 5-byte pair form for loads and stores is worth 0.175 MiB (engine).

**`add.w64 #imm`**

| Pattern | Share | CBC | Native |
|---|---:|---|---|
| address of a global, passed to a call (string literals mostly) | 20.4 % | 6 | `adrp` + `add` = 8 |
| address of a global, stored (vtable pointers in constructors) | 13.6 % | 6 | `adrp` + `add` = 8 |
| address of a global, kept, returned or mixed | 7.7 % | 6 | 8 |
| address of a field, passed to a call (`&obj->member`) | 14.0 % | 4 | `add x0, x0, #i` = 4 |
| address of a field, other uses | 15.5 % | 4 | 4 |
| subtract a constant | 10.4 % | 4 | `sub` = 4 |
| `p += 8` and other induction steps | 9.9 % | 4 | 4, or 0 with post-increment addressing |
| offset into a stack object | 4.0 % | 4 | folded, often 0 |
| other | 4.5 % | 4–5 | 4 |

**`and.w64 #imm` and `and.w32 #imm`**

| Pattern | Share (w64 / w32) | CBC | Native |
|---|---:|---|---|
| `x & 1` then branch (a `bool` is tested) | 44.2 % / 2.8 % | `and` 4 + `bne` 4 = 8 | `tbz w, #0` = 4 |
| `x & 0xff`, zero-extend a byte | 22.4 % / 26.2 % | 4; **redundant when x was just loaded by `ld.raw.mem.8`, 24 362 sites** | 0 after `ldrb` |
| `x & 1`, no branch (normalising a `bool` result) | 9.0 % / 8.2 % | 4 | 0 or 4 |
| `x & 0xffffffff` | 6.8 % / — | 8 | `mov w, w` = 4, or 0 |
| `x & 0xffff` | 2.9 % / 12.6 % | 5 | 0 after `ldrh`, else 4 |
| other masks, single-bit tests, alignment masks | 14.7 % / 50.2 % | 4–9 | 4; `tbz` for a bit test with a branch |

**Loads and stores of 8 and 32 bits, floats.** The same distribution as the 64-bit ones: 80–97 % are 4 bytes through a pointer or into a stack object, and the excess over 4.00 comes from globals (6 bytes against 8 native; 0.6–10 % of bytes) and fields beyond 1 KiB (5 bytes against 4; 1–6 %).

**`fmov #imm`**

| Value | Share (w64 / w32) | CBC | Native |
|---|---:|---|---|
| 0.0 | 26.8 % / 39.8 % | 10 / 6 | `movi d0, #0` = 4 |
| fits AArch64's 8-bit float immediate (1.0, 0.5, 2.0, …) | 20.8 % / 26.8 % | 10 / 6 | `fmov d0, #1.0` = 4 |
| any other constant | 52.3 % / 33.4 % | 10 / 6 | `adrp` + `ldr` + 8 or 4 in `.rodata` = 16 / 12 |

**`mul #imm`**: two thirds are element sizes (4 bytes, native `mov` + `mul` = 8), one third large constants (7.4 bytes average, native 12–20).

### 7.4 `LEA_FRAME`

265 864 instructions, 6 bytes each: opcode, register, **32-bit displacement**. The displacements:

| Displacement | Count | Share |
|---|---:|---:|
| 0 | 36 502 | 13.7 % |
| 1–15 | 38 996 | 14.7 % |
| 16–63 | 67 596 | 25.4 % |
| 64–127 | 43 706 | 16.4 % |
| 128–255 | 31 925 | 12.0 % |
| 256–511 | 23 679 | 8.9 % |
| 512–1023 | 11 156 | 4.2 % |
| 1024–2047 | 7 249 | 2.7 % |
| 2048–4095 | 3 177 | 1.2 % |
| 4096–16383 | 1 594 | 0.6 % |
| ≥ 16384 (max 66 040) | 284 | 0.1 % |

None is negative, 95.9 % are multiples of 8, 55.6 % multiples of 16. 70 % fit in 7 bits and 99.3 % in 12. The most common values are 0, 8, 32, 16, 24, 48, 64.

What each encoding would cost for exactly these instructions:

| Encoding | Bytes | MiB | Saving |
|---|---:|---:|---:|
| today, fixed 32 bits | 1 595 184 | 1.521 | |
| ULEB displacement | 876 940 | 0.836 | 0.685 |
| ULEB of displacement / 8, raw for the other 4 % | 842 182 | 0.803 | 0.718 |
| 4 bits + SLEB, as loads and stores encode theirs | 809 896 | 0.772 | **0.749** |

The last one needs no new concept in the engine: it is the existing memory-operand encoding. On top of it, frame-relative load and store opcodes would remove the `lea.frame` entirely at the 59 751 sites where it feeds one access (0.17 MiB).

### 7.5 What the register moves are for, and what does nothing

616 160 register moves, 1.175 MiB, 6.4 % of the instruction bytes:

| What the move does | Count | MiB | Share |
|---|---:|---:|---:|
| argument set-up before a call (the same moves native has) | 293 482 | 0.560 | 47.6 % |
| other copy | 129 051 | 0.246 | 20.9 % |
| **the register moved onto itself** | **95 308** | **0.182** | **15.5 %** |
| parameter moved out of its argument register at entry | 58 314 | 0.111 | 9.5 % |
| call result moved out of IR1 | 27 935 | 0.053 | 4.5 % |
| result placed in IR1 before `ret` | 12 070 | 0.023 | 2.0 % |

Moves of immediates: 396 297, 1.130 MiB; 121 532 are zero (2 bytes each), 77 073 are 1, 63 327 are −7…7 apart from 0 and 1, 68 082 fit a single SLEB byte, 66 283 are larger (4.6 bytes on average).

**Instructions that do nothing**, measured on the dump:

| | Count | Bytes each | MiB |
|---|---:|---:|---:|
| `mov rX, rX` | 95 308 | 2 | 0.182 |
| `fmov fX, fX` | 5 602 | 2 | 0.011 |
| `and 0xff` (or 0xffff) on a register that a byte (or halfword) load just zero-extended | 24 362 | 4 | 0.093 |
| | | | **0.286** |

Neither is the engine's or the format's: both are the compiler's.

* The self-moves are selected by `CBCISelDAGToDAG.cpp` as `MOV64rr` (copy and extension nodes, line 809 onwards), not as `COPY`. The register coalescer then puts both operands in one register, and LLVM deletes identity copies only for `COPY` (`VirtRegRewriter`, `ExpandPostRAPseudos`), never for a target move. A post-register-allocation deletion of `MOV64rr`/`FMOV64rr` with equal operands removes all of them; `__cbc_check_host` and the example of 6.4 show them.
* The masks come from i8 values that live across basic blocks: a `load i8` is selected as an unsigned byte load that zero-extends, but in the next block the value is a `CopyFromReg` whose upper bits SelectionDAG does not know, so each `zext` of it gets an `and 0xff`. 23 137 of the 24 362 are in the same block as the load, so the failing case is a use after a branch, as in a chain of comparisons of loaded bytes (`__cbc_check_host`: the first `cmp` has no mask, the next five have one). Declaring the zero-extension of the loads to the DAG (`computeKnownBitsForTargetNode`, or loading as `ZEXTLOAD`) removes them.

### 7.6 Global addresses

71 983 instructions address the data image through the image-base register (a load, a store or an `add`): 0.412 MiB, 71 884 of them 6 bytes (offset beyond 128 KiB; 8 are 5 bytes and 91 are 4), against 8 bytes (`adrp` + one) natively. 24 312 of the 52 444 globals are addressed. Giving the globals that are used most the lowest offsets, so that more offsets need 5 or 4 bytes, saves 0.049 MiB when sorted by uses per byte and 0.029 sorted by uses (alignment ignored): not worth the layout constraints. `LEA_IMAGE`, which loads the image base once per function that uses a global, is 33 635 × 3 bytes = 0.096 MiB; a reserved register would remove it.

### 7.7 Callee operands

379 365 operands (`call.c` and `ld.fnptr`) name 41 393 distinct callees; the most frequent are `operator delete` (30 880), `operator new` (13 884) and one `RefPtr<FrameNode>` destructor (6 951). The operand is 3 bytes today (a ULEB of the offset of the name in the pool). If callees were numbered by use count and the operand were the ULEB of that number (image format change: calls by index, docs 40 phase B and 41), 163 330 operands would need 1 byte, 174 602 two and 41 433 three: 0.607 MiB instead of 1.085, **0.478 MiB less**, on top of dropping the name lookup table and the name text (section 13). The 128 most used callees account for 43 % of the operands, the 16 384 most used for 89 %.

### 7.8 Short forms

The encodings of memory operations, immediates and branches have a fixed minimum size that the typical operand does not need. The memory operand is opcode, two registers, a kind nibble with the low 4 bits of the displacement and a SLEB of the rest: 4 bytes even for displacement 0. Counting instructions whose operand would fit a shorter form (a 3-byte form with a 4-bit field; every one saves one byte):

| Form | Instructions | Saving, MiB |
|---|---:|---:|
| load/store with a displacement that is a multiple of the access size and at most 15 times it | 1 035 691 of 1 320 907 (78 %) | **0.988** |
| the same with the plain range −16…15 (no scaling) | 707 072 | 0.674 |
| arithmetic, mask and shift immediates in −16…15 | 216 581 of 585 700 | 0.207 |
| `mov` of an immediate in −16…15 other than 0 | 160 640 | 0.153 |
| branch with a displacement that fits a signed byte (`jmp` 3 → 2, compare-and-branch 4 → 3, float 5 → 4) | 512 275 of 663 692 (77 %) | **0.489** |

Each form is a new opcode in the engine's decoder; none changes what an instruction does. Branch displacements are s16 today and widened when far (`CBCAsmPrinter.cpp`), so a short form would be a narrowing pass of the same kind. The memory and branch forms together are worth 1.5 MiB, more than any other single item left.

### 7.9 Other patterns

| Pattern | Sites | Saving, MiB | Needs |
|---|---:|---:|---|
| bit test and branch: `and` with a single bit followed by a branch on the result against zero, as `tbnz` | 50 502 | 0.194 | one opcode |
| load/store pairs: a 5-byte form for two adjacent accesses of 8 bytes | 18 783 loads, 42 379 stores | 0.175 | one opcode each |
| frame-relative load and store, where `lea.frame` feeds one access | 59 751 | 0.171 | two opcodes |
| tail call: `call.c` followed by `ret` as one instruction | 47 768 | 0.091 | one opcode |
| branch comparing with a constant that is set up just before (`mov` + `bcc`) | 81 020 | 0.142 | one opcode, upper bound |

## 8. Data, symbol by symbol

The CBC data image has a symbol list (`-mllvm -cbc-print-globals=<file>`); the native side is the symbol table of the unstripped library (`llvm-nm -S`; a one-off script compared them). Bytes in the file:

| Kind | CBC symbols | CBC bytes | Native symbols (distinct addresses) | Native bytes | Difference |
|---|---:|---:|---:|---:|---:|
| Vtables, VTTs, construction vtables | 9 570 | 1 579 856 | 8 063 | 1 454 016 | **+125 840** |
| Named constants (CBC without ICU data, native with it: 589 840 in both) | 6 167 | 1 147 197 | 3 744 | 1 671 835 | see below |
| String literals and other unnamed or local read-only data | 28 383 | 979 061 | 8 245 local names + 786 065 bytes unnamed | 243 240 + 786 065 | see below |
| Typeinfo | 705 | 18 624 | 702 | 18 568 | +56 |
| Typeinfo names | 705 | 26 192 | 702 | 26 469 | −277 |
| `__func__`, `__PRETTY_FUNCTION__`, `__const.*` | 193 | 8 802 | 59 | 3 255 | +5 547 |
| Mutable variables | 4 914 | 46 257 | 4 774 | 42 764 | +3 493 |

The native side cannot split its unnamed read-only data, so the two constant rows are compared together with the ICU data (`icudt72_dat`, 589 840 bytes, outside the image in CBC but in the file): CBC 2 716 098 bytes, native 2 701 140, **+14 958**. The data of CBC is 4.198 MiB against 4.094: **+0.104 MiB**, made of

| Cause | MiB |
|---|---:|
| vtables: 1 507 more of them than native has, identical in contents but pointing at methods that native's `--icf=all` folded into one address first (CBC folds the code of methods but keeps one address and one stub for each) | +0.120 |
| `cbc.lpad.clauses` (54 592 bytes, CBC only: the catch clauses of landing pads) | +0.052 |
| `.ref.tmp` temporaries (15 126 against 1 412 bytes), `__func__` strings, mutable variables | +0.020 |
| everything else, in total | −0.088 |

Pairing named symbols one to one: 15 255 names exist on both sides, 15 217 of them with exactly the same size, 2 475 447 bytes against 2 461 685. So data is the same data. Identical `unnamed_addr` constants are folded in `CBCLowerGlobals` (vtables that are identical in contents and in every relocation target were 418 325 bytes before; LLVM's `ConstantMerge` skips globals that carry `!guid` or `!type` metadata, which at that point is almost every one). The initialised globals of the data image by kind: vtables 0.99, VTTs 0.09, typeinfo and type names 0.04, string and constant literals 0.96, other constants 1.90, mutable 0.04 MiB.

Small items: 28 377 string literals of 979 061 bytes have 37 bytes of exact duplicates but 20 686 bytes (0.020 MiB) of common suffixes that `lld -O2` merges in an ELF; 2 704 bytes are all-zero in globals of 64 bytes and more (pointer-only contents, now filled by the chain).

## 9. Pointer fixups

Natively `.rela.dyn` + `.rela.plt` is 0.464 MiB (APS2-packed). CBC's data image has 184 739 pointers: 157 012 to 59 620 distinct functions (vtable slots, handler tables, `std::function` tables) and 27 727 into the image itself. They used to be filled by generated code, `__cbc_image_init*` (`ld.fnptr` + store, 9 bytes each, and start-up work in the interpreter: 71 000 name resolutions and 157 000 interpreted stores), 1.39 MiB in the installed library and 1.48 MiB with the table of image offsets. Doc 44 has the measurements, the same fixups encoded as ELF REL, RELA, APS2, RELR, CREL, PE/COFF and both Mach-O formats, and the design: **each pointer sits in its own 8-byte slot, and the slot holds `kind | target << 1 | wordsToNext << 33`** (a function's target is its export index, the position among the methods that get a stub), so the loader (`__cbc_apply_chain`, 92 bytes of CBC code) walks the chain once with no per-pointer code. Pointers that cannot be chained (slot not 8-byte aligned, function only declared, image offset outside 32 bits, function pointers when the module has no wrap) keep the old paths: keels is left with one `__cbc_image_init` of 1 400 bytes.

| | Library | Methods |
|---|---:|---:|
| before the chain | 27.812 MiB | 99 791 |
| with the chain | **26.616 MiB** | 99 659 |

The change is 1.196 MiB. The fixup cost is now 0.001 MiB against native's 0.464; the premium over ELF of 1.016 MiB has become 0.463 MiB in CBC's favour. It also made start-up faster (section 12). What stays on the old paths (the tail of 1 400 bytes) is small enough to leave. Not done, and not size relevant: mapping the data image copy-on-write from the file instead of copying it at load (a matter of dirty memory, doc 44 §8).

## 10. Inlining and other link-time settings

### 10.1 What the cost model is

CBC has none of its own. `CBCTargetTransformInfo` overrides the loop unroller and forbids inlining across the bytecode/native boundary, and nothing else, so the link's O2 inliner runs with LLVM's generic numbers: 5 per IR instruction, a call penalty of 25, and a threshold taken from the callee's attributes. In keels the attributes come from the engine's own flags:

| Callee attribute | Functions | Threshold |
|---|---:|---:|
| `minsize` (`-Oz`) | 43 344 | 5 |
| `optsize` (`-Os`) | 54 880 | 50 |
| neither | 1 420 | 225 |

Three things these numbers do not know about CBC:

* a method that disappears saves about **40 bytes of metadata**, not only its code;
* a call is 5 bytes, but has no prologue or epilogue on either side;
* every stack object that inlining brings into the caller is addressed with a 6-byte `lea.frame`, where AArch64 folds the address into the load or store.

The first argues for more inlining, the other two for less. Which wins is empirical (10.3).

### 10.2 How the result differs from native

| | Native | CBC today |
|---|---:|---:|
| direct call instructions | 424 305 | 370 850 |
| indirect call instructions | 76 020 | 99 278 |
| function addresses / methods | 90 376 | 99 659 |
| bodies on this side only | 21 116 (3.51 MiB) | 2 122 (0.32 MiB) |

The CBC link sees the whole program at once and, after `--cbc-internalize`, knows every caller of almost every function, so it inlines considerably more than native ThinLTO does: it has 13 % fewer direct calls, and many functions that are separate bodies natively exist only inlined (some of the 21 116 are dead or named differently, doc 47). Native goes the other way once more after inlining: its machine outliner extracted 8 935 repeated fragments (0.17 MiB). CBC has no outliner (13.3).

### 10.3 Experiments

One relink of the whole of keels per row, on top of today's defaults.

| Setting (`-Wl,-mllvm=…`) | Methods | Library, MiB | Change | Change on the earlier base (27.821, before the chain) |
|---|---:|---:|---:|---:|
| default | 99 659 | 26.616 | | |
| `-inline-threshold=0` (also replaces the 5 and the 50) | 100 639 | 26.250 | −0.366 | −0.366 |
| `-inline-instr-cost=8` (every callee looks 60 % larger) | 100 152 | 26.448 | −0.169 | −0.169 |
| `-inline-threshold=0` and `-inline-instr-cost=8` | 100 799 | **26.226** | **−0.391** | −0.391 |
| `-inline-call-penalty=10` | 99 602 | 26.871 | +0.255 | +0.255 |
| `-inline-call-penalty=40` | 98 191 | 26.831 | +0.215 | +0.214 |
| `-cbc-opt-level=3` | 99 066 | 26.340 | −0.277 | |
| `-cbc-merge-functions` | 76 184 | **25.635** | **−0.981** | |
| `-inline-threshold=0 -inline-instr-cost=8 -cbc-opt-level=3 -cbc-merge-functions` | 76 980 | **24.955** | **−1.661** | |
| `--icf=safe` instead of `--icf=all` | 99 659 | 26.616 | 0.000 | |
| `--icf=none` | 99 659 | 27.794 | +1.177 | |

(`-inline-threshold` below zero is not available: the inliner asserts `Threshold >= 0`. `-cbc-opt-level` and `-cbc-merge-functions` are options of this tree and off by default; MergeFunctions changes function address identity.)

Conclusions:

* **Less inlining is smaller.** At threshold 0 the link keeps 980 more methods (about 0.04 MiB of metadata) and drops about 0.4 MiB of instructions. Every row repeats the measurement of the earlier base to within 0.002 MiB (−0.366, −0.169, −0.391, +0.255, +0.215), so the effect does not depend on what else is in the image.
* The call penalty is already at its optimum. It acts twice, as the benefit of removing the call site and as the cost of calls inside the callee, and moving it in either direction loses 0.2 MiB.
* `-cbc-opt-level=3` gives −0.277, and all four options together −1.661 (24.955 MiB): the effects add up exactly (0.391 + 0.277 + 0.981 = 1.649).
* **MergeFunctions is almost entirely metadata.** It removes 23 475 methods and 0.981 MiB, 42 bytes each, which is the per-method overhead of section 4 and not their code (identical-code folding had already removed the byte-identical ones; with merging it folds 4 197 methods instead of 26 343). So after the format changes of section 13 (steps 2 to 4, where a method costs 8 to 12 bytes) it is worth about 0.2 to 0.3 MiB, not 1 MiB; and it changes function address identity.
* **Identical-code folding is worth 1.177 MiB** (`--icf=none`: 27.794; 26 343 methods and 1 234 480 bytes of code folded). `--icf=safe` produces a byte-identical library to `--icf=all` on keels.
* The cheap action is to make threshold 0 and instruction cost 8 the defaults of the CBC link when the inputs are built for size. A real cost model in `CBCTTIImpl` would price the `alloca`s of the callee (6-byte `lea.frame`) and add the 40 bytes for a callee that dies; what that is worth on top has not been measured.
* On the phone the library with all four options starts, runs the button handler ("Hello Keels"), does not crash, and is not slower in these measurements: start-up 643–647 ms against 648–673 for today's library, user CPU 1.64–1.77 s against 1.71–1.80, resident 224.1–224.6 MB against 228.2–229.5. That is one screen and no steady-state load; throughput of the combination has not been measured.

On the base of internalization alone (29.543 MiB, before the size options; the earlier measurement) the same options gave: `-cbc-opt-level=1` +0.16, `-inline-threshold=0` −0.36 (unroll thresholds 0 on top: no further effect), `-cbc-opt-level=3` −0.27, `-cbc-merge-functions` **−1.08** (76 345 methods instead of 99 825). The last two need backend fixes that are part of this tree (stack-passed `float` HFAs, unnamed functions), and a fix for branches to empty basic blocks, which internalization produces (switch defaults become `unreachable`). With `--cbc-internalize`, O3 and MergeFunctions all on (and `-fvisibility=hidden`), `cbc-stdlib-tests/run.sh` passes completely on x86_64.

## 11. Small functions as native code

The argument for it is right: a method costs 40 bytes before its first instruction, and small methods are most methods.

| Method code size | Methods | Share | Their code, MiB | Of them leaves that touch no globals and call nothing |
|---|---:|---:|---:|---:|
| ≤ 16 bytes | 25 640 | 25.7 % | 0.22 | 8 665 |
| ≤ 32 bytes | 39 051 | 39.2 % | 0.52 | 9 349 |
| ≤ 64 bytes | 58 337 | 58.5 % | 1.37 | 10 432 |
| ≤ 128 bytes | 73 005 | 73.3 % | 2.64 | 11 559 |

Leaves that touch no globals are the best case for moving: no calls back into bytecode, no shared data, no clones. Two links with those functions as `[native-hint]`:

| Selection | Methods moved | Native table entries | Library, MiB | Change |
|---|---:|---:|---:|---:|
| none | | 345 | 26.616 | |
| leaves ≤ 16 bytes | 7 950 | 8 332 | 28.163 | **+1.547** |
| leaves ≤ 32 bytes | 9 012 | 9 354 | 28.268 | **+1.652** |

**With the boundary as it is implemented today it makes the library larger, by more than it did on the earlier base (+0.85 and +0.93 MiB there).** Where the 1.547 MiB of the first row goes (section sizes and per-method bytes of the two links):

| | MiB |
|---|---:|
| Method definitions, type definitions, names, code headers that disappear (7 950 methods; their code is 30 KB after identical-code folding) | −0.23 |
| Entry stubs that disappear (7 000 fewer) | −0.06 |
| *What moving them saves* | *−0.29* |
| AArch64 code of the moved functions | +0.07 |
| Native table in the image: the full mangled name and a slot of every function | +0.67 |
| One 24-byte `RELA` record per slot (and the slots in `.data.rel.ro`, 0.064) | +0.26 |
| `.eh_frame` for functions that cannot throw and call nothing | +0.17 |
| **Callee operands of the other 70 504 methods grew from 3 to 4 bytes**: the full names of the native table are in front of the callee names in the pool and push their offsets past 2 MiB | +0.37 |
| **Pointers to the moved functions leave the chain**: a function pointer to a function that is only declared (native) stays on the old path, 57 `__cbc_image_init.N` methods of 359 KB come back | +0.34 |
| *What the boundary costs* | *+1.84* |

Two of those rows are defects of the experiment and not of the idea, and both are fixable in the compiler: callee names go first in the pool and the native names after them (the width stays 3 bytes), and a function pointer to a native-hint function is chained like any other, as an index into the native table. The other rows were already known: 1.1 of the 1.5 MiB are names, unpacked relocations and unwind tables, none of which is needed. The names are for binding a table that is built and consumed by the same link; the relocations would be a few KiB as RELR; leaf functions need no unwind entries. With all five fixed only the 0.07 of AArch64 code remains against the 0.29 saved, and the same selection would **save about 0.22 MiB** (0.8 % of the file).

That is the ceiling for this class of functions, and it is modest: 8 000 functions is 8 % of the methods. The same 40 bytes per method are recovered for *all* 99 659 methods by the format changes of section 13 (steps 2 to 4, 3.3 MiB), after which a small method has little left to gain from being native. Recommendation: do not pursue this for size before the format work. Doc 46 has the C-only selection, where names are short, at −0.35 MiB.

## 12. Run time: start-up, CPU, memory

CJMP demo app on an arm64 phone (Android 12), cold start after `force-stop`, five runs of each library alternating; `am start -W` `TotalTime`, user CPU time of the process eight seconds after the start (`/proc/<pid>/stat`, three runs) and resident memory (`dumpsys meminfo`, RSS) six seconds after.

| Library | Start-up, ms | User CPU, s | RSS, MB |
|---|---:|---:|---:|
| Original (shipped) | 294–302 | | 187.4–188.1 |
| Native (clang 24) | 298–325 | 0.42–0.44 | 186.9–188.3 |
| CBC installed | 766–785 | 2.02–2.05 | 240.8–242.7 |
| CBC before the pointer-fixup chain | 726–754 | | 233.5–234.7 |
| **CBC today** | **650–668** | **1.71–1.80** | **228.4–229.4** |

The chain made CBC start about 90 ms (12 %) faster and the size options of section 2 about 30 ms. CBC still starts 2.2 times later than native, uses 4.1 times the CPU time in the first eight seconds and 41 MB more resident memory (candidates, none of them measured: the data image is copied to `.bss` at load (doc 44 §8), and `BindBuffer` creates a function handle for each of the 66 020 exports and writes it to `__cbc_exported_handles`, 0.5 MiB of `.bss`, whether or not the function is ever called through its pointer: doc 43 §5, lazy handles). CPU time by thread eight seconds after the start (one run each; ticks of 10 ms, user time; the busiest threads):

| Thread | Native | CBC today |
|---|---:|---:|
| main (`e.cjmp_sdk_test`) | 16 | 42 |
| `anr` | 12 | 59 |
| `ace.bg.4` | 1 | 29 |
| `ace.bg.2` | | 18 |
| `RSRenderThread` | 2 | 11 |

So the extra CPU time is not one start-up loop on the main thread: 0.26 s is on the main thread and about 1 s on the engine's worker threads, which is what interpreted code running the engine's own initialisation and first frame looks like. The app is not debuggable on this phone, so no profile of the interpreter was possible (`simpleperf` needs a profileable app); where the other 360 ms go is not known. The screen is pixel-identical to the unmodified app before and after the tap in every measured configuration.

## 13. The way to parity and beyond

Each step with what it needs and how it is known: "measured" is a relink of keels; "computed" is an exact count over the dumped image of what a specified encoding would take; "estimated" assumes a layout that has not been designed in detail; "upper bound" ignores constraints that are not modelled. Savings of steps that touch the same instructions overlap; overlaps are removed in the last column where known.

### 13.1 Compiler only: no engine change

| Step | Basis | Saving, MiB | Library after |
|---|---|---:|---:|
| Today | measured | | **26.62** |
| Delete moves of a register onto itself (7.5) | computed | 0.193 | 26.42 |
| Tell the DAG that byte and halfword loads zero-extend, so no mask follows them (7.5) | computed | 0.093 | 26.33 |
| `-inline-threshold=0 -inline-instr-cost=8` (10.3): fewer inlined bodies, may cost speed (not measured) | measured | 0.391 | 25.94 |
| `-cbc-opt-level=3` (10.3) | measured | 0.277 | 25.66 |
| `-cbc-merge-functions` (10.3): changes function address identity; almost all of it is per-method metadata | measured | 0.981 | 24.68 |
| string literal suffix sharing (8) | computed | 0.020 | 24.66 |

Without any engine change the library reaches **24.7 MiB, 8 % over Native** (26.3 without the inliner, O3 and merge options). The last three rows were measured together as 24.955 against 26.616 (the effects add up), and the phone demo runs with them (section 10.3).

### 13.2 With engine and format changes

| Step | Needs | Basis | Saving | Library after, MiB |
|---|---|---|---:|---:|
| After 13.1 (the first two rows) | | | | 26.33 |
| 1. `lea.frame` with a variable-length displacement (7.4) | engine: one decoder | computed | 0.75 | 25.58 |
| 2. Calls between methods of one image by index; names only for exported methods; no name lookup table (docs 40 phase B, 41) | engine, format | estimated: lookup table and name text go, ≈ 0.07 stays for exports | 1.05 | 24.53 |
| 2b. Number the callees by use count (7.7) | with 2 | computed | 0.48 | 24.05 |
| 3. Method definitions of 4 bytes: code offset, with flags and names in side tables (doc 41) | engine, format | estimated | 1.33 | 22.72 |
| 4. Code object headers with defaults left out, ≈ 3 bytes (doc 41) | engine, format | estimated | 0.42 | **22.30** |
| 5. Short forms of memory operations, branches and immediates (7.8) | engine: new opcodes | computed | 1.84 | 20.46 |
| 6. Bit-test branch, load/store pairs, frame-relative accesses, tail call, compare-with-constant branch (7.9) | engine: new opcodes | computed counts × assumed encodings | 0.77 | 19.69 |
| minus the overlaps of 5 and 6 (pairs and frame-relative accesses are also short forms) | | | −0.3 | 19.99 |
| 7. Entry stubs generated at load instead of stored (below), or omitted for pointers that cannot reach native code (doc 43 T2, 0.25) | engine, linker | computed | 0.50 | **19.49** |
| Native | | measured | | **22.77** |

**Parity is reached after step 4**, which only changes the container (steps 2 to 4 are one new version of the image format and are worth 3.3 MiB); steps 5 to 7 then put CBC about 3 MiB (14 %) under native. Without steps 2 to 4 parity is out of reach whatever is done to the instructions: 4.28 MiB of the gap are metadata.

Notes on the steps.

* **2 and 2b** replace the 18-byte definition, the 6-byte lookup entry and the 6-byte name of a method by a 4-byte record and a number in the call. Doc 41 designs the records and counts 4.98 → 1.19 MiB on the installed image; the 2.8 MiB here is the same design on today's 99 659 methods and 73 316 code objects.
* **5** is not in the earlier plan. The 78 % of memory operations with a small scaled displacement are the field accesses that make most of the bytecode, and the 77 % of branches that jump less than 128 bytes are its control flow; each is one byte shorter with a new opcode and no change of meaning.
* **7, stubs generated at load.** The 66 020 entry stubs are identical but for the branch offset (`adr x9, .` and `b __cbc_universal_c2i`, doc 43 §1), so the file can carry a zero-filled section instead of 0.504 MiB and the engine fills it when it binds the exports: `BindBuffer` already walks all 66 020 of them to create the handles. It needs the stub section to be `NOBITS`, executable, filled through a write-then-execute remap (anonymous memory, as a JIT does), and costs 0.50 MiB of resident memory that the file-backed stubs only cost where they are touched. Not designed in detail; it needs no escape analysis, unlike T2, which has to prove that no native code can obtain the pointer to a vtable entry.
* **Not size, but the other half of the comparison.** Lazy function handles (doc 43 §5: create the handle when `__cbc_universal_c2i` first reaches a slot) would remove the 66 020 handle creations from start-up and most of the resident memory of the exports; with the generated stub table above this is one engine change. The 2.2 times slower start-up and 4.1 times the CPU time of section 12 are not addressed by any size step.
* A reserved register for the image base would remove `LEA_IMAGE` (0.096 MiB, 7.6) and one register from the allocator; it is an engine and ABI change for 0.1 MiB, listed for completeness.
* The size options of section 2 are already in. The **inliner settings, O3 and MergeFunctions** (13.1, 1.65 MiB together, measured as a set: 24.955 against 26.616) are not in the table of 13.2 because they overlap with it: MergeFunctions saves 42 bytes per merged method, and the format steps 2 to 4 shrink that to 8 to 12 bytes, so on top of them it is worth 0.2 to 0.3 MiB and the three together about 1 MiB.

### 13.3 Machine outlining: an upper bound

Native's outliner extracted 8 935 fragments for 0.17 MiB (1 % of its code) at `-Oz`; CBC has none, and its short instructions with a small register alphabet repeat more often. `outline_estimate.cpp` (`insts_review.py outline` writes its input) takes every sequence of 2 to 32 consecutive instructions without branches that occurs at least twice in the dump (exact instruction text, so the same registers), skips the 26 293 methods that are byte-identical to another (identical-code folding removes them anyway), and picks non-overlapping sequences greedily by gain: `(copies − 1) × bytes − call × copies − end − overhead`.

| Model | Overhead per outlined method | Outlined methods | Saving, MiB |
|---|---|---:|---:|
| `call.c` (5 bytes) and `ret` (2), calls allowed inside | 40 bytes (today) | 26 523 | 2.76 |
| the same | 8 bytes (image format of doc 41) | 70 120 | 3.38 |
| a fragment call (4 bytes) and an end marker (1), no calls inside | 40 bytes | 22 553 | 2.59 |
| the same | 8 bytes | 66 306 | 3.17 |

By length of the outlined sequence, 2 to 4 / 5 to 8 / 9 to 32 instructions: the first row 1.20 / 0.91 / 0.65 MiB, the third row 1.49 / 0.73 / 0.37, the second row 1.36 / 1.06 / 0.96, the fourth 1.71 / 0.89 / 0.57. So 1.1 to 1.6 MiB come from sequences of five or more instructions even at 40 bytes of overhead, which are the ones worth the trouble. **This is an upper bound, not an estimate**: it ignores which registers are live across the inserted call (a `call.c` clobbers the volatile ones), the calls inside fragments (each has its own safepoint map), and the run-time cost of an extra call and return for sequences of two instructions. A fragment call that executes in the caller's frame and registers (the second model) removes the liveness problem and the maps. That native gets 1 % where this arithmetic gives 15 % says that most of it will not survive; it is listed because it is the only compiler-side item of a size comparable to the format changes, and the one that needs measuring first.

## 14. Verification

| What | Result |
|---|---|
| `cbc-stdlib-tests/run.sh` (x86_64: C, C++ and gcc c-torture at four optimization levels), CBC today | 6 602 of 6 602 (torture 6 532 of 6 532), including `image-fixups.c` |
| `llvm-lit` over `llvm/test/CodeGen/CBC` and `lld/test/ELF` | 1 502 passed, 0 failed (582 unsupported on the host) |
| `native/run.sh`, `native/flags.sh` (native inputs, version scripts, hidden symbols), including `hidden-called-from-native` | 78 and 30 pass; with the native-reference rule removed `hidden-called-from-native` fails with a missing symbol |
| `run.sh` with `-fvisibility=hidden` and with default flags, no linker option (internalization as the default) | 6 601 of 6 601 in both |
| `run.sh` with `-verify-machineinstrs` and no zero-fill of result registers | 6 601 of 6 601 |
| `run.sh` with `--cbc-internalize`, `-cbc-opt-level=3` and `-cbc-merge-functions` together | passes completely |
| CJMP demo app on the phone with keels linked with internalization; with `-cbc-opt-level=3`; with `-cbc-merge-functions`; with the size options (27.82 MiB); with the inliner settings of 10.3 (27.43 MiB at the time); with every default of today (26.62 MiB) | starts, the button handler runs ("Hello Keels" logged), no crash, 0 differing pixels before and after the tap against the unmodified app |
| keels relinked with no internalization option | 29.535 MiB, 99 816 methods at the time (nine more than with the experimental option: hidden functions that native code references) |
| the size options as defaults (name-operand width, no zero-fill of result registers, zero-register move, constant folding; `no-load-mask` was removed because it had no effect) | keels 27.812 MiB (29 162 912 B), 99 791 methods; lit 1 501 passed; `run.sh` 6 601 of 6 601; `native/run.sh` 78, `flags.sh` 30; phone demo 0 differing pixels |
| pointer-fixup chain (doc 44 §9) | keels 26.616 MiB (27 909 248 B), 99 659 methods; lit 1 502; `run.sh` 6 602 of 6 602 (new `image-fixups.c`); `native/run.sh` 78, `flags.sh` 30; phone demo 0 differing pixels, no crash; `am start -W` 669 and 653 ms against 754 and 749 before |
| `run.sh` with `-cbc-init-group-targets` (doc 44) and the best inliner settings added | 6 601 of 6 601 |

The demo is one screen with one button, so this shows that loading, static initialization, layout, rendering and an event handler work. It is not coverage of the UI toolkit. Of the rows of section 10.3 the one with all four options (24.955 MiB) was run on the phone (starts, handler runs, no crash, start-up and CPU as in section 10.3); the others were measured for size only.

## 15. What is not known

* How the libraries behave beyond the demo app. Nothing larger has been tried on a device.
* The throughput cost of anything here: only start-up time and CPU of the first eight seconds were measured (section 12), not steady-state speed, and not the effect of the inliner settings, MergeFunctions or the new defaults on it.
* Where the 360 ms of extra start-up and the 41 MB of extra resident memory go.
* Whether the aarch64 flavor passes `cbc-stdlib-tests/run-android.sh` with the new defaults (arm64 stub stride, 8 bytes without BTI; only the phone demo covers it).
* How much of the machine-outlining upper bound (13.3) survives register liveness; how many of the 59 405 data-only entry stubs could be omitted (T2); what stub generation at load costs in start-up.
* Which change of clang 21 → 24 makes the same source 4.4 % bigger (0.54 MiB in application-named functions, 0.12 in libc++-named; section 2). It is a reference problem, not a CBC one: it moves the parity target, not the gap.
* Why ffmpeg, FreeType and libjpeg-turbo are 20–50 % larger in CBC (section 5): not analysed per function.

## Appendix A — reproducing

Paths are those of the measurement machine. `KEELS_WORK` is a tree built by `build-keels-cbc.sh` (doc 38). The dumps come from options of this tree's linker on the link command of the CBC library (`cbc-stdlib-tests/cjmp-engine/link.sh`).

```bash
# relink without touching the installed library; append the variant's options
cd ~/dev/llvm-project-upstream/cbc-stdlib-tests/cjmp-engine
KEELS_WORK=<work> KEELS_LINKSET=<work>/linkset.json bash link.sh -L<work>/stublibs \
  -Wl,--version-script=$HOME/dev/CJMP-Engine/foundation/arkui/ace_engine/adapter/android/build/libkeels_android.map \
  -fcbc-mode-list=$PWD/variadic-exports.modelist -Wl,--gc-sections -Wl,--cbc-short-names -Wl,--icf=all \
  -Wl,-Map=<work>/cbc/keels.map \
  -Wl,-mllvm=-cbc-print-instructions=insts.tsv -Wl,-mllvm=-cbc-print-globals=globals.tsv -Wl,-mllvm=-cbc-save-module=module.ll
llvm-strip --strip-all <work>/cbc/libkeels_cbc.so        # the size to compare
```

| Option | Output |
|---|---|
| `-cbc-print-instructions=<f>` | every encoded instruction: size, opcode, operands, by method and basic block (sections 6.4, 7) |
| `-cbc-print-globals=<f>` | every global of the data image: offset, size, alignment, name; and `<f>.relocs`, every pointer fixup: kind, slot, target (sections 8, 9, doc 44) |
| `-cbc-print-opcode-stats=<f>` | opcode counts at code generation |
| `-cbc-save-module=<f>` | the merged module after the link's optimizer, as textual IR (about 1 GB for keels) |
| `-Map=<f>` | with `<f>.cbc`: instruction bytes per method (sections 5, 6) |

| Tool (`cbc-stdlib-tests/cjmp-engine/`) | What it produces |
|---|---|
| `size_review.py` | `image LIB`: image categories, exported methods; `sections`, `tokens`, `pairs`, `compress`, `visibility`, `icf` (`CBC_ENGINE=~/dev/cbc-engine python3 -I size_review.py image <lib>`) |
| `size_waterfall.py CBC.so CBC.map.cbc NATIVE.so` | the byte-exact table of section 3 |
| `insts_classify.py insts.tsv out.txt` | the usage patterns of 7.2 and 7.3 |
| `insts_review.py ops \| patterns \| callrank \| globals \| outline` | opcode table and `LEA_FRAME` (7.1, 7.4), moves and no-ops (7.5), global addresses (7.6), callee numbering (7.7), pairs, bit tests, compare-with-constant (7.9), token files for the outliner estimate |
| `outline_estimate.cpp` | the upper bound of 13.3 |
| `micro/m.c` | the 21 functions of 6.4: the same file at `-Oz` with this tree's clang for CBC (sizes from `-cbc-print-instructions`, or `-Map`) and for AArch64 Android (`llvm-objdump`); functions are `noinline` and have default visibility so that they survive the link |

Native reference (section 1): `RUNTIMES_ROOT=<prefix> LLVM_ROOT=<prefix> ./build_android_arm64.sh` in CJMP-Engine (doc 47 §9), then `llvm-objcopy --remove-section .gnu_debugdata`. The function pairing (section 6) and the component attribution (section 5) join `llvm-nm -S` of the unstripped native library, `llvm-symbolizer --obj=<native unstripped> --functions=none --no-inlines` over its text symbol addresses, and the methods of `<map>.cbc` by normalised name (rules in doc 47 §1); those joins and the data comparison of section 8 were done with one-off scripts that are not in the tree. Start-up and memory (section 12): install the apk, `adb shell am force-stop`, `adb shell am start -W -n <package>/<activity>`, `adb shell dumpsys meminfo <package>`, `/proc/<pid>/stat`.
