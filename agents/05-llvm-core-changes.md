# 05 — Changes Outside `lib/Target/CBC`

What the CBC toolchain changes in LLVM outside `llvm/lib/Target/CBC`: the private `cbc` architecture in `Triple`, two calling-convention IDs, the `CBC` MC object format, the CBC configuration of `ExpandVariadics`, shared support code, build registration and tests, the decisions not to touch other core components, and what `llvm-objdump` can and cannot do with CBC today (with the options for improving it). Paths are relative to `llvm-project-upstream/llvm` unless they start with `clang/` or `lld/`. The clang and lld touch points are only listed (§9); they are specified in `09-clang.md` and `24-lld-integration.md`. The backend itself is `06-backend.md`, the IR passes are `07-ir-passes.md`.

Related: `26-cbc-as-native-flavor.md` (why the user-facing triple is the host triple), `06-backend.md` (target machine, asm printer, file writer), `07-ir-passes.md`, `03-cbc-file-format.md` (what the writer produces), `09-clang.md`, `24-lld-integration.md`, `10-linker-and-runtime.md` (Appendix A: the postponed phase-2 ELF objects).

## 1. Footprint

The footprint outside the target directory is small on purpose: the CBC pipeline runs from `llc -march=cbc` and from `lld/CBC` (which builds a `CBCTargetMachine` by name), and the target emits the whole `.cbc` file itself (`06-backend.md`).

| Area | Files | State |
|---|---|---|
| Triple: architecture `cbc`, sub-architectures, object format `CBC` | `include/llvm/TargetParser/Triple.h`, `lib/TargetParser/Triple.cpp`, `lib/TargetParser/TargetDataLayout.cpp` | exists, private spelling (§2) |
| Module-flag key | `include/llvm/TargetParser/CBCABI.h` | exists (§2.4) |
| Calling conventions `cbc_nativecc`, `cbc_entrycc` | `include/llvm/IR/CallingConv.h`, `AsmParser/*`, `lib/IR/AsmWriter.cpp` | IDs exist, nothing uses them (§3) |
| MC object format | `include/llvm/MC/MC{CBCStreamer,CBCObjectWriter,SectionCBC}.h`, `lib/MC/{MCCBCStreamer,CBCObjectWriter}.cpp`, hooks in `MCContext`, `MCObjectFileInfo`, `MCAsmBackend`, `TargetRegistry`, `MCParser/AsmParser.cpp` | exists, minimal (§4) |
| Exception model plumbing | `lib/TargetParser/Triple.cpp`, `lib/CodeGen/CodeGenTargetMachineImpl.cpp` | exists (§4.4) |
| `ExpandVariadics` | `lib/Transforms/IPO/ExpandVariadics.cpp` | two CBC ABIs (§5) |
| Mode list (`__attribute__((cbc_mode))`, `-fcbc-mode-list=`) | `include/llvm/Support/CBCModeList.h`, `lib/Support/CBCModeList.cpp` | exists, shared by clang and lld (§6) |
| `llc` | `tools/llc/lib/llcdriver.cpp` | `-march=cbc` handling (§6) |
| Runtime bitcode | `tools/cbc-ld` | builds crt bitcode only (§6) |
| `BinaryFormat`, `Object`, `ObjectYAML`, `llvm-objdump`, `llvm-readobj` | — | no CBC support (§10) |
| `RuntimeLibcalls`, `TargetLibraryInfo`, `TargetLoweringObjectFileImpl`, `AsmPrinter` EH handlers | — | untouched (§8) |

## 2. Target triple

### 2.1 The user-facing triple is the host triple

CBC is not a clang architecture. Bitcode compiled with `-fcbc` carries the host triple (`x86_64-unknown-linux-gnu`, `aarch64-linux-android23`) and the host data layout; the module flag marks it as CBC (§2.4); `ld.lld --cbc` builds the image from it. The driver rejects `--target=cbc_*` (`err_drv_cbc_not_an_arch`, `clang/lib/Driver/Driver.cpp`). Reasons and the rejected alternatives (object-format suffix, a rewriting driver, double preprocessing): `26-cbc-as-native-flavor.md`. The registry cannot attach a second backend to `x86_64` or `aarch64`, so the CBC target is registered under the name `cbc` (`RegisterTarget<Triple::cbc>` in `lib/Target/CBC/TargetInfo/CBCTargetInfo.cpp`) and found by name: `llc -march=cbc` (§6), `lld/CBC/CBCLink.cpp` (`findCBCTarget`) and clang's `BackendUtil.cpp`.

