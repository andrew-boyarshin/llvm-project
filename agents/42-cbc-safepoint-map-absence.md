# 42 — Absent safepoint records: what the engine does, what it should do

Status 2026-12-04: **defect found in an implemented change; fix F-B implemented in the engine (section 9), not yet verified at run time.** Commit `5ed89f3bf63c` stopped writing the empty safepoint record that every C/C++ state point used to have (`CBCFileWriter.cpp`, `codeBlock`). That saved 2.81 MiB of the CJMP engine image, and the saving is real and stays (`39-cjmp-engine-size.md` §3.4, measured again in section 7 of that document). The commit message and doc 39 justify it with "the engine already treats a missing record as no roots". Reading the engine shows that this is not what it does. This document records what it does, why that can matter, and the smallest change that makes the writer's rule true. Paths are relative to `llvm-project-upstream`; `cbc-engine/` marks the engine repository.

Contents: 1 The writer's rule · 2 What the engine does · 3 The defect · 4 When it can bite · 5 Fix · 6 Tests · 7 Rollout · 8 Open questions · 9 Implementation status.

---

## 1. The writer's rule

`codeBlock` emits records (`position ULEB, u16 register mask = 0, ULEB 0, ULEB 0`) for the state points of a method **only if the method has typed slots** (`!M.TypedSlots.empty()`). In practice that is `__cbc_lib_start`, which keeps a tuple slot live across the copy of the image (`imagePrologue`). Every other method writes a zero-length GC map. The image's `gc maps` fell from 2.95 to 0.14 MiB.

## 2. What the engine does

Three places read the per-method GC records. All three treat "no record for this position" as an inconsistency.

| Place | Behaviour on a missing record |
|---|---|
| `cbc-engine/src/cbc/isa_rewriter.cpp`, `CalculatePositionalGCInfo` | `if (it == infos.end()) continue;` — the state point gets **no** `GCPositionalInfo` at all, so the parameter slots the rewriter knows for that point (`point.paramRefSlots`, `point.paramRecSlots`) are dropped with it |
| `cbc-engine/src/runtimesupport/impl/gc_support.cpp`, `VisitGCFrameRoots` | logs at **ERROR** `cannot find info for position (fuh=…, ip=…, fp=…, pos=…)` and **returns** |
| `cbc-engine/src/runtimesupport/impl/stack_expansion.cpp`, `FindPositionalInfo` | logs at **ERROR** `gc info not found (pos=…)`, and its comment states the contract: "GC info, however, is required at every state point" |

