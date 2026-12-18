# 02 — CBC Instruction Encoding for the LLVM Backend

This document is the byte-level specification of the CBC instructions that the LLVM backend emits and the engine decodes: opcode numbers, operand enumerations, instruction layouts, branch forms and relaxation, what the engine's rewriter turns each instruction into (and what that costs in literals), and the verified byte samples. It does not describe instruction semantics beyond what an encoder needs (engine side: `cbc-engine/agents/c2_calls.md`, `cbc-engine/agents/isa_reference.md` as corrected in §9), the `.cbc` file container (`03`), or instruction selection (`06`).

Related: `01` (execution model, registers, quirks), `03` (file format, name operands), `06` (backend, instruction selection, `-cbc-*` options), `13` (engine changes E5–E9), `01` §3.5–§2 (C2 call contract), `34` (`ld.native`), `39` §7 (instruction statistics, short-form estimates), `12` (worked examples).

Ground truth, in the engine repository `/home/user/dev/cbc-engine`: `src/cbc/isa_opcodes.h` (opcode numbering), `src/cbc/isa_parser.cpp` (operand order and widths), `src/cbc/isa.h` and `src/cbc/isa_rt.h` (enumerations), `src/cbc/isa_rewriter.cpp` and `src/cbc/emitter/` (what each instruction becomes), `src/interpreter/*` (run-time semantics). In the LLVM tree: `llvm/lib/Target/CBC/MCTargetDesc/CBCOpcodes.h` (the opcode numbers, **generated** from the engine header by `cbc-engine/tools/gen_cbc_opcodes.py src/cbc/isa_opcodes.h`; the engine inserts opcodes in the middle of the table, so no number is ever hard-coded and the header is regenerated whenever the engine's header changes), `MCTargetDesc/CBCEncoding.cpp` (`encodeCBCInst`, the encoder of every instruction that is not a call, a branch displacement, a function-pointer load or an atomic), and `CBCAsmPrinter.cpp` (calls, `ld.fnptr`, atomics, branch layout and widening). Every number in this file was cross-checked against `isa_opcodes.h` and `isa_parser.cpp` of the current engine; the samples in §10 were produced by the built `llc`.

## 1. Encoding primitives

* An instruction is one opcode byte followed by operand bytes. There is no alignment and no length prefix; the parser consumes operands field by field.
* **Nibble pairs.** `ReadU4().ReadU4()` reads one byte; the **first** operand is the **high** nibble, the second the low nibble. Notation in this file: `[a:b]` is the byte `(a << 4) | b`.
* `ReadU4Skip4` (legacy forms) reads one byte and uses the low nibble.
* `u16`, `u32`, `u64`, `s16`, `s32`: little-endian.
* `uleb` / `sleb`: LEB128. A `uleb` may be **padded** (continuation bytes with zero payload, e.g. `be 80 00` is 0x3E): the backend pads the callee-name operand of `call.c` / `ld.fnptr` to a fixed width so that the code size does not depend on the string-pool layout (§4.9).
* **Split immediates.** Several instructions carry a 64-bit immediate as a low nibble in a nibble pair plus a `sleb` "high" part: `value = (sleb << 4) | lo4` (`MergeLowHi`). To encode a signed 64-bit `v`: `lo4 = v & 0xF`, `hi = v >> 4` (arithmetic shift), then emit `sleb(hi)`. One `sleb` byte covers `hi` in [-64, 63], i.e. `v` in [-1024, 1023]; two bytes cover about ±2^17.
* **Branch displacements** are relative to the position **after** the whole instruction (including a `WidePrefix`), measured in original-bytecode bytes. Narrow form `s16`, wide form `s32` after a `WidePrefix` byte (`0x13`); the prefix is honoured only by `Bcc*`, `BccImm*` and `Jump` (the opcode table marks them `[w]`; before any other opcode it is ignored). For the generic `Bcc32/Bcc64` the displacement is a split value: `lo4` in a nibble plus `s16`/`s32` high part (range ±2^19 narrow, ±2^35 wide).
* Register fields are 4 bits. Integer registers `IRZ=0, IR1..IR13 = 1..13, IR_ACC = 14` (15 is invalid). Float registers `FR0..FR15 = 0..15`. Operands typed `AnyReg` are an integer or float register depending on the access kind / condition code / conversion type. `IRZ` reads as 0 and is never written (the backend reserves it); `IR_ACC` is engine-owned and reserved in the backend.

## 2. Opcode table (engine `isa_opcodes.h`)

`ISA_OPCODES` declaration order, `uint8_t` from 0; 184 instructions, `_END` = `B8` is not an instruction. **Bold** rows are emitted by the backend today (including the file writer's `__cbc_image_init` prologue); the others are valid engine instructions the backend never writes (§5). The names `Cast`/`CheckedCast` replace the former `Convert`/`CheckedConvert`.

| Hex | Name | Hex | Name | Hex | Name | Hex | Name |
|---|---|---|---|---|---|---|---|
| **00** | **Bcc32Eq** | **01** | **Bcc32Ne** | **02** | **Bcc32Lt** | **03** | **Bcc32Ge** |
| **04** | **Bcc32Ult** | **05** | **Bcc32Uge** | **06** | **Bcc64Eq** | **07** | **Bcc64Ne** |
| **08** | **Bcc64Lt** | **09** | **Bcc64Ge** | **0A** | **Bcc64Ult** | **0B** | **Bcc64Uge** |
| 0C | BccReq | 0D | BccRne | **0E** | **Bcc32** | **0F** | **Bcc64** |
| 10 | BccImm32 | 11 | BccImm64 | **12** | **Jump** | **13** | **WidePrefix** |
| 14 | Mov32 | **15** | **Mov64** | 16 | Mov32i | **17** | **Mov64i** |
| 18 | MovRef | 19 | FMov32 | **1A** | **FMov64** | **1B** | **FMov32i** |
| **1C** | **FMov64i** | 1D | MovBP | 1E | BFX | 1F | Add32 |
| 20 | Sub32 | 21 | Mul32 | 22 | And32 | 23 | Or32 |
| 24 | Xor32 | 25 | UDiv32 | 26 | URem32 | 27 | LSR32 |
| 28 | ASR32 | 29 | LSL32 | 2A | Add64 | 2B | Sub64 |
| 2C | Mul64 | 2D | And64 | 2E | Or64 | 2F | Xor64 |
| 30 | UDiv64 | 31 | URem64 | 32 | LSR64 | 33 | ASR64 |
| 34 | LSL64 | **35** | **Binary32** | **36** | **Binary64** | **37** | **BinaryImm32** |
| **38** | **BinaryImm64** | **39** | **Cast** | 3A | CheckedCast | 3B | NewArr |
| 3C | NewArrGeneric | 3D | GcPoint | 3E | PrepareRecord | 3F | TodoDelete |
| **40** | **Scc32** | **41** | **Scc64** | 42 | SccImm32 | 43 | SccImm64 |
| 44 | InstanceOf | 45 | LoadTypeInfoObj | **46** | **RegSymGroup** | **47** | **RegGroup** |
| 48 | InitObj | **49** | **InitString** | 4A | ArrayLength | 4B | ArrayIndexCheck |
| **4C** | **Float32** | **4D** | **Float64** | **4E** | **LoadStackRec** | 4F | Nop |
| **50** | **LoadUntyped** | **51** | **StoreUntyped** | 52 | StoreUntypedImm | 53 | LoadArray |
| 54 | StoreArray | 55 | TypeArg | 56 | Box | 57 | BoxGeneric |
| 58 | BoxT | 59 | BoxTGeneric | 5A | Unbox | 5B | UnboxT |
| 5C | BoxRec | 5D | UnboxRec | 5E | Offset | 5F | AddOffset |
| 60 | TagGeneric | 61 | PayloadGeneric | 62 | NewNoneGeneric | 63 | NewSomeGeneric |
| **64** | **LoadRawMemory** | **65** | **StoreRawMemory** | 66 | CallInterfGeneric | 67 | AssignGeneric |
| 68 | InstanceOfGeneric | **69** | **AtomicLoad** | **6A** | **AtomicStore** | **6B** | **CAS** |
| **6C** | **Swap** | **6D** | **AtomicFetchAdd** | **6E** | **AtomicFetchSub** | **6F** | **AtomicFetchAnd** |
| **70** | **AtomicFetchOr** | **71** | **AtomicFetchXor** | 72 | CBinary8 | 73 | CBinary16 |
| 74 | CBinary32 | 75 | CBinary64 | 76 | CBinaryImm8 | 77 | CBinaryImm16 |
| 78 | CBinaryImm32 | 79 | CBinaryImm64 | 7A | Ld | 7B | LdStatic |
| 7C | LdTyped | 7D | LdDerived | 7E | LdGeneric | 7F | Lea |
| **80** | **LeaStatic** | 81 | LeaGeneric | 82 | LeaBox | 83 | St |
| 84 | StStatic | 85 | StTyped | 86 | StDerived | 87 | StGeneric |
| 88 | LoadTailParam | 89 | Copy | 8A | CopyGeneric | 8B | Index |
| 8C | IndexGeneric | 8D | ConstIndexGeneric | 8E | ZeroValGeneric | 8F | FMathUnary32 |
| 90 | FMathUnary64 | 91 | SBin8 | 92 | SBin16 | 93 | SBin32 |
| 94 | SBin64 | 95 | SBinImm8 | 96 | SBinImm16 | 97 | SBinImm32 |
| 98 | SBinImm64 | 99 | CallDirect | 9A | CallVirt | 9B | CallInterf |
| 9C | CallClosure | 9D | CallClosureGeneric | 9E | LeaCForeign | 9F | CallCFunc |
| A0 | CopyLocal | A1 | CopyToLocal | A2 | CopyFromLocal | A3 | CopyLocalGeneric |
| A4 | CopyToLocalGeneric | A5 | CopyFromLocalGeneric | A6 | CopyTypeSlot | A7 | CopyToTypeSlot |
| A8 | CopyFromTypeSlot | A9 | CopyTypeSlotGeneric | AA | CopyToTypeSlotGeneric | AB | CopyFromTypeSlotGeneric |
| AC | FPowi32 | AD | FPowi64 | AE | Float16 | AF | FMov16 |
| B0 | FMov16i | B1 | Bcc16 | B2 | Scc16 | B3 | FMathUnary16 |
| B4 | TypeSize | B5 | TypeAlign | **B6** | **CallCIndirect** | **B7** | **CallC** |

`RegSymGroup` (`0x46`): the high nibble of the first operand byte selects the instruction, the low nibble is a register, then `uleb(id)`. Order of `ISA_REG_SYM_GROUP_OPCODES`:

| Sel | Name | Sel | Name | Sel | Name | Sel | Name |
|---|---|---|---|---|---|---|---|
| 0 | LoadTypeInfoSig | 1 | LoadTypeInfoGeneric | 2 | NewObj | 3 | TypeSize |
| 4 | TypeAlign | **5** | **LoadNative** (`ld.native`) | 6 | Spawn | 7 | SpawnFuture |
| 8 | Unused3 | 9 | NewClosure | 10 | Unused4 | 11 | NewObjGeneric |
| 12 | NewClosureGeneric | **13** | **LoadFuncPtr** (`ld.fnptr`) | | | | |

`RegGroup` (`0x47`): high nibble selects, low nibble is a register, some selectors read more bytes. Order of `ISA_REG_GROUP_OPCODES`:

| Sel | Name | Sel | Name | Sel | Name |
|---|---|---|---|---|---|
| 0 | Ret32 | **1** | **Ret64** | 2 | FRet32 |
| **3** | **FRet64** | 4 | DivCheck | 5 | Catch |
| 6 | Throw | 7 | RetRef | **8** | **NullCheck** |
| 9 | FRet16 | **10 (0A)** | **LeaFrame** | **11 (0B)** | **Alloca** |
| **12 (0C)** | **StackSave** | **13 (0D)** | **StackRestore** | **14 (0E)** | **LoadFCB** |

`LeaFrame`, `Alloca`, `StackSave`, `StackRestore`, `LoadFCB` are the engine extension E8 (`13 §5`), `LoadFuncPtr` is E5 (`13 §4.2`), `LoadNative` is E9 (`13 §4.5`); all three live in free selector values of the two groups, so the top-level numbering did not change for them. A selector the group switch does not know ends in `FATAL("Should not reach here")` while the method is rewritten.

## 3. Operand enumerations

From `src/cbc/isa.h` (`Cast` pairs: `src/cbc/isa_rt.h`).

**Width** (2 bits in BFX flags, otherwise implied by the opcode): `W8=0 W16=1 W32=2 W64=3`.

**CC** (4 bits):

| Code | Name | Meaning (integer: on the selected width; float: IEEE) | Usable in |
|---|---|---|---|
| 0 | `eq` | `l == r` | Bcc, BccImm, Scc, SccImm |
| 1 | `ne` | `l != r` | all integer forms |
| 2 | `lt` | signed `<` | all integer forms |
| 3 | `ge` | signed `>=` | all integer forms |
| 4 | `ult` | unsigned `<` | all integer forms |
| 5 | `uge` | unsigned `>=` | all integer forms |
| 6 | `req` | reference equal | Bcc/Scc only (not immediate forms) |
| 7 | `rne` | reference not equal | Bcc/Scc only |
| 8 | `feq` | ordered `==` (`oeq`) | Bcc generic, Scc (FR operands) |
| 9 | `fne` | `!(l == r)` (`une`) | Bcc generic, Scc |
| 10 | `flt` | ordered `<` (`olt`) | Bcc generic, Scc |
| 11 | `fnlt` | `!(l < r)` (`uge`) | Bcc generic, Scc |
| 12 | `fge` | ordered `>=` (`oge`) | Bcc generic, Scc |
| 13 | `fnge` | `!(l >= r)` (`ult`) | Bcc generic, Scc |
| 14 | `z` | `(l & r) == 0` | integer forms |
| 15 | `nz` | `(l & r) != 0` | integer forms |

The immediate forms (`BccImm*`, `SccImm*`) accept only integer codes 0–5 and 14–15; `req`, `rne` and float codes are rejected at run time (`FATAL`). The 16-bit forms (`Bcc16`, `Scc16`) accept only float codes.

**Common** (4 bits, `Binary*`, `BinaryImm*`): `add=0 sub=1 mul=2 and=3 or=4 xor=5 sdiv=6 srem=7 udiv=8 urem=9 lsr=10 asr=11 lsl=12 pow=13`. Shifts mask the amount to 5 bits (W32) or 6 bits (W64). `pow` is implemented (wrapping, `PowWrapping`).

**Saturating** (4 bits, `SBin*`, `SBinImm*`): `sadd=0 ssub=1 smul=2 sdiv=3 smod=4 spow=5 slsl=6 sasr=7 suadd=8 susub=9 sumul=10 sudiv=11 sumod=12 sulsl=13 sulsr=14`. Results clamp to the operand width (8/16/32/64); `sdiv`/`smod`/`sudiv`/`sumod` by zero assert.

**Checked** (4 bits, `CBinary*`, `CBinaryImm*`): `cadd=0 csub=1 cmul=2 cdiv=3 cuadd=4 cusub=5 cumul=6 cpow=7 clsl=8 clsr=9 casr=10 cneg=11` raise an overflow exception; `cneg` is declared but not implemented in the interpreter. The backend emits none of them.

**FloatOperations** (4 bits, `Float32/64`, plus `Float16`): `fadd=0 fsub=1 fmul=2 fdiv=3 fmov=4 fneg=5 fabs=6 fsqrt=7 i2f=8 f2i=9 fpow=10`. `i2f`/`f2i` are raw 64-bit copies between the register files.

**FloatMathOp** (4 bits, `FMathUnary16/32/64`): `sin=0 cos=1 log=2 ceil=3 floor=4 log10=5 log2=6 exp=7 exp2=8 trunc=9`. The backend does not emit it (`ceil`, `floor`, `trunc`, `sin`, `cos`, `pow`, `exp`, ... are library calls, `06 §4.9`).

**CastType** (4 bits, `Cast`, `CheckedCast`): `I8=0 U8=1 I16=2 U16=3 I32=4 U32=5 I64=6 U64=7 F16=8 F32=9 F64=10`.

**LoadAccessKind** (4 bits):

| Code | Name | Effect | Interpreter support |
|---|---|---|---|
| 0 | `u8` | zero-extend byte | yes |
| 1 | `u16` | zero-extend halfword | yes |
| 2 | `32` | zero-extend word | yes |
| 3 | `lea` | address instead of value | yes |
| 4 | `s8` | sign-extend byte to 64 | yes |
| 5 | `s16` | sign-extend halfword to 64 | yes |
| 6 | `f32` | load float into FR | yes |
| 7 | `f64` | load double into FR | yes |
| 8 | `u8to64` | — | unused, not handled |
| 9 | `f16` | load half into FR | yes |
| 10 | `u32to64` | — | unused, not handled |
| 11 | `64` | doubleword | yes |
| 12 | `s8to64` | — | unused, not handled |
| 13 | `s16to64` | — | unused, not handled |
| 14 | `s32to64` | sign-extend word to 64 | yes |
| 15 | `ref` | reference load (barriered on objects) | not used by the C target |

**StoreAccessKind** (4 bits): `8=0 16=1 32=2 64=3 ref=4 special=5 f32=6 f64=7 f16=8`.

## 4. Encodings of the instructions the backend emits

Notation: `op` = opcode byte; `[a:b]` nibble pair; `d` destination, `l`/`r` sources. The first column names the backend's `MachineInstr` (`CBCInstrInfo.td`) where it differs from the ISA name; `Size` is the encoded size in bytes. Two groups are encoded by `encodeCBCInst` (`CBCEncoding.cpp`) and the rest by `CBCAsmPrinter::encodeMI` (calls, `ld.fnptr`, atomics) and `CBCFileWriter.cpp` (the `__cbc_image_init` prologue).

### 4.1 Control flow

| Instruction | Bytes | Size | Semantics |
|---|---|---|---|
| `BCC32 cc, l, r` (cc ∈ eq ne lt ge ult uge = 0..5) | `(00+cc) [l:r] s16` / wide `13 (00+cc) [l:r] s32` | 4 / 7 | if `l cc r` on the low 32 bits then `pc = end + delta` |
| `BCC64 cc, l, r` | `(06+cc) [l:r] s16` / wide `13 (06+cc) [l:r] s32` | 4 / 7 | the same on 64 bits |
| `BCCF cc, l, r, f32` (cc ∈ 8..13, `l`, `r` FRs) | `0E [cc:l] [r:dlo] s16 dhi` (f32) or `0F …` (f64); wide `13 0E/0F [cc:l] [r:dlo] s32 dhi` | 5 / 8 | generic `Bcc32`/`Bcc64`: the width selects f32/f64, `delta = (dhi << 4) \| dlo` |
| `JMP` | `12 s16` / `13 12 s32` | 3 / 6 | `pc = end + delta` |
| `RET` | `47 11` | 2 | `Ret64 IR1`: returns; the result registers are already in place |
| `FRET` | `47 30` | 2 | `FRet64 FR0` |

The two specialized families are the opcodes `00..0B` of §2: `Bcc32Eq..Bcc32Uge` and `Bcc64Eq..Bcc64Uge`. A comparison against zero uses `IRZ` as `r`; there is no compare-with-immediate branch in the output (`BccImm` is valid, §5).

The results of a call or a return are in `IR1`, `IR2`, `FR0`, `FR1` (AArch64: also `FR2`, `FR3`; `01 §3.5`). `RET`/`FRET` list the registers that carry the result as implicit uses, the bytes are always the same. `Ret32`, `RetRef`, `FRet32`, `FRet16` behave identically at run time and are not emitted.

### 4.2 Moves and constants

| Instruction | Bytes | Size | Notes |
|---|---|---|---|
| `MOV64rr d, s` | `15 [d:s]` | 2 | full 64-bit copy |
| `MOV64ri d, imm` | `17 [d:lo4] sleb(imm >> 4)` | 3 for imm in [-1024, 1023] | defines all 64 bits. RT: `MOVI` if imm fits signed 4 bits, else `addi.64 d, IRZ, imm` (12-bit inline or literal, §8) |
| `MOV64ri d, 0` | `15 [d:0]` (a move from `IRZ`) | 2 | `-cbc-mov-zero-reg` (default true, test `llvm/test/CodeGen/CBC/mov-zero-reg.ll`); the engine's register file starts zeroed and nothing writes `IRZ` |
| `FMOV64rr d, s` | `1A [d:s]` | 2 | FR copy, also used for `f32` |
| `FMOV32i d, bits` | `1B [0:d] u32` | 6 | raw IEEE single bits |
| `FMOV64i d, bits` | `1C [0:d] u64` | 10 | raw IEEE double bits |
| `I2F d(FR), s(IR)` | `4D [8:d] [0:s]` | 3 | raw copy IR→FR (bitcast) |
| `F2I d(IR), s(FR)` | `4D [9:d] [0:s]` | 3 | raw copy FR→IR |

`Mov32`, `Mov32i`, `MovRef`, `FMov32` exist but are not needed: `Mov32` is identical to `Mov64`, and `Mov32i` leaves the upper half undefined.

### 4.3 Integer arithmetic

| Instruction | Bytes | Size | Notes |
|---|---|---|---|
| `ADD/SUB/MUL/AND/OR/XOR/SHL/SRL/SRA/SDIV/SREM/UDIV/UREM` `32rr`, `64rr` | `35` (32-bit) / `36` (64-bit) `[op:d] [l:r]` | 3 | 3-address; `op` is the `Common` code (§3); the `32` forms leave bits 63..32 of the result undefined (`01 §2.1`) |
| `ADD/AND/MUL/SHL/SRL/SRA` `32ri`, `64ri` | `37` / `38` `[op:d] [l:lo4] sleb(imm >> 4)` | 4 for imm in [-1024, 1023] | immediate sign-extended to 64 bits. There is no immediate form of `sub`, `or`, `xor` or the divisions in the backend; those materialize the constant first |

`SDIV32rr`, `SREM32rr`, `UDIV32rr`, `UREM32rr` exist and encode as `Binary32`; the selector usually promotes `i32` divisions to the 64-bit forms on extended operands (sample 3 in §10; see `06-backend.md`). The 2-address short forms `Add32..LSL64` (`1F..34`, `op [d:r]`, `d = d op r`) and the saturating `SBin*` are valid ISA but are not emitted (§5).

### 4.4 Compare and set

| Instruction | Bytes | Size | Notes |
|---|---|---|---|
| `SCC32/SCC64 cc, d, l, r` | `40` / `41` `[cc:d] [l:r]` | 3 | `d = (l cc r) ? 1 : 0`, all 64 bits defined; `cc` 0..5 |
| `SCCF cc, d(IR), l(FR), r(FR), f32` | `40` (f32) / `41` (f64) `[cc:d] [l:r]` | 3 | the same opcodes with a float `cc` (8..13) |

`SccImm32/64` (`42`/`43`, `[cc:d] [l:lo4] sleb(imm >> 4)`, integer `cc` only) is not emitted; `SccImm64` is a true 64-bit compare (`SccImm<Width::W64>`).

### 4.5 Bit-field extract (not emitted)

`BFX d, s, resW, argW, sx, offset, size` → `1E [d:s] b1 b2` with `b1 = (res64 << 7) | (arg64 << 6) | offset(6 bits)` and `b2 = (sx << 7) | size(7 bits)`. Result: bits `[offset, offset+size)` of `s`, sign-extended if `sx`, zero-extended otherwise, into all 64 bits of `d`. `size = 0` gives 0. The width flags are ignored. The backend does not use it: sign and zero extension (`sext_inreg`, `sext`, `zext` from 8/16/32 bits) are a shift pair `lsli d, s, 64-w` + `asri`/`lsri d, d, 64-w` (two `BinaryImm64`, 8 bytes). See §11.

### 4.6 Conversion

`CVT_IF`, `CVT_FI`, `CVT_FF`, `CVT_F32_F64`: `Cast to, from, d, s` → `39 [to:from] [d:s]`. The source register is an FR when `from` is F32/F64, else an IR; the destination likewise for `to`. Size 3. The backend emits `CVT_IF` (int→float: `from` I32/U32/I64/U64 by operand width and signedness), `CVT_FI` (float→int: `to` I32/U32/I64/U64), `CVT_FF` (`F32`↔`F64`) and `CVT_F32_F64` (`to` F64, `from` F32, for an f32 load widened to double). Supported pairs (`UncheckedCasts::pairs`, `src/cbc/isa_rt.h`; `src/interpreter/casts.h`):

| from \ to | I8 | U8 | I16 | U16 | I32 | U32 | I64 | U64 | F16 | F32 | F64 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| **I32** | ✓ sext8 | ✓ zext8 | ✓ sext16 | ✓ zext16 | — | — | ✓ sext32 | — | ✓ | ✓ | ✓ |
| **U32** | ✓ | ✓ | ✓ | ✓ | — | — | ✓ zext32 | — | ✓ | ✓ | ✓ |
| **I64** | — | — | — | — | ✓ trunc+sext32 | — | — | — | ✓ | ✓ | ✓ |
| **U64** | — | — | — | — | ✓ | ✓ trunc+zext32 | — | — | ✓ | ✓ | ✓ |
| **F16** | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | — | ✓ | ✓ |
| **F32** | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | — | ✓ |
| **F64** | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | — |

Float→int saturates and maps NaN to 0 (undefined in C, harmless). Any other pair is not a valid cast op and is rejected by the engine (failure mode in release builds not re-verified, `01 §12`); the backend never emits one.

### 4.7 Floating point

| Instruction | Bytes | Size | Notes |
|---|---|---|---|
| `FBIN32/64 op, d, l, r` (fadd fsub fmul fdiv) | `4C` (f32) / `4D` (f64) `[op:d] [l:r]` | 3 | binary |
| `FUNARY32/64 op, d, s` (fneg fabs fsqrt) | `4C/4D [op:d] [0:s]` | 3 | unary; **the source is the low nibble** of the second byte |

Division by zero yields ±inf/NaN, no traps. `fpow`, `FPowi*`, `FMathUnary*` and the `Float16` family are not emitted; `frem`, `fma`, `fceil`, `ffloor`, `ftrunc`, `fmin`/`fmax`, transcendental functions are library calls and `copysign` is expanded (`06 §4.9`).

### 4.8 Memory

| Instruction | Bytes | Size | Semantics |
|---|---|---|---|
| `LDRAW8/32/64/F32/F64 d, base, disp` | `64 [d:base] [ldk:lo4] sleb(disp >> 4)` | 4 for disp in [0, 1023] | `d = load<ldk>(base + disp)`; `ldk` = 0 (`u8`), 2 (`32`), 11 (`64`), 6 (`f32`), 7 (`f64`); `d` is an FR for `f32/f64`. A sign-extending 8-bit or 32-bit load is the zero-extending load plus `lsli`/`asri` by 56 / 32; a 16-bit load is two `LDRAW8` (byte at `disp` and `disp+1`), `lsli 8`, `or` (and a shift pair for `sextload`) |
| `STRAW8/32/64/F32/F64 s, base, disp` | `65 [s:base] [stk:lo4] sleb(disp >> 4)` | 4 | `store<stk>(base + disp, s)`; `stk` = 0, 2, 3, 6, 7. A 16-bit store is two `STRAW8` (low byte, then `lsri 8` and the high byte at `disp+1`) |
| `LDU64 d, slot` / `LDUF64` | `50 [d:ldk] uleb(slot)`, `ldk` = 11 (`64`) / 7 (`f64`) | 3 for slot < 128 | frame slot `slot*8`; spill reload |
| `STU64 s, slot` / `STUF64` | `51 [s:stk] uleb(slot)`, `stk` = 3 (`64`) / 7 (`f64`) | 3 | spill, outgoing stack argument |
| `LEA_FRAME d, disp` | `47 [10:d] u32(disp)` | 6 | `d = untypedMemBase + disp`, `0 ≤ disp < untypedMemSize`; no state point |
| `ALLOCA d, size, alignLog` | `47 [11:d] [size:alignLog]` | 3 | `d = shadow_alloc(size, 1 << alignLog)`; `alignLog` is 4..12 (alignment 16..4096); no state point. `04 §5.3` |
| `STACKSAVE d` | `47 [12:d]` | 2 | `d` = current shadow cursor, or 0 if the fiber has not allocated yet |
| `STACKRESTORE s` | `47 [13:s]` | 2 | free shadow allocations newer than the token in `s` (`04 §5.3`) |
| `LD_FCB d` | `47 [14:d]` | 2 | `d` = this fiber's FCB pointer; a run-time load, not a rewrite-time constant |
| `LEA_IMAGE d, scratch` | `80 [d:scratch] 00` | 3 | `LeaStatic` of field reference 0 (the data image, `03 §8.4`): `d = &image`; the instruction also overwrites `scratch` with the engine's "global base" value, so `scratch` is a second, dead definition (≠ `d`, ≠ `IRZ`, ≠ `IR_ACC`) |

Raw memory displacement rule (engine quirk Q5, `01 §12`): the displacement is a `uint32` in the engine (12-bit unsigned inline form, else a 32-bit long form), so only `0 <= disp <= UINT32_MAX` may be folded into `LDRAW`/`STRAW`; the backend materializes any other displacement with an `add`. Incoming stack arguments are read with `LDRAW64` from the tail register (`IR10` on AArch64, `IR7` on x86-64, `01 §3.5`) plus `8 * k`; the engine's `LoadTailParam` is not used. The frame slot index is a `u16` in the engine, so a frame has up to 65 535 untyped slots (E1, `13 §3.1`). A `LoadUntyped`/`StoreUntyped` slot is a `uleb`, not a fixed field.

### 4.9 Calls

All C calls (`call.c`, `call.c.indirect`) and function-pointer loads (`ld.fnptr`, `ld.native`) have no destination register, no method reference and no `Location` list: LLVM has already placed the arguments in the registers and stack slots of the host C ABI (`01 §3.5`), and the result stays in `IR1`/`IR2`/`FR0`/`FR1`.

| Instruction | Bytes | Size | Semantics |
|---|---|---|---|
| `CALL @name` (`call.c`) | `B7 uleb(nameOffset) uleb(stackWords)` | 1 + N + 1 (5 for N = 3, stackWords < 128) | direct call. `nameOffset` is a string-pool offset of the callee's linkage name, a padded `uleb` of N bytes; `stackWords` is the number of outgoing stack words **of this call** |
| `CALL_INDIRECT r` (`call.c.indirect`) | `B6 [r:0] uleb(stackWords)` | 3 | call the address in `r` (any integer register except `IRZ`, `IR_ACC` and the call's argument registers; LLVM guarantees it). A null target raises the catchable implicit `NoneValueException` |
| `LD_FNPTR d, @name` (`ld.fnptr`) | `46 [13:d] uleb(nameOffset)` (`46 Dd …`) | 2 + N | `d` = the trampoline address of a function of the image, or the resolver's value of a foreign symbol; a rewrite-time constant, not a state point; a function without a trampoline is a rewrite failure |
| `LD_FNPTR d, #i` (`ld.native`) | `46 [5:d] uleb(i)` (`46 5d …`) | 3 for i < 128 | `d` = entry *i* of the host ELF's native table; chosen when the function carries the attribute `cbc-native-idx` (`34`, `13 §4.5`); a call is `ld.native` + `call.c.indirect` |

* **Name operand.** N is the width of the padded `uleb` that names the callee: 3 bytes while every offset of the string-pool prefix stays below 2 MiB, 4 up to 256 MiB, 5 beyond; the AsmPrinter chooses the narrowest width that fits an upper bound of the pool prefix (`poolPrefixBound`), or `-cbc-name-operand-bytes=N` (1..5) forces it (test `name-operand-width.ll`). The placeholder is patched in place by the file writer once the pool is laid out (`CBCCompiledMethod::NameRelocs`), so the code size does not depend on the pool (`03`, `40`). The file writer's own prologue calls use the unpadded minimal `uleb`.
* **Resolution** happens in the rewriter (`ResolveCSymbol`): a callee that is an image function is entered directly; a foreign one is called through its address; an unresolved name is a rewrite failure (`unresolved C symbol '<name>'`). An exception that crosses a native frame is fatal (`01 §6`).
* **Stack words.** The count is per call. An indirect call, and a call that resolves to native code, are limited by the RT encoding to 4095 stack bytes (511 words); a larger count is a rewrite failure (`too many outgoing stack arguments for a native call`). A direct call to an image function has no such limit. The backend writes the count from the immediate after the register list of the `CALL` pseudo (`callStackWords`).
* **Vector count.** `call.c.indirect` and native `call.c` pass a vector-register count of 8 (an upper bound for `%al` of variadic x86-64 callees); the encoding carries no signature.
* **State points.** The end offset of every `CALL` and `CALL_INDIRECT` is recorded as a state point (`01 §5.1`); the exception regions of invokes cover exactly one call (`06 §9.5`).

### 4.10 Exceptions and checks

| Instruction | Bytes | Size | Semantics |
|---|---|---|---|
| `NULLCHECK` (`NullCheck IRZ`) | `47 80` | 2 | always throws `NoneValueException`: the C target's "raise marker exception", emitted for the call `__cbc_nullcheck` (`08`) |
| `Catch r` | `47 [5:r]` | 2 | `r = IR_ACC` (the engine exception object); **not emitted**: a landing pad reads `IR_ACC` directly |
| `Throw r` | `47 [6:r]` | 2 | rethrow an exception object; not emitted |
| `DivCheck r` | `47 [4:r]` | 2 | throws `ArithmeticException` when `r == 0`; not emitted (sanitizer mode only) |

### 4.11 Atomics (through record fields)

The atomic instructions address `obj + fieldOffset` where the offset comes from a field reference. The C target defines record types `$cbc:A8`, `$cbc:A16`, `$cbc:A32`, `$cbc:A64` (kind RECORD, one instance field `v` of type `I8`/`I16`/`I32`/`I64`), so the field offset is 0 and `obj` can be any raw pointer (`03 §8.4`). The field reference `f` is the index of `$cbc:A<w>.v` in the field-reference table (after the data-image field when the module has one: `Base = hasImage ? 1 : 0`; A8 = Base, A16 = Base+1, A32 = Base+2, A64 = Base+3).

| Instruction | Bytes | Semantics (all `seq_cst`) |
|---|---|---|
| `AtomicLoad d, p, @f` | `69 [d:p] uleb(f)` | `d = atomic_load(p)`, zero-extended |
| `AtomicStore s, p, @f` | `6A [s:p] uleb(f)` | `atomic_store(p, s)` |
| `CAS d, p, exp, new, @f` | `6B [d:p] [exp:new] uleb(f)` | `d = compare_exchange_strong(p, exp, new) ? 1 : 0`: **does not return the old value** |
| `Swap d, p, s, @f` | `6C [d:p] [s:0] uleb(f)` | `d = exchange(p, s)` |
| `AtomicFetch{Add,Sub,And,Or,Xor} d, p, s, @f` | `6D..71 [d:p] [s:0] uleb(f)` | `d = fetch_op(p, s)` |

### 4.12 Blob loading and the image prologue

`InitString ts, strOffset` → `49 uleb(strOffset) uleb(ts)` (**string offset first**; both operands are `uleb`). The file writer emits it, with `LoadStackRec d, ts` (`4E [d:0] uleb(ts)`: `d = &typedSlot[ts]`, the frame does not move, `01 §7`) and `call.c` to `memcpy` / `__cbc_apply_image_relocs` / `__cbc_apply_chain`, into the prologue of `__cbc_image_init` that copies the data-image blob (`03 §8`, `07`; `01 §9`). The prologue also uses `Mov64`, `Mov64i`, `BinaryImm64 add`, `LoadRawMemory`, `LeaStatic`, `ld.fnptr` and `call.c` with minimal (unpadded) `uleb` operands.

### 4.13 Miscellaneous

`GcPoint` (`3D`) and `Nop` (`4F`) are valid and not emitted. No `WidePrefix` is ever placed before a non-branch.

### 4.14 Encoded sizes of the backend's instructions

For size work (`39 §7`): bytes per `MachineInstr`, from the encoders above (the typical case is the one in the first column of §4.1–§4.12). `-cbc-print-opcode-stats=<file>` writes the count and total bytes of every opcode and a histogram of instruction sizes; `-cbc-print-instructions=<file>` writes every encoded instruction (an `F` line per method, a `B` line per block with its successors, an `I` line with size, opcode and operands).

| Size | Instructions |
|---|---|
| 2 | `MOV64rr`, `MOV64ri 0`, `FMOV64rr`, `RET`, `FRET`, `STACKSAVE`, `STACKRESTORE`, `LD_FCB`, `NULLCHECK` |
| 3 | `MOV64ri` (small), `JMP`, `Binary*`, `SCC*`, `Cast`, `FBIN`, `FUNARY`, `I2F`, `F2I`, `ALLOCA`, `LEA_IMAGE`, `CALL_INDIRECT`, `LDU/STU`, `ld.native`, `AtomicLoad/Store` |
| 4 | `BCC32/64`, `BinaryImm` (small), `LDRAW/STRAW` (disp < 1024), `CAS`, `AtomicFetch*`, `Swap` |
| 5 | `BCCF`, `CALL` (N = 3), `LD_FNPTR` (N = 3) |
| 6 | `FMOV32i`, `LEA_FRAME`, `JMP` wide |
| 7 | `BCC32/64` wide |
| 8 | `BCCF` wide, `BinaryImm` with a large constant (`AND` of a 33-bit mask) |
| 10 | `FMOV64i` |

## 5. Instructions the backend does not use, and why

Valid for C code, available, not emitted (candidates for size work, §11):

| Instruction(s) | Layout | Why not used |
|---|---|---|
| `BccImm32/64` (`10`/`11`) | `op [cc:l] sleb(imm) s16` / wide `13 op … s32`; compares `l` with the full 64-bit `imm` | the constant is materialized into a register and a `Bcc` follows; the immediate form needs a literal for a constant outside ±2047 (§8) |
| `SccImm32/64` (`42`/`43`) | `op [cc:d] [l:lo4] sleb(imm >> 4)` | as above |
| `Add32..LSL32`, `Add64..LSL64` (`1F..34`) | `op [d:r]`, `d = d op r` | 2-address short forms (add sub mul and or xor udiv urem lsr asr lsl); no post-RA compression pass exists, the encoder always writes the 3-address `Binary*` |
| `BinaryImm` for sub/or/xor/div | `37/38` as in §4.3 | not selected |
| `SBin8..64`, `SBinImm8..64` (`91..98`) | `op [op:d] [l:r]` / `op [op:d] [l:lo4] sleb(imm >> 4)` | saturating arithmetic is lowered with generic code |
| `BFX` (`1E`) | §4.5 | extensions are shift pairs |
| `Cast I32→I64` / `U32→I64` | `39 [6:4] [d:s]` / `39 [6:5] [d:s]` | extensions are shift pairs |
| `LoadTailParam` (`88`) | `88 [d:tail] [ldk:0] uleb(k)`, `d = load<ldk>(tail + 8k)` | incoming stack arguments are `LDRAW64` from the tail register |
| `LdStatic`/`StStatic` (`7B`/`84`) | `op [d:x] uleb(fref)` (the low nibble is ignored) | globals are addressed through the data image (`LEA_IMAGE` + raw accesses) |
| `StoreUntypedImm` (`52`) | `52 uleb(slot) sleb(imm)` | constants go through a register |
| `MovBP` (`1D`), `PrepareRecord`, `TodoDelete` | | derived-pointer and typed-slot GC bookkeeping |
| halfword accesses | `ldk` 1 (`u16`) / 5 (`s16`), `stk` 1 | 16-bit loads and stores are two byte accesses (§4.8) |
| `Float16`, `FMov16`, `FMov16i`, `Bcc16`, `Scc16`, `FMathUnary16`, `FRet16` (`AE..B3`, RegGroup 9) | half-precision forms of the float instructions | `f16` is soft-promoted |
| `FMathUnary32/64` (`8F`/`90`), `FPowi32/64` (`AC`/`AD`), `Float fpow` | | library calls |
| `CBinary*`, `CBinaryImm*` (`72..79`) | overflow-checked arithmetic, raises exceptions | not used by C |
| `Catch`, `Throw`, `DivCheck` | §4.10 | landing pads read `IR_ACC`; no sanitizer mode |
| `WidePrefix` before a non-branch | | harmless but misleading; never emitted |

Not meaningful for C (GC objects, generics, Cangjie dispatch, typed slots):

| Instruction(s) | Reason |
|---|---|
| `Ld`/`St`/`Lea`/`LdTyped`/`StTyped`/`LdDerived`/`StDerived`/`Ld/StGeneric`/`LeaGeneric`/`LeaBox`/`Copy*`/`CopyLocal*`/`CopyTypeSlot*`/`Index*`/`ConstIndexGeneric`/`AssignGeneric` | need typed field references and object/record/derived-pointer semantics; C memory is raw |
| `NewObj`/`NewArr*`/`Box*`/`Unbox*`/`InstanceOf*`/`TypeArg`/`TypeSize`/`TypeAlign`/`LoadTypeInfo*`/`TagGeneric`/`PayloadGeneric`/`New{None,Some}Generic`/`ZeroValGeneric`/`CheckedCast` | GC objects, type information and generics |
| `CallDirect`/`CallVirt`/`CallInterf`/`CallInterfGeneric`/`CallClosure*`/`CallCFunc`/`LeaCForeign`/`NewClosure*` | Cangjie dispatch, closures and foreign-function descriptors; C calls are `call.c`/`call.c.indirect` (§4.9) |
| `LoadArray`/`StoreArray`/`ArrayLength` | Cangjie arrays; index truncated to 32 bits |
| `Spawn`/`SpawnFuture` | Cangjie fibers (C threads are native, `14`) |
| `InitObj`, `ArrayIndexCheck` | `FATAL("not implemented")` in the rewriter |

## 6. Selection of branch forms

| Condition | Encoding chosen |
|---|---|
| integer `eq ne lt ge ult uge`, two registers | specialized `Bcc32xx`/`Bcc64xx` (4 bytes narrow); `BCC32` when both operands are `i32` (low 32 bits compared), else `BCC64` |
| integer `gt le ugt ule` | the same with swapped operands (`gt(a,b) = lt(b,a)`, `le = ge`, `ugt = ult`, `ule = uge`) |
| compare against a constant | the constant is materialized (`MOV64ri`, `IRZ` for 0) and a two-register `Bcc` follows; `BccImm` is not emitted |
| bit test (`z`/`nz`), `req`/`rne` | not emitted: the `and` is a separate instruction and the result is compared with `IRZ` |
| float `oeq`, `une`, `olt`, `oge`, `uge`, `ult` | generic `Bcc32`/`Bcc64` (`0E`/`0F`) with `cc` = `feq`, `fne`, `flt`, `fge`, `fnlt`, `fnge` (5 bytes narrow); `f32` operands select `0E`, `f64` `0F` |
| float `ogt`, `ole`, `ugt`, `ule` | swap operands: `ogt(a,b) = flt(b,a)`, `ole(a,b) = fge(b,a)`, `ugt(a,b) = fnge(b,a)`, `ule(a,b) = fnlt(b,a)` |
| float `one`, `ueq`, `ord`, `uno` | no single code: two `SCCF` and an `or` (`one = flt(a,b) \| flt(b,a)`; `uno = fne(a,a) \| fne(b,b)`), negated with `xor 1` for `ueq` and `ord`; the 0/1 flag is branched on with `Bcc64 ne, flag, IRZ` |
| `select` | a custom inserter builds a diamond of branches (`SELECT_GPR`, `SELECT_FPR`, `SELECT_FPR_I`); the engine has no conditional move |

The same `cc` mapping serves `SCC*` (`CBCISelDAGToDAG.cpp` `cbcMapCond`). `SETULT`/`SETUGE` on floats mean "unordered or less/greater-equal" (`fnge`/`fnlt`), on integers the unsigned compare.

## 7. Branch relaxation

The MC layer does not relax: `CBCAsmBackend` has no fixups and no relaxation (`applyFixup` is empty); branch displacements are resolved by `CBCAsmPrinter::runOnMachineFunction`, which encodes every instruction of a method first and then lays the method out:

* Every branch (`JMP`, `BCC32`, `BCC64`, `BCCF`) starts in its narrow form with a zero displacement. Narrow forms reach −32 768..32 767 bytes (`JMP`, `BCC32`, `BCC64`) or ±2^19 (generic `BCCF`, split `lo4` + `s16`).
* Up to 8 passes lay the blocks out and re-encode every branch whose displacement does not fit with a `WidePrefix` (`13`), one extra byte, and a 32-bit displacement field (`widenBranch`: `13`, the old bytes up to the displacement, four zero bytes). Widening a branch moves later targets, hence the iteration; a wide branch never narrows again. A narrow branch that still does not fit when the iteration stops (8 passes) is `report_fatal_error("CBC branch is out of range")`.
* The displacement is `target block start − end of the branch`. A block with no instructions starts where the next block starts; at the end of the method such a block starts at the last instruction, so a branch to it stays inside the method.
* Calls need no relaxation: their operands are name offsets patched by the file writer.

The same relaxation shows in the engine's rewrite: a branch whose RT displacement is outside ±2047 bytes is a literal-form `BCC*L` (§8), independent of the CBC-level width.

## 8. Rewriter expansion and literal-table cost model

The engine's rewriter (`src/cbc/isa_rewriter.cpp`, `src/cbc/emitter/`) turns each CBC instruction into internal RT instructions of 2–10 bytes; the interpreter's cost is roughly per RT instruction, so instruction count is the primary cost metric. The rewriter keeps a per-method literal table of at most 4 096 64-bit entries (`LIT_TABLE_SIZE`, `src/cbc/isa_rt.h`; `LiteralTableBuilder::MAX_SIZE`) **without deduplication** (`UseSymbol` has a TODO). Overflow is an assert in debug engines (`symbols.cpp`); the release behaviour is not re-verified (`01 §12` Q3) and may truncate the 12-bit index and silently corrupt the method. The backend does not count literals, hoist large immediates or split functions (`06 §12`); the one mitigation is that `CBCLowerGlobals` splits the stores of `__cbc_image_init` into several methods (`07 §5.1`). Per-instruction costs (the table is per use, assume no deduplication):

| Original instruction | RT expansion | Literals |
|---|---|---|
| `Mov64i` imm in [-8, 7] | `MOVI` | 0 |
| `Mov64i` imm in [-2048, 2047] | `BINI64I add d, IRZ, imm` | 0 |
| `Mov64i` other | `BINI64L add` | 1 |
| `BinaryImm*`, `SccImm*` imm in [-2048, 2047] | inline (`BINI*I`, `SCCI*I`) | 0 |
| `BinaryImm*`, `SccImm*` other | literal form (`BINI*L`, `SCCI*L`) | 1 |
| `BccImm*` | `BCCI*` with value and offset each inline (12-bit signed) or literal | 0–2 |
| `Bcc*` (all forms) with RT displacement outside [-2048, 2047] bytes | long form `BCC*L` | 1 |
| `Jump` | `JMP32` (always the 32-bit form) | 0 |
| `CallC` to an image function | `CALL_C_I` (literal: the callee's handle) | 1 |
| `CallC` to native code | `MovImm IR_ACC, address` (a literal) + `CALL_C_N` | 1 |
| `CallCIndirect` | `CALL_C_N` (register target, vector count 8, stack bytes) | 0 |
| `LoadFuncPtr`, `LoadNative` | `MovImm d, address` (an address never fits 12 bits) | 1 |
| `LdStatic`/`StStatic` | `LOAD_ADDR`/`STORE_ADDR` + literal | 1 |
| `LeaStatic` | `LOAD_ADDR lea` (1) + `MovImm base, globalBase` (1); on AArch64 a C method also gets `BFXZ` to strip the GC mark bit | 2 |
| `FMov32i`/`FMov64i` | inline immediate | 0 |
| `InitString` | `string.init` with the storage pointer inline (not re-verified) | 0 |
| `LoadRawMemory`/`StoreRawMemory` | `LOAD_REC`/`STORE_REC` for disp < 4096, else the long form with a 32-bit field | 0 |
| `LoadUntyped`/`StoreUntyped`/`StoreUntypedImm` | `LOAD_FRAME`/`STORE_FRAME` (frame offset signed 12 bits, else the long form with a 32-bit field); `StoreUntypedImm` picks the 1/2/4/8-byte immediate form | 0 |
| `LeaFrame` | frame `lea` of `untypedMemOffset + disp`, as for `LoadStackRec` | 0 |
| `Alloca` / `StackSave` / `StackRestore` / `LoadFCB` | one RT opcode each (`SHADOW_ALLOCA`, `SHADOW_SAVE`, `SHADOW_RESTORE`, `LOAD_FCB`) | 0 |
| `Binary*`, `Scc*`, `Cast`, `Float*`, `Mov64`, `FMov64`, `BFX`, atomics | one RT instruction (atomics: not re-verified) | 0 |

A method that uses `alloca`, `stacksave` or `stackrestore` must say so in its code header (`usesAlloca`); the rewriter aborts when a shadow instruction occurs in a method whose flag is 0 (`03 §8.1`).

## 9. Corrections to `cbc-engine/agents/isa_reference.md`

`isa_reference.md` carries only a banner saying it describes an older engine; its body is not corrected. The discrepancies below still hold (checked against `isa_opcodes.h`, `isa_parser.cpp`, `isa.h` and the interpreter):

| Topic | `isa_reference.md` says | Source and bytes say |
|---|---|---|
| Opcode numbers from `0x1F` on | e.g. `Add32 = 0x22`, `InitString = 0x4A`, `RegSymGroup = 0x47`, `RegGroup = 0x48`, `LoadRawMemory = 0x6C` (Appendix C) | `Add32 = 0x1F`, `InitString = 0x49`, `RegSymGroup = 0x46`, `RegGroup = 0x47`, `LoadRawMemory = 0x64` (§2) |
| `LoadTyped`/`StoreTyped`/`StoreTypedImm`, `LoadStatic`/`StoreStatic` at `0x4F`/`0x50`, `LoadField`/`StoreField`, `MemHead*`, MemSpace body opcodes | listed as instructions | Not in `ISA_OPCODES` (the static accesses are `LdStatic` `7B` / `StStatic` `84`); their parser functions are dead code. MemSpace parsing no longer exists |
| `Convert` | `Convert` | the instruction is `Cast` (`39`; `CheckedCast` `3A`), same four-nibble layout `[to:from][d:s]`, with `F16` pairs added (§3) |
| New instructions | absent | `Copy`, `CopyGeneric`, `Index`, `IndexGeneric`, `ConstIndexGeneric`, `ZeroValGeneric`, `FMathUnary16/32/64`, `SBin8..64`, `SBinImm8..64`, `Ld`/`St`/`Lea` families, `CopyLocal*`/`CopyTypeSlot*`, `FPowi32/64`, the `Float16` family, `TypeSize`/`TypeAlign`, `CallC`, `CallCIndirect`, `CallCFunc`, `LeaCForeign`; `RegSymGroup` `LoadNative`, `LoadFuncPtr`, `TypeSize`, `TypeAlign`; `RegGroup` `FRet16`, `LeaFrame`, `Alloca`, `StackSave`, `StackRestore`, `LoadFCB` |
| Calls | `CallDirect`/`CallVirt`/`CallInterf` with `Location` lists, calls through `RegSymGroup` selectors | C code calls with `CallC` (`B7`) and `CallCIndirect` (`B6`), no signature operand (§4.9); the Cangjie call opcodes are top-level (`99..9D`) |
| `Common::POW` | declared but aborts | implemented (wrapping, `PowWrapping`) |
| `SccImm64` | decodes as W32 | decodes as W64 (`SccImm<Width::W64>`) |
| `LoadRawMemory` negative offsets | "encodable and supported" | The displacement is a `uint32` (`Emitter::LoadRec`): a negative displacement addresses `base + 2^32 - abs(d)` |
| `InitString` operand order | `ts, offset` (`ts: uint16`) | wire order is `uleb(offset)` then `uleb(ts)` |
| `LoadStackRec` | `[r:0] u16` | `[r:0] uleb(ts)`, opcode `0x4E` |
| `LoadUntyped`/`StoreUntyped` slot, `StoreUntypedImm` | `u16` slot | `uleb(slot)`; `StoreUntypedImm` is `uleb(slot) sleb(imm)`; the engine uses the low 16 bits of the slot |
| `LoadAccessKind` 9 / `StoreAccessKind` 8 | `u16to64` (unused) / absent | `f16` / `f16` (§3) |
| 32-bit op results | "stores a 32-bit result" | the upper 32 bits are not defined (`01 §2.1`) |

## 10. Verified byte samples

Produced by the built `llc` (`llc -march=cbc -filetype=obj -cbc-print-instructions=<file> x.ll -o x.cbc`: the output is the `.cbc` image itself; the `.ins` file gives the size of every instruction), the code located in the image and decoded field by field against the tables of this document and the engine parser. The engine's own disassembler (`cbc-engine/tools/dis`) prints the same mnemonics, but its checked-in binary may predate the current opcode numbers; rebuild it from the current engine before comparing. No lit test checks encoded bytes: `mov-zero-reg.ll` and `name-operand-width.ll` check encoded sizes through `-cbc-print-instructions`; these samples are the material for a byte-level encoder test (§11).

Sample 1: x86-64, `@fp = global ptr @ext`, `i64 f(i64 a, i64 b, double d)`: `a < b ? (ext(a) + 5) << 3 : (*fp)((i64)(d + 1.0))` (image address, branch, calls, floats, raw load). Name operands are 3 bytes (`be 80 00` is offset 0x3E).

```
80 34 00                 LeaStatic d=IR3 scratch=IR4 fref 0          LEA_IMAGE
09 12 0f 00              Bcc64Ge l=IR1 r=IR2 delta=15                BCC64 cc=ge: skips the next block (5+4+4+2 bytes)
b7 be 80 00 00           call.c @ext, stack words 0                  CALL
38 c1 13 00              BinaryImm64 lsl d=IR1 l=IR1 imm=3           lo4 = 3, sleb(0)
38 01 18 02              BinaryImm64 add d=IR1 l=IR1 imm=40          lo4 = 8, sleb(2) = (2<<4)|8
47 11                    Ret64 IR1
1c 01 00 00 00 00 00 00 f0 3f   FMov64i FR1 = 1.0
4d 00 01                 Float64 fadd d=FR0 l=FR0 r=FR1
39 6a 10                 Cast to=I64(6) from=F64(10) d=IR1 s=FR0
64 23 b0 00              LoadRawMemory d=IR2 base=IR3 ldk=64(11) lo4=0 sleb(0)
b6 20 00                 call.c.indirect IR2, stack words 0
47 11                    Ret64 IR1
```

Sample 2: `__cbc_image_init` of the same module (`ld.fnptr`, a store of a function pointer into the data image):

```
80 12 00                 LeaStatic d=IR1 scratch=IR2 fref 0   (LEA_IMAGE)
46 d2 be 80 00           RegSymGroup sel 13 (LoadFuncPtr) d=IR2 @name(0x3E)   (ld.fnptr)
65 21 30 00              StoreRawMemory s=IR2 base=IR1 stk=64(3) lo4=0 sleb(0)
15 10                    Mov64 IR1, IRZ                         (mov 0)
47 11                    Ret64 IR1
```

Sample 3: a function with a local array, a dynamic `alloca`, an atomic, a 32-bit division and a call with two stack words (the code starts at file offset 0x83 of that image):

```
15 84  15 93  15 a2  15 b1     Mov64 IR8,IR4; IR9,IR3; IR10,IR2; IR11,IR1   (arguments into callee-saved registers)
47 a1 00 00 00 00              RegGroup LeaFrame d=IR1 disp=0                (lea.frame of the array)
b7 a6 80 00 00                 call.c @use, stack words 0
38 c1 b0 02                    BinaryImm64 lsl d=IR1 l=IR11 imm=32           (zero-extend the size: shl 32, shr 32)
38 a1 10 02                    BinaryImm64 lsr d=IR1 l=IR1 imm=32
38 01 1f 00                    BinaryImm64 add d=IR1 l=IR1 imm=15            (round up to 16)
38 31 10 ff ff ff ff 01        BinaryImm64 and d=IR1 l=IR1 imm=0x1FFFFFFF0   (sleb(0x1FFFFFFF) = ff ff ff ff 01)
47 b1 14                       RegGroup Alloca d=IR1 size=IR1 alignLog=4
b7 a6 80 00 00                 call.c @use
17 11 00                       Mov64i IR1, 1
6d 18 10 02                    AtomicFetchAdd d=IR1 p=IR8 s=IR1 field ref 2 ($cbc:A32.v)
40 41 a9                       Scc32 cc=ult(4) d=IR1 l=IR10 r=IR9
38 c2 90 02  38 b2 20 02       shl 32; asr 32 of IR9  -> IR2   (sign-extend the i32 operands)
38 c3 a0 02  38 b3 30 02       shl 32; asr 32 of IR10 -> IR3
36 62 32                       Binary64 sdiv(6) d=IR2 l=IR3 r=IR2
38 c2 20 02  38 b2 20 02       shl 32; asr 32 of IR2           (sign-extend the quotient)
36 01 21                       Binary64 add(0) d=IR1 l=IR2 r=IR1
51 13 00                       StoreUntyped s=IR1 stk=64(3) slot 0           (outgoing stack argument 0)
17 18 00   51 13 01            Mov64i IR1, 8; StoreUntyped slot 1
17 11 00  17 22 00  17 33 00  17 44 00  17 55 00  17 66 00     Mov64i IR1..IR6 = 1..6
b7 aa 80 00 02                 call.c @seven, stack words 2
47 11                          Ret64 IR1
```

Sample 4: `ld.native` (function attribute `"cbc-native-idx"="3"`) followed by an indirect call: `46 52 03` (`RegSymGroup` sel 5, d=IR2, index 3), `b6 20 00` (`call.c.indirect IR2, 0`).

## 11. Open items and potential improvements

* **Memory-operand short forms** (new engine opcodes, no semantic change): a 3-byte load/store form with a 4-bit scaled displacement would shrink 78 % of the 1.32 M load/store instructions of the CJMP engine by one byte (0.99 MiB); a short branch (displacement fits a signed byte: `jmp` 3 → 2, compare-and-branch 4 → 3, float 5 → 4) 77 % of the branches (0.49 MiB); small-immediate `add`/`and`/`or`/shift and `mov` forms 0.2 and 0.15 MiB (`39 §7.8`). Together about 1.5 MiB; each form is a new decoder opcode, the narrowing pass for branches would sit next to `widenBranch` (§7).
* **2-address forms** (`Add32..LSL64`, 2 bytes instead of 3 when `d == l` after register allocation): valid today, needs an encoder choice in `encodeCBCInst`; the number of eligible instructions is not measured.
* **Extensions through `Cast`/`BFX`.** `sext`/`zext` of 8/16/32-bit values are two `BinaryImm64` (8 bytes). `Cast I32→I64` / `U32→I64` (3 bytes) and `BFX` (4 bytes) are valid engine instructions (§5); not yet tried in the backend, a test per width is needed.
* **Halfword accesses.** 16-bit loads and stores are emulated with two byte accesses and shifts; the engine has `u16`/`s16`/`16` access kinds (§3). The reason for the emulation is not recorded (`39 §7.9`); re-check alignment and the interpreter's handling before switching.
* **Literal budget.** No literal counting or function splitting (§8); a method with more than 4 096 literal uses fails in the engine. The cost table of §8 is the basis of a counter in `CBCAsmPrinter`; release-build behaviour of the overflow is not re-verified.
* **Compare-and-branch against immediates** (`BccImm`, `SccImm`) are valid but unused; they only pay when the constant fits 12 bits (§8), otherwise they cost a literal.
* **Disassembler.** `decodeCBCInst` decodes only `Mov64`, `Mov64i` and `Ret64`; the backend has no round-trip or byte-level test of the other encodings (`05-llvm-core-changes.md`).
* **Byte-level encoder test.** Compile the samples of §10 (or reduced IR) with `llc -filetype=obj` and compare the code bytes against golden hex; today only sizes are checked.
