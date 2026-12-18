# 13 — Engine Changes

The CBC engine (`/home/user/dev/cbc-engine`, branch `cbc`) is not the unmodified upstream engine. This document is the catalogue of every change the compiler and linker rely on: what it is, why it exists, its exact run-time semantics, the tests that guard it, and what it means for the compiler side. It also lists the engine changes that were suggested and **not** made, with the compiler-side workarounds that therefore stay in force. It describes the engine; the compiler and lld halves of the same features are in the documents named under `Related:`.

Related: `01-cbc-platform-facts.md` (engine as a target), `02-isa-encoding.md` (encodings), `03-cbc-file-format.md` (image format), `06-backend.md` (lowering), `08-exceptions-and-sjlj.md` (fiber control block, EH), `24-lld-integration.md` (link and wrap), `25-cbc-native-libraries.md` (host ELF, trampoline table, native→CBC), `30-native-inputs-and-asm.md` (native table); engine-side design notes: `cbc-engine/agents/c2_calls.md`, `cbc-engine/agents/cbc_file_format.md`.

Paths are relative to `cbc-engine/` unless they start with `llvm/`, `lld/` or `cbc-stdlib-tests/`.

## 1. Baseline and rules

### 1.1 The engine and the delta

The engine is Cangjie's CBC interpreter (`libcbcengine`). Branch `cbc` is upstream `master` (rebased on `10c60fd6`) plus one squashed commit ("ClangCBC: engine support for the LLVM backend, C2 calls") and twelve follow-ups. `git diff 10c60fd6 cbc` is the exact delta: 81 files; most of the added lines are the engine's own design notes under `agents/`, tools and tests. The code delta is concentrated in `src/cbc` (rewriter, parser, emitter), `src/interpreter` (loop, shadow stack, trampoline registry, profiler), `src/runtimesupport/impl` (`entrypoint.cpp`, `standalone.cpp`), `src/arch_os/*/trampolines.S` and `src/engine` (image header, per-file dependencies).

The old fork `cbc-engine-initial-stage` is not a reference any more. Changes E1–E4 are small fixes of defects that master had at the time. E1 and E2 have since been fixed in master itself (§3.1, §3.2); E3, E4 and the safepoint fix (§9) exist twice: in `cbc` and as separate commits on branch `cbc-upstream-fixes` (master `820ea218` plus those fixes), prepared for submission upstream. Once upstream takes them they disappear from the delta.

Everything else is ClangCBC-specific and is only exercised by images that the LLVM backend writes.

### 1.2 Compatibility rules

* **Opcode numbers are never hard-coded** (§4.1). Group opcodes (`RegSymGroup` `0x46`, `RegGroup` `0x47` at the time of writing) and the top-level table move when upstream inserts opcodes. The new instructions use free *selector* values of the two group opcodes (`ld.fnptr`, `ld.native`, `lea.frame`, `alloca`, `stacksave`, `stackrestore`, `ld.fcb`) or are appended at the end of the top-level table (`call.c.indirect`, `call.c`).
* **No compatibility with older images or hosts, by decision.** The image header is 65 bytes and an image with another pool offset is rejected with a message (§8.3). The host descriptor carries a magic with an ABI version; a mismatch is `CBC_INCOMPATIBLE_HOST` (§8.2). The method-code header has two fields that Cangjie's own encoder does not write (§5.1), so an image produced by the Cangjie toolchain (57-byte header, no `untypedMemSize`/`usesAlloca`) is **not loadable** by this engine; only ClangCBC images are. A test of the version policy is the `stale-*` scenario of `cbc-stdlib-tests/native/run.sh` (§12).
* **Loud failure.** The group switches end in `FATAL("Should not reach here")` for a selector they do not know, the top-level switch in `FATAL("unknown CBC opcode")` (§3.4). An engine that lacks a new instruction therefore fails while it rewrites the first method that uses it, not by executing garbage.
* **RT bytecode is internal.** The engine rewrites CBC into an internal RT instruction set (`src/cbc/isa_rt.h`, `CBC_RT_OPCODES`), so adding RT opcodes (`CALL_C_I`, `CALL_C_N`, `SHADOW_*`, `LOAD_FCB`) has no effect on the image format.
* **Cangjie behaviour is unchanged.** Each change is either gated on `MethodAbiKind::C`, on a new opcode, or on a new header field, or only fixes behaviour that was already wrong.

## 2. Catalogue

| Id | Change | Status relative to upstream master | Compiler / lld consumer |
|---|---|---|---|
| **E1** | `Emitter::StoreFrame` long form uses `STORE_LONG_FRAME` (§3.1) | fixed in master | frames of up to 65 535 untyped slots |
| **E2** | `hasTailReg` counts float parameters that overflow to the stack (§3.2) | fixed in master (different form) | none for C methods (they always have a tail register, §6) |
| **E3** | method-ref and field-ref pool sizes are `uint32_t` (§3.3) | `cbc` only (also on `cbc-upstream-fixes`) | `CBCFileWriter` has no 65 535 reference limit |
| **E4** | unknown opcodes and stray prefixes are `FATAL` (§3.4) | `cbc` only (also on `cbc-upstream-fixes`) | none (safety fix) |
| **E5** | `ld.fnptr dst, @name`: the address of a C function: the trampoline of a CBC export or the resolver's native address (§4.2) | `cbc` only | `CBCAsmPrinter`, `CBCFileWriter` (name relocations) |
| **E6** | `call.c @name, stackWords` and `call.c.indirect reg, stackWords`; RT `CALL_C_I`, `CALL_C_N` (§4.3) | `cbc` only | `CBCTargetLowering::LowerCall`, `CBCAsmPrinter` |
| **E7** | `al = 8` before every native call (§4.4) | `cbc` only | variadic native calls need no `v*` redirection |
| **E8** | untyped memory in the frame, `lea.frame`, runtime `alloca` / `stacksave` / `stackrestore`, `ld.fcb` (§5) | `cbc` only | static/dynamic alloca lowering, `__cbc_fcb`, sjlj |
| **E9** | `ld.native dst, #i`, 65-byte header, 56-byte host descriptor (§4.5, §8) | `cbc` only | native table, wrap |
| **E10** | method ABI kind `C`, flag `EXPORTED`, C frame layout, two-register results (§6) | `cbc` only | `CBCFileWriter` flags, frame lowering |
| **E11** | trampoline tables, `engine_cxx_c2i` (native → CBC without a Cangjie runtime), direct I2N, standalone thread block (§7) | `cbc` only | `lld/CBC/CBCWrap.cpp` |
| **E12** | `engine_add_cbc_buffer`, incremental `engine_load`, per-image resolver, host checks (§8) | `cbc` only | launcher/wrap, product start-up |
| **E13** | an absent safepoint map is an empty record at every state point (§9) | `cbc` only (also on `cbc-upstream-fixes`) | `CBCFileWriter::codeBlock` may omit empty maps |
| **E14** | smaller items: optional helper package, diagnostics, profiler, tools (§10) | `cbc` only | tooling |

