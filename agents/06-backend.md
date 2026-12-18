# 06 — `llvm/lib/Target/CBC`: The Backend

This document specifies the code generator in `llvm/lib/Target/CBC`: target and subtarget, registers, instruction selection (including how floating point, division, high multiplication and the bit operations are selected), calling-convention lowering, frame lowering, the AsmPrinter that encodes methods and hands them to the file writer, the pass pipeline, and the tests that guard it. It does not specify the instruction encodings (`02-isa-encoding.md`), the `.cbc` file layout (`03-cbc-file-format.md`), the IR passes in detail (`07-ir-passes.md`, `08-exceptions-and-sjlj.md`), clang (`09-clang.md`), the link (`24-lld-integration.md`) or the engine side of calls (`cbc-engine/agents/c2_calls.md`).

Related: 01 §3 (calls are the host C ABI), 02 §4 (encodings), 03 (file format), 04 §5, §9 (frames, calling conventions), 05 (changes outside the target), 07 (IR passes), 08 (exceptions), 01 §3.5 (the C2 call contract), 28 (AArch64 flavour).

The backend is a conventional SelectionDAG backend for a 64-bit register machine with two register files and three unconventional parts:

* **Engine-managed frames.** There is no prologue or epilogue. The engine allocates and zeroes the untyped memory block of the frame, saves the callee-saved registers and frees dynamic allocations on return (§7).
* **Whole-image output.** The AsmPrinter does not emit assembly or an ELF object. It encodes each method's bytes itself, and at the end of the module one writer call lays out the whole `.cbc` image (§9).
* **Hand-written selection and encoding.** `CBCInstrInfo.td` declares instructions and their assembly strings only; there are no TableGen selection patterns and no TableGen encodings. `CBCISelDAGToDAG.cpp` selects every node by hand (§4.3) and `MCTargetDesc/CBCEncoding.cpp` encodes by hand (variable-length, LEB128 operands).

Models that the design follows: RISC-V (register-file shape, the `irz` zero register), WebAssembly (module-level emission, LEB operands), SPIR-V (a target that is not an assembler).

## 1. File inventory

```
llvm/lib/Target/CBC/
  CBC.td                      top level: includes, `generic` processor, AsmWriter
  CBCRegisterInfo.td          registers and the two register classes (§3)
  CBCCallingConv.td           CC_CBC_X64, CC_CBC_A64, RetCC_CBC_X64, RetCC_CBC_A64 (§6.1)
  CBCInstrInfo.td             the instructions (§4.12); no patterns
  CBC.h                       pass factories and initializers
  CBCTargetMachine.{h,cpp}    CBCTargetMachine, CBCMachineFunctionInfo, CBCPassConfig (§11),
                              CBCRemoveIdentityMoves, CBCNameAnonFunctions, CBCStripThreadLocalAddress
  CBCSubtarget.{h,cpp}        flavour predicates, tail register, libm libcall table (§2)
  CBCISelLowering.{h,cpp}     CBCTargetLowering: operation actions, calls, returns, custom inserter (§4, §6)
  CBCISelDAGToDAG.cpp         CBCDAGToDAGISel: the hand-written Select() (§4.3)
  CBCFrameLowering.{h,cpp}    empty prologue/epilogue, spill slots (§7)
  CBCRegisterInfo.{h,cpp}     callee-saved sets, reserved registers, frame index elimination
  CBCInstrInfo.{h,cpp}        copies, spills, branch analysis (§8)
  CBCAsmPrinter.cpp           per-method encoding, branch widening, state points, exception regions (§9)
  CBCFileWriter.{h,cpp}       buildCBCFile: the whole-image writer (§9.1, `03-cbc-file-format.md`)
  CBCTargetObjectFile.{h,cpp} text section is the CBC section
  CBCTargetTransformInfo.{h,cpp}  (§13)
  IR passes (07, 08):         CBCRejectUnsupportedIR.cpp, CBCUnsupported.{h,cpp} (classifier),
                              CBCNativeTable.cpp, CBCLowerGlobals.cpp, CBCLowerEH.cpp,
                              CBCLowerSjLj.cpp, CBCSynthesizeEntry.cpp
  MCTargetDesc/               CBCEncoding.{h,cpp} (the encoder), CBCOpcodes.h (ISA opcode enums, mirror of the
                              engine's isa.h), CBCMCCodeEmitter.cpp, CBCAsmBackend.cpp, CBCAsmInfo.*,
                              CBCInstPrinter.*, CBCMCTargetDesc.*
  AsmParser/CBCAsmParser.cpp, Disassembler/CBCDisassembler.cpp, TargetInfo/CBCTargetInfo.*  (§14)
```

