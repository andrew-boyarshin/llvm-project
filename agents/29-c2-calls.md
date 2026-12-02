# 29. C2 calls: LLVM places everything, calls name only the callee

Status: **implemented** (2026-11-30). The engine-side design, with the reasoning and the decision log, is
`cbc-engine/agents/c2_calls.md`; this note is the compiler-side summary and the list of what older documents of this
directory say that is no longer true.

## 1. The contract

A call is "set up the machine state of a host C call, then transfer". The backend does all of it:

| Item | Rule |
|---|---|
| Integer / pointer arguments | `IR1..IR6` (x86-64) / `IR1..IR8` (AArch64), by `CC_CBC_X64` / `CC_CBC_A64` |
| Float arguments | `FR0..FR7` |
| Stack arguments | untyped slots `0..K-1` (8 bytes each; `byval` copies word by word; 16-byte aligned values start at an even slot), read by the callee through the tail register (`IR7` / `IR10`) |
| Indirect result (`sret`) | x86-64 `IR1` as the first integer argument; AArch64 `IR9` (= `x8`) |
| `__int128` | System V: two consecutive registers, or both halves on the stack (the remaining registers stay free); AAPCS64: an even/odd register pair, or the stack with every integer register used up (`CC_CBC_Int128_*`) |
| AArch64 homogeneous aggregates, `[N x i64]` | all members in consecutive registers of their class or all on the stack (`CC_CBC_Block_A64`; a block of `float` members on the stack is rejected) |
| x86-64 `{float, float}` | one `<2 x float>` in the low half of an SSE register: CBC has no vectors, so it is one 64-bit FP register (`getRegisterTypeForCallingConv`) |
| Results | `IR1, IR2, FR0, FR1`; AArch64 also `FR2, FR3` (HFAs of up to four members). The return instruction lists the registers that carry the result (`RET` / `FRET` operands become implicit uses) |
| Clobbers | one register mask for every call (all volatile registers and the tail register) |
| Wide integers | division and floating-point conversions wider than 64 bits are expanded in IR (`setMaxDivRemBitWidthSupported(64)`), because compiler-rt is linked as IR *before* instruction selection and a libcall introduced by it could not be resolved |

## 2. Instructions

* `call.c @name, stackWords` (`CallC`): `name` is a string-pool offset (a 5-byte padded ULEB patched by the file
  writer, `CBCCompiledMethod::NameRelocs`), `stackWords` the outgoing stack words of this call.
* `call.c.indirect reg, stackWords` (`CallCIndirect`): a function pointer in a register.
* `ld.fnptr dst, @name`: the trampoline address of a function of the image, or the resolver's value of a foreign one.
* `ld.native dst, #i` (`RegSymGroup` selector 5, `agents/34`): the address of entry *i* of the host ELF's native table, for a function or a variable that the product itself defines (native inputs, the partition's `__cbc_nat.*` functions and `__cbc_shared.*` slots). A call to such a function is `ld.native` followed by `call.c.indirect`.

No method references, FOREIGN definitions, signatures or `Location` lists are written for C calls; every method
definition carries the shared `FUNCTIONAL(0 params, I64)` term and, for exports, the `EXPORTED` flag (`0x8000`). The
entry and data types are named `$cbc.ex:Entry.<hash>` / `$cbc.ex:Data.<hash>` (the hash covers method names and code
sizes) so that two images in one process never resolve each other's members.

## 3. Host ELF (lld wrap)

Every image has a host ELF (shared object or executable): a 16-byte trampoline table (section `.cbc.tramp`), the
descriptor `__cbc_host`, the handle array and one universal C2I stub. Libraries the native symbols come from are
`DT_NEEDED` (`--no-as-needed`), `-z nodelete`. Options: `--cbc-host-only` (no embedded CBC, for a CBC that is
downloaded and registered with `engine_add_cbc_buffer`) and `--cbc-emit=<file>` (also write the CBC image). No
Cangjie runtime is linked or needed.

## 4. Tests

`cbc-stdlib-tests/run.sh` (examples + GCC torture), `standalone/run.sh` (embedded library, remote CBC, executable
calling a library, no runtime, unresolved symbol), `abi-parity/run.sh` and `run-android.sh` (every call direction
between native code and CBC for about forty signatures; the arm64 variant runs on a device), `llvm/test/CodeGen/CBC`.

## 5. What older documents say that is obsolete

| Document | Obsolete |
|---|---|
| `01` §3 | the engine places arguments by signature order; `sret` handling |
| `02` | `call.direct dst, @mref` / `call.indirect` encodings and `Location` lists |
| `03` | method references, FOREIGN definitions, signature terms for calls, `foreignLibs` / `aot_deps` for ClangCBC |
| `04` §5, §7, §9 | lowered signatures and locations on calls; the N2C stubs |
| `06` §5 | `byval` is no longer an open design: implemented in the CC tables and `LowerCall` |
| `07` | `CBCLowerByVal` was retired |
| `10`, `24`, `25`, `cbc_native_stubs_25b_*` | per-export N2C stubs, `engine_load_buffer`, the runtime dependency of DSOs |
| `13` §6–§9, §13 | the rebased C1 design |
| `21` | the engine models aggregates and `byval` for C calls (it does not) |
| `22` | signature matching for C calls (calls are by name) |
