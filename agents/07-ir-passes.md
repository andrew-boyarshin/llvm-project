# 07 — Target-Specific IR Passes

This document specifies the IR passes of the CBC target (`llvm/lib/Target/CBC/`) in the order in which they run: what each one guarantees to the instruction selector, and in particular the two that shape the program as a whole, `CBCLowerGlobals` (the data image, §3) and `CBCSynthesizeEntry` (the entry methods, §4), together with the load-time fix-up of the pointers inside the data image (§5, `__cbc_image_init`) and the analysis of the alternatives that were not built (§6). It does not describe instruction selection (`06-backend.md`), exception lowering in detail (`08-exceptions-and-sjlj.md`), the link-time steps that run before code generation (`24-lld-integration.md`), or the runtime functions that the passes call (`10-linker-and-runtime.md`).

Related: `06-backend.md` (instruction selection, `LEA_IMAGE`, `LD_FNPTR`), `08-exceptions-and-sjlj.md` (`CBCLowerEH`, `CBCLowerSjLj`), `10-linker-and-runtime.md` (crt, startup, static initialization), `24-lld-integration.md` (the link and the whole-program module), `25-cbc-native-libraries.md` (wrap, stub table), `30-native-inputs-and-asm.md` (native symbol table), `31-native-functions.md` (classifier, native functions), `39-cjmp-engine-size.md` (size).

## 1. Pipeline

### 1.1 Where the passes run

The passes are ordinary legacy-pass-manager `ModulePass`es registered in `LLVMInitializeCBCTarget` and added by `CBCPassConfig::addIRPasses` (`llvm/lib/Target/CBC/CBCTargetMachine.cpp`); there is no pass-registry `.def` file and no new-pass-manager form, except for the Level 2 classifier (§2.2). They are **code-generation** passes: they run when a module is emitted, after the optimization pipeline. In a product link the module is the whole program (the lld link merges all bitcode, runs LTO, then code generation, with the module flags `cbc-whole-program` and `cbc-wrap`, `24-lld-integration.md`). `llc -march=cbc` runs the same passes on a single module, which is then treated as the whole program; that is all that `llvm/test/CodeGen/CBC` needs (a test that wants the wrap behaviour sets the `cbc-wrap` module flag itself, `llvm/test/CodeGen/CBC/image-chain.ll`).

The generic pass `LowerEmuTLS` runs first (it is added by `TargetPassConfig::addISelPasses` before `addIRPasses`) because the target uses emulated TLS (§2.6).

### 1.2 Order

| # | Pass | Source | Section |
|---|---|---|---|
| 0 | `CBCNativeClassifyPass` (new PM, pipeline-start extension point, so it runs before the inliner in clang's prelink pipeline and in lld's LTO pipeline, not in codegen) | `CBCUnsupported.cpp` | §2.2 |
| 1 | `LowerEmuTLS` (generic) | | §2.6 |
| 2 | `CBCNameAnonFunctions` | `CBCTargetMachine.cpp` | §2.1 |
| 3 | `CBCRejectUnsupportedIR` | `CBCRejectUnsupportedIR.cpp` | §2.2 |
| 4 | `ExpandVariadics` (mode `Lowering`, CBC ABI) | `llvm/lib/Transforms/IPO/ExpandVariadics.cpp` | §2.3 |
| 5 | `IndirectBrExpand` (generic) | | §2.4 |
| 6 | `CBCLowerEH` | `CBCLowerEH.cpp` | §2.5, `08 §5` |
| 7 | `CBCStripThreadLocalAddress` | `CBCTargetMachine.cpp` | §2.6 |
| 8 | `CBCNativeTable` | `CBCNativeTable.cpp` | §2.7 |
| 9 | `CBCLowerGlobals` | `CBCLowerGlobals.cpp` | §3 |
| 10 | `AtomicExpand` (generic, CBC hooks) | `CBCISelLowering.cpp` | §2.8 |
| 11 | `CBCSynthesizeEntry` | `CBCSynthesizeEntry.cpp` | §4 |
| 12 | `CBCLowerSjLj` | `CBCLowerSjLj.cpp` | §2.5, `08 §8` |
| 13 | the generic IR passes of `TargetPassConfig::addIRPasses` (including `CodeGenPrepare`) | | |
| 14 | instruction selection `CBCDAGToDAGISel` | | `06-backend.md` |
| 15 | `CBCRemoveIdentityMoves` (machine pass, pre-emit) | `CBCTargetMachine.cpp` | §2.9 |

There is deliberately **no frame-memory IR pass**. A static `alloca` that survives the optimizer becomes a `Default`-stack-id frame object and the backend addresses it with `lea.frame` (`06-backend.md` §7); a dynamic `alloca` is the `alloca` instruction. The engine allocates the block and owns the shadow stack (`04-architecture.md` §5).

### 1.3 Ordering constraints

* `CBCRejectUnsupportedIR` runs before `CBCLowerGlobals` so that unrepresentable constructs get a clean diagnostic instead of a layout error.
* `CBCLowerEH` and `CBCStripThreadLocalAddress` run before `CBCLowerGlobals`: they create globals (clause tables, references to `__emutls_v.*`) that the image must contain.
* `CBCNativeTable` runs after the optimizer has decided which native declarations are still used and before `CBCLowerGlobals`, which gives native data the same slot numbering (§3.6).
* `CBCLowerGlobals` rewrites `fence` into an atomic read-modify-write (§3.1), so it runs before `AtomicExpand`.
* `CBCSynthesizeEntry` runs after `CBCLowerGlobals` because it needs `__cbc_image_init` (§5.1) and reads `llvm.global_ctors` after `CBCLowerGlobals` has cleared its associated-data fields (§3.1).
* The invariant at the end of the IR passes: the only `GlobalValue` operands that reach instruction selection are direct callees and the addresses of functions (CBC or native, selected to `LD_FNPTR`); no global variable remains (§3.5).

