# 13 — Accepted Engine Changes

> **Superseded in part by C2 (2026-11-30, see `29-c2-calls.md`):** §6–§9 and §13 (the rebased C1 design): replaced by 29 and `cbc-engine/agents/c2_calls.md`.


The original plan treated the engine as immutable. Eight engine changes have since
been accepted and **are implemented on the `cbc` branch** of
`cbc-engine-initial-stage` (`add2c976`, forked from `4e4a8ed8`). E1–E7 are small;
E8 is the frame-memory and runtime-alloca change. This file specifies each one
as it exists on that branch, states what it changes for the compiler, and lists
the suggestions that were **not** accepted, whose compiler-side workarounds therefore stay.

E5 was originally specified as a non-executable in-engine descriptor region with
native→CBC out of scope. That design was replaced on `cbc` by **N2C stubs**:
every exported CBC method has a host-ELF callable entry that enters the
interpreter, and `ld.fnptr` of a CBC method returns that stub address.
§6, §8 and §9 below describe the N2C design, not the discarded descriptor region.

> **Rebased onto engine master (2026-11-23).** The `cbc` branch was squashed and rebased onto
> `origin/master` (`b3fe6bbb`). Calls, opcode numbers and several image fields changed, so
> §1 (no renumbering), §7 (E6) and §10 (E7) below describe the fork-era design. The
> current design is in **§13**; read it first.

Paths are relative to `cbc-engine-initial-stage/` unless stated otherwise. Line numbers
refer to the `cbc` branch unless noted.

## 0. Summary

| Id | Change | Size | Removes from the compiler plan |
|---|---|---|---|
| **E1** | `Emitter::StoreFrame` long form uses `STORE_LONG_FRAME` instead of `STORE_LONG_REC` | 1 line | the 512-untyped-slot store limit, the frame-offset < 4 096 rule for typed slots, the `CBCVerifyFrame` slot check |
| **E2** | `BuildAbiInfo` sets `hasTailReg` when float parameters overflow to the stack | 1 line | the dummy-`I64` padding of signature terms |
| **E3** | method-ref and field-ref pool sizes read as `uint32_t` | 2 lines | the 65 535 reference limit and the program-splitting mode it forced |
| **E4** | the bytecode parser rejects unknown opcodes and stray prefixes with `FATAL` | ~5 lines | the infinite-loop failure mode (a safety fix; the compiler never emits such bytes) |
| **E5** | new instruction `LoadFuncPtr dst, @mref` (`RegSymGroup` selector 13): the native address of an AOT function, or a CBC method's **N2C stub** (`DynamicFunctionHandle::nativePtr`) — a C-callable host-ELF symbol that enters the interpreter (§6, §8) | rewriter + `nativePtr` + `FunctionDescriptors` map | the AOT-static-field trick for native function addresses; every CBC function has a stable, native-callable address usable by E6, with no trampoline-table limit |
| **E6** | new instruction `CallIndirect reg` (`RegGroup` selector 9): `FunctionDescriptors::Lookup` hit → `DIRECT_CALL_2I`; miss → `DIRECT_CALL_2C`; null raises `NoneValueException` | ~40 lines | every dispatcher, every index-backed function pointer, the dispatcher calling convention and the trampoline budget |
| **E7** | `engine_i2c_call` (x86-64) sets `al = 8` before every native call (§10) | 1 instruction | the redirection of floating-point variadic native calls to `v*` variants (`printf("%f")` becomes a plain native call) |
| **E8** | untyped memory in the frame, `lea.frame`, runtime `alloca` / `stacksave` / `stackrestore`, freeing on return and unwind, `ld.fcb` (§11) | frame layout, five `RegGroup` selectors, shadow-stack runtime | the compiler-managed shadow stack, the reserved `IR13`, the startup `mmap`, the landing-pad reload of a stack pointer |
| **E9** | new instruction `ld.native dst, #i` (`RegSymGroup` selector 5): the address of entry *i* of the host ELF's native table; the image header grows to 65 bytes (`nativeNames`, `nativeCount`); the host descriptor `__cbc_host` is 56 bytes and its magic carries the host ABI version (§14) | ~120 lines | `dlsym` of the product's own native symbols, `-u` / `--export-dynamic-symbol` for them, the "hidden native symbol" restriction |

**Native→CBC is in scope** via N2C stubs (`engine_enter_via_n2c`, `engine_load_buffer`).
A CBC function pointer is the stub address; native code can `call` it. Remaining
runtime caveats (GC walk across native frames, exception unwind through native,
async entry) are listed in §8; they did not block shipping the stub.

**Not accepted (yet)** — the corresponding workarounds remain in force:

| Suggestion | Workaround that stays | Where |
|---|---|---|
| signed displacement in `LoadRec`/`StoreRec` long forms | fold only displacements in `[0, 2^31)` | `01` §12 Q5, `06` §4.4 |
| implement `LD_U8TO64`, `LD_U16TO64`, `LD_U32TO64`, `LD_S8TO64`, `LD_S16TO64` | use only the supported load kinds | `01` Q7, `02` §3 |
| `FrameDescProvider` reads `SourceFullName` when only `SourceFile` is set | emit both tags or neither | `01` Q12, `03` §9.2 |
| literal-table overflow as a release-mode rewrite failure | `CBCLiteralBudget` | `01` Q3, `06` §11 |
| raise `TRAMPOLINE_COUNT` (1 024), or allocate executable trampoline pages at run time | not needed: E5 returns per-method N2C stubs in the host DSO, which are ordinary ELF text and have no engine trampoline-table limit (§6, §8) | — |
| second result registers in `i2c`, static initial values, raw-address atomics, `argc/argv` to `main`, frame-zeroing skip, zero-extended 32-bit results, more math ops, jump tables, version checks, throwing stubs | all corresponding workarounds | `04`, `07`, `10` |

## 1. Compatibility rules for all changes

> **Superseded for opcode numbers (see §13).** Master inserted opcodes in the middle of the
> top-level table; every opcode after `Convert` changed value and `RegSymGroup` / `RegGroup`
> are now `0x46` / `0x47`. Only the *selector* values quoted below are still right.

* **No renumbering.** The top-level opcode table (`ISA_OPCODES`) is unchanged. E5, E6 and
  E8 use free *selector* values of the two group opcodes (`RegSymGroup` `0x44`,
  `RegGroup` `0x45`), so an old instruction still decodes as that instruction.