There is no module analysis, no module builder, no streamer subclass, no `CBCMachineFunctionInfo.{h,cpp}` of its own, no `CBCSelectionDAGInfo` (memcpy/memset thresholds are LLVM's defaults), no `IntrinsicsCBC.td` and no MIR peephole, literal-budget or frame-verifier pass; plans that name them are not implemented (§12, §17).

## 2. Targets, subtarget and target machine

* The target registers as `cbc`. It is selected by the object format `Triple::CBC`, which `CBCTargetMachine` forces on the machine triple (`makeCBCMachineTriple`): the host architecture, OS and ABI are kept (they decide the data layout), the object format becomes CBC so that the AsmPrinter does not pick ELF. Accepted sources: the host triples that `clang -fcbc` produces (`isCBCHostX86_64`, `isCBCHostAArch64`, see `05-llvm-core-changes.md` and `26-cbc-as-native-flavor.md`), plain `x86_64`/`aarch64` triples, and the private `cbc_x86_64-*` / `cbc_aarch64-*` triples that the tests use. Anything else is `report_fatal_error("unsupported CBC host flavour (supported: x86_64, aarch64)")`.
* **One flavour per module.** `CBCSubtarget::isX86_64()` / `isAArch64()` decide the calling convention, the tail register and the callee-saved set. The CPU is `generic` only and there are no subtarget features. The backend itself is OS-neutral (the Android flavour is AArch64 plus the Bionic-safe runtime, `28`).

| Constant | x86-64 (System V) | AArch64 (AAPCS64) |
|---|---|---|
| integer argument registers | `IR1..IR6` | `IR1..IR8` |
| float argument registers | `FR0..FR7` | `FR0..FR7` |
| tail register (`getTailReg`) | `IR7` | `IR10` |
| `sret` pointer | first integer argument (`IR1`) | `IR9` (= `x8`) |
| result registers | `IR1, IR2`, `FR0, FR1` | `IR1, IR2`, `FR0..FR3` |
| callee-saved | `IR8..IR13`, `FR8..FR15` | `IR11..IR13`, `FR8..FR15` |

* `CBCTargetMachine`: `CodeGenTargetMachineImpl`; the code model is `Small`, the relocation model `Static`; `getObjFileLowering()` is `CBCTargetObjectFile` (the text section is the CBC section, `llvm/include/llvm/MC/MCSectionCBC.h`). It carries two result slots that `CBCAsmPrinter::emitEndOfAsmFile` fills for the link: `Exports` (the methods that get a host trampoline, `25`) and `Map` (the data of the `-Map` link map, `24`).
* `CBCMachineFunctionInfo` holds `MaxOutgoingSlots` (the number of outgoing stack-argument slots the function writes, §6.3) and `DemotedSRet` (set when the function takes a hidden `sret` pointer; written in `LowerFormalArguments` and not read anywhere yet).
* `registerPassBuilderCallbacks` adds the Level 2 classifier `CBCNativeClassifyPass` at the pipeline start of the new pass manager (clang's pre-link pipeline and lld's), so the native/bytecode decision is made before any inliner runs (`31 §4`). `CBCTTIImpl::areInlineCompatible` keeps `"cbc-mode"="native"` functions from being inlined into or out of bytecode functions (`31 §5.2`).
* `CBCSubtarget::initLibcallLoweringInfo` fills the runtime-libcall table for the libm functions that remain libcalls: `ceil floor trunc round nearbyint rint fmod fmin fmax fma` (both widths) and `__fixsfti`/`__fixdfti`. The CBC triple is not in LLVM's default libcall set, so a libcall without an entry here has no implementation.

### 2.1 Hidden options

All options are `cl::Hidden`; defaults are the shipped behaviour.

| Option | Default | Effect | Guard |
|---|---|---|---|
| `-cbc-ret-no-fill` | true | `RET`/`FRET` name the registers that carry the result and nothing else is zeroed; `=false` zero-fills the unused result registers (§6.4) | `ret-no-fill.ll` |
| `-cbc-mov-zero-reg` | true | `mov d, 0` is encoded as `mov d, irz` (2 bytes instead of 3) | `mov-zero-reg.ll` |
| `-cbc-name-operand-bytes=N` | 0 | width (1..5; 3, 4 or 5 used) of the padded ULEB that `call.c`/`ld.fnptr` use for the callee name; 0 = narrowest that fits the image (§9.2) | `name-operand-width.ll` |
| `-cbc-fold-constants` | true | `CBCLowerGlobals` gives local/hidden `unnamed_addr` constants with equal initializers one copy (`07 §3`) | `fold-constants.ll` |
| `-cbc-image-chain` | true | pointers of the data image are fixed up by a chain the loader walks (`44` option E) | `image-chain.ll` |
| `-cbc-init-group-targets` | false | order the stores of `__cbc_image_init` by target function so one `ld.fnptr` serves several slots | none |
| `-cbc-print-globals=<file>` | off | one line per global placed in the data image | `fold-constants.ll` |
| `-cbc-print-instructions=<file>` | off | per method an `F` line, per block a `B` line with successors, per instruction an `I` line with encoded size, MIR opcode and operands (before final displacement patching) | several tests |
| `-cbc-print-opcode-stats=<file>` | off | count and encoded bytes per opcode, histogram of instruction sizes, how often each callee name is referenced (used by the size work, `39`) | none |

Link-level options (`--cbc-short-names`, `--icf`, ...) are module flags set by lld and read by the AsmPrinter (`24`, `40`, `45`).

## 3. Registers (`CBCRegisterInfo.td`)

* `IRZ` (encoding 0), `IR1..IR13`, `IRACC` (14); `FR0..FR15`. Classes: `GPR = [i64, i32]` over `IR1..IR13, IRACC` (14 registers, in that order: volatile first); `FPR = [f64, f32]` over `FR0..FR15`. There is no zero-register class and no call-target class.
* `IRZ` and `IRACC` are reserved (`getReservedRegs`). `IRZ` belongs to no class; it appears as a physical-register operand of compares, branches and selects against 0 and as the source of `mov d, irz`. `IRACC` is never allocated because the engine writes it behind the compiler's back (the exception object at delivery); the backend reads it only through `getExceptionPointerRegister` (`08`). `getExceptionSelectorRegister` is `IR12`.
* `i32` values live in the same 64-bit registers as `i64`; bits 63..32 of an `i32` are undefined. `trunc`, `anyext`, `AssertSext/Zext` and `freeze` select to `MOV64rr` (removed again when both operands end up in one register, §11.1). Spill size is 64 bits for both classes (one untyped slot, §7).
* Callee-saved sets are per flavour (`CBCRegisterInfo::getCalleeSavedRegs`): x86-64 `IR8..IR13` and `FR8..FR15`; AArch64 `IR11..IR13` and `FR8..FR15` (`IR8..IR10` are argument, `sret` and tail registers there). The one call-preserved mask (`getCallPreservedMask`, per flavour) preserves exactly these plus `IRZ`; every call therefore clobbers all volatile registers including the tail register.
* The AsmPrinter derives the method's `IMask`/`FMask` from the registers the code mentions (§9.4); the engine saves and restores exactly those.

## 4. Instruction selection

### 4.1 Legal types

* Legal: `i32`, `i64` (GPR), `f32`, `f64` (FPR). Booleans are `ZeroOrOneBooleanContent`; `getSetCCResultType` is `i64`.
* `i1`, `i8`, `i16` are promoted by the generic type legalizer; `i128` is split into `i64` parts. `setMaxDivRemBitWidthSupported(64)` and `setMaxLargeFPConvertBitWidthSupported(64)` make the IR-level expansion passes remove division and floating-point conversions wider than 64 bits, because compiler-rt is linked as IR before instruction selection and a libcall that only ISel introduces could not be resolved. `SHL_PARTS/SRL_PARTS/SRA_PARTS` are Custom (`expandShiftParts`).
* Not legal and not produced for bytecode: `f80`, `f128`, `ppcf128` (`CBCRejectUnsupportedIR` fails the compile if code that computes with them stayed bytecode; `long double` is `double` in clang's CBC target, `09`) and `half`/`bfloat` operations: a function that contains one is classified native by Level 2 (`CBCUnsupported.cpp`, `31 §3.1`).
* Vectors: none legal. Types are scalarized by the legalizer, and at `-O3` the vectorizers produce no vector code (checked on a simple loop: no `<N x ...>` types in the optimized IR).

### 4.2 Operation actions (`CBCTargetLowering` constructor)

Where a node is left at the default action and has no case in `Select()`, instruction selection ends with `CBC cannot select: <node>` (a fatal error, `GenCrashDiag=false`). Every node below that reaches `Select()` has a case there.

| Group | Nodes (types) | Action | Selected as |
|---|---|---|---|
| ALU | `ADD` (i32, i64), `SUB AND OR XOR MUL SHL SRL SRA` | Legal | `*32rr/ri`, `*64rr/ri` (§4.4) |
| Division | `SDIV UDIV SREM UREM` (i32, i64) | Legal | widened `*64rr` (§4.7); `isIntDivCheap` is true, so the DAG combiner never builds a magic-multiply sequence |
| Wide multiply | `UMUL_LOHI SMUL_LOHI` | Legal | schoolbook in `Select` (§4.7) |
| High multiply | `MULHU MULHS` (default action, Legal) | handled in `Select` | schoolbook (§4.7) |
| Bit operations | `CTPOP CTLZ CTTZ CTLZ_ZERO_POISON CTTZ_ZERO_POISON BSWAP BITREVERSE ROTL ROTR FSHL FSHR` (i32, i64) | Expand | shifts/masks/`or`/`mul` sequences of the generic expander (§4.8) |
| Extension | `SIGN_EXTEND_INREG`, `SIGN_EXTEND`, `ZERO_EXTEND` (default Legal), `ANY_EXTEND`, `TRUNCATE` | handled in `Select` | `shl`+`sra`/`srl`, or `MOV64rr` (§4.4) |
| Compare, branch | `SETCC`, `BR_CC`, `SELECT_CC` (i32, i64, f32, f64) | Legal | `SCC*`, `BCC*`, `SELECT_*` pseudos (§4.6) |
| | `BRCOND`, `SELECT` | Expand | → `BR_CC`, → `SELECT_CC` |
| | `BR_JT`, `BRIND` | never reach ISel: clang marks every function `no-jump-tables` (CBC mode) and `IndirectBrExpandPass` removes `indirectbr` | — |
| Constants | `Constant`, `ConstantFP`, `UNDEF`, `POISON` | Legal | `MOV64ri` (`mov d, irz` for 0), `FMOV32i/64i` raw bits; `UNDEF`/`POISON` are 0 |
| Addresses | `GlobalAddress` (i64) | Custom | a **function** (or an alias of one, resolved to the aliasee): `LD_FNPTR`; data never reaches ISel (`CBCLowerGlobals`), a stray data address or an offset is a fatal error |
| | `ExternalSymbol` | — | libcall target: `CALL` by name |
| | `FrameIndex` | — | `LEA_FRAME` (§7) |
| Dynamic stack | `DYNAMIC_STACKALLOC`, `STACKSAVE`, `STACKRESTORE` | Custom | `ALLOCA d, size, alignLog` (log 4 for alignment ≤ 16, else log2 up to 4096), `STACKSAVE`, `STACKRESTORE`; not frame objects (§7) |
| | `FRAMEADDR` | Custom | constant 0 |
| Memory | `LOAD`/`STORE` of i32 i64 f32 f64 | Legal | raw loads/stores (§4.5) |
| | extending loads from i8/i16 into i32/i64, truncating stores to i8/i16 | Legal | §4.5 |
| | `f64→f32`, `f64/f32→f16` truncating stores, `f32/f16→f64` extending loads | Expand | `FP_ROUND`/`FP_EXTEND` plus a plain store/load |
| Atomics | `ATOMIC_LOAD/STORE`, `SWAP`, `LOAD_ADD/SUB/AND/OR/XOR` (i8..i64) | selected in `Select` | `ATOMIC_LD/ST/XCHG/FADD/FSUB/FAND/FOR/FXOR_<w>` (§4.10) |
| | `ATOMIC_CMP_SWAP_WITH_SUCCESS` (i8..i64) | Legal | `ATOMIC_CMP_SWAP_LOOP_<w>` pseudo (§4.10) |

Floating point (`f32`, `f64`):

| Nodes | Action | Selected as |
|---|---|---|
| `FADD FSUB FMUL FDIV` | Legal | `FBIN32/64` with op 0..3 |
| `FNEG FABS FSQRT` | Legal | `FUNARY32/64` with op 5, 6, 7 |
| `FP_EXTEND`, `FP_ROUND`, `SINT_TO_FP`, `UINT_TO_FP`, `FP_TO_SINT`, `FP_TO_UINT`, `BITCAST` int↔fp | default Legal, in `Select` | `CVT_FF/IF/FI`, `I2F`, `F2I` (§4.9) |
| `FREM FMA FMINNUM FMAXNUM FCEIL FFLOOR FTRUNC FROUND FNEARBYINT FRINT` | LibCall | `fmod fma fmin fmax ceil floor trunc round nearbyint rint` (`f` suffix for `f32`) |
| `FSIN FCOS FTAN FASIN FACOS FATAN FATAN2 FSINH FCOSH FTANH FPOW FPOWI FEXP FEXP2 FEXP10 FLOG FLOG2 FLOG10 FLDEXP FCBRT` | LibCall | libm calls (these nodes also appear without `-ffast-math`, e.g. `pow` with a constant exponent) |
| `FCOPYSIGN`, `SELECT` | Expand | `F2I`/`I2F` with integer `and`/`or`; `SELECT_CC` |
| `ConstantFP` | Legal | `FMOV32i`/`FMOV64i` raw bits |

Other nodes keep LLVM's defaults: `llvm.trap` expands to a call of `abort`; `MEMCPY/MEMMOVE/MEMSET` are inlined for small constant sizes with LLVM's default store limits and otherwise become calls of `memcpy`/`memmove`/`memset`; `UADDO`, `USUBO`, `SADDO`, `SMULO`, `ABS`, `SMIN`..., saturating arithmetic and the `*_CARRY` nodes use the generic expansions; `VASTART`/`VAARG`/`VACOPY` are removed by `ExpandVariadics` before ISel (`05`). Empty inline asm (a compiler barrier) is dropped; any other inline asm is `CBC does not support inline assembly` (and `CBCRejectUnsupportedIR`/Level 2 normally catch it earlier).

### 4.3 The hand-written `Select()`

`CBCDAGToDAGISel::Select` is one `switch` over `N->getOpcode()`; `CBCGenDAGISel.inc` is included but contains no patterns. Nodes that are already machine nodes, copies, registers, labels, `lifetime`/`pseudo_probe` markers and `EH_LABEL` pass through. `CALLSEQ_START/END` are dropped (there is no call frame, §6.3). `AssertAlign`/`AssertNoFPClass` are replaced by their operand.

### 4.4 Integer arithmetic, constants and extension

* `ADD SUB AND OR XOR MUL SHL SRL SRA` select to the `32` form for `i32` results and the `64` form otherwise. The immediate forms (`addi`, `andi`, `muli`, `lsli`, `lsri`, `asri`) exist for `ADD AND MUL SHL SRL SRA` with a constant right operand (and `ADD` with a constant left one); `SUB`, `OR`, `XOR` always use register forms, and `sub x, C` is canonicalized to `add x, -C` by the DAG combiner. Any 64-bit immediate is encodable (signed LEB128); values outside [-2048, 2047] cost an engine literal (§12).
* `Constant` is `MOV64ri` (the upper half of an `i32` is don't-care); `MOV64ri 0` encodes as `mov d, irz` (`-cbc-mov-zero-reg`).
* Extensions are shift pairs, not `BFX`/`Convert`: `SIGN_EXTEND_INREG` from width `w` is `lsli 64-w; asri 64-w`; `ZERO_EXTEND`/`SIGN_EXTEND` from a type narrower than 64 bits is `lsli; lsri/asri`. An extension whose input is already as wide as the output, `ANY_EXTEND`, `TRUNCATE`, `AssertSext/Zext` and `FREEZE` are one `MOV64rr`/`FMOV64rr`.
* Zero extension of narrow loads costs nothing: a combine (`CBCTargetLowering::PerformDAGCombine`) rewrites every any-extending `i8`/`i16` load into a zero-extending one (the byte-load instruction and the two-byte sequence of §4.5 zero the upper bits), so the DAG knows the value is zero-extended, also across basic blocks, and later `and 0xff` masks fold away (`load-zext-known.ll`; it removed 24 000 masks in the CJMP engine image, `35`).

### 4.5 Memory access

* Raw access has the form `[base + disp]` with `0 <= disp < 2^32` and no index register (`isLegalAddressingMode` says so; the engine truncates the displacement to `uint32`). `cbcSelectAddr` folds chains of constant `ADD`/`ADD64ri` into the displacement as long as the sum stays in range; anything else is computed into a register. A frame object address is `LEA_FRAME` (§7); `(add FI, c)` folds `c` into the displacement of the access.
* Loads: `i8`, `i1` → `LDRAW8` (zero-extending); `i32` → `LDRAW32` (zero-extending); `i64` → `LDRAW64`; `f32` → `LDRAWF32`; `f64` → `LDRAWF64`. A sign-extending `i8` or `i32→i64` load is the raw load followed by `lsli`/`asri`. An `f32` load that feeds an `f64` use appends `CVT_F32_F64`.
* **There is no 16-bit raw access.** An `i16` load is two `LDRAW8` (displacements `d` and `d+1`, the second via `addi 1` when `d+1` would leave the range), the high byte `lsli 8`, and an `or`; a sign-extending one adds `lsli 48; asri 48`. An `i16` store is `STRAW8` of the value and `STRAW8` of `value >> 8`. `allowsMisalignedMemoryAccesses` returns true for all scalar types so that an unaligned `i16` stays one `SEXTLOAD` for the legalizer instead of being split into byte loads whose sign is lost. Guard: `load-zext-known.ll` (the halfword part).
* Stores: `i8`/`i1` → `STRAW8`; `i32` → `STRAW32`; `i64` → `STRAW64`; `f32` → `STRAWF32`; `f64` → `STRAWF64`. Truncating float stores are legalized to `FP_ROUND` plus a store first (`c/fptrunc-store.c`).
* The stack-argument and spill accesses (`STU64`, `LDU64`, `STUF64`, `LDUF64`, untyped-slot operands) are never produced from IR loads and stores (§6, §7, §8).

### 4.6 Compares, branches and `select`

Condition codes (the encodings are in `02 §3`):

| ISD condition | Code | Notes |
|---|---|---|
| integer `EQ NE LT GE ULT UGE` | 0..5 | `GT LE UGT ULE` swap the operands and reuse 2, 3, 4, 5 |
| `SETOEQ` | 8 `feq` | |
| `SETUNE` | 9 `fne` | `!(l == r)`, true if either operand is NaN |
| `SETOLT` | 10 `flt` | `SETOGT` is `flt` with swapped operands |
| `SETUGE` | 11 `fnlt` | `SETULE` swapped |
| `SETOGE` | 12 `fge` | `SETOLE` swapped |
| `SETULT` | 13 `fnge` | `SETUGT` swapped |
| `SETONE`, `SETUEQ` | two compares | `flt(l,r) or flt(r,l)` (`SETONE`) or its negation (`SETUEQ`) |
| `SETO`, `SETUO` | two compares | `fne(l,l) or fne(r,r)` is `SETUO`; `SETO` is its negation |

The plain `SETLT`/`SETGT`/... forms that appear on floats (both sides known not NaN) map to the ordered codes. The two-compare cases build 0/1 values with `SCCF`, combine them with `OR64rr`, negate with `XOR64rr 1`, and then branch/select on the result being non-zero. There is no other fallback: an unmappable condition is `CBC unsupported compare`.

* `BR_CC`: integer compares select `BCC32` (both operands `i32`) or `BCC64`; narrower or mixed operands are first extended to 64 bits (`cbcExtendToI64`, sign- or zero-extending to match the condition, constants materialized with the right extension, 0 as `irz`); float compares select `BCCF` with an `f32` flag. A branch condition that needs two compares branches on `BCC64 ne flag, irz`. `BCC32` encodes opcodes `00..05`, `BCC64` `06..0B` (codes 0..5), `BCCF` the generic form `0E` (f32) / `0F` (f64) with `[cc:l] [r:dlo]` and a split displacement (`02 §6`).
* `SETCC` selects `SCC32`/`SCC64` (integers) or `SCCF` (floats), result `i64` 0 or 1.
* `SELECT_CC` selects the pseudos `SELECT_GPR` (integer result, any compare), `SELECT_FPR` (float result, float compare) and `SELECT_FPR_I` (float result, integer compare; also used for a two-compare condition). An integer select on a float predicate first materializes the flag with `SCCF`. `EmitInstrWithCustomInserter` expands each into a diamond: the compare branches to a block that moves the true value, the fall-through block moves the false value, and a `PHI` joins them (`MOV64rr` or `FMOV64rr` by result class; `BCC32`/`BCC64`/`BCCF` by compare). There is no branch-free arithmetic form: the interpreter has no misprediction penalty, so the diamond is as cheap.
* Calls that take stack arguments computed by a `select` rely on the order fixed in §6.3 (`c/call-stack-select.c`).

### 4.7 Division, remainder and high multiplication

* `SDIV UDIV SREM UREM` select to `SDIV64rr`, `UDIV64rr`, `SREM64rr`, `UREM64rr` (`Binary64` ops 6, 8, 7, 9, `02 §4.3`) for `i32` and `i64`. Because `Binary32` leaves bits 63..32 undefined, both operands are first widened to a clean 64-bit value with the signedness of the operation (`lsli`/`asri` for signed, `lsli`/`lsri` for unsigned; a constant is materialized with `MOV64ri` already sign- or zero-extended). There is no immediate form and no combined div-rem (`SDIVREM`/`UDIVREM` are split by the legalizer). Division by zero is the engine's own trap; no check is emitted. `SDIV32rr`... exist in the instruction table and the encoder but `Select` does not use them.
* **No libcall.** None of `__divdi3`, `__udivdi3`, `__moddi3`, `__umoddi3`, `__multi3` is referenced for 64-bit and narrower arithmetic: the operations are single bytecode instructions. Wider divisions are expanded in IR (§4.1).
* `isIntDivCheap` returns true for `i32` and `i64`, which stops the DAG combiner from replacing a division by a constant with a magic-number multiply: that expansion assumes defined upper bits and is wrong for 32-bit values here, and one `sdiv` instruction is cheaper in an interpreter anyway.
* `MULHU` and `MULHS` of 32-bit width multiply the extended operands in 64 bits and shift right by 32. The 64-bit forms use the 32×32 schoolbook product: split both operands into 32-bit halves (`andi 0xFFFFFFFF`, `lsri 32`), four `MUL64rr`, add the carries (`mid = hi(p00) + lo(p01) + lo(p10)`; `hi = p11 + hi(p01) + hi(p10) + hi(mid)`). `MULHS` subtracts the sign correction `(a >> 63 & b) + (b >> 63 & a)` from the unsigned result. `UMUL_LOHI`/`SMUL_LOHI` use the same sequence for the high half and one `MUL64rr` for the low half. The sequence is selected in `Select`, after the legalizer, so `MULHS` and `MULHU` are deliberately not marked Expand (the generic expander would not see an expansion that is done in `Select`). In practice they arise from 64×64→128 products, for example the time-point arithmetic of libc++ `<chrono>`.

### 4.8 Bit operations and rotates

`CTPOP`, `CTLZ`, `CTTZ` (and the `_ZERO_POISON` forms), `BSWAP`, `BITREVERSE`, `ROTL`, `ROTR`, `FSHL`, `FSHR` are Expand for `i32` and `i64`. `FSHL`/`FSHR` must be expanded too: libc++ writes a rotate as a funnel shift of a value with itself, which becomes `ROTR`, which expands to `FSHR`; leaving `FSHR` Legal would fail one node later. The generic expansions use only operations that `Select` handles:

* `CTLZ`/`CTTZ`: shift/mask/compare/select sequences (`expandCTLZ`, `expandCTTZ`). The defined-at-zero forms are the ones libc++ uses (`std::countl_zero(0ul)` is 64); the `_ZERO_POISON` forms are expanded as well so a later optimization that sets the flag still lowers.
* `CTPOP`: the SWAR sequence; it multiplies by `0x0101010101010101`, which is one engine literal per population count.
* `ROTL`/`ROTR`/`FSHL`/`FSHR`: `(x >> n) | (x << (64-n))` with the shift amounts masked as the ISA does (6 bits for `W64`); constant amounts use `lsri`/`lsli`.
* `BSWAP`/`BITREVERSE`: shift and mask sequences.

`i8` and `i16` are promoted to `i32` before the expander runs, so no actions exist for them. No CBC opcode and no helper call exists for any of these, deliberately: a libcall would cost a literal at every use (a hashed lookup, a `std::sort`).

### 4.9 Floating point

* `FADD FSUB FMUL FDIV` select to `FBIN32`/`FBIN64` (`Float32`/`Float64` ops 0, 1, 2, 3); `FNEG FABS FSQRT` to `FUNARY32/64` (ops 5, 6, 7; the source is the low nibble; `fneg` is an exact sign flip). `FMOV64rr` is the register move.
* `BITCAST` between an integer and a float type is `I2F` / `F2I` (`Float64` ops 8, 9: a raw 64-bit copy between the files). For `i32`/`f32` the low 32 bits are the IEEE word and the upper half is undefined, consistent with the `i32` convention. The stack-argument path of calls (§6.3) and `FCOPYSIGN` (bit operations on the integer side) use it.
* `FP_EXTEND` and `FP_ROUND` are `CVT_FF`; `SINT_TO_FP`/`UINT_TO_FP` and `FP_TO_SINT`/`FP_TO_UINT` are `CVT_IF`/`CVT_FI` with the `ConvertType` codes `I32=4 U32=5 I64=6 U64=7 F32=9 F64=10` (an integer of 32 bits or less uses the `32` codes; narrower integers are first promoted to `i32`). `CVT_F32_F64` is the form used by the widening `f32` load. There is no `F16` path; half is native (§4.1).
* `FREM FMA FMINNUM FMAXNUM` and the rounding and transcendental nodes are libm calls (§4.2); nothing is emitted for `FSIN`/`FCOS` (`8A`/`8B` exist in the ISA but are unused).
* `ConstantFP` is `FMOV64i`/`FMOV32i` with the raw bits.
* The return of a float result is `FRET` (§6.4); a float argument beyond `FR7` goes through the stack by `F2I` (§6.3).
* The `Float*` and compare encodings are `02 §4.1–§4.7`.

### 4.10 Atomics

The engine's atomics are sequentially consistent operations on the fields `$cbc:A8/A16/A32/A64.v`; the width is carried by the field reference (index 0..3, shifted by one when a data image occupies field 0), not by the opcode. `MaxAtomicSizeInBitsSupported` is 64, so wider atomics become libcalls in `AtomicExpand`. `shouldExpandAtomicRMWInIR` keeps `xchg add sub and or xor` as hardware operations and expands everything else (`nand`, `min`, `max`, `umin`, `umax`, floating point, wrap) to a `cmpxchg` loop. A `cmpxchg` is selected as the pseudo `ATOMIC_CMP_SWAP_LOOP_<w>`, because the engine's `cas` returns only a success flag: the custom inserter expands it into a strong loop (`cas`; on success the old value is the expected one; on failure reload and compare under the width mask; retry if the loaded value equals the expected one, else fail with the loaded value). The loop uses a dedicated loop block so that the function entry never becomes a loop header. A `fence` has no opcode: `CBCLowerGlobals` rewrites it to a sequentially consistent `fetch_add 0` on a dummy word of the image (`07 §3`). `getExtendForAtomicCmpSwapArg` is zero extension.

### 4.11 Dynamic stack and compiler-known callees

`alloca` with a non-constant size, `stacksave`/`stackrestore` and `FRAMEADDR` are in §4.2. Three callees are recognized by name in `LowerCall` and never become calls (§6.6).

### 4.12 The MIR instruction set (`CBCInstrInfo.td`)

All instructions are `CBCInst` (no patterns, no encodings). Names:

| Group | Instructions |
|---|---|
| moves | `MOV64rr`, `MOV64ri`, `FMOV64rr`, `FMOV32i`, `FMOV64i` |
| integer ALU | `{ADD,SUB,AND,OR,XOR,MUL,SHL,SRL,SRA}{32,64}rr`; `{ADD,AND,MUL,SHL,SRL,SRA}{32,64}ri`; `{SDIV,SREM,UDIV,UREM}{32,64}rr` |
| float | `FBIN32/64`, `FUNARY32/64`, `I2F`, `F2I`, `CVT_IF`, `CVT_FI`, `CVT_FF`, `CVT_F32_F64` |
| compare, branch | `SCC32`, `SCC64`, `SCCF`; `BCC32`, `BCC64`, `BCCF`; `JMP`; pseudos `SELECT_GPR`, `SELECT_FPR`, `SELECT_FPR_I` |
| raw memory | `LDRAW8/32/64`, `LDRAWF32/F64`; `STRAW8/32/64`, `STRAWF32/F64` |
| frame | `LEA_FRAME`, `STU64`, `LDU64`, `STUF64`, `LDUF64` (untyped slots), `ALLOCA`, `STACKSAVE`, `STACKRESTORE` |
| image, calls | `LEA_IMAGE` (two defs: address and a dead base-reference register), `LD_FNPTR`, `CALL`, `CALL_INDIRECT`, `RET`, `FRET` |
| engine state | `LD_FCB`, `NULLCHECK` |
| atomics | `ATOMIC_{LD,ST,CAS,XCHG,FADD,FSUB,FAND,FOR,FXOR,CMP_SWAP_LOOP}_{8,16,32,64}` |

`LEA_IMAGE` has two outputs because the engine requires the base-reference register of `lea.s` to differ from the destination: two defs of one instruction always receive different registers, and the clobber is visible to the register allocator (unlike a reserved register). It is the only instruction flagged `isReMaterializable`/`isAsCheapAsAMove`. `LD_FNPTR` names its function (a `TargetGlobalAddress`), or the native-table index through an attribute (§6.6), and is encoded by the AsmPrinter (§9.2); `CALL`/`CALL_INDIRECT` are encoded there as well.

## 5. Callee names and method lookup

A CBC call names its callee; it carries no signature (`call.c @name, stackWords`, `ld.fnptr d, @name`; `01 §5`). The engine resolves the name when the image is loaded, per call site on first rewrite. Consequences the backend relies on:

* **Every function needs a name.** `CBCNameAnonFunctions` (the first IR pass) names unnamed functions `__unnamed_fn` (the symbol table makes it unique); MergeFunctions creates such private copies of interposable functions. Guard: `unnamed-functions.ll`.
* **Every callee must exist.** A name that `call.c`/`ld.fnptr` refers to must be a method of the image, a symbol of the product's native part (reached by `ld.native`, §6.6) or a symbol the host process provides. If it is none of them, lld reports `CBC: undefined symbol: <demangled name>` under `--no-undefined`/`-z defs`; otherwise the engine fails at the first execution of the referencing method with `unresolved C symbol '<name>'` (`cbc-stdlib-tests/standalone`: "unresolved C symbol is named"). A body that an optimization drops while a call remains is therefore found at link or first run, not as a signature mismatch.
* **No signature terms.** All methods carry one shared signature term (`FUNCTIONAL(0 params, I64)`), so a call and its definition cannot disagree on parameter or return kinds (`01 §3.5`).
* **Names are unique per image.** Aliases (Itanium complete-object constructors/destructors are aliases of the base ones) are resolved to the aliasee when they are called or taken by address (`LowerCall`, `LowerOperation`). The entry and data types are named `$cbc.ex:Entry.<hash>` / `$cbc.ex:Data.<hash>` by the writer (`03`); with `--cbc-short-names` local methods get `.xxx` tokens (`40`).
* **State points need no per-point data.** Every call is a state point; the writer records liveness rows only for methods with typed slots (§9.5), and the engine accepts the absence for all others (`42`).

Diagnosing a lookup failure: disassemble or print the method list (`cbc-print-instructions`, the `-Map` link map), check that the name is present once, and check that the referencing function was not classified native (`32`). The acceptance programs for this area are `cxx/map.cpp` (a local lambda of `__tree::__emplace_unique`), `cxx/runtime_error.cpp` (a libc++abi constructor extracted from the archive) and `cxx/catch_base.cpp` (throw of a polymorphic class caught by base reference; copy constructor, destructor, typeinfo).

## 6. Calling convention lowering

The contract is the host C ABI of the flavour, set up by LLVM itself; the engine only passes registers and stack words through (`01 §3.5`, `01 §3`, engine `c2_calls.md`). Everything below is what the code does today.

### 6.1 `CBCCallingConv.td` and the custom handlers

Both flavours: `byval` first (`CCPassByVal<8, 8>`), then `i128` halves, then scalars.

* `CC_CBC_X64`: integer/pointer arguments in `IR1..IR6`, then 8-byte stack slots; `f32`/`f64` in `FR0..FR7`, then stack slots. `sret` is an ordinary first integer argument.
* `CC_CBC_A64`: `sret` in `IR9`; integers in `IR1..IR8`; floats in `FR0..FR7`; stack slots as above.
* `RetCC_CBC_X64`: `IR1, IR2` / `FR0, FR1`. `RetCC_CBC_A64`: `IR1, IR2` / `FR0..FR3` (homogeneous float aggregates of up to four members).
* `i1/i8/i16` arguments are promoted to `i32` by the generic type legalizer; there is no promote rule in the tables.
* `CC_CBC_Int128_X64` / `CC_CBC_Int128_A64` (custom, in `CBCISelLowering.cpp`): an `__int128` arrives as two `i64` parts (`isSplit`/`isSplitEnd`). System V: two consecutive registers when two remain, otherwise both halves on the stack at 16-byte alignment and the remaining registers stay free for later arguments. AAPCS64: an even/odd register pair (one register is skipped to align), otherwise the stack at 16-byte alignment with every remaining integer register marked used.
* `CC_CBC_Block_A64`: an AAPCS64 composite that arrives as an array of scalars (`functionArgumentNeedsConsecutiveRegisters`: any array type on AArch64), that is a homogeneous floating-point aggregate or up to 16 bytes of integers: all members in consecutive registers of their class (an integer composite aligned to 16 starts at an even register), otherwise the whole block on the stack with the class's registers used up. The members of a `float` block keep their memory layout on the stack, two to an 8-byte slot; `LowerCall` assembles the shared slot (`lo | hi << 32`, via `F2I`) and `LowerFormalArguments` splits it again.
* x86-64 `{float, float}`: clang passes it as one `<2 x float>`; CBC has no vectors, so `getRegisterTypeForCallingConv` maps `v2f32` to one `f64` register that holds both floats (`getNumRegistersForCallingConv` is 1).
* Stack slots are untyped slots `0..K-1` of the caller's frame, 8 bytes each; 16-byte aligned values start at an even slot.

Results that do not fit the result registers are demoted to a hidden `sret` pointer by the generic `CanLowerReturn` check (`CheckReturn` against the flavour's `RetCC`).

### 6.2 `LowerFormalArguments`

* Register arguments: `CopyFromReg` of a virtual register that is a live-in of the assigned physical register.
* Stack arguments: the tail register (`IR7`, `IR10` on AArch64) is a live-in copied **once** into a virtual register in the entry block (reading the physical register at each use breaks as soon as ISel splits the entry block into select diamonds). Argument `k` is `LDRAW64 tail, 8k` (raw memory through the caller's slot area), with `trunc`/`bitcast` for `i32`/`f32`/`f64` and a `>> 32` for the upper `float` of a shared slot. The loads hang off the entry chain; because the tail value sits in a virtual register, a later call that clobbers the tail register does not matter.
* `byval` parameters: the incoming value is the address `tail + offset`. The aggregate is not copied again: the incoming stack arguments are the caller's outgoing slots, which are dead after the call, so the callee may modify them in place.
* `sret` demotion is recorded in `CBCMachineFunctionInfo::DemotedSRet`.
* No signature is recorded: the method definition's signature term is the shared one (§5).

### 6.3 `LowerCall`

1. Classify the callee (§6.6): a `GlobalAddress` (aliases resolved), an `ExternalSymbol` (a libcall, by name), a function with `cbc-native-idx` (indirect through the native table), or any other value (indirect). Every indirect call in the IR reaches ISel unchanged; its target is a CBC function's descriptor/trampoline address or a native function's address, both produced by `ld.fnptr`/`ld.native` or by data.
2. Assign arguments with the flavour's `CC_CBC_*`.
3. **Stack arguments first, then register arguments.** Each stack word is stored with `STU64 vreg, slot` (an immediate slot index, not a frame index; floats go through `F2I`, an `i32` is zero-extended, two `float`s of a shared slot are combined into one word). `MaxOutgoingSlots` is raised to cover them. The register copies are emitted afterwards and glued to the call: stack words computed in between would be expanded by a custom inserter into several blocks and leave argument registers live across blocks (machine verifier: undefined physical register). Guard: `c/call-stack-select.c`.
4. `byval`: copied word by word from the source address into consecutive slots (`LDRAW64`/`STU64`); the last partial word is assembled from 4/2/1-byte zero-extending loads so nothing past the object is read. Guards: `aggregates-x64.ll`, `c/byval.c`.
5. Emit `CALL` (direct) or `CALL_INDIRECT` (target in a register). The operand list is `[callee or target, number of argument registers, those registers..., outgoing stack words, register mask, chain, glue]`; `AdjustInstrPostInstrSelection` turns the argument registers into implicit uses and adds implicit defs of every result register (`IR1 IR2 FR0..FR3`). There is one call-preserved mask for every call (§3); no `CALLSEQ_START/END` code and no per-call stack adjustment (the slots are part of the frame, §7).
6. Results: `CopyFromReg` in the order of the result types: integers `IR1`, `IR2`; floats `FR0`, `FR1` (and `FR2`, `FR3` on AArch64).
7. Variadic calls, including floating-point variadic arguments, are normal calls: the host ABI places unnamed arguments like named ones. `al` needs no code; the engine's native-call adapter sets it (`13 §4.4`, E7). `ExpandVariadics` (lowering mode, with the CBC flavour's `va_list` layout) has rewritten the variadic *callee* side before ISel (`05`).
8. `isTailCall` is always false.

### 6.4 `LowerReturn`

The results are copied to the registers of `RetCC_CBC_*`, then the machine node `RET` (integer or void) or `FRET` (first result in `FR0`) is built with the numbers of the registers that carry the result as operands; `AdjustInstrPostInstrSelection` makes them implicit uses and removes the instruction's default `Uses` (`IR1, IR2` / `FR0, FR1`). The result registers that carry nothing are not touched (`-cbc-ret-no-fill`, default on; with `=false` the unused result registers are zero-filled instead: `IR1`/`IR2` for an integer or void return, `FR0..FR1(3)` for a float return). Mixed results such as `{double, long}` or an AArch64 homogeneous aggregate list every register. The encodings are fixed: `RET` is `45 11` (`ret.w64 ir1`) and `FRET` is `45 30` (`fret.w64 fr0`); the engine reads only the registers the function wrote. `RET`'s explicit register list exists for the register allocator's liveness, not for the encoding.

A function whose only result is a float must return with `FRET`, not `RET`: `RET` would use `IR1`, which the function never defines, and the machine verifier rejects it (`libcxx/src/string.cpp` `as_float_helper` is the regression case). Guards: `ret-no-fill.ll`, `c/fadd.c`, `cxx/string.cpp` (`stof`).

### 6.5 Aggregates and the host ABI

* clang coerces and splits aggregates according to the host ABI (`09 §3`; `21`), so `byval` appears for x86-64 MEMORY-class aggregates, `i128`/`[N x i64]`/`[N x float]` blocks appear on AArch64, and `sret` for large results. The backend only places them (§6.1).
* `x86-64` and `AArch64` conventions are covered by `aggregates-x64.ll`, `aarch64-abi.ll`, `aarch64-aggregates.ll`; end-to-end parity of every call direction between native code and CBC for about forty signatures is `cbc-stdlib-tests/abi-parity` (`01 §5.3`).

### 6.6 Compiler-known callees and the native table

`LowerCall` recognizes three callees by name; they are runtime helper declarations, not LLVM intrinsics (no `llvm.cbc.*` intrinsics exist):

| Callee | Selected to | Notes |
|---|---|---|
| `__cbc_fcb` | `LD_FCB` | this fiber's control block (`08 §2`); the runtime declares `__cbc_fcb` |
| `__cbc_nullcheck` | `NULLCHECK` (`nullcheck irz`) | raises the marker exception; selected in `__cbc_raise`'s own frame so a region that covers the call does not catch it |
| `__cbc_image_base` | `LEA_IMAGE` | address of the data image (`lea.s d, base, @image`); introduced by `CBCLowerGlobals` |

A function carrying the attribute `cbc-native-idx="i"` (set by `CBCNativeTable`, `34`) is a symbol of the product's native part: its address is `ld.native d, #i` (the AsmPrinter encodes `LD_FNPTR` of such a function this way), and a call is `ld.native` followed by `call.c.indirect`. `CBCNativeTable` numbers the used native symbols sorted by name and records them as `!cbc.natives`.

### 6.7 State points

`CALL` and `CALL_INDIRECT` are the only state points: the AsmPrinter records the offset of the next instruction (§9.5).

## 7. Frame lowering (`CBCFrameLowering`)

* `emitPrologue`, `emitEpilogue`, `spillCalleeSavedRegisters` and `restoreCalleeSavedRegisters` are empty; there is no frame pointer (`hasFP` false). The engine allocates and zeroes the frame's untyped memory block, saves the registers named by the method's masks, and frees `alloca` memory on return and on unwind (`04 §5`).
* **Two kinds of frame objects.** Ordinary objects (static allocas, byval copies, `sret` buffers, variadic buffers) live in the untyped memory block and are addressed by `LEA_FRAME`: `CBCRegisterInfo::eliminateFrameIndex` sets the displacement to `StackSize + object offset`. An object aligned above 16 is enlarged by `align - 1` bytes and given alignment 16; `Select` re-aligns its address with `addi` + `andi`. Register-allocator **spill slots** are moved to `TargetStackID::NoAlloc` by `processFunctionBeforeFrameFinalized`, which numbers them `MaxOutgoingSlots, MaxOutgoingSlots+1, …` (a 16-byte spill takes two) and the frame-index operand of `STU64/LDU64/STUF64/LDUF64` becomes that slot number. Exceeding 65 535 slots is a fatal error (the `u16` operand of the `st.u`/`ld.u` instructions). Outgoing stack arguments are slots `0..MaxOutgoingSlots-1`, written directly with `STU64` (§6.3), and are not part of `untypedMemSize`.
* The frame size is the stack size rounded to 16 (`TargetFrameLowering` alignment 16); the AsmPrinter checks that it is a multiple of 16 and writes it as `untypedMemSize`. `usesAlloca` is 1 when the function contains `ALLOCA`, `STACKSAVE` or `STACKRESTORE`. Dynamic `alloca` is lowered before any variable-sized object exists, so `hasVarSizedObjects()` stays false and fixed objects do not move when `alloca` runs.
* `hasReservedCallFrame` is true; `eliminateCallFramePseudoInstr` erases the pseudos.

Guard: `frame-mem.ll` (`untypedmem`, `lea.frame`, no shadow-stack setup for a function without frame objects).

## 8. `CBCInstrInfo`

| Hook | Behaviour |
|---|---|
| `copyPhysReg` | GPR→GPR `MOV64rr`; FPR→FPR `FMOV64rr`; GPR→FPR `I2F`; FPR→GPR `F2I` |
| `storeRegToStackSlot` / `loadRegFromStackSlot` | GPR `STU64`/`LDU64`, FPR `STUF64`/`LDUF64` (raw 64 bits, so an `f32` payload survives); the frame index is a spill slot (§7) |
| `analyzeBranch`, `insertBranch`, `removeBranch` | `BCC32`, `BCC64` (condition vector `[opcode, cc, l, r]`), `BCCF` (`[BCCF, cc, l, r, f32]`) and `JMP`; no indirect branches |
| not implemented | `reverseBranchCondition`, `isBranchOffsetInRange` (branch widening is done by the AsmPrinter, §9.3), `getInstSizeInBytes`, `expandPostRAPseudo` (the custom inserter expands every pseudo before register allocation), commutation, `isCopyInstr` for `MOV64rr` |

Only `LEA_IMAGE` is flagged rematerializable and as cheap as a move; constants (`MOV64ri`, `FMOV*i`) and `LD_FNPTR` are not (§17).

## 9. AsmPrinter and the file writer

### 9.1 Emission model

`CBCAsmPrinter::runOnMachineFunction` does not print: for object output it encodes the method into a `CBCCompiledMethod` (code bytes, name relocations, state points, exception regions, frame header values) and appends it to a list. `emitEndOfAsmFile` collects the module-level inputs (named metadata `cbc.image` with the data-image size, blob and relocations, `cbc.image.chain`, `cbc.natives`, `cbc.aotDeps`; module flags `cbc-wrap`, `cbc-short-names`, `cbc-icf`), calls `buildCBCFile` (`CBCFileWriter.cpp`) once and emits the resulting bytes as the contents of the CBC text section. The writer lays out the string pool, term table, types, methods, the data image and its initialization prologue (`__cbc_image_init`, `07 §3`), the export table and the link map data; the format is `03-cbc-file-format.md`. Object emission requires a method named `main` (the entry synthesized by `CBCSynthesizeEntry` is `__cbc_entry`, written as `main`), unless the module is a wrap/library image (`cbc-wrap`, then `__cbc_lib_start` is the first method).

Text output (`llc -S`) is a debugging listing: the tablegen assembly strings, `//CBC method <name>` and `//cbc-frame untypedmem=N usesalloca=U irmask=M` comments, `call.c <name>` as a comment. It does not support instructions with a basic-block operand (branches) or `ld.fnptr`; use `-filetype=obj` with `-cbc-print-instructions` to inspect a function with control flow.

### 9.2 Encoding

* An `MCInst` is built from each machine instruction (explicit operands only) and encoded by `encodeCBCInst`; three kinds are encoded in the AsmPrinter because they need the module: atomics (the field reference depends on whether a data image exists), `CALL`/`CALL_INDIRECT`, and `LD_FNPTR`.
* `call.c @name, stackWords` is `CallC`, the callee name as a **padded ULEB** placeholder, then the stack-word count; `call.c.indirect reg, stackWords` is `CallCIndirect`; `ld.fnptr d, @name` is `RegSymGroup` selector 13; `ld.native d, #i` is `RegSymGroup` selector 5 with the table index. The placeholder is `NameBytes` wide (3, 4 or 5 bytes: string-pool offsets below 2 MiB, 256 MiB, or 32 GiB) and is patched in place by the writer once the pool is laid out, so the code size does not depend on the pool. The width is derived from an upper bound of the pool prefix that holds every referenced name (`poolPrefixBound`), or forced by `-cbc-name-operand-bytes` (§2.1). Encoding tables are `02 §4`.
* `MOV64ri 0` is `mov d, irz` (§4.4). `JMP` and the integer branches reserve their displacement bytes; `BCCF` uses the generic split form.

### 9.3 Branch widening

Every function is laid out, then branches are checked: a narrow branch has an `s16` displacement (`s20` split for the generic float form); a branch that does not fit is re-encoded with the `0x13` wide prefix and an `s32` displacement. Widening repeats (up to eight rounds) until nothing grows, then the displacements are patched, `target start − instruction end`. A block without instructions starts where the next block does (a branch to a trailing empty block lands on the last instruction). There is no relaxation in the MC layer and no `BranchRelaxation` pass (§14).

### 9.4 Method header values

* `UntypedSlots` = max(`MaxOutgoingSlots`, highest `STU/LDU` slot + 1); `UntypedMemSize`; `UsesAlloca`; `MaxCalleeStackArgs` = `MaxOutgoingSlots`.
* `IMask` bit `r − IR8` for the callee-saved integer registers the method mentions (`IR8..IR13` on x86-64, `IR11..IR13` on AArch64 where `IR8..IR10` are volatile); `FMask` bit `r − FR8` for `FR8..FR15`. A register counts when it appears in any operand.
* `TypedSlots`: only `__cbc_image_init` has typed slots (for `InitString`).

### 9.5 State points and exception regions

* Each `CALL`/`CALL_INDIRECT` is a state point at the offset of the following instruction. The writer emits one empty liveness row (`{offset, 0, 0, 0}`) per state point **only for a method with typed slots**; every other method omits the map and the engine treats absence as empty rows (`42`). There is no GC liveness analysis: C and C++ have no managed roots.
* **Exception regions.** For each basic block that has a landing-pad successor, one region covers just the block's last call, `[call begin, call end)`, with the pad's start offset as its target. The engine takes the first match and rejects overlapping ranges, so one region over the whole function would send every throw to the last pad. How pads are built (`__cbc_eh_landing`, `__cbc_eh_select`, `__cbc_eh_resume`) is `08 §5.1`–`§4.3`; the pass is `CBCLowerEH`.

### 9.6 Name and export bookkeeping

The AsmPrinter marks a method default-visibility (externally visible, N2C-stub candidate), address-taken (`hasAddressTaken` or the attribute `cbc-addr-taken`), force-exported (attribute `cbc-export`, native input code references it) and variadic. The writer returns the export list for the host trampoline table (`25`) and the link map (`24`); `--cbc-short-names` and `--icf` act in the writer (`40`, `45`).

## 10. Relocatable output for separate compilation

Separate compilation (a relocatable object per translation unit, `LEA_IMAGEOF`, padded fixups and ELF relocations for pool indices) is deferred; its design is in `10-linker-and-runtime.md` (phase 2). None of it exists in the backend: every module is one whole image (§9.1).

## 11. Pass pipeline (`CBCPassConfig`)

New pass manager, pipeline start: `CBCNativeClassifyPass` (Level 2 classifier, `31 §4`).

Legacy code-generation pipeline (`CBCPassConfig::addIRPasses`, in this order, then LLVM's standard IR codegen passes):

1. `CBCNameAnonFunctions` (§5)
2. `CBCRejectUnsupportedIR`: hard gate for `fp80`/`fp128` computation, non-empty inline asm, `llvm.x86.*`/`llvm.aarch64.neon.*`/`sve.*` intrinsics; shares one predicate with the Level 2 classifier (`CBCUnsupported.cpp`)
3. `ExpandVariadics` (lowering mode), `IndirectBrExpandPass`
4. `CBCLowerEH` (`08 §5`)
5. `CBCStripThreadLocalAddress` when emulated TLS is on: every access to a `thread_local` becomes `__emutls_get_address(&__emutls_v.<name>)`, so no thread-local variable reaches the data image
6. `CBCNativeTable` (`34`)
7. `CBCLowerGlobals` (`07 §3`): the data image; must run after every pass that creates globals
8. `AtomicExpandPass` (after `CBCLowerGlobals` so the `fence` rewrite is visible)
9. `CBCSynthesizeEntry` (`07 §4`): entry method, constructors, argc/argv
10. `CBCLowerSjLj` (`08 §8`)
11. `TargetPassConfig::addIRPasses` (including `CodeGenPrepare`)

Machine level: `CBCDAGToDAGISel` (the only instruction selector; no GlobalISel), LLVM's default register allocation and scheduling, and one pass at `addPreEmitPass`:

### 11.1 `CBCRemoveIdentityMoves`

Selection turns truncations, extensions and freezes into real `MOV64rr`/`FMOV64rr`, and the coalescer then gives both operands one register. LLVM deletes identity moves only when they are `COPY`s, so this pass deletes every `MOV64rr`/`FMOV64rr` whose operands are the same register after allocation: two bytes of bytecode that do nothing. Guard: `identity-moves.ll`.

There is no MIR peephole, literal-budget or frame-verifier pass (§12, §15).

## 12. Literal budget (not implemented)

The engine's rewriter keeps a per-method literal table of 4 096 entries; an immediate outside [-2048, 2047], a branch farther than 2 047 bytes of RT code, and similar operands consume a literal, and an overflow is a debug-only assert in the engine (`01 §12` Q3, cost table `02 §8`; not re-verified against the current engine). The backend does not count literals, does not hoist large immediates and does not split functions. The only mitigation in the tree is in `CBCLowerGlobals`: the stores of `__cbc_image_init` are split into several methods every 1 000 function-pointer or out-of-range stores (`FnPtrCap`, derived from the 4 095-entry table; see `07 §5.1`). Automatic splitting of other huge functions is open (§17).

## 13. `CBCTargetTransformInfo`

Only two hooks differ from LLVM's `BasicTTIImpl`:

* `getUnrollingPreferences`: a loop that contains a real call (a call that is lowered to a call, or any indirect call) is not unrolled (threshold 0, no partial/runtime unrolling), because call-heavy loops were fully unrolled into outliers of 10–40×; call-free kernels get milder settings than O3's (threshold 150, boost 200%, partial threshold 30, upper-bound unrolling, no runtime unrolling).
* `areInlineCompatible`: `"cbc-mode"="native"` functions never inline into bytecode functions or the reverse (`31 §5.2`).

All other cost hooks are the defaults; no vector registers are reported, so the vectorizers produce nothing (§4.1).

## 14. MC layer

* **Encoder.** `CBCEncoding.cpp` encodes every MC opcode the selector emits (`encodeCBCInst`) with the opcode enums of `CBCOpcodes.h` (a mirror of the engine's `isa.h`). `cbcEncodeReg` maps registers to nibbles (`IRZ`=0, `IR1..IR13`=1..13, `IRACC`=14; `FR0..FR15`=0..15). `CBCMCCodeEmitter` is a wrapper. Formats and byte layouts: `02 §1`, `§4`.
* **Asm backend.** `CBCAsmBackend` applies no fixups, relaxes nothing and writes no nops; the bytes of the image are not produced through the MC object writer but emitted as raw bytes of the CBC section at the end of the module (§9.1).
* **Printer.** `CBCInstPrinter` prints the tablegen assembly strings (`mov.W64`, `add.w64`, `fbin.w64`, `cvt.fi`, `ld.raw.mem.64`, `st.frame`, `call.c`, `ret.W64`...), lower-case with `.w32`/`.w64` suffixes, destination first.
* **Parser and disassembler.** Both are minimal: `CBCAsmParser` accepts `mov.W64` and `ret.W64`; `CBCDisassembler` decodes `mov`, `movi` and `ret`. There is no full-opcode disassembler in the tree; `-cbc-print-instructions` and the link map are the inspection tools (`27` discusses the intended `llvm-objdump` support).

## 15. Correctness checks and limits

* Fatal diagnostics in the backend: `CBC cannot select: <node>`; `CBC unsupported compare`; `CBC does not support inline assembly`; `CBC data addresses must be lowered before instruction selection` and `CBC function address offsets are not implemented yet` (a stray data address or an offset on a function address); `CBC alloca alignment must be a power of two up to 4096`; `CBC function needs more than 65535 untyped slots`; `CBC frame object offset is negative`; `CBC untyped memory size is not a multiple of 16`; `CBC branch is out of range` (cannot happen after widening); `CBC object emission requires a function named main`; `CBC call is missing its callee`.
* `-verify-machineinstrs` is used by the lit tests where noted; `CBCTargetMachine` does not claim the machine verifier clean.
* Limits: a function that returns a value in registers beyond `IR1, IR2, FR0, FR1` (AArch64: `FR0..FR3`) is demoted to `sret`; call arguments are unlimited (stack slots); untyped slots 65 535; branch displacement unlimited after widening; a function's literal count is unchecked (§12).

## 16. Tests

### 16.1 `llvm/test/CodeGen/CBC` (lit; 13 tests, all pass) and `llvm/test/Transforms/ExpandVariadics/cbc-aarch64.ll`

| Test | What it guards |
|---|---|
| `aarch64-abi.ll` | argument registers, tail register and callee-saved masks per flavour (x86-64 vs AArch64) |
| `aarch64-aggregates.ll` | AAPCS64 blocks: `[2 x i64]` in two registers, HFAs, stack placement |
| `aggregates-x64.ll` | `__int128` in consecutive registers or on the stack, `byval` copied into outgoing slots, `byval` parameter as the address `tail + 0` |
| `frame-mem.ll` | `untypedmem`/`usesalloca` header values, `lea.frame`, nothing emitted for functions without frame objects |
| `identity-moves.ll` | `CBCRemoveIdentityMoves` (§11.1) |
| `load-zext-known.ll` | zero-extending load combine; two-byte halfword load sequence (§4.4, §4.5) |
| `mov-zero-reg.ll` | `-cbc-mov-zero-reg` (§4.4) |
| `name-operand-width.ll` | width of the callee-name operand (§9.2) |
| `ret-no-fill.ll` | `-cbc-ret-no-fill` (§6.4) |
| `unnamed-functions.ll` | `CBCNameAnonFunctions` (§5) |
| `fold-constants.ll`, `image-chain.ll`, `poison-initializer.ll` | data-image tests of `CBCLowerGlobals` (`07 §3`) |

Run: `build-release/bin/llvm-lit llvm/test/CodeGen/CBC llvm/test/Transforms/ExpandVariadics/cbc-aarch64.ll`.

### 16.2 End-to-end acceptance (`cbc-stdlib-tests`, `run.sh`; Android: `run-android.sh`)

Float, division, high multiply, the bit operations and the lookup failures have no dedicated lit test; they are guarded by compiled-and-run programs (each returns 0 when the library behaved):

| Area | Program | What it exercises |
|---|---|---|
| float arithmetic, convert, compare | `c/fadd.c`, `c/math.c`, `c/fptrunc-store.c`, `c/fp-libcalls.c`, `cxx/complex.cpp` (`std::complex<double>` `+`) | `FBIN`, conversions, truncating stores, libm libcalls, ordered/unordered compares |
| float return | `cxx/string.cpp` (`stof`), `c/abi.c` (ten `double` arguments, two of them on the stack) | `FRET`, float result in `FR0`, float stack arguments through `F2I` |
| division, remainder | `c/div.c` (signed/unsigned, negative operands, `(unsigned)-1 / 2`), `c/divt.c` (`div`) | `*64rr` division, no `__divdi3` |
| high multiply | `cxx/chrono.cpp` (`system_clock::now().time_since_epoch().count() > 0`) | `MULHS` |
| bit operations | `cxx/countl.cpp` (`countl_zero(0ul) == 64`, `(1ul) == 63`), `cxx/bitset.cpp` (`count()`), `cxx/algorithm.cpp` (`std::sort`: `ctlz`), `cxx/unordered_map.cpp` (hash rotate) | `CTLZ`, `CTPOP`, `ROTR`/`FSHR` expansion |
| calls, aggregates | `c/abi.c`, `c/byval.c`, `c/call-stack-select.c`, `c/va-forward.c`, `abi-parity/run.sh` and `run-android.sh` | §6 |
| callee lookup, EH | `cxx/map.cpp`, `cxx/runtime_error.cpp`, `cxx/catch_base.cpp`, `cxx/rtti.cpp`, `cxx/throw.cpp`, `cxx/unwind.cpp` | §5 |
| branches | `c/empty-block.c` | empty trailing blocks (§9.3) |

Acceptance criteria that these programs check and that any change to the selection must keep: `20/3 == 6`, `20%3 == 2`, `-20/3 == -6`, `-20%3 == -2`; `std::bitset<8>("10110001").count() == 4`; `std::sort` of `{4,1,3,2}`; 50 inserted keys of an `unordered_map<int,int>` found again; `std::map<int,int>` assignment, ordered iteration and erase; `throw std::runtime_error("boom")` caught as `std::exception` with `what() == "boom"`; a throw of a polymorphic `Derived` caught as `const Base &` returning the derived field; a function `float id(float)` returning through `FRET` (`45 30`); and the disassembly of these functions containing no unknown opcode and no `__divdi3`/`__multi3` call.

## 17. Open items and potential improvements

* **Lit tests for float, division, high multiply and bit operations.** The selection of §4.6–§4.9 is covered only by end-to-end programs. Small `llc -march=cbc` tests (`fcmp` each condition code and the two-compare cases, `fadd`/`fptosi`/`bitcast`, `sdiv`/`udiv` with negative and `i32` operands, `mulhs`, `ctpop`/`ctlz`/`fshr`, `ret float` giving `fret`) need no engine and would catch regressions in seconds. Cheap.
* **Literal budget and function splitting** (§12): count RT literals per function (`02 §8`), hoist repeated large immediates, split or reject functions above a safe budget (3 500 of 4 096); today a function that overflows the table fails (debug assert) or misbehaves in the engine (not re-verified).
* **Rematerialization of constants** (§8): `MOV64ri`, `FMOV32i/64i` and `LD_FNPTR` have no side effects and are cheaper to recompute than to spill and reload; marking them `isReMaterializable`/`isAsCheapAsAMove` would reduce spill traffic. Not measured.
* **Immediate forms for `sub`, `or`, `xor`, division**: `Select` has only the register form of those, so a constant operand costs a `MOV64ri` (and a literal for large values). The encodings exist in the ISA (`Binary`/`BinaryImm` ops, `02 §4.3`). Small win in code size; not measured.
* **Direct 32-bit division** (§4.7): `SDIV32rr`... are defined and encodable but unused; selecting them would drop the two extension instructions per `i32` division, but requires the engine's W32 division to treat its inputs as the low 32 bits exactly as specified (`02 §4.3`). Not verified.
* **`BFX` for field extraction** (`02 §4.5`): bit-field extract/insert and `and`-mask-plus-shift sequences could be one instruction; extensions currently cost two shifts.
* **`reverseBranchCondition`** (§8): lets branch folding and block placement invert conditions; every `Cc` has an exact inverse (`eq/ne`, `lt/ge`, `ult/uge`, `feq/fne`, `flt/fnlt`, `fge/fnge`).
* **Machine-level verifier checks** (frame size multiple of 16, no write to `irz`, base-reference operand of `LEA_IMAGE` differs from its destination): today only some are fatal errors in the AsmPrinter; a `CBCVerifyFrame`-style pass would catch the rest before encoding.
* **Complete disassembler and assembler** (§14): needed for `llvm-objdump` support of `.cbc` and for `llvm-mc` tests of the encoder (`27`).
* **Unused state:** `CBCMachineFunctionInfo::DemotedSRet` is written and never read.
