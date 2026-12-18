# 10 — The CBC runtime: crt, builtins, libc strategy, startup, building the runtimes; postponed separate compilation

This document specifies the **runtime libraries that are linked into every CBC image** (the crt, the compiler-rt builtins, libc++/libc++abi), the **C library strategy** (native libc, what the CBC side defines itself), **startup, static initialization and shutdown**, the **build of the runtimes** and their packaging, and the debugging aids. The appendix keeps the postponed design for **separate code generation** (relocatable CBC objects, one data image per object), which is not implemented.

It does not specify the link itself (`ld.lld --cbc`: pipeline, options, GC, internalization; `24-lld-integration.md`), the wrap (host ELF with trampolines; `25-cbc-native-libraries.md`), the C2 call contract (`01-cbc-platform-facts.md`), or the libc++ port in detail (`14-libcxx.md`).

Related: `04-architecture.md` (§8 native interoperability, §13 startup), `07-ir-passes.md` (§2 entry synthesis, §3 data image), `08-exceptions-and-sjlj.md`, `14-libcxx.md`, `24-lld-integration.md`, `25-cbc-native-libraries.md`, `31-native-functions.md`, `07-ir-passes.md`.

## 1. Artifacts

`P` is the per-flavour directory name `cbc.<host triple>`: `cbc.x86_64-unknown-linux-gnu` and `cbc.aarch64-unknown-linux-android` (the Android API level is not part of it). `getTargetDirName` in `clang/lib/Driver/ToolChains/CBC.cpp` is the single definition; `cbc-env.sh` and `configure-runtimes.sh` repeat it.

| Artifact | Form | Source | Contents |
|---|---|---|---|
| `lib/P/crt-cbc.bc` | one bitcode module (not an archive) | `llvm/tools/cbc-ld/crt/crt-cbc.c` | entry helpers, image fix-ups, `argv`, the exit-handler family, the EH and `longjmp` runtime, the `_Unwind_*` entry points (§2.1) |
| `lib/P/cbc_can_catch_stub.bc` | bitcode | `crt/cbc_can_catch_stub.c` | non-C++ definition of `__cbc_can_catch` / `__cbc_matches_filter` (both return 0); the driver passes it **instead of** `-lc++ -lc++abi` when no C++ standard library is linked (`14-libcxx.md` §1.2) |
| `lib/clang/<ver>/lib/P/libclang_rt.builtins.a` | bitcode archive | `compiler-rt/lib/builtins` | generic C builtins: `i128` arithmetic, bit counts, `__atomic_*` libcalls, `emutls.c` (§2.2) |
| `lib/P/libc++.a`, `lib/P/libc++abi.a` | bitcode archives | `libcxx`, `libcxxabi` | the C++ standard library (§6.3) |
| `lib/P/native/libcbc-main.a` | **host object** archive (no `-fcbc`), x86-64 only | `crt/cbc-main.c` | `main()` of CBC PIE executables (§4.1). Android is shared-library only, so the flavour has none |
| `include/P/unwind.h`, `include/P/bits/floatn.h` | headers | `crt/unwind.h`, `crt/include/bits/floatn.h` | the `_Unwind_*` declarations that libc++abi needs; `floatn.h` only for the x86-64 flavour |