* **Loud failure on old engines.** An engine without the new selectors reaches the
  `default:` branch of the group switch (`FATAL("Should not reach here")`,
  `src/cbc/isa_parser.cpp:703`, `:724`) when it rewrites a method that uses them. The
  generated entry method contains `ld.fnptr` of `abort` (E5) and a dead `ld.fcb` (E8),
  so the failure happens while rewriting the entry, before any user code runs. E1–E4 and
  E7 cannot be detected this way. All eight changes ship as one engine patch, and
  programs document the minimum engine revision in the linker map and release notes.
* **The Cangjie producer gains two zero fields.** It never emits the new selectors. E1–E4
  only fix behaviour that was already wrong or undefined. E7 only sets a register that
  the SysV ABI defines as an upper bound and that non-variadic callees ignore. E8 inserts
  `untypedMemSize` and `usesAlloca` into the method-code header (§11); the Cangjie
  encoder writes `0, 0` there in the same patch. There is no version byte, so an old
  encoder and an E8 reader are not a supported pair — CI pins them together.
* **RT bytecode is internal**, so adding RT opcodes (E6, E8) has no compatibility impact
  (`MAIN_TABLE` is generated from `CBC_RT_OPCODES`).

## 2. E1 — `StoreFrame` long form

### 2.1 Problem

```cpp
// src/cbc/emitter/emitter.cpp:957-966 (current)
void Emitter::StoreFrame(StoreAccessKind stk, Reg src, uint32_t offset)
{
    if (MathUtils::IsNBits(offset, 12)) {
        auto opc = !stk.IsFloat() ? RT::Opcode::STORE_FRAME : RT::Opcode::STORE_FRAME_F;
        LoadStore(stk, src, IReg::IRZ, offset, opc);
    } else {
        auto opc = !stk.IsFloat() ? RT::Opcode::STORE_LONG_REC : RT::Opcode::STORE_LONG_REC_F;
        LoadStoreLong(stk, src, IReg::IRZ, IReg::IRZ, offset, opc);
    }
}
```

`STORE_LONG_REC` with base `IRZ` is executed by `Interpreter::StoreRec`, which treats a
zero base as "the offset is the whole address" (`src/interpreter/interpreter.h:405-426`).
Every frame store at offset ≥ 4 096 therefore writes to the absolute address `offset`.
Affected callers: `StoreUntyped` (slot ≥ 512), `StoreTyped`/`StTyped` (typed slots placed
after ≥ 4 KiB of untyped slots), and every other `StoreFrame` user.

### 2.2 Change

```cpp
    } else {
        auto opc = !stk.IsFloat() ? RT::Opcode::STORE_LONG_FRAME : RT::Opcode::STORE_LONG_FRAME_F;
        LoadStoreLong(stk, src, IReg::IRZ, IReg::IRZ, offset, opc);
    }
```

`LABEL(STORE_LONG_FRAME_F)`/`LABEL(STORE_LONG_FRAME)` already exist
(`src/interpreter/interpretation_loop.cpp:864-870`) and call `Interpreter::StoreFrame`
with the decoded 32-bit offset, the mirror image of the correct `LoadFrame` long path
(`emitter.cpp:946-955`).

Not part of E1 (cosmetic, may be done in the same commit): `Emitter::LoadFrame`'s short
path passes `RT::Opcode::LOAD_FRAME` instead of the computed `opc`; behaviour is identical
because `MemoryLocation::LoadPrim` dispatches on the access kind.

### 2.3 Tests

* `test/memaccess_test.cpp`: a method with 600 untyped slots that stores distinct values
  into slots 0, 511, 512, 599 and loads them back; a method whose typed slot sits at frame
  offset > 4 096 and is written with `StTyped`.
* Run under ASan or with a guard page at a low address to prove no absolute write occurs.

### 2.4 Compiler impact

* `01` Q4 is resolved. Frames may use up to 65 535 untyped slots (the `u16` slot index).
* `06` §6.1/§14: the `CBCVerifyFrame` "slot < 512" check is dropped; the `u16` limit
  remains.

## 3. E2 — `hasTailReg` and float stack parameters

### 3.1 Problem

```cpp
// src/interpreter/code.cpp:85 (current)
bool hasTailReg = (iargIdx > IREG_PARAM_PASSING_AMOUNT);
```

Only integer parameters are counted. A method whose stack-passed parameters are all
floating point (more than `FREG_ABI_AMOUNT = 8` float parameters, few integer ones) gets
`hasTailReg = false`, so `StackExpansion::VisitFrameRootsForStackPtrs` does not adjust the
tail register when that method's prologue triggers a stack relocation, and the method then
reads its stack parameters through a dangling pointer.

### 3.2 Change

```cpp
bool hasTailReg = (iargIdx > IREG_PARAM_PASSING_AMOUNT) || (fargIdx > FREG_ABI_AMOUNT);
```

`fargIdx` counts float parameters from 0, so `fargIdx > 8` means at least one float
parameter is on the stack. The later clamping of `iargIdx`/`fargIdx` (`code.cpp:93-96`) is
unchanged. The integer condition keeps its conservative off-by-one (`iargIdx` starts at 1,
so exactly six integer parameters on x86-64 also set the bit); that is harmless because
adjusting a tail pointer that is not used for parameters has no effect.

### 3.3 Tests

`test/cbc_test.cpp` (or a new `stack_growth_test.cpp`): a method with 10 `F64` parameters
called from a deeply recursive caller so that its prologue triggers stack growth; check the
9th and 10th parameters.

### 3.4 Compiler impact

The signature-term padding rule (`01` §3.4, `03` §4.3, `06` §5.2) is removed. Signature
terms list exactly the lowered parameters.

## 4. E3 — reference pool sizes

### 4.1 Problem

```cpp
// src/engine/decode/reader.cpp:504-508 (current)
uint16_t methodIndexSize = reader.ReadULEB();
uint32_t methodIndexOffs = reader.ReadU32();
uint16_t fieldIndexSize = reader.ReadULEB();
uint32_t fieldIndexOffs = reader.ReadU32();
```

A file with more than 65 535 method or field references silently loses the high bits of the
count; references with larger indices are then out of the pool's bounds (`assert` only).

### 4.2 Change

```cpp
uint32_t methodIndexSize = reader.ReadULEB();
uint32_t methodIndexOffs = reader.ReadU32();
uint32_t fieldIndexSize = reader.ReadULEB();
uint32_t fieldIndexOffs = reader.ReadU32();
```

