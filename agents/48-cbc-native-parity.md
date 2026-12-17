# 48 — CBC against native: the whole gap, and the way to parity

Status 2026-12-16. Library: `libkeels_android.so` (CJMP keels), stripped, raw file size, MiB = 1 048 576 bytes. **Native** is the same sources built by this tree's clang and libc++ (22.77 MiB). **CBC** is the same bitcode linked with `--cbc-internalize` (29.54 MiB). Doc 39 has the builds and the function-by-function pairing; this document explains the difference between the two files and what removes it.

Contents: 1 The gap, byte for byte · 2 What the CBC file format costs · 3 Every instruction that averages more than 4 bytes · 4 `LEA_FRAME` · 5 Data, symbol by symbol · 6 Five prototypes · 7 Inlining · 8 Small functions as native code · 9 Pointer fixups · 10 The way to parity · 11 Verification · 12 Reproducing.

---

## 1. The gap, byte for byte

Both files split into the same categories. The rows add up to the file sizes.

| Category | Native | CBC today | Gap | CBC + §6 prototypes | Gap |
|---|---:|---:|---:|---:|---:|
| Instructions of functions | 17.867 | 18.897 | **+1.030** | 17.799 | **−0.068** |
| Load-time pointer fixups | 0.464 | 1.480 | **+1.016** | 1.191 | **+0.727** |
| Data | 4.094 | 4.535 | +0.441 | 4.199 | +0.106 |
| Method definitions | 0 | 1.714 | **+1.714** | 1.713 | +1.713 |
| Code object headers | 0 | 0.636 | +0.636 | 0.635 | +0.635 |
| Method name lookup table | 0 | 0.571 | +0.571 | 0.571 | +0.571 |
| Method name text | 0 | 0.550 | +0.550 | 0.550 | +0.550 |
| Native-to-CBC entry stubs | 0 | 0.504 | +0.504 | 0.504 | +0.504 |
| Native glue code linked in | 0 | 0.142 | +0.142 | 0.142 | +0.142 |
| GC maps and stack maps | 0 | 0.141 | +0.141 | 0.141 | +0.141 |
| Unwinding and exception tables | 0.169 | 0.165 | −0.004 | 0.165 | −0.004 |
| Dynamic symbol tables | 0.172 | 0.175 | +0.003 | 0.175 | +0.003 |
| Headers, padding | 0.003 | 0.035 | +0.033 | 0.035 | +0.033 |
| **File** | **22.769** | **29.544** | **+6.775** | **27.821** | **+5.052** |

"Load-time pointer fixups" is `.rela.dyn` + `.rela.plt` natively, and `__cbc_image_init*` + the image relocation table in CBC. "Instructions" is `.text` + `.plt` natively, and instruction bytes outside `__cbc_image_init*` in CBC, both after identical-code folding.

In one paragraph: **the bytecode itself is not the problem.** Today it is 1.0 MiB larger than the AArch64 code, and four small compiler changes (§6) make it smaller than the AArch64 code. The data difference is one missing optimization (§5). What remains after that is the file format: 4.3 MiB of per-method metadata and stubs, and 0.73 MiB from encoding pointer fixups as code.

One caveat in native's favour and one against. Native `.text` contains 166 365 `bti`/`paciasp`/`autiasp` instructions, 0.63 MiB of branch protection that bytecode does not need. And native uses APS2 for its relocations; with RELR it would be 0.42 MiB smaller (doc 44 §3).

## 2. What the CBC file format costs

Everything in the 29.54 MiB file that exists because the code is in a CBC image and has no counterpart in an ELF library, plus the premium on the one job both do differently.

| Item | MiB | Per unit | What it is for | What ELF does instead |
|---|---:|---|---|---|
| Method definitions | 1.714 | 18 B × 99 825 methods | name offset, owner, signature, flags, code offset | nothing: a local function is an address |
| Code object headers | 0.636 | ≈ 9 B × 73 500 code objects | frame size, register masks, slot lists, lengths | prologue instructions (already counted as code) |
| Name lookup table | 0.571 | ≈ 6 B per method | `call.c` and `ld.fnptr` find their target by name | the static linker resolves calls |
| Name text | 0.550 | ≈ 5.8 B per method | the names being looked up (short tokens for local methods) | stripped |
| Entry stubs | 0.504 | 8 B × 66 010 | a native-callable address for every exported or address-taken method | the function's own address |
| Native glue | 0.142 | | loader, entry code, functions kept native | nothing |
| GC and stack maps | 0.141 | | the engine's stack walker | nothing |
| Headers, padding | 0.033 | | | |
| **Without any ELF counterpart** | **4.291** | | | |
| Pointer fixups, premium over ELF | 1.016 | 1.480 − 0.464 | same job as `.rela.dyn` | APS2 relocations |
| **Total format overhead** | **5.307** | **18.0 % of the file** | | |