### 2.2 The private architecture `cbc`

`Triple::cbc` with the sub-architectures `CBCSubArch_x86_64`, `CBCSubArch_aarch64` (spelled `cbc_x86_64`, `cbc_aarch64`; plain `cbc` is the x86-64 flavour) and the object format `Triple::CBC` (suffix `cbc`) remain as private spellings. Clang never emits them and users never type them. What exists:

| Place | Content |
|---|---|
| `Triple.h` | `ArchType::cbc` (`LastArchType`), `SubArchType` values, `ObjectFormatType::CBC`; helpers `isCBC()`, `isCBCHostX86_64()`, `isCBCHostAArch64()`, `isOSBinFormatCBC()` |
| `Triple.cpp` | name/prefix/parse tables (`cbc`, `cbc_x86_64`, `cbc_aarch64`, object format `cbc`), `getDefaultFormat` → `CBC`, pointer width 64, little endian, no 32-bit and no big-endian variant, `get64BitArchVariant` is itself |
| `TargetDataLayout.cpp` | `case Triple::cbc`: AArch64 sub-arch `e-m:e-p:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128`, otherwise `e-m:e-p:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128` |
| `Triple.cpp` | `getDefaultExceptionHandling()` returns `ExceptionHandling::Wasm` for `isCBC()` (§4.4) |
| `lib/Bitcode/Writer/BitcodeWriter.cpp` | object format `CBC` uses the section name `.llvmbc` (a switch that must be exhaustive) |

These data-layout strings are used only for the private triples. A module compiled with `-fcbc` carries the host layout (`04 §2`), and `CBCTargetMachine` keeps the host architecture, OS and ABI and forces only the object format (`makeCBCMachineTriple`, `06-backend.md`).

### 2.3 Who still uses `Triple::cbc`

* `llc -mtriple=cbc_x86_64-unknown-linux-gnu` / `cbc_aarch64-unknown-linux-android`: the private spellings used by `llvm/test/CodeGen/CBC` (§7).
* `ExpandVariadics` (§5.1) and `CBCTargetMachine::isSupportedCBCTriple`.
* Clang: `Sema::isCBCCompilation` and the module-flag emission test `getTriple().isCBC() || LangOpts.CBC`; the driver's `err_drv_cbc_not_an_arch`; `ToolChains/CBC.cpp` and `lld/ELF/InputFiles.cpp` (`getMachine`: `Triple::cbc` → `EM_X86_64` or `EM_AARCH64`, so every ELF that contains CBC has a host `e_machine`).
* Exhaustive `switch`es over the object format in clang (`BackendUtil.cpp`, `CodeGenModule.cpp`) and `MCObjectFileInfo::getDwarfComdatSection`, where `CBC` is an unreachable or error case.

There are no unit tests for the `Triple` additions (`unittests/TargetParser/TripleTest.cpp` has no CBC case).

### 2.4 The module flag

`include/llvm/TargetParser/CBCABI.h` defines `llvm::CBCModuleFlagKey = "CBC"`. The presence of the key `!{i32 1, !"CBC", i32 1}` (merge behaviour Error) marks CBC bitcode; the ABI flavour is the module triple. Consumers: `lld/ELF/Driver.cpp`, `lld/CBC/CBCLink.cpp`, `llc` (§6), `ExpandVariadics` (§5.1), clang `CodeGenModule.cpp`. Table of consumers and behaviours: `26-cbc-as-native-flavor.md`.

## 3. Calling-convention IDs

`include/llvm/IR/CallingConv.h` defines two target-specific IDs after `CHERIoT_LibraryCall = 127`:

```cpp
CBC_Native = 128,  // "Call to a native (AOT) function from CBC: clobbers only IR1/FR0."
CBC_Entry  = 129,  // "CBC entry method generated by the linker (no arguments, i64 result)."
```

The IR text keywords are `cbc_nativecc` and `cbc_entrycc` (`include/llvm/AsmParser/LLToken.h`, `lib/AsmParser/LLLexer.cpp`, `LLParser.cpp`, `lib/IR/AsmWriter.cpp`). **Nothing in the tree creates or tests these IDs**: no pass in `lib/Target/CBC`, clang or lld sets or reads `CBC_Native`/`CBC_Entry`. Calls between CBC methods, calls to native functions and indirect calls all use `CallingConv::C`; the argument placement is `CBCCallingConv.td` and the call-clobber set is decided by the backend (`06-backend.md`, `04-architecture.md`). `docs/LangRef.md` does not list the two conventions. They are candidates for removal (§11).