`OffsetPool` already stores `uint32_t size` (`src/engine/image/cbc_file.h:812`) and
`ErasedOffsetPool::size` is `uint32_t` (`:787-792`); reference ids are 32-bit
(`RefIdentifier`). Nothing else narrows the counts. The unused `typeIdxSize` (`u16`) stays.

### 4.3 Tests

A generated `.cbc` with 70 000 method references and a method that calls through index
69 999.

### 4.4 Compiler impact

* `01` Q1, `03` §5/§6/§12/§14: limits become 2^32 − 1 (practically unbounded).
* `10` §2.4 program splitting is no longer needed for reference counts. It remains
  available as an option for other reasons (very large programs, rewrite latency), but
  `cbc-ld` no longer triggers it automatically.

## 5. E4 — unknown opcodes

### 5.1 Problem

`IsaParserImpl::ParseOne` (`src/cbc/isa_parser.cpp:244-255`) switches over `ISA_OPCODES`
without a `default:`. A byte ≥ `0x94` matches no case and does not advance the cursor, so
`ParseAll` (`:999-1005`) loops forever. `_END` (`0x94`) and a second `WidePrefix` map to
`Unreachable`, an empty function (`:990`), with the same effect or a silently dropped
prefix.

### 5.2 Change

```cpp
static void ParseOne(IsaParser& parser)
{
    int w    = 0;
    auto opc = parser.reader.Read8();
    if (opc == Opcode::WidePrefix) {
        w   = 1;
        opc = parser.reader.Read8();
    }
    switch (opc) {
        ISA_OPCODES(PARSE_ONE_CASES)
        default: FATAL("unknown CBC opcode 0x%02x", (unsigned)opc);
    }
}

static void Unreachable(IsaParser& parser) { FATAL("invalid CBC opcode (stray prefix or _END)"); }
```

The message should include the byte offset (`parser.reader.Cursor() - parser.reader.Start()`)
and, where available, the method being rewritten; `IsaRewriter` can catch the case earlier
by overriding `ParseOne` (it already does, `isa_rewriter.cpp:1663-1669`) — a later
improvement is to call `StopRewrite()` there instead of aborting.

### 5.3 Tests

Feed `0x95`, `0x13 0x13 0x15 0x12`, and a lone `0x13` at the end of a method to `RawDisasm`
in a death test (`EXPECT_DEATH`).

### 5.4 Compiler impact

None on generated code. `01` Q11 becomes "unknown opcode aborts with a message".
`tools/dis` stops hanging on corrupt input.

## 6. E5 — `LoadFuncPtr dst, @mref`

### 6.1 Encoding and semantics

```
44 [13:dst] uleb(methodRefIndex)          RegSymGroup selector 13 = LoadFuncPtr
disassembly:  ld.fnptr IR3, @5
```

`dst` receives an **address** for the method designated by the method reference, resolved
exactly like `CallDirect` (`ResolverProxy::ResolveCall(DirectCall)`):

| Resolved target | Value | Cost |
|---|---|---|
| AOT / compiled (`DirectCall::Compiled`) | `compiled->funcPtr` (`dlsym` / native) | none beyond resolution |
| CBC method (`DynamicFunctionHandle`) | `fuh->nativePtr` — the method's **N2C stub** | `FunctionDescriptors::Add(nativePtr, fuh)` so E6 can I2I |

The value is computed **while the containing method is rewritten** and baked into the RT
code as a 64-bit immediate. It is not a state point. Resolution failure is a rewrite
failure. `nativePtr` is non-null once `engine_load_buffer` has `Acquire`d every exported
method and stored the stub address from the host DSO's `ExportedInfo` table
(`include/cbc_engine.h`). Standalone `.cbc` files without that table have no stub;
`LoadFuncPtr` of a CBC method then sees a null `nativePtr` (the LLVM backend's native
shared-library path is the supported producer).

Properties the compiler relies on:

* the value is stable for the life of the process and identical for every request for the
  same method (`nativePtr` is stored on the handle; the map is keyed by that address);
* for a CBC method it **is** executable: it is ordinary host text (the N2C stub). Native
  code can `call` it; that is the point of 25b (`25-cbc-native-libraries.md`);
* `CallIndirect` (E6) `Lookup`s the same address: a hit means "this is a CBC method,
  do I2I and do not nest N2C"; a miss means "this is a real native function, do I2C";
* for an AOT target it is the real native address, which `CallIndirect` calls natively,
  and which may be passed to native code as an ordinary C function pointer.

Why not the engine's 1 024 direct-call trampolines: they are a process-wide table
(`TRAMPOLINE_COUNT`), shared with the launcher entry and Cangjie PATCH, and exhausting
them is `FATAL`. N2C stubs live in the host DSO's `.text` and scale with the number of
exported methods, with no engine-side cap.

Why not a non-executable in-engine descriptor region (the original E5 spec): that
design made native→CBC a `SIGSEGV` by construction and kept callbacks out of scope.
The `cbc` branch replaced it. There is no `mmap` of a descriptor region, no
`FunctionDescriptors::Get`, no 16-byte `Descriptor` record. Do not reintroduce them.

### 6.2 Implementation

`src/cbc/isa_opcodes.h`: `LoadFuncPtr` is `RegSymGroup` selector 13 (appended after
`NewClosureGeneric`).

`src/cbc/isa_parser.h`: `virtual void LoadFuncPtr(IReg dst, uint32_t method) = 0;`

`src/cbc/isa_parser.cpp`, `IsaParserImpl::RegSymGroup`:
`case Cbc::RegSymGroup::LoadFuncPtr: parser.LoadFuncPtr(reg, id); break;`

`src/cbc/isa_rewriter.cpp` (as on `cbc`):

```cpp
void LoadFuncPtr(IReg dst, uint32_t methodId) override
{
    auto m = resolver.Query(Index<DirectCall>(methodId));
    if (!m.has_value()) {
        Fail();
        return;
    }
    uintptr_t address;
    if (auto compiled = std::get_if<DirectCall::Compiled>(&(*m)->data)) {
        address = compiled->funcPtr;
    } else {
        auto fuh = std::get<Interpretation::DynamicFunctionHandle*>((*m)->data);
        address = reinterpret_cast<uintptr_t>(fuh->nativePtr);
        // nativePtr non-null once load_buffer Acquired every method first.
        if (fuh->nativePtr != nullptr)
            RTSupport::FunctionDescriptors::Add(fuh->nativePtr, fuh);
    }
    emit.MovImm(Format::Width::W64, dst, address);
}
```

`src/cbc/isa_disasm.cpp`:
`void LoadFuncPtr(IReg dst, uint32_t m) override { stream.PrintLn("ld.fnptr {}, @{}", dst, m); }`