Exception tables (0.165) and dynamic symbol tables (0.175) are not in this list: ELF has the same things at the same size (0.169, 0.172).

A method costs about **40 bytes before its first instruction** (definition 18, lookup 6, name 6, header 9), and 8 more if its address is taken. The median method has about 55 bytes of code.

## 3. Every instruction that averages more than 4 bytes

Every encoded instruction of the image was dumped (`-mllvm -cbc-print-instructions=<file>`) and each use of each such opcode classified by a per-function dataflow over registers and spill slots. `__cbc_image_init*` is excluded here (it is §9). Native sequences are what this tree's clang emits at `-Oz` for the same C, compiled both ways.

### 3.1 Summary

| Opcode | Count | MiB | Avg | Main reason it is over 4 | Native for the same | Fix | Saving, MiB |
|---|---:|---:|---:|---|---|---|---:|
| `call.c` | 370 843 | 2.476 | 7.00 | callee operand is a ULEB padded to 5 bytes | `bl`, 4 | pad to 3 (**prototyped**, no engine change) | **0.82 measured**, with `ld.fnptr` |
| `ld.raw.mem.64` | 584 381 | 2.275 | 4.08 | globals: 6 bytes (large offset from image base) | `adrp`+`ldr`, 8 | none needed, already smaller | — |
| `lea.frame` | 265 841 | 1.521 | 6.00 | displacement is a fixed 32-bit field | `add x, sp, #i`, 4, or 0 when folded into `ldr`/`str` | variable-length displacement (engine) | 0.75 computed |
| `st.raw.mem.64` | 329 700 | 1.280 | 4.07 | as loads | `adrp`+`str`, 8 | none needed | — |
| `add.w64 #imm` | 276 653 | 1.244 | 4.72 | addresses of globals are 6 bytes | `adrp`+`add`, 8 | none needed; order globals by use count for a little | small |
| `and.w64 #imm` | 95 527 | 0.410 | 4.50 | masks before a branch or after a load that already zero-extends; 8 bytes for `0xffffffff` | `tbz` 4 for mask+branch; 0 after `ldrb`; `mov w, w` 4 | drop the mask after byte loads (**prototyped**); bit-test branch (engine) | 0.09 + 0.18 |
| `ld.raw.mem.8` | 103 514 | 0.409 | 4.14 | globals, 6 bytes | `adrp`+`ldrb`, 8 | none needed | — |
| `ld.raw.mem.32` | 81 860 | 0.328 | 4.20 | globals, 6 bytes | `adrp`+`ldr`, 8 | none needed | — |
| `st.raw.mem.8` | 77 227 | 0.301 | 4.08 | globals, 6 bytes | `adrp`+`strb`, 8 | none needed | — |
| `st.raw.mem.32` | 71 029 | 0.276 | 4.07 | globals, 6 bytes | `adrp`+`str`, 8 | none needed | — |
| `ld.raw.mem.f32` | 31 864 | 0.123 | 4.05 | globals, fields beyond 1 KiB | same as integer loads | none needed | — |
| `and.w32 #imm` | 24 936 | 0.105 | 4.42 | masks wider than 8 bits | `and w, w, #mask`, 4; `tbz` for single bits | bit-test branch, as above | in the above |
| `st.raw.mem.f32` | 25 381 | 0.097 | 4.02 | as above | 4 or 8 | none needed | — |
| `fmov.w64 #imm` | 10 168 | 0.097 | 10.00 | raw 64-bit immediate, also for 0.0 | `movi d, #0` 4; `fmov d, #1.5` 4; else literal load 8 + 8 | short forms for 0 and imm8 | 0.04 |
| `add.w32 #imm` | 22 540 | 0.090 | 4.20 | large constants | `add w`, 4, or `mov`+`add`, 8 | none needed | — |
| `fmov.w32 #imm` | 14 161 | 0.081 | 6.00 | raw 32-bit immediate, also for 0.0f | `movi` / `fmov s, #imm`, 4 | short forms for 0 and imm8 | 0.02 |
| float compare-and-branch | 15 867 | 0.076 | 5.00 | — | `fcmp` + `b.cond`, 8 | none needed, already smaller | — |
| `ld.fnptr` | 8 390 | 0.045 | 5.57 | 5-byte name operand | `adrp`+`add`, 8 | pad to 3, as for calls | in the 0.82 |
| `ld.raw.mem.f64` | 9 108 | 0.035 | 4.07 | as loads | 4 or 8 | none needed | — |
| `st.raw.mem.f64` | 6 648 | 0.026 | 4.08 | as stores | 4 or 8 | none needed | — |
| `mul.w64 #imm` | 5 007 | 0.023 | 4.72 | hash multipliers, 12 bytes | `mov`+3×`movk`+`mul`, 20 | none needed, already smaller | — |
| `mul.w32 #imm` | 1 772 | 0.008 | 4.56 | large constants | `mov`(+`movk`)+`mul`, 8–12 | none needed | — |

