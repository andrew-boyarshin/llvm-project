# 43 — The trampoline table: why it is 1 MiB, why visibility does not shrink it, and what does

Status 2026-12-04: **T1 implemented** (T2 and the lazy handles are not). Measured on the keels image: `.cbc.tramp` 1 060 400 → 530 200 bytes (66 275 stubs of 8 bytes); the whole image 33.18 MiB with docs 40 and 45. It follows from the review of `39-cjmp-engine-size.md` (section 7). Doc 39 measured the section correctly (`.cbc.tramp`, 1.01 MiB, 16-byte stubs) but attributed it to default visibility and expected hidden visibility to cut it to 0.04 MiB. The stubs are not there because of visibility: 64 312 of the 66 275 are stubs of **address-taken** functions, which the doc's own final row says must keep a stub and then does not count. This document gives the evidence, the options that do reduce the section, and the runtime cost next to it. Paths are relative to `llvm-project-upstream`; `cbc-engine/` marks the engine repository.

Contents: 1 What a stub is for · 2 Evidence · 3 What visibility does and does not do · 4 Options · 5 The runtime cost · 6 Tests · 7 Size · 8 Open questions.

---

## 1. What a stub is for

A CBC function that native code may call needs an address that is real machine code. The wrap (`lld/CBC/CBCWrap.cpp`, `buildTableAsm`) emits one 16-byte stub per **export** into `.cbc.tramp`; on AArch64:

```
bti c                    ; landing pad
adr x9, .                ; the stub's own address
b   __cbc_universal_c2i  ; turns it into an index, loads __cbc_exported_handles[i], jumps to the interpreter entry
nop                      ; pad to 16
```

The writer calls a method an export when it is `__cbc_lib_start`, or has default visibility, or has its address taken, or is marked `cbc-export` (`CBCFileWriter.cpp`: `IsExport = … || M.DefaultVis || M.AddressTaken || M.ForceExport`; the flags come from `CBCAsmPrinter.cpp`: `Fn.hasAddressTaken() || Fn.hasFnAttribute("cbc-addr-taken")`). The wrap marks a stub `.hidden` unless the method has default visibility (`Hidden = isAlwaysHiddenExport(name) || !Ex.defaultVis`), and its comment says why: "An address-taken function needs a stub, but not an exported name: its address is a table entry".

