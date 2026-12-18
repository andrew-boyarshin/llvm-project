# 25 — Shared libraries and executables with an embedded `.cbc`: wrap, launcher, trampoline table, native→CBC calls

Specifies the products of a CBC link (`ld.lld --cbc`, `clang -fcbc`): a host ELF shared object or PIE executable that carries the finished CBC image, the code in `lld/CBC/CBCWrap.cpp` that builds it, the engine API that loads and binds the image, the trampoline table through which native code enters CBC functions, and how CBC code calls other images. It does not specify the CBC link itself (`24-lld-integration.md`), the file format (`03-cbc-file-format.md`), the native part of a product (`30-native-inputs-and-asm.md`, `31-native-functions.md`, `34`) or the interpreter's side of a call (`cbc-engine/agents/c2_calls.md`, summary in `01-cbc-platform-facts.md`).

Related: `24-lld-integration.md` (the CBC link, options forwarded to the deferred link), `26-cbc-as-native-flavor.md` (host triple, `-fcbc`), `30-native-inputs-and-asm.md` and `31-native-functions.md` (native part of the product), `03-cbc-file-format.md` (`EXPORTED` flag, header, compact names), `07-ir-passes.md` (image init, function-pointer fix-ups), `39-cjmp-engine-size.md` (size of the table), `cbc-engine/agents/c2_calls.md` (engine design).

Paths are relative to `llvm-project-upstream` unless prefixed `cbc-engine/`.

## 1. Products

A CBC link never writes a bare `.cbc` file. The CBC bytes exist only in memory and travel inside a host-triple ELF. Both products are produced by the one `ld.lld --cbc` process that clang invokes; there is no separate wrap tool.

### 1.1 Product selection

`lld/ELF/Driver.cpp` (the `cbcMode` branch of `link`) chooses by the output name and `-shared`:

| Command | Product | How it runs |
|---|---|---|
| `ld.lld --cbc -shared -o libfoo.so` (also `-o *.so`; without `-shared` this warns once and implies it) | ELF DSO: trampoline table, host descriptor, CBC blob, `.init_array` loader (`emitSharedWrap`) | `dlopen` (or `DT_NEEDED`); the loader runs from `.init_array` |
| `ld.lld --cbc -o a.out` (any other name; requires a `main`) | host PIE with `libcbc-main` (`emitExecutableWrap`) | `./a.out` |
| `-o *.cbc` | error: standalone `.cbc` output is not supported | — |
| `-r`, `--lto-emit-llvm`, `-o *.bc`/`*.a`/`*.o`, `-dylib` | not products: `-r` is an error (`lld/ELF/CBCOptions.cpp`); the others are not implemented (§11, §15) | — |

* A link without `main` and without `-shared` is an error ("executable output requires a main function; use -shared for a library").
* Android (AArch64) products are shared libraries only: `clang` rejects a non-`-shared` link (`err_drv_cbc_android_shared_only`), and `libcbc-main.a` is built for x86-64 only (`llvm/tools/cbc-ld/CMakeLists.txt`, `build.sh`). `-static` and `-static-pie` are rejected by the driver; a CBC executable is always PIE.
* Debugging switches: `--cbc-emit=<file>` also writes the CBC image; `--cbc-print-exports` lists the functions that get a trampoline (`cbc-export: <name> default|hidden [address-taken]`); `--cbc-print-deferred-link` prints the argv of the deferred native link (§2.3); `-Map=<f>` writes the map of the native link and `<f>.cbc` for the image.
* `--cbc-host-only` (with `-shared`) emits the host ELF without the blob and without the loader: the application registers the CBC itself (§5.4).

### 1.2 Why `--cbc` itself produces ELF

The CBC program is not an ELF (no GOT, no `PT_LOAD` of bytecode, no host `ET_REL` mixed into the IR link), so the ELF `Writer` is never run on CBC IR (`24 §1.2`). What is native-linked is a small host wrapper object that contains the CBC bytes; that is ordinary native linking. Doing both in one `ld.lld --cbc` keeps clang's link job a short argv (§12) and avoids a second tool with its own option parsing and search-path policy.

`--cbc` is still what selects CBC mode; the output extension is only consulted after it is set (`24 §5.1`). There is no `--oformat=cbc`: `OUTPUT_FORMAT(elf64-x86-64)` inside linker scripts such as `libm.so` would collide with it.

## 2. The wrap pipeline

### 2.1 Stages

```
clang -fcbc [-shared] ...                      (§12)
   │
ld.lld --cbc -o <product> --crt crt-cbc.bc -L ... -l ...
   │  resolve inputs with the ELF machinery (bitcode, archives, scripts, shared libraries; 24 §3.1)
   │  no ELF LTO, no ELF Writer on CBC IR
   ▼
cbc::linkToMemory(CBCLinkRequest) -> CBCLinkResult        lld/CBC/CBCLink.cpp
   │  IR link, O2, GC, internalization, native partition (31), CBC codegen
   │  result: bytes, exports, natives, aotDeps, hasMain, stubsNeedBti, nativeForward, ...
   ▼
buildWrapModule: host-triple LLVM module                    lld/CBC/CBCWrap.cpp
   │  host TargetMachine, PIC, small code model -> one object (temp file)
   ▼
deferred native link                                        lld/Common/DeferredNativeLink.cpp
      DSO: re-enter ld.lld -shared on the wrap object + native inputs
      PIE: spawn the host clang -pie ... -lcbc-main
```