So there are four kinds: **operands that are padded or fixed-width** (`call.c`, `ld.fnptr`, `lea.frame`, `fmov`), **work that native gets for free** (masks), **opcodes that are over 4 and still smaller than native** (everything that touches a global, float branches, big multiplies), and **opcodes at 4.0x** that are at parity (loads and stores through pointers).

### 3.2 Usage patterns, per opcode

Shares are of the opcode's bytes; patterns under 2 % are left out.

**`call.c`**

| Pattern | Share | CBC | Native |
|---|---:|---|---|
| ordinary call, arguments in registers | 82.0 % | `call.c f` = 7 | `bl f` = 4 |
| call in tail position | 12.8 % | `call.c f` + `ret` = 9 | `b f` = 4 |
| call of `memcpy`, `memset`, `strlen`, … | 4.0 % | 7 | `bl` = 4, or inline code |
| call of a CBC runtime helper | 1.1 % | 7 | no call, or `bl` |

With the 3-byte operand a call is 5 bytes. A tail-call opcode would save the `ret` at 47 404 sites (0.09 MiB). Argument set-up moves before calls are another 0.50 MiB, the same `mov`s native has.

**`lea.frame`** (address of a stack object)

| Pattern | Share | CBC | Native |
|---|---:|---|---|
| passed to a call, and used again | 32.2 % | 6, then loads/stores of 4 | `add x0, sp, #i` = 4, then `ldr [sp, #i]` = 4 |
| passed to a call only | 27.2 % | 6 | `add x0, sp, #i` = 4 |
| base of one load or store | 22.5 % | 6 + 4 = 10 | `ldr x0, [sp, #i]` = 4 |
| base of several loads or stores | 8.4 % | 6 + 4n | 4n |
| other | 7.7 % | 6 | 4 |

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

Native merges neighbours into `ldp`; 19 108 pairs of CBC loads could be one instruction.

**`st.raw.mem.64`**

| Pattern | Share | CBC | Native |
|---|---:|---|---|
| stack object, base from `lea.frame` | 48.0 % | 4 (+ the `lea.frame`) | `str x, [sp, #i]` = 4 |
| field of a pointer parameter | 20.5 % | 4 | 4 |
| field of a call result (constructors after `new`) | 14.5 % | 4 | 4 |
| computed pointer | 3.5 % | 4 | 4 |
| field of an object reached through a loaded pointer | 3.2 % | 4 | 4 |
| global variable | 2.7 % | 6 | `adrp` + `str` = 8 |
| field beyond 1 KiB of an object | 3.2 % | 5 | 4 |

Native merges neighbours into `stp`; 42 079 pairs of CBC stores could be one instruction. A 5-byte pair form for loads and stores is worth 0.17 MiB (engine).

**`add.w64 #imm`**

| Pattern | Share | CBC | Native |
|---|---:|---|---|
| address of a global, passed to a call (string literals mostly) | 20.4 % | 6 | `adrp` + `add` = 8 |
| address of a global, stored (vtable pointers in constructors) | 13.9 % | 6 | `adrp` + `add` = 8 |
| address of a global, kept, returned or mixed | 7.1 % | 6 | 8 |
| address of a field, passed to a call (`&obj->member`) | 14.0 % | 4 | `add x0, x0, #i` = 4 |
| address of a field, other uses | 13.9 % | 4 | 4 |
| subtract a constant | 10.4 % | 4 | `sub` = 4 |
| `p += 8` and other induction steps | 9.9 % | 4 | 4, or 0 with post-increment addressing |
| offset into a stack object | 4.0 % | 4 | folded, often 0 |
| other | 5.0 % | 4–5 | 4 |

**`and.w64 #imm` and `and.w32 #imm`**

