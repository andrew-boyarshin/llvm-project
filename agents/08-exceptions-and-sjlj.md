# 08 — C++ Exceptions and `setjmp`/`longjmp` on CBC

This document specifies how C++ exceptions and `setjmp`/`longjmp` work in CBC code: the fiber control block that carries
the exception state, the marker-exception protocol, the code generator and runtime routines for landing pads, the
`CBCLowerSjLj` rewriting and the shape it must produce, costs, tests and open items. Everything about C++ semantics
lives in the compiler and in CBC-compiled runtime code; the engine supplies only the primitives below. It does not
cover the libc++abi build (`14-libcxx.md`), the engine-side implementation (`13-engine-changes.md`) or the
shadow stack (`04-architecture.md` §5).

Related: `04-architecture.md` (§5 frame memory, shadow stack, fiber control block), `06-backend.md` (region
emission, `ld.fcb`, `nullcheck`), `07-ir-passes.md` (pass order), `10-linker-and-runtime.md` (§5.2 what the crt defines),
`13-engine-changes.md` (E6, E8), `14-libcxx.md` (§6–§8 libc++abi side), `01-cbc-platform-facts.md` (§6 exceptions).

## 1. Overview

The engine provides exception regions `[start, end) → target` per method, unwinding through interpreted frames with
restoration of each frame's callee-saved registers, `IR_ACC` = engine exception object at the handler, and two ways
for compiled code to raise: `nullcheck IRZ` (a runtime-created `NoneValueException`) and `throw r` (rethrow an object
held in a register). This design uses only `nullcheck`; `throw r` is avoided because it would require keeping an
engine object alive across C code (§3). Related engine changes: E6 (`call.indirect` through a null pointer raises
`NoneValueException`, `13 §4.3`) is one more source of engine-originated exceptions (§5.3); E8 (the unwinder frees a
popped frame's dynamic allocations, and `ld.fcb` replaces the old stack-pointer mask, `04 §5`). E1–E5 are not needed here.

| Piece | Where |
|---|---|
| region emission (one region per `invoke`) | `llvm/lib/Target/CBC/CBCAsmPrinter.cpp` (§5.1) |
| `CBCLowerEH` (landing pads, type ids, clause tables, `resume`) | `llvm/lib/Target/CBC/CBCLowerEH.cpp` (§5.2) |
| `CBCLowerSjLj` (`setjmp` sites, dispatch pad) | `llvm/lib/Target/CBC/CBCLowerSjLj.cpp` (§8) |
| `ld.fcb`, `__cbc_nullcheck` → `nullcheck` | `llvm/lib/Target/CBC/CBCISelLowering.cpp` (`LowerCall`: calls to the declared functions `__cbc_fcb` and `__cbc_nullcheck` are replaced by the instructions; nobody defines them) |
| `__cbc_raise`, `_Unwind_*`, `__cbc_eh_*`, `__cbc_setjmp`, `__cbc_sjlj_*`, `longjmp`, the two personality stubs | `llvm/tools/cbc-ld/crt/crt-cbc.c` → `crt-cbc.bc` (`10 §3.2`) |
| type matching (`__cbc_can_catch`, `__cbc_matches_filter`), EH globals in the FCB, `__cxa_begin_catch` hook | libc++abi: `libcxxabi/src/cbc_eh_select.cpp`, `cbc_exception_storage.cpp`, `cxa_exception.cpp` under `__CBC__` (`14 §2`) |
| `unwind.h` (32-byte `_Unwind_Exception`) | `llvm/tools/cbc-ld/crt/unwind.h`, installed to `include/cbc.<triple>/` (`09-clang.md` §3.5) |

Pass order in `CBCPassConfig::addIRPasses` (`CBCTargetMachine.cpp`): `CBCLowerEH` runs before `CBCLowerGlobals`;
`CBCSynthesizeEntry` and then `CBCLowerSjLj` run after it (`07-ir-passes.md`). Clang emits ordinary
`invoke`/`landingpad`/`resume` with `__gxx_personality_v0`; there is no EH-specific clang code (`09-clang.md` §3.5).

## 2. Per-fiber runtime state: the fiber control block

The engine allocates one FCB per fiber at fiber start (`malloc`, zeroed, never moved) and stores the pointer on the
`Ectype`. CBC code loads it with `ld.fcb` (`04 §5.5`). It is not derived from a stack pointer, and it is not the
shadow stack: the shadow cursor is a separate engine-private field, so stores through the FCB cannot move it. The
crt's definition (`crt-cbc.c`), which must match the copy in `libcxxabi/src/cbc_exception_storage.cpp`:

```c
struct __cbc_fcb {
  uint64_t magic;
  struct __cbc_eh {
    int      kind;                // 0 none, 1 C++ exception, 2 longjmp
    int      in_pad;              // 1 while landing-pad code for the current exception runs
    void    *exc;                 // _Unwind_Exception* (kind 1)
    uint64_t jmp_token;           // frame token (kind 2)
    uint32_t jmp_label;           // setjmp site id (kind 2)
    int      jmp_value;           // longjmp value (kind 2)
  } eh;                           // no engine object is ever stored here (§3)
  void   **tls_blocks;            // unused (TLS is not kept in the FCB, 10 §2.2)
  __cxa_eh_globals cxa_globals;   // 16 bytes: caught-exception stack, uncaught count
};
```

`__cbc_fcb()` lowers to one `ld.fcb`. This replaces thread-local storage for all runtime state and is correct even if
the engine migrates a fiber between OS threads. `__cxa_get_globals()` and `__cxa_get_globals_fast()` return
`&__cbc_fcb()->cxa_globals`.

## 3. The marker-exception protocol

* **Raise.** `__cbc_raise()` (crt, `noinline`, `noreturn`) calls the declared function `__cbc_nullcheck`, which
  instruction selection replaces by `nullcheck IRZ`. The engine creates a `NoneValueException` (a never-dereferenced
  token per kind), looks for a region in the current frame (none: `__cbc_raise` has no regions), unwinds it, and
  continues in the callers. The payload is never in the engine object; it is in `fcb->eh`.
* **Continue unwinding** (after a cleanup, or when a pad has no matching handler): call `__cbc_raise()` again, which
  creates a fresh `NoneValueException`. The caught engine object is deliberately *not* rethrown with `throw r`:
  keeping it across cleanup code would mean storing a GC reference in malloc'd fiber memory, which is not a GC root
  and may be moved or collected meanwhile. The price is one runtime allocation per landing pad on the unwinding path.
* **Handler entry.** The engine jumps to the region's target with `IR_ACC = obj`. The landing pad reads `fcb->eh`
  (`ld.fcb`); it does not need `obj`. It does not adjust the shadow cursor: popped frames were freed by the
  unwinder (`04 §5.4`), and this frame was not popped.
* **`__cbc_raise` is its own frame.** The `nullcheck` must sit in `__cbc_raise`'s frame, not in the caller's, so that a
  region covering the call to `__cbc_raise` (or to a runtime function that raises) does not catch the marker in the
  frame that raises it. `noinline` keeps LTO from folding it into a caller. The crt is C and clang marks it
  `nounwind`; the link clears `nounwind` on `__cbc_raise`, `__cbc_nullcheck` and the `_Unwind_*` raisers so the
  optimizer keeps the unwind edges (`10 §3.2`).

## 4. Throw

libc++abi is compiled for CBC with `cxa_personality.cpp` dropped; `__cxa_throw` calls
`_Unwind_RaiseException(&header->unwindHeader)`. The crt (which replaces libunwind; there is no unwind archive,
`14 §3`) provides:

```c
static void raise_unwind(struct _Unwind_Exception *ue) {      // noreturn
  struct __cbc_fcb *f = __cbc_fcb();
  f->eh.kind = 1;  f->eh.in_pad = 0;  f->eh.exc = ue;
  __cbc_raise();
}
_Unwind_RaiseException, _Unwind_Resume, _Unwind_Resume_or_Rethrow  →  raise_unwind(ue)
void _Unwind_DeleteException(struct _Unwind_Exception *ue) { if (ue->exception_cleanup) ue->exception_cleanup(_URC_FOREIGN_EXCEPTION_CAUGHT, ue); }
```

Single-phase unwinding: cleanups run while unwinding even when no handler exists. The C++ standard leaves stack
unwinding before `terminate` implementation-defined ([except.handle]/9), so this is conforming. No other `_Unwind_*`
function is defined (`_Unwind_Backtrace`, `_Unwind_GetIP`, `_Unwind_FindEnclosingFunction`, `_Unwind_ForcedUnwind`,
`__register_frame`, …): a reference is a link error, the wanted diagnostic that something still assumes a DWARF
unwinder (`14 §3.2`). Forced unwind (pthread cancellation) is not implemented. `__gxx_personality_v0` and
`__gcc_personality_v0` exist only as stubs that print `CBC personality invoked; CBCLowerEH did not run` and abort.

## 5. Landing pads

### 5.1 Region emission (backend)

`CBCAsmInfo.cpp` sets `ExceptionsType = Wasm` (only the generic EH-pad handling of `CodeGen` is used); no
`EH_LABEL` drives the regions (instruction selection drops `ISD::EH_LABEL`). `CBCAsmPrinter` emits **one region per
basic block that has an EH-pad successor**: it covers the last call of the block (`start` = the call instruction,
`end` = just after it) with `target` = the start of the landing-pad block. An `invoke` ends its machine block, so this
is exactly the call of the `invoke`. Call sites of one function therefore never overlap, which matters because the
engine takes the first match and rejects overlapping ranges. Landing pads are ordinary basic blocks; the engine only
needs the target to be an instruction boundary. The region table is written per method by `CBCFileWriter`
(`start`, `end`, `target` as ULEBs, `03-cbc-file-format.md`).

`getExceptionPointerRegister` is `IRACC`; `getExceptionSelectorRegister` is `IR12` but nothing reads it: the selector
is computed in IR by `__cbc_eh_select` (§5.2).

### 5.2 IR rewriting (`CBCLowerEH`)

For each function with a `landingpad`, `CBCLowerEH`:

1. Builds the function's **type table**: the distinct type-info pointers of catch clauses, numbered 1, 2, … per function in order
   of first appearance. Each
   `llvm.eh.typeid.for(T)` becomes the constant number of `T`. A `catch ptr null` clause (catch-all) gets one extra
   number per function.
2. For each landing pad emits a private constant **clause table** global `cbc.lpad.clauses`:

```c
struct __cbc_lpad_clauses {
  uint32_t count;
  uint32_t flags;                // bit 0: cleanup
  struct { int32_t kind;         // 0 catch, 1 filter, 2 catch-all
           int32_t id;           // typeid number (catch, catch-all); -1 (filter)
           const void *tinfo;    // catch: type_info*; filter: pointer to the null-terminated type_info* list
         } c[];                  // a pad without clauses has count 0 and one dummy row
};
```

3. Rewrites the landing pad:

```llvm
lpad:
  %lp = landingpad { ptr, i32 } cleanup catch ptr @_ZTIi catch ptr null
  ; inserted right after it:
  %exn = call ptr @__cbc_eh_landing()
  %sel = call i32 @__cbc_eh_select(ptr %exn, ptr @cbc.lpad.clauses.3)
  ; every extractvalue %lp, 0 → %exn ; extractvalue %lp, 1 → %sel
```

   `landingpad` itself stays (IR validity, and it is what makes the block an EH pad); its results become dead. A
   catch dispatcher that phis the whole aggregate gets the phi split into an exception phi and a selector phi.
4. Rewrites `resume { ptr %exn, i32 %sel }` into `call void @__cbc_eh_resume(ptr %exn)` + `unreachable`.

`DwarfEHPrepare` has nothing left to do because `resume` is gone.

### 5.3 Runtime routines (crt; type matching in libc++abi)

State of `fcb->eh` over the life of one exception:

| Event | `kind` | `in_pad` |
|---|---|---|
| `_Unwind_RaiseException` / `longjmp` raise | 1 / 2 | 0 |
| a landing pad starts (`__cbc_eh_landing`) | unchanged | 1 |
| the pad is a cleanup and finishes (`__cbc_eh_resume`) or does not handle it (`__cbc_eh_select`) | unchanged | 0, then re-raise |
| a C++ handler takes it (`__cxa_begin_catch` → `__cbc_eh_caught`) / the `setjmp` dispatch pad takes the `longjmp` (`__cbc_sjlj_test`) | 0 | 0 |

An exception arriving at a landing pad is **ours** exactly when `kind != 0 && in_pad == 0`. Anything else is
engine-originated: `NoneValueException` from `call.indirect` through a null pointer (E6), `ArithmeticException` from
`DivCheck` (sanitizer mode), or an engine exception raised by code running inside a cleanup pad. C programs contain no
Cangjie code, so these are always errors, and the runtime reports them and aborts; there is no "foreign exception" path.

```c
static void __cbc_eh_check(void) {
  struct __cbc_fcb *f = __cbc_fcb();
  if (f->eh.kind == 0 || f->eh.in_pad) __cbc_engine_exception();   // message + abort()
}
void *__cbc_eh_landing(void) {
  struct __cbc_fcb *f = __cbc_fcb();
  __cbc_eh_check();
  f->eh.in_pad = 1;
  return f->eh.kind == 1 ? f->eh.exc : &__cbc_sjlj_marker;          // longjmp passing through: the marker address
}
_Noreturn void __cbc_continue_unwinding(void) { __cbc_fcb()->eh.in_pad = 0; __cbc_raise(); }

int32_t __cbc_eh_select(void *exn, const struct __cbc_lpad_clauses *t) {
  if (exn == &__cbc_sjlj_marker) {                       // a longjmp passes through
    if (t->flags & 1) return 0;                          // run C++ cleanups on the way (§8.5)
    __cbc_continue_unwinding();
  }
  for (uint32_t i = 0; i < t->count; ++i) {
    switch (t->c[i].kind) {
    case 2: return t->c[i].id;                                                 // catch (...)
    case 0: if (__cbc_can_catch(t->c[i].tinfo, exn, t->c[i].id)) return t->c[i].id; break;
    case 1: if (!__cbc_matches_filter(t->c[i].tinfo, exn)) return t->c[i].id; break;
    }
  }
  if (t->flags & 1) return 0;                            // cleanup only
  __cbc_continue_unwinding();                            // no handler here: keep unwinding
}

void __cbc_eh_resume(void *exn) {                        // noreturn; the target of every rewritten `resume`
  struct __cbc_fcb *f = __cbc_fcb();
  if (exn == &__cbc_sjlj_marker) f->eh.kind = 2; else { f->eh.exc = exn; f->eh.kind = 1; }
  __cbc_continue_unwinding();
}
```

* `__cbc_can_catch(tinfo, exn, sel)` (libc++abi, `cbc_eh_select.cpp`) is the personality's type matching moved into
  a function: `__shim_type_info::can_catch` against the thrown type. On success it stores the **adjusted pointer** and
  the handler switch value `sel` into the `__cxa_exception` header, exactly as phase 1 of `__gxx_personality_v0`
  would, so that `__cxa_begin_catch` returns the right base-class subobject address. `__cbc_matches_filter` tests a
  null-terminated filter list the same way. A C-only link (no libc++abi) gets `cbc_can_catch_stub.bc` (both return 0)
  instead, so the crt's references resolve (`llvm/tools/cbc-ld/crt/cbc_can_catch_stub.c`, added by the link job).
* `__cbc_continue_unwinding` is called from inside `__cbc_eh_select`, i.e. from a frame that has no region, so the
  engine continues unwinding into the landing-pad function's caller; the landing-pad function itself is not
  re-entered because the call to `__cbc_eh_select` is not an `invoke`.

### 5.4 Handlers and `__cxa_begin_catch`

libc++abi's `__cxa_begin_catch` calls `__cbc_eh_caught()` first (`kind = 0, in_pad = 0`), then works unchanged: it
pushes onto `fcb->cxa_globals.caughtExceptions`; `__cxa_end_catch` pops and destroys. `std::current_exception`,
`std::rethrow_exception`, `std::exception_ptr`, nested exceptions and `std::uncaught_exceptions()` work through
those globals.

### 5.5 Interaction with the code generator

* Landing pads do not reload a stack pointer and there is no landing-pad fix-up pass. Spill slots and the untyped
  memory block are at fixed frame offsets, so the first instruction of the pad may use them; the engine has already
  restored callee-saved registers and freed the shadow allocations of every frame it popped.
* Values live into a landing pad are SSA values defined before the `invoke`. Callee-saved registers hold correct
  values (restored while unwinding); values in volatile registers are dead across the call by construction; spilled
  values are in the frame, which is intact.

## 6. `noexcept`, terminate, uncaught exceptions

* Clang emits terminate landing pads (`catch ptr null` + `__clang_call_terminate`) for `noexcept` functions; they are
  ordinary catch-alls (not re-verified end to end).
* There is no wrapper around `__cbc_main`: `CBCSynthesizeEntry` builds no `invoke`. An exception that no frame
  handles reaches the engine's top of the stack, which is fatal (`engine_cxx_uncaught_exception`: "a CBC exception
  escaped to native code", `13-engine-changes.md`). `std::terminate` and the terminate handler are not called and
  the `terminate called after throwing an instance of …` message is not printed (open item, §10). Cleanups run on the
  way (single phase, §4).
* An engine-originated exception never reaches a handler as an exception: the first landing pad it meets reports it
  and aborts (§5.3).
* An exception cannot cross a native frame (fatal, `13-engine-changes.md`); a callback called from native code must
  catch.

## 7. Costs

* No cost on the non-throwing path except region table bytes (three ULEBs per `invoke`) and the landing-pad code
  (`__cbc_eh_landing` + `__cbc_eh_select` calls and the clause table).
* Throwing: one runtime allocation (`NoneValueException`) per raise and one more per landing pad that continues
  unwinding (§3), one call to `__cbc_eh_select` per landing pad on the way. Unwinding frames without landing pads is
  done by the engine at native speed.

## 8. `setjmp`/`longjmp`

### 8.1 Model

The same marker mechanism with payload kind 2 (§3). `longjmp` raises the marker with the target frame's token in the
FCB; every C++ cleanup pad on the way passes it on (§5.3); a function that called `setjmp` has a dispatch landing
pad that recognises its own token and resumes at the `setjmp` site. The structure follows the WebAssembly
Emscripten SjLj lowering (calls become invokes to a dispatch pad that selects the `setjmp` continuation); SSA repair
is different (§8.3 step 7).

### 8.2 `jmp_buf` contents

The host `jmp_buf` type is kept (headers are native); only its first 32 bytes are written by `__cbc_setjmp`:

```c
struct __cbc_jmp { uint64_t magic /* 1 */; uint64_t token; uint32_t label; uint32_t pad; uint64_t shadow; };
//                 byte 0                   byte 8          byte 16         byte 20       byte 24
```

The host `jmp_buf` is larger than this on every supported host; use the host type, do not invent a smaller one.

### 8.3 Transformation of a function that calls `setjmp` (`CBCLowerSjLj`)

`lowerFunction` in `CBCLowerSjLj.cpp`, per function with at least one direct call to `setjmp`, `_setjmp`, `sigsetjmp`
or `__sigsetjmp` (glibc's `setjmp` macro is `_setjmp`):

1. **Rejections.** A function with any EH pad (`BB.isEHPad()`) is a fatal error `CBC setjmp and C++ catch in the same
   function is not supported yet: <function>` (§8.6). Any use of a `setjmp`-family function in the module that is
   not a direct call is the fatal error `taking the address of 'setjmp' is not supported on CBC`.
2. **Personality.** A function without a personality gets `__gcc_personality_v0` (the crt's abort stub; it is never
   called, the engine does not run personalities). An existing personality is kept.
3. **Frame token.** At entry, `%sjlj.tok.i = ptrtoint (alloca i8)`: the address of a byte in the function's untyped
   memory block (`04 §5.2`), unique while the activation is live.
4. **`setjmp` sites.** Site `i` (numbered `0..n-1` in the order the pass finds them; the numbering is never changed
   afterwards) becomes: the block is split after the call; the buffer pointer is stored in an entry-block `alloca ptr`
   slot (`sjlj.buf`); `%s = stacksave`; `call void @__cbc_setjmp(ptr %buf, i64 %tok, i32 i, i64 %s)`; the continuation
   block starts with the PHI `sjlj.r`, incoming 0 from the direct path. `__cbc_setjmp` writes the flag 1, the token,
   the site and the shadow cursor into the buffer (§8.2).
5. **Dispatch landing pad.** One shared pad for the function:

```llvm
sjlj.lpad:
  %lp    = landingpad { ptr, i32 } cleanup
  %which = call i32 @__cbc_sjlj_test(i64 %tok)      ; site+1 if the pending longjmp targets %tok, else 0
  %c0 = icmp eq i32 %which, 1 ; br i1 %c0, label %sjlj.val, label %sjlj.next ...   ; one test per site, in a chain
sjlj.val:                                           ; one per site
  %b  = load ptr, ptr %sjlj.buf                     ; buffer reloaded from the entry slot
  %sh = load i64, ptr (%b + 24)                     ; the shadow cursor saved by __cbc_setjmp
  call void @llvm.stackrestore(%sh)                 ; frees what the frame allocated after the setjmp
  %v  = call i32 @__cbc_sjlj_value()                ; the longjmp value (0 mapped to 1)
  br label %sjlj.after                              ; PHI incoming %v
sjlj.notours:
  call void @__cbc_continue_unwinding()
  unreachable
```

   The pad is the first place that runs in this frame after the unwinder has popped (and freed) the frames above it.
   The entry watermark alone would not be enough: the `setjmp` frame is not popped, so allocations it made after
   `setjmp` would survive (`04 §5.4`); the function has `usesAlloca = 1` because of `stacksave`/`stackrestore`.
   Reading the shadow word through the saved buffer pointer (not through a value defined before the `setjmp`) keeps
   the pad valid when it is reached from a call that precedes the `setjmp`.
6. **Protection.** Every call of the function that is not an intrinsic, not inline asm, not one of the runtime helpers
   (`__cbc_setjmp`, `__cbc_sjlj_test`, `__cbc_sjlj_value`, `__cbc_continue_unwinding`, `__cbc_raise`, `__cbc_fcb`,
   `__cbc_check_host`, `__cbc_image_init`, `__cbc_image_base`, `__cbc_lib_start`) and not in one of the pass's own
   blocks, becomes an `invoke` whose unwind edge is `sjlj.lpad` and whose normal edge is a new block split after the
   call. That includes `nounwind` calls (a `nounwind` callee may still reach `longjmp`) and calls before the first
   `setjmp`; `longjmp` itself is such a call, and that invoke is what delivers the marker into the pad.
7. **SSA repair.** The pad can be reached from any call, so a value defined before a call and used after the
   `setjmp` no longer dominates its use. For up to 16 rounds the pass computes a dominator tree and replaces every
   non-alloca value that has a use it does not dominate by a stack slot (`DemoteRegToStack`, `DemotePHIToStack`).
   A `longjmp` back to the `setjmp` thus sees the last stored value of every such local, which is stronger than C
   (only `volatile` locals are guaranteed).
8. **Self-check.** `verifyFunction` runs on the result in every build (not only with assertions) and a failure is
   `report_fatal_error("CBC setjmp lowering produced invalid IR: …")`.

```c
int32_t __cbc_sjlj_test(uint64_t tok) {          // crt
  struct __cbc_fcb *f = __cbc_fcb();
  __cbc_eh_check();                              // engine-originated exception: report, abort
  if (f->eh.kind != 2 || f->eh.jmp_token != tok) return 0;   // state left untouched
  f->eh.kind = 0; f->eh.in_pad = 0;              // this longjmp is consumed here
  return (int32_t)f->eh.jmp_label + 1;
}
int __cbc_sjlj_value(void) { int v = __cbc_fcb()->eh.jmp_value; return v ? v : 1; }
```

### 8.4 The shape the pass must produce

A function that did nothing but `setjmp` then `longjmp` once made `ld.lld --cbc` abort in `LiveVariables.cpp`
(`Can't find reaching def for virtreg`): the pass had produced a CFG that was not valid SSA (stale PHI incoming
blocks after the invoke splits, and values that no longer dominated their uses through the new unwind edges). The
cure is in the IR the pass emits, never a special case in `LiveVariables`. The invariants that now hold, and must
keep holding when the pass changes:

1. **The result passes `verifyFunction`** (step 8). If instruction selection ever asserts in `LiveVariables`
   (`Can't find reaching def`) or `MachineVerifier` on a setjmp function, suspect invalid IR first.
2. **The `setjmp` PHI has exactly the predecessor set of its block**: the constant 0 from the direct path and the
   `__cbc_sjlj_value()` result from the site's `sjlj.val` block, nothing else. Splitting blocks for the invoke rewrite
   retargets PHIs of successors, and the `setjmp` block itself is split when it contains another ordinary call, so the
   PHI incoming list is rebuilt from `predecessors(Cont)` after all splits. A stray predecessor is a bug in the
   rewrite, not something the PHI papers over.
3. **The dispatch pad is created once and nothing is inserted in front of its `landingpad`** (it must be the first
   non-PHI instruction; `CBCLowerGlobals` already preserves this for the pads it sees). The pass's own blocks
   (`sjlj.lpad`, `sjlj.next`, `sjlj.val`, `sjlj.notours`) are in the skip set so their calls are never converted to
   invokes; a new block that contains a non-helper call must be added to the set.
4. **Nothing the pad reads may be defined after a call that can reach it.** The buffer pointer lives in an entry-block
   slot (§8.3 step 4) because the pad is reachable from calls that come before the `setjmp`; other values are demoted
   to slots by step 7.
5. **Site numbers are `0..n-1`, the test returns `site + 1`, 0 means "not ours"**, matching the crt; they are not
   renumbered after splitting.
6. **A function with a `setjmp` and any EH pad is rejected** (step 1) instead of producing two pads.
7. The `jmp_buf` offsets written by `__cbc_setjmp` (§8.2) and read by the pad (24) agree.

Guards: `cbc-stdlib-tests/c/setjmp.c` (`setjmp` then `longjmp` in `main`, the original failure) and
`cbc-stdlib-tests/c/setjmp-after-call.c` (a call before the `setjmp` in the same block, a buffer address computed
after that call, a `longjmp` from a `noinline` callee, three activations; it covers invariants 2 and 4). Both pass at
`-O1`. No `lit` test exercises the pass (§10).

### 8.5 `longjmp`

Defined in `crt-cbc.bc` (`10 §3.2`; there is no libc overlay):

```c
_Noreturn void longjmp(void *buf, int v) {
  unsigned long *p = buf; unsigned *u = buf;  struct __cbc_fcb *f = __cbc_fcb();
  f->eh.kind = 2; f->eh.in_pad = 0; f->eh.jmp_token = p[1]; f->eh.jmp_label = u[4];
  f->eh.jmp_value = v ? v : 1;
  __cbc_raise();
}
```

* **C++ cleanups between the `longjmp` and the `setjmp` frame.** A cleanup pad that the marker reaches runs
  (`__cbc_eh_select` returns 0 for cleanup pads); pure catch pads pass it on. `longjmp` is declared `nounwind` in the
  libc headers, so the optimizer is free to delete the unwind edge on a path that only reaches `longjmp` (inlining
  `longjmp`'s caller, `FunctionAttrs`): then no cleanup runs. This matches native behaviour, and the C++ standard
  makes skipping non-trivial destructors by `longjmp` undefined. Do not rely on either outcome. (Measured with
  a function `b { G g; c(); }` whose callee `c` calls `longjmp`: the destructor runs when `c` is not inlined into `b`
  and does not run when it is.)
* **`longjmp` to a frame that has returned.** No live token matches; the marker reaches the top of the stack and is
  fatal like any uncaught exception (§6). Native behaviour is undefined.
* **The same `longjmp` family.** Only `longjmp` is defined. `_longjmp`, `siglongjmp` and `__longjmp_chk` have no
  CBC definition: a call to them resolves to the host function, which cannot unwind CBC frames (`10 §3.2`; open item
  §10). `sigsetjmp`'s `savemask` argument is ignored: `__cbc_setjmp` does not save the signal mask.

### 8.6 What is not supported

* **`setjmp` together with C++ EH in one function.** The function is rejected (step 1). This includes a function that
  only needs cleanups (a local with a destructor, after optimization) next to the `setjmp`. The merge design (not
  implemented): `CBCLowerEH` builds the one pad of the function and the `setjmp` dispatch becomes an extra clause
  of it: the pad calls `__cbc_eh_landing`, then `__cbc_sjlj_test(tok)`; a non-zero result branches to the site's
  continuation, zero falls through to `__cbc_eh_select` for the C++ clauses, so `__cbc_sjlj_test` must keep its
  property of not touching `in_pad`.
* **Address of `setjmp`.** Taking the address of, or calling indirectly, a `setjmp`-family function is a compile-time
  error (C17 7.13.1.1 restricts `setjmp` to a few call contexts, so portable code never does this). The `setjmp` family
  has no definition anywhere: a call means something only at its call site, where the pass rewrites it. The check
  runs only in a module that also contains a direct `setjmp` call (§10).
* **`__builtin_setjmp`/`__builtin_longjmp`**: not lowered by this pass (the GCC torture tests `built-in-setjmp` and
  `pr84521` are excluded in `cbc-stdlib-tests/run.sh`); see `31-native-functions.md` for `setjmp` across the
  bytecode/native boundary (undefined).
* A function that does not call `setjmp` needs nothing: the marker unwinds through it like any exception.

## 9. Testing

* `llvm/test/CodeGen/CBC/frame-mem.ll` (`@eh`): an `invoke`/`landingpad` function compiled with `llc` must not reload
  a stack pointer in the pad. There is no other `lit` test of regions, clause tables or the two passes (§10).
* End to end (`cbc-stdlib-tests/run.sh`, needs the engine): C++ `cxx/throw.cpp`, `cxx/unwind.cpp` (destructor runs
  during unwinding), `cxx/catch_base.cpp` (catch by base class, `catch (...)`), `cxx/runtime_error.cpp`, `cxx/rtti.cpp`;
  C `c/setjmp.c`, `c/setjmp-after-call.c`; the GCC torture tests that use `setjmp` (`20210505-1`, `pr56982`, `pr41239`)
  at `-O0..-O3`.
* Not covered by any test today: rethrow and nested exceptions, `std::exception_ptr`, `noexcept` terminate, filters
  (`throw()` specifications), `longjmp` across a cleanup pad, `setjmp` in a function with a `volatile` local (§10).

## 10. Open items and potential improvements

| Item | Estimate / reason |
|---|---|
| Add `lit` tests: `llc -march=cbc` on IR with `invoke`/`landingpad` (region count, clause table, type ids), and on a `setjmp` function with `-print-after=cbc-lower-sjlj` (PHI predecessors, entry slot, skip set) | small; the only guard of §8.4 today is end to end and needs the engine |
| Uncaught exception: wrap `__cbc_main` in an `invoke` with a catch-all pad that calls `__cxa_begin_catch` and `std::terminate` (so `set_terminate` handlers and the message work) instead of the engine's fatal error | small, in `CBCSynthesizeEntry`; keeps the callback rule (an exception must not cross a native frame) |
| `setjmp` and C++ EH in one function: one merged pad (§8.6) | medium; today a fatal error |
| `_longjmp`, `siglongjmp`, `__longjmp_chk`: crt definitions (aliases of `longjmp`; `siglongjmp` restoring the mask natively); `sigsetjmp` saving the mask | small |
| Address-of-`setjmp` check without a call site in the module; both `setjmp` errors are `report_fatal_error` (an `ld.lld` crash with a stack dump), not diagnostics | small |
| Tests for rethrow, nested exceptions, `exception_ptr`, `noexcept` terminate, filters, `longjmp` through cleanups; the libc++abi `test/` subset and the LLVM test-suite `SingleSource/Regression/C/longjmp*` were planned and not ported | medium |
| `__builtin_setjmp`/`__builtin_longjmp` | not planned; programs get the native or error path |