A function pointer to a CBC function is the address of its stub. Native callers (bionic's `qsort`, `pthread_create`, `atexit`, the 331 native fallback functions) call it directly; CBC callers see a stub address through `call.c.indirect`, which range-checks it against the table and enters the interpreter directly (`RTSupport::Trampolines::Resolve`).

## 2. Evidence

Re-measured on the installed image of doc 39.

| Quantity | Value | How |
|---|---:|---|
| `.cbc.tramp` | 1 060 400 bytes = 66 275 stubs | `llvm-readelf -S`; ÷ 16 |
| method definitions with the EXPORTED flag | 66 275 | `size_review.py image` (decodes every definition) |
| defined functions in `.dynsym` | 2 315 | `llvm-readelf --dyn-syms` |
| stub symbols that are `LOCAL HIDDEN` in the unstripped link output | 64 312 | `llvm-readelf -s` on `/tmp/kw/cbc/libkeels_cbc.so` |
| defined functions of a 60-object random sample with a non-call use inside their own module | 28 % of external, 37 % of `linkonce_odr`/`weak_odr`, 28 % of internal | `llvm-dis` and a text scan; a lower bound, since uses in other modules are not seen |
| definitions removed by `--gc-sections` | 96 132 | re-link into a scratch directory with `-Wl,--print-gc-sections=<file>` |

The hidden stubs were hidden by the CBC stage, not by the final native link: `Hidden` in the wrap is `!defaultVis`, and `defaultVis` is the IR visibility of the function after the version script has been applied (next section). A stub that the native link had made local would still be `STV_DEFAULT` in `.symtab`; these are `STV_HIDDEN`.

So: about 2 000 stubs are for functions that are exported by name, and **about 64 000 are for functions whose address is taken** (vtable entries, callbacks, `std::function` targets, tables of handlers).

## 3. What visibility does and does not do

Doc 39 §4 says that `compile.py` forcing `-fvisibility=default` makes every external definition a GC root and a name in the pool, so that hidden visibility "is the change that lets `--gc-sections` … remove the 6.46 MiB … and it is what shrinks `.cbc.tramp`". Three facts in the link code contradict that:

1. `lld/CBC/CBCLink.cpp` applies the **version script before the garbage collection**: every definition that `isLocalByVersionScript` makes local gets `HiddenVisibility` in the composite module ("a definition the script makes local is hidden, so the wrap neither exports it nor lets a system library bind to it"; the keels script ends with `local: *;`). Compile-time visibility is irrelevant for everything the script does not list.
2. `lld/CBC/CBCGC.cpp` takes as roots only definitions that are still non-local and default-visibility **after** that step, plus runtime names and `-u` roots. In the installed image that is the 2 315 dynamic symbols. The re-link removed 96 132 definitions; the GC is doing its job.
3. Address-taken functions are exported **independently of visibility** (§1). A hidden function whose address is stored in a vtable has a stub.

The forced `-fvisibility=default` has one legitimate job: a symbol that the version script **lists** but that a component compiled with `-fvisibility=hidden` would hide (the 2 334 commands that carry the flag) must stay visible, or the script cannot export it. For every symbol the script does not list, the compile-time visibility is overwritten by step 1 and the flag has no effect on the image. Removing it would not shrink anything and could hide an exported symbol. (Doc 39's §4 table counted flag *occurrences*, not commands: 3 207 commands carry `-fvisibility-inlines-hidden`, 2 334 carry `-fvisibility=hidden`, 1 938 carry neither; see doc 39 section 7.)

## 4. Options

### T1 — an 8-byte stub when the product is not BTI-guarded (recommended)

`bti c` is only needed when the product is BTI-guarded. It is not: the link warns for each native input (`CBC: native input … lacks BTI; the product will not be BTI-guarded`), and neither `libkeels_android.so` (CBC) nor the SDK original has a `.note.gnu.property`. Without `bti c` the stub is `adr x9, .` + `b __cbc_universal_c2i`: 8 bytes.

* `lld/CBC/CBCWrap.cpp` `buildTableAsm`: for AArch64 and a product that is not BTI-guarded (the information `CBCNative.cpp` already computes for the warning) emit `.p2align 3`, two instructions, `.size 8`, and `lsr x9, x9, #3` in the universal stub. For a guarded product, or x86-64, keep 16.
* The engine needs no change: the stride is a field of the host descriptor (`cbc-engine/src/interpreter/trampolines.h`: `uint32_t stride; /* bytes per entry, a power of two */`, used by `EntryAddress`). The wrap writes it.
* **Saves 0.50 MiB raw** (66 275 × 8). Compressed the section is 0.10 MiB (the stubs are identical except for the branch offset), so nothing is gained for the download.
* A BTI-guarded product keeps `bti c`: a `blr` to an unmarked stub on guarded pages faults. Then 16 bytes is the smallest power of two that holds three instructions.

### T2 — no stub for an address-taken function that native code cannot call (research)

Most of the 64 000 stubs are for vtable entries and handler tables. If the function pointer never reaches native code, a stub is unnecessary; the pointer could be a token (an address in a reserved, unmapped `NOBITS` range that `call.c.indirect` recognizes in the way it recognizes the stub range today). That removes both the file bytes and the engine's handle for the function (§5).

It is sound only if native code cannot obtain the pointer. A call that passes a function pointer to a declaration (`qsort`, `pthread_create`, `signal`), a store into memory that is passed to native code, or a pointer escaping through an exported function would have to be found conservatively on the whole composite module after `O2`. A wrong answer is a crash, not a build error. **Not recommended before a prototype shows what fraction of the 64 000 could be proven non-escaping**: vtables of objects passed as `void*` to native code make the common case hard.

### T3 — a 4-byte stub

`bl __cbc_universal_c2i` alone is 4 bytes, but `bl` overwrites the link register, which the stub must preserve for the interpreter. A two-instruction `mov x9, x30` + `bl` is again 8 bytes. No gain over T1.

### T4 — leave it

The section is 1.01 MiB of 49.94, 0.10 MiB compressed. If T1 is not wanted, nothing else in this document depends on it.

## 5. The runtime cost next to it

`BindBuffer` (`cbc-engine/src/runtimesupport/impl/entrypoint.cpp`) walks all 66 275 exports at load: for each it acquires a function handle (`FunctionHandleManager::AcquireTagged`), sets `nativePtr` and stores the handle in `__cbc_exported_handles[i]` (8 bytes each, 0.51 MiB of `.bss`, all written at start-up). So each stub costs a handle object and a memory write at every start of the application, whether or not the function is ever called through its pointer.

A lazy handle (create it when `__cbc_universal_c2i` first reaches slot *i*, or when `Resolve` first sees the address) would remove the start-up work and most of the resident memory. It does not change the file. It needs the universal stub to handle a null slot (call into the engine to fill it) and the engine's `Resolve` to do the same; this is a separate engine task and a likely win for start-up time. The start-up time of the CBC keels build has not been measured in the docs; take it before and after.

## 6. Tests

| Test | Checks |
|---|---|
| link `-shared` with one exported function, one address-taken function passed to `qsort`, one address-taken function used only through a vtable | the first two work from native code; all three work from CBC code; `llvm-readelf -S` shows `.cbc.tramp` of 3 × stride |
| the same library, BTI-guarded (`-z force-bti` and all inputs marked) | stride 16, the library loads and runs on a BTI-enforcing device or `qemu-aarch64` with BTI |
| not guarded | stride 8, no `bti c`, `readelf -n` has no property note |
| `HostDescriptor.stride` is read by the engine | an image built with stride 8 binds; a descriptor with a stride that is not a power of two is rejected |
| keels run on the device | same screen as with the native engine; `.cbc.tramp` 0.51 MiB |
| `size_review.py image` | the number of stubs is unchanged (66 275), the section halves |

## 7. Size

| Step | Raw MiB | Deflate-6 MiB |
|---|---:|---:|
| `.cbc.tramp` today | 1.01 | 0.10 |
| T1 | 0.51 | about 0.10 |
| doc 39's "0.04" | not reachable: needs T2, and only for the functions it can prove local | |

## 8. Open questions

1. Which address-taken functions are address-taken only through a vtable or a table of a type that no native function can see? A prototype of the escape analysis of T2 on the composite module, counting what it can prove, decides whether T2 is worth more than T1. The `cbc-addr-taken` attribute (`CBCAsmPrinter.cpp`) is the existing way to force a stub; T2 would need its opposite.
2. Is a product ever BTI-guarded? `-z force-bti` is what the warning tells the user to pass; whether any shipped configuration does is a product decision.

## 9. Implementation of T1

* `lld/CBC/CBCNative.cpp`, `analyzeNativeInputs`: records `unmarkedBTI` when an extracted native input lacks BTI (the case the existing warning reports).
* `lld/CBC/CBCLink.cpp`: `stubsNeedBti = !unmarkedBTI || request.forceBti` (`-z force-bti` comes from `ctx.arg.zForceBti`). With no native input at all the answer stays "needs BTI": the wrap's own marking would make the product guarded, so 16 bytes are kept.
* `lld/CBC/CBCWrap.cpp`: `buildTableAsm(…, StrideLog2)`: stride 8 on AArch64 without `bti c`, 16 otherwise. The stub is `adr x9, .` + `b __cbc_universal_c2i`, the universal stub shifts by 3 instead of 4, and the host descriptor's `stride` field says 8. The engine needed no change (`trampolines.cpp` accepts any power of two).
* The rule is sound in one direction only: an unmarked input makes the product unguarded, whatever else is linked; so 8-byte stubs are used exactly when the link cannot produce a guarded product. A product whose inputs are all marked, or one linked with `-z force-bti`, keeps `bti c`.
* Test: `lld/test/ELF/cbc-tramp-stride.s` (AArch64 only): an unmarked input gives 8-byte stubs, a shift of 3 and no `bti`; `-z force-bti` gives 16-byte stubs with `bti c` and a shift of 4.
* Not done: a run on a BTI-enforcing or ordinary device with 8-byte stubs (the keels image was linked, not run), the lazy handles of §5, T2.