| Pattern | Share (w64 / w32) | CBC | Native |
|---|---:|---|---|
| `x & 1` then branch (a `bool` is tested) | 44.2 % / 2.8 % | `and` 4 + `mov 1` 3 + branch 4 = 11 | `tbz w, #0` = 4 |
| `x & 0xff`, zero-extend a byte | 22.4 % / 26.2 % | 4; **redundant when x was just loaded by `ld.raw.mem.8`, 23 466 sites** | 0 after `ldrb` |
| `x & 1`, no branch (normalising a `bool` result) | 9.0 % / 8.2 % | 4 | 0 or 4 |
| `x & 0xffffffff` | 6.8 % / — | 8 | `mov w, w` = 4, or 0 |
| `x & 0xffff` | 2.9 % / 12.6 % | 5 | 0 after `ldrh`, else 4 |
| other masks, single-bit tests, alignment masks | 14.7 % / 50.2 % | 4–9 | 4; `tbz` for a bit test with a branch |

**Loads and stores of 8 and 32 bits, floats.** The same distribution as the 64-bit ones: 80–97 % are 4 bytes through a pointer or into a stack object, and the excess over 4.00 comes from globals (6 bytes against 8 native; 0.6–10 % of bytes) and fields beyond 1 KiB (5 bytes against 4; 1–6 %).

**`fmov #imm`**

| Value | Share (w64 / w32) | CBC | Native |
|---|---:|---|---|
| 0.0 | 34.0 % / 39.8 % | 10 / 6 | `movi d0, #0` = 4 |
| fits AArch64's 8-bit float immediate (1.0, 0.5, 2.0, …) | 18.8 % / 26.8 % | 10 / 6 | `fmov d0, #1.0` = 4 |
| any other constant | 47.2 % / 33.4 % | 10 / 6 | `adrp` + `ldr` + 8 or 4 in `.rodata` = 16 / 12 |

**`mul #imm`**: two thirds are element sizes (4 bytes, native `mov` + `mul` = 8), one third large constants (7.4 bytes average, native 12–20).

### 3.3 The same function, both ways

```
return sink(x) + 1;                        CBC, 16 bytes              native -Oz, 32 bytes
                                            7  call.c sink             paciasp
                                            4  add.w64 ir1, ir1, 1     stp  x29, x30, [sp, #-16]!
                                            3  mov   ir2, 0   (!)      mov  x29, sp
                                            2  ret                     bl   sink
                                                                       add  x0, x0, #1
                                                                       ldp  x29, x30, [sp], #16
                                                                       autiasp
                                                                       ret

struct S s; s.b = v; use(&s);              CBC, 26 bytes              native -Oz, 44 bytes
                                            6  lea.frame ir2, 0        paciasp
                                            4  st.64 ir1, [ir2 + 8]    sub  sp, sp, #48
                                            2  mov   ir1, ir2          str  x0, [sp, #8]
                                            7  call.c use              mov  x0, sp
                                            3  mov   ir1, 0   (!)      stp  x29, x30, [sp, #32]
                                            2  mov   ir2, ir1 (!)      add  x29, sp, #32
                                            2  ret                     bl   use
                                                                       ldp  x29, x30, [sp, #32]
                                                                       add  sp, sp, #48
                                                                       autiasp
                                                                       ret

if (x & 0x40000) return sink(1);           CBC, 30 bytes              native -Oz, 24 bytes
return 2;                                   2  mov   ir2, ir1          bti  c
                                            3  mov   ir1, 2            tbnz w0, #18, L
                                            6  and   ir2, ir2, 0x40000 mov  w0, #2
                                            4  bne   ir2, irz, L       ret
                                            3  mov   ir1, 1         L: mov  w0, #1
                                            7  call.c sink             b    sink
                                            3  mov   ir2, 0   (!)
                                            2  ret
```

CBC has no prologue, epilogue or frame set-up, which is why most functions are smaller. It loses on calls, on bit tests, and on the lines marked `(!)`: **every return sets the result registers that carry nothing to zero.** That is 3 bytes in a function returning a word and 5 in a `void` function, about 0.30 MiB in all, and nothing reads them. It is the second prototype of §6.

## 4. `LEA_FRAME`

265 841 instructions, 6 bytes each: opcode, register, **32-bit displacement**. The displacements:

| Displacement | Count | Share |
|---|---:|---:|
| 0 | 36 502 | 13.7 % |
| 1–15 | 38 994 | 14.7 % |
| 16–63 | 67 589 | 25.4 % |
| 64–127 | 43 697 | 16.4 % |
| 128–255 | 31 922 | 12.0 % |
| 256–511 | 23 679 | 8.9 % |
| 512–1023 | 11 156 | 4.2 % |
| 1024–2047 | 7 247 | 2.7 % |
| 2048–4095 | 3 177 | 1.2 % |
| 4096–16383 | 1 594 | 0.6 % |
| ≥ 16384 (max 66 040) | 284 | 0.1 % |