### 1.4 Responsibilities that are not IR passes

Several steps that earlier plans placed in IR passes do not exist as passes. Where they live now:

| Concern | Where |
|---|---|
| deciding which declarations are native, validating native symbols | the lld link (`24-lld-integration.md`, `30-native-inputs-and-asm.md` §4); the product's native symbols are marked `"cbc-native-slot"` and numbered by `CBCNativeTable` (§2.7) |
| `byval`, two-register returns, native calls | the calling convention (`01-cbc-platform-facts.md`, C2 call contract) |
| indirect calls | `CALL_INDIRECT` on the function descriptor, selected directly from `call ptr %fp(...)` (`06-backend.md` §6.3); no dispatcher, no range check |
| the address of a CBC function | `ptr @f`, selected to `LD_FNPTR` in code and an image pointer slot in data (§5); nothing to prepare |
| libc calls with callbacks, `long double` renames, `div` expansion | not compile-time rules: calls to native functions are plain native calls, function pointers handed to native code go through stubs (`10 §3.4`, `25-cbc-native-libraries.md`) |
| loop safepoints | none: the engine needs no safepoint instruction (`01-cbc-platform-facts.md`; the absence of a safepoint map is a property of the engine) |

## 2. The small passes

### 2.1 `CBCNameAnonFunctions`

A CBC call and `ld.fnptr` name their target, so every function needs a name. Optimizations create unnamed private functions (MergeFunctions moves the body of an interposable function into one). Every unnamed function is named `__unnamed_fn` and the symbol table makes it unique. Test: `llvm/test/CodeGen/CBC/unnamed-functions.ll`.

### 2.2 `CBCRejectUnsupportedIR` and the classifier

The classifier and the rejection use one predicate, `cbcFunctionNeedsNative` (`llvm/lib/Target/CBC/CBCUnsupported.cpp`), the single source of truth for "can this function be bytecode?". Its catalogue (inline asm, target intrinsics, `x86_fp80`/`fp128`/`ppc_fp128`/`half`/`bfloat` values, vectors and fp80/fp128/half in a function's own or callee's signature) is specified in `31-native-functions.md` §5.1; the classifier `CBCNativeClassifyPass`, which gives such functions `"cbc-mode"="native"` before any inliner runs, in `31-native-functions.md` §5.3 (`31 §4`).

`CBCRejectUnsupportedIR` is the gate for what is left over: a function that is still bytecode and still contains something the predicate flags (an `always_inline` function ignores the signature checks, as it never survives as a call target) is a fatal error `CBC: unsupported IR in '<function>': <reason>`. Module-level inline assembly and `ifunc`s are fatal errors as well. Globals of `long double`/`fp80`/`fp128` type are plain bytes in the data image (§3.4) and are not rejected; only code that computes with them is, and that code is native.

### 2.3 `ExpandVariadics` (CBC configuration)

The pass runs in mode `Lowering` with the CBC `VariadicABIInfo` (`llvm/lib/Transforms/IPO/ExpandVariadics.cpp`, the table of hooks is in `05 §5`). CBC-specific behaviour:

* Only **defined** variadic functions are expanded: each becomes a `<name>.valist` function taking the `va_list`, and the original name stays as a thin forwarding wrapper with the host variadic convention. Direct calls to a defined variadic function are rewritten to pass a buffer that the call site builds. `ignoreFunction` is true for declarations and for indirect calls: **direct calls to native variadic functions** keep the host convention (the engine sets `al` before every native call, `13 §4.4`), and an **indirect** call keeps it too (it reaches the wrapper), so a pointer to `sprintf` passes a `double` in a float register.
* The buffer is a static `alloca` of `i8` with alignment **16**: the CBC stack pointer is only 16-byte aligned, and claiming more makes SelectionDAG assume `base+16` is `base|16`.
* After the pass a CBC function's `va_list` is the host-native structure, so passing it to native `vfprintf` works, and so does `va_copy` (a plain struct copy; on x86-64 the `va_list` is an array type passed by pointer, which clang's lowering already handles).

### 2.4 `IndirectBrExpand` and `blockaddress`

The generic pass replaces each `indirectbr` by a `switch` over small integer block ids and rewrites the `blockaddress` constants that name those blocks to the ids (as `inttoptr`). Computed `goto` in GNU C therefore works. A `blockaddress` that survives (for example in a global initializer of a function without `indirectbr`) gets a per-block cookie from `CBCLowerGlobals` (§3.1); in an initializer it is the integer.

### 2.5 `CBCLowerEH` and `CBCLowerSjLj`

Specified in `08-exceptions-and-sjlj.md`. `CBCLowerEH` runs before the globals pass because it creates the clause tables and records the real typeinfo of each landing pad in `cbc.lpad.clauses`; `CBCLowerGlobals` then replaces the landing-pad clauses that mention placed globals with null (a landing pad must stay the first non-PHI instruction and its clauses must stay constants). `CBCLowerSjLj` runs after the entry exists.

### 2.6 Emulated TLS