`DynamicFunctionHandle` has `void* nativePtr = nullptr` (C++ field, not an asm
offset). `engine_load_buffer` fills it from `ExportedInfo.nativePtr` and calls
`FunctionDescriptors::Add` before rewriting callers.

### 6.3 The descriptor map

`src/interpreter/function_descriptors.{h,cpp}`:

```cpp
void Add(void* nativePtr, DynamicFunctionHandle* fuh);   // idempotent for the same pair
DynamicFunctionHandle* Lookup(uintptr_t address);         // nullptr on miss
```

A mutex-protected `unordered_map<uintptr_t, DynamicFunctionHandle*>`. `Add` is
called from `engine_load_buffer` (all exports) and again from `LoadFuncPtr` (belt
and braces). `Lookup` is the E6 fast path. Re-`Add` of the same pair is a no-op;
a different FuH for the same pointer is `ASSERTION`.

This is **not** lock-free. Indirect calls take the mutex. That is the current
`cbc` code; a lock-free map is an optimization, not a spec requirement.

### 6.4 Tests

* `ld.fnptr` of a CBC method whose stub was bound by `engine_load_buffer`: value
  equals `ExportedInfo.nativePtr`; `Lookup` returns that method's FuH.
* Two `ld.fnptr` of the same method: same value.
* 5 000 distinct exported methods: 5 000 distinct stub addresses, all accepted
  by E6 (the old 1 024 trampoline limit does not apply).
* AOT target (`puts`): value equals `dlsym`.
* Unresolvable method → rewrite failure.
* Native `call` of an N2C stub enters the interpreter (not `SIGSEGV`). See §8.

## 7. E6 — `CallIndirect reg`

> **Superseded (see §13).** `call.indirect` is now a top-level opcode with a synthetic method
> reference and an explicit argument-location list, not `RegGroup` selector 9 (selector 9
> is `FRet16` on master). The Lookup hit / miss split survives; the miss path is now I2N.

### 7.1 Encoding and semantics

```
45 [9:reg]                                RegGroup selector 9 = CallIndirect
disassembly:  call.indirect IR5
```

Calls the address held in `reg` — a value produced by `LoadFuncPtr`, or any native function
address (from `dlsym`, from a native data structure, from `LoadFuncPtr` of an AOT reference).
Arguments are in the host-ABI registers
and the caller's outgoing stack slots, exactly as for `CallDirect`; results are in `IR1`
(and `FR0`). The instruction is a state point (liveness entry at the position after it).

Run-time behaviour (`LABEL(CALL_REG)`):

1. `target = IR[reg]`.
2. `target == 0` → raise `NoneValueException` (implicit exception), so a null function
   pointer call is catchable instead of a segmentation fault.
3. `FunctionDescriptors::Lookup(target)` hits → **fast path**: I2I through that
   `DynamicFunctionHandle`, exactly as `DIRECT_CALL_2I` does. No native code runs;
   the call does **not** nest N2C (interpreter → I2I, not interpreter → I2C → N2C → C2I).
   Tail register set, non-volatile registers saved by the callee, exceptions unwind
   normally, results in `IR1`/`FR0`.
4. Otherwise → native call through `GenericI2CCallInstance` (`engine_i2c_call`), exactly as
   `DIRECT_CALL_2C` does. This is how C function pointers and AOT addresses are called.
   On x86-64, E7 sets `al` first.

`reg` may be any integer register; its value is read before argument registers are loaded,
so it may even be an argument register (the compiler avoids that anyway).

### 7.2 Implementation

`src/cbc/isa_opcodes.h`:

```cpp
#define ISA_REG_GROUP_OPCODES(X) \
    X(Ret32) X(Ret64) X(FRet32) X(FRet64) X(DivCheck) X(Catch) X(Throw) X(RetRef) X(NullCheck) \
    X(CallIndirect)         /* 9: new */ \
    X(_END)
```

`src/cbc/isa_parser.h`: `virtual void CallIndirect(IReg target) = 0;`

`src/cbc/isa_parser.cpp`, `IsaParserImpl::RegGroup`:
`case Cbc::RegGroup::CallIndirect: parser.CallIndirect(reg); break;`

`src/cbc/isa_rewriter.cpp`:

```cpp
void CallIndirect(IReg target) override
{
    EmitLogCall("call.reg", target);   // trace-level logging, like the other calls
    emit.CallReg(target);
    BindStatePoint();
    EmitReturnedTo();
}
```

`src/cbc/emitter/emitter.{h,cpp}`:

```cpp
void Emitter::CallReg(IReg target)
{
    Encode(segment, RT::B2xr { .opc = RT::Opcode::CALL_REG, .xr = XR { .imm = 0, .r = target } });
}
```

`src/cbc/isa_rt.h` (`CBC_RT_OPCODES`, next to `DIRECT_CALL_2C`):
`X(CALL_REG, B2xr, "call.reg $1ir")`

The stub test is `FunctionDescriptors::Lookup` (§6.3).

`src/interpreter/interpretation_loop.cpp`:

```cpp
LABEL(CALL_REG) {
    auto args   = B2xr::Decode(reader);
    LOG_INSTR;
    auto target = ectype->GetPrimitive(args.xr.r.IR()).u64;
    if (target == 0) {
        THROW_IMPLICIT(Type::NoneValueException);
    }
    reader0 = reader; // save current pc (the frame is dropped by the thunk, as for DIRECT_CALL_*)
    if (auto fuh = RTSupport::FunctionDescriptors::Lookup(target)) {
        return { fuh->base.i2call, reinterpret_cast<void*>(fuh) };
    }
    return { Adapters::GenericI2CCallInstance(), reinterpret_cast<void*>(target) };
}
```

(`DynamicFunctionHandle` has `base` (`FunctionHandle`, holding `i2call`) as its first
member, which is what `DIRECT_CALL_2I` relies on when it casts the literal to
`FunctionHandle*`. On `origin/master` this `i2call` pointer is gone — the trampoline
rewrite returns `ThunkOp::I2ICall` instead. The rebase must retarget this `LABEL`.)

`src/cbc/isa_disasm.cpp`: `void CallIndirect(IReg r) override { stream.PrintLn("call.indirect {}", r); }`

`src/cbc/formater_rt.cpp`: nothing if the formatter is driven by the `CBC_RT_OPCODES` format
strings; otherwise add the `CALL_REG` case.