`Reader::Read<Code>` does accept a zero-length map (doc 39's reading of that is right), and the typed-slot references (`bc->gcInfo.refOffsets`) are visited after the early return, so a method without typed slots loses nothing there. That is the part of the argument that holds.

## 3. The defect

`VisitGCFrameRoots` does more than visit roots. After the roots, at the end of the function:

```cpp
auto savedRegsMap = bc->savedIRegs;
...
regsLocationTable->UpdateRegLocations(savedRegsMap, calleeSavedRegsEnd);
```

`bc->savedIRegs` is the method's set of used non-volatile integer registers (`isa_rewriter.cpp`: `.savedIRegs = NonVolatileRegs(code.UsedNonVolIRegMask() << IReg::FIRST_NON_VOL)`). `RegistersTable` starts as the register file at the top of the stack; walking down the stack, each frame says "the registers I saved are in my frame at this address", so the frames **above** it read the right values for their live registers. The update is independent of whether the method has any reference.

With the early return, a frame whose position has no record **does not run that update**. Before commit `5ed89f3bf63c` every C/C++ state point had a record, so the update always ran; since the commit it is skipped for every C/C++ frame on the stack during a collection (and during a stack expansion, which calls the same function at `stack_expansion.cpp`).

So the claim "the skipped scan is the empty one the old records described" (doc 39 §3.4) is incomplete: what is skipped is the scan **and** the register-location update. Secondary effects:

* one ERROR line per C/C++ frame per collection and per stack expansion (whether it prints depends on the level of the `gc` log channel; it is an error-level message either way, and a deliberate omission should not produce one);
* `CalculatePositionalGCInfo` drops `paramRefSlots`/`paramRecSlots` for states without a record. For C ABI calls those are empty, so this is harmless today and wrong in general.

## 4. When it can bite

The update matters only if some frame **above** a record-less frame has a live reference in a non-volatile integer register: its `regMask` is non-zero, and the register's value was saved by the record-less callee. C/C++ methods never have references. Interpreted managed (Cangjie bytecode) frames do.

* **The keels port as built (docs 35/38)**: C++ CBC frames sit above native Cangjie code, whose roots the Cangjie runtime scans from its own maps, and below the engine entry. No interpreted frame with a register-held reference lies above a C++ frame in that stack, so the defect is not expected to show there. (Neither doc 39 nor the commit records a run on a device with the shipped change; that run is the cheap check, §8 item 1.)
* **A mixed image** (Cangjie bytecode calling CBC C/C++, which then collects — a callback into managed code that allocates, or a native allocation that triggers a collection): the managed frame's reference lives in a non-volatile register; the C frame saves it; the update is skipped; the scan reads the register file as left by the callee. The result is a stale or foreign value treated as a reference (a crash or heap corruption), or a reference that is not updated when the object moves.

This has been established by reading, not by running a failing case: no such mixed program exists in the tree yet. Section 6 gives the test that would show it.

## 5. Fix

Make the writer's rule an explicit engine contract: **a method that has no typed slots and no GC map has an empty record at every state point.** Two ways to implement that.

### 5.1 F-B (recommended): synthesize at rewrite time

In `CalculatePositionalGCInfo`, when the method's liveness blob is empty and the method has no typed slots, build an entry for every state point from the rewriter's own state-point list (a sketch; `stackAllocSigsCount` is the typed-slot count that `Reader::Read<Code>` reads, and the accessor to use on `MethodCode` has to be checked):

```cpp
// A method without typed slots may omit its GC map (CBCFileWriter::codeBlock): every state point is then empty.
bool elided = livenessInfo.Size() == 0 && code.stackAllocSigsCount == 0;
...
for (auto& point : statePoints) {
    auto it = infos.find(point.originalPos);
    if (it == infos.end() && !elided) continue;                 // a real inconsistency, as before
    GCPositionalInfo entry{ .rewrittenPos = ..., .regMask = it == infos.end() ? 0 : it->second.regMask,
                            .untypedRefSlots = ..., .paramRefSlots = point.paramRefSlots,
                            .paramRecSlots = point.paramRecSlots, .mutPairs = {} };
    ...
}
```

* Everything downstream (`VisitGCFrameRoots`, `FindPositionalInfo`, the register-location update) sees exactly what it saw before the writer change, so no other code needs to know.
* The file keeps the saving. The cost is an in-memory entry per state point for each method the engine has rewritten (the engine already paid that before the change).
* A method **with** typed slots still has its records; a missing record there is still an error.

### 5.2 F-A: handle it where it is read

In `VisitGCFrameRoots` and `FindPositionalInfo`: if no record is found and `bc->gcInfo.refOffsets` is empty and the liveness blob is empty, use a static empty `GCPositionalInfo`, log at TRACE, and continue to the register-location update. No per-point memory, but two readers must know the rule, and `paramRefSlots` is still lost.

F-A is a possible later memory optimization; with the compact code header of `41-cbc-method-index-v2.md` §4 the flag `noGcMap` states the rule in the file instead of inferring it.

### 5.3 What does not change

The writer (`codeBlock`) and the image: the saving of 2.81 MiB stays. Only the engine (`libcbcengine.so`) is rebuilt; no relink of the engine library is needed to test the fix on an installed image.

## 6. Tests

| Test | Expected before the fix | After |
|---|---|---|
| **Reproducer**: a managed (Cangjie bytecode) function holds an object reference in a non-volatile register, calls a C function compiled with ClangCBC that uses callee-saved registers (enough live values, or an inline-asm clobber list) and calls back into managed code that forces a collection with the object movable; after the return the reference must still reach the object and its fields must be intact | wrong value or crash (to be confirmed by running it; this has not been done) | passes |
| GC log: collect with only C/C++ frames on the stack | one `cannot find info` per frame | none |
| Stack expansion over a deep C recursion | one `gc info not found` per frame | none |
| A method with typed slots and a deleted record (hand-made image) | ERROR, as before | ERROR (the guard `!elided` keeps it) |
| `cbc-stdlib-tests/run.sh` and `run-android.sh` | pass | pass |
| image size: `size_review.py image` | `gc maps` 0.14 MiB | 0.14 MiB |

The reproducer belongs with the engine's GC tests (`cbc-engine/test/`). If a mixed image cannot be built with the current test harness, a unit test of `VisitGCFrameRoots` with a hand-built `ExecBytecodeInfo` (`savedIRegs` set, empty `positionalInfo`, a `RegistersTable` with a known layout) shows the missing update without any image.

## 7. Rollout

1. Engine: F-B, with the unit test. (Engine repository, branch `cbc`.)
2. Rebuild `libcbcengine.so` (`build-keels-cbc.sh engine install`, which does not touch the bitcode or the link).
3. Correct doc 39 §3.4 and the comment in `CBCFileWriter.cpp` (`codeBlock`), which says the engine "accepts a zero-length map: a state point with no record logs an error and scans no roots": after F-B the first half is true and the second is not.
4. Until step 1 lands, do not combine CBC C/C++ with interpreted managed frames that keep references in registers in one image, or revert the writer rule (2.81 MiB).

## 8. Open questions

1. Is the `gc` channel's ERROR level visible in release builds of `libcbcengine.so`? If it is, today's logs already contain one line per C/C++ frame per collection on the device; a look at `adb logcat` of a keels run during a collection answers it in a minute.
2. `savedIRegs` is the *used* non-volatile set of a method; is it possible that a C method uses no non-volatile register at all, in which case the missing update would be a no-op for it? Many small methods are like that, which is why the failure needs a callee that does save registers.

## 9. Implementation status

Engine repository, branch `cbc`, uncommitted at the time of writing:

* `src/cbc/isa_rewriter.cpp`, `CalculatePositionalGCInfo`: `elided = livenessInfo.Size() == 0 && code.StackAllocSigsCount() == 0`. For an elided method every state point gets an entry (`regMask` 0, no untyped slots, no mutation pairs, the rewriter's own `paramRefSlots`/`paramRecSlots`). Otherwise a missing record is skipped as before, so a method with typed slots or with some records but not all keeps the error path. Typed slots in the writer (`M.TypedSlots`) are the `stackAllocSigs` the engine reads, which is why that count is the test.
* `src/engine/image/cbc_file.h`: `Code::StackAllocSigsCount()` is `const`.
* `test/cbc_test.cpp`: `CbcTest.MethodWithoutGcMapHasEmptyRecordAtEveryStatePoint` (`TEST_ASM`, uses `main` of `direct-call.asm`). It guards the record; it does not prove the elision path, because the assembler may already write a record for that call. **It is skipped on this machine: `cbc-asm` is not in the test resources.**
* `llvm/lib/Target/CBC/CBCFileWriter.cpp`: the comment in `codeBlock` now states the rule the engine implements. Comment only; no rebuild of the toolchain is needed.

Run: `python3 build.py build ... --run-tests` (the command of the engine's `AGENTS.md`) compiles with the change; 2 006 tests, 1 668 passed, 338 skipped (assembler), 0 failed. Not done: the reproducer of section 6 (mixed managed and C frames), a unit test of `VisitGCFrameRoots`, `./build.sh` plus install into the SDK, and a device run. The first two are what would show the defect and the fix at run time.
