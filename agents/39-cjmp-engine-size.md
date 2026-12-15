# 39 — Size of the CBC build of libkeels_android.so against the native one

Status 2026-12-15. Everything below was measured on the installed libraries and on a relink of the current bitcode (`~/work/keels`) with the toolchain at `51101aaacd42` and cbc-engine at runtime interface v6. Sizes are mebibytes (1 MiB = 1 048 576 bytes). This document states only what holds today; the corrections and refuted claims of earlier revisions are in git history, and the numbered sections that docs 40–45 cite (`39 §3.2`, `§7`, `A.2`) refer to that history (`git show 1418389915f0:agents/39-cjmp-engine-size.md` is the last revision with the old numbering).

Contents: 1 Setup · 2 Current sizes · 3 What has been done · 4 Where the gap is · 5 What remains · 6 What "match" means · 7 Open experiments · Appendix A reproducing.

## 1. Setup

Both libraries are the keels UI engine for Android arm64, built from the same translation units (doc 38). The native one is the engine's own GN build (`-Oz`, `-flto=thin`, `--icf=all`, version script). The CBC one is `clang -fcbc` per unit to bitcode, then one `ld.lld --cbc` link with the same version script, `--gc-sections`, `--cbc-short-names` and `--icf=all`. Code generation of the bytecode happens in that link, so a change of the writer needs a toolchain rebuild and a relink, not a recompile of the units. The link runs the whole-program `default<O2>` pipeline on the merged module (`lld/CBC/CBCLink.cpp`).

`libcbcengine.so`, the interpreter, is a separate library next to `libkeels_android.so`.

## 2. Current sizes

| Library | MiB | Deflate-6 |
|---|---:|---:|
| Original `libkeels_android.so` (SDK `android.original/`) | 21.90 | 9.47 |
| CBC `libkeels_android.so`, stripped, installed | **33.18** | **10.91** |
| `libcbcengine.so` | 0.67 | |
| Ship set CBC (both libraries) | 33.85 | |

Gap of the library: +11.28 MiB raw (1.51 ×), +1.44 MiB deflated (1.15 ×). A same-source native build of this tree (`CJMP-Engine/out/keels/...`, 21.96 MiB without its `.gnu_debugdata`) agrees with the original.

CBC sections, loadable, 4 KiB and up (`.bss` is not in the file):

| Section | CBC (MiB) | Original (MiB) |
|---|---:|---:|
| `.rodata` (the image, plus 0.56 of ICU data) | 32.37 | 2.34 |
| `.cbc.tramp` (66 275 stubs of 8 bytes) | 0.51 | none |
| `.text` (342 native-table entries, NEON, `long double`, assembly) | 0.11 | 17.10 |
| `.data.rel.ro`, `.rela.dyn`, `.eh_frame` | about 0 | 1.60, 0.41, 0.12 |
| `.dynsym` + `.dynstr` | 0.14 | 0.15 |

The image (`size_review.py image`; 149 060 methods, 34 278 of them folded into others):

| Image contents | MiB | Deflate-6 |
|---|---:|---:|
| Instructions | 22.00 | 8.16 |
| Data blobs (data image and its relocation records) | 4.13 | 0.73 |
| Method definitions (18 bytes each) | 2.56 | 0.69 |
| Code-object headers ("prologue") | 0.99 | 0.13 |
| Type definition (name → method hash) | 0.85 | 0.33 |
| Strings (tokens, 2 310 exported names, other text) | 0.78 | 0.33 |
| Exception tables | 0.24 | 0.02 |
| Safepoint maps, stack maps | 0.22 | |
| **Image** | **31.81** | |

## 3. What has been done

Each item is implemented, measured on the keels image and installed in the CJMP SDK. The first image was 63.26 MiB unstripped.

| Change | Effect |
|---|---|
| `llvm-strip --strip-all` in the install stage | −10.52 MiB |
| No empty safepoint records; the engine synthesizes them (doc 42) | −2.81 MiB |
| Short method tokens, `--cbc-short-names` (doc 40 A) | −14.27 MiB |
| 8-byte trampolines (doc 43 T1) | −0.50 MiB |
| Identical code folding, `--icf=all` level 1 (doc 45) | −1.98 MiB |
| `-Wl,--pack-dyn-relocs=android` as the original library (`build-keels-cbc.sh`) | −8 KB on the all-bytecode image; −97 KB when functions are native (doc 46) |
| cbc-engine rebased onto upstream master, interface v6 | `libcbcengine.so` 0.89 → 0.67 MiB; the image is unchanged |

Together: 49.94 MiB (stripped, with the first two items) → 33.18 MiB; deflated 13.03 → 10.91. Verified: lld tests, the C stdlib tests (6 600), the engine unit tests, and the test app on a phone (one screen; start-up time, memory and a collection under load were not measured).

