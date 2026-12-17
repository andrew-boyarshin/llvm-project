# 44 — Load-time pointer fixups of the CBC data image

Status 2026-12-17: **option E is implemented** (section 9). Sections 1 to 8 are the analysis and the plan, with the measurements taken before it (CJMP keels linked with `--cbc-internalize`, this tree's compiler); section 9 says what was built and what it measured. Paths are relative to `llvm-project-upstream`; `cbc-engine/` marks the engine repository.

The data image contains 184 739 pointers that only become known when the library is loaded. CBC spends **1.48 MiB** of the file on them, the native library **0.46 MiB**. The information itself fits in **about 1 KiB** if the format keeps the targets in the pointer slots, which are in the file anyway and hold zeros today.

Contents: 1 What is generated today · 2 Measurements · 3 The same fixups in other relocation formats · 4 Can it be better · 5 What to do with `__cbc_image_init` · 6 Implementation · 7 Tests · 8 Open questions.

---

## 1. What is generated today

`CBCLowerGlobals.cpp` lays all initialized globals out in one data image (blob `B`). A pointer inside it is one of:

| Kind (`RelocKind`) | keels | Handled by |
|---|---:|---|
| `ImageAbs`: a pointer to other data of the image | 27 727 | a table: 4-byte offsets in blob `R`, applied by `__cbc_apply_image_relocs(image, R, count, base)`; the slot holds the target's offset |
| `FnPtr`: a pointer to a CBC function (vtable slots, handler tables, `std::function` tables) | 157 012, to 59 620 distinct functions | **code**: `ld.fnptr` + `st.raw.mem.64` per slot |
| `NativeData`: a pointer to a native datum | 0 | code, in the same functions |

The code goes into `__cbc_image_init` (called from `__cbc_lib_start`), split into functions `__cbc_image_init.N` of at most `FnPtrCap = 1000` slots because a method's literal table holds 4095 entries (`emitPointerStores`; `07-ir-passes.md` §3.5, `10-linker-and-runtime.md` §4.4).

## 2. Measurements

Raw bytes of the stripped keels library, `--cbc-internalize`, no other size options (29.544 MiB).

| Item | Count | Bytes | MiB |
|---|---:|---:|---:|
| `st.raw.mem.64`, almost all with a 3-byte displacement from the image base | 157 012 | 942 072 | 0.898 |
| `ld.fnptr` with a 5-byte name operand (LLVM reuses one load for neighbouring equal targets) | 70 854 | 495 572 | 0.473 |
| calls between the chunks, returns, moves | | ≈ 2 700 | 0.003 |
| **`__cbc_image_init*` code** | 159 methods | **≈ 1 440 000** | **1.374** |
| blob `R` (the `ImageAbs` offsets) | 27 727 | 110 908 | 0.106 |
| **total** | 184 739 | | **1.480** |
| native library, same job: `.rela.dyn` (`ANDROID_RELA`) + `.rela.plt` | | 486 920 | 0.464 |

The difference, 1.02 MiB, is one of the larger single items of the gap to native (`39-cjmp-engine-size.md` §3).

Besides the bytes, the code is start-up work in the interpreter: every launch rewrites the 159 methods to the interpreter's internal form, resolves about 71 000 `ld.fnptr` by name, and runs 157 000 interpreted stores before the first line of application code. The time has not been measured.

## 3. The same fixups in other relocation formats

All rows encode the same 184 739 fixups of the keels image (slot offsets from `-mllvm -cbc-print-globals=<f>`, which also writes `<f>.relocs`). Every slot is 8-byte aligned, 89.2 % of them directly follow the previous one and 99.9 % are within 63 words of it. ELF rows are measured by linking the fixups with this tree's `ld.lld` for aarch64; the others are computed by encoding them.

| Format | Where the target is | Bytes | MiB | B/fixup | How obtained |
|---|---|---:|---:|---:|---|
| ELF `RELA` | 8-byte addend in the record | 4 433 736 | 4.228 | 24.00 | lld |
| ELF `REL` | in the slot | 2 955 824 | 2.819 | 16.00 | lld `-z rel` |
| Android APS2, `RELA` | delta-coded addend in the table | 415 613 | 0.396 | 2.25 | lld `--pack-dyn-relocs=android` |
| Android APS2, `REL` | in the slot | 113 616 | 0.108 | 0.62 | lld `--pack-dyn-relocs=android -z rel` |
| **ELF `RELR`** | in the slot | 35 312 | 0.034 | 0.19 | lld `--pack-dyn-relocs=relr` |
| CREL, explicit addends | delta-coded addend in the table | 481 683 | 0.459 | 2.61 | encoder written from the proposal |
| CREL, implicit addends | in the slot | 184 972 | 0.176 | 1.00 | same |
| PE/COFF base relocations (`.reloc`) | in the slot | 374 292 | 0.357 | 2.03 | 8-byte header per 4 KiB page + 2 bytes per fixup |
| Mach-O rebase opcodes (`LC_DYLD_INFO`) | in the slot | 42 433 | 0.040 | 0.23 | run-length + skip opcodes |
| **Mach-O chained fixups** (`LC_DYLD_CHAINED_FIXUPS`) | in the slot, with the link to the next fixup | 1 200 | 0.001 | 0.006 | headers + 2 bytes per 4 KiB page |
| *CBC today* | in code | 1 551 000 | 1.480 | 8.4 | measured |

How to read it:

* **What matters first is where the target is stored.** Every format that keeps it in the table pays about 2 bytes per fixup or more for it (APS2 `RELA` 2.25, CREL explicit 2.61). Every format that keeps it in the slot gets it for free.
* **What matters second is how a run of consecutive slots is encoded.** CREL with implicit addends spends exactly one byte per fixup, because it has one record per fixup. RELR spends one bit (a 63-slot bitmap), Mach-O opcodes one opcode per run. That is a factor of 5.
* **PE/COFF** has both properties wrong for this input: one 16-bit entry per fixup.
* **Chained fixups** need no per-fixup table at all: each slot holds its target and the distance to the next slot of the same page. The table is one 16-bit "first fixup" per page.

Sources for the formats: MaskRay, [Relative relocations and RELR](https://maskray.me/blog/relative-relocations-and-relr) and [A compact relocation format for ELF (CREL)](https://maskray.me/blog/a-compact-relocation-format-for-elf). The posts specify RELR and CREL; PE/COFF and the two Mach-O encoders follow the platform formats. CREL was designed for `.o` files with symbols, types and addends; its own post notes that for relative dynamic relocations it is several times larger than RELR, which matches this table.

The native library could also use RELR (Android supports it from API 30, and earlier with the APS2+RELR tags): that would take its 0.464 MiB to under 0.05 MiB. A parity target should keep this in mind: **0.42 MiB of the native size is avoidable in the same way.**

## 4. Can it be better

Yes, slightly, because the loader and the format are ours and there is no need for page-granular lazy binding.

**One linked list through the slots.** Before the fixup, a slot holds

```
bit  0      kind: 0 = pointer into the image, 1 = pointer to a function
bits 1..32  image offset of the target, or export index of the target function
bits 33..63 distance in words to the next slot that needs a fixup, 0 = last
```

The whole table is the offset of the first slot: **8 bytes**. The largest gap in keels is 42 096 bytes, far inside 31 bits. The loader is

```c
for (uint64_t off = first;;) {
  uint64_t *slot = (uint64_t *)(image + off), v = *slot;
  uint64_t t = (uint32_t)(v >> 1);
  *slot = v & 1 ? tramp_begin + stride * t : image + t;
  if (!(v >> 33)) break;
  off += (v >> 33) * 8;
}
```

Compared with chained fixups it drops the per-page table (1.2 KiB) and gives up the ability to fix up one page on demand, which CBC does not do. It also absorbs blob `R`: both kinds are one chain.

The cost of any in-slot format is compressibility: 185 000 slots that are zero today get non-zero contents, so the compressed download shrinks by less than the file does. RELR has the same property for the slots (targets become non-zero) without the link bits.

## 5. What to do with `__cbc_image_init`

In order of effort. Savings are raw bytes on keels.

| # | Change | Engine change | Fixups cost after | Saving |
|---|---|---|---:|---:|
| A | Emit the stores grouped by target function, so one `ld.fnptr` serves all slots of a function (prototype: `-mllvm -cbc-init-group-targets`) | none | | 0.04 MiB (measured, §5.1) |
| B | Fold identical constants first (prototype: `-mllvm -cbc-fold-constants`): duplicate vtables disappear together with their slots | none | 1.19 MiB | 0.29 MiB of code, and 0.21 MiB of data on top |
| C | One byte per fixup: ULEB slot deltas, export index in the slot, native helper in the wrap | none | 0.176 MiB | 1.30 MiB |
| D | Runs (gap, length) instead of deltas | none | 0.038 MiB | 1.44 MiB |
| E | The linked list of §4 | none | ≈ 0 | 1.48 MiB |

C, D and E are the same implementation with a different inner loop. **E is the one to build**: it is the smallest and its loop is the shortest.

A and B are worth having only until E exists. B keeps its data saving afterwards.

### 5.1 Measured prototypes

| keels, `--cbc-internalize` + the five size options of doc 39 §2 (which include B and 3-byte name operands) | Library, MiB |
|---|---:|
| without `-cbc-init-group-targets` | 27.821 |
| with it | 27.778 |

A is worth only 0.043 MiB, less than the 157 012 slots to 59 620 targets suggest, because LLVM already shares one `ld.fnptr` between neighbouring stores of the same function (70 854 loads for 157 012 stores). The stores are the larger part and no reordering removes them. It is not a substitute for a table.

## 6. Implementation

Nothing here needs the engine to change. The pieces:

1. **Runtime address of a function by export index.** The wrap already emits all entry stubs as one contiguous array, in export order, with a power-of-two stride: `__cbc_tramp_begin + stride * index` (`lld/CBC/CBCWrap.cpp`, `buildTableAsm`; `__cbc_universal_c2i` computes the inverse).
2. **The loop of §4 as host code in the wrap**, next to `__cbc_universal_c2i`, where `__cbc_tramp_begin` and the stride are known. The image calls it through the native table of doc 34.
3. **`CBCLowerGlobals.cpp`**: for `FnPtr` with a zero addend, emit no store; hand `(slot, function)` to the writer as module metadata. Non-zero addends and `NativeData` keep the store path.
4. **`CBCFileWriter.cpp`**: after `IsExport` is known, write the export index of the target into each slot, thread the chain through all `FnPtr` and `ImageAbs` slots, and patch the blob in the pool (the blob is added to the pool before the methods, its contents can be patched after). `imagePrologue` calls the helper instead of `__cbc_apply_image_relocs`.
5. **Keep the stubs alive.** `AddressTaken` is computed from uses in the module. Without the stores, a function that appears only in a vtable has no use left and would lose its stub. Mark every table target `cbc-addr-taken` (the attribute exists for this).

Item 5 is where a mistake is silent, so it gets its own test.

## 7. Tests

| Test | Checks |
|---|---|
| a class with virtual functions, called through its vtable from CBC code | the slot holds the right stub |
| the same vtable called from native code | the stub address is callable machine code |
| a function whose address appears **only** in a data initializer | it still has a stub (item 5) |
| a pointer with a non-zero addend and a native datum pointer in the same image | the store path still works |
| an image with no fixups, with one fixup, with a fixup in its last word | ends of the chain |
| `cbc-stdlib-tests/run.sh` and `run-android.sh` | no regressions |
| keels demo on a device; time from process start to first frame before and after | same screen; start-up time measured |

## 8. Open questions

1. How much start-up time the 159 methods take on a device. A trace of `__cbc_lib_start` answers it.
2. Whether the data image can be mapped copy-on-write from the file instead of being copied to `.bss` at load. That is independent of the format, and matters for dirty memory more than for size.

---

## 9. Implemented (option E, 2026-12-17)

**What was built.** It follows section 4 and 6, with two differences in where the loop lives and how the stride is found.

| Piece | Where | What it does |
|---|---|---|
| Collect | `CBCLowerGlobals.cpp` | A pointer in an 8-byte aligned slot joins the chain: an image pointer whose target offset fits 32 signed bits, or a function pointer to a defined function when the module has a wrap (`cbc-wrap`). The code stores nothing for it. The function gets `cbc-addr-taken` (item 5 of section 6), so it keeps its stub. The slots go to the writer as module metadata `cbc.image.chain` (8 bytes per slot, and the names of the target functions). `-mllvm -cbc-image-chain=false` turns it off |
| Thread | `CBCFileWriter.cpp` | Rewrites each slot in the blob as `kind \| target << 1 \| wordsToNext << 33`. A function's target is its **export index**: the position among the methods that get a stub, with `__cbc_lib_start` first, which is how the host lays out the stub table (`fuh->nativePtr = tramp_begin + stride * i`, `entrypoint.cpp`). The offset of the first slot goes into the prologue of `__cbc_image_init` |
| Apply | `crt-cbc.c`, `__cbc_apply_chain(image, first, tramp, ref, refIdx)` | The loop of section 4 as CBC code, 92 bytes. The prologue passes `tramp` = `ld.fnptr @__cbc_lib_start` (the stub of export 0) and `ref` = the stub of one function with export index `refIdx`; the stride of the stub table is `(ref - tramp) / refIdx`. The loader therefore needs no knowledge of the host's stub layout (8 or 16 bytes, BTI) and the engine needs no change |

The difference to section 6: the loop is **CBC code in the runtime, not host code in the wrap**. That avoids a new native symbol in every product's native table, and an interpreted loop of 185 000 short iterations still replaces 157 000 stores, 71 000 name resolutions and 159 methods to rewrite.

**What stays on the old paths.** A slot that is not 8-byte aligned (packed structs), a function pointer to a function that is only declared (a native address, resolved by name), an image pointer with an offset outside 32 signed bits, and every function pointer when there is no wrap. Blob `R` and the stores in `__cbc_image_init` remain for them; the pass produces nothing when none are left (keels keeps one 1 400-byte `__cbc_image_init`).

**Measured** (CJMP keels, internalization and all size defaults of doc 39 §2, raw bytes):

| | Library | Methods |
|---|---:|---:|
| before | 27.812 MiB (29 162 912 B) | 99 791 |
| with the chain | **26.616 MiB** (27 909 248 B) | 99 659 |

That is 1.196 MiB less, which matches the 1.19 MiB that section 5 gives for the fixups after constants are folded (the 1.48 MiB of section 2 was measured before). The 159 methods `__cbc_image_init.N` are gone, and `__cbc_apply_chain` is new.

Start-up on the phone (`am start -W`, `TotalTime`, alternating the two libraries): 754 and 749 ms before, **669 and 653 ms with the chain**, about 90 to 100 ms (12 %) less. Two runs each; that is an indication, not a benchmark. The demo screen is identical to the original before and after the tap (0 differing pixels), "Hello Keels" is logged, no crash.

**Tests.** `llvm/test/CodeGen/CBC/image-chain.ll` (what joins the chain, what falls back, `cbc-addr-taken`, the option); `cbc-stdlib-tests/c/image-fixups.c` (a table of functions that only the table names, data pointers with and without an offset, a list through data and function pointers, packed slots, a native function pointer, a comparator called by `qsort`; it runs on `run.sh` with the chain on, at -O0 to -O3, and was run with it off); the rest of `run.sh` (6 602 passed), `native/run.sh`, `flags.sh`.

**Not done.** `run-android.sh` (arm64 stub stride is the one thing the x86_64 suite cannot test; the phone demo covers it for keels); an image with a fixup in its last word (the loop ends on a zero distance, which the suite exercises for the last slot of every image, but there is no test that forces it to be the last word of the image).

