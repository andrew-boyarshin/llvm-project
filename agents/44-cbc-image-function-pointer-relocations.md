# 44 — Function-pointer relocations of the data image as a table, not as code

Status 2026-12-04: **design, not implemented.** Found while checking the "instructions" row of `39-cjmp-engine-size.md` (section 7): 1.39 MiB of the 23.56 MiB of instructions is not C++ code at all. It is generated start-up code that stores one function pointer into the data image per vtable slot and handler-table entry. The native library pays 0.41 MiB of packed relocation records for the same information. Paths are relative to `llvm-project-upstream`; `cbc-engine/` marks the engine repository.

Contents: 1 What is generated today · 2 Measurements · 3 Why it costs more than bytes · 4 Design · 5 Interaction with the other documents · 6 Tests · 7 Size · 8 Open questions.

---

## 1. What is generated today

`CBCLowerGlobals.cpp` lays all initialized globals out in one data image (blob `B`). A relocation inside it is one of:

| Kind | Handled by |
|---|---|
| `ImageAbs` (a pointer to other data of the image) | **a table**: 4-byte offsets in blob `R`, applied by `__cbc_apply_image_relocs(image, R, count, base)` |
| `FnPtr` (a pointer to a CBC function: vtable slots, handler tables, `std::function` targets) | **code**: one `store @function, image+slot` per relocation, which selects to `ld.fnptr` + `st.raw.mem.64` |
| `NativeFnPtr`, `NativeAbs` (a native function or datum) | code, in the same functions |

The code goes into `__cbc_image_init` (called from `__cbc_lib_start`), split into functions `__cbc_image_init.N` of at most `FnPtrCap = 1000` relocations because "a method's literal table holds 4095 entries, and each out-of-range displacement plus each `ld.fnptr` consumes one" (`CBCLowerGlobals.cpp`, `emitPointerStores`; the design is in `07-ir-passes.md` §3.5 and `10-linker-and-runtime.md` §4.4).

## 2. Measurements

From the link map of doc 39 (`keels.map.cbc`, instruction sizes unchanged by later writer changes) and the installed image.

| Quantity | Value |
|---|---|
| `__cbc_image_init.N` methods | 160, plus the bare `__cbc_image_init` that calls them (1 127 bytes = 160 `call.c` of 7 bytes + `ret`) |
| code of the 161 methods | 1 455 746 bytes = **1.39 MiB** (largest chunk 12 464 bytes, median 8 943) |
| relocations in them | 159 001 to 160 000: the generator makes chunks of exactly 1 000 and there are 160 of them, 159 of them full |
| bytes per relocation | 1 454 619 ÷ about 159 500 = **9.1** |
| data blob `B` / reloc blob `R` in the image | 4 219 528 / 115 132 bytes (R = 28 783 `ImageAbs` entries, 4 bytes each) |
| functions with an exported stub (doc 43) | 66 275, so a function is stored into 2.4 slots on average |
| the native counterpart | `.rela.dyn` 0.41 MiB (packed `ANDROID_RELA`) and the pointers themselves in `.data.rel.ro` 1.60 MiB |

(The image's blobs add up to 4.13 MiB. Doc 39 originally quoted 4.65 MiB; that was an artifact of re-encoding the decoded text of binary blobs, corrected in section 7 of doc 39.)

## 3. Why it costs more than bytes

1. **Start-up work in the interpreter.** Every launch runs `__cbc_image_init` once. Each of the 161 methods is rewritten from CBC to the interpreter's internal form before it runs, and each of the ~159 500 `ld.fnptr` is resolved by name at that point (`isa_rewriter.cpp` `LoadFuncPtr`: `CName`, `ResolveCSymbol` → `FindMethodInType` with a bucket scan and string compare, then the function handle's `nativePtr`). That is 1.4 MiB of bytecode and 160 000 lookups before the first line of application code. The time has not been measured; it is the first thing to measure (§6).
2. **A hard cap that shapes the code.** The 1 000-relocation chunking exists only because the literal table is limited. A table has no such limit.
3. **The information is tiny.** For a vtable slot the compiler knows only: which slot, which function. The stub of a function has an index (the wrap numbers the stubs by ascending definition offset of the EXPORTED methods; `entrypoint.cpp` pairs them the same way). 160 000 (slot, index) pairs are much less than 9.1 bytes each.

## 4. Design

### 4.1 REL-style table: the index lives in the slot

Like ELF `REL` (as opposed to `RELA`), keep the "addend" in the slot itself:

* In the data blob `B` the slot of a function-pointer relocation holds the **export index** of the target (a u64; the compiler knows it when it lays the image out, see 4.3). Slots that hold zeros today hold small integers; the blob is not larger.
* A new blob `F` lists the slots: a sequence of ULEB deltas of the slot offsets in units of 8 bytes. Vtable slots are consecutive, so most deltas are 1: one byte per relocation, about 0.15 MiB for 160 000.
* A helper `__cbc_apply_fnptr_relocs(image, F, byteCount)` runs once, after the blob has been copied and the `ImageAbs` relocations applied (the same position as the stores today). For each slot it does `*slot = stubAddress(*slot)`, where `stubAddress(i)` is `__cbc_tramp_begin + stride * i`.

No `ld.fnptr`, no name, no function handle, no literal-table entry and no chunk functions are involved. `__cbc_image_init` becomes: copy, apply `R`, apply `F`, then the (few) native stores.

### 4.2 Where the helper lives

