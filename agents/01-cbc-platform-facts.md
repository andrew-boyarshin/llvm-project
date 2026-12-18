# 01 — The CBC Engine as a Code-Generation Target

This document describes the CBC engine (`/home/user/dev/cbc-engine`, branch `cbc`: upstream master plus the accepted changes E1–E14) strictly from the point of view of a compiler backend that must produce correct code for it: what the engine does with the bytecode, which machine state it expects at a call, how frames, exceptions, statics and GC records behave, and which limits the backend must respect. It does not define encodings (`02-isa-encoding.md`) or the file layout (`03-cbc-file-format.md`), and it does not specify the engine changes themselves: `13-engine-changes.md` holds the E-change specifications, this document states only the facts a backend needs. Paths are relative to `cbc-engine/` unless stated otherwise; functions are named without line numbers.

Facts hold for both engine builds, x86-64 Linux and AArch64 (Linux, Android); flavour differences are marked (`26-cbc-as-native-flavor.md`). Every method of a ClangCBC image has ABI kind `C` (`13-engine-changes.md` (E10)); everything below about calls, frames and GC records is the behaviour for that kind.

Related: `02-isa-encoding.md` (encodings, cost model), `03-cbc-file-format.md` (image format, header, pools), `04-architecture.md` (mapping C/C++ onto CBC), `06-backend.md` (lowering, register classes, CC tables), `08-exceptions-and-sjlj.md` (EH on top of §6), `10-linker-and-runtime.md` (crt, startup), `13-engine-changes.md` (E1–E14), `25-cbc-native-libraries.md` (host ELF, trampolines).

## 1. Execution pipeline

```
.cbc file ──load──▶ engine (lazy) ──first call of a method──▶ IsaRewriter
   original CBC bytecode                                      │
                                                              ▼
                                            internal RT bytecode + literal table
                                                              │
                                                              ▼
                                            interpretation loop (per thread/fiber Ectype)
```

* The backend emits **original CBC bytecode** (`src/cbc/isa_opcodes.h`, parsed by `src/cbc/isa_parser.cpp`; opcode numbers are generated from that header, `13-engine-changes.md` §4.1). It never emits RT bytecode (`src/cbc/isa_rt.h`).
* A method is rewritten the first time it is called (`FunctionHandleManager::Prepare`, `src/interpreter/function_handle.cpp`). Rewriting resolves every name the method uses (`call.c`, `ld.fnptr`, `ld.native`, static fields, string-pool entries), builds the frame layout, translates instructions, and joins the method's GC tables with the rewritten positions (§5.1).
* A rewrite failure is fatal for the process in a ClangCBC image: the engine would replace the method by a thrower from the Cangjie helper package, and such an image has none (`13-engine-changes.md` (E14)). An unresolvable symbol is reported as `unresolved C symbol '<name>'` when the **calling** method is first executed, not when the image is loaded. Consequence for the toolchain: **every symbol a program may reach must resolve**; link-time checking is essential (`24-lld-integration.md`, `24-lld-integration.md` §4.4).

## 2. Register file

From `src/cbc/isa.h` and `src/interpreter/ectype.h`:

| Register | Index | Notes |
|---|---|---|
| `IRZ` (`IR0`) | 0 | Reads as 0. Never written by correct code. Debug builds assert on writes; release builds overwrite the slot and destroy the zero register. |
| `IR1` .. `IR13` | 1..13 | 64-bit untyped slots. |
| `IR_ACC` | 14 | Accumulator. Encodable in a 4-bit field. The engine writes it on `catch` delivery (the exception object) and in a few instructions the C target does not use (`newobj.acc`, boxing, `spawn`); the backend never allocates it. |
| `FR0` .. `FR15` | 0..15 | 64-bit slots. `f32` values live in the low 32 bits (`Value::Primitive.f32`), `f64` in all 64. |

Registers are **memory** (`Ectype::iregs[15]`, `fregs[16]`), one `Ectype` per activation of the interpreter: per fiber when a Cangjie runtime hosts it, on the stack of the C2I adapter when native code enters CBC without a runtime (`13-engine-changes.md` (E11)). Native code never sees or modifies them; they are copied into and out of machine registers only at native call boundaries (§3.2).

### 2.1 Width semantics

* All slots are 64 bits. Width operands select how many bits an operation reads.
* **32-bit integer operations do not define the upper 32 bits of their destination.** `Arith<W32>` returns `Value::Primitive { .u32 = ... }` (`src/interpreter/internal/operations.h`) and `Ectype::Put` stores the whole union, whose upper half is not initialized by that initializer. The backend must treat the upper half of any `W32` result as undefined: truncation to `i32` is free, zero/sign extension to `i64` is an explicit instruction.
* Loads define all 64 bits: `LD_32` zero-extends, `LD_S8`/`LD_S16`/`LD_S32TO64` sign-extend, `LD_U8`/`LD_U16` zero-extend (`MemoryLocation::LoadPrim`).
* `Mov32i` is rewritten to `AddI(W32, d, IRZ, imm)` when the constant does not fit 4 bits (`Emitter::MovImm`), so it also leaves the upper half undefined. The backend uses `Mov64i` to materialize constants.
* Comparisons with `W32` compare the low 32 bits only; `W64` compares all 64 bits.