## 4. Where the gap is

The +11.28 MiB of the library, by component:

| Component | CBC | Original | Difference |
|---|---:|---:|---:|
| Instructions | 22.00 | `.text` 17.10 | **+4.90** |
| Structure the native library does not have: definitions 2.56, hash 0.85, headers 0.99, strings 0.78, exceptions and maps 0.46, stubs 0.51; minus the original's `.eh_frame` 0.12 | 6.15 | 0.12 | **+6.03** |
| Data (blobs 4.13 + ICU 0.56; original `.rodata` + `.data.rel.ro` + `.data` + `.rela.dyn`) | 4.69 | 4.39 | +0.30 |
| Native fallback `.text` | 0.11 | | +0.11 |
| **Total** | | | **+11.34** (rounding) |

Facts that explain the instructions and that remain true:

* Per function the bytecode is not larger than AArch64 on the whole: over the 85 065 methods that pair by name with the native build, the weighted ratio is 0.985. Small functions are larger (under 32 bytes of native: 20.6 against 10.8 bytes on average, ratio 1.9; accessors and thunks), functions of 64–256 bytes and over 1 KiB are smaller (0.87–0.96). The remainder of the gap is in what does not pair: 63 995 methods with 8.33 MiB of code.
* `__cbc_image_init.N`: 161 methods, 1.39 MiB, generated start-up code that stores about 159 500 function pointers into the data image one by one. The native library does the same with packed relocations (0.41 MiB). Doc 44.
* The remaining 3 MiB beyond that and beyond folding is spread evenly over the families (Keels, libc++, other C++, C: CBC is 15–22 % larger in each). It has no explanation yet (§7).
* Names do not pair by exact text for libc++: the CBC libc++ is `std::__1` with the ABI tag `B11n240000qn17`, the NDK's is `std::__ndk1`. Normalised, 85 065 pair instead of 70 354.

Facts about structure:

* A call names its callee: the operand of `call.c` and `ld.fnptr` is the string-pool offset of the callee's name and the engine resolves it by hash lookup in the type definition. So the names cannot be removed without changing calls (doc 40 B, doc 41).
* The fields of the method definition and the code header are fixed fields of the record that the engine decodes. Shrinking them is a format change and an engine change (doc 41).
* Of the 66 275 stubs, 64 312 are hidden stubs of address-taken functions (vtable entries, callbacks). They exist whatever the visibility.
* Visibility flags do not change the size. The version script is applied before the GC (`lld/CBC/CBCLink.cpp`), and the GC removes 96 132 definitions; `-fvisibility=default` in `compile.py` is only there to keep listed symbols exported.
* libc++ is built with `LIBCXX_HARDENING_MODE=none`, as the NDK's is.

## 5. What remains

| Opportunity | MiB raw | Kind of number | Needs |
|---|---:|---|---|
| Format v2: flat method table, calls by definition index, names only for the 2 310 exports (docs 41 V2-B, V2-A, 40 B) | about 3.5 | estimate from measured parts | engine and format change |
| Function-pointer relocations as a table (doc 44) | about 1.2 | estimate | writer and wrap |
| Compact code header (doc 41 V2-C) | about 0.8 | estimate | format change |
| Selectively native functions (doc 46) | 0.35 for 1 920 C functions (with packed relocations); selecting all languages by the static estimate **adds** 0.76 | measured | a selection that accounts for cloned callees (done in the linker) |
| No stub for functions native code cannot reach (doc 43 T2) | at most 0.5 | research | writer and engine |
| Folding through calls (doc 45 level 2) | unknown | not measured | writer |
| Denser instruction encoding for small functions | unknown | experiments §7 | ISA change |
| Compression of code objects in the file | upper bound 13.8 (22.00 deflates to 8.16) | design only | engine; memory and start-up cost; a product decision |

Doc 44, format v2 and native C functions together reach about 27.4 MiB, 25 % above the original. Closing more needs the instruction side.

## 6. What "match" means

The raw size counts when the library is stored uncompressed in the APK; the compressed size counts for the download. They differ much here: the bytecode compresses to 0.37 of its size (instructions 22.00 → 8.16), AArch64 to about 0.49 (`.text` 17.10 → 8.33).

| | CBC now | Original | Ratio |
|---|---:|---:|---:|
| raw | 33.18 | 21.90 | 1.51 |
| deflate-6 | 10.91 | 9.47 | 1.15 |
| after docs 44, 41 and 46 (estimate), raw / deflated | about 27.4 / 10.3 | | about 1.25 / 1.09 |