None is negative, 95.9 % are multiples of 8, 55.6 % multiples of 16. 70 % fit in 7 bits and 99.3 % in 12. The most common values are 0, 8, 32, 16, 24, 48, 64.

What each encoding would cost for exactly these instructions:

| Encoding | Bytes | MiB | Saving |
|---|---:|---:|---:|
| today, fixed 32 bits | 1 595 046 | 1.521 | |
| ULEB displacement | 876 866 | 0.836 | 0.685 |
| ULEB of displacement / 8, raw for the other 4 % | 811 776 | 0.774 | 0.747 |
| 4 bits + SLEB, as loads and stores encode theirs | 809 825 | 0.772 | **0.749** |

The last one needs no new concept in the engine: it is the existing memory-operand encoding. On top of it, frame-relative load and store opcodes would remove the `lea.frame` entirely at the 59 743 sites where it feeds one access.

## 5. Data, symbol by symbol

The CBC data image has a symbol list (`-mllvm -cbc-print-globals=<file>`); the native side is the symbol table of the unstripped library. Bytes in the file:

| Kind | CBC symbols | CBC bytes | Native symbols (distinct addresses) | Native bytes | Difference |
|---|---:|---:|---:|---:|---:|
| Vtables, VTTs, construction vtables | 10 885 | 1 931 240 | 8 063 | 1 454 016 | **+477 224** |
| Named constants | 6 168 | 1 147 221 | 3 744, without ICU data | 1 081 995 | +65 226 |
| ICU data `icudt72_dat` (outside the image in CBC) | 1 | 589 840 | 1 | 589 840 | 0 |
| String literals and other unnamed or local read-only data | 28 383 | 979 061 | 8 245 local names + unnamed | 1 029 305 | −50 244 |
| Typeinfo | 705 | 18 624 | 702 | 18 568 | +56 |
| Typeinfo names | 705 | 26 192 | 702 | 26 469 | −277 |
| `__func__`, `__PRETTY_FUNCTION__`, `__const.*` | 193 | 8 802 | 59 | 3 255 | +5 547 |
| Mutable variables | 4 914 | 46 257 | 4 774 | 42 764 | +3 493 |

Pairing named symbols one to one: 15 365 names exist on both sides, **15 327 of them with exactly the same size**, 2 513 279 bytes against 2 499 517. The largest individual differences are `.ref.tmp` temporaries (15 126 against 1 412) and `cbc.lpad.clauses` (54 616 bytes, CBC only: the catch clauses of landing pads). The per-symbol list is produced by the script in §12.

So data is the same data, except for vtables, and the vtable difference has one cause:

* Native has 10 572 vtable and VTT **names at 8 063 addresses**: `ld.lld --icf=all` folded the identical ones, saving 420 496 bytes.
* The CBC image contains **418 325 bytes of constants that are identical in contents and in every relocation target** to another constant of the image. Nothing folds them. LLVM's `ConstantMerge` runs in the link pipeline but skips any global that carries `!guid` or `!type` metadata, which at that point is almost every one.

Folding them in `CBCLowerGlobals` (prototype, §6) takes 0.495 MiB off the file: the constants themselves, and the generated stores that filled their function pointers.

## 6. Five prototypes

Each is a hidden option, off by default, and none changes the engine or the file format. Measured by relinking keels with `--cbc-internalize` plus the option.