There is **no `cbc-ld`** (the link is `ld.lld --cbc`, `24-lld-integration.md`), **no libc overlay archive**, **no `libcbcunwind`**: a CBC executable or shared library is a host ELF that embeds the image and loads it into the engine (`libcbcengine.so` of the Cangjie SDK) itself (`25-cbc-native-libraries.md`; the engine's own launcher can still run a bare `.cbc` file, `25` §6, and `--cbc-emit=<file>` writes one). All CBC libraries are shipped as **bitcode** because code generation happens once, at link time; the host object `libcbc-main.a` is the one exception.

What the clang driver adds to the `ld.lld --cbc` command line (`CBC.cpp`): `--crt <prefix>/lib/P/crt-cbc.bc` (linked whole and first, `lld/ELF/Driver.cpp`), `-u __emutls_get_address` (the calls to it appear in code generation, after archive members were chosen), `--no-native-validation` (accepted and ignored), `-L lib/P`, `-L lib/P/native`, `-L $CANGJIE_HOME/tools/lib` and the Cangjie runtime directory for the flavour, then the user inputs, `-lc++ -lc++abi` (or the stub) and the builtins archive. `CANGJIE_HOME` must be set; without it the driver errors.

The crt is built by `llvm/tools/cbc-ld/CMakeLists.txt` (target `crt-cbc`, a dependency of `lld`): per flavour in `CBC_FLAVORS` (default: x86-64 Linux; the Android flavour needs `-DANDROID_NDK_ROOT` and `-DCBC_ANDROID_API`), `clang --target=<host> -fcbc -O2 -emit-llvm -c`. The directory name `cbc-ld` is historical: it holds only the crt sources.

## 2. The CBC runtime libraries

### 2.1 What `crt-cbc.bc` defines

| Group | Symbols | Notes |
|---|---|---|
| Host check, arguments | `__cbc_check_host`, `__cbc_args` | §4.2, §4.3 |
| Image fix-ups | `__cbc_apply_image_relocs(img, offs, n, base)`, `__cbc_apply_chain(img, first, tramp, ref, refIdx)` | data-image pointer relocations and the chain encoding of function-pointer slots (`07-ir-passes.md` §5.1, `07-ir-passes.md`) |
| Exit handlers | `exit`, `atexit`, `__cxa_atexit`, `__cxa_finalize`, `__cbc_exit_handlers`, `__dso_handle` (data) | §5 |
| GCC spellings | `__builtin_exit`, `__builtin_puts` | clang lowers neither; with `-Wno-implicit-function-declaration` the GCC torture tests call them as functions |
| EH runtime | `__cbc_raise`, `__cbc_eh_caught`, `__cbc_eh_landing`, `__cbc_eh_select`, `__cbc_eh_resume`, `__cbc_continue_unwinding`, `__cbc_sjlj_marker`, `_Unwind_RaiseException`, `_Unwind_Resume`, `_Unwind_Resume_or_Rethrow`, `_Unwind_DeleteException`, `__gxx_personality_v0`, `__gcc_personality_v0` | single-phase unwinding on top of the engine's exception mechanism (`08-exceptions-and-sjlj.md`, `14-libcxx.md` §3). The two personality functions only abort ("`CBCLowerEH` did not run"). The link clears `nounwind` on `__cbc_raise`, `__cbc_nullcheck` and the `_Unwind_*` raisers, because the crt is C and clang marks it `nounwind` |
| `setjmp`/`longjmp` | `__cbc_setjmp`, `__cbc_sjlj_test`, `__cbc_sjlj_value`, `longjmp` | marker-exception implementation (`08-exceptions-and-sjlj.md` §8.5). `setjmp`, `_setjmp`, `sigsetjmp`, `__sigsetjmp` have **no** definition: direct calls are lowered by `CBCLowerSjLj`, taking the address of one is a compile-time error (`08` §8.6) |

Defined by **nobody** in the crt, by design: `__cbc_fcb()` and `__cbc_nullcheck()`. Instruction selection replaces a call to them by `ld.fcb` and `nullcheck` (`CBCISelLowering.cpp`). `__cbc_can_catch` and `__cbc_matches_filter` are libc++abi's (`libcxxabi/src/cbc_eh_select.cpp`) or the stub's; `__cxa_get_globals` is libc++abi's (`cbc_exception_storage.cpp`).

`signal`/`sigaction` guards, `quick_exit`/`at_quick_exit`/`on_exit` and `__cxa_thread_atexit*` are **not** crt functions (§3.5).

### 2.2 Fiber control block and thread-local storage

* The **fiber control block** (FCB) is allocated by the engine when a fiber starts; `ld.fcb` returns it (`04-architecture.md` §5.5). The crt's `struct __cbc_fcb` (`magic`, the EH state `__cbc_eh`, `tls_blocks`, the 16-byte `cxa_globals`) must match the copy in `libcxxabi/src/cbc_exception_storage.cpp`. `__cxa_get_globals()` and `__cxa_get_globals_fast()` return `&__cbc_fcb()->cxa_globals`. (`tls_blocks` is no longer used: TLS is not kept in the FCB.)
* **`thread_local`**: a CBC image has no native TLS segment. The link sets `TargetOptions::EmulatedTLS`, so the generic `LowerEmuTLS` pass creates `__emutls_v.<name>` controls; `CBCStripThreadLocalAddress` (`CBCTargetMachine.cpp`) turns every `llvm.threadlocal.address` into `__emutls_get_address(&__emutls_v.<name>)`. The function is compiler-rt's `emutls.c`, compiled into the image: it keeps its per-thread arrays behind a `pthread` key, so the storage is per OS thread, and for `__CBC__` it delays the array deallocation by one key-destructor round so that libc++abi's `__cxa_thread_atexit` fallback (a key destructor as well, `cxa_thread_atexit.cpp`) can still use `thread_local` objects. In a wrap the image's copy is hidden (`isHostAbiInterposer`, `lld/CBC/CBCWrap.cpp`) so that it never interposes the host's libgcc one.

### 2.3 compiler-rt builtins

`compiler-rt/lib/builtins/CMakeLists.txt` defines a `cbc` architecture list: the generic C sources only (no assembly), without `gcc_personality_v0.c` (the crt owns the personality functions) and `enable_execute_stack.c` (it would `mprotect` a page executable). `emutls.c` stays (§2.2). `atomic.c` uses the lock table (`COMPILER_RT_LIBATOMIC_USE_PTHREAD=OFF`: a spin-lock table, not pthread mutexes). `__CBC__` guards: the x86 inline asm of `udivmodti4.c` and `COMPILER_RT_ALIAS` in `int_lib.h`. Builtins are linked as bitcode **before** instruction selection, so a libcall that instruction selection introduces afterwards cannot be resolved from them; the backend therefore expands division and conversions wider than 64 bits in IR (`06-backend.md`, `01` §3.5).

### 2.4 libc++ and libc++abi

Specified in `14-libcxx.md`: which libc++abi files are compiled, `cbc_eh_select.cpp` (type matching for the landing-pad selector, the logic of `08` §5.3), `cbc_exception_storage.cpp` (EH globals in the FCB), `cxa_thread_atexit.cpp` (compiled; the `__CBC__` branch uses the portable fallback because the image's `__dso_handle` is a slot of the data image, not an address inside a loaded ELF, and bionic's `__cxa_thread_atexit_impl` aborts on an unknown handle). The configuration is in §6.2.

### 2.5 `libcbc-main.a`

The host `main` of CBC PIE executables (`crt/cbc-main.c`, compiled without `-fcbc`): `__cbc_embed_load()` then `return __cbc_entry()`. The wrap of the executable defines both (§4.1). It reads no arguments: the CBC entry reads them itself (§4.3).

## 3. The C library strategy

### 3.1 Principle

* **Native libc implements the C library.** A libc function the program calls is the host's function, reached by a C call (`call.c`, `call.c.indirect`, `ld.fnptr` of a native symbol; `04-architecture.md` §8.1, `01-cbc-platform-facts.md` §5) with the host ABI set up by the backend. There is no overlay archive that shadows libc with CBC re-implementations, and **no compile-time rule table**: apart from the one `pthread_atfork` check (§3.5), nothing in the toolchain renames, expands or rejects calls by libc function name.
* **The exit-handler family is defined in the CBC image** (`exit`, `atexit`, `__cxa_atexit`, `__cxa_finalize`, `__dso_handle`, §5). C++ static destructors are registered by CBC code, are CBC functions, and must run at the end of the CBC entry; one process-wide table in the image does that without any native→CBC call.
* **Everything that used to need a per-function rule is a property of the ABI or of the per-function native choice:**

  | Problem | How it is handled |
  |---|---|
  | `long double` (x87 on x86-64, 128-bit on Android AArch64) | it is the host's type, not `double`. CBC bytecode cannot compute with it, so a function that does is compiled to host code (Level 2 fallback, `31-native-functions.md`; the predicate is `cbcFunctionNeedsNative` in `llvm/lib/Target/CBC/CBCUnsupported.cpp`). A bytecode call of a *declaration* whose signature contains fp80/fp128/half/vector makes the caller native too. `sinl`, `strtold`, `frexpl` are therefore plain native calls from native code |
  | results in two registers (`ldiv_t`, `lldiv_t`, `imaxdiv_t`, `_Complex double`, HFAs) | the C2 convention returns `IR1, IR2, FR0, FR1` (AArch64 also `FR2, FR3`); `div`, `ldiv`, `csqrt` are ordinary calls (`01` §3.5, `04` §9.1) |
  | floating-point arguments of native variadic functions (`printf("%f", d)`) | host ABI, set up by the backend (`04` §10.2) |
  | callbacks (`qsort`, `bsearch`, `pthread_create`) | function pointers of CBC code are callable host addresses (§3.4) |

### 3.2 Which libc-named symbols the CBC side defines

| Symbols | Library | Behaviour |
|---|---|---|
| `exit`, `atexit`, `__cxa_atexit`, `__cxa_finalize`, `__dso_handle` (data), `__builtin_exit` | `crt-cbc.bc` | §5.3. `exit(s)` runs `__cbc_exit_handlers()` and then **`_exit(s)`**; native `atexit` handlers and ELF destructors do not run |
| `longjmp` | `crt-cbc.bc` | marker exception (`08-exceptions-and-sjlj.md` §8.5). `_longjmp`, `siglongjmp`, `__longjmp_chk` have **no** CBC definition today (§9) |
| `setjmp`, `_setjmp`, `sigsetjmp`, `__sigsetjmp` | none | lowered by `CBCLowerSjLj`; taking the address is a compile-time error (`08` §8.6) |
| `__cxa_thread_atexit`, `__cxa_get_globals`, `__cxa_get_globals_fast`, `operator new/delete`, `__cxa_*`, personality, `std::terminate` and friends | libc++abi | `14-libcxx.md` |
| `__emutls_get_address`, `__atomic_*`, `__divti3`… | compiler-rt builtins | §2.3 |
| `__cbc_*` | `crt-cbc.bc` | runtime internals, not libc entry points (§2.1) |

**Visibility in the wrap.** The wrap exports a stub for every default-visibility function of the image that native code may call; names that would interpose a host definition used by the host's own libraries (`libstdc++`, `libcangjie-runtime`) are emitted hidden: replaceable `operator new/delete`, `__cxa_*` except `__cxa_atexit`, `__cxa_finalize` and `__cxa_thread_atexit_impl`, the personality functions, `__dynamic_cast`, the `std::terminate`/`uncaught_exception`/`set_new_handler`… family and `__emutls_get_address` (`lld/CBC/CBCWrap.cpp`: `isHostAbiInterposer`; `25-cbc-native-libraries.md`). The exit-handler family stays visible on purpose: the CBC crt owns it.

A program that **defines** a libc name itself (its own `qsort`, `strlcpy`) gets an ordinary CBC function; only references that resolve to native libraries are native calls.

### 3.3 Native symbols and the native table

A declaration that the link resolved against a native part of the product is marked `"cbc-native-slot"`; after the optimizer has decided which are still used, `CBCNativeTable` (`llvm/lib/Target/CBC/CBCNativeTable.cpp`) numbers them by name into `!cbc.natives`, and a use is `ld.native #i` instead of a by-name lookup (`30-native-inputs-and-asm.md`). A reference that resolves nowhere is an error of the host link, not of the CBC link (`--no-native-validation` is accepted and ignored). A reference to an unresolved C++ symbol (`_Z…`) is reported by the CBC link for every such symbol: `native C++ symbol '…' is not supported on CBC` (`lld/CBC/CBCLink.cpp`): C++ comes from the CBC libc++, never from the host's.

### 3.4 Callbacks and function pointers

A CBC function that is exported or has its address taken gets a stub in the host ELF's trampoline table, and `ld.fnptr` of it yields the **stub's address**, a real host function address (`25-cbc-native-libraries.md`; `07-ir-passes.md`). Native code that calls such a pointer enters the engine through the trampoline (attach of the OS thread, then a C2I call). So function pointers may be passed to native code freely: `qsort` and `bsearch` with a CBC comparator, `pthread_create` with a CBC start routine, `pthread_key_create` destructors (compiler-rt's `emutls.c` registers one), `atexit`-style registrations of native libraries. The end-to-end checks: the `qsort` case at the end of `cbc-stdlib-tests/run.sh`, `cxx/threads.cpp`, `cxx/thread_local.cpp`, and the native↔CBC matrix of `cbc-stdlib-tests/abi-parity/`.

What stays outside the contract is **asynchronous entry**: a signal handler written in CBC (§3.5). Exception unwinding across native frames and the GC walk through them are engine-side questions (`13-engine-changes.md` §7.6).

### 3.5 What remains unsupported

| Construct | Behaviour |
|---|---|
| `pthread_atfork` | link error `'pthread_atfork' is not supported on CBC: fork handlers are not N2C-attached` for every reference that survives dead-code elimination (`lld/CBC/CBCLink.cpp`) |
| `signal`/`sigaction`/`sigset` with a CBC function as handler | **not guarded and not diagnosed.** The call installs the stub address; running CBC code from an asynchronous signal context is not verified (engine side) and must be considered unsupported. `SIG_DFL`/`SIG_IGN` work as in a native program. See §9 |
| `getcontext`, `setcontext`, `makecontext`, `swapcontext`, `vfork` | operate on the native stack and control flow; not diagnosed, unsupported |
| `quick_exit`, `at_quick_exit`, `on_exit` | native functions with their own lists; their handlers are not run by the crt's `exit` (§5.4) |
| `_longjmp`, `siglongjmp`, `__longjmp_chk` | no CBC definition (§3.2, §9) |

### 3.6 Consequences for programs and test suites

* Everything that does not need asynchronous entry works natively and unchanged: stdio, strings, memory, time, files, sockets, `dlopen`/`dlsym` (a native function pointer from `dlsym` is called through `call.c.indirect`), locale, `getopt`, `hsearch`, `iconv`, sorting and searching with callbacks.
* C++ is built on libc++/libc++abi as CBC code with threads on (§6.2): `std::sort`, `std::thread`, `std::mutex`, `thread_local` and static destructors all work (`cbc-stdlib-tests/cxx/`).
* The end-to-end harness (`cbc-stdlib-tests/run.sh`, §6.4) compiles and runs every example and the GCC C torture tests at `-O0..-O3`; tests that cannot pass on CBC are listed in `torture_excluded` (sources kept, not run) and, for Android, in `android/torture-expected-failures.txt`.

## 4. Startup and shutdown

### 4.1 Product kinds and who starts what

Every product is a host ELF with the CBC image embedded (`25-cbc-native-libraries.md`; module flag `cbc-wrap`, set by the link for every product). `CBCSynthesizeEntry` (`llvm/lib/Target/CBC/CBCSynthesizeEntry.cpp`) renames the user's `main` to `__cbc_main` and emits:

| Function | Emitted | Body |
|---|---|---|
| `__cbc_lib_start` | always (wrap) | `__cbc_fcb()` probe, `__cbc_check_host()`, `__cbc_image_init()` (when the module has data), the `llvm.global_ctors` entries in priority order (§5.2). Trampoline 0 of the image |
| `__cbc_entry` | only when the program has `main` | `__cbc_args` when `main` takes arguments, the call of `__cbc_main`, `__cbc_exit_handlers()`, return of the status as `i64`. Image init and constructors are **not** repeated here |

Without the `cbc-wrap` flag (only `llc` tests produce that), one `__cbc_entry` does everything in one function: the probes, image init, constructors, `main`, handlers.

Who calls them:

* **Host PIE executable**: the wrap's `__cbc_embed_load()` registers the image with the engine (`engine_add_cbc_buffer`), binds it to the trampolines of the executable (`engine_load`; a mismatch prints `cbc: engine_load failed with status …` and aborts), and calls `__cbc_lib_start` through trampoline 0. `libcbc-main.a`'s `main` calls `__cbc_embed_load()` and then the trampoline of the CBC entry (`__cbc_entry`) and returns its status to the C runtime.
* **Shared library** (DSO; the only form on Android): `__cbc_embed_load` is an `.init_array` entry of the wrap and runs `__cbc_lib_start` at `dlopen`. A DSO without `main` has no entry. (`25-cbc-native-libraries.md`; the application of a remote CBC finds `__cbc_lib_start` with `dlsym`, `lld/CBC/CBCWrap.cpp`.)

The `__cbc_fcb()` call at the start of `__cbc_lib_start` (`ld.fcb`) is a probe as well as the FCB initialization: an engine that does not implement `ld.fcb` stops while the entry method is rewritten, not later (`13-engine-changes.md`, E8).

### 4.2 Startup helpers (crt)

| Function | Implementation |
|---|---|
| `__cbc_check_host()` | `uname`; compare `machine` with `"x86_64"` or `"aarch64"` according to the flavour the crt was compiled for; mismatch → `_exit(127)` |
| `__cbc_apply_image_relocs(img, offs, n, base)` | `for (i < n) *(u64 *)(img + offs[i]) += base;` (`base == img` for the single program image) |
| `__cbc_apply_chain(img, first, tramp, ref, refIdx)` | walks the chain of function-pointer slots of the image and stores either an image address or the address of export stub `i` (stride derived from two known stub addresses): `07-ir-passes.md` |
| `__cbc_args(&argv)` | §4.3 |
| `__cbc_exit_handlers()` | `__cxa_finalize(&__dso_handle)`, then `fflush(NULL)` (§5.3) |

### 4.3 Program arguments

The host executable's own `argv` is not passed to the CBC entry. `__cbc_args` (crt) reads `/proc/self/cmdline` with native `open`/`read` (at most 4095 bytes), splits it at NULs, and: if an argument ends in `.cbc` or `.so` (an image given to a launcher or a loader), drops everything up to and including the last such argument; otherwise (a host PIE) keeps the whole command line. Every argument is copied to the heap (`malloc`), the vector is NUL-terminated, and `argc` is the number kept. `environ` is the native one. Accepted `main` shapes: `main()`, `main(argc)`, `main(argc, argv)`, `main(argc, argv, envp…)` (further parameters get null). A command line longer than 4095 bytes is truncated (§9).

### 4.4 Shutdown

* **Return from `main`**: the entry runs `__cbc_exit_handlers()` and returns; the host's C runtime then exits normally (native `atexit` handlers and ELF destructors run).
* **`exit(status)` from CBC code** is the crt's: `__cbc_exit_handlers()` then `_exit(status)`. Native `atexit` handlers, `at_quick_exit` lists and `.fini_array` entries of the host do not run; stdio is flushed by `fflush(NULL)` in the handlers function. `_Exit`, `_exit`, `abort` are native and run no handlers, as in C.
* **A native library calling native `exit`** runs the host's handlers, not the crt's registrations, unless the call is interposed (not re-verified for stubs of `exit` in the wrap).
* A DSO without `main` has no CBC shutdown step of its own (not re-verified; `25-cbc-native-libraries.md` §3 describes `.fini_array`/`__cxa_finalize` as the intended path).

## 5. Static initialization and exit handlers

### 5.1 What clang emits

For a namespace-scope object with a dynamic initializer, `static` local with a destructor, or a `thread_local` with one, clang emits a function in `llvm.global_ctors` (`{i32 priority, ptr fn, ptr associated-data}`) and, from it, the registration

```llvm
call i32 @__cxa_atexit(ptr @dtor, ptr @object, ptr @__dso_handle)
```

with `dtor` of Itanium type `void (void *)`. There is one DSO (the image), so every registration uses `&__dso_handle`, the crt's. `__attribute__((constructor))` functions are `llvm.global_ctors` entries too. libc++ depends on this: iostream sentries and the classic locale are dynamic initializers whose destructors are registered with `__cxa_atexit` (`14-libcxx.md` §5.5).

### 5.2 Constructors: where they run

`CBCSynthesizeEntry` reads `llvm.global_ctors` after `CBCLowerGlobals` (which has already nulled the associated-data field: the link's dead-code elimination decided what stays, `lld/CBC/CBCGC.cpp`), skips entries whose function is a declaration (unless the function is native, `"cbc-mode"="native"`: a native constructor is called by name through the host ABI, `31-native-functions.md` §5.9), **stable-sorts by priority ascending** (equal priority keeps list order) and emits one call each in `__cbc_lib_start`, after `__cbc_image_init` (so every constructor sees the initialized data image). Then it erases `llvm.global_ctors` **and** `llvm.global_dtors`, so that nothing lays them out as data. The CBC image has no `.init_array` entry per constructor: all of them run in `__cbc_lib_start`, which the wrap's `__cbc_embed_load` calls (§4.1).

Destructors of C++ objects run in reverse order of successful registration, which is the reverse of construction completion; because the constructor itself calls `__cxa_atexit`, the registry's LIFO order gives exactly that. `llvm.global_dtors` is **not** run (§9): clang uses it for `__attribute__((destructor))` and `-fno-use-cxa-atexit`.

### 5.3 The exit-handler registry (`crt-cbc.c`)

```c
struct __cbc_exit_handler { void (*fn)(void *); void *arg; void *dso; i32 live; };
void *__dso_handle;                      // its address is the only dso value
```

* Storage: a static table of **64** entries (it covers libc++'s locale and iostream initialization), then a `malloc`/`realloc`-grown overflow array (16 entries, doubling). `__cxa_atexit(fn, arg, dso)` appends and returns 0, or −1 if the growth fails. `atexit(fn)` is `__cxa_atexit((void(*)(void*))fn, 0, &__dso_handle)` (a `void(void)` function called with an ignored argument is correct on both host ABIs).
* `__cxa_finalize(dso)` walks the overflow array and then the fixed table **from the last entry to the first**, calling each live entry whose `dso` matches (`dso == NULL` matches all) and clearing its `live` flag before the call, so that every handler runs at most once and a second finalize is a no-op.
* `__cbc_exit_handlers()` = `__cxa_finalize(&__dso_handle)`, then `fflush(NULL)`. The entry calls it after `__cbc_main` returns; the crt's `exit` calls it before `_exit`.
* The registry is process-wide and single-handle: every registration made by the image uses the same `dso` (per-DSO handles are not implemented; `25-cbc-native-libraries.md` §3).
* `thread_local` destructors: libc++abi's `__cxa_thread_atexit` fallback runs them from a pthread key destructor when the thread ends (§2.2, §2.4); the crt keeps no per-fiber list.

### 5.4 Interaction with the link

`__cxa_atexit` is a **definition** in the image, so passing the CBC destructor to it is a CBC-to-CBC call; nothing is a host callback. `lld/CBC/CBCGC.cpp` treats `llvm.global_ctors` entries as roots; the exit-handler family is kept visible in the wrap (§3.2). A native library that registers handlers with the host's `atexit` is unaffected.

### 5.5 Tests

| Test | What it checks |
|---|---|
| `cbc-stdlib-tests/cxx/static_init.cpp` | a namespace-scope constructor ran before `main` |
| `cbc-stdlib-tests/cxx/atexit.cpp` | `atexit` registers; `__cbc_exit_handlers()` called from `main` runs the handler once |
| `cbc-stdlib-tests/cxx/ctor-assoc-data.cpp` | a constructor tied to a template static data member (associated data) |
| `cbc-stdlib-tests/cxx/iostream.cpp` | iostream's dynamic initializers and their `__cxa_atexit` destructors |
| `cbc-stdlib-tests/cxx/thread_local.cpp`, `threads.cpp` | emulated TLS and its destructors, threads |

## 6. Building the runtimes

The runtimes are built with the just-built clang for the CBC flavour (`--target=<host triple> -fcbc`; `clang -c` of a CBC compile always yields bitcode, so every object and archive member is bitcode). They are **not** part of the host `LLVM_ENABLE_RUNTIMES` of the compiler build (`configure.sh` sets it empty), and nothing in this tree builds a host libc++ for the compiler itself.

### 6.1 Scripts and outputs

Only these scripts are to be used (run from the repository root):

| Step | Command | Does |
|---|---|---|
| configure the compiler | `LLVM_ENABLE_ASSERTIONS=ON ./configure.sh release x86_64 aarch64` | clang + lld with the X86 and AArch64 backends and the experimental CBC target (`LLVM_EXPERIMENTAL_TARGETS_TO_BUILD=CBC`); `CBC_FLAVORS` (the flavours given) is passed on to the crt build (§1). List every flavour you will build; `aarch64` (Android) needs an NDK (`ANDROID_NDK_ROOT`, else the newest one under `$ANDROID_HOME/ndk`; API level `CBC_ANDROID_API`, default 23) |
| build and install | `./build.sh release x86_64` / `./build.sh release aarch64` | builds and installs the compiler **and the crt**, runs `configure-runtimes.sh` once for the flavour, builds and installs compiler-rt builtins, libc++ and libc++abi, then checks that the required files exist (`clang`, `clang++`, `ld.lld`, `crt-cbc.bc`, `cbc_can_catch_stub.bc`, `unwind.h`, `__config_site`, `libc++.a`, `libc++abi.a`, `libclang_rt.builtins.a`, and `libcbc-main.a` for x86-64). Incremental; rerun it after changing compiler, lld, libc++/libc++abi or compiler-rt sources |
| clean | `./clean-most.sh` | removes the install and runtime directories, not `build-release` |

For `aarch64`, `build.sh` also builds the **native** Android AArch64 runtimes from the same tree with the fresh clang (`configure-native-runtimes.sh`: compiler-rt builtins, libunwind, libc++abi, libc++, inline namespace `__ndk1` as in the NDK), so that native products use the same compiler and library sources as the CBC runtimes; they install to `lib/aarch64-unknown-linux-android<API>`.

Directories: `build-release` (compiler build), `build-install-release` (the prefix to use: `bin/clang`, `lib/cbc.<triple>`), `build-cbc-runtimes-<flavor>-release`, `build-native-runtimes-aarch64-release`. `debug` can replace `release` everywhere.

Guard rails in `build.sh`: the generic libc++ headers install to `<prefix>/include/c++/v1`, shared with native libc++ builds, and the only option-dependent one is `__assertion_handler`; it must stay byte-identical to `libcxx/vendor/llvm/default_assertion_handler.in`, or CBC and native builds would silently disagree (the three `LIBCXX_HARDENING_*`/`ASSERTION_*` options are pinned for that reason). The CBC build must never install `libc++.a`/`libc++abi.a` into a native location (`lib/`, `lib/<triple>`): that would mean the install-directory overrides were lost.

### 6.2 Configuration (`configure-runtimes.sh`)

A separate `runtimes/` cmake (Ninja), `CMAKE_C(XX)_COMPILER_TARGET` = the host triple (x86-64: `x86_64-unknown-linux-gnu`; Android: `aarch64-linux-android<API>` with `CMAKE_SYSROOT` = the NDK sysroot), `CMAKE_C(XX)_FLAGS="-fcbc -Wno-cbc-unsupported"` (libc++ headers are `-I`, not `-isystem`, so the Sema warnings for `long double` and inline asm would flood and fail under `-Werror`), `CMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY`, `LLVM_ENABLE_RUNTIMES="compiler-rt;libcxx;libcxxabi"`, `LLVM_ENABLE_PER_TARGET_RUNTIME_DIR=ON` with every install directory overridden to the `cbc.<triple>` layout (§7).

| Library | Options that matter |
|---|---|
| compiler-rt | `COMPILER_RT_DEFAULT_TARGET_ARCH=cbc`, builtins only (sanitizers, XRay, libFuzzer, profile, ctx-profile, MemProf, ORC, GWP-ASan off), `COMPILER_RT_BAREMETAL_BUILD=OFF`, `COMPILER_RT_EXCLUDE_ATOMIC_BUILTIN=OFF`, `COMPILER_RT_LIBATOMIC_USE_PTHREAD=OFF` |
| libc++abi | `LIBCXXABI_USE_LLVM_UNWINDER=OFF` (the unwind entry points live in the crt, `14-libcxx.md` §3), `LIBCXXABI_USE_COMPILER_RT=ON`, **threads on**, static only, exceptions on, `NEW_DELETE_DEFINITIONS=ON` |
| libc++ | static only, `CXX_ABI=libcxxabi`, **threads on** with the pthread API and the monotonic clock, exceptions, RTTI, filesystem, localization, unicode, wide characters, `random_device`, time-zone database; `ENABLE_NEW_DELETE_DEFINITIONS=OFF` (libc++abi has them); `LIBCXX_ENABLE_LONG_DOUBLE=OFF` (omits the fp80 operating symbols from the archive: bytecode cannot compute with them; the headers still declare them); `USE_COMPILER_RT=ON`, `HAS_ATOMIC_LIB=OFF`, no ABI linker script; hardening none, assertion handler = the default one |

`14-libcxx.md` §9.1 specifies the configuration and the reasons (§1–§5 there: why the guest does not use a host C++ runtime).

### 6.3 Source changes in the runtimes

All guarded by `__CBC__`, or by a CBC target check in cmake (`CMAKE_CXX_COMPILER_TARGET MATCHES "^cbc"` or `-fcbc` in the flags, `libcxxabi/src/CMakeLists.txt`). The file lists and the reasons are in `14-libcxx.md` §2, §3, §6, §10. In short:

* compiler-rt: the `cbc` source list (§2.3); `emutls.c` with the extra deallocation round; `udivmodti4.c` without the x86 asm; `COMPILER_RT_ALIAS` via the ELF alias attribute.
* libc++abi: `cxa_personality.cpp` is not compiled; `cbc_eh_select.cpp` (landing-pad type matching) and `cbc_exception_storage.cpp` (EH globals in the FCB) replace it and `cxa_exception_storage.cpp`; `cxa_exception.cpp` calls `__cbc_eh_caught()` when an exception is caught; `cxa_thread_atexit.cpp` is compiled with the portable fallback.
* libc++: headers only, for `long double` stream operators (`basic_ostream.h`, `__locale_dir/num.h`, `money.h`).

### 6.4 Tests

| Script | Covers |
|---|---|
| `cbc-stdlib-tests/run.sh` (x86-64; `PREFIX` defaults to `build-install-release`; needs `CANGJIE_HOME`, or `ENVSETUP` to source) | builds and runs each example of `c/` and `cxx/` and the GCC C torture `execute` and `ieee` tests at `-O0..-O3` as CBC PIE executables, `JOBS` in parallel (default 4); an example returns 0 when the library behaved as expected; a leading `// FLAGS:` comment adds flags; ends with the `qsort`-with-CBC-comparator case (§3.4) |
| `ENGINE_LIB_DIR=<dir with the Android libcbcengine.so> ANDROID_SERIAL=<id> cbc-stdlib-tests/run-android.sh` (aarch64 device) | the same examples as CBC **shared libraries** called by a native driver (Android has no CBC executables), the standalone scenarios (`standalone/`: embedded library, remote CBC), native inputs, linker options; `TORTURE=1` adds the torture corpus, compared with `android/torture-expected-failures.txt` |
| `cbc-stdlib-tests/abi-parity/run.sh`, `run-android.sh` | native ↔ CBC calls in every direction against the host C ABI (`parity_main.c`, `cbc_lib.c`) |
| `cbc-stdlib-tests/check-bionic-symbols.sh` | the native symbols that the Android CBC runtimes reference but bionic does not export at the API level (expected: only compiler intrinsics) |
| `cbc-stdlib-tests/remaining-issues.md` | open stdlib/torture issues (not a script) |

The engine-port builds (`cbc-stdlib-tests/cjmp-engine/`) are described in `38-building-cjmp-engine-with-cbc.md`.

## 7. Packaging

```
<prefix>/lib/clang/<ver>/lib/P/libclang_rt.builtins.a
<prefix>/lib/P/    crt-cbc.bc  cbc_can_catch_stub.bc  libc++.a  libc++abi.a  native/libcbc-main.a (x86-64 only)
<prefix>/include/c++/v1/        generic libc++ headers (shared with native builds)
<prefix>/include/P/             unwind.h, bits/floatn.h (x86-64)
<prefix>/include/P/c++/v1/      __config_site, module.modulemap
P = cbc.x86_64-unknown-linux-gnu | cbc.aarch64-unknown-linux-android
```

`14-libcxx.md` §9.1 has the cmake variables that produce this layout.

## 8. Debugging aids

* `--cbc-emit=<file>` (with `--cbc`) also writes the CBC image to a file; `--cbc-save-native=<prefix>` writes the native part as `<prefix>.ll` and `<prefix>.o`; `--cbc-print-partition`, `--cbc-print-exports`, `--cbc-print-natives` and `--cbc-print-deferred-link` print which functions are native and why, which functions get a stub, the native symbol table and the deferred native link command; `-Rcbc-native` reports native functions, clones and native→bytecode calls (`24-lld-integration.md`, `31-native-functions.md` §7).
* `llc` (`-mtriple` of the CBC target) prints CBC assembly for a bitcode file; the `llvm/test/CodeGen/CBC` tests are written that way. `llvm-objdump` and `llvm-readobj` have **no** CBC support (no CBC object-file class; the disassembler registered for the target is partial: `05-llvm-core-changes.md`).
* The engine prints its own disassembly of the methods it prepares when its boolean option `cbc.dasm` is set (`cbc-engine/src/cbc/isa_disasm.cpp`; how engine options are supplied is engine-side, not re-verified here); that cross-checks the LLVM encoder.
* Decoding a function-pointer value seen in a debugger: a CBC function's address is the address of its **stub in the host ELF's trampoline table** (section `.cbc.tramp`, 16 bytes per entry, `25` §-), so `nm`/`dladdr` on the host ELF name it; a native function's address is its real address.
* `-mllvm -cbc-trace-calls` no longer exists.

## 9. Open items and potential improvements

| Item | Note |
|---|---|
| `llvm.global_dtors` is erased, not run (§5.2) | `__attribute__((destructor))` and `-fno-use-cxa-atexit` destructors never run. Fix: register each entry in the crt's table from `__cbc_lib_start` (priority order reversed); about 40 lines in `CBCSynthesizeEntry.cpp` plus a test (not re-verified by running a test; derived from the source) |
| `_longjmp`, `siglongjmp`, `__longjmp_chk` have no CBC definition (§3.2) | calls to them resolve to the host functions, which cannot unwind CBC frames. Fix: `crt` aliases of `longjmp` (`siglongjmp` restores the signal mask natively first). Not re-verified how a call resolves today |
| signal handlers in CBC code (§3.5) | no guard, no diagnostic. Options: re-add crt guards that forward only `SIG_DFL`/`SIG_IGN` and fail with `SIG_ERR`/`EINVAL` otherwise, plus a compile-time warning for a CBC function passed as a handler; or make asynchronous entry safe in the engine |
| `exit()` ends in `_exit` (§4.4) | native `atexit` handlers and ELF destructors of the host do not run when CBC code calls `exit`; the crt could call the host `exit` after the handlers if the native symbol can be named without clashing with the crt's own `exit` |
| per-DSO `__dso_handle` and shutdown of a DSO without `main` (§5.3, §4.4) | the registry is process-wide; a library unloaded with `dlclose` runs no CBC destructors. Design in `25-cbc-native-libraries.md` §3 |
| `__cbc_args` reads at most 4095 bytes of `/proc/self/cmdline` (§4.3) | longer command lines are truncated; a loop with a growing buffer fixes it |
| `emutls.c` storage is per OS thread (§2.2) | correct for CBC code running on OS threads; whether a Cangjie cjthread that migrates between OS threads sees consistent `thread_local` values is an engine/threads question (`14-libcxx.md` §8) |
| separate code generation | Appendix A |

## Appendix A — Postponed: separate compilation

### A.1 Status and why it is postponed

**Not implemented, not scheduled.** Every product is a whole-program link: `clang -c -fcbc` emits bitcode, `ld.lld --cbc` runs the whole-program pipeline (LTO partition, internalization, dead-code elimination, `CBCLowerGlobals`, code generation) once, and the result is wrapped into a host ELF (`24-lld-integration.md`). `CBCLowerGlobals` always runs in whole-program mode (the link sets the module flag `cbc-whole-program`; `llc` tests treat their single module as the whole program), and `clang -c` never produces CBC code. The cost of postponing is that every link runs the optimizer over the whole program, libc++ included. The benefit of a phase 2 would be fast links and non-bitcode CBC libraries; against it stand the costs of the design below: one extra `lea.s` and RT literal per function for every distinct external data symbol, one engine allocation per image, a new object format and a second linker path.

The text below keeps the design so that a future start does not rediscover it. It was written when calls and function pointers still referenced a method table; today `call.c @name`, `ld.fnptr @name` and `ld.native` name their target through the **string pool** (a 5-byte padded ULEB patched by the file writer, `01` §5), so what is called `R_CBC_MREF_ULEB21` below is a *name* relocation of that width; images are still reached through **field references** (`lea.s @image`, `Data.image` is field reference 0).

### A.2 Object format

ELF relocatable objects with `e_machine = EM_CBC` (an unofficial value reserved locally) and these sections:

| Section | Content |
|---|---|
| `.cbc.code.<sym>` | method bytecode with padded LEB operands for the relocatable fields |
| `.cbc.meth.<sym>` | method header: frame info, masks, typed slots, signature term (as a string), EH regions and liveness positions as section-relative offsets |
| `.cbc.image.self` | the object's **own image**: initialized bytes of all non-COMDAT, non-over-aligned data of the translation unit, laid out by the compiler (A.4); size, alignment (≤ 16) and the zero-initialized tail length in the section header |
| `.cbc.image.aligned` | the object's over-aligned data (alignment > 16), same layout; absent when there is none |
| `.cbc.image.g.<group>` | one image per COMDAT group that contains data (vtables, typeinfo objects and names, template static data members, `inline` variables, guard variables), in an ELF `SHT_GROUP` with the group's signature |
| `.rela.cbc.image.*` | data relocations (`R_CBC_ABS64`) inside the images |
| `.symtab` | data symbols are defined **relative to their image section** (`st_shndx` = the image, `st_value` = offset in it); function symbols relative to their `.cbc.code` section |
| `.cbc.fninfo` | per function: escapes? signature class string |
| `.cbc.refs` | method/field reference descriptors (name, owner kind, signature string, native flag) |
| `.cbc.notes` | per call site whose legality depends on whether the callee ends up native: callee symbol, argument facts, source location. Needed only if a diagnostic requires facts about the call site at link time (today the only such check, `pthread_atfork`, looks at the final symbol) |

LLVM changes: `EM_CBC` in `llvm/include/llvm/BinaryFormat/ELF.h` and `ELFRelocs/CBC.def` (`R_CBC_NONE`, `R_CBC_MREF_ULEB21`, `R_CBC_FREF_ULEB21` with an `IMAGEOF` flag bit, `R_CBC_STR_ULEB28`, `R_CBC_IMAGE_DISP`, `R_CBC_ABS64`); relocation names and `getArch()` → `Triple::cbc` in `lib/Object/ELF.cpp` and `ELFObjectFile.h`; the sections above in `lib/MC/MCObjectFileInfo.cpp` (`SHT_PROGBITS`, group sections via `getELFSection(..., GroupName, IsComdat)`); `lld/CBC` consumes the objects. The triple's object format stays `Triple::CBC`; the driver would select phase 2 (`-fno-lto` with `-c`) through `TargetOptions`, and `CBCTargetMachine` would then create the ELF object-file lowering and a `CBCELFObjectWriter` (a thin `MCELFObjectTargetWriter` with `EM_CBC`) instead of the `.cbc` writer (`05-llvm-core-changes.md` §4, `06-backend.md` §9).

Pool indices are not final in an object, so every pool-index operand is emitted as a **padded** LEB of fixed width plus a fixup, and the instruction size stays known at encoding time:

| Fixup | Field | ELF relocation |
|---|---|---|
| `fixup_cbc_mref` | padded ULEB: callee name of `call.c`, `ld.fnptr` (3 bytes with method tables, 5 bytes as a string-pool name) | `R_CBC_MREF_ULEB21` |
| `fixup_cbc_fref` | 3-byte padded ULEB (field reference in `lea.s`/`ld.static`/atomics) against an image section symbol or a native data symbol | `R_CBC_FREF_ULEB21` |
| `fixup_cbc_fref_imageof` | same field, `IMAGEOF` variant against data symbol `g` | `R_CBC_FREF_ULEB21` with the `IMAGEOF` flag in `r_info` |
| `fixup_cbc_image_disp` | low nibble + 4-byte padded SLEB of a raw load/store displacement or `BinaryImm64` immediate (`addi` when the address is materialized rather than folded) | `R_CBC_IMAGE_DISP` |
| `fixup_cbc_str` | 4-byte padded ULEB (`initstr` blob offset) | `R_CBC_STR_ULEB28` |
| `FK_Data_8` in image sections | 8-byte pointer | `R_CBC_ABS64` |

Branch displacements are intra-method and final in the object. The engine's LEB decoder accepts non-minimal encodings, so padded LEBs are valid in the final file and the linker never re-encodes or resizes code (the WebAssembly object format does the same: `R_WASM_*_LEB`, 5-byte padding). The paddings are chosen so that every final index fits (2^21 field references, 2^28 bytes of string pool per program). The `lo4` nibble of a displacement shares a byte with the load/store kind (or the left operand of `addi`), so `R_CBC_IMAGE_DISP` patches only that low nibble and the padded SLEB after it (`02-isa-encoding.md` §1); images are below 2^31 bytes, so four bytes always suffice. Function pointers need nothing phase-specific: a function's pointer is its stub address regardless of the rest of the program.

### A.3 Data: one image per object and per COMDAT group

A program-wide image needs a program-wide layout, which a separately compiled object cannot have. Giving every global its own static was considered and rejected: each distinct global used by a function would cost one `lea.s` and one RT literal (against the 4 096-literal budget), every pointer between globals would need a run-time relocation, and alignment above 8 would be lost for all but the first record of a type. The chosen granularity:

* **Own image per object**: all data of a translation unit that is neither in a COMDAT group nor over-aligned (> 16), laid out by the compiler with the algorithm of `07-ir-passes.md` §3.2. Inside the object, code reaches it as in a whole-program link: one base per function, displacements folded into raw loads and stores, offsets final at compile time.
* **One image per COMDAT group**, so that the linker discards duplicate copies whole, as an ELF linker discards section groups.
* **One aligned image per object** for alignment > 16, in base-pointer mode (`aligned_alloc`ed at start-up, its address stored in the primitive static `$cbc.<prog>:Data.<k>.base`).
* **Final program**: image `k` is the static field `$cbc.<prog>:Data.<k>.image` of type `$cbc.<prog>:Data.<k>`, of type `FST(VARRAY(size/8, U64))`; `k` is assigned by the linker in input order (own images, then aligned images, then the surviving copy of each COMDAT group in the order first seen). One type per image, because `StaticsManager` allocates one block per type (`01-cbc-platform-facts.md` §8): each image gets its own zero-filled, never-moving, 16-byte-aligned allocation, created when the first method referencing it is rewritten.
* COMDAT deduplication drops the entire image of every discarded copy. A weak non-COMDAT definition overridden by a strong one stays in its image as unused bytes. Common symbols are an error (`-fno-common` is the CBC default, `09-clang.md` §4.1).
* **Restriction**: data with alignment > 16 referenced from another object is a link error (`'g' requires alignment <a> > 16 and is referenced from another translation unit; this is not supported with separate code generation — link with LTO`); the compiler keeps over-aligned data out of the own image precisely so that only references to these few symbols are affected.

How code addresses a data symbol `g`:

| Reference | Instruction sequence | Relocations |
|---|---|---|
| `g` in this object's own image (or aligned image), not weak, not in a COMDAT group | `lea.s Rb, Rdead, @image(self)` (or `ld.static Rb, @base(aligned)`); displacement `off(g) + c` known to the compiler | `R_CBC_FREF_ULEB21` against the object's image section symbol |
| anything else: `extern` declaration, weak definition, COMDAT member (even if defined here: another object's copy may survive) | `lea.s Rb, Rdead, @imageof(g)`; displacement `off(g) + c` | `R_CBC_FREF_ULEB21` (`IMAGEOF`) against `g`, and `R_CBC_IMAGE_DISP` against `g` with addend `c` |

The `IMAGEOF` pair is resolved after symbol resolution and COMDAT selection:

* `g` in CBC image `k` (direct mode): the field reference becomes `$cbc.<prog>:Data.<k>.image`, the displacement `off(g) + c`;
* `g` is **native data** (`stdout`, `environ`): the field reference becomes the native static-field reference of `g` (what `LEA_NATIVE` produces in a whole-program link) and the displacement `c`. Both variants yield "the address of a static location", so the code sequence is the same whether or not `g` is native, which the compiler cannot know;
* `g` in a base-pointer image: the error above;
* `g` is a function: internal error (function addresses are `ld.fnptr`).

Each distinct `@image`/`@imageof(g)` used in a method costs one `lea.s` and one RT literal (rematerializable). Code that touches many distinct external symbols pays more than in a whole-program link, where one base serves all globals.

### A.4 Compiler side

**Module-local `CBCLowerGlobals`** (`07-ir-passes.md` §3), selected by the absence of the module flag `cbc-whole-program` (set by the link today):

1. Classification:

   | Global | Placement |
   |---|---|
   | definition, not in a COMDAT, alignment ≤ 16, strong | **own image** (`.cbc.image.self`) |
   | definition, not in a COMDAT, alignment > 16 | **aligned image** (`.cbc.image.aligned`), base-pointer mode |
   | definition in COMDAT group `G` (`linkonce_odr`, `weak_odr`, `comdat any`) | **group image** `.cbc.image.g.<G>`; a group with several globals keeps them together |
   | weak definition outside a COMDAT | own image, but every reference uses the `IMAGEOF` path (a strong definition elsewhere may prevail) |
   | declaration | no placement; references use `IMAGEOF` |
   | common symbol | error `common symbols are not supported on CBC; compile with -fno-common` |

2. Uses: own-image globals that cannot be overridden: `llvm.cbc.image.base(i32 n)` (0 = own image, 1 = aligned image, `2 + g` = the `g`-th group image of the module) plus the constant offset, as in a whole-program link. All other uses (declarations, weak definitions, every COMDAT member, also one defined in this module: the group is selected as a whole, not per pair) become `llvm.cbc.image.addr.of(ptr @g)` plus the constant offset `c`. That intrinsic keeps `@g` as an operand, so these globals are **not** erased: declarations stay declarations, definitions stay definitions with their placement recorded in `!cbc.image.placement`.
3. Initializers are serialized per image as in a whole-program link, but pointer-valued constants become object-file relocations (`R_CBC_ABS64 sym + addend`), because the target image is known only after linking. The pass does **not** generate `__cbc_image_init`; the linker synthesizes it (A.6).

**Backend** (`06-backend.md` §4.4, §6.6): `LEA_IMAGE` would get an image-number operand `(ins i32imm:$img)` (0 = the whole program's image today; in module-local mode the module's own, aligned or group image). `LEA_IMAGEOF (outs GPR:$d, GPR:$baseref), (ins cbcdatasym:$g)` gives the base of "the image holding `g`" (or `g`'s native static); the address of `g + c` is that base plus the displacement operand `IMGOFF(g) + c`, an `MO_CBC_IMGOFF` target-global-address operand. `SelectAddrRegImm` folds it into the displacement of raw loads and stores like a constant; when the address itself is needed it is materialized as `ADDI64ri $d, $base, IMGOFF(g) + c`. `LEA_IMAGEOF` is rematerializable like `LEA_IMAGE`; two uses of the same `g` share one base, uses of different external symbols do not. `llvm.cbc.image.addr.of(ptr @g) → i64` (`readnone`, module-local mode only) selects to `LEA_IMAGEOF Rb, Rdead, @g` with `IMGOFF(g)` folded into the user's displacement.

**Native-library rules.** A separately compiled object does not know which undefined functions are native. Today that distinction needs no compile-time knowledge (calls to declarations are by-name C calls resolved by the link, §3.1), so phase 2 would add nothing for it beyond the Level-2 classifier, which already runs in `clang -c` as well as in lld (`CBCUnsupported.h`), and the `pthread_atfork` check on the final symbol.

### A.5 What the linker synthesizes

The entry functions (`__cbc_lib_start`, `__cbc_entry`; §4.1) and image initialization, generated as bytecode from templates; in a whole-program link these come from IR passes (`07-ir-passes.md` §4, §3.3–§3.5).

`__cbc_image_init` and its chunks:

1. **One blob for all images**: the initialized bytes of every surviving image, each padded to 8, concatenated into one string-pool blob `B` (one `InitString` gives its address). For each image `k` with initialized bytes: `lea.s` (or `ld.static` of the base for an aligned image), then a native `memcpy(image_k, B + start_k, len_k)`; images whose initialized part is under 64 bytes get constant stores instead.
2. **Relocations**, after all copies (every image already holds its blob bytes, which contain `off(target) + addend` or just the addend). For an `R_CBC_ABS64` at offset `o` of image `i` against symbol `S` + `a`:

   | `S` resolves to | Image relocation | Applied by |
   |---|---|---|
   | CBC data in image `j` | `IMAGE_ABS64(i, o → j)` | relative lists, one per pair `(i, j)`: `__cbc_apply_image_relocs(image_i, offsets, n, base_j)` adds `base_j` to every listed slot (the whole-program case is `i = j`) |
   | CBC function | `FNPTR64` | straight-line `ld.fnptr Rx, @S` + `st.raw.64 Rx, [image_i + o]` (or the chain encoding of `07-ir-passes.md`) |
   | native function | `NATIVE_FNPTR64` | straight-line `ld.native`/`ld.fnptr` of the native symbol (+ `addi a`) + store |
   | native data | `NATIVE_ABS64` | straight-line `lea.s Rx, Rdead, @native(S)` (+ `addi a`) + store |

   The relative lists of all pairs are one blob `R` of `(u32 offset)` runs. Straight-line relocations are split into `__cbc_image_init.<n>` functions of at most 1 000 relocations each (the RT literal budget, `07-ir-passes.md` §5.1).
3. **Base-pointer images** are allocated (`aligned_alloc`, zero-filled) and their base statics written **before** step 1.

Relocation targets may live in any image, because every image's address is a rewrite-time constant available through its own field reference: there is no ordering constraint between images.

### A.6 Worked example

Two translation units compiled separately:

```cpp
// a.cpp
int counter = 5;                                // own image of a.o
inline int &shared() { static int s = 7; return s; }   // s: COMDAT group of shared()
int *pick();
int bump() { ++counter; return ++shared() + *pick(); }

// b.cpp
extern int counter;                              // defined in a.o
inline int &shared() { static int s = 7; return s; }
int *table[] = { &counter };                     // own image of b.o, pointer into a.o's image
int *pick() { ++shared(); return table[0]; }
```

Placement by the module-local `CBCLowerGlobals`:

| Object | Image section | Contents |
|---|---|---|
| `a.o` | `.cbc.image.self` | `counter` at 0 (initial bytes `05 00 00 00`) |
| `a.o` | `.cbc.image.g._ZZ6sharedvE1s` | `_ZZ6sharedvE1s` (`s`) at 0, initial `07 00 00 00`; in the COMDAT group of `shared()` |
| `b.o` | `.cbc.image.self` | `table` at 0: 8 bytes `00…`, relocation `R_CBC_ABS64 counter + 0` |
| `b.o` | `.cbc.image.g._ZZ6sharedvE1s` | its own copy of `s` |

Code of `bump` in `a.o` (schematic; `counter` is in the own image, so no relocation for the offset):

```
  lea.s    ir2, ir3, @image(self)      ; R_CBC_FREF_ULEB21 -> a.o own image
  ld.raw.32 ir4, [ir2 + 0]
  addi.w32 ir4, ir4, 1
  st.raw.32 ir4, [ir2 + 0]
  call.c   @_Z6sharedv                 ; callee-name relocation (padded)
  ...
```

Code of `shared()` in either object: `s` is a COMDAT member, so even the defining object uses the `IMAGEOF` path (the linker may keep the other object's copy):

```
  lea.s    ir2, ir3, @imageof(_ZZ6sharedvE1s)   ; R_CBC_FREF_ULEB21 (IMAGEOF) against s
  ld.raw.32 ir1, [ir2 + d]                      ; d: R_CBC_IMAGE_DISP against s, addend 0
```

Linking:

1. Images in input order: `Data.0` = `a.o` own image, `Data.1` = `b.o` own image, `Data.2` = the group image of `s` from `a.o` (first seen). `b.o`'s copy of the group is discarded whole, with `b.o`'s copy of `shared()`.
2. `IMAGEOF(s)` everywhere becomes the field reference `$cbc.<p>:Data.2.image`, displacement 0, so `bump`, `pick` and `shared` all address the one surviving `s`.
3. `b.o`'s `table[0]`: `counter` resolves to `Data.0` offset 0, so the image relocation is `IMAGE_ABS64(1, 0 → 0)`: the blob holds `0`, and start-up adds `base(Data.0)`.
4. Start-up (synthesized `__cbc_image_init`): one blob `B` = `05 00 00 00 00 00 00 00 | 00 00 00 00 00 00 00 00 | 07 00 00 00 00 00 00 00`; copies of 8 bytes into each of `Data.0`, `Data.1`, `Data.2` (all under 64 bytes, so constant stores instead of `memcpy`); then `__cbc_apply_image_relocs(Data.1, {0}, 1, base(Data.0))`.

Had `b.cpp` declared `extern FILE *stdout` and used it, the same `IMAGEOF` pair would have resolved to the native static of `stdout` and displacement 0: identical code, different relocation results.