## 4. MC layer: the `CBC` object format

CBC is a module-level container written once, at the end of the module, by the target's `CBCFileWriter` (`06-backend.md`). The MC layer therefore only has to carry one opaque text section from the asm printer to the output stream.

### 4.1 Files

| File | Content |
|---|---|
| `include/llvm/MC/MCSectionCBC.h` | `MCSectionCBC : MCSection`, one unnamed text section |
| `include/llvm/MC/MCCBCStreamer.h`, `lib/MC/MCCBCStreamer.cpp` | `MCCBCStreamer : MCObjectStreamer`; `emitSymbolAttribute` returns false, `emitCommonSymbol` is a no-op; `createCBCStreamer` |
| `include/llvm/MC/MCCBCObjectWriter.h`, `lib/MC/CBCObjectWriter.cpp` | `MCCBCObjectTargetWriter` (format `Triple::CBC`, no hooks) and `CBCObjectWriter : MCObjectWriter` |

`CBCObjectWriter::writeObject` writes the section data of every MC section in order. `CBCAsmPrinter` puts the complete file image (header, pool, code blocks, tables) into the text section, so the writer needs nothing else from MC: no symbols, relocations, fixups or layout. There is no `MCAsmInfoCBC` in `lib/MC`; the asm info is `CBCAsmInfo` in the target (`06-backend.md`).

### 4.2 Hooks in generic MC code

| File | Change |
|---|---|
| `include/llvm/MC/MCContext.h`, `lib/MC/MCContext.cpp` | `Environment::IsCBC` chosen from `Triple::CBC`; `getCBCSection()` allocates the section (no name, no uniquing); `createSymbol` returns a plain `MCSymbol` |
| `lib/MC/MCObjectFileInfo.cpp` | `case IsCBC: TextSection = Ctx->getCBCSection();` (no data, BSS or debug sections: globals are lowered before codegen) |
| `lib/MC/MCAsmBackend.cpp` | `createObjectWriter`: `case Triple::CBC` → `createCBCObjectWriter` |
| `include/llvm/MC/TargetRegistry.h`, `lib/MC/TargetRegistry.cpp` | `createCBCStreamer` declaration; `createMCObjectStreamer`: `case Triple::CBC` |
| `lib/MC/MCParser/AsmParser.cpp` | `case IsCBC`: an empty `CBCPlatformAsmParser` (the generic parser is used) |
| `lib/MC/CMakeLists.txt` | `MCCBCStreamer.cpp`, `CBCObjectWriter.cpp` |

### 4.3 Object file lowering

`CBCTargetObjectFile` (`lib/Target/CBC/CBCTargetObjectFile.cpp`) is a minimal `TargetLoweringObjectFile`: `Initialize` sets `TextSection = Ctx.getCBCSection()`, and every global selects that section. `lib/CodeGen/TargetLoweringObjectFileImpl.cpp` is not touched.

### 4.4 Exception model

CBC lowers exceptions itself (`CBCLowerEH`, `08-exceptions-and-sjlj.md`) and keeps `invoke` instructions through instruction selection, so it declares the Wasm exception model, which `WinEHPrepare` and `DwarfEHPrepare` do not rewrite:

* `CBCAsmInfo` sets `ExceptionsType = ExceptionHandling::Wasm`;
* `Triple::getDefaultExceptionHandling()` returns `Wasm` for `isCBC()`;
* `CodeGenTargetMachineImpl::initAsmInfo` skips the assertion "MCAsmInfo and Triple disagree on default exception handling type" when the target is named `cbc`, because the machine triple of an `-fcbc` module is a host triple (`x86_64-*-linux-gnu`) whose default is DWARF.

No `AsmPrinter` EH handler is added, and `ExceptionHandling` has no `CBC` value.

### 4.5 Phase-2 relocatable objects

Separate code generation (ELF relocatable objects with `EM_CBC`, `ELFRelocs/CBC.def`, `.cbc.image.*` sections) is postponed. Its LLVM-side changes (`BinaryFormat/ELF.h`, `Object/ELF.cpp`, `MCObjectFileInfo`, `CBCELFObjectWriter`) are specified in `10-linker-and-runtime.md` Appendix A. None exists; `clang -c` always emits bitcode and `-fno-lto -c` is rejected by the driver.

## 5. `ExpandVariadics` (`lib/Transforms/IPO/ExpandVariadics.cpp`)