Unit-test framework: `interpretation_loop.cpp` is shared with the tests
(`:48-50`); the test harness that intercepts thunks must accept the new thunk sources (the
same two adapters it already handles for `DIRECT_CALL_2I`/`2C`).

### 7.3 Exceptions

* Fast path: identical to a `CallDirect` to a CBC method.
* Native path: identical to a `CallDirect` to an AOT method. A native target *can* call
  back into CBC through an N2C stub (§8); that is a nested interpreter activation, not
  a CBC exception raised by the native code itself.
* Null target: the implicit exception is raised at the `call.indirect` instruction, inside
  the caller's exception region if the call is an `invoke`.

### 7.4 Tests

* `call.indirect` to `ld.fnptr` of a CBC method: `Lookup` hits, I2I, no N2C frame on the
  stack. Arguments in ABI registers + stack slots, result in `IR1`/`FR0`.
* `call.indirect` to an address that was never `Add`ed: native I2C path.
* `call.indirect` to `ld.fnptr` of `puts`: native path.
* `call.indirect` to an address obtained from `dlsym` at run time: native path.
* Null: catchable `NoneValueException`.
* Exception thrown by a CBC callee reached through the fast path, caught by the caller's
  region.
* Native caller of an N2C stub (`engine_load_buffer` / host DSO): enters the interpreter
  via `engine_enter_via_n2c`.

## 8. Native code calling CBC code (N2C)

This **is** in scope on the `cbc` branch. Every exported CBC method has a host-ELF
symbol whose body is an N2C stub. The stub's address is `FuH.nativePtr`, the value
`ld.fnptr` returns, and the key `FunctionDescriptors` uses for I2I.

Entry path (`src/arch_os/x86_64_linux/trampolines.S`, same idea on aarch64):

```
engine_enter_via_n2c(fuh):
  push a frame matching InitCJLibraryStub (funcAddr = engine_n2c_c2i_body, cpStackSize = 0)
  call [engine_n2c_stub]          // CJ_MCC_N2CStub; preserves arg regs
  // body:
  engine_n2c_c2i_body:
    mov rax, rdi                  // fuh
    jmp engine_all_regs_c2i_call
```

`engine_n2c_stub` is filled from the runtime (`rt_syms.cpp`) with `CJ_MCC_N2CStub`.
`engine_load_buffer` (`entrypoint.cpp`) binds each `ExportedInfo { nativePtr, offset }`
to a `DynamicFunctionHandle`, stores `nativePtr` on the handle, `Add`s the map, then
calls `infos[0].nativePtr` (`__cbc_lib_start`).

Supported producer: LLVM `--cbc -shared` (25b). The host DSO contains the stubs and
the CBC payload; the launcher can `dlopen` it.

Caveats that are **not** fully verified (they did not block shipping the stub):

* GC stack walk across a native frame sitting between two interpreter activations;
* a CBC exception unwinding through that native frame back to an outer interpreter
  frame;
* asynchronous entry (signal handlers, brand-new native threads, process-exit
  callbacks) without a valid Cangjie thread register / `Ectype`.

`qsort`-style libc callbacks are therefore still a product limitation until those
are proven; the engine mechanism to enter CBC from native is no longer the missing
piece. Passing a CBC pointer to native code is no longer a guaranteed `SIGSEGV`.

x86-64 Linux is the supported ClangCBC target. aarch64 Linux trampolines exist and
will be brought up next. Apple trampolines must keep compiling and must not regress
Cangjie; they are not a ClangCBC target.

## 9. `FunctionDescriptors` (current)

See §6.3. There is **no** descriptor region. The files are
`src/interpreter/function_descriptors.{h,cpp}` (not under `runtimesupport/impl`).

* **Identity.** One `nativePtr` per handle; handles are not freed.
* **Lookup cost.** Hash map under a mutex on every `call.indirect`. Fine for now.
* **Unaffected users of trampolines.** The static 1 024-entry direct/dyn trampoline
  tables still serve Cangjie PATCH and the launcher entry. E5 does not consume them.
* **Tests:** `test/function_descriptors_test.cpp`, `test/native_shared_library_test.cpp`
  (`CallIndirectIsI2I`), `test/engine_load_buffer_test.cpp`.

## 10. E7 — `al` before native calls (x86-64)

> **Superseded (see §13).** Master's I2N path (`call.2n`, `engine_c_abi_adapter`) sets `al`
> itself from the packed vector-register count. Do not port the `mov eax, \fregs_count` hunk.

### 10.1 Problem

The SysV x86-64 ABI requires the caller of a variadic function to put in `al` an upper
bound on the number of vector registers used for arguments. glibc's variadic functions
(`printf`, `fprintf`, `snprintf`, `syslog`, …, as compiled by GCC or clang) begin with a
prologue that tests `al` and, when it is zero, skips spilling `xmm0..xmm7` into the
register save area; `va_arg(ap, double)` then reads garbage. `engine_i2c_call` never sets
`al` (`src/arch_os/x86_64_linux/trampolines.S:582-594`):

```asm
.macro i2c_call iregs_count fregs_count
  mov r10, rdi

  i2c_emit_iregs_abi \iregs_count
  i2c_emit_fregs_abi \fregs_count

  call r10

  mov  [ECTYPE_REG + ECTYPE_IREGS_OFFSET + ECTYPE_REG_SIZE], rax
  movq [ECTYPE_REG + ECTYPE_FREGS_OFFSET], xmm0

  jmp .Lrestart_interpretation
.endm
```

At `call r10`, `rax` still holds the address of `engine_i2c_call` that the interpreter
jumped through (`.Linterpreter_call: jmp rax`), whose low byte is a multiple of 16 —
possibly 0.

### 10.2 Change

```asm
  i2c_emit_iregs_abi \iregs_count
  i2c_emit_fregs_abi \fregs_count

  mov eax, \fregs_count          // E7: al = upper bound of vector argument registers (8)

  call r10
```

* `rax` is not an argument register in SysV, and neither `i2c_emit_iregs_abi` (moves into
  `rdi..r9`) nor `i2c_emit_fregs_abi` (`movsd` into `xmm0..xmm7`) uses it after this
  point, so the instruction can go immediately before `call r10`.
* `\fregs_count` is `FREG_ABI_AMOUNT` = 8, the maximum the ABI allows, which is a correct
  upper bound for every call. Non-variadic callees ignore `al`.
* `i2c_call` is instantiated once (`engine_i2c_call`), which serves `DIRECT_CALL_2C`
  (every native direct call) and the native path of `CALL_REG` (E6). Both therefore
  benefit.
