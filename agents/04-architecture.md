# 04 — Mapping C and C++ onto CBC

This document fixes the semantics: how every C/C++ concept is represented on CBC, running on the engine with the accepted changes (`13-engine-changes.md`, E1–E14). It specifies the **mapping rules** (frames, globals, function pointers, calls, variadics, atomics, exceptions, startup, TLS, floating point) and the feature matrix. The components that implement each rule are specified elsewhere and are only pointed to: the backend (`06-backend.md`), the IR passes (`07-ir-passes.md`), the engine contract (`13-engine-changes.md`), the runtime and startup (`10-linker-and-runtime.md`). It does not specify encodings (`02-isa-encoding.md`), the file format (`03-cbc-file-format.md`) or the link (`24-lld-integration.md`).

Related: `01-cbc-platform-facts.md` (what the engine gives the target), `06-backend.md`, `07-ir-passes.md`, `08-exceptions-and-sjlj.md`, `09-clang.md`, `10-linker-and-runtime.md`, `13-engine-changes.md`, `25-cbc-native-libraries.md`, `26-cbc-as-native-flavor.md`.

## 1. Goals and non-goals

**Goals**

* Compile ISO C17 and C++17 (C++20 where it needs no new runtime support) programs, including libc++ and libc++abi, to a `.cbc` image that runs on the engine.
* Call the host's native C library and other native libraries directly with the host ABI, and let native code call CBC functions (callbacks, `pthread_create`, exported functions).
* Correctness first, then interpretation cost (instruction count).

**Non-goals (and why)**

* Inline assembly and target intrinsics in bytecode: the bytecode ISA has no such thing. The function that contains them is compiled to host code instead (`31-native-functions.md`); it is not an error unless `-fcbc-fallback=error`.
* SIMD intrinsics in bytecode (`immintrin.h`, `arm_neon.h`): there are no vector registers. A function that uses them is native. Generic vector types (`__attribute__((vector_size))`) work through scalarization in bytecode.
* Bytecode arithmetic on `long double` (x87 or binary128), `__float128`, `_Float16`: the ISA has `f32`/`f64` only (§15). Functions that compute with them are native.
* Asynchronous entry into CBC code (a signal handler written in CBC, §14).
* Exceptions crossing native frames (§12).
* Debug info with line numbers: the engine has no line tables.
* Separate code generation (one object per translation unit, linked later): postponed (§3).

## 2. Flavours and data layout

The user-facing selection is the host triple plus `-fcbc` (`26-cbc-as-native-flavor.md`); there is no `cbc_*` triple. A *flavour* is the host ABI that the bytecode mirrors. Two are implemented:

| Flavour | Triple | Runs on | Notes |
|---|---|---|---|
| x86-64 Linux | `x86_64-unknown-linux-gnu` | engine for x86-64 Linux | SysV ABI; products are host PIE executables or shared objects |
| AArch64 Android | `aarch64-linux-android<API>` | engine for AArch64 (Android) | AAPCS64; products are shared objects; NDK sysroot |

Everything flavour-specific in the toolchain (argument and callee-saved registers, `sret` register, tail register, `va_list`, `char` signedness, `long double`, stub stride, BTI) is tabulated in `26-cbc-as-native-flavor.md`. AArch64 Apple and OpenHarmony targets are not planned.

**Data layout and type model are the host's**: struct layout, `sizeof`, alignment, `va_list`, `max_align_t` come from the host clang `TargetInfo`, so the same headers and the same native libraries work. The CBC backend has no data layout of its own and clang's host `ABIInfo` is unmodified (`26 §2`, `09 §3.1`). `long double` is the host's type, not `double` (§15).

A `.cbc` built for one flavour must not run on the other: the image records no flavour; `__cbc_check_host()` (crt, run first by `__cbc_lib_start`) compares `uname().machine` with `x86_64` or `aarch64` according to the flavour the crt was built for and exits with status 127 on a mismatch (`10 §4.1`). The product's host ELF has the host's machine type, so a wrong-flavour product does not load in the first place.

## 3. Compilation model

```
.c/.cpp ──clang -fcbc -c──▶ .o (LLVM bitcode, host triple, module flag "CBC")
                               │
   crt-cbc.bc, compiler-rt builtins, libc++, libc++abi (bitcode archives)
                               │
                               ▼
                       ld.lld --cbc  (24-lld-integration.md)
     link bitcode, dead-code elimination, internalization, ICF,
     partition into bytecode part C and native part N (31-native-functions.md),
     LTO pipelines, CBC whole-program IR passes (07-ir-passes.md),
     CBC code generation (in process), wrap (25-cbc-native-libraries.md)
                               │
                               ▼
        host ELF (shared object or PIE) with the .cbc image embedded
```

Whole-program code generation is required because these are global decisions:

* the data image layout (§6);
* which callees are CBC functions, which are native symbols (a declaration that survives the link and resolves against a native library or the native part of the product), and which functions are compiled to host code;
* the method and field reference pools (one per image);
* the set of functions that need a stub in the host ELF (address-taken or exported, §7).

`clang -c` always produces bitcode; every build links bitcode and generates code once, at link time. **Separate code generation (phase 2)** with relocatable CBC objects and per-object data images is postponed indefinitely; its design is kept in `10 §Appendix A`.

## 4. Memory model