| Option (`-Wl,-mllvm=…`) | Change | Library, MiB | Saving |
|---|---|---:|---:|
| *(none)* | | 29.544 | |
| `-cbc-name-operand-bytes=3` | callee names are put at the front of the string pool, so the padded ULEB of `call.c` / `ld.fnptr` needs 3 bytes, not 5 | 28.723 | **0.821** | *(2026-12-17: now automatic. The AsmPrinter bounds the pool prefix before encoding and picks 3, 4 or 5 bytes; keels relinked with no option: 28.714 MiB, 99,816 methods. The option remains as an override.)*
| `-cbc-fold-constants` | one copy of identical `unnamed_addr` constants in the data image | 29.049 | **0.495** | *(2026-12-17: now the default. Only `unnamed_addr` constants that are local or hidden are folded; the copy takes the largest alignment, and tables that become equal fold on the next round. Test `fold-constants.ll`.)*
| `-cbc-ret-no-fill` | no zeroing of result registers that carry nothing | 29.243 | **0.301** | *(2026-12-17: now the default. The zero-fill was only there because `RET` declares both result registers as uses; the engine reads the register named by `ret` and one integer and one float result from native calls. Full suite with `-verify-machineinstrs`: 6,601/6,601. `-cbc-ret-no-fill=false` restores it; test `ret-no-fill.ll`.)*
| `-cbc-mov-zero-reg` | `mov d, 0` as a 2-byte move from the zero register | (in the last row) | ≈ 0.11 |  *(2026-12-17: now the default. The engine zero-initialises its register file and nothing writes `IR0`; the Cangjie compiler already reads `IRZ` for null, compares and negation. Test `mov-zero-reg.ll`.)* `-cbc-no-load-mask` (no `& 0xff` after a byte load) **was removed**: relinking keels with it off gives the same 99,816 methods, per-method sizes and image size, no stdlib example reached the code, and the DAG combiner already folds `zext (load i8)` into an unsigned byte load, so the 0.11 MiB is all `mov-zero-reg`.
| all five | | **27.821** | **1.723** |

The 3-byte operand limits the name area of the pool to 2 MiB (keels uses 0.6 MiB with `--cbc-short-names`); the writer stops with an error beyond it, so a shipped version has to pick the width per image.

## 7. Inlining

### 7.1 What the cost model is

CBC has none of its own. `CBCTargetTransformInfo` overrides the loop unroller and forbids inlining across the bytecode/native boundary, and nothing else, so the link's O2 inliner runs with LLVM's generic numbers: 5 per IR instruction, a call penalty of 25, and a threshold taken from the callee's attributes. In keels the attributes come from the engine's own flags:

| Callee attribute | Functions | Threshold |
|---|---:|---:|
| `minsize` (`-Oz`) | 43 343 | 5 |
| `optsize` (`-Os`) | 54 880 | 50 |
| neither | 1 419 | 225 |

Three things these numbers do not know about CBC:

* a method that disappears saves about **40 bytes of metadata**, not only its code;
* a call is 5 to 7 bytes, but has no prologue or epilogue on either side;
* every stack object that inlining brings into the caller is addressed with a 6-byte `lea.frame`, where AArch64 folds the address into the load or store.

The first argues for more inlining, the other two for less. Which wins is an empirical question.

### 7.2 How the result differs from native

| | Native | CBC |
|---|---:|---:|
| direct call instructions | 424 305 | 371 001 |
| indirect call instructions | 76 020 | 99 281 |
| function names present | 119 393 | 98 910 |
| function names on this side only | 22 716 (3.62 MiB of bodies) | 2 233 (0.35 MiB) |

96 677 names exist on both sides. The CBC link sees the whole program at once and, after `--cbc-internalize`, knows every caller of almost every function, so it inlines considerably more than native ThinLTO does: it has 13 % fewer direct calls, and many functions that are separate bodies natively exist only inlined (some of the 22 716 names are dead or named differently, doc 47). Native goes the other way once more after inlining: its machine outliner extracted 8 935 repeated fragments (0.17 MiB). CBC has no outliner.

### 7.3 Experiments

Full keels relinks, `--cbc-internalize` and the five options of §6 in every row.

| Inliner setting (`-Wl,-mllvm=…`) | Methods | Instructions, MiB | Library, MiB | Change |
|---|---:|---:|---:|---:|
| default | 99 800 | 17.799 | 27.821 | |
| `-inline-threshold=0` (also replaces the 5 and the 50) | 100 781 | 17.414 | **27.455** | **−0.366** |
| `-inline-instr-cost=8` (every callee looks 60 % larger) | 100 293 | 17.617 | 27.652 | −0.169 |
| `-inline-call-penalty=10` | 99 743 | 18.049 | 28.076 | +0.255 |
| `-inline-call-penalty=40` | 98 333 | 18.084 | 28.035 | +0.214 |
| `-inline-threshold=0` and `-inline-instr-cost=8` | 100 940 | | **27.430** | **−0.391** |

(`-inline-threshold` below zero is not available: the inliner asserts `Threshold >= 0`.)

Conclusions:

* **Less inlining is smaller.** At threshold 0 the link keeps 981 more methods (about 0.04 MiB of metadata) and drops 0.385 MiB of instructions.
* The call penalty is already at its optimum. It acts twice, as the benefit of removing the call site and as the cost of calls inside the callee, and moving it in either direction loses 0.2 MiB.
* The cheap action is to make threshold 0 the default of the CBC link when the inputs are built for size. A real cost model in `CBCTTIImpl` would price `alloca`s of the callee and add the 40 bytes for a callee that dies; what that is worth on top has not been measured.