`E5` and `E6` are called by their historical ids in the other documents; both exist only in the by-name, signature-free form described here.

## 3. Small fixes E1–E4

### 3.1 E1 — `StoreFrame` long form

`Emitter::StoreFrame` used `STORE_LONG_REC` with base `IRZ` for frame offsets that do not fit 12 bits; the interpreter treats a zero base as "the offset is the whole address", so every frame store at offset ≥ 4 096 wrote to an absolute low address. The long form now emits `STORE_LONG_FRAME` / `STORE_LONG_FRAME_F` (`src/cbc/emitter/emitter.cpp`, `StoreFrame`), the mirror of the correct `LoadFrame` long path. Master contains the same fix.

Compiler impact: frames may use up to 65 535 untyped slots (the `u16` slot index of the encoding, `02-isa-encoding.md`); there is no "slot < 512" limit. Test: `MemoryAccess.TestFrame*` in `test/memaccess_test.cpp` cover frame access; no dedicated 600-slot test exists (not re-verified).

### 3.2 E2 — `hasTailReg` and float stack parameters

A method whose stack-passed parameters are all floating point must still have a tail register, otherwise a stack relocation of its prologue leaves the parameters dangling. `BuildAbiInfo` (`src/interpreter/code.cpp`) computes `hasTailReg = totalIntArgs > IREG_PARAM_PASSING_AMOUNT || totalFloatArgs > FREG_ABI_AMOUNT`; master reached the same result. Compiler impact: signature terms list exactly the lowered parameters; no dummy `I64` padding. For C-kind methods the question does not arise (§6).

### 3.3 E3 — reference pool sizes

`Reader::ReadRegion` (`src/engine/decode/reader.cpp`) read `methodIndexSize` and `fieldIndexSize` into `uint16_t`, so a file with more than 65 535 method or field references lost the high bits. Both are `uint32_t` now (`OffsetPool` and reference ids already were). The reference limit is 2^32 − 1; the program-splitting mode that the limit once forced is not needed. The `typeIdxSize` (`u16`, unused) stays. Test: none dedicated (the CJMP-Engine image has far more than 65 535 method references and is the practical test, `35-cjmp-engine-port.md`).

### 3.4 E4 — unknown opcodes

`IsaParserImpl::ParseOne` had no `default:`; a byte not in `ISA_OPCODES` did not advance the cursor and `ParseAll` looped forever. It now ends in `FATAL("unknown CBC opcode 0x%02x")`, and `Unreachable` (the handler of `_END` and of a second `WidePrefix`) is `FATAL("invalid CBC opcode (stray prefix or _END)")` (`src/cbc/isa_parser.cpp`). `tools/dis` stops hanging on corrupt input. No compiler impact (the backend never emits such bytes). Improvement not done: report the byte offset and method name, or fail the rewrite with `StopRewrite()` instead of aborting the process.

## 4. Opcode numbers and new instructions

### 4.1 Opcode numbers are generated, never hard-coded

`llvm/lib/Target/CBC/MCTargetDesc/CBCOpcodes.h` lists every top-level opcode, `RegSymGroup` selector and `RegGroup` selector. It is **generated** from `src/cbc/isa_opcodes.h` (`ISA_OPCODES`, `ISA_REG_SYM_GROUP_OPCODES`, `ISA_REG_GROUP_OPCODES`) by `tools/gen_cbc_opcodes.py`:

```
python3 tools/gen_cbc_opcodes.py src/cbc/isa_opcodes.h > llvm/lib/Target/CBC/MCTargetDesc/CBCOpcodes.h
```

Regenerate whenever the engine header changes; upstream appends and inserts opcodes every few weeks. All encoders (`CBCEncoding.cpp`, `CBCAsmPrinter.cpp`, `CBCFileWriter.cpp`) use its names. Values today: `RegSymGroup` 0x46, `RegGroup` 0x47, `CallCIndirect` 0xB6, `CallC` 0xB7; selectors `SymLoadNative` 5, `SymLoadFuncPtr` 13, `RegLeaFrame` 10, `RegAlloca` 11, `RegStackSave` 12, `RegStackRestore` 13, `RegLoadFCB` 14 (`RegFRet16` is 9). The engine's own disassembler tests (`CbcDisasmTest`, `LdNativeTest`) and `tools/isa-scan` follow the same header.

### 4.2 E5 — `ld.fnptr dst, @name`

```
46 [13:dst] uleb(nameOffset)        RegSymGroup selector 13        disassembly: ld.fnptr IR3, @<name>
```

`nameOffset` is a string-pool offset of the **C linkage name** (the writer patches a 5-byte padded ULEB, `CBCCompiledMethod::NameRelocs`). There is no method reference and no signature. The engine resolves the name while it rewrites the containing method (`IsaRewriter::LoadFuncPtr`, `ResolveCSymbol`):