`TM->useEmulatedTLS()` is true for every `-fcbc` product: the Linux tool chain passes `-femulated-tls` to cc1 (`clang/lib/Driver/ToolChains/Linux.cpp`) and the link sets `Options.EmulatedTLS` (`lld/CBC/CBCLink.cpp`). The generic `LowerEmuTLS` creates a `__emutls_v.<name>` control object for each `thread_local` variable and a `llvm.threadlocal.address` use. `CBCStripThreadLocalAddress` (a small pass inside `CBCTargetMachine.cpp`) then turns every access of the variable into a call `__emutls_get_address(&__emutls_v.<name>)` (a function of compiler-rt that is part of the CBC image) and erases the variable. Without it `CBCLowerGlobals` would turn the variable into one shared slot of the image. Tests: `cbc-stdlib-tests/cxx/thread_local.cpp`.

### 2.7 `CBCNativeTable`

The link marks every declaration that it resolved against a native part of the product with `"cbc-native-slot"`. After the optimizer has decided which of them are still used, `CBCNativeTable` sorts them by name (so the numbering depends only on the set of names), records the list in the named metadata `!cbc.natives` and sets `"cbc-native-idx"="i"` on each; a function or variable carrying it is reached with `ld.native #i` instead of by name. The full mechanism (marking, numbering, the instruction, the image header, the host table) is `30-native-inputs-and-asm.md` §6 (`30 §5`); `CBCLowerGlobals` handles the data half (§3.6).

### 2.8 Atomics

`CBCTargetLowering` (`llvm/lib/Target/CBC/CBCISelLowering.cpp`) configures the generic `AtomicExpand`:

* `shouldExpandAtomicRMWInIR`: `None` for `xchg`, `add`, `sub`, `and`, `or`, `xor` on 8 to 64 bits (they are single engine instructions); `CmpXChg` (a loop over `cmpxchg`) for every other operation (`nand`, `min`, `max`, `umin`, `umax`, floating-point, wrap/saturating variants); above 64 bits `None`, and `AtomicExpand` emits the size-specific library call.
* `cmpxchg` is legal in the selector (`ATOMIC_CMP_SWAP_WITH_SUCCESS` for `i8`..`i64`): the engine's CAS returns only a boolean, so the generic expansion (which assumes a CAS that returns the old value) is turned off by marking the node legal (`06-backend.md`). There is no IR expansion for it.
* `getMaxAtomicSizeInBitsSupported` is 64; fences are not inserted around atomics (`shouldInsertFencesForAtomic` false), because every atomic instruction of the engine is sequentially consistent. Volatile atomics and `syncscope("singlethread")` use the same instructions. An IR `fence` has no opcode and is rewritten by `CBCLowerGlobals` to an `atomicrmw add 0` seq_cst on a dummy image word `__cbc_fence_word`.

### 2.9 `CBCRemoveIdentityMoves`

Instruction selection turns extensions, truncations and freezes into real `MOV64rr`/`FMOV64rr` nodes; the register coalescer then often gives both operands one register. LLVM deletes only `COPY` identities, so this pre-emit machine pass deletes the remaining `MOV64rr`/`FMOV64rr` whose operands are the same register (two bytes of bytecode each). A move between different registers stays. Test: `llvm/test/CodeGen/CBC/identity-moves.ll`.

## 3. `CBCLowerGlobals`

`CBCLowerGlobals` turns every global variable definition into a byte range of **one data image** and rewrites all uses into image-base-relative addresses, so that the instruction selector never sees a global variable. It also performs several module clean-ups that must precede the layout. The result is described to the AsmPrinter in named metadata (§3.7); the load-time initialization of the image is §5.

The pass always works in whole-program mode: its module is the whole program (`llc` treats a single module so). A module-local mode for separate code generation is a postponed design: see `10 §Appendix A` (phase 2; the image classification by COMDAT group, `IMAGEOF` references and linker-synthesized `__cbc_image_init`).

### 3.1 Clean-ups before the layout

In this order:

1. **Empty inline assembly** (a compiler barrier, or a tied-register copy in GCC torture tests) is deleted; an empty asm that produces a value is replaced by the input tied to its output. A non-empty string is the fatal error `CBC does not support non-empty inline assembly` (already excluded by the predicate of §2.2, which lets only empty asm pass).
2. **Aliases** are flattened: every use of an alias is replaced by its aliasee expression and the alias is erased (GEP/bitcast aliasees are preserved).
3. **`blockaddress`** constants that survived `IndirectBrExpand` are replaced by `inttoptr` of a block cookie (small integer, assigned per block from 1).
4. **External variables** (declarations that are used, not `llvm.*`) become *native data* (§3.6).
5. **`fence`** is rewritten to `atomicrmw add 0` seq_cst on the dummy image word `__cbc_fence_word` (the engine has no fence opcode; §2.8).
6. **`llvm.used` / `llvm.compiler.used`**: the entries that name global variables are removed. The data image keeps every placed global anyway; the link's dead-code elimination (`24-lld-integration.md`) has already used the lists as roots.
7. **`llvm.global_ctors` / `llvm.global_dtors`**: the third field of each entry (associated data, used for linkonce static data members) is nulled, because it would be a user of a global outside any function. The link has already decided what stays (`lld/CBC/CBCGC.cpp` drops the entries whose variable it removed). The lists themselves are consumed by `CBCSynthesizeEntry` (§4.3).
8. **Constant folding** (`-mllvm -cbc-fold-constants`, default on): a global constant with `unnamed_addr`, an initializer identical to another's, local or hidden linkage (no other image can name it) and no section or thread-local mode keeps one copy, with the larger alignment of the group. Because a folded vtable makes the tables that point at it identical, the fold repeats until nothing changes. Test: `llvm/test/CodeGen/CBC/fold-constants.ll`. Size effect: `39-cjmp-engine-size.md` §2, §5.

