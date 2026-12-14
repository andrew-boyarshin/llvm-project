# 46 — Selectively compiling functions to native code when that is smaller

Status 2026-12-14: **measured for C functions, not implemented as a feature, not run on a device.** Toolchain at `51101aaacd42`, keels work tree `~/work/keels`, the image installed in the CJMP SDK as the baseline (33.18 MiB stripped). Sizes follow `39-cjmp-engine-size.md` §10.

Contents: 1 Mechanism · 2 Where the two forms cost bytes · 3 Estimate over all paired functions · 4 Experiment · 5 What blocks C++ · 6 Design · 7 Risks and tests.

## 1. Mechanism (exists)

`[[clang::cbc(native)]]` and `--cbc-mode-list` (`31-native-functions.md`) already compile chosen functions to AArch64 inside the product: the CBC link partitions the module, clones internal callees, shares globals through pointer slots and reaches natives through the native table (`34-native-symbol-table.md`). Selecting functions by size needs no new code to try: a mode list with `fun:<linkage name>` lines.

## 2. Where the two forms cost bytes

| Bytecode function | Native function |
|---|---|
| instructions in the image | AArch64 text (32-byte aligned section, host O2 pipeline) |
| code-object header about 10, definition 18, hash entry 6, token about 5 | native-table entry (name string and pointer) if bytecode calls it |
| stub 8 if address-taken or exported | a stub for every bytecode function it calls |
| pointers in its data: the image relocation blob (4 bytes each) | `.rela.dyn` RELA records, 24 bytes each, plus `.data.rel.ro` |
| identical code folded (doc 45) | clones of internal and `linkonce_odr` callees are duplicated |

## 3. Estimate over all paired functions

85 065 of 149 060 methods pair by normalised name with a symbol of the unstripped same-source native library (14.91 MiB of code bytes paired, 8.33 MiB unpaired). For each pair: saving = (bytecode bytes + 39) − (native size rounded to 4 + overhead), summed where positive.

| Overhead per function | Functions | Estimated saving |
|---|---:|---:|
| none | 74 049 | 5.06 MiB |
| 32 bytes | 53 917 | 3.04 MiB |
| 32 bytes + mangled name | 9 935 | 1.80 MiB |

At 32 bytes and a margin above 256 bytes: 2 303 functions, 1.57 MiB. These are **upper figures**: native sizes come from a different link (ThinLTO, `-Oz`, other inlining), the selection keeps only the favourable side of the noise, and many functions cannot be native (§5). The experiment below reached 40–55 % of the estimate.

## 4. Experiment (C source files only)

Candidates restricted to symbols defined by `.c` translation units (1 783 objects), link with the flags of `build-keels-cbc.sh`. 98 candidates of the first round were rejected and dropped.

| | baseline | margin > 32 | margin > 256 |
|---|---:|---:|---:|
| functions in the mode list | 0 | 1 920 | 490 |
| stripped file | 33.18 MiB | **32.91** | 32.95 |
| deflate-6 | 10.91 | 10.88 | 10.89 |
| saving | | **0.27 MiB** | 0.23 |
| predicted by §3 for the same functions | | 0.53 | 0.40 |

Balance for margin > 32 (MiB): image and constants −1.61, `.text` +1.11, `.rela.dyn` +0.10, `.data.rel.ro` +0.12. Native table 342 → 1 519 entries. The native text is close to the prediction (1.00 MiB of native sizes); what the estimate missed is the relocation records and relro of the data that moved with the functions. 490 functions give 85 % of the saving of 1 920, so only large margins are worth it.

Cheap improvement, not tried: `-Wl,--pack-dyn-relocs=android+relr`, which the original library uses; it would recover most of the 0.10 MiB of `.rela.dyn`.

## 5. What blocks C++

Trying the margin > 256 set over all languages (2 303 functions):

* **Exception handling.** 130 candidates contain `invoke`/`landingpad`; a native function may not (doc 31 §4.2). This is inherent until host EH and CBC exception regions interoperate.
* **Data rules of N2.** Native data whose initializer takes the address of a variable shared with bytecode is an error: 100 such errors (`typeinfo`, `vtable`, VTT, construction vtables), also with `--cbc-native-clone=none`. Needs those initializers to be filled at start-up through the pointer slots, or the metadata to stay on the bytecode side and be referenced through the slot.
* **Thread-local variables** shared by both sides (emulated TLS against native TLS).

Extrapolating the C result, C++ could add roughly 0.5–1 MiB once the data rule is lifted. This is a guess from a ratio, not a measurement.

## 6. Design, if adopted

1. The list is an input of the link, not of the source: a script (`hybrid.py` of the experiment, to be moved next to `size_review.py`) reads the `-Map` of a CBC link and the symbol sizes of a native build and writes a mode list with a margin (start at 256 bytes).
2. The linker reports rejected candidates and demotes them instead of failing (`--cbc-mode-list` entries marked as hints), which removes the iteration.
3. Better later: the linker decides itself, compiling a candidate both ways. It needs no native reference build but costs link time.
4. Exclude functions on hot native↔bytecode edges (`-Wcbc-native-hot`).

## 7. Risks and tests

Native code is faster than interpreted code, but each native→bytecode call goes through a stub. Neither speed nor correctness of the experimental images was measured: they link, and were not installed or run. Before adoption: run the keels app on a device with the list, `cbc-stdlib-tests/run-android.sh` with a list, and compare start-up time.