## 8. Small functions as native code

The argument for it is right: a method costs 40 bytes before its first instruction, and small methods are most methods.

| Method code size | Methods | Share | Their code, MiB | Of them leaves that touch no globals |
|---|---:|---:|---:|---:|
| ≤ 16 bytes | 16 209 | 16.2 % | 0.16 | 8 116 |
| ≤ 32 bytes | 35 144 | 35.2 % | 0.59 | 9 239 |
| ≤ 64 bytes | 54 251 | 54.3 % | 1.45 | 10 290 |
| ≤ 128 bytes | 71 515 | 71.6 % | 2.90 | 11 493 |

Leaves that touch no globals are the best case for moving: no calls back into bytecode, no shared data, no clones. Two links with those functions as `[native-hint]`, on top of the options of §6:

| Selection | Methods moved | Native table entries | Library, MiB | Change |
|---|---:|---:|---:|---:|
| none | | 355 | 27.821 | |
| leaves ≤ 16 bytes | 8 002 | 8 342 | 28.669 | **+0.848** |
| leaves ≤ 32 bytes | 9 067 | 9 364 | 28.755 | **+0.934** |

**With the boundary as it is implemented today, it makes the library larger.** Where the 0.848 MiB of the first row goes:

| | MiB |
|---|---:|
| Method definitions, lookup entries, short names, code and headers that disappear | −0.242 |
| Entry stubs that disappear | −0.061 |
| *What moving them saves* | *−0.303* |
| AArch64 code of the 8 000 functions | +0.071 |
| Native table: the **full mangled name** of every function, stored in the image | +0.668 |
| Native table: one pointer slot per function | +0.061 |
| One 24-byte `RELA` record per slot | +0.183 |
| `.eh_frame` for functions that cannot throw and call nothing | +0.172 |
| *What the boundary costs* | *+1.151* |

So the idea works and the boundary does not: 1.02 of the 1.15 MiB is names, unpacked relocations and unwind tables, none of which is needed. The names are for binding a table that is built and consumed by the same link; the relocations would be a few KiB as RELR; leaf functions need no unwind entries. With those three fixed the same selection would **save about 0.16 MiB**.

That is the ceiling for this class of functions, and it is modest: 8 000 functions is 8 % of the methods. The same 40 bytes per method are recovered for *all* 99 800 methods by the format changes of §10 (steps 4–6, 2.8 MiB), after which a small method has little left to gain from being native. Recommendation: do not pursue this for size before the format work. Doc 46 has the C-only selection, where names are short, at −0.35 MiB.

## 9. Pointer fixups

1.480 MiB against native's 0.464. 157 012 function pointers in vtables and tables are stored by generated code, at 9 bytes each. Doc 44 has the measurements, the same fixups encoded as ELF REL, RELA, APS2, RELR, CREL, PE/COFF and both Mach-O formats, and the design that brings the cost to about zero without an engine change.

## 10. The way to parity

In order of value for effort. "Measured" is a relink of keels; "computed" is an exact count over the dumped image of what a specified encoding would take; "estimated" assumes a record layout that has not been designed in detail.

| Step | Needs | Basis | Saving | Library after, MiB |
|---|---|---|---:|---:|
| Today, `--cbc-internalize` | | measured | | 29.54 |
| 1. The five options of §6 | compiler | measured | 1.72 | **27.82** |
| 2. Pointer fixups as a chain through the slots (doc 44) | compiler, lld | computed | 1.19 | 26.63 |
| 3. `lea.frame` with a variable-length displacement (§4) | engine: one decoder | computed | 0.75 | 25.88 |
| 4. Calls between methods of one image by index; names only for exported methods | engine, format | estimated: lookup table and name text go, ≈ 0.07 stays for exports | 1.05 | 24.83 |
| 5. Method definitions of 4 bytes: code offset, with flags and names in side tables | engine, format | estimated | 1.33 | 23.50 |
| 6. Code object headers with defaults left out, ≈ 3 bytes | engine, format | estimated | 0.42 | **23.08** |
| 7. Opcodes: bit-test branch 0.18, load/store pairs 0.17, frame-relative load/store 0.17, tail call 0.09 | engine | computed counts × assumed encodings | 0.61 | **22.47** |
| 8. Entry stubs only for methods whose address can reach native code (doc 43 T2) | engine | estimated | 0.25 | **22.22** |
| Native | | measured | | **22.77** |