* The AArch64 adapter needs no change: AAPCS64 (Linux) passes variadic arguments like named
  ones and has no `al` equivalent.

### 10.3 Tests

* A variadic native function in the test binary, `double sum_va(int n, ...)`, called
  through `call.2c` with `n = 3` and three `double` arguments in `FR0..FR2`: correct sum.
  (Before the change this test fails whenever `al` happens to be 0.)
* End to end: `printf("%d %.3f %s\n", 7, 2.5, "x")` from compiled C code produces native
  output.

### 10.4 Compiler impact

`CBCNativeCallLegalizer` no longer redirects floating-point variadic native calls to `v*`
variants (`04-architecture.md` §10.2, `07-ir-passes.md` §6); such calls are lowered as
plain native calls. The `v*` map is kept only for the CBC wrappers that represent the
address of a native variadic function (`07-ir-passes.md` §4). Risk R8 is resolved.

## 11. E8 — Frame memory and the runtime shadow stack

### 11.1 What changed

Fiber stacks do not move (`01-cbc-platform-facts.md` §7). A local whose size is known
when the frame is built can live in the frame. Only `alloca` and VLAs need a side
stack, and the compiler should not own that stack: no reserved register, no prologue,
no landing-pad reload. The architecture is `04-architecture.md` §5. This section is
the engine work.

### 11.2 Method-code header

After `mayHaveNativeCalls` and before `codeSize` (`03-cbc-file-format.md` §9.1):

```
uleb untypedMemSize    // bytes, multiple of 16; 0 if none
u8   usesAlloca        // 0 or 1
```

The Cangjie encoder writes a `0` uleb and a `0` byte. `makeFrameLayout`
(`isa_rewriter.cpp:1687-1745`) adds the block only when `untypedMemSize > 0`: the offset
after the untyped slots is aligned up to 16, that aligned offset is `untypedMemOffset`,
and the size is added to the `u32` frame size. A zero size adds no bytes and no
alignment gap, so a Cangjie frame is the same size and the same offsets as before E8.
When `usesAlloca` is 1 it also reserves 8 bytes at the top of the frame, engine-private,
for the shadow cursor saved on entry. Bytecode cannot address that slot. A size that is
not a multiple of 16, or a `usesAlloca` other than 0 or 1, is `FATAL` at load.

### 11.3 Instructions

`RegGroup` (`0x45`) selectors, same encoding style as E6 (`02-isa-encoding.md` §4.8):

| Sel | Bytes | Effect |
|---|---|---|
| 10 | `45 [10:dst] u32 disp` | `lea.frame`. Rewritten to the same frame `lea` as `LoadStackRec`, at `untypedMemOffset + disp`. `disp >= untypedMemSize` is `FATAL` at rewrite (a compiler bug). Not a state point |
| 11 | `45 [11:dst] [size:alignLog]` | `alloca`. `align = 1 << alignLog`, `alignLog` in 4..12. Runtime, below. Not a state point |
| 12 | `45 [12:dst]` | `stacksave`. `dst` = current cursor, or 0 if this fiber has never allocated |
| 13 | `45 [13:src]` | `stackrestore`. Frees allocations newer than the token in `src` |
| 14 | `45 [14:dst]` | `ld.fcb`. `dst` = the FCB pointer stored on the current `Ectype` |

`LeaFrame` needs no new RT opcode. The other four do (`SHADOW_ALLOCA`, `SHADOW_SAVE`,
`SHADOW_RESTORE`, `LOAD_FCB`), added to `CBC_RT_OPCODES`. An `alloca`, `stacksave` or
`stackrestore` in a method with `usesAlloca = 0` is `FATAL`: the frame has no cursor slot.

### 11.4 Shadow stack

Per fiber, next to the FCB pointer, not inside the FCB structure CBC code writes:

```cpp
struct ShadowSegment {
    ShadowSegment *prev;
    uint8_t *base;   // low address of the mapping, including the guard page
    uint8_t *usable; // base + page
    uint8_t *end;    // high address; the initial cursor
};

struct ShadowCursor {
    ShadowSegment *top; // null until the first alloca
    uint8_t *sp;
};
```

`alloca(size, align)`, with the empty cursor represented as `top == null`:

1. Reject `alignLog` outside 4..12. Round `size` up to `align`. A size that overflows,
   or a single request above 1 GiB, is fatal "shadow stack overflow" and does not
   change the cursor. Size 0 returns the current `sp` when `top != null`, or allocates
   one segment and returns its aligned `end`, without moving `sp` off that `end`.
2. The stack grows down. When `top != null`, `new_sp = align_down(sp - size, align)`.
3. If `top` is null or `new_sp < top->usable`, map a new segment and link it
   (`prev = top`). Usable size is `max(64 KiB, 2 × previous usable, request)`, rounded
   up to 64 KiB. The mapping is `PROT_NONE` for the first page and
   `PROT_READ | PROT_WRITE` for the rest (`MAP_PRIVATE | MAP_ANONYMOUS`). The previous
   segment stays mapped. `mmap` failure is the same fatal overflow, with the old
   cursor intact. Then `sp = end` and `new_sp` is computed in the new segment.
4. Publish `sp = new_sp` and return it.

`stacksave` returns `sp`, or 0 when `top` is null. `stackrestore(token)`:

* `token == 0` and `top == null`: no-op. `token == 0` and `top != null`: unmap every
  segment and clear the cursor.
* `token` equals the current `sp`: no-op.
* `token` lies in the current segment and `token > sp` (an older cursor; the stack
  grows down): set `sp = token`.
* `token` lies in an older segment: unmap every newer segment, set `top` to the
  segment that contains `token`, set `sp = token`.
* anything else: fatal.

### 11.5 Entry, return, unwind

On fiber creation the engine `malloc`s the FCB (zeroed, never freed, never moved),
stores the pointer on the `Ectype`, and sets the shadow cursor to empty. `ld.fcb`
loads that pointer. It is a runtime load: methods are rewritten once and shared across
fibers, so the address cannot be baked.

Frame prologue, after the existing zero loop, when `usesAlloca` is 1: store the
current cursor (`top` and `sp`, or the token `stacksave` would return) into the
engine-private slot. The slot was just zeroed; this store replaces the zeros.

Normal return, before the frame is popped: if `usesAlloca` is 1, `stackrestore` the
saved token. `.Lunwind_top_frame` does the same, before `POP_REGS` releases the frame.
The handler frame is not popped, so its slot is left alone. Restoring a token that
bytecode already restored is a no-op (§11.4).