## 3. The calling convention is the host C ABI

A call is "set up the machine state of a host C call, then transfer". The backend does all of it (§3.5); the engine moves nothing and needs no signature. This holds for every call of C-kind code: CBC to CBC, CBC to native, native to CBC.

### 3.1 Register mapping at native boundaries

`src/arch_os/x86_64_linux/abi.inc` and `src/arch_os/aarch64_linux/abi.inc` define how CBC registers are copied to and from machine registers (`src/interpreter/platform_traits.h`, `src/arch_os/*/platform_asm_export.h`):

| Host | Integer argument registers | Float argument registers | Results copied back | Tail (stack-args) register | `sret` |
|---|---|---|---|---|---|
| x86-64 SysV | `IR1..IR6` = `rdi, rsi, rdx, rcx, r8, r9` (`IREG_ABI_AMOUNT 6`) | `FR0..FR7` = `xmm0..xmm7` | `rax → IR1`, `rdx → IR2`, `xmm0 → FR0`, `xmm1 → FR1` | `IR7` (`TAIL_REG`) | `IR1` (the first integer argument) |
| AArch64 AAPCS64 | `IR1..IR9` = `x0..x8` (`IREG_ABI_AMOUNT 9`; the backend's CC assigns `IR1..IR8` to arguments, `IR9` = `x8` is `sret` only) | `FR0..FR7` = `d0..d7` | `x0 → IR1`, `x1 → IR2`, `d0..d3 → FR0..FR3` | `IR10` | `IR9` (= `x8`) |

The I2C adapter (`engine_c_abi_adapter` in `trampolines.S`) loads **all** argument registers and all eight float argument registers from the `Ectype` unconditionally, copies the outgoing stack words, sets `al` to the vector-register count (x86-64, E7: native variadic calls with `double` arguments are plain calls, `13-engine-changes.md` §4.4), calls the target, then stores the result registers of the table. Consequences:

* A native callee sees its arguments exactly where the host ABI puts them, provided the CBC caller placed them in the mapped CBC registers.
* **Two result registers per class come back**, so `__int128`, two-eightbyte aggregates (`ldiv_t`, `{double,double}`, complex values) and AArch64 HFAs of up to four members work through native calls. Registers beyond what the callee's return type uses are scratch.
* The adapter writes only the result registers of the table. All other CBC registers survive a native call because native code cannot see the `Ectype`; the backend nevertheless models one clobber mask for every call, since a CBC callee can change any volatile register (§3.5).

### 3.2 Stack-passed arguments

* The outgoing stack-argument words of a C-kind caller are its untyped slots `0, 1, 2, …`, and untyped slot 0 is **exactly at the native stack pointer** during the method (the engine pads the frame to make it so, §4).
* For a **native** callee, `call.c`/`call.c.indirect` carry `stackWords`; the adapter copies `stackWords * 8` bytes from slot 0 onto the machine stack, where the host ABI expects them (x86-64: `[rsp+8]` in the callee after the return address; AArch64: `[sp]`). At most 4 095 bytes.
* For a **CBC** callee entered from CBC, the interpreter stores the caller's SP into the tail register before the callee runs; the callee reads incoming stack argument *k* at `[TAIL + 8k]` (`LoadTailParam`, or `LoadRawMemory` with base `TAIL`).
* For a CBC callee entered from native code (through its trampoline, C2I), the tail register is the native caller's stack-argument area.
* The tail register is therefore **written by the engine on every CBC→CBC and native→CBC call**: it is call-clobbered and live-in at function entry (see also §7 for how long a pointer taken from it stays usable).

### 3.3 Callee-saved registers

* `IR8..IR13` and `FR8..FR15` are saved and restored by the engine **only if the callee declares them** in `usedNonVolIRegMask` (bit *i* = `IR(8+i)`, 6 meaningful bits) and `usedNonVolFRegMask` (bit *i* = `FR(8+i)`, 8 bits) of its `MethodCode` (`MakeFrameLayout` in `src/cbc/isa_rewriter.cpp`; `PUSH_REGS`/`POP_REGS` in `trampolines.S`). Bit 6 of the integer mask would be `IR_ACC`; never set it.
* The save area sits at the top of the frame, above the typed slots; it is engine-managed and invisible to the bytecode.
* The tail register is overwritten **before** the callee prologue saves registers, so it cannot be callee-saved. On AArch64 this removes `IR10` from the callee-saved set; `IR8`/`IR9` there are argument/`sret` registers and are also excluded. Callee-saved sets (`06-backend.md` §3, §3):
  * x86-64 flavour: `IR8..IR13`, `FR8..FR15`.
  * AArch64 flavour: `IR11, IR12, IR13`, `FR8..FR15`.
* `IR13` is an ordinary callee-saved register (mask bit 5), not reserved.
* During exception unwinding each unwound frame's declared registers are restored (`.Lunwind_top_frame` runs `POP_REGS`), so callee-saved values are intact when a landing pad starts. Volatile registers are not.

### 3.4 `AbiInfo`: the signature term is not used

`BuildAbiInfo` (`src/interpreter/code.cpp`) returns for ABI kind `C` a constant answer whatever the signature term says: all integer and float parameter registers may be read, the tail register is present (`hasTailReg = true`), no parameter is a reference or a record, no `sret` flag. The writer therefore gives every method the shared `FUNCTIONAL(0 params, I64)` term (`03-cbc-file-format.md` §4.2). The Cangjie-side defect that float stack parameters did not set `hasTailReg` (E2) cannot occur for C-kind code.

Do not give C methods the Cangjie `SRET` flag: it would mark the `sret` register as a managed stack pointer. `sret` buffers are ordinary bytes in the caller's frame memory (`04-architecture.md` §5).

### 3.5 The call contract: LLVM places everything

The CC tables `CC_CBC_X64` / `CC_CBC_A64` (`llvm/lib/Target/CBC/CBCCallingConv.td`, custom parts in `CBCISelLowering.cpp`) compute the host-C placement, and `LowerCall` stores stack arguments into the outgoing untyped slots. The call instruction names only the callee.

| Item | Rule |
|---|---|
| Integer / pointer arguments | `IR1..IR6` (x86-64) / `IR1..IR8` (AArch64) |
| Float arguments | `FR0..FR7` |
| Stack arguments | untyped slots `0..K−1`, 8 bytes each; `byval` copies word by word; 16-byte-aligned values start at an even slot; the callee reads them through the tail register |
| Indirect result (`sret`) | x86-64: `IR1` as the first integer argument; AArch64: `IR9` (= `x8`) |
| `__int128` | System V: two consecutive registers, or both halves on the stack (the remaining registers stay free); AAPCS64: an even/odd register pair, or the stack with every integer register used up (`CC_CBC_Int128_X64` / `_A64`) |
| AArch64 homogeneous aggregates, `[N x i64]` | all members in consecutive registers of their class, or all on the stack (`CC_CBC_Block_A64`; a block of `float` members on the stack is rejected). HFAs of 3–4 members are demoted to `sret` by the CC tables |
| x86-64 `{float, float}` | one `<2 x float>` in the low half of an SSE register; CBC has no vectors, so it is one 64-bit FP register (`getRegisterTypeForCallingConv`) |
| Results | `IR1, IR2, FR0, FR1`; AArch64 also `FR2, FR3`. `RET`/`FRET` list the registers that carry the result as implicit uses |
| Clobbers | one register mask for every call: all volatile registers and the tail register |
| Wide integers | division and floating-point conversions wider than 64 bits are expanded in IR (`setMaxDivRemBitWidthSupported(64)`), because compiler-rt is linked as IR *before* instruction selection and a libcall introduced later could not be resolved |

Narrow-integer extension, `byval`, `i128`, HFAs, `sret` placement and variadic bookkeeping are the compiler's business entirely; the engine models none of them for C code. The Cangjie-style engine staging (a `Location` list per call, method references, signature terms for calls) does not exist.

## 4. Frames

`MakeFrameLayout` (`src/cbc/isa_rewriter.cpp`) builds the frame from the `MethodCode` header:

```
low address (Frame.start = native SP during the method, 16-byte aligned)
  [pad]                    C-kind methods only: 8 bytes when the frame size would not be a multiple of 16,
                           so that untyped slot 0 is exactly at SP
  untyped slot 0           ┐ 8 bytes each, untypedSlotCount of them
  untyped slot 1           │ (outgoing stack args are slots 0..k-1;
  ...                      ┘  spills follow the outgoing area)
  --- only when untypedMemSize > 0 ---
  pad to 16                so the block itself is 16-byte aligned
  untyped memory           untypedMemSize bytes (E8)
  --- end of that region ---
  typed slot 0             ┐ one per stackAllocSigs entry; size = flat size of the term,
  typed slot 1             │ each aligned up to 8; only RECORD terms allowed
  ...                      ┘
  alloca watermark         8 bytes, present only when usesAlloca = 1 (E8); engine-private,
                           not addressable by bytecode
  [pad]                    8 bytes when needed to keep the untyped memory block 16-byte aligned
  saved non-volatile regs  engine-managed
high address               ; total aligned up to 16 (FRAME_ALIGNMENT)
```

`untypedMemSize == 0` inserts nothing: no block and no alignment gap. Offsets are end-of-frame relative, so the padding below the untyped slots does not move any other slot.

* The **whole frame is zeroed** on every entry (`.Lframe_zero_loop` in `trampolines.S`). Frame size is a per-call cost.
* Untyped slots are addressed by index (`LoadUntyped`/`StoreUntyped`, offset `8*us`). The index is a `u16` operand: at most 65 535 slots (512 KiB) per method; the frame size is a `u32`. Long frame offsets are encoded correctly (E1, `13-engine-changes.md` §3.1).
* `lea.frame` (E8) takes the address of a byte in the untyped memory block; the address stays valid until the frame returns. The tail register still points at the caller's frame and is overwritten on the next CBC→CBC call (§7).
* Header fields `untypedMemSize` (multiple of 16) and `usesAlloca` (0 or 1) are validated at load (`13-engine-changes.md` §5, §8.3); the shadow stack behind dynamic `alloca` is specified in `13-engine-changes.md` §5.4.

## 5. Calls

The C target uses four call-related instructions. Every call carries only the callee's name; there are no method references, no signature terms and no `Location` lists (the Cangjie-style `call.direct`/`call.indirect`/`CallVirt`/`CallInterf` and `LoadFuncPtr @mref` exist in the engine for Cangjie code and are never emitted).

| Instruction | Encoding (`02-isa-encoding.md` §4.9) | Use and engine behaviour (`IsaRewriter`, `src/cbc/isa_rewriter.cpp`) |
|---|---|---|
| `call.c @name, stackWords` (`CallC`) | `B7 uleb(nameOffset) uleb(stackWords)` | Direct call. The name is a string-pool offset (a 5-byte padded ULEB patched by the writer, `CBCCompiledMethod::NameRelocs`); `stackWords` the outgoing stack words of this call. Resolution below; a state point |
| `call.c.indirect reg, stackWords` (`CallCIndirect`) | `B6 [reg:4][0:4] uleb(stackWords)` | Function pointer in a register. At run time: 0 → `NoneValueException` (catchable inside the caller's region when the call is an `invoke`); an address inside a registered trampoline table → interpreter-to-interpreter call, no native frame; anything else → native call. A state point. `stackWords * 8` must be ≤ 4 095 bytes |
| `ld.fnptr dst, @name` (`RegSymGroup` selector 13) | `46 [13:dst] uleb(nameOffset)` | Address of a function: the **trampoline** of a CBC definition of this image (a host-ELF address native code can call), or the resolver's address. Baked into the RT code as a 64-bit immediate; not a state point; stable for the life of the process. Every address-taken function must be exported (have a trampoline) or the method fails to rewrite |
| `ld.native dst, #i` (`RegSymGroup` selector 5) | `46 [5:dst] uleb(index)` | Entry *i* of the host ELF's **native table**: the address of a function or variable the product itself defines natively (native inputs, `__cbc_nat.*` functions, `__cbc_shared.*` slots). A call to such a function is `ld.native` followed by `call.c.indirect`. An index outside the table or a null entry fails the rewrite and names the index (`30-native-inputs-and-asm.md`, `30-native-inputs-and-asm.md`) |

Specifications of these instructions as engine changes (E5, E6, E9): `13-engine-changes.md` §4.2, §4.3, §4.5.

**Name resolution** (`ResolveCSymbol`), for `call.c` and `ld.fnptr`: (1) a definition of ABI kind `C` in the entry type of the calling method (`$cbc.ex:Entry.<hash>`; C names are unique per image, there is no signature to match and no superclass chain); (2) the image's resolver (`engine.ForeignLibs(fileId).FindSymbol`, a `dlsym` in the host ELF): an address that lies in the trampoline table of another loaded image is treated as that image's function (interpreted), anything else is a native address, passed through; (3) otherwise `unresolved C symbol '<name>'`. A `call.c` to a CBC definition becomes a direct interpreter call (the tail register is set to the caller's SP); to a native address, a native call through the I2C adapter (§3.1).

Method definitions carry the shared `FUNCTIONAL(0 params, I64)` term and, for exports, the flag `EXPORTED` (`0x8000`, `13-engine-changes.md` (E10)). The entry and data types are named `$cbc.ex:Entry.<hash>` / `$cbc.ex:Data.<hash>` (the hash covers method names and code sizes) so that two images in one process never resolve each other's members (`03-cbc-file-format.md` §8.4). Native→CBC calls, trampoline tables and the host ELF are `25-cbc-native-libraries.md` and `13-engine-changes.md` (E11).

### 5.1 State points and GC maps

After each `call.c`/`call.c.indirect` (and after `NewObj`/`NewArr`/`GcPoint`/`Spawn`/`Box` and other managed instructions the C target does not emit), the rewriter records a *state point* at the original position **immediately after the instruction**. The engine joins the method's GC records with the rewriter's state points in `CalculatePositionalGCInfo` (`src/cbc/isa_rewriter.cpp`). Three readers consume the result and each treats "no record for this position" as an inconsistency: `CalculatePositionalGCInfo` itself (the state point would get no entry and lose its parameter slots), `VisitGCFrameRoots` (`src/runtimesupport/impl/gc_support.cpp`: logs `cannot find info for position` and returns) and `FindPositionalInfo` (`stack_expansion.cpp`: `gc info not found`; its contract: "GC info is required at every state point").

**The contract (E13):** a method that has **no typed slots and an empty GC map has an empty record at every state point** (`regMask = 0`, no reference slots, no mutation pairs, the rewriter's own `paramRefSlots`/`paramRecSlots`). The engine implements it at rewrite time: `elided = livenessInfo.Size() == 0 && code.StackAllocSigsCount() == 0`, and for an elided method every state point gets an entry; for any other method a missing record is skipped and reported as before (a method with typed slots, or with some but not all records, keeps the error path). Everything downstream sees what it saw when every record was written.

The writer relies on it (`CBCFileWriter::codeBlock`): a record `{position ULEB, u16 regMask = 0, ULEB 0, ULEB 0}` (5–6 bytes) per state point is written **only for a method with typed slots** (`!M.TypedSlots.empty()`), in practice `__cbc_image_init`, which holds a tuple slot for `InitString` (§9). Every other method writes a zero-length map, which saves about 2.8 MiB on the CJMP-Engine image (`gc maps` 0.14 MiB instead of 2.95; `39-cjmp-engine-size.md` §3 (GC maps and stack maps row)). `StackPtrsInfo` entries are optional and never emitted.

Why the records matter even though C frames hold no references: `VisitGCFrameRoots` does more than visit roots. At its end it runs `regsLocationTable->UpdateRegLocations(bc->savedIRegs, …)`, which tells the frames above it where the callee-saved registers of this frame were saved. Without a record the function returned early and skipped the update for every C/C++ frame on the stack, so an interpreted managed (Cangjie) frame above a C frame that kept a reference in a non-volatile register would be scanned with a stale register file (wrong or unmoved reference); and every C/C++ frame logged an error per collection and per stack expansion. The case needs a mixed image (Cangjie bytecode calling CBC C/C++ that calls back and collects); the CJMP-Engine port has no interpreted managed frame above a C++ frame (`35-cjmp-engine-port.md`).

Tests: `CbcTest.MethodWithoutGcMapHasEmptyRecordAtEveryStatePoint` (`test/cbc_test.cpp`, `TEST_ASM`; guards the record, skipped when `cbc-asm` is not among the test resources, and does not prove the elision path). Not tested: the failing scenario itself (a managed frame holding a movable object in a non-volatile register, a C function that saves that register, a callback into managed code that collects) and a unit test of `VisitGCFrameRoots` with a hand-built `ExecBytecodeInfo` (§14). Not done by choice: handling the missing record in the two readers instead (no per-point memory, but two readers must know the rule and `paramRefSlots` would still be lost); the compact code header of `03-cbc-file-format.md` §19.1 would state the rule in the file (`noGcMap`) instead of inferring it. Specification as an engine change: `13-engine-changes.md` (E13).

### 5.2 Safepoints

`GcPoint` checks whether the runtime requested a safepoint. The C target does not emit it: C/C++ frames hold no managed references, and a CBC loop without calls never reaches a safepoint. Native calls from CBC perform no managed→native state transition; a blocking native call blocks the thread's own GC participation as well. This is acceptable for C/C++ programs; whether a long-running C activation entered from managed code can delay another thread's stop-the-world collection depends on the hosting runtime's C2N state (not re-verified).

### 5.3 Tests of the call contract

`cbc-stdlib-tests/run.sh` (examples and GCC torture), `cbc-stdlib-tests/standalone/run.sh` (embedded library, remote CBC, executable calling a library, no runtime, unresolved symbol), `cbc-stdlib-tests/abi-parity/run.sh` and `run-android.sh` (every call direction between native code and CBC for about forty signatures, `-O0` and `-O2`; the arm64 variant runs on a device), `llvm/test/CodeGen/CBC` (encodings).

## 6. Exceptions

* `MethodCode` carries `ExceptionRegion {start, end, target}` triples (original byte positions, ULEB each).
* On a throw, `engine_get_exception_handler` (`src/runtimesupport/impl/exception_handling.cpp`) takes `exPos = rtPos - 1` (inside the throwing RT instruction), maps every region's `start` and `end` to RT offsets, and picks the **first** region with `rtStart <= exPos <= rtEnd` (inclusive of the RT start of the instruction at `end`). Regions use `end` = the original position just after the call they protect. Never let regions overlap; order inner regions first.
* `start`, `end`, `target` must be original instruction boundaries (the offsets index maps only boundaries; a miss is `FATAL`).
* When a handler is found, the exception object is put in `IR_ACC` and execution resumes at `target`. Nothing checks what instruction is at `target`, and no "exception in flight" state exists besides `IR_ACC`. Cangjie handlers execute `Catch reg` (copies `IR_ACC` to `reg`); the C target never needs the engine object and does not emit `Catch` (`08-exceptions-and-sjlj.md` §3).
* Frames without a handler are unwound: their saved non-volatile registers are restored, the frame is popped (and its shadow-stack allocations freed, E8), and the search continues in the caller. **An exception that would leave the activation (cross a native frame, or reach the C2I entry) is fatal** (`engine_cxx_uncaught_exception`: "a CBC exception escaped to native code"); so C++ entry points and callbacks catch and terminate (`08-exceptions-and-sjlj.md` §4, §6; `13-engine-changes.md` (E11)).
* The only throw source the C target emits is `nullcheck IRZ`, which raises `NoneValueException`. Without a Cangjie runtime there are no Cangjie exception objects: the engine's implicit thrower returns a distinct never-dereferenced token per kind, enough for the marker-exception protocol; the payload lives in the fiber control block (`08-exceptions-and-sjlj.md` §3). `throw reg` exists in the ISA but is not emitted; `DivCheck` is not emitted either (division by zero is undefined behaviour, Q8).
* Engine-originated exception the C target can meet without raising it on purpose: `NoneValueException` from `call.c.indirect` through a null pointer. The runtime treats it as a fatal diagnostic (`08-exceptions-and-sjlj.md` §5.3).
* There is no exception type filtering in the engine; all type matching is the compiled code's job (`08-exceptions-and-sjlj.md`).

## 7. Frame memory does not move

C-kind code never runs on a stack the engine relocates. A C++ activation normally runs on an OS-thread stack (never moved); when it is entered from a Cangjie cjthread it contains no managed frame, and the runtime moves a cjthread stack only from a managed function prologue, which cannot occur inside a C++ activation. An address taken from the current frame therefore remains valid until that frame returns, including after the pointer has been stored in the heap or passed to native code. The usual C rule still applies: the pointer is dangling once the frame has returned.

`StackExpansion::VisitFrameRootsForStackPtrs` (`src/runtimesupport/impl/stack_expansion.cpp`) is not on the path this target relies on. The C target emits empty `StackPtrsInfo` and does not set the method `SRET` flag. Consequences for code generation:

* Static-sized locals, byval copies, `sret` buffers and variadic buffers live in the frame's untyped memory block. `MethodCode` bakes the block's size; `lea.frame` materializes `untypedMemBase + disp` (`04-architecture.md` §5, E8).
* Dynamic `alloca` and VLAs do not fit in that size. They are the `alloca` instruction; the engine keeps their bytes on a shadow stack and frees them when the frame returns or is unwound (`13-engine-changes.md` §5.4).
* The tail register is overwritten on every CBC→CBC call, so the callee reads incoming stack arguments, or copies a `byval` aggregate into its untyped memory, in the entry block before the first call. A pointer saved from the tail register remains valid for the rest of the callee because the caller's frame does not move; the callee must still capture it before the tail register is overwritten.
* `LoadStackRec` (address of a typed slot) may be kept across calls. The `InitString` sequence (§9) consumes it immediately.

## 8. Statics

`StaticsManager` (`src/engine/statics_manager.cpp`) allocates one bundle per type the first time any static of that type is resolved, with `std::make_unique<char[]>` (heap, never freed, **never moved**, zero-filled). Layout: primitives (8 bytes each), then references (8 bytes each), then records (each aligned to 8, in declaration order).

* A type with a **single** static field of record kind places that field at offset 0 of the bundle, aligned like `operator new[]` (16 bytes on x86-64 and AArch64 glibc and bionic). The C target's data image is exactly that: `$cbc.ex:Data.<hash>` with one static field `image : FST(VARRAY(N, U64))` (`03-cbc-file-format.md` §5.2, §8.4). A global aligned above 16 therefore cannot be placed by alignment alone (`07-ir-passes.md`, open item).
* `LdStatic`/`StStatic`/`LeaStatic` resolve the static's address during rewriting and bake it into the RT code as a literal, so the address is a constant at run time. The backend emits only `lea.static` of field reference 0 (`LEA_IMAGE`, `06-backend.md` §4.4).
* `LeaStatic dst, baseRef, @field` also writes the "global base pointer" immediate into `baseRef`. `baseRef` must be a register that is dead at that point and different from `dst`: the backend models it as a dead second definition of an ordinary integer register; never `IRZ`, and not `IR_ACC`, which the engine writes on exception delivery and which the backend never allocates.
* On AArch64 the interpreter marks derived pointers of globals with the top address bit (a GC hint). For C-kind methods the rewriter clears that bit after `lea.static` (`BFXZ dst, dst, 0, 63`), so the result is a plain C pointer that can be stored, compared and passed to native code (the kernel rejects pointers with the top bit set).
* Native data symbols (`stdout`, `environ`, `optarg`) are not statics of the image: their addresses come from the resolver through `ld.fnptr @name` (which yields the resolver's address for any symbol, data included) or from the native table through `ld.native` (§5). AOT static-field references are not used by the C target.

## 9. `InitString` as a blob loader

`InitString ts, strOffset` (`IsaRewriter::InitString`; `LABEL(STRING_INIT)` in `src/interpreter/interpretation_loop.cpp`):

* At rewrite time: reads the string-pool entry (ULEB length + bytes, no encoding validation), `malloc`s `StringStorage { TypeInfo* typeInfo; uint64_t size; char bytes[size+1]; }` (`src/interpreter/literals.h`), copies the bytes, NUL-terminates. The storage is never freed and never moved. Without a Cangjie runtime the type-info word is a static placeholder (nothing reads it for C-kind code).
* At run time: writes `{storage*, start = 0, length = size}` (16 bytes) into typed slot `ts` of the frame.
* The typed slot's term only has to be a RECORD with flat size ≥ 16. The C target uses the tuple term `(U64, U64)`; no dependency on `std.core:String`.
* The method is rewritten once, so the storage pointer is stable for the process lifetime. `bytes` is at `storage + 16`; `malloc` alignment makes it 16-byte aligned.

This is how the compiler loads the initial contents of the data image and the relocation tables at startup: `__cbc_image_init` is the only method with typed slots (`07-ir-passes.md`, `04-architecture.md` §6.2 for the blob; `10-linker-and-runtime.md` §4 for who runs it).

## 10. Entry points and process model

* A CBC product is a host ELF (shared object or PIE) that carries the image and the trampoline table; the engine binds the image to the host ELF's `dlopen` handle (`engine_add_cbc_buffer` + `engine_load`, `13-engine-changes.md` §8.3 and (E12)). **Binding runs no image code.** The caller runs `__cbc_lib_start` (export 0), which initializes the data image and runs the constructors (`25-cbc-native-libraries.md`, `10-linker-and-runtime.md` §4, `10-linker-and-runtime.md`). The `main` method, when the link has one, is entered through its trampoline (a PIE: `libcbc-main`'s `main` calls `__cbc_entry`). The header slot `mainTypeName` (`03-cbc-file-format.md` §2) names the entry type only when the image has a method called `main`; the engine's `FindMain` (launcher path) requires a member named `main` on that type.
* A CBC function is entered from native code through its trampoline (`engine_cxx_c2i`): the argument registers and stack arguments of the host call become the callee's `IR`/`FR` registers and tail register, the two result registers per class return to native code (§3.1). The engine needs no Cangjie runtime for this (`13-engine-changes.md` (E11)). Each thread that enters CBC gets a thread block (its own shadow-stack cursor and FCB, `08-exceptions-and-sjlj.md` §2); the first entry reads the thread's stack range, and an entry on a stack the engine cannot identify (signal alternate stacks, `makecontext` coroutines) is fatal. A frame that would come within 64 KiB of the stack border is a fatal "stack overflow in interpreted code"; the margin also covers the lazy rewrite of a callee, so a thread that runs CBC needs at least about 128 KiB.
* Supported and tested: native code calling an exported function through its trampoline (stack arguments, ten integer arguments, `double`, two-register returns), `qsort`/`bsearch` with a CBC comparator, `pthread_create` of a CBC thread routine, several native threads entering CBC concurrently, nested CBC → native → CBC. Not supported: an exception crossing a native frame (fatal, §6); a first entry on a thread from a signal handler; interleaving with managed (Cangjie bytecode) frames that hold references in non-volatile registers across a C callback (untested). Details: `13-engine-changes.md` §7.6 and (E11).
* Program arguments are not passed to the entry; the C runtime reads `/proc/self/cmdline` (`10-linker-and-runtime.md` §4.3).

## 11. Symbol lookup and native libraries

* Every image has its own symbol namespace (`Engine::ForeignLibs(fileId)`): a list of opened libraries followed by the image's **resolver**, which is a `dlsym` on the host ELF's handle. `FindSymbol` tries the list in order and then the resolver: libc, the current executable, the libraries named by the image's `foreignLibs` header slot, then the host ELF (and with it its `DT_NEEDED` closure, which is the normal source of every other native symbol). Definitions of the image itself are found before any of this (§5). The libraries are opened `RTLD_GLOBAL`.
* The `foreignLibs` slot (header offset 52) holds a `':'`-separated list written by the link from its `-l`/SONAME inputs; the `aotDeps` slot (offset 48) is always −1 (`03-cbc-file-format.md` §2). Each token is opened first as given (a SONAME such as `libncurses.so.6`), then as a stem through `UpdateSharedObjName` (`lib` + token + `.so`); `dlopen` failures are not reported; a name is opened once; there is no `.so.N` version guessing. New links write SONAMEs (`24-lld-integration.md` §3.1).
* glibc's `libm.so` / `libncurses.so` are often `ld` scripts, not shared objects. Stem-only tokens cannot open those; the real SONAME must be recorded.
* Symbols the product itself defines natively (native inputs, partition natives) are not looked up by name at all: they come from the host ELF's native table through `ld.native` (§5, `30-native-inputs-and-asm.md`).

## 12. Limits and engine quirks the backend must respect

| # | Constraint | Backend rule |
|---|---|---|
| Q1 | Method-reference and field-reference pool sizes are `uint32_t` (E3, `13-engine-changes.md` §3.3; `ReadRegion` in `src/engine/decode/reader.cpp`) | No practical limit; the writer has no 65 535-reference cap |
| Q2 | `FUNCTIONAL` term arity is a `u8` (`src/engine/terms.cpp`) | Irrelevant for C-kind methods (every definition uses `FUNCTIONAL(0 params, I64)`) |
| Q3 | The per-method RT literal table holds 4 096 entries (`LIT_TABLE_SIZE` in `src/cbc/isa_rt.h`); overflow is an `ASSERT` in `symbols.cpp` (release-build behaviour not re-verified) | Count literal-consuming instructions (`02-isa-encoding.md` §8). The backend does not count or split; the only mitigation is the chunking of `__cbc_image_init` (`06-backend.md` §12, `07-ir-passes.md`) |
| Q4 | Untyped slot index is a `u16` operand; long `StoreFrame` offsets are correct (E1) | Untyped slot index < 65 536 |
| Q5 | `LoadRawMemory`/`StoreRawMemory` displacements go to `Emitter::LoadRec/StoreRec(uint32_t offset)`: the short form is a 12-bit **unsigned** field, the long form a `u32` that the interpreter zero-extends | Fold only displacements in `[0, UINT32_MAX]` into raw memory instructions; materialize negative displacements with an `add`/`sub` |
| Q6 | `LoadRec`/`StoreRec` with a base register holding 0 is `FATAL` | Null dereference aborts the process (acceptable: undefined behaviour in C). Never use `IRZ`-based absolute addressing for real addresses |
| Q7 | `LD_U8TO64`, `LD_U16TO64`, `LD_U32TO64`, `LD_S8TO64`, `LD_S16TO64` are `FATAL` in the interpreter (`MemoryLocation::LoadPrim`) | Use `LD_U8`, `LD_U16`, `LD_32`, `LD_S8`, `LD_S16`, `LD_S32TO64`, `LD_64` |
| Q8 | Division/remainder by zero fails the RT instruction and jumps to `HALT` (`FATAL`); `INT_MIN / -1` returns `INT_MIN`, remainder 0 (`operations.h`) | Undefined behaviour in C; the backend emits no `DivCheck` |
| Q9 | `Convert` supports only certain pairs; others assert (debug) or produce 0 (release) (`src/interpreter/casts.h`) | Use only the pairs in `02-isa-encoding.md` §4.6 |
| Q10 | Branch and exception positions must be instruction boundaries; a missing label is `-1` in release | Guaranteed by construction in MC |
| Q11 | An unknown top-level opcode, a stray `WidePrefix` or `_END` is `FATAL` (E4); unknown `RegSymGroup`/`RegGroup` selectors end in `FATAL("Should not reach here")` | Emit only opcodes of the generated `CBCOpcodes.h` (top-level up to `CallC`); `RegSymGroup` selectors 5 and 13, `RegGroup` selectors up to 14 (10–14 are E8). An engine without the matching E-change fails while it rewrites the first method that uses the instruction |
| Q12 | `FrameDescProvider` reads `SourceFullName().value()` when `SourceFile()` is present (`exception_handling.cpp`) | The writer emits no source-code info; if it ever does, emit both `sourceFile` and `sourceFullName`, or neither |
| Q13 | C names are unique per image and resolved in the entry type of the calling method, then the resolver (§5) | No signature matching, no inheritance |
| Q14 | The method-code header field after `stackAllocSigs` is a single ULEB (`ohmSlotCount`, `Reader::Read<Code>`) | Write a single `0` |
| Q15 | `maxCalleeStackArgsCount` and `mayHaveNativeCalls` are read, not used by the interpreter | Fill them accurately anyway |
| Q16, Q17 | Cangjie-only tables: dynamic-call trampolines (1 024 entries, no bound check) and direct-call trampolines (`TRAMPOLINE_COUNT` 1 024, `FATAL("Too many direct call links")`) | Not relevant: C-kind calls use the host ELF's trampoline tables and `call.c` by name |
| Q18 | `Catch` with a null `IR_ACC` takes the failure branch (`HALT`) | Handlers are entered only through the engine's unwinder, which always sets `IR_ACC` |
| Q19 | `alloca`, `stacksave`, `stackrestore` in a method with `usesAlloca = 0` is `FATAL` at rewrite; `lea.frame` with `disp >= untypedMemSize` is `FATAL`; `untypedMemSize` not a multiple of 16 is `FATAL` at load | Set `usesAlloca` and the block size exactly (`13-engine-changes.md` §5) |
| Q20 | `alloca` alignment is `1 << alignLog` with `alignLog` in 4..12; a request above 1 GiB is a fatal "shadow stack overflow" | Over-aligned dynamic `alloca` beyond 4 KiB cannot be expressed |
| Q21 | `call.c`/`call.c.indirect` with `stackWords * 8 > 4 095` fails the rewrite ("too many outgoing stack arguments for a native call") | At most 511 outgoing stack words per call |

## 13. What the engine gives the C target for free

* A register machine with 13 general and 16 float registers, cheap 3-address arithmetic, 32- and 64-bit operations, full 64-bit immediates.
* Raw memory loads/stores of 8/16/32/64-bit integers and 32/64-bit floats with sign or zero extension; unaligned accesses work (plain C++ dereferences on x86-64/AArch64).
* Atomic operations (sequentially consistent) on any address, through a record-field trick that needs no engine change (`04-architecture.md` §11).
* Exact host-ABI native calls by symbol name (including variadic ones with `double` arguments, E7), indirect calls through any native function address or CBC trampoline (`call.c.indirect`), and native code calling CBC functions through trampolines (§10).
* Precise exceptions with unwinding through interpreted frames of the activation.
* A call stack whose live frames never move (§7); recursion is bounded by the thread's stack (overflow is fatal, §10). Addresses of the current frame stay valid until the frame returns.

## 14. Open items and potential improvements

1. **GC test for mixed frames.** The scenario behind E13 (a managed frame with a reference in a non-volatile register above a C frame that saves it, then a collection) has no reproducer, and no unit test drives `VisitGCFrameRoots` with a hand-built `ExecBytecodeInfo` (`savedIRegs` set, empty `positionalInfo`, a known `RegistersTable`). The latter needs no image: small. The former needs a harness that builds a mixed image: medium. Until then, the interplay of managed frames and C callbacks stays "untested" (§10).
2. **Asm-based engine tests are skipped** where `cbc-asm` is not in the test resources (`CbcTest.MethodWithoutGcMapHasEmptyRecordAtEveryStatePoint` among them); a build of that tool into the test resources would turn the E13 guard on.
3. **No safepoint polls.** `gcpoint` on loop back edges is not emitted (§5.2). Needed only if C code ever runs inside a runtime that must stop it for a collection; not scheduled.
4. **Literal-table budget.** The backend neither counts literals nor splits large functions (Q3); a function with more than about 4 000 literal-consuming operands would overflow the engine's table. The estimate and design are `06-backend.md` §12.
5. **`noGcMap` in the code header.** With the compact header of `03-cbc-file-format.md` §19.1 the E13 rule can be stated in the file instead of inferred from `livenessInfo.Size() == 0 && StackAllocSigsCount() == 0`; saves nothing in size, removes an inference.
6. **Release-build behaviour of Q3/Q9.** Re-verify what a release engine does on literal-table overflow and unsupported `Convert` pairs (both asserts in debug builds).