Recommended: **in the wrap**, as a few lines of native code in the host ELF next to `__cbc_universal_c2i` (`lld/CBC/CBCWrap.cpp`, `buildTableAsm`). It sees `__cbc_tramp_begin` and the stride directly, so it needs no engine API and follows doc 43 T1 for free (a stride of 8 or 16 is a constant of the generated code). The image reaches it through the native table of doc 34 (`ld.native #i` + `call.c.indirect`), which is the mechanism for product-defined native functions that may be hidden. The engine is unchanged.

Alternative: an engine function that finds the host descriptor of the calling image (the engine registers it at bind, `Trampolines::Register`). It works too but ties the format to an engine entry for something the wrap can do alone.

### 4.3 Writer and IR pass

* `CBCLowerGlobals.cpp`: for `RelocKind::FnPtr` with a zero addend and a CBC function target, do not emit a store. Record `(Slot, Function*)`, and write the function's export index into the blob at `Slot`. The export index of a function is its rank among the methods with `IsExport` in emission order. That is known only at `buildCBCFile` time, so the pass leaves a marker (a per-function export ordinal assigned in the same order as the writer's) or the writer patches the blob when it computes `IsExport`. Patching in the writer is simpler: the pass hands the writer the list `(slot, function name)` as module metadata, and `buildCBCFile` fills the slots and builds `F`.
* A relocation with a non-zero addend (a pointer into the middle of a function) and the native kinds keep the existing code path. They are a handful.
* `CBCFileWriter.cpp` `imagePrologue`: add a third phase after the reloc call: `initstr` of `F`, `call.c` of the helper. The prologue already does this for `R`.
* `__cbc_image_init.N` keep existing as a fallback for the rare relocations; for the keels image they disappear.

### 4.4 Interaction with address-taken stubs

Every function stored in a vtable is address-taken, hence EXPORTED, hence has a stub (doc 43), so an index always exists. A function that the compiler has taken the address of only in a data initializer is the case that matters: `Fn.hasAddressTaken()` is evaluated on the composite module **after** `CBCLowerGlobals` has rewritten the initializers into stores, and a store of the function is a use. If the pass stops emitting the store, the use disappears, and `AddressTaken` would be false for functions that only appear in vtables, **and the function would lose its stub while the table still needs it**. The pass must mark such functions explicitly: `cbc-addr-taken` is the existing attribute for that (`CBCAsmPrinter.cpp`: `Fn.hasAddressTaken() || Fn.hasFnAttribute("cbc-addr-taken")`). Set it on every function that is the target of a table relocation. This is the one place where a mistake silently produces a missing stub, so it has its own test (§6).

## 5. Interaction with the other documents

* Doc 40 (names): with tokens in place the `ld.fnptr` operands are tokens; with this design most of them disappear altogether. The call-by-definition of doc 40 §4 still matters for `call.c`.
* Doc 41 (index): independent.
* Doc 43 (trampolines): the index space is the stub numbering; T1's stride change is invisible here. T2 (token pointers for non-escaping functions) would change what the slot holds (a token index instead of a stub index) and fits the same table.

## 6. Tests

| Test | Checks |
|---|---|
| a class with virtual functions, an object created and called through its vtable from CBC code | the slot holds the right stub; the call works |
| the same vtable called from native code (`qsort` with a comparator that is a virtual function's thunk, or a C callback table) | the stub address is real machine code |
| a function whose address appears **only** in a data initializer (a handler table) | it has a stub (the §4.4 case): `llvm-readelf -S` shows `.cbc.tramp` counting it; the table entry works |
| a pointer with a non-zero addend and a native function pointer in the same image | the old code path still runs |
| the keels image | `__cbc_image_init.N` are gone; `size_review.py pairs` shows no `__cbc_image_init` family; the engine draws the same screen |
| start-up time of the keels app from process start to first frame, before and after | measured, not assumed |
| `cbc_stats.py` on the new image | `F` is accounted for; no new unlabeled hole |

## 7. Size

Raw, installed image.

| Item | MiB |
|---|---:|
| `__cbc_image_init` family today | 1.39 |
| blob `F`: 159 500 one-byte deltas | 0.15 |
| the indices in the slots of `B` | 0 (the slots exist today) |
| **Saving** | **about 1.2** |

A variant that keeps the index in the table instead of the slot (delta + ULEB index, about 4 bytes per entry) is 0.61 MiB and saves 0.78 MiB; the REL-style form is smaller because the slots are free.

Compressed (deflate-6) the gain is smaller than the raw one: the generated code compresses well (instructions deflate to 0.36 of their size, so about 0.5 MiB for these), and the indices in the slots add entropy (about 160 000 values of 16 bits). Expect a few tenths of a MiB; this has not been measured. The case for the change is the installed size and the start-up work in §3, not the download.

## 8. Open questions

1. How long do the 161 methods take to rewrite and run on the device? A trace of the engine start (or the timestamps of `__cbc_image_init` entry and exit in the engine log) gives the number that makes this worth doing before or after doc 41.
2. `__cbc_apply_image_relocs` is named in `CBCFileWriter.cpp` as a function of the runtime; doing the same for `ImageAbs` in the wrap's native helper (so both relocation kinds are one native loop) would remove one more call from the prologue. The 28 783 `ImageAbs` entries could be delta-coded too (115 132 → about 30 000 bytes, −0.08 MiB).
3. Is a stride that is not a power of two ever wanted? Doc 43 says no (the host descriptor requires a power of two); the helper would need a multiply instead of a shift otherwise.