`linkToMemory` runs the CBC code generator with the module flags `cbc-wrap` and `cbc-whole-program` set (every product is a wrap). It requires that the image's first export is `__cbc_lib_start` ("CBC wrap requires __cbc_lib_start as export index 0"). The CBC codegen is `Reloc::Static` (the payload is relocation-free bytes, `24 §4.2`); the wrap is PIC.

The deferred link runs after the CBC `CommonLinkerContext` has been destroyed (`lld/Common/DriverDispatcher.cpp`); the wrap therefore never inherits scripts or shared-file state of the CBC link, and the native link is built from a fresh argv.

### 2.2 The wrap module

`buildWrapModule` creates an LLVM module for the host triple (derived from the CBC triple's subarch: `hostTripleFromCBC`) with:

| Symbol | Content |
|---|---|
| `.cbc.tramp` section (module asm), `__cbc_universal_c2i`, `__cbc_tramp_begin/_end` | the trampoline table (§7) |
| `__cbc_exported_handles` | internal `[N x ptr]`, written by the engine at bind time, read by the universal stub |
| `__cbc_host` (+ internal alias `__cbc_host.local`) | the 56-byte host descriptor (§4.2) |
| `__cbc_natives` | the product's native symbol table, `.data.rel.ro` (`34`; omitted when the image has none) |
| `__cbc_blob` | the CBC bytes, private constant, align 16 (omitted with `--cbc-host-only`) |
| `__cbc_embed_load` | hidden loader function (§5.3); a DSO also gets a pointer to it in `.init_array` |

On AArch64 the module carries `branch-target-enforcement` so that the ELF is marked BTI-guarded when everything else it is linked with is (§7.2). The `.init_array` entry is emitted directly as a global in section `.init_array`: host codegen of `llvm.global_ctors` into a bare object left an empty `.ctors` and no `DT_INIT_ARRAY`, so `dlopen` never ran the loader.

### 2.3 The deferred native link

DSO (`emitSharedWrap`), in this order: `ld.lld -shared -o <out> <wrap.o>`, the user's forwarded options (`24 §5.3`), `-u` for undefined symbols that no CBC code defines, the version script of the link (`24 §6`; `--undefined-version` is added), the generated native objects (`31`), native inputs in command-line order (`30 §6`), `-L` directories, then `-z nodelete --no-as-needed -lcbcengine -lm -ldl`, the image's `aotDeps` (by path when the shared library was given as a file, else `-l:<soname>` / `-l<stem>`), `-lc` (the wrap itself calls `abort` and `dprintf`; the NDK's default `--no-undefined` needs it) and, when native code exists, the host compiler-rt builtins (`--cbc-host-builtins`, or `clang --print-libgcc-file-name` of the sibling clang).

Executable (`emitExecutableWrap`): the same pieces, passed to the sibling `clang -pie` (so that crt1, the dynamic loader setup and libc come from the host toolchain) with `-lcbc-main` instead of `-lc`; the options go through `-Xlinker`. Without `--export-dynamic`, only `__cbc_host` and `__cbc_lib_start` are exported dynamically (the engine looks them up in the executable); with it, `-rdynamic` (`24 §5.5.4`).

Reasons for the flags:

* `--no-as-needed` plus the libraries of the `aotDeps`: the ELF itself references nothing from them, but the CBC's native symbols are looked up through the ELF's `DT_NEEDED` closure at run time (§5.1).
* `-z nodelete`: the trampoline table and the registered descriptor must never be unmapped.
* A BTI-enforcing loader needs the property note; see §7.2 for when it is present.

## 3. The image inside the wrap

The blob is the whole-program CBC of this link: one data image, one entry type and one data type (`$cbc.ex:Entry.<hash>`, `$cbc.ex:Data.<hash>`; the hash covers method names and code sizes, so two images in one process never resolve each other's members), the `aotDeps` token list, the native name list. The method definitions carry the flag `EXPORTED` for the trampoline candidates (§8.1). Header slot `mainTypeName` is the entry type when the image has a method named `main`, `-1` otherwise (`CBCFileWriter.cpp`); the engine's `foreignLibs` header slot is not read (`-1`).

`CBCSynthesizeEntry` (`llvm/lib/Target/CBC/CBCSynthesizeEntry.cpp`) always creates the two entry points of a wrap image:

| Function (image name) | Body | Exists |
|---|---|---|
| `__cbc_lib_start` | `__cbc_fcb()`, `__cbc_check_host()`, `__cbc_image_init` (static initialization of the data image, `07`/`19`), the sorted `llvm.global_ctors`; returns 0 | always; export 0 |
| `main` (IR name `__cbc_entry`; the user's `main` is renamed `__cbc_main`) | argument setup (`__cbc_args`, `10 §4.3`), call of `__cbc_main`, `__cbc_exit_handlers` | only when the link has a `main` |

* **Image initialization runs exactly once, in `__cbc_lib_start`.** The `main` method does not initialize again. Nothing guards `__cbc_lib_start` against a second call: the loader (§5.3) or the application (§5.4) calls it once per image, before any other export is entered.
* `__cbc_check_host` (crt) compares `uname().machine` with the flavour the crt was compiled for and `_exit(127)`s on a mismatch. `__cbc_fcb()` is the per-thread block accessor (`ld.fcb`).
* `main` is a default-visibility CBC definition, so it has a trampoline, but its ELF symbol is always hidden (§8.2); in a DSO nobody calls it. In a PIE the trampoline of `main` is named `__cbc_entry` (`elfStubName`), because the ELF `main` belongs to `libcbc-main`.
* Exit handlers: the crt keeps its own atexit table and `__dso_handle` per image (every image carries a copy of the crt). The table runs at the end of the `main` method and in the CBC `exit()`. The wrap emits no `.fini_array` entry, so the CBC atexit handlers and C++ static destructors of a **DSO** do not run when its native host exits through native `exit` (see §14).

## 4. The host ELF

### 4.1 Contents

The ELF contains no CBC code. It contains the blob (unless `--cbc-host-only`), the trampoline table, the handle array, the descriptor, the native table, the loader, the native part of the product (`31`) and its native inputs (`30`), and `DT_NEEDED` entries for `libcbcengine`, libm, libdl, libc, and every library the CBC's native symbols come from. The Cangjie runtime is neither linked nor needed: `libcbcengine.so` does not link it, and a CBC process does not load it unless the application hosts it (§9, `cbc-stdlib-tests/standalone/run.sh`). `CANGJIE_HOME` is still required at compile time because the clang driver takes `libcbcengine` from `$CANGJIE_HOME/tools/lib`.

### 4.2 Host descriptor

Exported data symbol `__cbc_host`, default visibility, 56 bytes without padding, the same layout on both architectures; the engine's twin is `RTSupport::Trampolines::HostDescriptor` (`cbc-engine/src/interpreter/trampolines.h`, `static_assert(sizeof == 56)`), the test `LayoutIsTheWrapsLayout` in `cbc-engine/test/ld_native_test.cpp` guards it.

| Offset | Field | Meaning |
|---|---|---|
| 0 | `uint32 magic` | `0x01484243`: bytes `C` `B` `H` and the host ABI version (1) |
| 4 | `uint32 stride` | bytes per trampoline, a power of two (16, or 8 on AArch64, §7.2) |
| 8 | `const void *trampolines` | `__cbc_tramp_begin` |
| 16 | `void *const *handles` | `__cbc_exported_handles` |
| 24 | `void *const *natives` | `__cbc_natives` (addresses of the product's own native symbols), or null |
| 32 | `uint32 count` | number of trampolines == number of exports of the image |
| 36 | `uint32 native_count` | entries of `natives` |
| 40 | `uint64 exports_hash` | FNV-1a over the ordered export names as the image stores them (each followed by NUL); 0 = unchecked |
| 48 | `uint64 natives_hash` | the same over the native names; 0 if none |

Bump the version byte of `magic` for any layout or semantics change; the engine refuses a descriptor with another magic.

## 5. Engine API and loading

### 5.1 API

The wrap uses these functions of `cbc-engine/include/cbc_engine.h` (`libcbcengine.so`); no Cangjie runtime function is involved.

| Function | Use |
|---|---|
| `engine_preset_in_host_library_resolver(CbcDlsym*, void *symbolLocation)` | resolver of a DSO: `dlsym` in the library that contains the given symbol (the DSO's own `__cbc_host.local`) and, through it, its `DT_NEEDED` closure |
| `engine_preset_in_executable_resolver(CbcDlsym*)` | resolver of a PIE (a PIE cannot be `dlopen`ed by path) |
| `engine_preset_in_library_resolver(CbcDlsym*, void *handle)` | resolver for a `dlopen` handle (remote CBC, §5.4) |
| `engine_add_cbc_buffer(const void *bytes, size_t size, CbcDlsym resolver)` | register a CBC held in memory; the caller keeps `bytes` alive for the life of the process; allowed at any time |
| `engine_load()` | bind: the first call loads the file inputs and every buffer added so far, each later call binds the buffers added since (file inputs and global options stay frozen). It executes no image code |

The resolver of a buffer replaces the old `foreignLibs` list: every native symbol the image calls (`call.c @name`, `ld.fnptr @name` of a foreign function) is looked up with it, so the dependencies of an image are exactly the `DT_NEEDED` closure of its host ELF (§2.3). An unresolved symbol is reported when the first method that references it is rewritten ("unresolved C symbol '<name>'"); `--no-undefined` / `-z defs` makes the link check this earlier (`24 §5.5.7`). `engine_load` also reads `CBCOPT` (and on Android the property `debug.cbc.opt`) once, because an ELF that carries its CBC has no launcher that passes options on.

`CbcStatus` values that concern images: `CBC_INCOMPATIBLE_HOST` (descriptor magic, export count, native count or either hash differs), `CBC_SYMBOL_NOT_FOUND` (the image has exports or natives but its resolver does not know `__cbc_host`), `CBC_TRAMPOLINES_EXHAUSTED` (more than 64 registered tables), `CBC_RESOLUTION_ERROR`.

### 5.2 Binding (`BindBuffer`, `cbc-engine/src/runtimesupport/impl/entrypoint.cpp`)

For every pending buffer:

1. The resolver is asked for `__cbc_host`. The image is added to the engine under a name derived from the file that contains the descriptor (`dladdr`, `realpath`; `<buffer#n>` without a descriptor), so `engine_set_main_cbc(<that path>)` can select it; the bytes are borrowed, not copied.
2. The exports are collected: the methods flagged `EXPORTED`, sorted by definition offset. The image's native name list is split from its NUL-separated string.
3. Checks against the descriptor: magic, `count`, `exports_hash`, `native_count`, `natives_hash`, `natives != null`. Any difference is `CBC_INCOMPATIBLE_HOST` with a message that names the counts. An image with neither exports nor natives needs no host.
4. The native table pointer is stored with the image (`ld.native #i` loads `natives[i]`, `34`).
5. For export *i*: acquire its function handle (`AcquireTagged`), set `fuh->nativePtr` to the address of trampoline *i*, store the handle in `handles[i]`.
6. Register the table (`RTSupport::Trampolines::Register`) so that addresses in it resolve to handles (§7.4).

The pairing is by order, not by name or offset, so a CBC that was relinked with the same exports in the same order pairs with an old host ELF. The hash is over the export names, not a build id: it is the compatibility test for exactly this case (the remote-update scenario, §5.4); a changed or reordered export set is refused instead of calling the wrong function.

### 5.3 Starting an image

Binding does not run image code. The **caller** runs `__cbc_lib_start`, which is trampoline 0 and a default-visibility symbol (found by `dlsym(host, "__cbc_lib_start")`):

* **Embedded CBC.** `__cbc_embed_load` (hidden, one per ELF; BTI-marked on AArch64 because `ld.so` calls it through `.init_array`): create the resolver (`ExeResolver` for the PIE, `HostResolver(__cbc_host.local)` for the DSO), `engine_add_cbc_buffer(__cbc_blob, size, resolver)`, `engine_load()`; a non-zero status prints "cbc: engine_load failed with status N: the CBC image does not match its host ELF …" to stderr and aborts (going on would call a trampoline the engine never bound); then call trampoline 0 through `__cbc_tramp_begin` (not by name, so another image's export of the same name can never interpose). A DSO's loader is an `.init_array` entry; the PIE's is called by `libcbc-main` (§6).
* **Remote CBC** (§5.4): the application, after `engine_load()`.

`__cbc_lib_start` stays out of `engine_load` for these reasons, which still constrain the design: it runs user code (C++ constructors) that may call the engine API, and `engine_load` runs under the engine's initialization lock; the order of several images is the caller's knowledge (A's constructors may call B's exports, so B must start first); the static initializers must run on the thread and stack the caller chose; "could not bind" (a status) stays distinct from "a constructor crashed". The cost is that a caller can forget it; the first export entered would then see uninitialized globals.

### 5.4 Remote CBC

`ld.lld --cbc -shared --cbc-host-only [--cbc-emit=<file>]` produces the host ELF without a blob and without the loader. The application ships the ELF, downloads (and verifies; integrity is its job) the CBC, and runs:

```c
void *host = dlopen("libapp_native.so", RTLD_NOW);       /* trampolines + DT_NEEDED closure */
CbcDlsym r;  engine_preset_in_library_resolver(&r, host);
engine_add_cbc_buffer(bytes, size, r);
engine_load();                                           /* binds only */
((void (*)(void))dlsym(host, "__cbc_lib_start"))();      /* static initialization */
int (*entry)(int) = dlsym(host, "app_entry");            /* a trampoline: a plain C function pointer */
```

An updated CBC is loaded next to the old one; there is no unload (trampoline ranges and handles stay) and no hot patching of a function inside an image. Scenario test: `cbc-stdlib-tests/standalone/main_remote.c`.

## 6. Launcher and program entry

Wrap products start themselves; no launcher is involved.

* **DSO:** the loader in `.init_array` registers, binds and starts the image during `dlopen` (or when the dynamic loader initializes it as a dependency). Its exports are then ordinary C functions (`dlsym`, direct calls). If the link had a `main`, the image has the `main` method but nobody calls it: its ELF symbol is hidden.
* **PIE:** `libcbc-main.a` (`llvm/tools/cbc-ld/crt/cbc-main.c`, compiled without `-fcbc` into `lib/cbc.<triple>/native/`) supplies the ELF `main`: `__cbc_embed_load(); return (int)__cbc_entry();`, where `__cbc_entry` is the wrap's trampoline of the image's `main` method (§3). The arguments are not passed: the CBC reads them from `/proc/self/cmdline` (`__cbc_args`, `10 §4.3`). The exit handlers run at the end of that method; `exit()` in CBC code runs them and calls `_exit`.
* **`tools/launcher`** of the engine (`cbc-engine/tools/launcher/launcher.c`) remains the runner of Cangjie programs and of `.cbc` files given to `engine_set_main_cbc`: it initializes the Cangjie runtime and interpreter and enters the main function through `RunCJTask`. It does not recognize ELF files and is not used for wrap products. A Cangjie application that contains C/C++ CBC uses the same calls as above (§9).

## 7. The trampoline table

One table per host ELF, in its own section `.cbc.tramp` (alloc, exec; aligned to the stride; padded with `0xcc`). Entry *i* is the native entry of export *i*. Why a table and not a per-export function: native code needs the address of a real machine-code entry for each CBC function it may call (`qsort` comparators, `pthread_create` routines, vtable entries called by native code, `dlsym`), and an entry must identify its export from its address alone so that "is this pointer a CBC function?" is a range check.

### 7.1 Format

x86-64 (always 16 bytes; `endbr64` first so the table works under CET):

```asm
  endbr64                      # 4 bytes
  leaq  0(%rip), %rax          # 7 bytes: rax = an address inside entry i
  jmp   __cbc_universal_c2i    # 5 bytes
```

AArch64, BTI-guarded product (16 bytes):

```asm
  bti   c                      # landing pad
  adr   x9, .                  # x9 = an address inside entry i
  b     __cbc_universal_c2i
  nop
```

AArch64 without BTI (8 bytes, §7.2): `adr x9, .` and `b __cbc_universal_c2i`.

`__cbc_universal_c2i` (hidden function, one per ELF; it needs no runtime stub and no engine symbol) turns the address into the index, loads the function handle that the engine stored, and jumps to the handle's C2I entry (`FuH + 8`, the `c2call` slot, `engine_cxx_c2i` for a C-kind method, §9):

```asm
# x86-64                                       # AArch64
endbr64                                        bti c
leaq __cbc_tramp_begin(%rip), %r11             adrp x10, __cbc_tramp_begin ; add x10, x10, :lo12:...
subq %r11, %rax                                sub  x9, x9, x10
shrq $4, %rax                                  lsr  x9, x9, #<log2 stride>
leaq __cbc_exported_handles(%rip), %r11        adrp x10, __cbc_exported_handles ; add ...
movq (%r11,%rax,8), %rax      # FuH            ldr  x9, [x10, x9, lsl #3]      # FuH
jmp  *8(%rax)                                  ldr  x16, [x9, #8] ; br x16
```

The argument registers are untouched; `r11`/`x10` are PLT-style scratch registers. The index is the offset divided by the stride with floor division, so the exact position of the address capture inside an entry does not matter. The final AArch64 jump must use `x16` or `x17`: BTI accepts `br x16/x17` at a `bti c` landing pad, while `br x10` would need `bti j` (observed on a device, `cbc-engine/agents/c2_calls.md` §6.3); `engine_cxx_c2i` therefore starts with `bti c` (`endbr64` on x86-64).

Symbols: `__cbc_tramp_begin` / `__cbc_tramp_end` (hidden); each export's ELF symbol is `__cbc_tramp_begin + stride * i`, type FUNC, size = stride, so backtraces and `dlsym` name the CBC function. Visibility is §8.2. The table is its own section so that `--icf` of the native link cannot merge entries. No CFI is emitted: the entries and the universal stub push nothing, so an unwinder sees a frameless leaf; this is an improvement over per-export stubs with frames but gives debuggers no CFI for the table (not verified with a debugger).

### 7.2 Stride and BTI

`bti c` is needed only if the product may be BTI-guarded; a `blr` to an unmarked entry on guarded pages faults. The link decides (`lld/CBC/CBCLink.cpp`, `CBCNative.cpp`):

* `analyzeNativeInputs` sets `unmarkedBTI` when an extracted native input lacks BTI marking (the link warns "CBC: native input … lacks BTI; the product will not be BTI-guarded").
* `stubsNeedBti = !unmarkedBTI || -z force-bti`. With no native input at all the answer stays "needs BTI": the wrap's own marking would make the product guarded.
* AArch64 and `!stubsNeedBti`: stride 8 (`.p2align 3`, two instructions, `lsr #3`). Otherwise stride 16 (x86-64 is always 16). The descriptor's `stride` field says which; the engine accepts any power of two (`trampolines.cpp`) and needs no change.

The rule is sound in one direction only: one unmarked input makes the product unguarded whatever else is linked, so 8-byte stubs are used exactly when the link cannot produce a guarded product. A 4-byte entry (`bl` alone) is not possible: `bl` overwrites the link register, which must reach the interpreter, and `mov x9, x30; bl` is again 8 bytes.

### 7.3 Pairing, order, and function pointers into the table

* Export order = ascending method-definition offset in the image = the order in which the writer emitted the `EXPORTED` methods; `__cbc_lib_start` is emitted first (index 0). The wrap sorts `CBCExport`s by `offset`; the engine sorts by the packed definition id; both give the writer's order.
* The hash in the descriptor is over the names as the **image** stores them (`imageName`, which with `--cbc-short-names` is the token of `40`), while the ELF symbol is the real name.
* A pointer to export *i* is `tramp_begin + stride * i` everywhere: `ld.fnptr`, `dlsym`, an address taken in native code, and the fixed-up function-pointer slots of the data image. The image init chain stores the export index and `__cbc_apply_chain` computes the address from the stubs of export 0 and of one reference export, so it works for any stride (`44`; `llvm/tools/cbc-ld/crt/crt-cbc.c`).

### 7.4 Resolving a pointer

`RTSupport::Trampolines::Resolve(address)` (`cbc-engine/src/interpreter/trampolines.cpp`): for each registered range, `off = address - begin; if (off < size) return (off & (stride-1)) ? nullptr : handles[off >> shift]`. A pointer into the middle of an entry misses. The registry is append-only (at most 64 ranges, i.e. images with exports; more is `CBC_TRAMPOLINES_EXHAUSTED` at load), published with a release store, read lock-free.

Users: `call.c.indirect` (`CALL_C_N`: a hit enters the target in the interpreter, a miss is a native call), and the rewriter's `ResolveCSymbol` for `call.c @name` and `ld.fnptr @name` (a hit in another image is interpreted, §10).

### 7.5 Size

Measured on the CJMP engine image of `39` (AArch64):

| Quantity | Value |
|---|---|
| `.cbc.tramp` with 16-byte stubs | 1 060 400 bytes = 66 275 stubs |
| with 8-byte stubs | 530 200 bytes (0.50 MiB); compressed the section is about 0.10 MiB either way, because the entries differ only in the branch offset |
| exports named in `.dynsym` | 2 315 |
| stubs that are `STV_HIDDEN` | 64 312: they exist for functions whose address is taken (vtable entries, callbacks, `std::function` targets, handler tables), not for exported names |
| definitions removed by `--gc-sections` | 96 132 (the GC works; the table is not a GC leftover) |

(Later links of the same program have 66 020 stubs.) The hidden stubs are hidden by the CBC stage (`Hidden = !defaultVis`), not by the final native link. Hence hidden visibility cannot shrink the table (§8.2); only fewer address-taken functions with stubs (§15, T2) or a smaller stub (§7.2) can.

### 7.6 Start-up cost

`BindBuffer` walks every export at load: one `AcquireTagged` (a function handle object) and one store into `__cbc_exported_handles[i]` (8 bytes each; 0.51 MiB of `.bss` for 66 275 exports, all written at every start), whether or not the function is ever called through its pointer. The cost of the walk alone has not been measured. For scale, the whole CJMP demo app on an arm64 phone starts in 633–655 ms as CBC against 298–325 ms native (`39 §12`), and the table's share is unknown. To attribute it, time `engine_load` before and after any change to the binding. Ideas are in §15 (lazy handles, generated stubs).

## 8. Which functions get stubs

### 8.1 Rule

The file writer marks a method `EXPORTED` (flag `0x8000`, `03`) when it is `__cbc_lib_start`, **or** has default visibility and non-local linkage, **or** has its address taken, **or** carries the attribute `cbc-export` (`CBCFileWriter.cpp`: `IsExport`; the flags come from `CBCAsmPrinter.cpp`). Every exported method gets one trampoline, whatever its signature: the universal entry passes all argument registers and the caller's stack arguments through, so varargs, `__int128`, aggregates and stack arguments need no special case.

* **Address taken** is `Function::hasAddressTaken()` or the attribute `cbc-addr-taken`, which `CBCLowerGlobals` sets on functions whose address is stored in the data image (the fix-up chain of `44`: nothing in the code names such a function any more, the attribute keeps its stub).
* **`cbc-export`** is set for functions that native code of the product references (`30`, `31`).
* Everything else is entered through its definition (`call.2i`/FuH) and has no native identity.

### 8.2 Visibility

* A stub's ELF symbol is hidden unless the method has default visibility; an address-taken function needs a stub but not a name (its address is a table entry, and exporting every virtual function by name would let a system library with a same-named symbol bind to the stub).
* Always hidden (`isAlwaysHiddenExport`): `main`, `__cbc_main`, `__cbc_entry`, replaceable `operator new`/`delete`, the Itanium exception ABI (`__cxa_*`, `__gxx_personality_v0`, `__dynamic_cast`; but not `__cxa_atexit`, `__cxa_finalize`, `__cxa_thread_atexit_impl`), the `std::` exception entry points (`terminate`, `uncaught_exception(s)`, `set_/get_terminate`, `__throw_*`, …) and `__emutls_get_address`. A default-visibility stub of these would interpose the host's libstdc++/libgcc/Cangjie-runtime symbols and be called by host code (observed: `ios_base::Init::~Init` → `uncaught_exception` → CBC stub → SEGV during ELF fini). `__cbc_lib_start` is deliberately default: the application of a remote CBC finds it with `dlsym`.
* The version script is applied before the garbage collection: a definition the script makes local becomes hidden in the composite module, so it is neither exported nor a GC root (`24 §6`). GC roots are the definitions that are still non-local and default-visibility afterwards, the runtime names and `-u` roots (`24 §7`). Address-taken functions are exported (given a stub) independently of visibility. The compile-time `-fvisibility=default` that a build may force matters only for a symbol the script lists but a component compiled with `-fvisibility=hidden` would hide; for every symbol the script does not list it has no effect on the image.
* The clang driver has **no** default `-fvisibility=hidden` for `-shared`: a shared library without version script or `-fvisibility=hidden` exports every external definition (`--cbc-print-exports` shows what). `-rdynamic` / `--export-dynamic`, `--dynamic-list`, `--exclude-libs`, `-Bsymbolic*` act as in `24 §5.5`.

### 8.3 One identity

A function has one address: its trampoline. The CBC code of the same image calls it directly (`call.c @name` resolves definitions of the image first, so no trampoline hop); a CBC `call.c.indirect` through a stored pointer hits `Resolve` and is interpreted-to-interpreted without a native frame; native code calling the same pointer enters the table. An address-taken function without a trampoline is a rewrite failure ("the address of '<f>' is taken but the function has no trampoline"): the flag in §8.1 is the invariant that prevents it. Native code that references a CBC function by name must see a stub (`31`, `31 §5.7`).

## 9. Native → CBC calls

Path of a call from native code to a CBC function (no Cangjie runtime stub, no attach):

```
native caller
  → trampoline i                    (host text, C ABI, all argument registers live)
    → __cbc_universal_c2i           (index → FuH from __cbc_exported_handles[i])
      → FuH->c2call = engine_cxx_c2i
        → interpreter, CBC method
```

`engine_cxx_c2i` (`cbc-engine/src/arch_os/*/trampolines.S`; design in `cbc-engine/agents/c2_calls.md` §7) saves the native callee-saved registers, allocates the `Ectype` on its own frame, sets `TLS_REG` to the thread's `CbcThread`, copies all argument registers and the caller's stack-argument pointer into the activation, runs the method, and returns the C-ABI result registers. Consequences that matter to users of a product:

* **Threads.** Any OS thread may call an export, including a `pthread_create` start routine that is a CBC function and native threads that never ran CBC. Each thread gets its own `CbcThread` (per-thread block with the `ld.fcb` block and the shadow-stack cursor) lazily at its first entry. The first entry also reads the thread's stack range; later entries only compare `sp` with it.
* **Stack.** An entry within 64 KiB of the stack border is a fatal "CBC stack overflow"; the practical minimum stack of a thread that runs CBC is about 128 KiB (the margin also covers the lazy rewrite of a callee and native callees such as `printf` that share the thread stack). Entering CBC on a stack outside the thread's own range (signal alternate stack, `makecontext`) is a fatal diagnostic unless `cbc.stack.foreign=<bytes>` is set.
* **Exceptions.** A C++ exception must not leave a callback: unwinding out of the first frame of an activation is the fatal "a CBC exception escaped to native code", the same as C++'s `std::terminate` at a `noexcept` boundary.
* **GC.** There is none in standalone mode. In a process that also hosts the Cangjie runtime, the kind of an activation is fixed by how it was entered (`engine_cxx_c2i` activations use no runtime service, and C code touches no managed object); `cbc-stdlib-tests/standalone/main_mixed.c` runs a CBC library from an OS thread and from a cjthread.
* **Callbacks into native libraries are legal.** `qsort`, `bsearch`, `pthread_create`, `atexit` and every other native function may be given a CBC function pointer: it is the trampoline address. There is no call-site check of function-pointer arguments. `pthread_atfork` is rejected by the link ("fork handlers are not N2C-attached").
* **Signals.** A handler written in CBC runs through the same entry, but the first entry of a thread is not async-signal-safe (it may allocate), so a handler on a thread that never entered CBC is unsupported (`c2_calls.md` §7.4, not re-verified); the link does not guard against it.

## 10. Cross-library calls

Each product is the whole-program CBC of its own link, so a call from library A to a function of library B is a call to an undefined symbol of A's image. At rewrite time the engine resolves the name through A's resolver (the `DT_NEEDED` closure of A's host ELF). If the address is a trampoline of a registered image (B's), the call becomes `CALL_C_I`, a direct interpreter-to-interpreter call without a native frame; anything else is a native call. Function pointers cross in both directions the same way (§8.3). Because `aotDeps` are `DT_NEEDED` entries, the native loader initializes B (and runs its loader) before A, so A's constructors may call B's exports. `cbc-stdlib-tests/standalone/main_cross.c` is a CBC executable that calls a CBC shared library and passes it a callback.

There is no cross-image inlining, GC or ICF. To optimize across libraries, link them as bitcode archives into one image at the final link (`24 §11`, `24 §4.2`) and wrap once.

## 11. LTO and packaging

CBC bytecode is opaque to host LTO. The products are finished ELF files; a wrapped DSO cannot be re-LTO'd by its consumers, and a wrap that already contains a blob cannot later drop methods. CBC-level LTO is the IR link of the CBC link itself (`24`). `--gc-sections` and `--icf` of the deferred native link apply to the native part only (`24 §5.5.6`); the trampoline table is in its own section so that they leave it alone.

Not implemented: a host-bitcode wrap (`.bc`, a static archive of one bitcode member, `-r`) that a later `clang -flto` could internalize and dead-strip, and Mach-O (`-dylib`, `ld64.lld --cbc`, `__mod_init_func`): the wrap's table is ELF module asm (`.cbc.tramp`, `@function`), and the engine/runtime have no Darwin CBC target. See §15.

## 12. Clang driver

`clang -fcbc` on the host triple (x86-64 Linux, AArch64 Android; `26`) uses `clang/lib/Driver/ToolChains/CBC.cpp` (`cbc::Linker::ConstructJob`), which builds one `ld.lld` command and does not call `gnutools::Linker` (no crt1, `-dynamic-linker`, `-lc`; the wrap's native link is run by lld itself):

```
ld.lld --cbc [-shared] -o <out> [--cbc-host-builtins=<NDK libclang_rt.builtins>] [--cbc-native-remarks] [--cbc-fallback=…] [--cbc-mode-list=…]
       --crt <lib>/cbc.<triple>/crt-cbc.bc --no-native-validation -u __emutls_get_address
       -L <lib>/cbc.<triple> -L <lib>/cbc.<triple>/native -L $CANGJIE_HOME/tools/lib -L $CANGJIE_HOME/runtime/lib/<flavour>
       <user -L, -z, -rdynamic→--export-dynamic, -s, -u> <inputs> -lc++ -lc++abi (or cbc_can_catch_stub.bc) libclang_rt.builtins.a
```

* The CBC `-L` directory comes first so that `-lc++` finds the bitcode libc++ before a host one; the `native` directory only serves the deferred PIE link (`libcbc-main.a`, never named on the `--cbc` argv, where `-l` would look for bitcode).
* `CANGJIE_HOME` is mandatory (`err_drv_cbc_missing_cangjie_home`): `libcbcengine.so` is found there.
* `-pie` is accepted, `-no-pie`, `-static`, `-static-pie` and a `-fuse-ld` other than lld are errors.
* The options that `ld.lld --cbc` must see and what happens to them: `24 §2`, `24 §2`.

## 13. Tests

| Test | What it checks |
|---|---|
| `lld/test/ELF/cbc-tramp-stride.s` (AArch64) | an unmarked native input gives 8-byte stubs, `lsr #3`, no `bti`, descriptor stride 8; `-z force-bti` gives 16-byte stubs with `bti c` and `lsr #4` |
| `lld/test/ELF/cbc-version-script.ll` | exports under version scripts (`--cbc-print-exports`) |
| `lld/test/ELF/cbc-options.ll` | forwarded options, `--cbc-print-deferred-link` (`-z nodelete`, `--no-as-needed`, …) |
| `lld/test/ELF/cbc-native-table.ll`, `cbc-native-input.s` | the product's native symbol table (`--cbc-print-natives`) and native inputs of the wrap |
| `llvm/test/CodeGen/CBC/image-chain.ll` | the function-pointer chain of the data image (`cbc-lower-globals`, `44`) |
| `cbc-stdlib-tests/standalone/run.sh` | embedded CBC library used by a native program (exports of several signatures, float, ten integer arguments, callbacks both ways, `qsort` with a CBC comparator, a CBC-started `pthread_create`, four native threads entering CBC at once, no Cangjie runtime mapped); remote CBC (`--cbc-host-only` + `engine_add_cbc_buffer`); CBC executable calling a CBC library; no runtime in a CBC executable; unresolved C symbol is named; CBC in a process that hosts the Cangjie runtime (OS thread and cjthread) |
| `cbc-stdlib-tests/abi-parity/run.sh`, `run-android.sh` | every call direction between native code and CBC for about forty signatures at `-O0` and `-O2`; the arm64 variant runs on a device |
| `cbc-stdlib-tests/run.sh`, `run-android.sh` | all examples and the GCC torture tests run as PIE wraps (x86-64) or shared libraries with a driver (Android) |
| `cbc-engine/test/trampolines_test.cpp`, `ld_native_test.cpp` | `Resolve` hits exactly entry starts, malformed descriptors are refused, two images have separate ranges; the host descriptor layout equals the wrap's |

Missing: a run of both strides under BTI enforcement (`qemu-aarch64` with BTI, or a device); a DSO test of atexit/destructor behaviour at host exit (§14); a test that a hidden address-taken function reached only through a vtable gets a stub and is callable from CBC.

## 14. Risks and limitations

| Risk / limitation | State |
|---|---|
| CBC atexit handlers and C++ static destructors of a DSO do not run when the native host exits (no `.fini_array`; the image's table runs only from the `main` method or CBC `exit()`) | open, §15 |
| A CBC image used with a host ELF of another toolchain version or a relinked table calls the wrong function | prevented: magic, counts and hashes are checked at bind, the loader aborts with a message |
| `Writer` state of the CBC link leaking into the native link | prevented: the native link is deferred until the CBC context is destroyed and gets a fresh argv |
| Default-visibility stubs interpose host libstdc++/libgcc/runtime symbols | prevented for the listed names (§8.2); any other default-visibility export of a name that a system library also defines will interpose it: hide it with a version script |
| Image start-up cost grows with the number of exports | §7.6, §15 |
| More than 64 images with exports in one process | `CBC_TRAMPOLINES_EXHAUSTED` at load; raise `MAX_RANGES` |
| A CBC library cannot be unloaded (`-z nodelete`, no engine unload) | by design |
| Signal handlers in CBC | §9 |
| iOS (W^X vs the engine's code heap) | not a target |

## 15. Open items and potential improvements

1. **Run exit handlers of a DSO at host exit.** Add a `.fini_array` entry (or `__cxa_atexit` registration of the image's `__cbc_exit_handlers`) in the wrap for `-shared` products, with the per-image `__dso_handle`; decide whether it must enter CBC after the engine's own teardown. Small, plus a test (§13).
2. **Lazy function handles.** Create the handle when `__cbc_universal_c2i` first reaches slot *i* (a null slot calls into the engine to fill it) or when `Resolve` first sees the address, instead of one `AcquireTagged` and store per export at every start. Removes the bind-time walk over 66 000 exports and most of their resident memory (`.bss` 0.5 MiB plus handle objects); the file does not change. An engine change; time `engine_load` before and after (`39 §12` has the app-level numbers: 633–655 ms against 298–325 ms native).
3. **Generate the stubs at load (`39 §13`, step 7).** The stubs are identical but for the branch offset, so the file could carry a zero-filled executable `NOBITS` section (saving 0.50 MiB raw, nothing compressed) that the engine fills in `BindBuffer` through an anonymous write-then-execute mapping; costs 0.50 MiB of resident memory that file-backed stubs cost only where touched. Not designed in detail.
4. **No stub for an address-taken function that native code cannot obtain (T2, research).** Most of the 64 000 address-taken stubs are vtable entries and handler tables. If the pointer never reaches native code it could be a token in a reserved unmapped range that `call.c.indirect` recognizes like the table range, removing the file bytes and the handle. Sound only with a conservative escape analysis on the whole composite module after O2 (a pointer passed to a declaration, stored into memory that reaches native code, or escaping through an exported function); a wrong answer is a crash, not a build error. Prototype first and count how many of the 64 000 are provably local; vtables of objects passed as `void*` to native code make the common case hard. `cbc-addr-taken` is the existing way to force a stub; T2 needs its opposite.
5. **BTI product decision.** Is any shipped configuration BTI-guarded (`-z force-bti`, all inputs marked)? If none is, the `bti c` path is only a safeguard. Run both strides under BTI enforcement (§13).
6. **CFI for the table and the universal stub** so that unwinders and debuggers see them as frameless (§7.1).
7. **A host-bitcode wrap product** (`.bc`, `.a`, `-r`) for consumers that LTO: per-export IR functions (module asm cannot be dead-stripped by LTO, which was the reason for function-level wrappers), the blob kept out of ThinLTO import (full LTO of the wrap is acceptable), lazy handle fill so that unused exports disappear completely. Only worth doing when a consumer needs it.
8. **Mach-O `-dylib`.** ELF-specific parts: the table section and asm syntax, `.init_array`, `DT_NEEDED`; the loader and descriptor are flavour-neutral. Needs `ld64.lld --cbc` and an engine/runtime for Darwin.
9. **Stale engine test.** `cbc-engine/test/native_shared_library_test.cpp` still describes "25b N2C stubs", is skipped unless `CBC_TEST_SHARED_LIB` is set and no script sets it; wire it to a built DSO or delete it (`standalone/run.sh` covers the same cases).
10. **Engine notes that no longer match the code**: `cbc-engine/agents/c2_calls.md` §6.3 says the stride is always 16 and §8.1 says `__cbc_lib_start` has a one-word guard; neither is true (§7.2, §3).