CBC passes variadic arguments in one buffer built by the call site, so `CBCPassConfig::addIRPasses` runs `createExpandVariadicsPass(ExpandVariadicsMode::Lowering)` early (after `CBCNameAnonFunctions` and `CBCRejectUnsupportedIR`) (`lib/Target/CBC/CBCTargetMachine.cpp`; pass order and the pass's effect: `07-ir-passes.md`). The pass has two CBC `VariadicABIInfo` subclasses.

### 5.1 Selection

`VariadicABIInfo::create` maps `Triple::cbc` to `CBCAArch64` (sub-arch `CBCSubArch_aarch64`) or `CBC` (x86-64). `ExpandVariadics::runOnModule` first calls `create` with the module triple; the host triples `x86_64` and `aarch64` have no ABI there, so for them it falls back to the module flag: if the module has `CBCModuleFlagKey` (or `isCBC()`), it builds the ABI from `cbc_aarch64-unknown-unknown` when the arch is `aarch64` and from `cbc-unknown-unknown` otherwise. A module without the flag and without a CBC triple is untouched.

### 5.2 Hooks

| Hook | x86-64 `CBC` | AArch64 `CBCAArch64` |
|---|---|---|
| `enableForTarget()` | true | true |
| `vaListPassedInSSARegister()` | false (the host `va_list` is a struct, passed by pointer) | false |
| `vaListType(Ctx)` | `[1 x {i32, i32, ptr, ptr}]` | `{ptr, ptr, ptr, i32, i32}` |
| `vaListParameterType(M)` | `ptr` | `ptr` |
| `initializeVaList` | `gp_offset = 0`, `fp_offset = 48`, `overflow_arg_area = Buffer + 176`, `reg_save_area = Buffer` | `__stack = Buffer`, `__gr_top = __vr_top = null`, `__gr_offs = __vr_offs = 0` (clang's inline `va_arg` then always takes the stack path) |
| buffer layout | a register-save-area image: 6 integer slots of 8 bytes (0..47), 8 FP/vector slots of 16 bytes (48..175), then the overflow area from 176; filled by `assignRegisterSaveSlot` | AAPCS64 stack-argument area: 8-byte slots, 16 for 16-byte-aligned types |
| `slotInfo(DL, Ty)` | alignment `max(8, ABI)` capped at 16; structs larger than 16 bytes are passed indirectly | same, except homogeneous floating-point aggregates (at most four members) |
| `ignoreFunction(F)` | `!F \|\| F->isDeclaration()` | same |

`hasRegisterSaveArea()`, `resetRegisterSave()` and `assignRegisterSaveSlot()` are hooks added to the generic `VariadicABIInfo` (default: no save area, so other targets are unchanged); the x86-64 CBC ABI implements them so that coerced aggregates land in the slots clang's inline x86-64 `va_arg` reads. The buffer alignment (16) and the effect on `va_copy`/`vfprintf`: `07-ir-passes.md`. The variadic ABI of calls (host `al`, E7): `13-engine-changes.md`.

### 5.3 `ignoreFunction`

`ignoreFunction(F)` is `!F || F->isDeclaration()`. `expandCall` passes `CB->getCalledFunction()`, which is null for an indirect call, so:

* direct calls to declarations (native variadic functions) keep the host convention;
* **indirect calls keep the host convention too** (a pointer to `sprintf` passes a `double` in a float register); they reach the thin wrapper that keeps the original name of every defined variadic function, which forwards to the expanded `<name>.valist` body;
* direct calls to CBC variadic definitions are expanded.

A variadic function pointer therefore always points to a function with the host convention, whether it is CBC or native.

### 5.4 Test

`llvm/test/Transforms/ExpandVariadics/cbc-aarch64.ll` (`opt -passes=expand-variadics -expand-variadics-override=lowering`) checks the AArch64 buffer layout and `va_list` initialization. There is no x86-64 lit test for the pass; the end-to-end tests in `cbc-stdlib-tests` exercise variadic calls (not re-verified which cases; `11-testing-and-roadmap.md`).

## 6. Shared support code and tools

* **`CBCModeList`** (`include/llvm/Support/CBCModeList.h`, `lib/Support/CBCModeList.cpp`): the `SpecialCaseList`-based file that assigns `Bytecode`, `Native`, `Auto` or `NativeHint` to functions; used by clang (`clang/include/clang/AST/CBCModeResolver.h`, `lib/AST/CBCModeResolver.cpp`, `Sema/SemaCBC.cpp`, `CodeGenModule`) and lld (`lld/CBC/CBCLink.cpp`, `CBCPartition.cpp`). Specified in `31-native-functions.md`.
* **`llc`** (`tools/llc/lib/llcdriver.cpp`): `-march=cbc` looks the target up by name in the registry instead of by triple and keeps the module's host triple (the CBC machine uses it for the data layout); CBC-flagged bitcode without `-march=cbc` is an error ("CBC bitcode cannot be codegen'd without -march=cbc"), so an ordinary `llc` cannot run X86 or AArch64 instruction selection on CBC IR.
* **`tools/cbc-ld`**: only builds the runtime bitcode per flavour (`crt-cbc.bc`, `cbc_can_catch_stub.bc`) and the native `libcbc-main.a` (`10-linker-and-runtime.md`). `add_llvm_tool_subdirectory(cbc-ld)` in `tools/CMakeLists.txt`. The CBC link is `ld.lld --cbc`.

## 7. Build system, registration and tests

* CBC is **not** in `LLVM_ALL_TARGETS` or `LLVM_ALL_EXPERIMENTAL_TARGETS`. The repository's `configure.sh` passes `-DLLVM_EXPERIMENTAL_TARGETS_TO_BUILD=CBC` (together with the `CBC_FLAVORS` list for the runtimes); a hand-configured build must do the same. `lld/CMakeLists.txt` adds `lld/CBC` (`lldCBC`, linked into `lldELF`).
* The target's own CMake (`lib/Target/CBC/CMakeLists.txt`) runs TableGen only for the asm writer, calling convention, DAG ISel (hand-written selection, no patterns), instr info, register info and subtarget; there is no `-gen-disassembler`, `-gen-emitter` or `-gen-asm-matcher`. Components: `CBCCodeGen`, `LLVMCBCDesc`, `LLVMCBCDisassembler`, the asm parser, `CBCInfo`.
* Tests: `llvm/test/CodeGen/CBC/*.ll` (13 files, `llc -march=cbc` and `llc -mtriple=cbc_*`; several use `-filetype=obj -cbc-print-instructions=<file>`; see `06-backend.md`), `llvm/test/Transforms/ExpandVariadics/cbc-aarch64.ll`, `lld/test/ELF/cbc-*` (`24-lld-integration.md`), `clang/test/{CodeGen,Driver,Sema,Preprocessor}/cbc-*` (`09-clang.md`). The directories have no `lit.local.cfg`, so a build without CBC in the experimental target list fails them instead of skipping (a gate `if not "CBC" in config.root.targets: config.unsupported = True` would fix this, §11). `llvm/test/MC/CBC` does not exist. Run a single test: `build-release/bin/llvm-lit -v llvm/test/CodeGen/CBC/<name>.ll`.

## 8. Core components that are deliberately untouched

| Component | How CBC gets by |
|---|---|
| `RuntimeLibcalls.td` | no CBC library; `CBCSubtarget::initLibcallLoweringInfo` installs the libm names (`ceil`, `floor`, `trunc`, `round`, `nearbyint`, `rint`, `fmod`, ...) that the default set lacks for this triple. Every libcall name is resolved by the link as a CBC method or a native symbol (`06-backend.md`) |
| `TargetLibraryInfo`, `SimplifyLibCalls` | no CBC gating in core; the native/bytecode classification is done by the link (`31-native-functions.md`) |
| `Triple::hasDefaultEmulatedTLS` | not extended; `-femulated-tls` is passed by the driver and `lld/CBC/CBCLink.cpp` sets `Options.EmulatedTLS = true` (`07-ir-passes.md`) |
| `TargetLoweringObjectFileImpl`, `AsmPrinter` EH handlers | §4.3, §4.4 |
| Jump tables, stack protector | per-function attributes `no-jump-tables` and no `ssp*` emitted by clang (`26-cbc-as-native-flavor.md`) |
| `ELF.h`, `Magic`, `Object`, `ObjectYAML` | no `EM_CBC`, no `file_magic` value, no `ObjectFile` subclass (§10) |
| `LangRef.md` | the two calling conventions are undocumented (§3) |

## 9. Touch points in clang and lld (list only)

* **clang** (`09-clang.md`): `include/clang/Basic/{Attr.td,AttrDocs.td,LangOptions.def,LangOptions.h,Diagnostic*Kinds.td,DiagnosticGroups.td}`, `include/clang/Options/Options.td`, `include/clang/Sema/Sema.h`, `include/clang/AST/CBCModeResolver.h`; `lib/AST/CBCModeResolver.cpp`; `lib/Basic/TargetInfo.cpp` (atomic widths); `lib/CodeGen/{BackendUtil,CodeGenModule,CodeGenFunction}.cpp` (module flag, per-function attributes); `lib/Driver/{Driver.cpp,ToolChains/CBC.cpp,ToolChains/Linux.cpp}` (the `-fcbc` link job comes from the Linux tool chain; there is no `CBCToolChain`); `lib/Frontend/{CompilerInvocation,InitPreprocessor}.cpp`; `lib/Parse/ParseDecl.cpp`; `lib/Sema/{SemaCBC,SemaChecking,SemaDecl,SemaDeclAttr,SemaExpr,SemaStmtAsm}.cpp`. Tests: `clang/test/CodeGen/cbc-*.c`, `Driver/cbc-*`, `Sema/cbc-*`, `Preprocessor/cbc-aarch64-no-neon.c`.
* **lld** (`24-lld-integration.md`, `25-cbc-native-libraries.md`): `lld/CBC/*` (`CBCLink`, `CBCGC`, `CBCNative`, `CBCPartition`, `CBCWrap`); `lld/ELF/{Driver.cpp,Driver.h,DriverUtils.cpp,Config.h,Options.td,CBCOptions.{h,cpp},InputFiles.cpp,SymbolTable.cpp,VersionScriptMatcher.h}` (the `--cbc` mode and its options, host-runtime library list, native archive classification, version-script matching shared with the CBC link); `lld/include/lld/{CBC/CBCLink.h,Common/DeferredNativeLink.h}`; `lld/test/ELF/cbc-*`.

## 10. `llvm-objdump` and the CBC disassembler

### 10.1 Current state

| Piece | State |
|---|---|
| Target registration `cbc` | `LLVMInitializeCBCDisassembler`, `CBCInstPrinter`, MC code emitter: registered; the installed `llvm-objdump --version` lists the `cbc` target (it links `AllTargetsDisassemblers`) |
| Encoder | `encodeCBCInst` (`lib/Target/CBC/MCTargetDesc/CBCEncoding.cpp`): a hand-written switch over the `CBC::` opcodes; the opcode constants in `CBCOpcodes.h` are generated from the engine's `isa_opcodes.h` by `cbc-engine/tools/gen_cbc_opcodes.py` |
| Decoder | `decodeCBCInst` (same file) decodes **only** `mov` (`0x15`), `movi` (`0x17`) and `ret` (`0x45` group, selector `0x11`); everything else returns false and `CBCDisassembler::getInstruction` answers `Fail` (`06-backend.md`) |
| `.td` | `CBCInstrInfo.td` has no encoding bits, formats or `TSFlags`; there is no `-gen-disassembler` |
| Object layer | no `file_magic::cbc_object`, no `CBCObjectFile`, no `BinaryFormat/CBC.h`, no `EM_CBC`, no `ELFRelocs/CBC.def`, no ObjectYAML support |

Consequences:

| Command | Result |
|---|---|
| `llvm-objdump -d x.cbc`, `llvm-readobj x.cbc` | "The file was not recognized as a valid object file" (checked on the output of `llc -march=cbc -filetype=obj`); `--triple=cbc` does not help |
| `llvm-objdump -d product.so` | disassembles only the host `.text` (trampolines, the loader); the CBC image is data |
| `llvm-objdump -D product.so` | also decodes `.rodata` as host instructions: garbage over the image (by construction, not re-run) |
| `llvm-objdump -D --triple=cbc -j .rodata product.so` | the stub decoder over the whole container: mostly failures, because the header and the pool precede the code |

CBC reaches an ELF only as a **data blob**: `__cbc_blob`, a private constant in `.rodata` of the host ELF (`lld/CBC/CBCWrap.cpp`, `25-cbc-native-libraries.md`). The `e_machine` is the host's and must stay so (`ld.so` and the trampolines need it); `Triple::cbc` maps to `EM_X86_64`/`EM_AARCH64` in `lld/ELF/InputFiles.cpp`. The blob is not a raw instruction stream: a 65-byte header, a unified pool, per-method code blocks (a preamble, then `codeSize` bytes of bytecode, then exception, liveness and stack-pointer tables), the type index and offset arrays (`03-cbc-file-format.md`). A method's code is reachable only through its method definition in the pool. There are no CBC relocations in a linked image: method, field and string indices are baked into the operands, so symbolization is a table lookup.

### 10.2 What works today

* `cbc-engine/tools/dis` (target `disasm`; `disasm [--no-resolve] file.cbc`): the full disassembler with resolved names, types and region references, built from the engine's `src/cbc/isa_parser.cpp`, `isa_disasm.cpp` and `isa_opcodes.h`. It is the reference (oracle) for any LLVM-side decoder.
* `cbc-engine/tools/extract_cbc.py product -o x.cbc`: pulls the image out of a wrap ELF (the blob is `CBC\x01`-magic data with a 65-byte header).
* `llc -march=cbc -filetype=obj -cbc-print-instructions=<file>` lists methods, blocks and instructions (MIR opcodes with encoded sizes, before final displacement patching), `llc -S` prints a debugging listing without branches (`06-backend.md`), and the link map `-Map=<f>.cbc` lists the image (`25-cbc-native-libraries.md`).

### 10.3 Options for `llvm-objdump -d`

Two different products have to be told apart. They do not share the ELF machine-type path.

| Option | Work | Result | Cost (estimate) |
|---|---|---|---|
| **0. Keep the engine tools** | nothing; document `extract_cbc.py` + `disasm` | works today, full decoder, no LLVM dependency | none |
| **1. Complete `decodeCBCInst`** | port the engine parser into the decoder (or a format switch); unknown bytes must return `Fail` with a sensible `Size` (never abort); add the missing opcodes to `CBCInstrInfo.td` so `CBCInstPrinter` has names; tests under `test/MC/Disassembler/CBC` comparing with the engine's `isa_disasm` | needed by every option below; alone it enables `llvm-mc --disassemble` on raw method bytes | the engine side is ~1250 lines (`isa_parser.cpp`) plus a 221-line opcode table; several days |
| **2. `CBCObjectFile` for bare `.cbc`** | `file_magic::cbc_object` on `CBC\x01` (`BinaryFormat/Magic.h`, `lib/BinaryFormat/Magic.cpp`); `include/llvm/BinaryFormat/CBC.h` (magic, 65-byte header size, tags); `include/llvm/Object/CBCObjectFile.h`, `lib/Object/CBCObjectFile.cpp`: a read-only `ObjectFile`, one `isText()` section per method named `<Type>.<method>`, symbols at method starts, contents = bytecode only, `getArch() → Triple::cbc`, no relocations; dispatch in `lib/Object/ObjectFile.cpp` and `Binary.cpp`; CMake | `llvm-objdump -d x.cbc`, `llvm-nm x.cbc`; precedent `WasmObjectFile`/`DXContainer` (custom `ObjectFile`, not `EM_*`); optionally `tools/llvm-objdump/CBCDump.cpp` for a header dump | needs option 1 and a parser of the pool down to code blocks (the code-block preamble is ULEB/u8 fields: slot counts, masks, `codeSize`); about a week |
| **3. CBC inside a wrap ELF** | on top of option 2: find `__cbc_blob` (or a `PROGBITS` slice beginning with `CBC\x01`) in `llvm-objdump` or the `Object` layer, parse it with the same reader and disassemble the method bodies with the CBC target (not the host one); a complete dump shows host `.text` and CBC methods | `llvm-objdump -d product.so` shows both ISAs | small once option 2 exists; must not set `SHF_EXECINSTR` on the blob |
| **4. Listing from the writer** | `CBCFileWriter` already knows every `MCInst`; extend `-cbc-print-instructions` (or add `--cbc-emit-listing`) to print final bytes and resolved targets | no decoder needed for compiler-produced images; useless for third-party images | small; does not help objdump of linked products |
| **5. `EM_CBC` relocatable objects** | `10-linker-and-runtime.md` Appendix A (`EM_CBC`, `CBC.def`, `CBCELFObjectWriter`, ObjectYAML, lld stops mapping `Triple::cbc` to the host machine); raw bytecode in `SHF_EXECINSTR` sections, without the header and the code-block prefixes | closest analogue is BPF (`EM_*`, executable `.text`, complete decoder) | postponed with phase 2; do **not** retarget wrap DSOs to `EM_CBC` (breaks `ld.so` and the trampolines) |

Minimal useful product: options 1 + 2 (+ 3 for shipped products). SPIR-V is the warning example: it has a magic and a target but `createBinary` rejects it, so registering the target is not enough.

Optional quality on top: `CBCInstPrinter` with an object context that symbolizes `@mref(N)` / `@image` operands; `CBCMCInstrAnalysis` for branch targets within a method; tests `test/tools/llvm-objdump/CBC/`.

### 10.4 Decoder pitfalls

1. **Bytecode is not at section offset 0** of the blob (§10.1).
2. **Variable length**: fixed nibbles plus ULEB/SLEB tails; the decoder must report the exact `Size` (`02-isa-encoding.md`). On failure skip one byte (or implement `suggestBytesToSkip`).
3. **Grouped opcodes**: `RegSymGroup` (`0x44`) and `RegGroup` (`0x45`), the float groups and the memory ops use a second nibble or selector to choose `ret`, `alloca`, `call.indirect`, ...
4. **Split immediates** (`lo4` in the nibble byte plus `sleb << 4`) and the **`WidePrefix` (`0x13`)** that widens the *following* instruction.
5. **Whole file in one MC section**: the asm printer emits the entire image into one text section (§4.1), so an objdump-side reader must slice methods itself (options 2 and 3); only phase 2 would put methods into separate sections.
6. **Two ISAs in one DSO**: a complete product dump interleaves host and CBC code.

### 10.5 Can TableGen generate the decoder?

Not with stock `-gen-disassembler`. `FixedLenDecoderEmitter` assumes a fixed-width bit pattern in `Inst{...}`, a size known before decoding and bitfield operands; CBC has variable length, split immediates, group opcodes and a prefix, and `CBCInstrInfo.td` has no `Inst` bits at all (`Size = 1`, no `TSFlags`; the encoding lives in the `encodeCBCInst` switch). `DisassemblerEmitter.cpp` special-cases WebAssembly for the same reason. What can be automated:

| Approach | What it gives | Remaining hand-written code |
|---|---|---|
| Format class + `TSFlags` (`FmtRR`, `FmtMovImm`, `FmtRegGrp`, ...) in `CBCInstrInfo.td` | opcode, format and operand metadata shared by encoder and decoder; adding `ADD64rr` means declaring its format once | about 15 per-format parsers and printers |
| Wasm-style custom emitter (`CBCDisassemblerEmitter`) | byte/selector → `CBC::Opcode` plus operand descriptors (`NibbleReg`, `SplitSlebImm`, `U16`, ...) | LEB and nibble merge, wide prefix, group dispatch; worth it only after formats exist in `.td` |
| Generate tables from the engine (script, as `gen_cbc_opcodes.py` already does for the opcode names) | decode tables from `isa_opcodes.h`/`isa_parser.cpp`, the single source of truth, without fighting the bit-pattern model | the decode loop |

Recommendation: port `isa_parser.cpp` into a format-driven `decodeCBCInst` first (option 1), add formats and `TSFlags` to the `.td` so that encoder and decoder share one format enum, and consider a custom emitter last. TableGen can keep opcode, format and operand metadata in sync; it cannot replace the LEB/nibble/group decode loop as it does for RISC-V or AArch64.

## 11. Open items and potential improvements

* **Unused calling-convention IDs** `CBC_Native` and `CBC_Entry` (§3): remove them (and the two keywords) from `CallingConv.h`, the lexer/parser and the writer, or give them a user; either way document in `LangRef.md`. Small.
* **lit gating**: add `lit.local.cfg` to `llvm/test/CodeGen/CBC` (`config.unsupported` when `CBC` is not in `config.root.targets`) so builds without the experimental target skip the tests instead of failing. Trivial.
* **Triple unit tests**: `unittests/TargetParser/TripleTest.cpp` has no case for `cbc_x86_64`/`cbc_aarch64` parsing, normalization, object format, pointer width and data layout. Small.
* **x86-64 `ExpandVariadics` lit test** (register-save-area layout, `initializeVaList`, aggregates): only the AArch64 flavour has one (§5.4). Small.
* **Private triples**: `Triple::cbc` could be dropped entirely if the `llc -mtriple=cbc_*` tests used `-march=cbc` with host triples and `ExpandVariadics` relied only on the module flag; it would remove the `Triple.cpp`/`TargetDataLayout.cpp` footprint and the exhaustive-switch cases in clang. Not done because the private spellings are harmless and keep the tests short.
* **`llvm-objdump` support** (§10.3): full `decodeCBCInst` (option 1) and `CBCObjectFile` (option 2), then wrap ELF slicing (option 3); formats and `TSFlags` in the `.td` (§10.5). Until then `cbc-engine/tools/dis` and `extract_cbc.py` are the tools.
* **Phase 2** (`EM_CBC` objects, `10-linker-and-runtime.md` Appendix A): postponed; nothing of it exists in the LLVM tree.
* **`LangRef.md`** and `docs/` have no CBC text (calling conventions, the `"CBC"` module flag); only needed if CBC is ever proposed upstream.