### 11.6 Tests

* A method with `untypedMemSize = 16` and a `lea.frame` of 0: the pointer is inside
  the frame, 16-byte aligned, and a store through it is still there after a call that
  forces fiber-stack growth.
* `alloca` of 100 bytes, value written, readable after a callee that itself `alloca`s
  and returns. After the outer return the pages may be unmapped; a test-only hook
  reports the cursor equal to its value on entry.
* Growth: one `alloca` larger than 64 KiB, then a small one. The first pointer stays
  valid. The two pointers are in different mappings.
* Throw out of a callee that `alloca`'d: the caller's earlier `alloca` pointer is
  still valid, and the cursor after the catch equals the cursor after the caller's
  own `alloca`.
* `stacksave` / `alloca` / `stackrestore` in a loop of 1000: the cursor at the save
  point is unchanged after the loop, and one segment is enough.
* `usesAlloca = 0` together with an `alloca` opcode: `FATAL` at rewrite.
* `ld.fcb` in two fibers (the launcher fiber and, if the test harness can start a
  second one, that fiber) returns two different non-null pointers.
* Entry rewrite on an engine whose `RegGroup` switch has no selector 14: `FATAL`
  before user code, same shape as the E5 probe.

### 11.7 Compiler impact

The C target lowers static allocas to `lea.frame` and dynamic allocas to the three
shadow instructions (`06-backend.md` §6). `IR13` is callee-saved. The crt no longer
maps a shadow stack. `__cbc_fcb` lowers to `ld.fcb`. Landing pads do not reload a
stack pointer; the sjlj pad does `stackrestore` the token saved at `setjmp`
(`08-exceptions-and-sjlj.md` §8).

## 12. Effect on the compiler documents

| Document | Change |
|---|---|
| `01-cbc-platform-facts.md` | §3.4 (E2), §4 (E1), §5 (new calls), §10 (callbacks still unsupported), §12 Q1/Q4/Q11/Q17 |
| `02-isa-encoding.md` | selector tables, §4.9 encodings, §6/§8 costs, §9 |
| `03-cbc-file-format.md` | §4.3 (no padding), §5 (refs for `ld.fnptr`), §12/§14 limits |
| `04-architecture.md` | §1, §3, §7 rewritten (one representation: N2C stub addresses), §8, §9 (no dispatcher convention), §10.2 (E7), §13, §16, §17 |
| `05-llvm-core-changes.md` | no `CBC_Dispatch` calling convention; `ExpandVariadics` expands indirect variadic calls (`ignoreFunction(nullptr)` is false) |
| `06-backend.md` | new MIs, `LowerCall` for indirect calls, frame limits, intrinsics, checks; no dispatcher lowering |
| `07-ir-passes.md` | §1, §2 (engine probe), §3 (relocation kinds), §4 (function address preparation), §5 removed (no indirect-call rewriting), §6 (no `v*` redirection of calls), §8 |
| `08-exceptions-and-sjlj.md` | engine-originated exceptions (null `call.indirect`) are reported and abort; exact `kind`/`in_pad` state machine; re-raise with a fresh marker instead of the caught object |
| `10-linker-and-runtime.md` | options (no budget or dispatcher options), startup |
| `11-testing-and-roadmap.md` | engine-patch milestone, tests, risks |
| `12-worked-examples.md` | §7 (descriptors), §8 (plain native `printf` call) |

E8, specified above, is already written into those documents: `01` §4 and §7, `02` §4.8,
`03` §9.1, `04` §5, `06` §6, `07` §2, `08` §1 and §8, `10` §5.3 and §6.1, `11` R2.

## 13. Rebased design (engine master `b3fe6bbb`, 2026-11-23)

This section is the current specification. The engine side is
`cbc-engine/agents/rebase_onto_master.md` (§14 decision A1 + B7 + C1); this is the compiler
side. Everything below is implemented in `llvm/lib/Target/CBC`.

### 13.1 Opcode numbers are generated, never hard-coded

`MCTargetDesc/CBCOpcodes.h` lists every top-level opcode, `RegSymGroup` selector and
`RegGroup` selector. It is **generated from `cbc-engine/src/cbc/isa_opcodes.h`**; regenerate
it whenever that header changes (master has been appending and inserting opcodes every few
weeks; `CallIndirect` is currently `0xB4`). All encoders (`CBCEncoding.cpp`, `CBCAsmPrinter.cpp`,
`CBCFileWriter.cpp`) use its names.

Instruction operand formats that changed with the renumbering and are followed here:
`load.untyped` / `store.untyped`, `load.stack.rec` (`LoadStackRec`) and `init.string` carry
their slot as a **ULEB**, no longer a `u16`.

### 13.2 Calls

Every ClangCBC method definition and reference has ABI kind `C` (`MethodAbiKind::C`, value 7;
method-ref flags byte `7 << 3`, method-def flags `0x7000`). The engine stages the arguments
of every such call by the host C rules (`StageForeignCallArgs`); the compiler no longer needs
to pre-colour them, but it still does (identity locations).

```
call.direct    uleb methodId, uleb(loc+1)..., 0
call.indirect  [target:4][0:4], uleb methodId, uleb(loc+1)..., 0
```

* `loc` is the engine `Location` of the *source* of each argument in signature order:
  integer register `IRn` = `n`, float register `FRn` = `14 + n`, untyped slot `s` = `30 + s`
  (`CBCCallInfo.h`). `LowerCall` records the lowered signature and the locations as
  immediates on `CALL` / `CALL_INDIRECT`; the AsmPrinter encodes them. Stack arguments are
  stored to untyped slots as before and listed as `SLOT` sources.
* **Direct call to a CBC function:** an ordinary method reference (flags `7<<3`) resolved by
  name and signature against the definition.