### 3.2 Layout

1. The placed globals are all definitions with an initializer except `llvm.*`.
2. Sorted into **initialized** (non-zero initializer) first, then **zero** (zero or `undef`/`poison` initializer); within each group by decreasing alignment, then by decreasing size (stable).
3. Offsets are assigned in that order, each aligned to `max(ABI alignment, explicit alignment)`. The image size is the end rounded up to 8 (at least 8). The **blob** `B` is the initialized prefix rounded up to 8; the rest of the image is zero-filled by the engine.
4. `-mllvm -cbc-print-globals=<f>` writes `<f>` (offset, size, alignment, initialized, constant, linkage, name per global) and `<f>.relocs` (kind, slot, target, addend per pointer in `B`).

The image base is 16-byte aligned (`04 §5`; `01 §8`). Globals with an alignment above 16 are laid out at that alignment *within* the image but are not guaranteed to be aligned in memory; the "base-pointer mode" of `04 §6.1` has no implementation in the pass (open item, §7).

### 3.3 Initializer serialization

Each initializer is walked with `DataLayout` (`ConstantDataSequential`, `ConstantArray/Struct/Vector`, `ConstantInt`, `ConstantFP`, `undef`/`poison` and null as zero bytes) into `B`. Pointer-valued constants are decomposed through `bitcast`, `addrspacecast`, `inttoptr` and constant GEPs into a base and an addend:

| Pointer value | Bytes written to `B` | Fix-up |
|---|---|---|
| integer constant or null (+ addend) | the value | none |
| `@g + c`, `@g` a global in the image (an alias is looked through) | `off(g) + c` | `ImageAbs` |
| CBC function `@f`, no addend | 0 | `FnPtr` (target `@f`) |
| function with an addend | — | fatal error: `CBC global initializer is not supported` |
| native data `@n + c` (a declaration) | — | `NativeData` (target `@n`, addend `c`) |
| anything else (for example a `ptrtoint` difference) | — | fatal error |

A native *function* in an initializer is a `FnPtr` to a declaration. How each kind is applied at load time, and which ones take which path, is §5.

### 3.4 Data that is plain bytes

`long double`, `fp80` and `fp128` constants are written as their bytes. `undef` and `poison` fields (including pointer fields) occupy their bytes and need no fix-up (`llvm/test/CodeGen/CBC/poison-initializer.ll`).

### 3.5 Use rewriting

