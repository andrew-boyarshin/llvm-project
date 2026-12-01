# 33 — CBC native escape hatches: overview of docs 30–32

Problem: with `-fcbc`, any x86/AArch64 vector intrinsic, inline assembly, or exotic primitive type
(`long double`, `__float128`, `_Float16`, vector parameters) stops the build, the intrinsic headers
are replaced by empty stubs, and assembly files cannot be linked. These documents design the way out
in two levels plus the linking foundation. Docs 01–29 describe the existing CBC implementation; nothing in 30–32 is implemented yet.

| Doc | Content |
|---|---|
| [30-native-inputs-and-asm.md](30-native-inputs-and-asm.md) | Link `.S`/`.s`, native `.o`, native archives into a CBC product; symbol-flow rules between bytecode and native inputs (`dlsym` visibility, N2C stubs, errors); deferred-link argv; AArch64/Android notes |
| [31-native-functions.md](31-native-functions.md) | **Level 1.** `[[clang::cbc(native\|bytecode\|auto)]]`, the mode list file (`-fcbc-mode-list`, `SpecialCaseList` format), module partition at link time, calls/addresses/data/ctors across the boundary, host code generation of the native part |
| [32-auto-native-fallback.md](32-auto-native-fallback.md) | **Level 2.** Catalogue of unsupported constructs (verified by experiment), one shared predicate, classifier pass that runs at `-c` *and* at link, no inlining "infection", removing the intrinsic stubs, policy knobs, tests, delivery order |

## Decisions in one page

1. The product is already a host ELF with a deferred native link, so native code needs **no new
   artifact**: the native part is one more object in that link (30, 31 §9).
2. ELF objects/archives on a `--cbc` link line become *native inputs*, forwarded in order; symbol
   interplay is analysed with `llvm::object`, never by mixing them into the CBC `elf::Ctx` (30 §3–§4).
3. Mode is a per-function property: attribute > classification, and a **list file overrides
   both** so third-party code can be re-moded without patching (31 §2).
4. The split into bytecode/native modules happens **before** optimization at link time; the
   prelink inliner is kept out by TTI plus an explicit `always_inline` propagation (31 §3.1, 32 §3).
5. Shared globals are reached from native code through `__cbc_image_base + offset`; without this
   Level 2 cannot handle the common "cpuid helper writes a flag" case (31 §6, 32 §6).
6. Constructors always stay in the bytecode static-init sequence, so no native code runs before the
   CBC image exists (31 §7).
7. Level 2 is "Level 1 + a classifier"; the same predicate replaces the three inconsistent
   rejection sites (Sema warnings, `CBCRejectUnsupportedIR`, ISel aborts) (32 §1.1).
8. Delivery order: 30 → 31 (N1, then N2) → 32 (32 §11). 32 must not precede N2.

## Verified facts these documents rely on (2026-12-01)

* `clang -fcbc -c x.S` yields an ELF object; the CBC link then rejects it (`lld/ELF/Driver.cpp`).
* `#include <immintrin.h>` under `-fcbc` yields an empty stub while `__SSE2__` is defined, so
  `__m128` is undeclared (`llvm/tools/cbc-ld/crt/include/`).
* Inline asm in a `static inline` helper is reported against `main`: clang's prelink inliner
  already merged it.
* `_Float16`/`__bf16` arithmetic aborts in ISel (`CBC cannot select`), ifunc and non-empty asm are
  rejected by `CBCRejectUnsupportedIR`; module asm yields obscure MC errors.
* Real x86 intrinsic headers lower many intrinsics to generic vector IR (scalarized by CBC ISel);
  only target-intrinsic ones (`llvm.x86.*`) need native code.
* `PassBuilder`'s constructor calls `TargetMachine::registerPassBuilderCallbacks`; clang and lld
  both build their `PassBuilder` with the CBC target machine.
* The inline cost model decides `always_inline` before target attribute compatibility.

## Not verified (listed as open questions in the documents)

* Stack-argument native→CBC stubs (`agents/29` says supported; `cbc-stdlib-tests/remaining-issues.md`
  still lists it as future work).
* Behaviour of the "compile+link OK" constructs when *run* (prefetch, readcyclecounter, cpu_supports).
* `dlsym` of hidden-versioned aliases on bionic.
* Call latency in both directions (needed for the AArch64 SIMD default).