* **Direct call to a native function:** the module's declaration becomes a **FOREIGN method
  definition** of the entry type (flags `PUBLIC|FOREIGN|AOT|abiKind C` = `0x7111`, tag 4
  linkage name, no code). The engine resolves the symbol in the foreign libraries (libc,
  the host executable, the file's libraries) and emits `call.2n`, which sets `al`. There is no
  AOT reference and no AOT table entry any more.
* **Variadic native callee:** the signature term lists the fixed parameters, then the
  predefined *variadic label* term (id 20), then the actual variadic arguments of that call
  site. The definition lists the fixed parameters and the label.
* **Indirect call:** one *synthetic* method reference of kind `C` per lowered function type
  (empty name; it only carries the signature). The target register must not be written by
  argument staging; with identity locations it is not.
* `ld.fnptr` is unchanged in meaning: the real address of a native function, or the N2C stub
  of a CBC method. Only `C`-kind methods are registered for the interpreter fast path.
* At run time `CALL_REG` does `FunctionDescriptors::Lookup`: hit → I2I (no native frame),
  miss → I2N (real C code, N2C stubs of Cangjie methods). Null target raises
  `NoneValueException`.

### 13.3 What the backend rejects

The engine cannot see `byval` aggregates or `i128` in a lowered signature (they look like
`I64` words), so `LowerCall` and `LowerFormalArguments` fail the compilation
(`report_fatal_error` without a crash dump; a `DiagnosticInfoUnsupported` is only printed under
LTO and still writes a binary) for **`byval` parameters** and **parameters split by type
legalization (`__int128`)**.

**`byval` between CBC functions is supported by an IR pass, not by the engine.**
`CBCLowerByVal` (first pass of `addIRPasses`) rewrites every function that is defined in the
program, has `byval` parameters and is only called directly: the parameter becomes a plain
`noalias nonnull dereferenceable align` pointer, and each call site memcpy's the aggregate into
a fresh entry-block alloca and passes its address. The callee keeps a private copy, as `byval`
promises, and nothing about the image or the engine changes. It leaves alone, so they are still
rejected: functions whose address is taken (vtables, callbacks, aliases), variadic functions,
`inalloca` / `preallocated` / `musttail`, default-visibility functions of a native shared
library (`cbc-wrap`; native code may call them by name), and declarations (native callees keep
the C ABI). Measured on the CBC suite: 22 of 1617 torture programs and libc++'s `std::vector` / `std::queue`
needed `byval`; with the pass only 4 torture programs (variadic or address-taken functions) are
still rejected. A C-ABI-exact `byval` would need a record term in the signature, a C-kind
`BuildAbiInfo` that counts stack-resident aggregates, and a stack-forced classification in
`StageForeignStructArg`; it is not implemented. Returns are unaffected: `i128` and two-register
aggregate returns work (the engine's C2I now copies `rdx` / `xmm1` back). On x86-64 clang
also passes a 9–16-byte struct `byval` once its registers run out, so the rejection is wider
than "structs over 16 bytes".

### 13.4 Image format changes followed by `CBCFileWriter`

* Predefined terms are ids 0–20 (20 = variadic label); pool term `i` has id `21 + i`.
* Method-ref flags: `0x1` SRET, `0x2` HAS_OUTER_TI, `0x4` HAS_FTVARS, `0x38` abiKind, `0x40` AOT.
* Method-def flags: `0x4` STATIC is gone; `0x10` FOREIGN, `0x100` AOT, `0x7000` abiKind.
* Code blob: `... mayHaveNativeCalls, uleb untypedMemSize, u8 usesAlloca, uleb codeSize,
  uleb literals, code, uleb sourceCodeInfoSize (0), exception table, liveness, stack pointers`.
* Header: slot 52 is the file's *foreign libraries*; the native library names of
  `cbc.aotDeps` are written there, and the AOT-dependencies slot is `-1`.

### 13.5 Known limits

* Natives are resolved in the foreign libraries only; there is no Cangjie AOT dependency.
* Signature terms use `I64` / `F64` for every integer / float parameter. Darwin arm64 stack
  packing (engine residue R6) needs exact narrow builtins; add them with the Apple port.
* A function whose address is taken (N2C stub) must fit the host register file (lld).
* A return that does not fit the result registers adds a hidden first `sret` pointer to the
  signature (call and definition); `ld.fnptr` of such a function is not handled.
* 32-bit engine operations leave the upper half of the register unspecified, so any 64-bit
  test of a 32-bit value must be preceded by an extension; `SELECT_FPR_I` now compares at the
  operand width.
* `cbc-intrinsics.cbc` is written by `cbc_compiler`'s encoder, which does not yet write the
  `untypedMemSize` / `usesAlloca` fields, so the engine cannot load it. Until the Scala
  encoder is updated, no image runs on the rebased engine unmodified (see the engine plan, §18).

---

## 14. E9 — the host's native table (`ld.native`)

Design and decisions: `34-native-symbol-table.md`. Engine side only; status **implemented** (cbc-engine `ab81c364`).

| Piece | Change |
|---|---|
| `src/cbc/isa_opcodes.h` | `RegSymGroup` selector 5 (`Unused2`) is `LoadNative`; LLVM's `CBCOpcodes.h` is regenerated from it with `tools/gen_cbc_opcodes.py` |
| `isa_parser.*`, `isa_disasm.cpp`, `tools/isa-scan` | `LoadNative(IReg dst, uint32_t index)`; the disassembler prints `ld.native IR5, #3` |
| `isa_rewriter.cpp` | `LoadNative` emits `MovImm dst, host->natives[i]`; an index outside the table or a null entry is a rewrite failure that names the index |
| `engine/image/cbc_file.h`, `engine.cpp` | header 65 bytes: `nativeNames` (s32 string offset, −1 none) and `nativeCount` (u32) after `coverageId`; `POOL_OFFSET_ADJUSTMENT` is 65; an image whose `poolOffset` is not 65 is rejected with a message (no compatibility with the 57-byte layout) |
| `interpreter/trampolines.h` | `HostDescriptor`, 56 bytes: `magic` ('C' 'B' 'H' + ABI version), `stride`, `trampolines`, `handles`, `natives`, `count`, `nativeCount`, `exportsHash`, `nativesHash` |
| `runtimesupport/impl/entrypoint.cpp` `BindBuffer` | splits the image's NUL-separated native list, checks the magic, `count`, `nativeCount` and both FNV-1a hashes against the host, keeps `host->natives` in the `CbcFile`; any mismatch is `CBC_INCOMPATIBLE_HOST` (also when the image has natives and the host has no table) |
| `tools/extract_cbc.py`, `tools/cbc_stats.py` | header 65 |

*Compatibility.* None, by decision: old images and old host ELFs are rejected (stale `poolOffset`, old descriptor magic `CBCH`).
*Compiler impact.* The writer emits the 65-byte header and the native list; the wrap emits `__cbc_natives` and the new descriptor (`lld/CBC/CBCWrap.cpp`).
*Tests.* `test/ld_native_test.cpp` (disassembly, descriptor layout); end to end in the LLVM repository: `cbc-stdlib-tests/native/run.sh` (`hidden-table*`, `table-*`, `stale-*`), `run-android.sh` (`nat_hidden`).