* `convertUsersOfConstantsToInstructions` turns every constant expression that uses a placed global into instructions. (A landing-pad clause that mentions a placed global is first replaced by null: the pad's real clauses are in `cbc.lpad.clauses`, §2.5.)
* In each function that uses a placed global, `%image = call i64 @__cbc_image_base()` followed by `inttoptr` is inserted at the top of the entry block; each use of `@g` becomes `getelementptr i8, ptr %image.p, i64 off(g)`. The selector turns the call into `LEA_IMAGE` (`06-backend.md` §4.4) and rematerializes it, so the base costs no register pressure. A PHI operand is materialized at the end of its incoming block.
* A use of a placed global outside any function (not removable) is the fatal error `CBC global '<g>' is used outside a function`.
* The placed globals are erased.

### 3.6 Native data

An external variable is reached through a generated helper that returns its address; every use becomes a call of the helper. Variables carrying `"cbc-native-idx"` (the product's own native part, §2.7) get `__cbc_native_addr_<name>`, which returns the address of the nameless declaration `__cbc_native_slot.<name>` that ISel loads with `ld.native #i`; no name appears in the image. Any other external variable (a symbol of the host's libraries) gets the internal helper `__cbc_dlsym_<name>`: it calls `dlsym(NULL, "name")` once and caches the result in the internal global `__cbc_dlcache_<name>` (a pointer-sized cache, whatever the variable's type). The replacement also runs in a module that defines no variable. An initializer that holds such an address (`NativeData`) is stored by the code of `__cbc_image_init` (§5.4).

### 3.7 Output

The pass records its result in named metadata read by the AsmPrinter and the file writer (`CBCAsmPrinter.cpp`, `CBCFileWriter.cpp`):

| Metadata | Content |
|---|---|
| `!cbc.image` | `{i32 image size, blob B (as a string), blob R}`; `R` = 4-byte little-endian slot offsets of the `ImageAbs` pointers that are not chained (§5.3) |
| `!cbc.image.chain` | present when the chain is used: the slot list of the pointers that the file writer threads (8 bytes per slot: `slot \| kind`, payload) and the NUL-separated names of the target functions (§5.3) |
| `!cbc.natives` | written by `CBCNativeTable` (§2.7) |

The generated function `__cbc_image_init` (§5.1) exists when `B` or any fix-up exists; the AsmPrinter marks it as needing the image prologue.

Tests: `llvm/test/CodeGen/CBC/fold-constants.ll`, `poison-initializer.ll`, `image-chain.ll`; end to end `cbc-stdlib-tests/c/image-fixups.c`.

## 4. `CBCSynthesizeEntry`

The pass creates the entry methods of the program and consumes the constructor lists. It runs after `CBCLowerGlobals`, so that `__cbc_image_init` (§5.1) already exists. The runtime functions it calls are the crt's (`10 §4` startup; `10 §5.3` the exit-handler registry).

### 4.1 When it acts

The pass does nothing unless the module is a whole program (module flag `cbc-whole-program`) or the crt is present (a defined `__cbc_check_host`), and does nothing when `__cbc_entry` or `__cbc_lib_start` already exists. Without `main` and without the `cbc-wrap` flag it adds nothing: a program without `main` has no `__cbc_entry` (the file header's `mainTypeName` is −1, `03-cbc-file-format.md`).

### 4.2 The methods

| Case | Emitted |
|---|---|
| **wrap** (module flag `cbc-wrap`, set by every product link) | `__cbc_lib_start` always, and `__cbc_entry` when there is a `main` |
| **no wrap** (only `llc` tests) | one `__cbc_entry` that does everything, and only when there is a `main` |

`__cbc_lib_start` (`i64 ()`, export 0, the first stub of the trampoline table, §5.3):

```llvm
define i64 @__cbc_lib_start() {
  call i64 @__cbc_fcb()                 ; ld.fcb: probe and FCB init; an engine without E8 aborts
                                        ; while this method is rewritten
  call void @__cbc_check_host()         ; host flavour guard (crt)
  call void @__cbc_image_init()         ; only if the module has data
  ; llvm.global_ctors, stable-sorted by priority (§4.3)
  call void @_GLOBAL__sub_I_a.cpp()
  call void @init_fn_with_constructor_attr()
  ret i64 0
}
```

`__cbc_entry` in a wrap product is slim: argument setup (§4.4), `call @__cbc_main(...)`, `call void @__cbc_exit_handlers()` (`__cxa_finalize(&__dso_handle)` then `fflush(NULL)`, `10 §5.3`), and the return of the status as `i64`. Image initialization and constructors are **not** repeated there, since the wrap's loader has run `__cbc_lib_start` already (`10 §4.1`). The unwrapped `__cbc_entry` is the concatenation: `__cbc_fcb`, `__cbc_check_host`, `__cbc_image_init`, constructors, arguments, `__cbc_main`, `__cbc_exit_handlers`.

### 4.3 Constructors and destructors

* Every entry of `llvm.global_ctors` (`{i32 priority, ptr fn, ptr associated}`) whose function is a definition, or a declaration that is native (`"cbc-mode"="native"`, called by name through the host ABI: `31-native-functions.md` §5.6), becomes one `void ()` call in `__cbc_lib_start` (or in the unwrapped entry). Other entries are skipped. Entries are **stable-sorted by priority ascending**, equal priority keeping list order. The associated-data field has been nulled by `CBCLowerGlobals` (§3.1).
* The calls come after `__cbc_image_init`, so every constructor sees the initialized data image.
* `llvm.global_ctors` and `llvm.global_dtors` are both **erased**, so that nothing lays them out as data. C++ destructors do not need `llvm.global_dtors`: the constructor function itself calls `__cxa_atexit(dtor, obj, &__dso_handle)`, and `__cbc_exit_handlers` runs them in the registry's LIFO order, which is the reverse of construction. Functions that clang puts into `llvm.global_dtors` (`__attribute__((destructor))`, `-fno-use-cxa-atexit`) are therefore never run (open item, §7). How the registry works, the tests and the interaction with the link: `10 §5.1`, `10 §5.3`, `10 §5.4`; the exit() path: `10 §4.4`.

### 4.4 `main` and its arguments

The user's `main` is renamed `__cbc_main`. A `main` with no parameter is called as is; with one parameter it receives `argc`; with two, `argc` and `argv`; further parameters (`envp` and beyond) receive **null** (the native `environ` is not passed). `argc`/`argv` come from `__cbc_args(&slot)` (crt, `10 §4.3`), which returns `argc` and stores `argv` in a stack slot. A `main` returning `i32` has its result sign-extended to the `i64` that the entry returns; a `void main` returns 0.

## 5. The data image and the load-time fix-up of its pointers

### 5.1 `__cbc_image_init`

`CBCLowerGlobals` generates the internal, `noinline` method `__cbc_image_init` (`i64 ()`, returns 0) whenever the image has a blob or a fix-up; `__cbc_lib_start` (or the unwrapped entry) calls it first (§4.2). Its first instructions are not IR: the file writer prepends a **prologue** to the method (`imagePrologue` in `llvm/lib/Target/CBC/CBCFileWriter.cpp`), which

1. copies the blob `B` from the string pool into the image (`initstr` of the blob, then a native `memcpy` to `lea.image`),
2. calls the pointer fix-up of the chain, `__cbc_apply_chain(image, first, tramp, ref, refIdx)` (§5.3), when the chain is present,
3. calls `__cbc_apply_image_relocs(image, R, count, base)` (crt: `*(u64*)(img + R[i]) += base`) for the `ImageAbs` pointers that are not in the chain, with `base` = the image address.

The method's own IR body follows the prologue and holds only the stores of the pointers that the chain cannot express (§5.4). When none are left the body is just `ret 0`.

### 5.2 Pointer kinds and their paths

The initializers of the data image contain three kinds of pointers that are known only at load time:

| Kind | What it points to | In `B` before the fix-up | Fix-up |
|---|---|---|---|
| `ImageAbs` | other data of the image | the target's image offset | the image address is added |
| `FnPtr` | a CBC function (vtable slots, handler tables, `std::function` tables) | 0 | the function's address as `ld.fnptr` yields it: its **stub** in the trampoline table of the product, which native and CBC code can both call (`25-cbc-native-libraries.md`) |
| `NativeData` | a native variable | its addend | the native address (from `ld.native` or `dlsym`, §3.6) plus the addend |

A pointer to a function that is only declared (a native function) is a `FnPtr` to a declaration: its address is the `ld.native`/`ld.fnptr` of that name.

Two mechanisms apply them:

* **The chain** (§5.3) for every pointer in an 8-byte-aligned slot that fits its limits: no code, no per-pointer table.
* **The older paths** (§5.4) for the rest: blob `R` for `ImageAbs`, stores in the IR body of `__cbc_image_init` for the rest.

### 5.3 The chain

**Eligibility** (decided in `CBCLowerGlobals`, `-mllvm -cbc-image-chain`, default on): the slot is 8-byte aligned and at most `UINT32_MAX − 8`; and either the pointer is `ImageAbs` and its image offset fits 32 signed bits, or it is a `FnPtr` to a *defined* function and the module has the `cbc-wrap` flag (the stub table exists). A chained `FnPtr` target gets the attribute `"cbc-addr-taken"`: nothing in the code names the function any more, and without a use the function would lose its stub (see below). The pass stores nothing for a chained pointer and passes the slot list (8 bytes per slot: `slot | kind`, payload = image offset or index of the target's name) and the target names to the writer in `!cbc.image.chain` (§3.7).

**Threading** (`CBCFileWriter.cpp`): after the set of methods that get a stub is known, the writer replaces each chained slot of `B` by

```
bit  0       kind: 0 = pointer into the image, 1 = pointer to a function
bits 1..32   image offset of the target (signed 32 bit), or the export index of the target function
bits 33..63  distance in 8-byte words to the next chained slot, 0 = last
```

The **export index** of a function is its position among the methods that get a stub (`__cbc_lib_start` first, then every method that is default-visibility, address-taken or a forced export, in the order of the method table), which is the order in which the wrap lays out the stub table (`fuh->nativePtr = tramp_begin + stride * i`, `25-cbc-native-libraries.md`; `13-engine-changes.md` E5/E6). The offset of the first slot goes into the prologue. The writer checks that the slots are ascending and inside the blob, that every target function has a stub and that `__cbc_lib_start` is export 0, and otherwise fails with `CBC image chain: ...`.

**The loader** (`__cbc_apply_chain`, `llvm/tools/cbc-ld/crt/crt-cbc.c`, CBC code of about 90 bytes):

```c
void __cbc_apply_chain(char *img, u64 first, u64 tramp, u64 ref, u64 refIdx) {
  u64 stride = refIdx ? (ref - tramp) / refIdx : 0;
  for (u64 off = first;;) {
    u64 *slot = (u64 *)(img + off), v = *slot, t = (v >> 1) & 0xffffffff, gap = v >> 33;
    *slot = (v & 1) ? tramp + stride * t : (u64)img + (i64)(int)t;
    if (!gap) break;
    off += gap * 8;
  }
}
```

The prologue passes `tramp` = `ld.fnptr @__cbc_lib_start` (the stub of export 0) and `ref` = the stub of one function with export index `refIdx` (the first function target with a non-zero index). The stride of the stub table (8 or 16 bytes, depending on the flavour and BTI) is derived as `(ref − tramp) / refIdx`, so the loader needs no knowledge of the host's stub layout and the engine needs no change. Without function targets the three arguments are 0.

The loop runs as interpreted CBC code: one short iteration per pointer, instead of one store, one name resolution and a method to rewrite per pointer.

### 5.4 What stays on the older paths

* a slot that is not 8-byte aligned (packed structs),
* a function pointer to a function that is only declared (a native address, resolved by name),
* an `ImageAbs` pointer whose offset is outside 32 signed bits (and an `ImageAbs` slot offset above 32 bits is a fatal error),
* a pointer with a non-zero addend to a function (an error anyway, §3.3) and every `NativeData` pointer,
* every function pointer when there is no wrap.

`ImageAbs` pointers go to blob `R` (4-byte offsets, applied by `__cbc_apply_image_relocs`); the others are stores in the IR body of `__cbc_image_init`: `store ptr @f, ptr (image + slot)` (selected to `ld.fnptr` plus `st.raw.mem.64`), and for native data `store (native.addr(g) + addend)`. The stores are grouped in chunks `__cbc_image_init.<n>` of at most **1 000** pointers, called from `__cbc_image_init`, because every `ld.fnptr` and every out-of-range displacement costs one entry of the method's literal table, which holds 4 095 (`06 §12`). `-mllvm -cbc-init-group-targets` (default off) orders these stores by target function so that one `ld.fnptr` serves all slots of a function; with the chain on it hardly matters (§6.3).

### 5.5 Invariants

* **Every chained function keeps its stub.** `AddressTaken` of a method is computed from uses in the module and from the attribute `"cbc-addr-taken"`; a function that appears only in a data initializer would otherwise have no use left and no stub. This is the silent failure mode of the scheme; it has its own test (`cbc-stdlib-tests/c/image-fixups.c`, functions named only by a table).
* **Order.** The blob is copied first, the chain walked second, `R` applied third, the stores run last; the stores may overwrite nothing the chain wrote (disjoint slots).
* **Constructors run after all of it** (§4.3).

### 5.6 Results

Measured on CJMP `libkeels` (`35-cjmp-engine-port.md`), internalization and all size defaults of `39-cjmp-engine-size.md` §2, raw bytes:

| | Library | Methods |
|---|---:|---:|
| fix-ups as stores in 159 methods `__cbc_image_init.<n>` | 27.812 MiB (29 162 912 B) | 99 791 |
| with the chain | **26.616 MiB** (27 909 248 B) | 99 659 |

1.196 MiB less; the 159 methods are gone, and `__cbc_apply_chain` is new. Keels still has one 1 400-byte `__cbc_image_init` (the pointers that stay on the old paths). Start-up on a phone (`am start -W`, `TotalTime`, two runs each, alternating): 754 and 749 ms before, **669 and 653 ms** with the chain, about 90 to 100 ms (12 %) less; an indication, not a benchmark. The demo screen is pixel-identical.

### 5.7 Tests

| Test | Checks |
|---|---|
| `llvm/test/CodeGen/CBC/image-chain.ll` | what joins the chain (aligned image pointers with and without an offset, a function pointer), what falls back (a packed slot, a native function address, every pointer without a wrap), `cbc-addr-taken` on the target, the option `-cbc-image-chain=false` and the `cbc.image.chain` metadata |
| `cbc-stdlib-tests/c/image-fixups.c` | a table of functions that only the table names, data pointers with and without an offset, a list through data and function pointers, packed slots, a native function pointer, a comparator called by `qsort` (native code calls the stub); run by `cbc-stdlib-tests/run.sh` at -O0 to -O3 with the chain on, and run with it off |
| `cbc-stdlib-tests/run.sh`, `native/run.sh`, `flags.sh` | no regressions (6 602 passed when the chain was introduced) |
| `llvm/test/CodeGen/CBC/fold-constants.ll` | the constant folding of §3.1 |

Not covered: `cbc-stdlib-tests/run-android.sh` has not been run with the chain (the arm64 stub stride is the one thing the x86-64 suite cannot test; the phone demo covers it for keels); no test forces a fix-up into the very last word of an image (the loop ends on a zero distance, which the suite exercises for the last slot of every image).

## 6. Analysis: how to fix up the pointers of the image

This section records the measurements and the alternatives behind the chain of §5.3, because the decision is not obvious and the numbers size the remaining potential. Sizes are on CJMP `libkeels` (`35-cjmp-engine-port.md`) linked with `--cbc-internalize`, raw bytes of the stripped library, measured **before** the chain existed.

### 6.1 The cost of the fix-up code

The keels image has 184 739 load-time pointers, of three kinds (§5.2):

| Kind | Count | Handled then by |
|---|---:|---|
| `ImageAbs` | 27 727 | blob `R` (4-byte offsets) and `__cbc_apply_image_relocs` |
| `FnPtr` | 157 012, to 59 620 distinct functions | **code**: `ld.fnptr` + `st.raw.mem.64` per slot |
| `NativeData` | 0 | code |

| Item | Count | Bytes | MiB |
|---|---:|---:|---:|
| `st.raw.mem.64` (almost all with a 3-byte displacement from the image base) | 157 012 | 942 072 | 0.898 |
| `ld.fnptr` with a 5-byte name operand (LLVM reuses one load for neighbouring equal targets) | 70 854 | 495 572 | 0.473 |
| calls between the chunks, returns, moves | | ≈ 2 700 | 0.003 |
| **`__cbc_image_init*` code** | 159 methods | ≈ 1 440 000 | **1.374** |
| blob `R` | 27 727 | 110 908 | 0.106 |
| **total** | 184 739 | | **1.480** |
| native library, same job: `.rela.dyn` (`ANDROID_RELA`) + `.rela.plt` | | 486 920 | 0.464 |

The 1.02 MiB difference to the native library was one of the larger single items of the size gap (`39-cjmp-engine-size.md` §3). Besides the bytes, the code was start-up work in the interpreter: every launch rewrote 159 methods to the interpreter's internal form, resolved about 71 000 `ld.fnptr` by name and ran 157 000 interpreted stores before the first line of application code.

### 6.2 The same fix-ups in other relocation formats

All rows encode the same 184 739 fix-ups (slot offsets from `-mllvm -cbc-print-globals=<f>`, which also writes `<f>.relocs`). Every slot is 8-byte aligned, 89.2 % of them directly follow the previous one and 99.9 % are within 63 words of it. ELF rows are measured by linking the fix-ups with this tree's `ld.lld` for aarch64; the others are computed by an encoder.

| Format | Where the target is | Bytes | MiB | B/fix-up |
|---|---|---:|---:|---:|
| ELF `RELA` | 8-byte addend in the record | 4 433 736 | 4.228 | 24.00 |
| ELF `REL` | in the slot | 2 955 824 | 2.819 | 16.00 |
| Android APS2, `RELA` (`--pack-dyn-relocs=android`) | delta-coded addend in the table | 415 613 | 0.396 | 2.25 |
| Android APS2, `REL` (`-z rel`) | in the slot | 113 616 | 0.108 | 0.62 |
| **ELF `RELR`** (`--pack-dyn-relocs=relr`) | in the slot | 35 312 | 0.034 | 0.19 |
| CREL, explicit addends | delta-coded addend in the table | 481 683 | 0.459 | 2.61 |
| CREL, implicit addends | in the slot | 184 972 | 0.176 | 1.00 |
| PE/COFF base relocations (`.reloc`) | in the slot | 374 292 | 0.357 | 2.03 |
| Mach-O rebase opcodes (`LC_DYLD_INFO`) | in the slot | 42 433 | 0.040 | 0.23 |
| **Mach-O chained fixups** (`LC_DYLD_CHAINED_FIXUPS`) | in the slot, with the link to the next fix-up | 1 200 | 0.001 | 0.006 |
| *CBC before the chain* | in code | 1 551 000 | 1.480 | 8.4 |
| **CBC chain** (§5.3) | in the slot, with the link | 8 | | ≈ 0 |

How to read it:

* **What matters first is where the target is stored.** Every format that keeps it in the table pays about 2 bytes per fix-up or more for it (APS2 `RELA` 2.25, CREL explicit 2.61). Every format that keeps it in the slot gets it for free.
* **What matters second is how a run of consecutive slots is encoded.** CREL with implicit addends spends one byte per fix-up (one record each); RELR one bit (a 63-slot bitmap); Mach-O opcodes one opcode per run: a factor of 5.
* PE/COFF has both properties wrong for this input (one 16-bit entry per fix-up).
* Chained fix-ups need no per-fix-up table at all: each slot holds its target and the distance to the next slot of the same page; the table is one 16-bit "first fix-up" per page.

Format sources: MaskRay, "Relative relocations and RELR" and "A compact relocation format for ELF (CREL)" (maskray.me); PE/COFF and the Mach-O encoders follow the platform formats. CREL was designed for `.o` files with symbols, types and addends; for relative dynamic relocations it is several times larger than RELR, which matches the table.

The native library could use RELR as well (Android supports it from API 30, and earlier with the APS2+RELR tags): that would take its 0.464 MiB to under 0.05 MiB, so **about 0.42 MiB of the native size is avoidable in the same way**, which a size-parity target (`39-cjmp-engine-size.md` §3) must keep in mind.

### 6.3 Options and why the chain

The chain is the CBC variant of Mach-O chained fix-ups; it drops their per-page table (1.2 KiB) and gives up fixing up a single page on demand, which CBC does not do, and it absorbs blob `R` (both kinds are one chain). The largest gap in keels is 42 096 bytes, far inside the 31 bits of the link field.

| # | Option | Fix-ups cost after | Saving (keels) | Status |
|---|---|---:|---:|---|
| A | stores grouped by target function, so one `ld.fnptr` serves all slots of a function | | 0.043 MiB (27.821 → 27.778 MiB of the library) | option `-cbc-init-group-targets`, default off; small because LLVM already shares one `ld.fnptr` between neighbouring stores of the same function (70 854 loads for 157 012 stores), and the stores are the larger part |
| B | fold identical constants first: duplicate vtables disappear together with their slots | 1.19 MiB | 0.29 MiB of code, 0.21 MiB of data on top | **built** (§3.1 item 8); keeps its data saving with the chain |
| C | one byte per fix-up: ULEB slot deltas, export index in the slot | 0.176 MiB | 1.30 MiB | not built |
| D | runs (gap, length) instead of deltas | 0.038 MiB | 1.44 MiB | not built |
| E | the linked list through the slots | ≈ 0 | 1.48 MiB | **built** (§5.3) |

C, D and E are the same implementation with a different inner loop; E is the smallest and its loop the shortest. A and B were stepping stones; B stays.

**The loop lives in the crt as CBC code**, not as host code in the wrap: that avoids a new native symbol in every product's native table (`30-native-inputs-and-asm.md` §6), and an interpreted loop of 185 000 short iterations still replaces 157 000 stores, 71 000 name resolutions and 159 methods to rewrite.

**Cost of any in-slot format**: about 185 000 slots that were zero get non-zero contents, so the compressed download shrinks by less than the file does (RELR has the same property for the targets).

## 7. Open items and potential improvements

* **Over-aligned globals (alignment > 16).** The image is only 16-byte aligned in memory; the base-pointer mode of `04 §6.1` (a separate `aligned_alloc` image) is not implemented in `CBCLowerGlobals`, so such a global is aligned inside the image only. Needs an aligned image allocation and a different base instruction. S–M when a program needs it. (Not re-verified in the engine's image allocation.)
* **`llvm.global_dtors` is erased, never run** (`__attribute__((destructor))`, `-fno-use-cxa-atexit`): the entry could register the functions with `__cxa_atexit` in reverse priority order; see `10-linker-and-runtime.md`. S.
* **`envp`**: a `main` with three parameters receives a null `envp`; `environ` itself is the native one. Passing `environ` would be a one-line load in `appendMainArgs` (§4.4). XS.
* **Native function pointers in the chain.** A pointer to a declared native function still costs one `ld.native`/`ld.fnptr` plus a store in the IR body (§5.4); a third chain kind "native table index" would remove it, but keels has few such pointers. Only worthwhile for other programs; measure first.
* **Pointers outside 8-byte slots** (packed structs) and image offsets beyond 32 signed bits stay on the old paths (§5.4): rare, no work planned.
* **Native library: RELR** would save about 0.42 MiB there (§6.2); owned by the size-parity work (`39-cjmp-engine-size.md`).
* **Copy-on-write image**: map the data image from the file instead of copying `B` into the zero-filled image at load. Independent of the fix-up format; matters for dirty memory more than for size. Needs engine work (`13-engine-changes.md`).
* **Start-up time**: the 12 % gained by the chain was measured on one phone with two runs per library (§5.6); a trace of `__cbc_lib_start` would show how much of the remaining start-up is image initialization.
* **Tests**: `cbc-stdlib-tests/run-android.sh` with the chain (arm64 stub stride), and a case with a fix-up in the last word of the image (§5.7).
