# CBC LLVM Target: design and reference documents

This directory specifies and documents the **CBC** target of this LLVM tree: C and C++ compiled to the CBC bytecode that the CBC engine (`/home/user/dev/cbc-engine`) runs. The user selects it with the host triple plus `-fcbc`; `ld.lld --cbc` links a whole program into one CBC image and wraps it in a host ELF (shared library, or a PIE executable on Linux). The documents describe the state of the tree (branch `cbc`): what exists, how it works, why, how it is tested, and what is open or could be improved. Designs that are not implemented are labelled as such, usually in a section "Open items and potential improvements" at the end of the document.

Sources of truth, in this order: the code (`llvm/lib/Target/CBC`, `lld/CBC`, `lld/ELF`, `clang/lib/{Basic,CodeGen,Driver}`, `cbc-stdlib-tests/`), the engine (`/home/user/dev/cbc-engine/src`), then these documents. Facts that were not re-run when the document was written are marked `(not re-verified)`.

## Conventions

* Documents are named `NN-name.md`. The numbers are stable identifiers; gaps are intended (earlier documents about single topics were merged into the document of their subsystem, and their numbers are retired).
* Headings are numbered (`## 4. …`, `### 4.2 …`); a reference is written `NN §4.2` (document, section), or `§4.2` inside the same document. Appendices are `Appendix A`, `§A.1`.
* `Related:` under each title lists the neighbouring documents. Measurements are in `39`, test inventories in `11`, engine changes in `13`.
* Code comments and tests cite documents as `agents/NN §X`.

## Reading order

### The platform

| # | Document | What it covers |
|---|---|---|
| 01 | [`01-cbc-platform-facts.md`](01-cbc-platform-facts.md) | The engine as a code-generation target: register file, how CBC registers map onto the host C ABI, the C call contract (`call.c`), frames, state points and GC maps, exceptions, the fiber stack, statics, `InitString`, symbol lookup, entry, limits and engine quirks the backend works around. |
| 02 | [`02-isa-encoding.md`](02-isa-encoding.md) | Byte-exact encoding of every instruction the backend emits, the full opcode table checked against the engine, operand enumerations, branch forms and relaxation, the rewriter's literal-table cost model, verified byte samples. |
| 03 | [`03-cbc-file-format.md`](03-cbc-file-format.md) | The `.cbc` image as the writer produces and the engine reads it: header (65 bytes), pool and terms, method definitions and compact names, code blocks, tables and hash indices, the native table, the pointer fix-up chain, limits. |
| 13 | [`13-engine-changes.md`](13-engine-changes.md) | The catalogue of changes the compiler needs in the engine (E1–E14): semantics, tests, compiler-side impact; rejected suggestions and the workarounds that stay. |

### The compiler

| # | Document | What it covers |
|---|---|---|
| 04 | [`04-architecture.md`](04-architecture.md) | How every C/C++ concept maps onto CBC: flavours and data layout, the whole-program model, frame memory and the shadow stack, the data image, function pointers, native interoperability, the calling convention, variadics, atomics, exceptions, startup, threads, floating point, the feature matrix. |
| 05 | [`05-llvm-core-changes.md`](05-llvm-core-changes.md) | Everything outside `lib/Target/CBC`: triple and object format, MC, `ExpandVariadics`, build registration, clang/lld touch points; what `llvm-objdump` can and cannot do with CBC. |
| 06 | [`06-backend.md`](06-backend.md) | `llvm/lib/Target/CBC`: file inventory, registers, instruction selection (float, division, bit operations included), calling-convention lowering, frames, AsmPrinter and the file writer, pass pipeline and options, tests. |
| 07 | [`07-ir-passes.md`](07-ir-passes.md) | The target IR passes before selection: global data image, `__cbc_image_init` and the pointer fix-up chain, entry synthesis and static initialization, native table, rejection of unsupported IR, variadics. |
| 08 | [`08-exceptions-and-sjlj.md`](08-exceptions-and-sjlj.md) | C++ exceptions and `setjmp`/`longjmp` on CBC exception regions: the marker-exception protocol, landing pads, runtime routines, the `CBCLowerSjLj` shape rules. |
| 09 | [`09-clang.md`](09-clang.md) | Clang: the target hooks, ABI delegation to the host, predefined macros, driver defaults, headers, diagnostics. |
| 12 | [`12-worked-examples.md`](12-worked-examples.md) | Source → IR → CBC instructions → bytes, regenerated with the real toolchain; the commands that regenerate each listing. |

### Link, runtime and libraries