Parity is reached at step 7, and step 8 puts CBC 0.55 MiB under native. Not counted: the inlining settings of §7 (0.39 MiB measured on top of step 1) and `-cbc-merge-functions` (1.08 MiB measured on the image without any of the above; it changes function address identity).

Steps 1 and 2 need no engine release and give 26.6 MiB, +17 % over native. Steps 4 to 6 are one new version of the image format and are worth 2.8 MiB together; without them parity is out of reach, whatever is done to the instructions.

## 11. Verification

| What | Result |
|---|---|
| `cbc-stdlib-tests/run.sh` (x86_64: C, C++ and gcc c-torture at four optimization levels) with `-fvisibility=hidden -Wl,--cbc-internalize` and all five options of §6 | 6 601 of 6 601 pass, and again with `-cbc-init-group-targets` (doc 44) and the best inliner settings of §7 added |
| CJMP demo app on an arm64 phone (Android 12), keels linked with `--cbc-internalize` | starts, the button handler runs, no crash, screen pixel-identical to the unmodified app before and after the tap |
| the same with `--cbc-internalize` + `-cbc-opt-level=3` | same |
| the same with `--cbc-internalize` + `-cbc-merge-functions` | same |
| the same with `--cbc-internalize` + all five options of §6 (27.82 MiB) | same |
| the same with the inliner settings of §7 on top (27.43 MiB) | same |
| internalization as the default (2026-12-17, doc 47 §8): `run.sh` with `-fvisibility=hidden` and with default flags, no linker option | 6 601 of 6 601 pass in both |
| the same toolchain, keels relinked with no internalization option | 29.535 MiB, 99 816 methods (nine more than with the experimental option: hidden functions that native code references); demo app on the phone: starts, handler runs, no crash, 0 differing pixels before and after the tap |
| `native/run.sh` and `native/flags.sh` (native inputs, version scripts, hidden symbols), including the new `hidden-called-from-native` | pass; with the native-reference rule removed that test fails with a missing symbol |
| 2026-12-17, defaults for name-operand width (automatic), `-cbc-ret-no-fill`, `-cbc-mov-zero-reg` and `-cbc-fold-constants`; `-cbc-no-load-mask` removed (no effect) | keels relinked with no size option: **27.812 MiB** (29,162,912 B), 99,791 methods (was 29.535); lit 1,501 passed, 0 failed; `run.sh` 6,601/6,601 (torture 6,532/6,532); `native/run.sh` 78 and `flags.sh` 30 passed; phone demo: "Hello Keels" logged, no crash, same pid, 0 differing pixels before and after the tap against the original. Not run: aarch64 `run-android.sh`, speed. |
| 2026-12-17, doc 44 option E (image pointers fixed up by a chain through their slots, `__cbc_apply_chain`) | keels **26.616 MiB** (27,909,248 B), 99,659 methods (was 27.812); lit 1,502, `run.sh` 6,602/6,602 (new `image-fixups.c`), `native/run.sh` 78, `flags.sh` 30; phone demo: 0 differing pixels, no crash; start-up (`am start -W`) 669 and 653 ms against 754 and 749 ms before. Not run: aarch64 `run-android.sh`. |

The demo is one screen with one button, so this shows that loading, static initialization, layout, rendering and an event handler work. It is not coverage of the UI toolkit.

## 12. Reproducing

The dumps come from hidden options of this tree's linker, on the link command of the CBC library (`cbc-stdlib-tests/cjmp-engine/link.sh`):

```bash
link.sh ... -Wl,--cbc-internalize -Wl,-Map=keels.map \
  -Wl,-mllvm=-cbc-print-instructions=insts.tsv \
  -Wl,-mllvm=-cbc-print-globals=globals.tsv \
  -Wl,-mllvm=-cbc-save-module=module.ll
```

| Option | Output |
|---|---|
| `-cbc-print-instructions=<f>` | every encoded instruction: size, opcode, operands, by method and basic block (§3, §4) |
| `-cbc-print-globals=<f>` | every global of the data image: offset, size, alignment, name; and `<f>.relocs`, every pointer fixup: kind, slot, target (§5, doc 44) |
| `-cbc-save-module=<f>` | the merged module after the link's optimizer, as textual IR (about 1 GB for keels) |
| `-Map=<f>` | with `<f>.cbc`: code bytes per method (§1, §7) |

The analysis scripts (classification of instruction uses, the byte-exact comparison with native, symbol pairing, the relocation-format encoders) are Python, about 600 lines together, and are not in the repository.
