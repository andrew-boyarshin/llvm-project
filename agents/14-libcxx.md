# 14 — libc++, libc++abi and compiler-rt on CBC

This document specifies the **C++ runtime libraries that every CBC C++ program links as CBC code**: libc++ and libc++abi (built from the in-tree sources, with a few files replaced and a few `__CBC__` guards), the compiler-rt builtins, the unwind entry points that replace libunwind, the contract of these libraries with `CBCLowerEH`, their configuration, and how threads work in a CBC product (`pthread_create`, `std::thread`, `thread_local`). It also holds the library-specific part of the runtime build (cmake structure, host-versus-CBC runtimes, install layout) and the risks and open items of this area.

It does not specify the exception lowering itself (`CBCLowerEH`, marker exceptions, `setjmp`: `08-exceptions-and-sjlj.md`), the crt as a whole, startup, static initialization and the build scripts (`10-linker-and-runtime.md`), the link (`24-lld-integration.md`) or the wrap and trampoline table (`25-cbc-native-libraries.md`).

Related: `10-linker-and-runtime.md` (§5.2, §5.3, §6, §7: crt, FCB and TLS, build, packaging), `08-exceptions-and-sjlj.md` (§1–§4, §6, §8.4), `09-clang.md` (§2, §4.1: `long double`, tool chain), `25-cbc-native-libraries.md` (§5.1, §6: function pointers are trampolines), `01-cbc-platform-facts.md` (native → CBC entry), `13-engine-changes.md` (§8 callbacks, the engine's per-thread block), `35-cjmp-engine-port.md` (the largest C++ program built with these libraries).

## 1. Decisions

**What is built.** libc++ and libc++abi are compiled to CBC bitcode (`clang -fcbc`; every object is bitcode) and linked into the image as static archives. libunwind is not built and not linked for CBC. The Itanium entry points libc++abi calls (`_Unwind_RaiseException` and friends) and the landing-pad helpers of `08` are functions of `crt-cbc.bc`, not a fourth archive. The C library is the host's (`10` §3.1). compiler-rt contributes `libclang_rt.builtins.a` (§6).

**C++ belongs to the image.** `operator new`, `std::exception`, vtables, RTTI and exception objects are defined by the CBC libc++/libc++abi of the image that uses them. An undefined C++ symbol (`_Z…`) is never resolved against the host: the link reports `native C++ symbol '…' is not supported on CBC` (`10` §3.5, `lld/CBC/CBCLink.cpp`). Native code may call a CBC function (a trampoline, `25` §8) and may be called, but an exception cannot cross a native frame (fatal, `13-engine-changes.md` §7.6). Every CBC image carries its own copies of libc++ and libc++abi (own `operator new`, own type infos); C++ objects do not cross the boundary between two images, only C-ABI values do (derived from the link model, not tested).

**Threads are on.** libc++ and libc++abi are built with threads and the pthread API (§5.2, §8); `std::thread`, `std::mutex`, `condition_variable`, `call_once`, `future`/`async`, thread-safe local statics and `thread_local` destructors work.

### 1.1 Which libraries, which owner

| Library | Role on CBC | Form |
|---|---|---|
| libc++ | containers, strings, iostreams, locale, filesystem, chrono, the rest of the standard library; most of it is headers instantiated into the user's code | bitcode archive `libc++.a` |
| libc++abi | Itanium object model: exception header, `__cxa_begin_catch`/`end_catch`, `exception_ptr`, `type_info`, `__dynamic_cast`, guards, array-new cookies, `std::terminate`, `operator new`/`delete` | bitcode archive `libc++abi.a`; files replaced or not compiled (§2.2–§2.4) |
| unwinder (libunwind, libgcc_s) | walks native frames with DWARF CFI and calls a personality | not built, not linked. `struct _Unwind_Exception` is still needed: `unwind.h` of the crt (§3.1) |
| compiler-rt builtins | freestanding helpers that instruction selection or libc++ call (`i128`, `__atomic_*`, `emutls`) | bitcode archive `libclang_rt.builtins.a` |

`cxa_personality.cpp` is the only libc++abi file that is a client of libunwind; the rest is data structures and Itanium rules. That is why the library is ported and the unwinder is not. A DWARF unwind of a guest throw would not be a degraded unwinder but the wrong stack: guest frames are unwound by the engine when bytecode executes `nullcheck` (`08` §3), and a DWARF walk from inside that bytecode starts at the interpreter's native frame.

### 1.2 One guest runtime, two C++ archives

The crt (`crt-cbc.bc`, one bitcode module linked into every program, C or C++) already owns the FCB accessors, `__cbc_raise`, the exit-handler family and the `longjmp` machinery, which share the FCB's `eh` state (`08` §2, §8.5). `_Unwind_RaiseException` is `__cbc_raise` plus three stores, so the unwind entry points live in the same module (§3). There is no `libcbcunwind`: it would be a second owner of `fcb->eh` and a link-line entry the driver passes for C (because of `longjmp`) as much as for C++. LTO drops what a program does not call.

What stays separate: the **compiler-rt builtins** (freestanding helpers; the crt calls `mmap`, `malloc`, `exit`; upstream compiler-rt rejects a hosted runtime in the builtins list), **libc++abi** (upstream sources and tests; C programs do not link it, and folding the crt into it would pull `private_typeinfo` into every `setjmp` program) and **libc++** (same upstream-build reason; LTO already drops unused facets).

**Type matching has one owner.** `__cbc_eh_select` is in the crt, because C `setjmp` landing pads call it; `__cbc_can_catch` needs `__shim_type_info::can_catch` (`private_typeinfo.h`), so it is libc++abi's (`cbc_eh_select.cpp`, §2.2). A definition in the always-linked crt, strong or weak, would satisfy the reference and the archive member would never be extracted (archives are lazy). Therefore:

* libc++abi's `cbc_eh_select.cpp` is the only strong `__cbc_can_catch` / `__cbc_matches_filter`.
* A link without a C++ standard library gets `cbc_can_catch_stub.bc` (both functions return 0) **instead of** `-lc++ -lc++abi` (`clang/lib/Driver/ToolChains/CBC.cpp`, `ShouldLinkCXXStdlib`). Passing both is a duplicate-symbol error, which is the failure wanted.
* Do not register `can_catch` from a libc++abi global constructor: a constructor is not a reference, so the member would still not be extracted, and a throw from an earlier constructor would run before the registration.

The personality functions (`__gxx_personality_v0`, `__gcc_personality_v0`) are single strong definitions in the crt that abort (`CBC personality invoked; CBCLowerEH did not run`). Clang's personality operand is a use, so the stub is live exactly when a landing pad exists. libc++abi does not define them.

### 1.3 Why the guest does not use a host C++ runtime

* **Throws unwind the wrong stack.** Clang instantiates most of the library into the caller: `std::vector::at` and `std::__throw_bad_alloc` are CBC code and call `__cxa_throw`. If that were the host's symbol, `_Unwind_RaiseException` of libgcc_s or libunwind would parse `.eh_frame` of the OS stack (interpreter, then host application) and never see a guest landing pad (engine exception regions, `08`).
* **There is no single host C++ ABI.** Linux has libstdc++ (80-bit `long double`, `std::__cxx11`) or libc++; Android has an NDK libc++ with the inline namespace `__ndk1`. The CBC libc++ is `std::__1` on both flavours (`__config_site`), so the C++ ABI of the guest is fixed by this document and independent of the host. A native libc++ of the same product (§9.2) is a different library.
* **Exceptions through virtual calls.** `streambuf::overflow`, facets and `error_category::message` are virtual. A native standard library calling a CBC override works as a callback (§8), but a throw out of it would cross a native frame (fatal). With both libraries in the image these calls are guest-internal.
* **`operator new` pairing.** The guest `operator new` is implemented with host `malloc`; guest allocations and guest deallocations pair with each other. A host `delete` of a guest C++ object is not valid, a `free` of the same block is (same heap). The wrap hides the stubs of replaceable `operator new/delete`, `__cxa_*` and friends so they never interpose the host's own C++ runtime (`25-cbc-native-libraries.md`; `lld/CBC/CBCWrap.cpp`: `isHostAbiInterposer`, `isItaniumExceptionAbi`, `isStdExceptionRuntime`).

### 1.4 Alternatives not taken

| Alternative | Not done because |
|---|---|
| host libstdc++/libc++ as the C++ library | §1.3; the driver rejects `-stdlib=` other than `libc++` |
| CBC libc++ with the host libc++abi and libgcc_s | `__cxa_throw` would enter the host unwinder; `__cxa_get_globals` would be OS-thread state instead of the FCB; host `__cxa_atexit` registers a callback with the dynamic linker |
| a hand-written mini ABI | cannot do `__dynamic_cast` with virtual bases, the `__class_type_info` vtables, `exception_ptr` refcounts, dependent exceptions: that is a fork of `private_typeinfo.cpp` and `cxa_exception.cpp` |
| `LIBCXX_ENABLE_EXCEPTIONS=OFF` | a legal product switch with the same sources, but `new` failure, `vector::at`, `stoi` and filesystem errors would abort; the default build keeps exceptions |
| the wasm personality (`__gxx_wasm_personality_v0`) | needs `.gcc_except_table`, a bytecode PC the call-site table can name and `DwarfEHPrepare`; the engine has transferred to the landing pad before any personality could run, and `CBCLowerEH` already has the clauses |
| `-fsjlj-exceptions` | every throwing call would pay the setjmp dispatch; engine regions are free on the non-throwing path (`08` §7) |
| libcxxrt, libsupc++ | same `_Unwind_*` coupling, a second `type_info`, and libc++ in this tree is tested against libc++abi |
| a libunwind port for CBC | nothing for it to walk; `LIBCXXABI_USE_LLVM_UNWINDER=ON` is rejected for CBC (§9.1) |

## 2. libc++abi

Static, exceptions on, RTTI on, threads on, `LIBCXXABI_ENABLE_NEW_DELETE_DEFINITIONS=ON` (libc++ leaves its own definitions off so that there is one `operator new`). `type_info` equality is pointer comparison: one image has one definition of each type info (COMDAT merging after LTO), so `_LIBCXXABI_NON_UNIQUE_TYPEINFO` and `LIBCXXABI_ENABLE_FORGIVING_DYNAMIC_CAST` stay off.

### 2.1 Files compiled unchanged

| File | Provides |
|---|---|
| `cxa_exception.cpp` | `__cxa_allocate_exception`, `__cxa_free_exception`, `__cxa_throw`, `__cxa_init_primary_exception`, begin/end catch, rethrow, uncaught count, `exception_ptr`, dependent exceptions. `__cxa_throw` calls `_Unwind_RaiseException` (§3.2), which does not return; `failed_throw` → `std::terminate` is unreachable. One `__CBC__` line: `__cxa_begin_catch` calls `__cbc_eh_caught()` (§4) |
| `private_typeinfo.cpp` | `__dynamic_cast` and the vtables of the `__*_type_info` classes; `can_catch` is a virtual of `__shim_type_info`. The file a mini ABI would get wrong (virtual bases, offset-to-top, ambiguous bases) |
| `stdlib_typeinfo.cpp`, `stdlib_exception.cpp`, `stdlib_stdexcept.cpp` | `std::type_info`, `std::exception`, `bad_alloc`, `bad_cast`, `bad_typeid`, the stdexcept hierarchy |
| `cxa_aux_runtime.cpp`, `cxa_virtual.cpp` | `__cxa_bad_cast`, `__cxa_bad_typeid`, `__cxa_throw_bad_array_new_length`; `__cxa_pure_virtual`, `__cxa_deleted_virtual` |
| `cxa_handlers.cpp`, `cxa_default_handlers.cpp` | `std::terminate`, `set_terminate`, `unexpected`, `set_unexpected`; a handler is a CBC function pointer called from CBC code |
| `cxa_vector.cpp` | `__cxa_vec_*` for array new-expressions; element constructors are CBC function pointers |
| `stdlib_new_delete.cpp` | `operator new`/`delete`, array, aligned and nothrow forms over host `malloc`/`free`/`aligned_alloc`; failure throws guest `std::bad_alloc` |
| `fallback_malloc.cpp`, `abort_message.cpp` | emergency buffer for a throw when `malloc` fails; `fprintf` + `abort` (host libc) |
| `cxa_demangle.cpp` | `__cxa_demangle` (pure C++, large; LTO drops it when unused). Under `__CBC__` a `long double` literal is printed as its mangled hex payload instead of being loaded as `long double` (`demangle/ItaniumDemangle.h`) |
| `cxa_guard.cpp` | thread-safe local statics: the threaded `GlobalMutexGuard` (pthread mutex + condvar; the thread id is `syscall(SYS_gettid)`). `_LIBCXXABI_USE_FUTEX` is not defined by cmake, so no futex path is selected |

`cxa_exception.cpp` has an ARM assembly `_Unwind_Resume` stub under `__arm__`/EHABI; neither CBC flavour defines it (x86-64 and AArch64 are AAPCS/SysV and not `__USING_SJLJ_EXCEPTIONS__`), so the C call is compiled. The same must hold for any new flavour.

### 2.2 `cxa_personality.cpp` is not compiled: `cbc_eh_select.cpp`

The upstream file parses the LSDA through `_Unwind_GetLanguageSpecificData`/`_Unwind_GetIP` and writes the landing pad through `_Unwind_SetGR`/`_Unwind_SetIP`. None of that runs on CBC. `libcxxabi/src/cbc_eh_select.cpp` (CBC only) replaces it and exports:

* `int __cbc_can_catch(const void *catch_tinfo, void *exn, int sel)`: casts to `__shim_type_info` and calls `can_catch`. On success it stores the adjusted pointer and the handler switch value `sel` into the `__cxa_exception` header (the fields `__cxa_begin_catch` reads) and returns 1. `__cxa_begin_catch` returns the base subobject only if that store happened. It is the write that phase 1 of `__gxx_personality_v0` does upstream.
* `int __cbc_matches_filter(const void *list, void *exn)`: the filter half (`exception_spec_can_catch`): 1 if the thrown type matches any entry of the null-terminated type list.

`cxa_noexception.cpp` (the `LIBCXXABI_ENABLE_EXCEPTIONS=OFF` replacement) is not compiled in the default build. The personality stubs are not in this file (§1.2): a second definition is a duplicate symbol on every C++ link.

### 2.3 EH globals live in the FCB: `cbc_exception_storage.cpp`

Upstream `cxa_exception_storage.cpp` keeps `__cxa_eh_globals` process-global (no threads), in `thread_local` or in a `pthread_key` (both wrong: the first re-enters `__cxa_thread_atexit` while constructing, the second is OS-thread state). CBC replaces the file with `cbc_exception_storage.cpp`:

```cpp
__cxa_eh_globals *__cxa_get_globals()      { return &__cbc_fcb()->cxa_globals; }
__cxa_eh_globals *__cxa_get_globals_fast() { return &__cbc_fcb()->cxa_globals; }
```

`__cbc_fcb()` is not a function: instruction selection turns the call into `ld.fcb` (`08` §2). The file declares its own copy of `struct __cbc_fcb` (`magic`, the EH state, `tls_blocks`, the 16-byte `cxa_globals`); it **must match** the one in `llvm/tools/cbc-ld/crt/crt-cbc.c` (`10` §2.2). A zeroed FCB is an empty caught-exception stack and a zero uncaught count, which is what upstream's fast path returns for "never created"; no allocation happens during unwinding. The FCB is per thread (per OS thread in the standalone engine, per fiber in a hosted one, §8.1), so each thread has its own caught-exception stack.

### 2.4 `cxa_thread_atexit.cpp`: the portable fallback

The file is compiled (threads on). Under `__CBC__` it undefines `HAVE___CXA_THREAD_ATEXIT_IMPL` and always uses the portable fallback: the image's `__dso_handle` is a slot of the data image, not an address inside a loaded ELF, and bionic's `__cxa_thread_atexit_impl` looks the handle up in the loader's list and aborts on an unknown one. The fallback keeps a per-thread destructor list in `__thread` variables (emulated TLS, `10` §2.2) and runs it from a `pthread_key` destructor at thread exit (a callback into the image: a function pointer is a trampoline, §8). The main thread's list runs from the destructor of a static object. Known limitations of the fallback (from the upstream comments): `dso_symbol` is ignored, the main thread's destructors run later than the standard wants, and destructors on other threads run in the first key-destructor round. compiler-rt's `emutls.c` therefore delays freeing the emulated-TLS arrays by one key-destructor round for `__CBC__` (§6). The wrap does not export `__cxa_thread_atexit` (it would interpose the host's and be called with host dso handles; `isItaniumExceptionAbi`).

### 2.5 Legacy dynamic exception specifications

Everything the personality did besides type matching is covered: `catchTemp`/`handlerCount` are maintained by `cxa_exception.cpp`; `noexcept` violations are terminate pads (`08` §6). **Not covered:** a function with a dynamic exception specification (`throw(T)`, C++98 to C++14 modes) gets a filter landing pad whose handler calls `__cxa_call_unexpected`; that function lived in `cxa_personality.cpp` and has no CBC definition (§13). Clang emits the reference (checked with `-std=c++14` on `void f() throw(int)`).

## 3. Unwind entry points in `crt-cbc.bc`

Not an archive and not libunwind: C functions in `llvm/tools/cbc-ld/crt/crt-cbc.c`. They read no DWARF, have no context cursor and call into the engine only through `__cbc_raise`.

### 3.1 The header

`llvm/tools/cbc-ld/crt/unwind.h` is installed as `<prefix>/include/cbc.<host triple>/unwind.h` and is found before the host include path (`Linux::AddClangSystemIncludeArgs` adds that directory first for `-fcbc`). `libcxxabi/src/cxa_exception.h` includes `"unwind.h"` only; the host's header would select ARM EHABI or SEH layouts depending on macros this target does not define. The header carries the reason-code and action enums libc++abi names, the declarations of the four entry points (§3.2) and, on LP64:

```c
struct _Unwind_Exception {
  _Unwind_Exception_Class exception_class;                                  /* uint64_t */
  void (*exception_cleanup)(_Unwind_Reason_Code, struct _Unwind_Exception *);
  uintptr_t private_1;   /* non-zero: forced unwind; CBC never sets it */
  uintptr_t private_2;   /* phase-1 SP cache; CBC never reads it */
} __attribute__((__aligned__));
```

Size 32, alignment 16: clang's default `getSizeOfUnwindException()` for the host ABI, which `__cxa_allocate_exception` and `cxa_exception.cpp` (`alignof`/`offsetof`) rely on. `exception_cleanup` is a CBC function pointer (a trampoline address, `25` §8) and `_Unwind_DeleteException` calls it through `call.c.indirect`, which recognises it as a CBC function. `__USING_SJLJ_EXCEPTIONS__`, `__ARM_EABI_UNWINDER__` and `__SEH__` must not be defined for CBC.

### 3.2 Functions

```c
static void raise_unwind(struct _Unwind_Exception *ue) {
  struct __cbc_fcb *f = __cbc_fcb();
  f->eh.kind = 1; f->eh.in_pad = 0; f->eh.exc = ue;
  __cbc_raise();                        /* noinline, noreturn: the only nullcheck */
}
_Unwind_RaiseException(ue), _Unwind_Resume(ue), _Unwind_Resume_or_Rethrow(ue)  -> raise_unwind(ue)
_Unwind_DeleteException(ue)  -> if (ue->exception_cleanup) ue->exception_cleanup(_URC_FOREIGN_EXCEPTION_CAUGHT, ue);
```

Also in the crt, next to them: `__cbc_raise`, `__cbc_eh_caught`, `__cbc_eh_landing`, `__cbc_eh_select`, `__cbc_eh_resume`, `__cbc_continue_unwinding`, the `longjmp` family and the two personality stubs (`10` §3.2, `08` §5.3). `__cxa_throw` increments the uncaught count before the raise and `__cxa_begin_catch` decrements it.

Deliberately **not** defined: `_Unwind_Backtrace`, `_Unwind_GetIP`, `_Unwind_GetGR`, `_Unwind_SetGR`, `_Unwind_SetIP`, `_Unwind_GetLanguageSpecificData`, `_Unwind_GetRegionStart`, `_Unwind_FindEnclosingFunction`, `_Unwind_ForcedUnwind`, `__register_frame`. With `cxa_personality.cpp` gone they have no caller; a reference is not a CBC link error but resolves against the host (a C name), where it would walk the OS stack. Forced unwind (pthread cancellation) is not implemented (§8.3).

### 3.3 Single-phase consequences (accepted)

The engine transfers to the region's target while unwinding and restores callee-saved registers (`01-cbc-platform-facts.md` §6); there is no search phase. Consequences:

* Destructors between the throw and `std::terminate` run (the standard leaves unwinding before terminate implementation-defined). The libc++abi terminate expectation in tests asserts that the destructor ran.
* A landing pad that does not match calls `__cbc_continue_unwinding`, which raises a fresh marker; the engine object of the previous marker is not retained (it is a GC reference and neither the FCB nor the shadow stack is a GC root, `08` §3).
* The adjusted pointer and the switch value are written at the landing pad by `__cbc_can_catch`, before `__cxa_begin_catch`; upstream writes them in phase 1. The observable result is the same.

## 4. Contract with `CBCLowerEH`

The pass is specified in `08` §5; this is the library side, so both are implemented against the same names.

1. Clang emits ordinary `invoke`/`landingpad`/`resume` with personality `__gxx_personality_v0` (C++) or `__gcc_personality_v0` (C with `-fexceptions`); unwind tables are ignored (`09` §3.3).
2. `CBCLowerEH` builds the clause table of each landing pad, rewrites `llvm.eh.typeid.for` to a constant and inserts `__cbc_eh_landing`/`__cbc_eh_select`; `resume` becomes `__cbc_eh_resume`. `DwarfEHPrepare` does not insert `_Unwind_Resume`.
3. Landing pads reach `__cbc_can_catch` only through `__cbc_eh_select` (clause kind 0 = catch with `can_catch`, kind 1 = filter, kind 2 = catch-all). User code never calls it.
4. `__cxa_begin_catch` calls `__cbc_eh_caught()` (clears `kind` and `in_pad`) and then runs unchanged; it pushes onto `fcb->cxa_globals.caughtExceptions`. It runs only after a positive selector.
5. An engine-originated exception (`kind == 0`, or `in_pad` already set) aborts in `__cbc_eh_check`. There is no foreign-exception path: a native C++ throw never enters the guest and a guest throw never enters native code.

`std::current_exception`, `rethrow_exception`, `exception_ptr` and `nested_exception` then work off the unchanged `cxa_exception.cpp`, because `__cxa_init_primary_exception`, the primary/dependent class codes (`"CLNGC++\0"`/`"CLNGC++\1"`) and the FCB globals are present (libc++'s `exception_ptr.h` calls those directly).

## 5. libc++

### 5.1 Configuration

Set by `configure-runtimes.sh` (§9.1); the cmake files force the two options marked *forced* for every CBC configuration (`_LIBCXX_IS_CBC`, §10).

| Option | Value | Why |
|---|---|---|
| `LIBCXX_ENABLE_SHARED` / `_STATIC` | `OFF` / `ON` | one image; the link pulls from the archive |
| `LIBCXX_CXX_ABI` | `libcxxabi` | the CBC libc++abi (§2) |
| `LIBCXX_ENABLE_EXCEPTIONS`, `_RTTI` | `ON` | `dynamic_cast`, `exception_ptr`, type matching |
| `LIBCXX_ENABLE_THREADS`, `LIBCXX_HAS_PTHREAD_API` | `ON`, `ON` | `_LIBCPP_HAS_THREADS 1`, `_LIBCPP_HAS_THREAD_API_PTHREAD 1` in `__config_site`; threads work (§8) |
| `LIBCXX_ENABLE_MONOTONIC_CLOCK` | `ON` | `clock_gettime(CLOCK_MONOTONIC)` of the host libc |
| `LIBCXX_ENABLE_FILESYSTEM`, `_LOCALIZATION`, `_UNICODE`, `_WIDE_CHARACTERS`, `_RANDOM_DEVICE`, `_TIME_ZONE_DATABASE` | `ON` | all on; host libc does the work (§5.3) |
| `LIBCXX_ENABLE_LONG_DOUBLE` | `OFF` | omits the `long double` operating definitions from the archive (`stold`, `to_chars(long double)`, `__sort<long double*>`: `_LIBCPP_HAS_LONG_DOUBLE=0` for library sources only); not a `__config_site` feature (§5.4) |
| `LIBCXX_ENABLE_VENDOR_AVAILABILITY_ANNOTATIONS` | `OFF` | one image, no vendor dylib version |
| `LIBCXX_ENABLE_NEW_DELETE_DEFINITIONS` | `OFF` | libc++abi has them |
| `LIBCXX_ENABLE_ABI_LINKER_SCRIPT` | `OFF` (*forced*) | `ld.lld --cbc` is not a GNU linker; the driver lists `-lc++ -lc++abi` itself |
| `LIBCXX_USE_COMPILER_RT` | `ON` (*forced*) | no libgcc probe |
| `LIBCXX_HAS_ATOMIC_LIB`, `_PTHREAD_LIB`, `_RT_LIB` | `NO` (`config-ix.cmake`) | otherwise cmake may find host `libatomic`/`libpthread` and add `-l…`; 16-byte atomics come from the builtins (§6), pthread from the host libc |
| `LIBCXX_HARDENING_MODE`, `_ASSERTION_SEMANTIC`, `_ASSERTION_HANDLER_FILE` | `none`, `hardening_dependent`, `vendor/llvm/default_assertion_handler.in` | pinned to libc++'s defaults so that the shared header `include/c++/v1/__assertion_handler` is identical to a native build's (`build.sh` checks it); a failure goes through `verbose_abort.cpp` → host `fprintf`/`abort` |
| extra compile flag | `-Wno-cbc-unsupported` | libc++ headers are `-I`, not `-isystem`; the Sema warnings for `long double` and inline asm would flood and fail under `-Werror` |

`__config_site` and `module.modulemap` are target specific and installed to `<prefix>/include/cbc.<host triple>/c++/v1`; the driver adds that directory first and then the shared generic `<prefix>/include/c++/v1`, both with `-internal-isystem`, ahead of any host `/usr/include/c++` (`Linux::AddClangCXXStdlibIncludeArgs`; guarded by `clang/test/Driver/cbc-android.cpp`). A program compiled against a host `__config_site` is not a supported configuration. `-stdlib=` other than `libc++` is a driver error. The target-specific directory also carries the inline namespace: CBC is `std::__1` on both flavours (the native Android libc++ of §9.2 is `__ndk1`).

`libc++experimental.a` is built and installed with the others and is not linked by the driver.

### 5.2 Threads in the headers

`_LIBCPP_HAS_THREADS` is 1: `std::thread`, `jthread`, `mutex`, `condition_variable`, `future`, `async`, `call_once`, `latch`, `barrier`, `semaphore`, `stop_token` are the upstream pthread implementations compiled as CBC code. `shared_ptr` and `exception_ptr` refcounts and `std::atomic` use real atomic instructions: CBC provides sequentially consistent atomics up to 64 bits in the ISA (`04` §11) and the compiler-rt lock table for 16 bytes (§6). A thread's life cycle is §8.

### 5.3 Locale and the host C library

`libcxx/src/locale.cpp` constructs facets with `newlocale` and uses the `*_l` functions (`strcoll_l`, `iswctype_l`, `strftime_l`, …) with an explicit `locale_t`; it never calls `uselocale`, so it does not write the OS thread's locale. `locale::global` calls `setlocale(LC_ALL, name)` for a name other than `"*"`: that changes the host process's C locale, the same host side effect as guest C calling `setlocale`; it is documented, not intercepted. `<filesystem>` uses `open`/`stat`/`readdir`/`rename`/`unlink` (no `ftw`) and throws guest `filesystem_error`. `std::chrono` clocks use `clock_gettime`; the time-zone database is read from the host's IANA files through `FILE*` (not embedded). `sync_with_stdio` shares the host `stdin`/`stdout`, so guest `printf` and guest `cout` are one stream. `random_device` opens `/dev/urandom`.

### 5.4 `long double`

`long double` is the **host's** type on CBC (x87 on x86-64, 128-bit on AArch64 Android; `09` §2), not `double`, and bytecode cannot compute with it; code that does is compiled to host code (`10` §3.1, `31-native-functions.md`). libc++ therefore does not carry long-double code in the archive (`LIBCXX_ENABLE_LONG_DOUBLE=OFF`), and the headers hide the long-double facet members under `__CBC__`: `num_get::get`/`do_get(long double&)`, `num_put::put`/`do_put(long double)`, `money_get`/`money_put` for `long double`, and the out-of-class definitions of `basic_istream::operator>>(long double&)` and `basic_ostream::operator<<(long double)` (`__locale_dir/num.h`, `money.h`, `istream`, `__ostream/basic_ostream.h`). The hiding changes the vtable layout of those facets, which is harmless because only CBC code uses them. The in-class declarations of the two stream operators remain: `std::cout << x` with a `long double` compiles to a call of `_ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEe`, which nothing defines, so the link fails with the native-C++-symbol error of §1. The `<cmath>` `*l` functions (`sinl`, `strtold`, …) are plain native libc calls from native code.

### 5.5 Instantiation, LTO and vtables

Header-only components (`vector`, `string` small-buffer paths, algorithms, `function`) are compiled into the user's translation unit and into libc++'s own sources; LTO merges COMDAT vtables and type infos. The link takes archive members for referenced symbols as for any static archive; unreferenced locale facets and the demangler drop out. Global constructors of the pulled-in members (iostream init sentries, classic locale) run from `llvm.global_ctors` at the image entry (`10` §4.1; `10-linker-and-runtime.md`), their destructors register with the crt's `__cxa_atexit`.

### 5.6 Host side effects that are accepted

| Call | Effect |
|---|---|
| `malloc`/`free`/`aligned_alloc` | host heap; guest `operator new` is the only C++ entry |
| `setlocale` from `locale::global` | host process locale |
| `FILE*` of iostreams | host `stdin`/`stdout`/`stderr` when synced |
| `clock_gettime`, `open`, `stat`, `/dev/urandom`, zoneinfo | host kernel and files, through host libc |
| `abort`/`fprintf` of verbose abort and terminate | host |

### 5.7 Native functions the archives reference

Besides the C library, `libc++.a` references these host functions (checked with `llvm-nm`): `pthread_mutex_*`, `pthread_mutexattr_*`, `pthread_cond_*`, `pthread_key_create`, `pthread_getspecific`/`setspecific`, `pthread_self`, `pthread_join`, `pthread_detach`, `nanosleep`, `__errno_location`, and `syscall` (`atomic.cpp`: `SYS_futex` for `atomic_wait`). `libc++abi.a` adds `pthread_key_create`/`pthread_mutex_lock`/`pthread_cond_*` (guards, `cxa_thread_atexit`) and `syscall` (`SYS_gettid`). None of them is rewritten by the compiler; they are ordinary native calls (`10` §3.1). `std::thread`'s `pthread_create` is in user code (header). `pthread_atfork` is not referenced (a reference is a link error, `10` §3.5).

## 6. compiler-rt builtins

`compiler-rt/lib/builtins/CMakeLists.txt` defines a `cbc` architecture whose source list is the generic C files only (`GENERIC_SOURCES` + `GENERIC_TF_SOURCES`, so `clear_cache.c` and `eprintf.c` are included), without any `*_ARCH_SOURCES` assembly, `cpu_model/x86.c` or `i386/fp_mode.c`, and minus:

| File | Why it is excluded or changed |
|---|---|
| `gcc_personality_v0.c` | `__gcc_personality_v0` is the crt's aborting stub (§1.2) |
| `enable_execute_stack.c` | `mprotect`s a page executable; CBC has no executable guest stack; a reference is a link error |
| `emutls.c` | **kept**: thread-local variables are lowered to `__emutls_get_address` calls (a CBC image has no native TLS segment, `10` §2.2). For `__CBC__` the array deallocation is delayed by one pthread-key destructor round (`EMUTLS_SKIP_DESTRUCTOR_ROUNDS`, as for Bionic), so that `thread_local` destructors run by the `__cxa_thread_atexit` fallback (§2.4) can still use emulated-TLS objects. The wrap hides the image's copy (`isHostAbiInterposer`) so it never interposes the host's libgcc one |
| `atomic.c` | kept; `COMPILER_RT_LIBATOMIC_USE_PTHREAD=OFF`: the 16-byte lock table is a spin lock on the CBC atomics, not pthread mutexes |
| `udivmodti4.c`, `int_lib.h` | under `__CBC__` the x86 `divq` inline asm is not used, and `COMPILER_RT_ALIAS` uses the ELF alias attribute (the target defines `__x86_64__` and `__linux__`, so per-arch `#ifdef`s in generic files are live and were checked one file at a time) |

Detection (because the compile triple is the host triple): `COMPILER_RT_DEFAULT_TARGET_ARCH=cbc` (set by `configure-runtimes.sh`), `-fcbc` in `CMAKE_C_FLAGS` (`base-config-ix.cmake`), or `__CBC__` defined by the compiler (`CompilerRTUtils.cmake`, `detect_target_arch`); a legacy `cbc_*` target triple additionally skips the architecture probe and `crtbegin` (`builtin-config-ix.cmake`). Sanitizers, XRay, libFuzzer, profile, ctx-profile, MemProf, ORC and GWP-ASan are off; the profile runtime would be a separate port (instrumentation callbacks, a file format, a host merge tool). The archive is linked as bitcode **before** instruction selection, so libcalls introduced by instruction selection cannot be resolved from it; the backend expands wide division and conversions in IR instead (`06-backend.md`, `01` §3.5). Because of `-u __emutls_get_address` in the link line, the emutls member is extracted although the calls appear only in code generation.

## 7. Link, LTO and symbol ownership

The link line the driver builds (`CBC.cpp`; the link itself is `24-lld-integration.md`):

```
ld.lld --cbc --crt <prefix>/lib/P/crt-cbc.bc -u __emutls_get_address ... <user inputs>
       [C++: -lc++ -lc++abi | otherwise: <prefix>/lib/P/cbc_can_catch_stub.bc]
       <resource-dir>/lib/P/libclang_rt.builtins.a
```

There is no `-lcbcunwind`; the stub is passed exactly when `-lc++ -lc++abi` is not.

Resolution, applied to every undefined symbol: **(1)** a definition in CBC bitcode (user code, crt, stub, libc++abi, libc++, builtins) wins; **(2)** otherwise the symbol is native and is resolved by the host link of the wrap, with C names only: an unresolved `_Z…` name is the error of §1. This order is what keeps `_Unwind_RaiseException`, `__cxa_throw`, `__cxa_atexit`, `operator new` and `__gxx_personality_v0` off libgcc_s and off the host's libstdc++, even when the host application is a C++ program in whose process those names exist. There is no weak native fallback for them.

LTO runs over libc++ and libc++abi on every C++ link (`-flto` is the CBC default and `-fno-lto` is rejected). Constraints:

* `__cbc_raise` is `noinline`, `noreturn`, and the only `nullcheck`. Inlining it into a caller with an exception region would make that caller catch its own marker (`08` §3). The link also clears `nounwind` on `__cbc_raise`, `__cbc_nullcheck` and the `_Unwind_*` raisers, because the crt is compiled as C (`10` §3.2).
* The raise intrinsic is a state point; nothing deletes it as dead.
* `exception_cleanup` pointers stored in exception headers are CBC function-pointer values (trampoline addresses, relocated by the image fix-ups, `07-ir-passes.md`), never raw code addresses.
* COMDAT merging is on, so there is one `std::exception` type info per image.

`exit` from CBC code runs the crt handlers (C++ static destructors included) and then `_exit`; native `atexit` handlers do not run (`10` §4.4, open item there).

## 8. Threads in a CBC product

### 8.1 Model

A thread of a CBC product is a **real OS thread**. `pthread_create` is the host libpthread's; the CBC start routine is a CBC function pointer, which is the address of its **trampoline** in the host ELF (`25-cbc-native-libraries.md` §8, `25-cbc-native-libraries.md`), so libpthread calls it like any C function. The trampoline enters the engine through `engine_cxx_c2i` (`01-cbc-platform-facts.md`; engine side `cbc-engine/agents/c2_calls.md` §7). On the first entry of an OS thread the engine creates that thread's **thread block** (`thread_local CbcThread`, `cbc-engine/src/runtimesupport/impl/standalone.cpp`): the FCB (zeroed, never moved; `ld.fcb`), the shadow-stack cursor of `alloca` (`04` §5.3, §5.5) and the stack range from `pthread_getattr_np`. Its destructor returns the shadow segments and the FCB when the thread ends. Every activation of the thread shares that block, so a callback sees the `alloca` memory of the activation that called it. Consequences:

* The FCB, hence the EH state and the caught-exception stack (§2.3), and `thread_local` storage (emulated TLS, per OS thread, `10` §2.2) are per thread.
* `pthread_self`, `pthread_join`, mutex ownership, `errno` and glibc's locale state are those of the OS thread. There is no migration of a guest thread in the standalone engine. (Hosted by a Cangjie runtime the thread is attached through the runtime's N2C stub; `cjthread` migration is an open item, §13.)
* Threads created by the host and entering CBC later (a thread pool calling an exported function) get their thread block on their first entry. No registration is required of the host.
* A thread needs a stack of at least about 128 KiB: the engine's overflow check keeps 64 KiB free, and the native callees share the thread stack (`13-engine-changes.md`, standalone thread block). A stack overflow of a CBC thread is a fatal diagnostic, not an exception.

### 8.2 What each libc++/libc++abi facility uses

| Facility | Mechanism |
|---|---|
| `std::thread`, `async`, `jthread` | host `pthread_create`/`join`/`detach` (§8.1); `this_thread::yield`/`sleep_for` use `sched_yield`/`nanosleep` |
| `mutex`, `condition_variable`, `shared_mutex` | host `pthread_mutex_*`/`pthread_cond_*` called from CBC code (`call.c`) |
| `std::call_once` | `libcxx/src/call_once.cpp` (one mutex and one condvar, calls the function itself; no `pthread_once`) |
| function-local statics | `__cxa_guard_*`, `GlobalMutexGuard` (§2.1) |
| EH globals | `&fcb->cxa_globals` (§2.3); the threaded `cxa_exception_storage.cpp` is not compiled |
| `thread_local` | emulated TLS: `__emutls_get_address` (§6) with a per-OS-thread array; destructors by the `__cxa_thread_atexit` fallback, run from a `pthread_key` destructor at thread exit (§2.4); destructors of the main thread's `thread_local` objects run at the end of `exit` |
| per-thread state of libc++ (`__thread_specific_ptr`) and any `pthread_key_create` destructor | the key destructor is a CBC function pointer = trampoline, called by libpthread on the exiting thread |
| `atomic_wait`, `barrier`, `latch`, `semaphore` | `libcxx/src/atomic.cpp`: native `syscall(SYS_futex)` (Linux/Android); not individually tested |
| atomics | ISA atomics up to 64 bits; compiler-rt spin-lock table above that |

C11 `thrd_create` is a native function that calls the start routine itself; the routine is a trampoline too, so it needs nothing (not tested; libc++ does not use it).

### 8.3 Limits

* **Exit-handler table is not thread-safe.** `__cxa_atexit`/`atexit`/`__cxa_finalize` in the crt (`crt-cbc.c`: fixed table of 64 plus a `realloc`ed extension) have no lock. Two threads registering handlers at once (for instance first uses of different function-local statics with destructors on two threads) race. `__cxa_thread_atexit`'s per-thread lists are not affected (§13).
* **`pthread_exit`, cancellation, forced unwind.** `_Unwind_ForcedUnwind` is not defined for CBC; native `pthread_exit`/`pthread_cancel` unwind the OS stack through the interpreter's frames and never unwind CBC frames, so destructors of CBC frames do not run. The thread block and the key destructors (`thread_local` destructors) still run at thread exit (not re-verified by a test). `pthread_cleanup_push` regions are not supported.
* **`fork`.** `pthread_atfork` is a link error (`10` §3.5). `fork` in a multi-threaded process leaves the other threads' thread blocks in the child, as in any process; unsupported as such.
* **Signals.** A CBC function as a signal handler (asynchronous entry) is unsupported (`10` §3.5); `pthread_kill` is a plain native call. A first entry of a thread from a signal handler is also unsupported (the thread block is created lazily with allocation).
* **`exit` is process-wide.** Other threads die inside whatever native call they are in, and their `thread_local` destructors do not run (as in native C++).
* **OpenMP, GCD.** `-fopenmp` is a driver error (`err_drv_cbc_fopenmp`); callbacks from a runtime-created thread work like any host thread (§8.1) but are untested.

## 9. Build structure

The scripts, directories and the install layout are specified in `10-linker-and-runtime.md` (§7 build, §8 packaging); this section holds what is specific to the C++ libraries.

### 9.1 The CBC runtimes build

`build.sh <debug|release> [x86_64|aarch64]` configures (once) and builds `runtimes/` with `configure-runtimes.sh`, using the just-built and installed clang. Everything library specific in that cmake invocation:

* **Compile triple.** `CMAKE_C(XX)_COMPILER_TARGET` is the **host** triple (`x86_64-unknown-linux-gnu`, or `aarch64-linux-android<API>` with `CMAKE_SYSROOT` = the NDK sysroot) and `CMAKE_C(XX)_FLAGS="-fcbc -Wno-cbc-unsupported"`: CBC is the host triple plus `-fcbc` (`26-cbc-as-native-flavor.md`), and a CBC `-c` always yields bitcode, so every object and archive member is bitcode. `CMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY` because a CBC compile cannot link a host test executable. `LLVM_ENABLE_RUNTIMES="compiler-rt;libcxx;libcxxabi"`; the compiler build's own `LLVM_ENABLE_RUNTIMES` is empty, and nothing in the tree builds a host libc++ for the compiler.
* **Where the cmake files recognise CBC** (§10): `-fcbc` in `CMAKE_CXX_FLAGS`/`CMAKE_C_FLAGS`, or a compiler target matching `^cbc` (legacy spelling), or `COMPILER_RT_DEFAULT_TARGET_ARCH=cbc`. A configuration that is none of these builds a native library.
* **Unwinder.** `LIBCXXABI_USE_LLVM_UNWINDER=OFF` and `LIBCXXABI_USE_COMPILER_RT=ON` go together. With the unwinder off and compiler-rt off, `libcxxabi/src/CMakeLists.txt` links `libgcc_s` whenever `check_library_exists` finds it, and a probe that runs a CBC clang could find the host's: the unwinder of that library would walk the OS stack. For CBC, `libcxxabi/CMakeLists.txt` therefore **forces** both values and rejects an explicit `LIBCXXABI_USE_LLVM_UNWINDER=ON` with a fatal error; `libcxxabi/cmake/config-ix.cmake` skips the `libgcc`/`libgcc_s`/libc probes (`LIBCXXABI_HAS_GCC_S_LIB` false). The default `ON` of upstream, together with an empty `LLVM_ENABLE_RUNTIMES`, is fatal for any non-CBC configuration without libunwind; that check is untouched.
* **Compiler-rt.** `COMPILER_RT_DEFAULT_TARGET_ARCH=cbc`, builtins only, `COMPILER_RT_BAREMETAL_BUILD=OFF`, `COMPILER_RT_EXCLUDE_ATOMIC_BUILTIN=OFF`, `COMPILER_RT_LIBATOMIC_USE_PTHREAD=OFF`; `COMPILER_RT_INSTALL_LIBRARY_DIR=<resource dir>/lib` (`get_compiler_rt_target` maps arch `cbc` to the directory `cbc.<triple>` without the Android API level).
* **Install.** `LLVM_ENABLE_PER_TARGET_RUNTIME_DIR=ON` with `LIBCXX(ABI)_INSTALL_LIBRARY_DIR=lib/P` and `LIBCXX(ABI)_INSTALL_INCLUDE_TARGET_DIR=include/P/c++/v1` overridden (`P = cbc.<host triple>`), because the real compile triple is the host triple and would otherwise install into the native locations; `build.sh` fails if `libc++.a`/`libc++abi.a` appear in `lib/`, `lib/<triple>` or `lib/<triple><API>`. The generic headers install to the shared `include/c++/v1`; only `__assertion_handler` depends on options, hence the pinned assertion/hardening options (§5.1) and the `cmp` check against `libcxx/vendor/llvm/default_assertion_handler.in`.
* **Not part of this cmake:** `crt-cbc.bc`, `cbc_can_catch_stub.bc`, `unwind.h`, `floatn.h` and `libcbc-main.a` come from the compiler install (`llvm/tools/cbc-ld/CMakeLists.txt`); `build.sh` then checks that all files of §1.1 and `10` §6 exist. The cmake options of the runtimes must never include `BUILD_SHARED_LIBS=ON` for CBC: the archives are static bitcode, and a shared `libc++.so` for CBC would be a native DSO the engine cannot execute as guest code.

### 9.2 Native runtimes next to the CBC ones

For `aarch64`, `build.sh` also builds the **native** Android AArch64 runtimes from the same tree with the fresh clang (`configure-native-runtimes.sh`, build directory `build-native-runtimes-aarch64-release`): compiler-rt builtins, libunwind, libc++abi and libc++ with the LLVM unwinder **on**, threads on, and `LIBCXX_ABI_NAMESPACE=__ndk1` as in the NDK, so that native products (for instance the native CJMP engine) use the same compiler and library sources. They install to `lib/aarch64-unknown-linux-android<API>` and `include/aarch64-unknown-linux-android<API>/c++/v1`, share `include/c++/v1` with the CBC runtimes and use the same pinned assertion options. They are a different library from the CBC archives (inline namespace `__ndk1` against `__1`, a real unwinder, native code).

## 10. Source changes under `__CBC__` or a CBC cmake condition

| Location | Change |
|---|---|
| `libcxxabi/src/cbc_eh_select.cpp` (new) | `__cbc_can_catch`, `__cbc_matches_filter` (§2.2) |
| `libcxxabi/src/cbc_exception_storage.cpp` (new) | `__cxa_get_globals`, `__cxa_get_globals_fast` over the FCB (§2.3) |
| `libcxxabi/src/cxa_exception.cpp` | `__cxa_begin_catch` calls `__cbc_eh_caught()` (§4) |
| `libcxxabi/src/cxa_thread_atexit.cpp` | the portable fallback is always used (§2.4) |
| `libcxxabi/src/demangle/ItaniumDemangle.h` | `long double` literals printed as their mangled payload |
| `libcxx/src/{algorithm,charconv,string}.cpp` | `_LIBCPP_HAS_LONG_DOUBLE` gate (default 1 when unset) around the long-double definitions |
| `libcxx/include/istream`, `__ostream/basic_ostream.h`, `__locale_dir/num.h`, `__locale_dir/money.h` | long-double operators and facet members hidden (§5.4) |
| `compiler-rt/lib/builtins/CMakeLists.txt` | the `cbc` list (§6) |
| `compiler-rt/lib/builtins/emutls.c`, `int_lib.h`, `udivmodti4.c` | delayed emutls deallocation; ELF alias; no `divq` asm (§6) |
| `libcxxabi/CMakeLists.txt`, `cmake/config-ix.cmake`, `src/CMakeLists.txt` | forced `LIBCXXABI_USE_LLVM_UNWINDER=OFF`/`LIBCXXABI_USE_COMPILER_RT=ON`, fatal error on a requested LLVM unwinder, no `libgcc`/`libgcc_s`/libc probes, `-Wno-cbc-unsupported`; the source list of §2 (`cbc_*.cpp` instead of `cxa_exception_storage.cpp`/`cxa_personality.cpp`; `cxa_thread_atexit.cpp` with threads on) |
| `libcxx/CMakeLists.txt`, `cmake/config-ix.cmake` | forced `LIBCXX_ENABLE_ABI_LINKER_SCRIPT=OFF`, `LIBCXX_USE_COMPILER_RT=ON`, `-Wno-cbc-unsupported`; the `LIBCXX_ENABLE_LONG_DOUBLE` source gate; `LIBCXX_HAS_PTHREAD_LIB`/`_RT_LIB`/`_ATOMIC_LIB` = `NO` |
| `compiler-rt/cmake/*` | detection by `-fcbc`/`__CBC__`/`COMPILER_RT_DEFAULT_TARGET_ARCH=cbc`; `get_compiler_rt_target` (§6) |
| `llvm/tools/cbc-ld/crt/{crt-cbc.c,cbc_can_catch_stub.c,unwind.h}` | the unwind entry points, personality stubs, can-catch stub, header (§1.2, §3); `llvm/tools/cbc-ld/CMakeLists.txt` builds and installs them per flavour |
| `clang/lib/Driver/ToolChains/Linux.cpp`, `CBC.cpp` | include order (§5.1), `-stdlib=libc++` only, `-lc++ -lc++abi` or the stub (§7), default `-femulated-tls`, `-fno-common`, `-fvisibility=hidden` for `-fcbc` compiles (`09`) |

In `libcxx/src` only `algorithm.cpp`, `charconv.cpp`, `string.cpp` (and the Windows locale shim) carry the `_LIBCPP_HAS_LONG_DOUBLE` gate of `LIBCXX_ENABLE_LONG_DOUBLE` (§5.1); no other library source is edited, and no header is edited speculatively (a header that fails because of host inline asm gets a `__CBC__` guard when it happens).

## 11. Tests

No upstream libc++ or libc++abi lit configuration exists for CBC in the tree (`libcxx/test`, `libcxxabi/test` have no CBC target): the libraries are validated by the end-to-end examples and by building and running the CJMP engine (`35-cjmp-engine-port.md`, `38-building-cjmp-engine-with-cbc.md`).

How to run: `cbc-stdlib-tests/run.sh` (x86-64; builds and runs every example of `c/` and `cxx/` as CBC PIE executables; `10` §6), `cbc-stdlib-tests/run-android.sh` (AArch64 device, same examples as CBC shared libraries called by a native driver). Examples that cover this document, all in `cbc-stdlib-tests/cxx/`:

| Area | Examples |
|---|---|
| throw and catch, unwinding, destructors on unwind | `throw.cpp`, `unwind.cpp`, `catch_base.cpp` (catch by base with adjusted pointer), `runtime_error.cpp` (`std::exception` hierarchy of libc++abi) |
| RTTI, `dynamic_cast` | `rtti.cpp` |
| `operator new`/`delete`, handlers | `new-delete.cpp` |
| static construction, destruction, `atexit` | `static_init.cpp`, `ctor-assoc-data.cpp`, `atexit.cpp`, `iostream.cpp` (init sentries and their `__cxa_atexit`) |
| threads, `thread_local` | `threads.cpp` (4 threads, mutex, `call_once`, thread-safe local static, `thread_local` destructors, condvar, `async`/`promise`, detach), `thread_local.cpp` (per-thread instances, destruction before `join` returns) |
| library | `string`, `vector`, `map`, `unordered_map`, `algorithm`, `optional`, `variant`, `shared_ptr` (atomic refcounts), `chrono`, `complex`, `limits`, `span`, `tuple`, … |

The lit tests of the exception lowering are in `llvm/test/CodeGen/CBC` (`08` §9). The negative checks that exist: the driver include order (`clang/test/Driver/cbc-android.cpp`), the `-stdlib=` error, the native-C++-symbol link error, and the guard rails of `build.sh`.

## 12. Risks

| # | Risk | What goes wrong | Mitigation |
|---|---|---|---|
| 1 | `LIBCXXABI_USE_LLVM_UNWINDER=OFF` configured without `LIBCXXABI_USE_COMPILER_RT=ON` | configure finds the host `libgcc_s`; a throw would unwind the host stack | the cmake forces both for a CBC configuration (§9.1) |
| 2 | host libc++/libstdc++ headers or symbols picked up | guest throw walks OS frames; ABI mismatch | include order of the driver (§5.1); CBC definitions win, `_Z…` undefined is an error (§7); the wrap hides interposing stubs (§1.3) |
| 3 | `__cbc_raise` inlined by LTO | a frame catches its own marker | `noinline` in the crt (§7); the whole program is one LTO module and the `cxx` examples (§11) run through the default pipeline |
| 4 | `struct __cbc_fcb` in `cbc_exception_storage.cpp` drifts from `crt-cbc.c` | EH globals read at the wrong offset | the two copies are commented as matching (§2.3); no compile-time check yet (§13) |
| 5 | a flavour that defines `__USING_SJLJ_EXCEPTIONS__` or EHABI macros | `cxa_exception.cpp` and `unwind.h` switch layouts | do not define them (§3.1) |
| 6 | single-phase unwind surprises a test that expects `terminate` without destructor side effects | a destructor runs | accepted (§3.3) |
| 7 | the exit-handler table is not thread-safe | lost or corrupt registrations with concurrent first uses of statics | §8.3, §13 |
| 8 | `__cxa_call_unexpected` has no definition | a violated dynamic exception specification calls the host's function | §2.5, §13 |
| 9 | upstream library updates (rebases) conflict with the guarded edits | silent behaviour change | edits are listed in §10; `libcxx/src` has only the long-double gate; `build.sh` checks `__assertion_handler` |

## 13. Open items and potential improvements

| Item | Note |
|---|---|
| `__cxa_call_unexpected` is undefined on CBC (§2.5) | Dynamic exception specifications (`throw(T)` in `-std=c++98/11/14`) compile to a filter pad that calls it; the symbol is a plain name and would resolve against the host's runtime. Minimal fix: define it in `cbc_eh_select.cpp` as `__cxa_begin_catch(exn); std::unexpected(); std::terminate();` (about 10 lines; a replacement unexpected handler that rethrows a permitted type would still not be honoured). Full semantics need the filter's type list at the call (a `CBCLowerEH` change) |
| the crt exit-handler table has no lock (§8.3) | spin lock with the CBC atomics around `__cxa_atexit`/`__cxa_finalize`, about 15 lines in `crt-cbc.c`; a test registering from several threads |
| `struct __cbc_fcb` is duplicated in `cbc_exception_storage.cpp` and `crt-cbc.c` | add a `static_assert` on `offsetof(cxa_globals)` in the libc++abi copy against a constant exported by `unwind.h`, or move the struct into a header the crt installs |
| no upstream test suite runs on CBC | a lit configuration whose executor compiles with `-fcbc` and runs the PIE (`cbc-stdlib-tests/run.sh` shows the recipe) would give libc++/libc++abi coverage; large (the executor, per-test flags, the expected-failure list) |
| `std::cout << long double` fails at link time (§5.4) | hiding the two in-class declarations (`basic_ostream.h`, `istream`) under `__CBC__` would make it a compile-time error; two lines. Real support would need `long double` formatting in host code (`to_chars`/`strtold` are native, so a native fallback of the operators is conceivable) |
| a no-exceptions libc++ flavour for size | `LIBCXX_ENABLE_EXCEPTIONS=OFF` with `cxa_noexception.cpp` is a cmake switch because the design has no personality or unwinder; needs a second archive pair and a driver switch; the saving is not measured (see `39-cjmp-engine-size.md`) |
| hosted mode: cjthread migration and blocking calls (§8.1) | emulated TLS and `errno` are per OS thread while the FCB of a hosted activation is per fiber; whether a cjthread that migrates between OS threads during a CBC activation can observe inconsistent `thread_local` values, and whether a CBC thread blocked in `pthread_cond_wait` stalls Cangjie GC, is an engine/runtime question (`10` §2.2, `01-cbc-platform-facts.md` §5.2); not tested |
| `pthread_exit`/cancellation (§8.3) | a crt wrapper that runs CBC-side cleanups (the `thread_local` destructor list) before the native call would make `pthread_exit` from CBC code clean; not designed in detail; not tested |
| `__cxa_thread_atexit` fallback limits (§2.4) | the main thread's `thread_local` destructors run when a static object is destroyed, later than the standard wants, and dso-handle bookkeeping is ignored; a CBC-specific implementation in the crt (list per FCB, run from the thread's exit path) would remove both, at the cost of a second `__cxa_thread_atexit` owner |
| AArch64 builtins | `clear_cache.c` contains inline asm for `__aarch64__` (`mrs ctr_el0`, `dc cvau`, `ic ivau`) and is part of the `cbc` list for both flavours; a reference is expected to be compiled to host code by the per-function fallback (`31-native-functions.md`); not re-verified |