The deflated gap of 1.44 MiB is names and per-method records (definitions 0.69, hash 0.33, strings 0.33, headers 0.13) against instructions that are slightly smaller than `.text` compressed. With "download size" as the goal the case is nearly closed by format v2; with "installed size" it cannot be without the last row of §5.

## 7. Open experiments

| # | Experiment | What it answers |
|---|---|---|
| E2 | Change the composite pipeline of `lld/CBC/CBCLink.cpp` from `O2` to `Oz`, rebuild, relink, compare the code bytes of `-Map` | how much of the +15–22 % per family is the optimization level (functions keep the `minsize` of their per-unit `-Oz`; unmeasured) |
| E3 | Add LLVM `MergeFunctions` to the composite | whether it beats byte-identical folding |
| E4 | Compare one libc++ instantiation (`basic_string::append`, `__split_buffer`) in the NDK's libc++ and the CBC one | the +0.83 MiB of libc++ |
| E5 | Dump the bytecode of the ten most common functions under 32 bytes | the fixed cost of a leaf function (frame set-up, return) and what the ISA could encode shorter; bounded by 24 800 × 10 bytes = 0.24 MiB for the paired ones |
| E6 | Count `call.c` and `ld.fnptr` sites (a header line of the `-Map`) | the saving of calls by definition index (2 bytes per site; doc 40 §4) |
| E7 | Trace the start-up of the keels app on a device (`__cbc_image_init`, handles created in `BindBuffer`) | the start-up share of docs 43 and 44 |

## Appendix A — reproducing the numbers

Paths are those of the machine of the measurement. `KEELS_WORK` is a tree built by `build-keels-cbc.sh` (doc 38): `cbc/obj` (bitcode), `keels_compdb.json`, `linkset.json`, `cjhome`, `stublibs`.

```bash
SDK=~/dev/dbg/cjmp-sdk-mac-arm64-0.8.1-release
CBC=$SDK/ui-engine/android/arm64-v8a/libkeels_android.so
ORIG=$SDK/ui-engine/android.original/arm64-v8a/libkeels_android.so
NATIVE_UNSTRIPPED=~/dev/CJMP-Engine/out/keels/aosp_clang_arm64_release/lib.unstripped/aosp_clang_arm64_release/arkui/keels/libkeels_android.so
ls -l $CBC $ORIG $SDK/ui-engine/android/arm64-v8a/libcbcengine.so
llvm-readelf -S -W $CBC; llvm-readelf -S -W $ORIG       # sections
```

Image, comparison and compression, with `size_review.py` (`CBC_ENGINE=~/dev/cbc-engine`, `LLVM_BIN` if the toolchain is not in `build-install-release`):

```bash
cd ~/dev/llvm-project-upstream/cbc-stdlib-tests/cjmp-engine
export CBC_ENGINE=~/dev/cbc-engine
python3 -I size_review.py sections $CBC $ORIG
python3 -I size_review.py image $CBC                 # image categories, name families, blobs
python3 -I size_review.py compress $CBC $ORIG        # deflate-6 by part
python3 -I size_review.py pairs $KEELS_WORK/cbc/keels.map.cbc $NATIVE_UNSTRIPPED   # per-function comparison
python3 -I size_review.py icf $CBC                   # byte-identical code objects
python3 -I size_review.py tokens $CBC                # doc 40
python3 -I size_review.py visibility $KEELS_WORK/keels_compdb.json
```

A relink with the link map (the map writes `<map>.cbc`: image size, data-image size, native-table count, and every method's code bytes, largest first), without touching the installed library:

```bash
cd ~/dev/llvm-project-upstream/cbc-stdlib-tests/cjmp-engine
KEELS_WORK=<scratch dir with symlinks to cbc/obj, keels_compdb.json, linkset.json, cjhome, stublibs> \
KEELS_LINKSET=<scratch>/linkset.json bash link.sh -L<scratch>/stublibs \
  -Wl,--version-script=~/dev/CJMP-Engine/foundation/arkui/ace_engine/adapter/android/build/libkeels_android.map \
  -fcbc-mode-list=variadic-exports.modelist -Wl,--gc-sections -Wl,--cbc-short-names -Wl,--icf=all \
  -Wl,-Map=<scratch>/cbc/keels.map     # also -Wl,--print-gc-sections=<file>
llvm-strip --strip-all <scratch>/cbc/libkeels_cbc.so   # the size to compare
```

Expect `link rc=0` (about 5 minutes), image 33 354 209 bytes, 149 060 methods, 342 native entries, 34 278 folded methods (2 076 431 bytes), stripped file 34 793 216 bytes. A full rebuild and install: `build-keels-cbc.sh check engine link install` (doc 38). Native symbol sizes: `llvm-nm -S --defined-only $NATIVE_UNSTRIPPED`.