* One flat address space; pointers are 64-bit integers held in integer registers. Integer ↔ pointer casts are no-ops.
* Every load and store is a raw access (`LoadRawMemory`/`StoreRawMemory`: base register + displacement). No GC barriers, no GC references, no typed field access; the GC maps of C/C++ code are empty (`13-engine-changes.md` §4.1, E13). A displacement is folded into the instruction only when it lies in `[0, UINT32_MAX]` (`cbcSelectAddr`, `06 §4.5`); the engine truncates offsets to 32 bits.
* Heap memory comes from native `malloc`; the Cangjie GC heap is never used by C/C++ code.
* Unaligned accesses work on both hosts. `volatile` accesses are ordinary accesses (the interpreter performs exactly one access per instruction).
* A load or store through a register that holds 0 aborts the process (`FATAL` in the engine's `LoadRec`/`StoreRec`, `01 §12` Q6): acceptable for undefined behaviour.
* A pointer may designate: native heap/static/stack memory, the data image (§6), the current frame's untyped memory block (§5.2), a live dynamic `alloca` (§5.4), blobs loaded by `initstr`. A frame address is valid until that frame returns.

## 5. Frame memory and the shadow stack

Fiber and thread stacks do not move (`01 §7`). A local whose size is known when the frame is built therefore needs no side stack: its address is an offset from the frame and is stable until the frame returns. The shadow stack exists only for allocations whose size is not known then (`alloca`, VLAs), and the engine owns it completely. Engine side: `13-engine-changes.md` §5 (E8).

No register is reserved for a stack pointer: `IR13` is callee-saved (`06 §3`), nothing in the calling convention is a shadow-stack pointer, the crt maps no shadow stack, and there is no prologue or epilogue code in a CBC function (`06 §7`).

### 5.1 Two regions in the frame

| Memory | Size known | Where | Addressed by |
|---|---|---|---|
| Outgoing stack arguments, register spills | yes, 8-byte slots | untyped slots `0 .. untypedSlotCount-1` | `ld.u` / `st.u` |
| Static allocas, byval copies, sret buffers, variadic buffers, `va_list` | yes, bytes | untyped memory block | `lea.frame` + raw load/store |
| Dynamic `alloca`, VLAs | no | shadow stack | `alloca` instruction |

Spills stay in slots (`ld.u`/`st.u` is shorter than materializing an address, and a spill is never address-taken). Outgoing arguments stay in slots `0 .. k-1` because a native callee sees those bytes at the host stack pointer (`01 §3.2`, `13-engine-changes.md` §4.1). More than 65 535 slots is a fatal compile error (the slot operand is 16 bits).

### 5.2 The untyped memory block

The method code carries two fields (`03 §8.1`): `untypedMemSize`, the byte length of the block (a multiple of 16, 0 when the function has no static addressable locals) and `usesAlloca` (1 when the method contains `alloca`, `stacksave` or `stackrestore`). When `untypedMemSize > 0` the engine places the block after the untyped slots at the next 16-byte boundary and zeroes it with the rest of the frame; with size 0 it inserts neither the block nor the pad.

`lea.frame Rd, disp` (`02 §4.8`) computes `Rd = untypedMemBase + disp`, `0 ≤ disp < untypedMemSize` (a violation is `FATAL` at rewrite). The result may be stored, passed to native code and kept across calls; it dangles when the frame returns, which is the C rule.

The compiler lays objects out like an ordinary backend: each object at its alignment, the block size rounded up to 16 (`CBCFrameLowering`, `06 §7`; guard `llvm/test/CodeGen/CBC/frame-mem.ll`), the block base 16-byte aligned. A local whose alignment exceeds 16 is enlarged by `align - 1` bytes and aligned at the use: `aligned = (lea.frame(off) + align - 1) & ~(align - 1)`.

The engine zeroes the whole frame on entry, so a large static array is zeroed on every call. That is defined (C leaves the bytes uninitialized) and a real cost: a multi-megabyte local is multi-megabyte of stack plus a zero loop. The 65 535-slot limit does not apply to the block. The engine's frame size is a `u32`. **The AsmPrinter casts the frame size to `uint32_t` without checking** (`CBCAsmPrinter.cpp`): a larger frame is silently truncated (open item, §18).

`__builtin_frame_address` is the constant 0 (`ISD::FRAMEADDR` custom lowering).

### 5.3 Dynamic `alloca`: the runtime shadow stack

`alloca Rd, Rsize, align` asks the engine for `Rsize` bytes aligned to `align` (a power of two from 16 to 4096; the backend uses log 4 for any alignment up to 16). The engine bump-allocates downward from a per-thread cursor kept beside the fiber control block, not in a CBC register and not in the FCB that CBC code writes (`ThreadState`, `13-engine-changes.md` §5 (E8) "Shadow stack").

* The cursor starts empty. The first `alloca` maps a segment: a `PROT_NONE` guard page and 64 KiB usable (`MAP_PRIVATE | MAP_ANONYMOUS`). A request that does not fit maps a new segment, usable size `max(64 KiB, 2 × previous, request)` rounded up to 64 KiB, and the cursor moves to it; the previous segment stays mapped and its pointers stay valid. A request the engine cannot satisfy (mmap failure, more than 1 GiB) is a fatal "shadow stack overflow".
* `stacksave Rd` returns the cursor as an integer token (0 when empty). `stackrestore Rs` frees everything allocated after the token: same segment: set the pointer; older segment: unmap every newer segment; token 0: unmap everything; token equal to the current pointer: no-op; any other token: fatal.
* `alloca` of size 0 returns the current aligned pointer without moving it.
* These instructions are not state points; growth uses `mmap`, never the Cangjie allocator.

VLAs lower to `stacksave` at the start of the scope, `alloca`, and `stackrestore` at the end. A function-scoped `alloca` has no `stackrestore` in the bytecode; §5.4 frees it.

### 5.4 Freeing on return and on unwind

For a method with `usesAlloca = 1` the frame setup (after the frame is zeroed, before the first bytecode) stores the current cursor into an 8-byte engine-private slot of the frame, which bytecode cannot address.

* **Normal return**: the return path restores that cursor, then pops the frame. The caller's cursor is what it was when the callee was entered.
* **Exceptional unwind**: `.Lunwind_top_frame` does the same before it pops a frame, so each popped frame frees its own allocations. The handler frame is not popped, so its slot is left alone and its `alloca` pointers still work. A landing pad does not reload anything.
* A method with `usesAlloca = 0` has no slot; an `alloca`, `stacksave` or `stackrestore` in it is `FATAL` at rewrite. The compiler sets the bit whenever it emits any of the three.

Restoring the entry cursor is idempotent with a `stackrestore` the bytecode already did. `setjmp`/`longjmp` is the one case where the entry cursor is too old, because the `setjmp` frame is not popped:

```c
void f(int n) {
  int *a = alloca(n);          // freed by the engine when f returns or is unwound
  for (int i = 0; i < n; i++) {
    char vla[i + 1];           // stacksave / alloca / stackrestore around the iteration
    use(vla);
  }
}
```

`CBCLowerSjLj` emits `stacksave` at the `setjmp`, stores the token in the `jmp_buf`, and the sjlj landing pad emits `stackrestore` of it after the unwinder has restored every popped frame (`08 §8`). A function that calls `setjmp` therefore has `usesAlloca = 1` even without an `alloca`. An ordinary C++ landing pad emits no `stackrestore`; cleanups that already had one in the IR (end of a VLA scope on the exceptional path) keep it.

### 5.5 Fiber control block

The engine allocates one FCB per fiber or per OS thread that enters CBC (`calloc`, 64 bytes, magic header, never moved) and stores the pointer in the thread state. `ld.fcb Rd` loads it; it is a run-time load because methods are rewritten once and shared. The layout and the fields CBC code writes (EH state, libc++abi's `__cxa_eh_globals`) are `08 §2`; the crt's `struct __cbc_fcb` must match `libcxxabi/src/cbc_exception_storage.cpp`. The shadow cursor is a second engine-private field, so a store through the FCB pointer cannot move it. `__cbc_fcb()` (declared by the crt) is selected to `ld.fcb` (compiler-known callees, `06-backend.md`).

`__cbc_lib_start` begins with `__cbc_fcb()`: besides initializing the FCB it is a probe, so that an engine without `ld.fcb` aborts while the entry method is rewritten, before any user code runs (`13-engine-changes.md` §5).

## 6. Global data: the data image

### 6.1 Layout

At link time, after LTO, `CBCLowerGlobals` (`07 §3`) lays out every remaining global variable definition of the program (`.data`, `.rodata`, `.bss`, string literals, vtables, RTTI, emutls control blocks) into **one** contiguous byte image:

```
image (N bytes, N rounded up to 8, at least 8)
  [initialized: non-zero initializers] [zero-initialized]
```

Globals are sorted initialized-first, then by decreasing alignment, then decreasing size; each is placed at `max(ABI, explicit alignment)`. Each global `@g` becomes `image + off(g)`.

* The image is the static field `image` (type `FST(VARRAY(N/8, U64))`) of the `Data` type of the `.cbc` (`03-cbc-file-format.md`). The engine allocates the static zero-filled in a 16-byte-aligned bundle, so `.bss` costs nothing and the image base is 16-byte aligned (`01 §8`).
* Code takes the base with `lea.static` (selected from the pseudo callee `__cbc_image_base` as `LEA_IMAGE`, `06-backend.md`): a rewrite-time constant costing one literal. One base is materialized per function (rematerializable, so it costs no register pressure); `@g + c` is `base + off(g) + c`, folded into the displacement of raw loads and stores.
* **Alignment above 16 is not honoured.** A global aligned above 16 is placed at that alignment *within* the image, but the image base is only 16-byte aligned, so the address in memory is not guaranteed aligned. A base-pointer mode (image allocated with `aligned_alloc`, base kept in a static) is not implemented; it is an open item (§18, `07 §3.2`).
* A native variable (`extern int environ`, `stdout`) is not in the image (§8.2).

### 6.2 Initial contents

The initialized prefix is the blob `B`, a string-pool constant (`03 §3`). The method `__cbc_image_init` (generated by `CBCLowerGlobals`, called first by `__cbc_lib_start`) begins with a prologue written by the file writer that copies `B` into the image (`initstr`, then native `memcpy` to `lea.static`) and applies the pointer fix-ups (`07 §5.1`).

Pointer-valued initializers are decomposed into a target and an addend; three kinds are known only at load time:

| Kind | Points to | In `B` before fix-up | Applied by |
|---|---|---|---|
| `ImageAbs` | other data of the image (+ addend) | the image offset | the image address is added |
| `FnPtr` | a CBC function (vtable slots, handler tables), or a declared native function | 0 | the function's `ld.fnptr` value, i.e. its trampoline (§7.1) |
| `NativeData` | a native variable + addend | its addend | the native address (`ld.native` or `dlsym`) plus the addend |

Two mechanisms apply them (`07 §5`; the byte format of the chain word is in `03-cbc-file-format.md`): the **chain** (every pointer in an 8-byte-aligned slot that fits its limits is replaced in `B` by a word that encodes kind, target and the distance to the next chained slot, and the CBC helper `__cbc_apply_chain` walks it; no per-pointer table or code), and the **older paths** for the rest (blob `R` of 4-byte slot offsets for `ImageAbs`, applied by `__cbc_apply_image_relocs`; stores in the IR body of `__cbc_image_init` for the others, grouped in functions of at most 1 000 pointers because each `ld.fnptr` or out-of-range displacement costs one entry of the method's literal table, which holds 4 095). Unsupported initializer shapes (a function pointer with an addend, a `ptrtoint` difference) are fatal compile errors.

The descriptors that these pointers need are trampolines of the host ELF, which exist independently of the loading of the image; nothing is created at start-up (contrast with the retired descriptor-region design, `13-engine-changes.md` §4.1).

### 6.3 Constant data

Constants are part of the image (writable memory). Writes to `const` objects are undefined behaviour in C, so read-only protection is not needed. String literals are merged by LLVM before layout; `CBCLowerGlobals` additionally folds identical local `unnamed_addr` constants (`-mllvm -cbc-fold-constants`, default on; test `fold-constants.ll`).

### 6.4 Thread-local variables

A CBC image has no native TLS segment. `thread_local`/`_Thread_local` use LLVM emulated TLS (the driver passes `-femulated-tls`; the link sets `TargetOptions::EmulatedTLS`): each variable becomes an `__emutls_v.<name>` control block in the image, and `CBCStripThreadLocalAddress` turns every `llvm.threadlocal.address` into a call of `__emutls_get_address(&__emutls_v.<name>)`. That function is compiler-rt's `emutls.c`, compiled into the image: it keeps per-thread arrays behind a **pthread key**, so storage is per OS thread (not in the FCB: `__cbc_fcb::tls_blocks` is unused). Under `__CBC__` the array deallocation is delayed by one key-destructor round so that destructors of `thread_local` objects, which libc++abi's `__cxa_thread_atexit` fallback runs from another pthread key destructor, can still use `thread_local` storage. In the wrap, the image's copy of `__emutls_get_address` is hidden so that it does not interpose the host's libgcc one. `10 §2.2`, `14 §2.4`. Guards: `cbc-stdlib-tests/cxx/thread_local.cpp`, `cbc-stdlib-tests/cxx/threads.cpp`.

### 6.5 Separate compilation

One image per object and per COMDAT group, with `IMAGEOF` references and linker-synthesized initialization, is the phase-2 design: `10 §A.3` (design only). It is not implemented; every program has one image.

## 7. Function pointers

### 7.1 Representation

A function pointer is a 64-bit integer. Every pointee has exactly one value for the whole process, so equality, ordering, casts to `intptr_t`, storage in memory and `memcpy` of vtables behave as in native code.

| Pointee | Value | Materialized by | Called by |
|---|---|---|---|
| CBC function `f` | the address of `f`'s **trampoline**: an entry in the table of the product's host ELF (`.cbc.tramp`), a host code address that native code can call | `ld.fnptr Rd, @f` (E5): the engine resolves the name while rewriting and bakes the address as a 64-bit immediate | `call.c.indirect` (E6): the engine recognizes the address as a trampoline of a registered table and performs an interpreter-to-interpreter call (no native frame); native code that calls it enters the engine through `engine_cxx_c2i` |
| native function `n` of the host's libraries | its real address | `ld.fnptr Rd, @n` (resolved through the image's resolver), or `ld.native Rd, #i` for the product's own native part (E9) | `call.c.indirect`: native call |
| null | 0 | `IRZ` | `call.c.indirect` raises `NoneValueException`; a call through a null function pointer reports and aborts (`08 §5.3`) |

Properties:

* **One identity per function.** Every `ld.fnptr` of `f`, in any image of the process, yields the same trampoline address; there is no per-use descriptor and no budget (a table entry exists per exported or address-taken method; table size and start-up cost `25 §8`, `25 §7.1`).
* **Every address-taken function has a trampoline.** The file writer marks every method whose address is taken (including functions that only a data initializer names, which get the attribute `cbc-addr-taken`) as `EXPORTED`; a function without a trampoline whose address is requested fails at rewrite (`13-engine-changes.md` §4.2 (E5)).
* **Callable from native code.** Trampolines are real code, so `qsort`, `bsearch`, `pthread_create`, `pthread_key_create` destructors, `atexit`-style registrations of native libraries and callbacks into CBC libraries work (§7.3).
* **Even values.** Trampoline entries are 8- or 16-byte strided, so the Itanium C++ ABI member-function-pointer encoding (low bit set = virtual offset) works. (The table base alignment is not re-verified.)
* Native function pointers received from native code (`dlsym`, return values, fields of native structures) are native addresses and need no special handling.

### 7.2 Indirect calls

Every indirect call `call %fp(args)` reaches instruction selection unchanged (no IR rewriting, no dispatcher, no per-signature machinery) and is selected as an ordinary call with the target in a register:

```
  ; arguments in IR1.., FR0.., outgoing slots, exactly as for a direct call
  call.c.indirect IRt, stackWords        ; B6 [t:4][0:4] uleb(stackWords)
```

* The call uses the same register mask as every call (§9): the target may be a CBC function, so all volatile registers are clobbered.
* Engine: target 0 raises `NoneValueException`; a trampoline address (`Trampolines::Resolve`, lock-free range lookup) is an interpreter-to-interpreter call; anything else is a native call (`13-engine-changes.md` §4.3 (E6), §13).
* When the possible targets are known (whole-program devirtualization, `CalledValuePropagation`), LLVM turns the call into a direct one first.
* A call through a pointer of an incompatible function type behaves as in native code: the callee runs with whatever is in the argument registers. There is no detection.

### 7.3 Native code and function pointers

* Native function pointers flow freely: stored, passed to native code, called from CBC with `call.c.indirect`.
* **CBC function pointers passed to native code are legal.** `qsort`/`bsearch` comparators, `pthread_create` start routines, destructors of pthread keys, `std::function` thunks and similar work (`cbc-stdlib-tests/standalone/run.sh`, `abi-parity/run.sh`, `c/image-fixups.c`, `cxx/threads.cpp`). The mechanism is `25 §9` and `13-engine-changes.md` §4.1 (native → CBC: `engine_cxx_c2i`). Constraints: an exception must not leave the callback (§12); asynchronous entry from a signal handler is unsupported (§14).
* Taking the address of a native variadic function (`&printf`) yields the native address; an indirect call through it uses the host convention, so a `double` argument goes to a float register and the callee's `al` is set by the engine (§10.2).
* **Known limitation (miscompilation):** an *indirect* call to a function that is *defined in CBC and variadic* does not work, because `ExpandVariadics` rewrites the definition to take a buffer pointer (§10.1) while the indirect call site keeps the host variadic convention. Direct calls, native callees and `va_list` forwarding are unaffected. Open item, §18.

## 8. Native interoperability

### 8.1 Calls

A call to a function that has no CBC definition after the link, and that was not compiled to host code, is a **C call**: `call.c @name, stackWords` (`B7 uleb(nameOffset) uleb(stackWords)`). The backend places the arguments exactly where the host C ABI wants them (§9) and the engine moves nothing; the engine resolves `@name` while it rewrites the calling method:

| Resolved target | Run time |
|---|---|
| a definition of this image, or a trampoline of another loaded image | direct interpreter-to-interpreter call (no native frame) |
| a native address (from the host ELF's `DT_NEEDED` closure, or the product's native part) | native call: `engine_c_abi_adapter` loads every argument register, copies `stackWords` stack words, calls, stores `IR1, IR2, FR0, FR1` (AArch64 also `FR2, FR3`) |
| none | the method fails to rewrite: "unresolved C symbol '<name>'", reported when it is first executed |

A call to the product's own native part (native inputs, partitioned functions) is `ld.native #i` followed by `call.c.indirect` (`30-native-inputs-and-asm.md`). At most 4 095 bytes of outgoing stack arguments per call. Results in two registers (`__int128`, 16-byte structs, `div_t`/`ldiv_t`, `_Complex double`, AArch64 HFAs) come back correctly. The contract is `01 §3.5` and `13-engine-changes.md` §4.3 (E6).

### 8.2 Data

An external variable that is not defined by the program is native data. For the product's own native part it is `ld.native #i` (`__cbc_native_addr_<name>`, `07 §3`); for any other symbol of the host's libraries (`stdout`, `stderr`, `environ`, `optarg`, `timezone`, `__progname`) the helper `__cbc_dlsym_<name>` calls `dlsym(NULL, "name")` once and caches the address in an internal global. `errno` is `*__errno_location()`, a native call. A reference that no library resolves is an error of the host link or a run-time error, not of the CBC link.

### 8.3 What works, what does not

| Construct | Behaviour |
|---|---|
| any libc function called by name (stdio, strings, memory, time, files, sockets, locale, `dlopen`/`dlsym`, `getopt`, `iconv`, …) | a plain C call; no rewriting, renaming or rejection by function name |
| native variadic with floating-point arguments (`printf("%f")`) | plain C call; the engine sets `al` (§10.2) |
| two-register returns (`ldiv`, `lldiv`, `imaxdiv`, `__int128`, `_Complex double`) | work: `IR1, IR2`, `FR0, FR1` (§9) |
| `long double` and other types the bytecode cannot compute with in a prototype (`sinl`, `strtold`) | the host's type, passed by the host ABI; a *bytecode caller* that passes or returns such a type becomes native itself (`26 §3`, `31-native-functions.md`); there is no rename table |
| callback-taking functions (`qsort`, `bsearch`, `tsearch`, `ftw`, `pthread_create`, `pthread_once`, `call_once`, `fopencookie`, `dl_iterate_phdr`, …) | work: the CBC pointer is a trampoline (§7.3). An exception must not leave the callback |
| `pthread_atfork` | link error ("fork handlers are not N2C-attached", `lld/CBC/CBCLink.cpp`) |
| `signal`/`sigaction`/`sigset` with a CBC handler | not guarded and not diagnosed; asynchronous entry is unverified, treat as unsupported (§14). `SIG_DFL`/`SIG_IGN` work |
| exit handlers (`atexit`, `__cxa_atexit`, `__cxa_finalize`, `exit`) | defined in the CBC crt (`10 §3.2`); the CBC `exit` runs them and then `_exit`. `on_exit`, `at_quick_exit`, `quick_exit` are native and their handlers are not run by it |
| `setjmp`, `_setjmp`, `sigsetjmp` | lowered by the compiler; taking the address is an error (`08 §8.6`); `longjmp` is defined by the crt (`_longjmp`, `siglongjmp` have no CBC definition today, `10 §3.2`) |
| `getcontext`, `setcontext`, `makecontext`, `swapcontext`, `vfork` | operate on the native stack; unsupported, not diagnosed |
| `alloca` | the `alloca` instruction (§5.3) |
| unresolved C++ symbols (`_Z…`) | link error "native C++ symbol '…' is not supported on CBC": C++ comes from the CBC libc++, never from the host |
| an exception that reaches a native frame | fatal (§12) |

### 8.4 The libc strategy

Native glibc (bionic on Android) implements the C library: syscalls, stdio including `printf`/`scanf`, strings, memory, math, time, files, sockets. There is no CBC re-implementation layer and no compile-time rule table. CBC code defines only what must be CBC: the exit-handler family and `longjmp` in `crt-cbc` (`10 §3.2`), plus libc++/libc++abi/compiler-rt. The host's headers are used, with a few compat headers (`09 §5`). The reason there are no per-function rules is that the three historical problems are now properties of the ABI: two-register returns are in the contract, floating-point variadic arguments are handled by `al`, and callbacks are real host code. `10 §3.1` has the table and the consequences for test suites.

## 9. Calling convention

There is **one** convention: the host C ABI of the flavour, set up by LLVM itself. The tables are `CBCCallingConv.td` plus the custom handlers in `CBCISelLowering.cpp` (`06 §6`); the engine only passes registers and stack words through (`01 §3.5`, `01 §3`). It is used for calls between CBC functions and for calls to native functions alike, because the same IR must be correct whichever side the callee turns out to be (a function may be partitioned to host code, §8.1). Direct calls are `call.c @name`, indirect calls `call.c.indirect` (§7.2); there is no per-call convention choice and no separate native-call register mask. (The IR keywords `cbc_nativecc` / `CallingConv::CBC_Native` = 128 and `CBC_Entry` = 129 exist in the IR parser and printer but nothing in LLVM, clang or lld produces or consults them; every call is `CallingConv::C`. They are removable, §18.)

### 9.1 Registers and placement

| | x86-64 | AArch64 |
|---|---|---|
| integer/pointer arguments | `IR1..IR6` | `IR1..IR8` |
| float arguments | `FR0..FR7` | `FR0..FR7` |
| further arguments | caller's untyped slots `0, 1, …`, 8 bytes each; 16-byte-aligned values start at an even slot | same |
| `sret` pointer | first integer argument (`IR1`, shifts the others) | `IR9` |
| tail register (holds the caller's stack-argument area on entry) | `IR7` | `IR10` |
| results | `IR1, IR2`; `FR0, FR1` | `IR1, IR2`; `FR0..FR3` (HFAs of up to four members) |
| callee-saved | `IR8..IR13`, `FR8..FR15` | `IR11..IR13`, `FR8..FR15` |
| reserved | `IRZ`, `IRACC` | same |

* `IRACC` is written by the engine behind the compiler's back (the exception object at delivery; the stack-overflow check), so it is never allocated. `IRZ` is the zero register.
* There is one call-preserved mask per flavour: every call, native or not, clobbers all volatile registers including the tail register.
* A result that does not fit the result registers is demoted to a hidden `sret` pointer by LLVM's generic `CanLowerReturn`. A function whose only result is a float returns with `FRET`.
* Mixed `{i64, double}` uses `IR1` + `FR0` like SysV; `__int128` takes an aligned register pair or both halves on the stack (SysV: consecutive registers; AAPCS64: even/odd pair).
* Aggregates follow clang's host-ABI lowering (coerced to register-sized pieces, `byval` or indirect); the backend only places them: `byval` is copied word by word into consecutive slots, AAPCS64 composites arrive as arrays of scalars in consecutive registers of their class or as a block on the stack (`06 §6`, `09-clang.md`). Stack words are written before the argument registers are copied, so that no select-expansion block separates a register copy from the call (guard `cbc-stdlib-tests/c/call-stack-select.c`).
* An engine-side rule: a native call may have at most 4 095 bytes of outgoing stack arguments.
* Guards: `llvm/test/CodeGen/CBC/aggregates-x64.ll`, `aarch64-abi.ll`, `aarch64-aggregates.ll`, `ret-no-fill.ll`; `cbc-stdlib-tests/c/byval.c`, `c/abi.c`; `cbc-stdlib-tests/abi-parity` (about forty signatures in every direction between native code and CBC, both at `-O0` and `-O2`).

### 9.2 Incoming stack arguments

The callee copies the tail register into a virtual register once in its entry block and reads stack argument *k* as a raw load `[tail + 8k]`, because the tail register is overwritten on every call. The caller's frame does not move, so the pointer stays valid for the whole callee. A `byval` parameter is the address `tail + offset` itself: the incoming slots are the caller's outgoing slots, dead after the call, so the callee may modify them in place without a copy.

### 9.3 Entry

`__cbc_lib_start() -> i64` and `__cbc_entry() -> i64` (status in `IR1`) take no arguments; `main`'s arguments are produced by `__cbc_args` (§13).

### 9.4 Indirect calls

`call.c.indirect IRt, stackWords` (E6): the target is in any integer register other than `IRZ` and `IRACC`; arguments are placed as for a direct call; the register mask is the common one. Results are `IR1, IR2, FR0, FR1` whether the target is CBC or native, so a callee that returns two registers works either way. Variadic call sites: §10.

## 10. Variadic functions

### 10.1 Calls to CBC-defined variadic functions

`ExpandVariadics` (`llvm/lib/Transforms/IPO/ExpandVariadics.cpp`) runs in lowering mode with the CBC `VariadicABIInfo` (`05 §5`; one object per flavour, selected by the module flag `CBC` and the triple's architecture):

* Each **defined** variadic function `f(fixed..., ...)` becomes `f(fixed..., ptr %va)`. Declarations (native variadic callees) and indirect calls are ignored by the pass (`ignoreFunction`, `07 §2.3`).
* Each **direct** call site allocates a buffer in its untyped memory block (static `alloca`, alignment 16: the CBC stack is only 16-byte aligned, so claiming more would make SelectionDAG assume wrong low bits) and stores the variadic arguments in the layout the host `va_arg` expects, then passes its address:
  * x86-64: an image of the SysV register save area followed by the overflow area: GP slots at bytes 0–47 (8 each), FP slots at 48–175 (16 each), overflow arguments from byte 176; `va_start` in the callee sets `{gp_offset = 0, fp_offset = 48, overflow_arg_area = buf + 176, reg_save_area = buf}`. Aggregates are the in-memory image in the overflow area; structs above 16 bytes are passed indirectly.
  * AArch64: the layout of the AAPCS64 stack-argument area (8-byte slots, 16 for 16-byte-aligned types, composites above 16 bytes other than HFAs by reference); `va_list = {__stack = buf, __gr_top = null, __vr_top = null, __gr_offs = 0, __vr_offs = 0}`, so clang's inline `va_arg` always takes its on-stack path.
* Clang's host-ABI `va_arg` code then reads the buffer, `va_copy` is a plain struct copy, and the `va_list` can be passed to native `vprintf`, `vsnprintf`, `vsyslog` (`cbc-stdlib-tests/c/va-forward.c`, `c/snprintf.c`, `c/abi.c`; `llvm/test/Transforms/ExpandVariadics/cbc-aarch64.ll`).
* **Limitation**: because the definition no longer has the host variadic signature, an *indirect* call to it (a pointer to a CBC-defined variadic function, or native code calling such a function through its trampoline) passes the arguments in host variadic form and reads garbage. Not guarded by a test; the fix would be a host-convention wrapper for address-taken variadic definitions (§18).

### 10.2 Calls to native variadic functions

Plain host ABI, exactly as a native compiler emits them: integer and pointer arguments in `IR1..IR6`/`IR1..IR8`, floating-point arguments in `FR0..FR7`, the rest in the outgoing slots, which the native callee sees as its stack arguments. This holds for floating-point variadic arguments too (`printf("%d %f\n", i, d)`):

* SysV x86-64 requires `al` to hold an upper bound of the vector registers used; glibc's variadic prologues skip spilling `xmm0..xmm7` when it is zero. The engine's I2N adapter sets `al = 8` before every native call (E7, `13-engine-changes.md` §4.4; the count travels in the packed operand of the call thunk): 8 is a correct bound for every call and non-variadic callees ignore it, so no information about the callee is needed.
* AArch64 passes variadic arguments like named ones and has no equivalent (Apple's stack-only variadics are not a supported flavour).
* Consequently the compiler needs no `v*` redirection of `printf`-family calls.

## 11. Atomics

* Sizes 1, 2, 4, 8 bytes, any address: the instruction takes the pointer as its "object" and a field reference to `$cbc:A{8,16,32,64}.v` (offset 0) selects the width (`02 §4.11`). All operations are `seq_cst`, which satisfies every weaker ordering. `MaxAtomicSizeInBitsSupported` is 64 and clang's `MaxAtomicInlineWidth`/`PromoteWidth` are capped at 64 for `-fcbc`, so 16-byte atomics are `__atomic_*` libcalls (compiler-rt, lock-based) and `is_lock_free` is false for them.
* `cmpxchg`: the engine's `CAS` returns only a success flag. The pseudo `ATOMIC_CMP_SWAP_LOOP_<w>` is expanded to a strong compare-exchange:

```
loop:
  ok = CAS p, expected, new
  if ok: return {expected, true}
  cur = AtomicLoad p
  if cur != expected: return {cur, false}      ; compared under the width mask
  goto loop              ; value changed back between CAS and load: retry
```

* `atomicrmw` `xchg add sub and or xor` are direct instructions; `nand`, `min`, `max`, `umin`, `umax`, `fadd`, `fsub`, wrap variants are expanded to `cmpxchg` loops by `AtomicExpandPass` (`06 §4.4`, `07 §2.8`).
* `fence` (any ordering): `CBCLowerGlobals` rewrites it to `atomicrmw add 0` seq_cst on the dummy image word `__cbc_fence_word` (a sequentially consistent RMW is a full barrier on both hosts).
* Tests: `cbc-stdlib-tests/c/atomics.c`, GCC torture `pr122000`.

## 12. Exceptions and `setjmp`/`longjmp`

Summary; the design is `08-exceptions-and-sjlj.md`, the runtime pieces are in `10 §3.2` and `14 §3`.

* `__cxa_throw` → the crt's `_Unwind_RaiseException` stores the exception in the FCB (§5.5) and `__cbc_raise` executes `nullcheck IRZ`, which makes the engine unwind CBC frames. The engine's implicit thrower returns a distinct never-dereferenced token per exception kind; the payload lives in the FCB.
* Every `invoke` becomes a call covered by an exception region whose target is the landing pad (`CBCLowerEH`, `06 §9.5`). The unwinder has already freed the shadow allocations of every popped frame (§5.4). The landing pad fetches the pending exception (aborting with a diagnostic when it was not raised by the runtime, e.g. a call through null) and calls the CBC selector, which implements the Itanium matching rules against the landing pad's clause table and either returns the selector value or continues unwinding with a fresh marker.
* `setjmp`/`longjmp` use the same marker with a different payload (`CBCLowerSjLj`, `08 §8`).
* **Native frames are never between a throw and its handler.** Native code can now call CBC (§7.3), but an exception that would leave a callback (or leave `__cbc_main`/`__cbc_lib_start`) is fatal in the engine: "a CBC exception escaped to native code" (`engine_cxx_uncaught_exception`). The entry methods have no catch-all landing pad, so an uncaught C++ exception ends the process with that engine message, not with libc++abi's "terminate called after throwing…" text; `noexcept` functions still reach `std::terminate` through clang's terminate landing pads. A callback that may throw must catch.
* An engine-originated exception (null function pointer call, `NoneValueException`) is reported and aborts at the first landing pad that sees it (`08 §5.3`).
* Tests: `cbc-stdlib-tests/cxx/throw.cpp`, `unwind.cpp`, `rtti.cpp`, `catch_base.cpp`, `runtime_error.cpp`; `c/setjmp.c`, `c/setjmp-after-call.c`; GCC torture `setjmp` cases.

## 13. Startup and shutdown

Every product is a host ELF with the image embedded (`25-cbc-native-libraries.md`). `CBCSynthesizeEntry` (`07 §4`) renames the user's `main` to `__cbc_main` and emits two methods (`10 §4.1`):

| Method | Body |
|---|---|
| `__cbc_lib_start() -> i64` (trampoline 0, always) | `__cbc_fcb()` probe, `__cbc_check_host()`, `__cbc_image_init()` (when the module has data: copy of the blob, pointer fix-ups, §6.2), the `llvm.global_ctors` entries in ascending priority (stable) |
| `__cbc_entry() -> i64` (only if there is a `main`) | `__cbc_args` when `main` takes parameters, call of `__cbc_main`, `__cbc_exit_handlers()`, return of the status |

Who starts them: for a shared object the wrap's `__cbc_embed_load` is an `.init_array` entry that registers the image with the engine, binds it to the host's trampolines and runs `__cbc_lib_start`; for a PIE, `libcbc-main`'s `main` calls `__cbc_embed_load()` and then the trampoline of `__cbc_entry`, and returns its status to the C runtime (`10 §4.1`).

Rules:

* No libc initialization is needed: native libc initialized itself in the host process; the crt's exit-handler table is zero-initialized in the image.
* `argc`/`argv` are read from `/proc/self/cmdline` by `__cbc_args` (arguments up to the last `*.cbc`/`*.so` are dropped when an image was given to a loader), copied to the heap; `envp` and further parameters of `main` are null; `environ` is the native one (`10 §4.3`, truncation at 4 095 bytes).
* C++ static constructors and `__attribute__((constructor))` functions are `llvm.global_ctors` entries and run in `__cbc_lib_start` in priority order, after the image is initialized. C++ destructors are registered by the constructor code through `__cxa_atexit(dtor, obj, &__dso_handle)` and run by `__cbc_exit_handlers()` (`__cxa_finalize(&__dso_handle)` in reverse registration order, then `fflush(NULL)`) after `main` returns; the crt's `exit` runs the same handlers and then `_exit`. **`llvm.global_dtors` is erased: `__attribute__((destructor))` functions and `-fno-use-cxa-atexit` destructors never run** (open item, §18).
* An exception escaping `__cbc_main` is fatal in the engine (§12).
* Registry, `exit()` and interaction with native `atexit`: `10 §4.4`, `10 §5.3`.

## 14. Threads and signals

* Threads are **on**: libc++ and libc++abi are built with threads, `std::thread`, `std::mutex`, `std::condition_variable`, `std::call_once`, `pthread_*` and function-local-static guards are the real ones (`14 §8`, `14-libcxx.md`, `cbc-stdlib-tests/cxx/threads.cpp`). The pthread routines are native; a CBC start routine is a trampoline address (§7.1).
* Every OS thread that enters CBC gets its own thread block, FCB and shadow cursor from the engine on first entry (`13-engine-changes.md` §4.1); several native threads may be in CBC concurrently. The engine identifies the thread's stack range at first entry (cjthread stacks are supported); entry on an unknown stack (a signal alternate stack, `makecontext`) is fatal.
* Atomics (§11), emulated TLS (§6.4) and the FCB are thread-correct. A blocking native call is not a GC safepoint; this matters only to an application that also hosts a Cangjie runtime (`01 §5.2`).
* **Signals.** A CBC function installed as a signal handler receives a trampoline address, but running CBC code from an asynchronous signal context is unverified (the first entry of a thread is not async-signal-safe) and is unsupported; it is neither guarded nor diagnosed. `SIG_DFL`, `SIG_IGN` and signals whose default action applies behave natively. `pthread_atfork` is a link error (§8.3).

## 15. Floating point

* `float` and `double`: IEEE, round-to-nearest. No exceptions or rounding-mode control: `fenv.h` functions operate on native state the interpreter does not use (constrained-FP intrinsics are not honoured, not re-verified).
* `long double` is the **host's** type (x87 80-bit on x86-64, binary128 on Android AArch64), not `double`: `sizeof`, `LDBL_MANT_DIG`, `va_list` and mangling match every native library. Bytecode cannot compute with `x86_fp80`/`fp128`/`half`/`bfloat`: a function that does is compiled to host code (`cbcFunctionNeedsNative`, `llvm/lib/Target/CBC/CBCUnsupported.cpp`; `26 §3`, `31-native-functions.md`); globals, struct members, `sizeof` and declarations of such types are plain bytes and need nothing. `_Float16`/`__fp16` and `__float128` follow the same rule (`cbc-stdlib-tests/native/auto_fp.c`). `sinl` and `strtold` are ordinary native calls from native code.
* Native instructions: `+ - * /`, negation, `fabs`, `sqrt` (`FSQRT`), conversions among `i32/u32/i64/u64/f32/f64`. Everything else in `<math.h>` is a native libm call (`sin`, `cos`, `pow`, `fmod`, `fma`, `fmin`, `fmax`, rounding functions: `call.c @sin`); the ISA's `sin`/`cos` opcodes are not used. Division and conversions wider than 64 bits are expanded in IR (compiler-rt is linked as bitcode before instruction selection, so libcalls introduced by ISel could not be resolved). Details: `06 §4.1`, `06 §4.9` and `06-backend.md` (float codegen, integer division).
* `-fcbc-fallback=error` turns the host-code fallback into a link error with Sema warnings (`26 §2.5`).

## 16. Feature matrix

"Covered by" names the directory or test that exercises the feature: `llvm/test/CodeGen/CBC` (lit), `cbc-stdlib-tests/` (end to end, `run.sh` for x86-64, `run-android.sh` for the AArch64 device; the GCC C torture tests run at `-O0..-O3` under `run.sh`). A dash means no dedicated test.

| Feature | Status | Mechanism | Covered by |
|---|---|---|---|
| C17 core language | supported | — | `c/*.c`, GCC C torture (`gcc-c-torture`, `gcc.dg`) |
| VLAs, `alloca` | supported | `alloca`/`stacksave`/`stackrestore`; the engine frees on return and unwind (§5) | torture (`alloca-1` and others), `llvm/test/CodeGen/CBC/frame-mem.ll` |
| over-aligned locals (> 16) | supported (padding + re-alignment at the use) | §5.2 | `frame-mem.ll` |
| over-aligned globals (> 16) | **alignment not guaranteed** | §6.1 | — |
| `_Atomic`, `<stdatomic.h>`, `<atomic>` | supported; ≤ 8 bytes inline, 16 bytes through libcalls | §11 | `c/atomics.c`, torture `pr122000` |
| `thread_local`, `_Thread_local` | supported (emulated TLS, per OS thread) | §6.4 | `cxx/thread_local.cpp` |
| `std::thread`, `std::mutex`, `pthread_create`, `<threads.h>` | supported (threads on) | §14 | `cxx/threads.cpp` |
| `setjmp`/`longjmp`/`sigsetjmp` | supported (`_longjmp`, `siglongjmp` have no CBC definition) | §12 | `c/setjmp.c`, `c/setjmp-after-call.c`, torture |
| signal handlers written in CBC | unsupported (not diagnosed); `SIG_DFL`/`SIG_IGN` work | §14 | `native/auto_sig_main.c` (native handler) |
| callback-taking libc functions (`qsort`, `bsearch`, `tsearch`, `ftw`, `pthread_once`, …) | supported | §7.3 | `run.sh` (`qsort` case), `standalone/run.sh`, `c/image-fixups.c`, `abi-parity` |
| `pthread_atfork` | link error | §8.3 | — |
| `atexit`, `__cxa_atexit`, C++ static constructors and destructors | supported | §13 | `cxx/atexit.cpp`, `cxx/static_init.cpp`, `cxx/ctor-assoc-data.cpp` |
| `__attribute__((destructor))` | **never runs** | §13 | — |
| `__attribute__((constructor))` | supported | §13 | — |
| C++ exceptions, RTTI, `dynamic_cast` | supported | §12 | `cxx/throw.cpp`, `unwind.cpp`, `rtti.cpp`, `catch_base.cpp` |
| exception leaving a native callback, or `main` | fatal (engine message) | §12 | — |
| C++ virtual calls, member function pointers | supported | §7 (trampoline addresses, `call.c.indirect`) | every `cxx/*` test (libc++ vtables); member pointers: — |
| function pointers: casts, comparison, storage, tables in data | supported | §7.1, §6.2 | `c/image-fixups.c` |
| pointers to native functions | supported | §7.1 | `c/image-fixups.c` (native function pointer), `native/run.sh` |
| call through a null function pointer | reported and aborted | §7.2 | — |
| CBC function pointers called by native code | supported | §7.3 | `standalone/run.sh`, `abi-parity/run.sh` |
| `printf` and other native variadic functions with `double` arguments | supported | §10.2 | `c/snprintf.c`, `c/math.c`, `run.sh` |
| CBC-defined variadic functions, `va_list` forwarding to `vprintf` | supported (direct calls) | §10.1 | `c/va-forward.c`, `c/abi.c`, torture `stdarg`, `ExpandVariadics/cbc-aarch64.ll` |
| indirect call to a CBC-defined variadic function | **miscompiled** | §10.1 | — |
| `std::function`, lambdas, coroutines (C++20) | supported in principle (ordinary functions and heap frames); not specifically tested | plain C++ | — |
| `__int128` | supported in bytecode (register pairs, expanded division) and across native calls | §9 | `c/abi.c`, `abi-parity`, `aggregates-x64.ll` |
| two-register returns from native functions (`ldiv`, `_Complex double`, HFAs) | supported | §8.1, §9 | `abi-parity`, `c/divt.c`, torture complex |
| `long double`, `__float128`, `_Float16` | host type; the functions that compute with them are native | §15 | `native/auto_fp.c` |
| vector extensions (`vector_size`) | supported, scalarized | — | — |
| inline asm, SIMD intrinsics | the function is native (error with `-fcbc-fallback=error`) | `31-native-functions.md` | `native/auto_*.c` |
| separately compiled programs (phase 2) | postponed | §3, `10 §Appendix A` | — |
| AArch64 Android flavour | supported | §2 | `run-android.sh`, `abi-parity/run-android.sh`, `aarch64-abi.ll`, `aarch64-aggregates.ll` |
| debug info | file and method names only | — | — |
| sanitizers, `-fprofile-instr-generate` | untested: no sanitizer or profile runtime is built for CBC | — | — |
| `__builtin_trap` | calls native `abort` | generic expansion | — |
| `__builtin_frame_address` | constant 0 | §5.2 | — |

## 17. Performance model

* Cost ≈ number of RT instructions executed; interpretation is one to two orders of magnitude slower than native code (an order-of-magnitude estimate, not re-measured here; measured native-versus-bytecode ratios per function kind are in `31-native-functions.md`). Calls are expensive: the engine zeroes the frame, saves the registers named by the method's masks and rewrites the callee lazily on first call.
* Tuning consequences (`06-backend.md`): aggressive inlining, no vectorization, immediates that fit 12 signed bits, small frames (the whole frame including the untyped memory block is zeroed), devirtualization where possible, one data-image base per function.
* A call through a function pointer to a CBC function costs a direct call plus one range lookup (`Trampolines::Resolve`, linear over at most 64 registered tables). A call to a native function pointer is a native call.
* libc calls are native calls: `printf("%d %f", i, d)` is one native call with the arguments in `rdi`/`rsi`/`xmm0`; there is no CBC front-end and no `va_list` construction in between.
* A function that is a hot, call-poor kernel can be moved to host code with the per-function native choice (`31-native-functions.md`), which is the main lever beyond compiler tuning.

## 18. Open items and potential improvements

* **Base-pointer mode for globals aligned above 16** (§6.1): allocate the image with `aligned_alloc` and keep its base in a static, or round the image base up; today such globals are not guaranteed aligned in memory. Small, needed only if such globals appear in real code (`07 §3.2`).
* **Frame size check**: `CBCAsmPrinter` truncates the frame size to `uint32_t`; a frame of 4 GiB or more is silently wrong. A one-line `report_fatal_error` (§5.2).
* **Indirect calls to CBC-defined variadic functions** (§10.1): keep a host-convention wrapper for address-taken variadic definitions (the original name as an exported thin wrapper that builds the buffer, the `.valist` body internal), or turn indirect variadic calls into buffer calls when the target type is not a declaration. A small change in `ExpandVariadics` plus a test that calls through a pointer and from native code.
* **`llvm.global_dtors`** (§13): run its entries from `__cbc_exit_handlers` (or register them with `__cxa_atexit` in `__cbc_lib_start`) so that `__attribute__((destructor))` works.
* **`_longjmp`, `siglongjmp`, `__longjmp_chk`** have no CBC definition (§8.3, `10 §3.2`).
* **Uncaught exceptions**: an exception escaping `main` ends in the engine's fatal message, not in `std::terminate`. A catch-all landing pad in `__cbc_entry` that calls `std::terminate` would restore the standard diagnostic and `terminate_handler` semantics.
* **Asynchronous signal handlers in CBC**: either verify and document an async-signal-safe entry or diagnose a CBC function passed to `signal`/`sigaction` at link time (`10 §3.5`).
* **Unused calling-convention IDs** `CBC_Native` (`cbc_nativecc`) and `CBC_Entry` in `llvm/include/llvm/IR/CallingConv.h`, the IR lexer, parser and printer: remove (`05-llvm-core-changes.md`).
* **Untested features**: member function pointers, `std::function`, call through null, `vector_size` code, coroutines, sanitizers, profile instrumentation (each needs a small test under `cbc-stdlib-tests/c` or `cxx`; a sanitizer or profile runtime would need a CBC build of the compiler-rt library).
* **`__builtin_return_address`** and a real `__builtin_frame_address` have no mapping (the engine keeps no addressable return address); programs that unwind by hand (some profilers, `libunwind`-style stack walkers) are unsupported (not re-verified for `__builtin_return_address`).
* **Frame zeroing**: the engine zeroes the whole frame including the untyped block; large locals are expensive. An engine option to skip zeroing of the block (the compiler never relies on it) would help functions with big buffers (`13-engine-changes.md` §4.1).