| # | Document | What it covers |
|---|---|---|
| 10 | [`10-linker-and-runtime.md`](10-linker-and-runtime.md) | The CBC runtime: crt, builtins, the libc strategy, static initialization and exit handlers, startup and shutdown, building the runtimes, debugging aids; Appendix A: the postponed separate-compilation design. |
| 14 | [`14-libcxx.md`](14-libcxx.md) | libc++, libc++abi and compiler-rt on CBC: what is built, replaced and not linked, the unwind entry points, threads, the cmake structure, tests. |
| 24 | [`24-lld-integration.md`](24-lld-integration.md) | The link: `ld.lld --cbc`, input classification, search paths, linker-script handling, every linker option's verdict, version scripts, dead-code elimination, internalization, ICF, options and defaults. |
| 25 | [`25-cbc-native-libraries.md`](25-cbc-native-libraries.md) | The wrap: host ELF with the embedded image, launcher and `libcbc-main`, the trampoline table, native→CBC calls and callbacks, engine API. |
| 26 | [`26-cbc-as-native-flavor.md`](26-cbc-as-native-flavor.md) | Host triple plus `-fcbc`; the x86-64 Linux and AArch64 Android flavours; `long double` and vector policy; verification on devices. |

### Native code in a CBC product

| # | Document | What it covers |
|---|---|---|
| 30 | [`30-native-inputs-and-asm.md`](30-native-inputs-and-asm.md) | Assembly files, native objects and archives in a CBC link; symbol-flow rules; the native symbol table (`ld.native`); the deferred native link. |
| 31 | [`31-native-functions.md`](31-native-functions.md) | Per-function native or bytecode choice (`[[clang::cbc(...)]]`, mode list), automatic fallback for constructs bytecode cannot represent, the call-cost model, selective native code for size. |

### The CJMP-Engine as one CBC image

| # | Document | What it covers |
|---|---|---|
| 35 | [`35-cjmp-engine-port.md`](35-cjmp-engine-port.md) | The CJMP-Engine (keels) built as one CBC image: the toolchain fixes it needed, remaining issues, changes to the engine and the SDK, verification. |
| 38 | [`38-building-cjmp-engine-with-cbc.md`](38-building-cjmp-engine-with-cbc.md) | The procedure and scripts (`cbc-stdlib-tests/cjmp-engine/`): build, link, install into the SDK, run on a phone. |
| 39 | [`39-cjmp-engine-size.md`](39-cjmp-engine-size.md) | The size of the CBC `libkeels_android.so` against the native one: the whole gap byte for byte, what the format costs, instructions over 4 bytes, components, pairing and every unpaired method, data, pointer fix-ups, inlining and small-function experiments, start-up and memory, and the way to parity with each step costed. |

### Testing and status

| # | Document | What it covers |
|---|---|---|
| 11 | [`11-testing-and-roadmap.md`](11-testing-and-roadmap.md) | The test layers and how to run them, project status by feature area, the risk register, and the open issues of the whole project (verified review findings). |

## Decisions that shape everything

1. **One backend, host-ABI flavours.** CBC virtual registers are a literal image of the host C calling convention (x86-64: `IR1..IR6` are `rdi..r9`, `FR0..FR7` are `xmm0..xmm7`; AArch64: `IR1..IR9` are `x0..x8`). A `.cbc` image is therefore host-ABI specific. Users compile with the host triple plus `-fcbc` (`26`); clang uses the host `TargetInfo`, so ABI lowering is the host's (`09`).
2. **C pointers are plain 64-bit integers and all memory access is raw** (`LoadRawMemory`/`StoreRawMemory`), so no GC references exist (`04` §4).
3. **Fixed locals live in an untyped memory block of the interpreter frame; the shadow stack serves only `alloca`**, and the engine owns it (`04` §5, `13`).
4. **All global data lives in one static data image** laid out by the compiler; its initial bytes are loaded with `InitString` and its function-pointer slots are fixed up by a chain through the slots (`04` §6, `07`).
5. **Calls name only the callee; LLVM places the arguments** (`call.c`, `call.c.indirect`). A CBC function's pointer is the address of its stub in the host ELF's trampoline table, a real host function address, so native code can call CBC functions (callbacks, `pthread_create`, exports) (`01`, `25`).
6. **Native code is reached by linkage name (`call.c`) or, for symbols the product defines itself, by index into the native table (`ld.native`)**; native libc implements the C library (`04` §8, `30`).
7. **Whole-program compilation only.** Everything is bitcode and code generation runs once at link time inside `ld.lld --cbc`; separate code generation is postponed (`10` Appendix A, `24`).
8. **Exceptions and `longjmp` use CBC exception regions with a marker exception**; an exception crossing a native frame is fatal (`08`).
9. **A CBC product is always a host ELF** (shared library, or a PIE with `libcbc-main`) carrying the image; there is no standalone `.cbc` output (`24`, `25`).
10. **Functions that bytecode cannot represent become host code automatically**, and the user can choose per function (`31`).

## Known gaps worth knowing before you start

The open issues are collected in `11` (confirmed bugs with severity) and at the end of each document. The ones with the widest effect: indirect calls to CBC-defined variadic functions are miscompiled; `exception_ptr`/`rethrow_exception` crash; an exception escaping `main` is a fatal engine error (no `terminate`); `__attribute__((destructor))` functions never run; there are no lit tests for float, division, high multiply and bit operations or for `CBCLowerEH`/`CBCLowerSjLj`.