1. a definition of this image with ABI kind `C` (names are unique in a linked image): the value is the **trampoline address** of that definition (`DynamicFunctionHandle::nativePtr`), a host-ELF address that native code can call (§7);
2. otherwise the image's resolver (`engine.ForeignLibs(fileId).FindSymbol`): if the address lies in the trampoline table of another loaded image, it is that image's trampoline (the handle's `nativePtr`); anything else is a real native address, passed through unchanged;
3. no result: the method fails to rewrite with "unresolved C symbol '<name>'" (reported at run time, when the method is first executed).

A definition without a trampoline (`nativePtr == 0`) also fails: "the address of '<name>' is taken but the function has no trampoline". The writer therefore must mark every address-taken function `EXPORTED` (`25-cbc-native-libraries.md` §8, `25` §7.1).

The value is baked into the RT code as a 64-bit immediate (`MovImm`); it is not a state point. It is stable for the life of the process and identical for every request of the same function. A CBC function pointer **is** the trampoline address, so it is directly callable from native code, and `call.c.indirect` recognizes it by a range check (§4.3, §7.2).

Tests: engine `TrampolinesTest.*` (§12); end to end `cbc-stdlib-tests/standalone/run.sh` (callbacks both ways, `qsort` with a CBC comparator), `cbc-stdlib-tests/abi-parity/run.sh`, `cbc-stdlib-tests/c/image-fixups.c` (function-pointer tables, `qsort` comparator). Compiler impact: function-address materialization is `ld.fnptr @name` in `CBCAsmPrinter`; `CBCFileWriter` marks address-taken functions as exports.

### 4.3 E6 — `call.c` and `call.c.indirect`

```
B7 uleb(nameOffset) uleb(stackWords)                call.c @name, stackWords
B6 [target:4][0:4] uleb(stackWords)                 call.c.indirect IRt, stackWords
```

Contract (the C2 contract; compiler side in `06-backend.md` §6, `01` §3.5): LLVM places every argument exactly where the host C ABI wants it (integer registers `IR1..IR6` on x86-64, `IR1..IR8` on AArch64, floats `FR0..FR7`, stack arguments in untyped slots `0..K−1`, `sret` in the host register), and the engine moves nothing. `stackWords` is the number of outgoing stack words of this call. The engine therefore needs no signature, no `Location` list and no method reference. Results are `IR1`, `IR2`, `FR0`, `FR1`; the callee-saved sets and clobbers are the backend's (`01` §3). The call is a state point.

`call.c` (`IsaRewriter::CallC`, name resolved as in §4.2):

| Resolved target | Emitted | Run time |
|---|---|---|
| a `C` definition of this image, or the trampoline of another image | `CALL_C_I <FuH literal>` | `ThunkOp::I2ICall`: direct interpreter-to-interpreter call, no native frame, tail register set to the caller's SP |
| a native address | `mov IR_ACC, addr; CALL_C_N IR_ACC, 8, stackBytes` | `ThunkOp::I2NCall` (§7.4) |
| none | rewrite failure "unresolved C symbol" | |

`call.c.indirect` emits `CALL_C_N target, 8, stackBytes` with the target taken from the register at run time:

1. `target == 0` raises `NoneValueException` (implicit exception, catchable inside the caller's exception region if the call is an `invoke`);
2. `RTSupport::Trampolines::Resolve(target)` hits (the address is an entry of a registered trampoline table): `I2ICall` through that function handle: no native code runs and no activation is nested;
3. otherwise `I2NCall` with the target, the vector-register count (§4.4) and the stack byte count packed into the thunk operand.

`stackBytes = stackWords * 8` must be at most 4 095 (the packed field is 12 bits wide); more is a rewrite failure "too many outgoing stack arguments for a native call". The target register of `call.c.indirect` must not be one of the argument registers the compiler loads; with the identity staging of LLVM this holds.

The pre-C2 forms (`call.direct`/`call.indirect` with method references and `Location` lists, FOREIGN method definitions, `CALL_REG`, the mutex-protected `FunctionDescriptors` map, per-export N2C stubs through the Cangjie runtime) no longer exist; there is no descriptor region and no `FunctionDescriptors` class.

Tests: `cbc-stdlib-tests/run.sh` (examples and GCC torture), `standalone/run.sh` ("unresolved C symbol is named"), `abi-parity/run.sh` (about forty signatures in every direction between native code and CBC, both `-O0` and `-O2`); `llvm/test/CodeGen/CBC` for the encodings.

### 4.4 E7 — `al` before native calls (x86-64)

The SysV x86-64 ABI requires the caller of a variadic function to put an upper bound of the vector registers used into `al`; glibc's `printf` family skips spilling `xmm0..xmm7` when it is zero, and `va_arg(ap, double)` then reads garbage. Every native call of C-kind code now passes the vector-register count in the packed I2N operand (`EmitCallCN`: the constant 8, `VECTOR_REGISTERS`) and the I2N adapter (`engine_c_abi_adapter`) sets `al` from it; non-variadic callees ignore `al`. AAPCS64 (Linux, Android) passes variadic arguments like named ones and has no equivalent.

Compiler impact: floating-point variadic native calls are plain calls; the `v*` redirection is not needed (it survives only for CBC wrappers that represent the address of a native variadic function, `07` §1.4). No test of its own beyond `printf("%f")` in the end-to-end suites.

### 4.5 E9 — `ld.native dst, #i`

```
46 [5:dst] uleb(index)               RegSymGroup selector 5 (was Unused2)       ld.native IR5, #3
```

`dst` receives entry `index` of the **native table** of the image's host ELF: the address of a function or variable that the product itself defines natively (native inputs, the partition's `__cbc_nat.*` functions and `__cbc_shared.*` slots; design `30-native-inputs-and-asm.md`, `30-native-inputs-and-asm.md`). The table was paired with the image when it was bound (§8.2) and is final then (the dynamic loader has applied every relocation before `dlopen` returns). `IsaRewriter::LoadNative` emits `MovImm dst, hostNatives[index]`; an index outside the table or a null entry is a rewrite failure that names the index. A call to such a function is `ld.native` followed by `call.c.indirect`. The point of the design is that the product's native symbols, hidden ones included, need no `dlsym`, no `-u` / `--export-dynamic-symbol`, and no "hidden native symbol" restriction.

Pieces: `src/cbc/isa_opcodes.h` (`LoadNative` replaces `Unused2`), `isa_parser.*`, `isa_disasm.cpp`, `tools/isa-scan`; header and descriptor in §8. Tests: `LdNativeTest.Disassembles`, `LdNativeTest.OldUnusedSlotIsTheNewInstruction`, `HostDescriptorTest.LayoutIsTheWrapsLayout` (`test/ld_native_test.cpp`); end to end `cbc-stdlib-tests/native/run.sh` (`hidden-table*`, `table-*`, `stale-*`) and `run-android.sh` (`nat_hidden`).

## 5. E8 — frame memory and the runtime shadow stack

Fiber stacks do not move (`01` §7), so a local whose size is known when the frame is built can live in the frame. Only dynamic `alloca` and VLAs need a side stack, and the compiler does not own it: no reserved register, no prologue, no landing-pad reload. The architecture is `04` §5; this section is the engine side.

### 5.1 Method-code header

After `mayHaveNativeCalls` and before `codeSize` (`03` §8.1):

```
uleb untypedMemSize     // bytes, multiple of 16; 0 if none
u8   usesAlloca         // 0 or 1
```

A size that is not a multiple of 16, or a `usesAlloca` other than 0 or 1, is `FATAL` at load (`Reader::Read<Code>`). `ExecBytecodeInfo` carries `watermarkOffset` and `usesAlloca` for the assembly (`EXEC_BYTECODE_INFO_*_OFFSET` in `src/asm_export.h`, `static_assert`ed).

### 5.2 Frame layout

`MakeFrameLayout` (`src/cbc/isa_rewriter.cpp`) lays the static frame out bottom-up as: untyped slots; (if `untypedMemSize > 0`) padding to 16, then the **untyped memory block** (`untypedMemOffset`); typed slots; (if `usesAlloca`) an 8-byte **watermark slot**, engine-private, for the shadow cursor saved on entry (bytecode cannot address it); one more 8 bytes when needed to keep the block 16-byte aligned at the 16-byte-aligned frame end; saved registers. A zero size adds no block and no gap, so a Cangjie frame is unchanged. For C-kind methods the frame is additionally padded below the untyped slots to a multiple of 16 so that untyped slot 0 is exactly at SP, which is where the outgoing stack arguments of calls live (§6). `FrameLayout` exposes `UntypedMemByteOffset(disp)`; offsets are end-of-frame relative and computed in signed 64-bit (`FrameLayout.UntypedMemOffsetUsesSigned64BitMath`).

### 5.3 Instructions

`RegGroup` selectors (encoding style `02` §4.8):

| Sel | Bytes | Effect |
|---|---|---|
| 10 | `47 [10:dst] u32 disp` | `lea.frame`: rewritten to the frame `lea` of `LoadStackRec` at `untypedMemOffset + disp`. `disp >= untypedMemSize` is `FATAL` at rewrite (a compiler bug). Not a state point. No new RT opcode |
| 11 | `47 [11:dst] [size:alignLog]` | `alloca`: `align = 1 << alignLog`, `alignLog` in 4..12; RT `SHADOW_ALLOCA`. Not a state point |
| 12 | `47 [12:dst]` | `stacksave`: `dst` = current cursor, or 0 if this thread has never allocated; RT `SHADOW_SAVE` |
| 13 | `47 [13:src]` | `stackrestore`: frees allocations newer than the token in `src`; RT `SHADOW_RESTORE` |
| 14 | `47 [14:dst]` | `ld.fcb`: `dst` = the fiber-control-block pointer of the current thread state; RT `LOAD_FCB` |

An `alloca`, `stacksave` or `stackrestore` in a method with `usesAlloca = 0` is `FATAL` at rewrite ("method uses alloca or stacksave but usesAlloca is 0"): the frame has no cursor slot. `ld.fcb` is a run-time load because methods are rewritten once and shared across threads and fibers; the address cannot be baked.

### 5.4 Shadow stack

The state is per thread of execution, in `ThreadState { void* fcb; ShadowCursor shadow; }` (`src/interpreter/ectype.h`), next to but not inside the FCB that CBC code writes. A hosted fiber owns one (`InitFiberControlBlock`, allocated with the `Ectype`); in standalone mode the per-thread block owns it and every activation of the thread points at it (§7.5). Implementation: `src/interpreter/shadow_stack.cpp`.

```cpp
struct ShadowSegment { ShadowSegment *prev; uint8_t *base /* incl. guard page */, *usable /* base+page */, *end /* initial cursor */; };
struct ShadowCursor  { ShadowSegment *top; /* null until the first alloca */ uint8_t *sp; };
```

`alloca(size, align)`:

1. `alignLog` outside 4..12, a size that overflows, or a request above 1 GiB is fatal ("shadow stack overflow"; the cursor is unchanged). `size` is rounded up to `align`. Size 0 returns the aligned current `sp` (mapping one segment first if `top` is null) without moving it.
2. The stack grows down: `new_sp = align_down(sp - size, align)`.
3. If `top` is null or `new_sp < top->usable`, a new segment is mapped and linked (`prev = top`): usable size `max(64 KiB, 2 × previous usable, request)` rounded up to 64 KiB, `PROT_NONE` for the first page and read/write for the rest (`MAP_PRIVATE | MAP_ANONYMOUS`); the previous segment stays mapped; `mmap`/`mprotect` failure is the same fatal overflow with the old cursor restored.
4. `sp = new_sp` is published and returned.

`stacksave` returns `sp`, or 0 when `top` is null. `stackrestore(token)`: `token == 0` unmaps every segment and clears the cursor (a no-op when `top` is null); `token == sp` is a no-op; a `token` in the current segment above `sp` sets `sp = token`; a `token` in an older segment unmaps every newer segment, makes that segment `top` and sets `sp = token`; a token below `sp` in the current segment, or in no live segment, is fatal.

### 5.5 Entry, return, unwind

On creation of a fiber or thread state the engine `calloc`s a 64-byte FCB (magic header, never moved) and clears the cursor. Prologue (`perform_2i_call`, after the frame-zeroing loop, only when `usesAlloca`): `engine_shadow_save` stores the current cursor token into the watermark slot. Normal return and `.Lunwind_top_frame`: `engine_shadow_restore` of the saved token before the frame is released. A handler frame is not popped, so its slot is left alone; restoring a token that bytecode already restored is a no-op (§5.4). Both x86-64 and AArch64 `trampolines.S` carry this code.

### 5.6 Tests and compiler impact

Engine: `FrameLayout.UntypedSlotOffsetIsEndRelative`, `FrameLayout.UntypedMemOffsetIsEndRelative`, `FrameLayout.UntypedMemOffsetUsesSigned64BitMath`, `ShadowStack.AllocSaveRestoreAndGrowth` (allocation, 16-byte alignment, a request larger than 64 KiB in a second segment, restore to a token and to 0, two thread states with different FCBs) in `test/shadow_stack_test.cpp`. End to end: `cbc-stdlib-tests/run.sh` (GCC torture alloca/VLA cases, `c/setjmp*.c`, C++ exceptions). No engine unit test drives `lea.frame`, the `usesAlloca = 0` check or unwinding through an `alloca`'ing frame (not re-verified end to end beyond the suites).

The C target lowers static allocas to `lea.frame` and dynamic allocas to the three shadow instructions (`06` §7); `IR13` is callee-saved; the crt maps no shadow stack; `__cbc_fcb` lowers to `ld.fcb`; landing pads do not reload a stack pointer; the sjlj pad does `stackrestore` the token saved at `setjmp` (`08` §8).

## 6. E10 — C-kind methods

Every ClangCBC method definition has ABI kind `C` (`MethodAbiKind::C`, value 7): method-definition flags `abiKind << 12` = `0x7000`, method-reference flags `7 << 3`; `Reader` maps them. `EXPORTED` (method flag `0x8000`) marks a method that gets a trampoline (§7.1). Consequences in the engine, all gated on the kind:

* **Signature unused.** `BuildAbiInfo` (`src/interpreter/code.cpp`) returns, for kind `C`, "all integer and float parameter registers, tail register present, no managed references, no `sret`" whatever the signature says. The writer gives every definition the shared `FUNCTIONAL(0 params, I64)` term (`03`, `01` §5). Native-code frames never hold managed references and the GC never walks C frames for roots (`gcpoint` is not emitted, §9).
* **Frame.** Outgoing stack arguments are untyped slots `0..K−1` with slot 0 at SP; the frame is padded to a multiple of 16 to make it so (§5.2). `K` is `maxCalleeStackArgsCount` of the method code (the engine prints it; the compiler writes it).
* **Tail register.** I2I into a C method sets it to the caller's SP; C2I (§7.3) sets it to the native caller's stack-argument area. Incoming stack argument *k* is `[TAIL + 8k]`.
* **Results.** `IR1`, `IR2`, `FR0`, `FR1`. C2I copies them to `rax:rdx` / `xmm0:xmm1` (x86-64) or `x0, x1, d0, d1` (AArch64); the I2N adapter stores `rax, rdx, xmm0, xmm1` (x86-64) or `x0, x1, d0–d3` (AArch64) back. Registers beyond what the callee's return type uses are scratch. A two-register aggregate or `__int128` return therefore works; AArch64 HFAs of 3–4 members are demoted to `sret` by the CC tables (`01` §3.5).
* **Names.** A C name is unique per image: `call.c` / `ld.fnptr` look it up in the entry type of the calling method (`$cbc.ex:Entry.<hash>`, hash of method names and code sizes, so two images in one process never resolve each other's members; `01` §5), then in the image's resolver.
* **No helper package.** A ClangCBC image carries no `cangjie.runtime.cbcengine.helper`; the engine tolerates its absence (§10).

Aggregates, `byval`, `i128`, HFAs, `sret` placement, narrow-integer extension and variadic bookkeeping are the compiler's business entirely; the engine models none of them for C code (`06` §6, `21`, `01` §3.5). The earlier engine-staged design (a `Location` list per call, `StageForeignCallArgs`, a variadic label term) is gone, and with it the need for `CBCLowerByVal`.

## 7. E11 — trampoline tables and native → CBC

A CBC function pointer is the address of a **trampoline** in the image's host ELF. Native code (`qsort`, `pthread_create`, `atexit`, native fallback functions of `31-native-functions.md`) calls it directly; CBC code sees the same address through `call.c.indirect`, which recognizes it by a range check. Compiler/lld side of the table: `25-cbc-native-libraries.md` §8–§7 and `25` §7.1 (which functions get stubs, size).

### 7.1 Host ELF and descriptor

The wrap step (`lld/CBC/CBCWrap.cpp`) gives every image a host ELF (shared object or executable) with: a table of uniform entries (section `.cbc.tramp`, one per `EXPORTED` method, in the order of ascending method-definition offset, i.e. the order the writer emitted them), an array of handle slots (`.bss`, written by the engine), one universal C2I stub, optionally the native-table, and the descriptor `__cbc_host` (`src/interpreter/trampolines.h`):

```cpp
struct HostDescriptor {        // 56 bytes, no padding, both architectures
  uint32_t magic;              // 'C' 'B' 'H' + host ABI version (CBC_HOST_MAGIC = 0x01484243)
  uint32_t stride;             // bytes per trampoline, a power of two (16; 8 on AArch64 when the product is not BTI-guarded)
  const void* trampolines;     // first entry
  void* const* handles;        // `count` slots, written by the engine, read by the universal stub
  void* const* natives;        // `nativeCount` addresses of the product's native symbols; null if none (§4.5)
  uint32_t count, nativeCount; // exports, native symbols
  uint64_t exportsHash, nativesHash;  // FNV-1a of the ordered names, each followed by NUL; 0 = unchecked
};
```

Each entry loads its index and jumps to the universal stub, which does `FuH = handles[(entry − trampolines) >> log2(stride)]; jmp [FuH + FUNCTION_HANDLE_C2CALL_OFFSET]`, with the handle in `rax` (x86-64) / `x9` (AArch64) and the native argument registers live. For a C-kind method `FuH->c2call` is `engine_cxx_c2i` (`src/interpreter/adapters.cpp`). The engine needs no knowledge of the stub layout: only `stride` is read, and the CBC startup code derives the same stride from two trampoline addresses (`07` §5).

### 7.2 The range registry

`RTSupport::Trampolines` (`src/interpreter/trampolines.{h,cpp}`) keeps up to `MAX_RANGES = 64` registered tables, append-only. `Register` rejects a descriptor with null table, zero count, or a stride that is not a power of two, and fails when the registry is full (`CBC_TRAMPOLINES_EXHAUSTED`). `Resolve(address)` returns the function handle of the export whose entry **starts** at `address` (an address inside an entry but not at its start returns null), or null. It is lock-free (acquire load of the count, then a linear scan), which replaces the earlier mutex-protected hash map: "is this pointer interpretable" is a range check. The static 1 024-entry direct/dynamic trampoline pools (`TRAMPOLINE_COUNT`) still serve Cangjie callers and are not used by ClangCBC, so their size is irrelevant to it.

### 7.3 Native → CBC: `engine_cxx_c2i`

Entry from a trampoline (`src/arch_os/*/trampolines.S`), no Cangjie runtime involved:

1. save the native callee-saved registers (`rbx, r12–r15` / `x19–x28`), including `TLS_REG` (`r15` / `x28`), which the Cangjie C2I stubs deliberately do not restore;
2. allocate the `Ectype` **on this frame** (`ECTYPE_SIZE` = 272 bytes, zeroed, magic word set; `static_assert(sizeof(Ectype) == ECTYPE_SIZE)`), `ECTYPE_REG := &ectype`;
3. copy all argument registers into `iregs`/`fregs` (always all of them);
4. `TLS_REG := engine_cxx_thread(sp)`, the per-thread block (§7.5); the ectype points at its `ThreadState`;
5. `TAIL_REG` := the native caller's stack arguments; call `perform_2i_call` (shared with hosted mode);
6. copy `IR1`, `IR2`, `FR0`, `FR1` to the host result registers, restore the saved registers, return.

Each native → CBC activation has its **own** register file because the `Ectype` lives on the stack. The stub lies inside `[engine_c2i_call_pc_start, engine_c2i_call_pc_end)`, the range that exception unwinding uses to recognize "the next frame is a C2I adapter".

### 7.4 CBC → native

`CALL_C_N` returns `ThunkOp::I2NCall`. The thunk dispatches on `is_cxx_thread` (the first word of `[TLS_REG]` is `CBC_THREAD_MAGIC`): in standalone mode it calls `engine_c_abi_adapter` directly on the thread's stack (no stack switch, no GC-safe region, since the interpreter runs on the native stack and C code touches no managed object); in hosted mode (a Cangjie runtime owns the thread) it goes through the runtime's `engine_i2n_stub` as before. The adapter loads **every** integer argument register (6 on x86-64, 9 on AArch64 including `x8`) and all eight FP registers from the `Ectype`, copies `stackBytes`, calls the target, and stores the result registers back (§6). Stack bytes must be a multiple of 8, at most 4 095.

### 7.5 Threads, stack range, exceptions

* **Thread block** (`src/runtimesupport/impl/standalone.{h,cpp}`): `thread_local CbcThread { magic, stackGuard, …, stackBorder (offset TLS_STACK_BORDER_OFFSET), stackLo, stackHi, ThreadState }`, created on the first entry of a thread; its destructor releases the shadow stack and the FCB at thread exit. Every activation of the thread shares the thread's FCB and shadow cursor, so an `alloca` of an outer activation stays valid while a callback runs.
* **Stack range.** The first entry reads `pthread_getattr_np` and stores `[lo, hi)` and `stackBorder = lo + guard`. Each later entry compares `sp` with the range. If `sp` is outside (the code is running on a cjthread stack that the Cangjie runtime owns, on Linux/Android where its C2N stub does not switch stacks), the engine asks the runtime (`CJ_CJThreadStackAddrGet` / `CJ_CJThreadStackBaseAddrGet`, looked up in the global scope and by `dlopen("libcangjie-runtime.so", RTLD_NOLOAD)`, retried on each miss because the runtime may load later) and uses that range for the activation. A stack the engine does not know is fatal ("CBC was entered on a stack the engine does not know": signal alternate stacks, `makecontext` coroutines).
* **Overflow.** `.Lstack_overflow` fires when a new frame would come within `ADDITIONAL_STACK_SPACE` (64 KiB, `src/asm_export.h`) of `stackBorder`; standalone mode calls `engine_cxx_stack_overflow`, which is fatal ("stack overflow in interpreted code"). The margin also covers the lazy rewrite of a callee (about 8–10 KiB of native frames), exception handling and the native callees themselves, which share the thread stack; a thread that runs CBC needs about 128 KiB at least.
* **Exceptions.** There are no Cangjie exception objects: a CBC `throw` is `nullcheck IRZ`; the implicit thrower `engine_cxx_implicit_thrower(kind)` returns a distinct never-dereferenced token per kind (`0x1000 + 16·kind`), enough for the marker-exception protocol (`08` §3); the payload lives in the FCB. An exception that is not handled inside the activation and would leave it is fatal (`engine_cxx_uncaught_exception`: "a CBC exception escaped to native code"); exceptions cannot cross native frames, so a callback must catch (the C++ entry and callbacks catch and terminate, `08` §4, §6).

### 7.6 Native callbacks into CBC: what works today

Supported and tested (x86-64 Linux, and the arm64 variants on an Android device): native code calling an exported CBC function through its trampoline address, including stack arguments, ten integer arguments, `double`, two-register returns; `qsort` and `bsearch` with a CBC comparator; `pthread_create` of a CBC thread routine; several native threads entering CBC concurrently (one thread block each); a CBC library used by a native program; a CBC executable calling a CBC library; nested CBC → native → CBC. A process may host a Cangjie runtime next to C++ CBC; C-kind code does not consult it.

Not supported: an exception crossing a native frame (fatal, §7.5); a first entry on a thread from a signal handler (the thread block is created lazily and the first entry is not async-signal-safe); entry on a stack the engine cannot identify (above); interleaving with managed (Cangjie bytecode) frames that hold references in non-volatile registers across a C callback, which is untested.

Leftovers from the fork-era N2C path: `engine_enter_via_n2c`, `engine_n2c_c2i_body` and the `engine_n2c_stub` slot (filled from `CJ_MCC_N2CStub` in `rt_syms.cpp`) are still assembled but no C++ code or trampoline uses them; see §13.

### 7.7 Tests

Engine (`test/trampolines_test.cpp`): `TrampolinesTest.ResolvesEveryEntryAndOnlyEntryStarts`, `.RejectsMalformedDescriptors`, `.TwoImagesHaveSeparateRanges`. `test/native_shared_library_test.cpp` (`DlopenDlsymDefaultVisExport`, `QsortWithCbcComparator`, `PthreadCreateCbcStart`, `CallCIndirectIsI2I`, `GcNestedN2CAndException`) skips unless `CBC_TEST_SHARED_LIB` names a `-fcbc -shared` DSO that exports the probe functions (`foo`, `run_indirect_i2i_test`, `run_gc_nested_exc_test`, …); no such DSO source exists in the LLVM repository tests, so these tests are effectively not run (their names are from the retired N2C-through-runtime design). End to end: `cbc-stdlib-tests/standalone/run.sh` (embedded library with a native client, remote CBC with `--cbc-host-only`, CBC executable calling a CBC library, no Cangjie runtime in a CBC executable, unresolved symbol), `abi-parity/run.sh` and `run-android.sh`, `native/run.sh`, `run.sh`.

## 8. E12 — image binding and the load API

### 8.1 API (`include/cbc_engine.h`)

* `engine_add_cbc_buffer(bytes, size, CbcDlsym resolver)`: registers an in-memory CBC (the caller keeps `bytes` alive for the process) together with the symbol namespace it runs in. The resolver is asked for `__cbc_host` and for every native symbol the image calls; use `engine_preset_in_library_resolver(&r, handle)` with the `dlopen` handle of the host ELF. Allowed at any time; takes effect at the next `engine_load`. The CBC may come from anywhere (embedded in the ELF, downloaded later); the host ELF ships with the application and must match.
* `engine_load()` is callable repeatedly: the first call loads the file inputs (`engine_set_cbcpath`, `engine_set_main_cbc`) and every buffer added so far, each later call binds the buffers added since (file inputs and global options stay frozen). Binding pairs the exports with the trampolines of the host ELF; it **does not run** `__cbc_lib_start`: the caller does (the host ELF's `.init_array` for an embedded CBC, the application for a remote one). `engine_load` parses `CBCOPT` (and, on Android, the property `debug.cbc.opt`) once for hosts that are not launcher-driven.
* New status `CBC_INCOMPATIBLE_HOST`. The earlier `engine_load_buffer` / `engine_initialize` / launcher DSO mode of the fork are gone.
* Per-image symbol resolution: `Engine::AddFile` gives each added file its own dependency lists and resolver (`Engine::Dependencies(fileId)`, `ForeignLibs(fileId)`), so two images in one process resolve through their own hosts; the dynamic libraries of `cbc.aotDeps`/foreign libs are opened `RTLD_GLOBAL` so that guest `dlsym(NULL, …)` finds their globals.

### 8.2 `BindBuffer` checks (`src/runtimesupport/impl/entrypoint.cpp`)

For each buffer: look up `__cbc_host` in the resolver; add the file under the host's path (so that `engine_set_main_cbc(<that path>)` selects it); collect the `EXPORTED` methods by ascending definition offset; split the NUL-separated native list of the header; require its length to equal `nativeCount`; then check the host: magic (including the ABI version), `count` equal to the number of exports and `exportsHash` equal to the hash of their linkage names, `nativeCount` and `nativesHash` likewise (also when the image has natives and the host has no table). Any mismatch is `CBC_INCOMPATIBLE_HOST` with a message naming both counts. On success each export's handle gets `nativePtr = tramp + stride·i`, is stored in `handles[i]`, the range is registered (§7.2), and `file.hostNatives` / `hostNativeCount` are set for `ld.native`. An image without exports and natives needs no host.

### 8.3 Image header

The header is 65 bytes: the original 57 bytes, then `nativeNames` (s32 string-pool offset, −1 if none) and `nativeCount` (u32) after `coverageId`; `POOL_OFFSET_ADJUSTMENT` is 65. An image whose `poolOffset` differs is rejected with "pool offset N, expected 65: it was built by an older toolchain". The dependency slots (`aotDeps`, foreign libraries) are not written for ClangCBC images: their native symbols come from the host ELF's `DT_NEEDED` closure through the resolver (`25` §-). The byte-level format is `03-cbc-file-format.md`.

## 9. E13 — absent safepoint maps

`CBCFileWriter::codeBlock` writes a safepoint record per state point only for a method that has typed slots; every other method (all C/C++ code) writes a zero-length map, which saves about 2.8 MiB on the CJMP-Engine image. The writer's rule is an engine contract: **a method that has no typed slots and no GC map has an empty record (no registers, no references, the rewriter's own `paramRefSlots`/`paramRecSlots`) at every state point.**

Why it is needed: the GC readers (`VisitGCFrameRoots`, `FindPositionalInfo`) require a record at every state point, and `VisitGCFrameRoots` updates the register-location table (`UpdateRegLocations` from the method's `savedIRegs`) only after it has found one. Without a record the update was skipped for every C/C++ frame on the stack, so a managed frame above a C frame that kept a reference in a non-volatile register would be scanned with a stale register file (wrong or unmoved reference), and every C/C++ frame logged an error per collection and per stack expansion.

Implementation: `CalculatePositionalGCInfo` (`src/cbc/isa_rewriter.cpp`) computes `elided = livenessInfo.Size() == 0 && code.StackAllocSigsCount() == 0` and, for an elided method, creates an entry for every state point; a method with typed slots, or with some but not all records, keeps the old rule (a missing record is skipped and reported). `Code::StackAllocSigsCount()` is `const`. The image is unchanged; the maps stay at 0.14 MiB.

Test: `CbcTest.MethodWithoutGcMapHasEmptyRecordAtEveryStatePoint` (`test/cbc_test.cpp`, `TEST_ASM`; skipped when `cbc-asm` is not in the test resources, and it guards the record rather than proving the elision path). The failing scenario (a managed frame holding an object in a non-volatile register, a C function that saves it, a callback into managed code that collects) has no reproducer yet: no mixed image exists in the tree; the CJMP-Engine port has no interpreted managed frame above a C++ frame (`35-cjmp-engine-port.md`). The compact code header of `03` §19.1 would state the rule in the file (a `noGcMap` flag) instead of inferring it. Engine-side description of the contract: `01` §5.1.

## 10. E14 — smaller engine-side items

* **Helper package optional.** A method that fails to prepare is normally replaced by a thrower from the Cangjie helper package (`$P$cangjie.runtime.cbcengine.helper`). `EnsureHelpersPrepared` now checks `HelperPackageIsLoaded`; without it nothing is prepared and `FunctionHandleManager::HelpersAvailable()` is false, so such a failure stops in `GetHelper` with "engine helper is unavailable: the cbc image set has no … package" instead of an assertion. A ClangCBC image has no helper package.
* **Standalone type info.** Without a Cangjie runtime (`MetaInfo::HasCangjieRuntime()` false) the string-literal type info is a static placeholder (C-kind code never reads the header word).
* **Diagnostics.** `FATAL`/assertion messages go to logcat on Android; the field-type-mismatch error names the type and field; `DescribeMethod(handle)` builds a method name on demand for diagnostics.
* **Sampling profiler** (`src/interpreter/profiler.{h,cpp}`): options `cbc.profile.ms` (sampling period; 0 = off, then one flag load per interpreted call) and `cbc.profile.report.s`; the busiest functions and stacks are logged (logcat tag `cbc-prof` on Android, stderr elsewhere); method names need `cbc.debug.method.names=true`.
* **Tools.** `tools/gen_cbc_opcodes.py` (§4.1), `tools/isa-scan` (an `IsaParser` client that collects pool offsets from `InitString`), `tools/cbc_stats.py` (byte accounting of an image, used by `39-cjmp-engine-size.md`; refuses a layout it does not know), `tools/extract_cbc.py` (extracts the embedded `__cbc_blob` image, 65-byte header, from a wrap product), `tools/dis` (disassembler).
* **Build.** `./build.sh` builds `libcbcengine`, `disasm` and the launcher helper into `$CANGJIE_HOME`; tests run through `python3 build.py build … --run-tests` (engine `AGENTS.md`); Android through `python3 build.py build --target-os android --target-arch aarch64`.

## 11. Suggested engine changes that were not made

The compiler-side workaround stays in force for each of these.

| Suggestion | Workaround that stays | Where |
|---|---|---|
| signed displacement in the `LoadRec`/`StoreRec` long forms | fold only displacements in `[0, 2^32 − 1]` (`cbcSelectAddr` in `CBCISelDAGToDAG.cpp`; the engine truncates offsets to `uint32`) | `06` §4.5 |
| the load kinds `LD_U8TO64`, `LD_U16TO64`, `LD_U32TO64`, `LD_S8TO64`, `LD_S16TO64` (only `LD_S32TO64` is implemented among the `*TO64` kinds) | use only the supported load kinds, extend explicitly | `02` §3 |
| `FrameDescProvider` reads `SourceFullName` when only `SourceFile` is set (not re-verified) | emit both tags or neither | `03` §8.2 |
| raise `TRAMPOLINE_COUNT` (1 024) or allocate executable trampoline pages at run time | not needed: per-image tables of uniform entries live in the host ELF's text and have no engine-side cap (only 64 images, §7.2) | §7 |
| a non-executable in-engine descriptor region for function pointers (the original E5) | rejected: it made native → CBC a `SIGSEGV` by construction; function pointers are executable trampolines. Do not reintroduce a descriptor region or a mutex-protected pointer map | §4.2, §7 |
| static initial values, raw-address atomics, `argc/argv` to `main`, skipping the frame-zeroing loop, zero-extended 32-bit results, more math operations, jump tables, throwing stubs (all not re-verified) | the compiler workarounds of `04`, `07`, `10` (e.g. a 64-bit test of a 32-bit value is preceded by an explicit extension: 32-bit engine operations leave the upper half unspecified) | |

Done since, no workaround needed any more: second result registers (§6), `al` for variadic calls (§4.4), reference counts above 65 535 (§3.3), `StoreFrame` offsets (§3.1), frame memory and `alloca` (§5), a version check of image and host (§8).

## 12. Engine tests and how to run them

Unit tests are one binary, `cbc_test` (`test/CMakeLists.txt`). With the Cangjie SDK environment sourced: `python3 build.py build --target-os linux --target-arch x86_64 --build-type debug --run-tests -j 24` (configures `output/linux_x86_64`, builds and runs through CTest, installs nothing); one test: `output/linux_x86_64/test/cbc_test --gtest_filter='LdNative*'`. `TEST_ASM` tests are skipped when `cbc-asm` is absent; that is expected. The tests that belong to this document: `FrameLayout.*`, `ShadowStack.*` (§5.6), `TrampolinesTest.*` (§7.7), `LdNativeTest.*`, `HostDescriptorTest.*` (§4.5), `CbcTest.MethodWithoutGcMapHasEmptyRecordAtEveryStatePoint` (§9), `NativeSharedLibraryTest.*` (§7.7, effectively skipped).

End-to-end tests live in the LLVM repository and use the engine as a black box: `cbc-stdlib-tests/run.sh` (examples, GCC torture, C++ library tests), `standalone/run.sh`, `abi-parity/run.sh` and `run-android.sh`, `native/run.sh` and `run-android.sh`, `cjmp-engine/` (`35-cjmp-engine-port.md`). Nothing in the engine tests E3, E4 (§3) or the `usesAlloca = 0` check (§5.3) directly.

## 13. Open items and potential improvements

* **Dedicated tests** for E3 (70 000 method references), E4 (`EXPECT_DEATH` on `0x95`, a lone prefix, `_END`), the `lea.frame` bounds check and the `usesAlloca = 0` check, unwinding through an `alloca`'ing frame, and the GC reproducer of §9 (managed frame above a C frame); unit test of `VisitGCFrameRoots` with a hand-built `ExecBytecodeInfo`. Estimate: a day for the cheap ones; the mixed-image reproducer needs a Cangjie-compiled caller.
* **Remove the fork-era N2C entry points** (`engine_enter_via_n2c`, `engine_n2c_c2i_body`, `engine_n2c_stub` and its `rt_syms.cpp` binding) and the stale `NativeSharedLibraryTest` probes, or give them a DSO in `cbc-stdlib-tests`.
* **Lazy function handles for trampolines** (`25` §7.6): `BindBuffer` acquires a handle and writes a slot for every export at load (66 275 on the CJMP-Engine image, 0.51 MiB of `.bss`). A null slot handled by the universal stub and by `Resolve` would remove the start-up work; separate engine task, measure start-up before and after.
* **Image format v2 and call by definition** (`03` §19.3, `03` §19.2–§6): a header dialect bit, a flat C-method table, a compact code header with a `noGcMap` flag, two new opcodes; engine files affected are `cbc_file.{h,cpp}`, `decode/reader.cpp`, `engine.cpp` (`FindMethodInType`), `entrypoint.cpp` (exports), `isa_*`, `isa-scan`, `cbc_stats.py`, `extract_cbc.py`. Not implemented; the compact-name phase (`03` §12.3) needs no engine change. Estimated saving 3.8 MiB raw of the CJMP-Engine index (`03` §19.3).
* **Loading Cangjie-compiled CBC** is not possible (57-byte header, no `untypedMemSize`/`usesAlloca` fields in the Cangjie encoder, which `cbc_compiler` would have to write); only relevant if Cangjie programs and ClangCBC images are to share one engine again.
* **Exact `byval`/Darwin packing**: not needed for C2 (LLVM does the placement); the Apple port has the Darwin stack-packing residue (`cbc-engine/agents/rebase_onto_master.md`).
* **Unknown-opcode diagnostics** (§3.4): include offset and method, fail the rewrite instead of aborting.
* **Rebase** of `cbc` onto the current upstream master (the `cbc-upstream-fixes` base is two merges ahead of it); procedure in `38-building-cjmp-engine-with-cbc.md` §11a.
