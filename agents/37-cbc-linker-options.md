# 37. Linker options in a CBC link: which ones act, where, and how they get there

Status: **implemented** (P1–P6, 2026-12-03; §11 lists what changed against the design and what is not done). It generalizes the warnings of
`36-port-fixes-review-and-redesign.md` D1 (which only *report* four options) into a rule for every option, and it is the plan
for `35-cjmp-engine-port.md` X8, X10, X11 and X12. Paths are relative to `llvm-project-upstream`.

Contents: 1 Evidence · 2 Where an option can act · 3 Architecture · 4 The options one by one · 5 The clang driver ·
6 Delivery order · 7 Tests · 8 Risks · 9 Open questions · 10 Effect on other documents.

---

## 1. Evidence: what happens to a linker option today

A CBC product is made by two links (`24-lld-integration.md`, `34-native-symbol-table.md`): `ld.lld --cbc` reads bitcode, builds the CBC image
and generates a wrap object; the *deferred native link* then links that wrap object, the partition's native part and the native inputs
into the ELF (`lld/CBC/CBCWrap.cpp`, `emitSharedWrap` / `emitExecutableWrap`). The deferred link's command line is **assembled by hand**:

| Part of the command line | Source |
|---|---|
| `-shared` or (`clang -pie -rdynamic`), `-o`, the wrap object | fixed |
| `--version-script=<generated>`, `--undefined-version` | `36` D1 step 4, when the user gave a script |
| generated native objects, native inputs and archives with `--whole-archive` markers | `nativeForward`, in order |
| `-L <dir>` | the search paths of the CBC link |
| `-z nodelete --no-as-needed -lcbcengine -lm -ldl`, the DT_NEEDED stems, `-lc`, host builtins | fixed / `aotDeps` |

Everything else the user passes is parsed by the CBC link and then **dropped**. Measured with `clang -fcbc -shared lib.c -Wl,<flag>` (x86-64;
"output" = what `llvm-readelf` shows for the product):

| Flag | Warning today | Effect on the output |
|---|---|---|
| `-soname`, `-Bsymbolic`, `-Bsymbolic-functions`, `--exclude-libs`, `--dynamic-list` | yes ("is ignored", `36` D1) | none |
| `--export-dynamic-symbol=pub` | **"--dynamic-list is ignored"** (wrong name: lld implements it with the dynamic list) | none |
| `-rpath`, `--build-id`, `-z now`, `-z relro`, `-z noexecstack`, `-z defs`, `--hash-style`, `-s`, `--icf=all`, `-Map`, `--fatal-warnings`, `--pack-dyn-relocs=relr` | **no** | **none** (no `RUNPATH`, no build-id note, no `BIND_NOW`, the symbol table is not stripped, no map file) |
| `--no-dependent-libraries` | no | none |
| `#pragma comment(lib, "z")` (dependent library) | — | libz is **not** `DT_NEEDED`, with or without the flag; `-lz` on the command line does work |
| `--gc-sections` | no | the CBC image shrinks (`36` D3); the native part is not garbage-collected |
| `-z force-bti` | no | none, although the BTI warning of `CBCNative.cpp:352` tells the user to pass it |

(The executable wrap behaves the same: `-Wl,-rpath`, `-z now`, `-s` have no effect.) Only `-L`, `-l`, `--whole-archive`/`--no-whole-archive`,
`--version-script`, `--gc-sections` (CBC image only), `-u` (as a GC root only) and the inputs reach anything. The failure mode is the worst one:
the build succeeds and the product is not what the build system asked for (no `RELRO`/`BIND_NOW` for a hardened Android build, no `SONAME`
for a versioned library, no `RUNPATH`, no `.note.gnu.build-id` for crash symbolization).

Two further facts matter for the design:

* The deferred link is run by `lld` itself (`lld/Common/DeferredNativeLink.cpp`, re-entering the ordinary ELF driver) or, for the executable
  wrap, by `clang`. Any option the ordinary driver accepts can be passed to it.
* `clang -fcbc`'s link job (`clang/lib/Driver/ToolChains/CBC.cpp`, `Linker::ConstructJob`) forwards only `--cbc`, `-shared`, `-o`, `-L`, the inputs,
  `-Wl,`/`-Xlinker` values and a few `-f`/`-W` driver options. Observed (x86-64): `-z now`, `-static` and `-nostdlib` are accepted **silently** and do nothing;
  `-rdynamic`, `-s`, `-u <sym>`, `-pie` and `-no-pie` make clang warn "argument unused during compilation" and do nothing; `-fuse-ld=bfd` makes the link fail
  (`ld.bfd: unrecognized option '--cbc'`).

---

## 2. Where an option can act

A CBC product has three places an option may have meaning, and an option can have a meaning in more than one:

| Layer | What lives there | Examples |
|---|---|---|
| **Image** (the CBC link, IR level) | CBC definitions, their visibility, which of them are roots, which libraries are bitcode | `--exclude-libs` for bitcode archives, `--wrap`, `--gc-sections`, `--version-script` (already), `-u` |
| **Native link** (the deferred link) | the wrap object, the partition's native part, native inputs and archives, the stubs, DT_NEEDED, ELF headers | `-soname`, `-z relro`, `--build-id`, `-rpath`, `-s`, `-Bsymbolic`, `--exclude-libs` for native archives |
| **Run time** (engine, loader) | how a CBC call finds its callee | `-Bsymbolic` (see §4.3), `-z lazy/now`, interposition |

Two properties of CBC code decide many answers:

1. **CBC → CBC calls are always symbolic.** `ResolveCSymbol` (engine `isa_rewriter.cpp`) looks a name up in the image first; another library's
   same-named function can never interpose it. A CBC image behaves as if linked with `-Bsymbolic` for its own definitions. `-Bno-symbolic`,
   or a `--dynamic-list` that asks for interposition of a CBC function, cannot be honoured.
2. **A CBC function's export is a stub.** A default-visibility CBC definition gets an ELF stub in the wrap (`buildTableAsm`); everything that the
   native link does to symbols (`--exclude-libs`, versioning, `-z nodelete`...) applies to the stub, not to the function. The *decision* what is
   exported is made in the CBC link (IR visibility; `36` D1 hides what a version script makes local).

---

## 3. Architecture

### 3.1 One table, one verdict per option

Every option of `lld/ELF/Options.td` gets a verdict for CBC mode, in one place (a table next to `makeCBCRequest` in `Driver.cpp`, or an `.inc` generated
from `Options.td` so that a new option without a verdict fails the build). The verdicts:

| Verdict | Meaning | Diagnostic |
|---|---|---|
| **F** forward | passed unchanged to the deferred link | none |
| **I** image | consumed by the CBC link (a request field) | none |
| **FI** both | consumed by the CBC link and forwarded | none |
| **E** emulate | the CBC link rewrites it (e.g. `--export-dynamic-symbol` becomes an export request) | none |
| **N** not applicable | no meaning for a CBC product (target-specific, LTO, `-r`) | silent, listed in the doc |
| **W** unsupported, warn | has a meaning we do not provide | `warning: --cbc: <opt> is not supported (<reason>)` |
| **X** unsupported, error | the product would be wrong | `error: --cbc: <opt> cannot be used (<reason>)` |

Rule: **no option has no verdict**, and none is silently dropped unless its verdict is N. `--fatal-warnings` turns W into errors (it does already, the warnings go
through `Warn(ctx)`).

### 3.2 Forwarding mechanism

Today the wrap builds the deferred command line from fields of `CBCLinkResult`. Rebuilding every option from `ctx.arg` fields is brittle (about 100 fields,
some lossy: `-z` values, `-Bsymbolic*` kinds, `--build-id=` styles). Instead keep the **original `Arg`s**:

* `Driver.cpp` walks `args` once, in order. For every `Arg` whose option has verdict F or FI it renders the original spelling
  (`arg->render(args, tokens)`) into `CBCLinkRequest::deferredArgs` (a vector of token vectors, order preserved).
* The wrap appends them to the deferred command line **after** the fixed prefix and **before** the wrap's own mandatory tail
  (`-z nodelete --no-as-needed -lcbcengine ...`), so that the wrap's requirements come last and win where options are order-dependent
  (`--no-as-needed`; `-z nodelete` is idempotent).
* Shared products: tokens are pushed as they are. Executable wrap (`clang`): every token is passed as `-Xlinker <token>` (no comma
  escaping problems).
* Position-sensitive options stay in `nativeForward` (`--whole-archive`, `-l`, archives, `-Bstatic/-Bdynamic`); everything forwarded here is
  position-insensitive by construction (a table column says so; `--as-needed` and `-Bdynamic` are *not* in the list).
* `-o`, `--cbc*`, `-shared`/`-pie`, `--version-script` (regenerated), `--gc-sections` (see below), `-u` (see below), input files and `-l`/`-L` are never
  forwarded verbatim.

### 3.3 Conflicts with what the wrap needs

The wrap needs a few things regardless of the user: `-z nodelete`, `--no-as-needed -lcbcengine -lm -ldl`, the DT_NEEDED stems, exporting
`__cbc_host` and `__cbc_lib_start` (`36` D1 step 4). A table of what the user may not break:

| User option | Conflict | Resolution |
|---|---|---|
| `-z lazy`/`-z now`, `-z relro` | none (the descriptor and the trampoline table are not written at run time; `__cbc_exported_handles` is `.bss`) | forward |
| `-z norelro` | none | forward |
| `-z nodelete` / `-z delete` | the table must never be unmapped | the wrap's `-z nodelete` comes last; warn on `-z delete` |
| `--as-needed` | would drop `libcbcengine.so` if nothing in the ELF references it | not forwarded; the wrap's `--no-as-needed` is first-class (the user's `--as-needed` applies to nothing) |
| `--no-undefined` / `-z defs` | the native part's undefined symbols (X9, `34` §7): this is what we want | forward, see §4.8 |
| `--gc-sections` | roots are `__cbc_host`, `__cbc_lib_start`, `.init_array`; the table and the trampolines hang off them | forward (§4.7); verify with the suite |
| `-s` / `--strip-all` | the engine finds `__cbc_host` through `.dynsym`, which is not stripped | forward |
| `--icf=all` | trampoline entries are in one section (`.cbc.tramp`), so they cannot be merged; function-pointer identity of native inputs is the user's concern | forward |
| `-z separate-code`, `-z max-page-size` | none | forward |

---

## 4. The options one by one

Sections 4.1–4.5 are the options the request names; 4.6–4.9 are the rest that matter for a real build (the NDK's and the CJMP engine's link lines).
Test names refer to §7.

### 4.1 `-soname`

* Native link: forward (`-soname=<name>` / `-h`). Shared products only; for the executable wrap: warning "-soname has no meaning for an executable".
* Image: none. The engine names the image by the path of the host ELF (`BufferName`), not by its soname.
* Why it matters: `makeCBCRequest` (`Driver.cpp`) turns an input shared library into a DT_NEEDED stem using **its soname**, so a CBC library that is linked
  into another CBC product must have the soname its consumers will record. Versioned Android and Linux libraries (`libfoo.so.1`) are wrong without it.
* Test: `soname` in `native/flags_diff.sh`; a chain test (library A with a soname, product B linked against it, `DT_NEEDED` of B is the soname).

### 4.2 `--exclude-libs`

lld: symbols of the named archives (or `ALL`) that the output would export are given `STV_HIDDEN`.

* **Native archives** (inputs of the deferred link): forward `--exclude-libs=<list>`; the deferred link applies it to the native archive members it links.
* **Bitcode archives** (`lazyArchives`, the 64-round extraction loop in `CBCLink.cpp`): the CBC link knows which archive a member comes from, because it links the
  member itself. Before `linkInModule` of a member of an excluded archive, give every external definition with default visibility `hidden`
  (skip `llvm.*`, `__cbc*`). Matching is lld's: `ALL`, or the archive's file name (`libfoo.a`); a member named `lib.a(member.o)` form is not supported by lld either.
  The T11 matcher need not be involved: this runs before the version-script step and the two compose (hidden stays hidden).
* The existing warning is removed. `--exclude-libs` for something that is neither (a shared library, an object) is lld's own no-op.
* Test: a bitcode archive and a native archive, each with a default-visibility function, `--exclude-libs=ALL`: neither is in `.dynsym`; `--exclude-libs=libfoo.a`
  hides only that one.

### 4.3 `-Bsymbolic`, `-Bsymbolic-functions`, `-Bsymbolic-non-weak(-functions)`, `-Bno-symbolic`

* Native link: forward all five. They change the relocations of the native part and of **the native table entries** (`34` §6.1 "Interposition"): with `-Bsymbolic`, a
  table entry for a default-visibility native symbol is `R_*_RELATIVE` instead of a preemptible `R_*_64`, so another library's same-named symbol cannot hijack it.
  Document `-Bsymbolic` as the remedy for that caveat.
* Image: nothing to do for `-Bsymbolic*` (CBC → CBC calls are already symbolic, §2). **`-Bno-symbolic`** (the default) asks for the opposite
  for a CBC function that the user *wants* to be interposable: not supported. If a version script or `--dynamic-list` marks a CBC definition as interposable
  while `-Bsymbolic` is on, say so: `warning: --cbc: '<f>' is listed in --dynamic-list but a CBC definition is always bound symbolically`.
* Not changed: `isHostAbiInterposer` (replaceable `operator new/delete`, the Itanium EH ABI and `__emutls_get_address` stubs are hidden on purpose, so that the
  ELF does not interpose libc++/libstdc++ names in the process).
* Test: `bsymbolic` (the relocation type of a table entry for a default-visibility native symbol, `llvm-readelf -r`).

### 4.4 `--dynamic-list`, `--export-dynamic-symbol`, `--export-dynamic-symbol-list`, `--export-dynamic` / `-rdynamic`

lld's semantics: a dynamic list names the symbols that are **interposable** (with `-Bsymbolic`) and are **exported** from an executable; it never makes a hidden or
version-script-local symbol visible ("If a specified symbol is also matched by local: in a version script, the version script takes precedence").
`--export-dynamic-symbol=<glob>` is the same list with one entry; `--export-dynamic` exports every default-visibility symbol of an executable.

* Native link: forward the three list options (they decide what the native part and the stubs export).
* Image: roots. A CBC definition that matches the list is a **GC root** (`36` D3), exactly as a default-visibility one is; matching uses the same
  `VersionScriptMatcher` machinery over `ctx.arg.dynamicList` (a second matcher, no `local`).
  It does **not** change IR visibility: a CBC function hidden by the script or by `-fvisibility` stays hidden (lld rule above).
* Executable wrap: it passes `-rdynamic` unconditionally today. That exports every default-visibility CBC stub and native symbol of an executable even
  when the user asked for nothing, and it makes `--export-dynamic` meaningless. Proposed: **pass `-rdynamic` only when the user passed
  `--export-dynamic`/`-rdynamic`**; otherwise export exactly `__cbc_host`, `__cbc_lib_start` (the engine resolves both with `dlsym` in an executable) plus
  the dynamic list. This is a behaviour change (open question Q1): tests that `dlsym` a symbol of an executable (`l1_alias_exported.cpp`) already pass
  `-Wl,--export-dynamic` and would keep working.
* The wrong warning ("--dynamic-list is ignored" for `--export-dynamic-symbol`) disappears.
* Test: `dynlist` (an executable and a shared library: listed symbol exported, unlisted default-visibility symbol not exported from the executable
  without `--export-dynamic`; a list entry that the version script makes local stays hidden).

### 4.5 `--no-dependent-libraries` and dependent libraries

`#pragma comment(lib, "z")` (and `.deplibs` sections) add a `-lz` to the link; `--no-dependent-libraries` turns that off. **In a CBC link
the mechanism is not implemented at all**: the pragma is not honoured (libz is not DT_NEEDED) and the flag changes nothing (§1).

* Honour them. The bitcode carries the library in `!llvm.dependent-libraries` (checked: `llvm-dis` of `dep.o`), and the ELF driver has the switch
  (`ctx.arg.dependentLibraries`, from `--no-dependent-libraries`, `Driver.cpp:1618`); in CBC mode the libraries are evidently never added (§1), most likely because
  the CBC branch returns before the code that adds them (to confirm when implementing). Run the same step before building the request:
  each dependent library goes through `addLibrary` like a command-line `-l`, so it becomes a bitcode archive (`lazyArchives`) or a native stem (`aotDeps`, i.e. `DT_NEEDED`),
  and a native archive found this way joins `nativeForward`.
* Respect `--no-dependent-libraries` (and the per-object `--dependent-libraries` rules lld has): then nothing is added.
* Test: `dep.c` above: with the pragma `libz.so.1` is `NEEDED`; with `-Wl,--no-dependent-libraries` it is not.

### 4.6 Output-file properties: forward

These change the ELF the product is made of and have no image-level meaning:

`-soname` (4.1), `-rpath`, `--enable-new-dtags` / `--disable-new-dtags`, `-z relro|norelro`, `-z now|lazy`, `-z noexecstack|execstack`, `-z text|notext`,
`-z max-page-size=`, `-z common-page-size=`, `-z separate-code`, `-z force-bti`, `-z pac-plt`, `-z keep-text-section-prefix`, `-z origin`,
`--build-id[=style]`, `--hash-style=`, `-s` / `--strip-all`, `-S` / `--strip-debug`, `--compress-debug-sections=`, `--pack-dyn-relocs=`,
`--use-android-relr-tags`, `--rosegment` / `--no-rosegment`, `--relax`, `-Map` (the map of the *wrap* link: the CBC image is one object in it; see Q4),
`-v` / `--verbose`, `--trace`, `--trace-symbol=`, `--print-map`, `--print-gc-sections=` (native part only; the CBC part has its own, `36` D3),
`--warn-*`, `--fatal-warnings`, `--sysroot`, `-rpath-link`, `--undefined-version` / `--no-undefined-version` (the wrap adds `--undefined-version` itself only with its script).

`-z force-bti` fixes a concrete lie: the BTI warning of `CBCNative.cpp` tells the user to pass it.

### 4.7 Garbage collection and ICF of the native part

* `--gc-sections` is `FI`: the CBC link collects the image (`36` D3); the deferred link collects the native part (native inputs compiled with
  `-ffunction-sections`, the partition's natives). Roots in the deferred link: the exported `__cbc_host` / `__cbc_lib_start` (version-script extras), `.init_array`, everything the table references.
  **Verify with the suite** before enabling by default.
* `--icf=` : forward (the image has no native functions to merge; the stubs are in one section).
* `-u <sym>` (given as `-Wl,-u,<sym>`): image root (`36` D3, done). Additionally forward it to the deferred link **unless the symbol is defined by CBC code or is a toolchain-generated
  one** (`clang` passes `-u __emutls_get_address`, defined in the image): forwarding it would make the native link demand a symbol that only the image defines.
  The simple rule: forward `-u` only for names that no bitcode input defines (the CBC link knows).

### 4.8 Undefined-symbol checks (`-z defs`, `--no-undefined`, `--allow-shlib-undefined`, `--unresolved-symbols`, `--warn-unresolved-symbols`)

* Deferred link: forward. This is the check X9 asks for: an undefined C++ symbol of the native part is an error at link time instead of a `dlopen` failure.
  Preconditions: all libraries the native part needs are on the line (true for the NDK, where `-lc -lm -ldl` and the C++ runtime are explicit).
* CBC link: **not** implemented now. A CBC image's undefined functions are resolved by the engine at run time (`dlsym`), so `--no-undefined` cannot be checked there without
  the symbol tables of the shared libraries, which the ELF driver does hold (`ctx.sharedFiles`). Possible later (Q3).

### 4.9 Options that are not applicable, or must be refused

| Verdict | Options | Why |
|---|---|---|
| **N** (silent) | `--be8`, `--fix-cortex-*`, `--toc-optimize`, `--power10-stubs`, `--mips-got-size`, `--cmse-implib`, `--target1/2`, `-EB/-EL`, `--merge-exidx-entries` | target-specific, other architectures |
| **N** (silent) | `--lto-*`, `--thinlto-*`, `--plugin*`, `--opt-remarks-*`, `--load-pass-plugin`, `--save-temps` | the CBC link does not use ELF LTO |
| **W** | `--emit-relocs`, `--orphan-handling`, `--section-start`, `-Ttext/-Tdata/-Tbss`, `--image-base`, `-T`/`--script` | no meaning in a CBC image; for the native part they would break the wrap |
| **X** | `-r` / `--relocatable`, `-static`, `--oformat`, `--defsym` with a CBC symbol on either side | no CBC relocatable output; a CBC executable is dynamic; `--defsym` cannot alias a bytecode function (native references would bind to the stub, CBC calls to the original) |
| **FI** | `--wrap=<sym>` | native part: forward. Image: rewrite references of `sym` to `__wrap_<sym>` and of `__real_<sym>` to `sym` in the composite before partitioning (lld does this for bitcode). A `--wrap` of a symbol that both sides use must apply to both or the program is inconsistent. |
| **F** | `--defsym=<native>=<native>`, `--retain-symbols-file`, `--discard-*`, `-x`, `-X`, `--no-gnu-unique`, `--gdb-index`, `-z nodlopen` ... | native part only |

---

## 5. The clang driver

`clang -fcbc` must hand these options to `ld.lld --cbc` before they can be routed:

| clang option | Should become | Today (observed) |
|---|---|---|
| `-Wl,<opts>`, `-Xlinker <opt>` | verbatim | forwarded |
| `-z <kw>` | `-z <kw>` | accepted silently, **dropped** (`ConstructJob` never forwards `OPT_z`) |
| `-rdynamic` | `--export-dynamic` | clang warns "argument unused", dropped |
| `-s`, `-S` | `-s`, `-S` | `-s`: clang warns "argument unused", dropped |
| `-u <sym>` | `-u <sym>` | clang warns "argument unused", dropped (`-Wl,-u,<sym>` works as a GC root) |
| `-pie` / `-no-pie` | ignored for a shared product; the executable wrap is always PIE (warn on `-no-pie`) | clang warns "argument unused" |
| `-static`, `-static-pie` | **error** ("a CBC executable is dynamic") | accepted silently, ignored |
| `-nostdlib`, `-nodefaultlibs` | not forwarded (the toolchain's own libraries are needed); warn | accepted silently, ignored |
| `-fuse-ld=<x>` | error unless `<x>` is `lld` (the CBC link is `ld.lld`) | `-fuse-ld=bfd` fails with `unrecognized option '--cbc'` |
| `--sysroot=`, `-L`, `-l`, `-Wl,-rpath` | `--sysroot=` forwarded to both links; `-L`, `-l` as today | `--sysroot` is used for the host builtins lookup of the Android flavour (to verify for the deferred link's `-lc`) |
| `-fvisibility=*`, `-ffunction-sections`, `-fdata-sections` | compile options | unchanged (note: GC of the native part needs `-ffunction-sections` on the *native* inputs) |

The rule for the driver is the same as for the linker: an option that `gnutools::Linker::ConstructJob` forwards to `ld.lld` and that has a verdict F/FI/I here is forwarded; it is
claimed so that clang does not warn "argument unused".

---

## 6. Delivery order

| Step | What | Result |
|---|---|---|
| P1 | The verdict table, `deferredArgs`, the wrap appends them (shared and executable); the wrong `--export-dynamic-symbol` warning fixed; W/X diagnostics from the table; `flags_diff.sh` | §4.6 options take effect; no option is silently dropped |
| P2 | clang driver: `-z`, `-rdynamic`, `-s`/`-S`, `-static` error | the same flags work with and without `-Wl,` |
| P3 | `-Bsymbolic*`, `--exclude-libs` (native archives forwarded; bitcode archives hidden at extraction), `--dynamic-list` / `--export-dynamic-symbol` as roots | §4.2–4.4 |
| P4 | dependent libraries and `--no-dependent-libraries` | §4.5 |
| P5 | `--wrap` (image + native), `-u` forwarding rule, `--gc-sections` to the deferred link (after a full suite run with it), `-z defs` (X9) | §4.7–4.9 |
| P6 | executable wrap without a blanket `-rdynamic` (Q1) | §4.4 |

P1 and P2 are independent of the rest and remove the "build succeeds, product is wrong" class; they come first.

## 7. Tests

* `cbc-stdlib-tests/native/flags_diff.sh` — the differential of `36` D1 for ELF properties. Link one native-only source natively (`-fno-cbc`) and as a CBC product with the same
  flags; compare a fixed set of facts: `SONAME`, `RUNPATH`/`RPATH`, `FLAGS`/`FLAGS_1` (`NOW`, `NODELETE`), `GNU_RELRO`, `GNU_STACK` flags, `GNU_HASH`/`HASH`, build-id note, presence of `.symtab`, `DT_NEEDED`
  order and the relocation type of selected references. One row per option of §4.6. Expected differences (CBC has `libcbcengine.so`, `libm`, `libdl` in `DT_NEEDED`; the wrap's
  `NODELETE`) are filtered, the rest must be equal. This is the test that would have found §1.
* `lld/test/ELF/cbc-options.ll` — the verdict table: an N option prints nothing, a W option prints the warning text, an X option fails, `--fatal-warnings` makes W an error. The deferred command line is
  not testable in lit (no engine libraries); add `--cbc-print-deferred-link` (prints the argv it will run) so that lit can check what was forwarded.
* `native/run.sh`: `soname` chain, `exclude-libs` (bitcode and native), `dynlist`, `bsymbolic`, `dependent-libraries`, `force-bti` on the phone (`readelf -n`: the BTI property).
* Android: `run-android.sh` builds with the NDK link line (`--build-id=sha1 --no-rosegment -z noexecstack -z relro -z now --no-undefined --fatal-warnings --pack-dyn-relocs=relr`) and checks the product loads and the facts above.
* The full suite with the NDK link line added to every link (as was done for `--gc-sections`).

## 8. Risks

| Risk | Mitigation |
|---|---|
| A forwarded option breaks the wrap (e.g. `-z norelro`, `--icf=all`, `--gc-sections` removing the table) | The table of §3.3; every F option runs through the whole suite once; `--gc-sections` last (P5) |
| Option order: a user option after the wrap's `--no-as-needed` changes it | forwarded options go **before** the wrap's tail; `--as-needed` is not forwarded |
| `-z now` and the engine's lazy symbol binding (the engine resolves symbols itself, `dlsym`) | independent: `-z now` applies to the ELF's own relocations only |
| Executable without `-rdynamic` (P6) breaks a user that relied on exports | opt-in is the existing `--export-dynamic`; announce in the release notes; the engine's own needs (`__cbc_host`, `__cbc_lib_start`) are exported explicitly |
| `--exclude-libs` hides a symbol that CBC code of another archive needs | it is a visibility change within one link; calls inside the image are by name and unaffected, same as in a native link |
| `--wrap` inconsistent between image and native part | apply to both or reject; test with a symbol used on both sides |
| New options in lld not in the table | the table is checked at build time against `Options.td` (§3.1) |

## 9. Open questions

| # | Question | Leaning |
|---|---|---|
| Q1 | Executable wrap: drop the unconditional `-rdynamic` (P6)? | yes, behind `--export-dynamic`; it is the only way `--export-dynamic` and `--dynamic-list` can mean anything for an executable |
| Q2 | `-Bsymbolic` for the native table entries by default (removes the interposition caveat of `34`)? | no: it changes the native part's semantics for everyone; document it as the remedy |
| Q3 | Implement `--no-undefined` in the CBC link from `ctx.sharedFiles`? | **done** (§11.1): shared files of the link plus the host libraries' dynamic symbols |
| Q4 | `-Map`: also write the CBC image's contents (functions with sizes) to `<map>.cbc`? | **done** (§11.1) |
| Q5 | Per-option verdict table as a generated `.inc` or a hand table with a build-time check? | hand table with a check: the reasons are prose |
| Q6 | `-soname` for the executable wrap: warn or ignore? | warn once (it is almost always a build-system mistake) |

## 10. Effect on other documents

| Document | Change |
|---|---|
| `35-cjmp-engine-port.md` | X8 (empty `libpthread.a` stub), X11 (`-soname`), X12 (`-Bsymbolic`, `--no-dependent-libraries`) point here; X10's remaining items (`--exclude-libs`, `--dynamic-list`) too |
| `36-port-fixes-review-and-redesign.md` | D1 step 3's "reported as ignored" is replaced by the verdict table (P1) |
| `34-native-symbol-table.md` | the interposition caveat points to `-Bsymbolic` (§4.3) |
| `24-lld-integration.md`, `README.md` | list this document |

---

## 11. Implementation status (2026-12-03)

All six steps are in. Verified: `run.sh` 6599, `native/run.sh` 76 checks (including `flags_diff.sh` and `flags.sh`), `standalone`, `abi-parity`, 10 lit tests, all of them also with
`--gc-sections` on every link, and `run-android.sh` on the phone (including a link with the NDK's flag set).

| Step | Where |
|---|---|
| P1 | `lld/ELF/CBCOptions.{h,cpp}` (the verdict table: every option not listed is a warning, families `cbc-*`, `lto*`, `thinlto*`, `plugin*`, `opt-remarks*`, `bp-*` are silent), the loop in `Driver.cpp` that renders the original `Arg`s into `CBCLinkRequest::deferredArgs`, `CBCWrap.cpp` (appended after the wrap object, before the version script and the wrap's own tail; `-Xlinker` per token for the executable wrap), `--cbc-print-deferred-link`. Canonical spelling: `--soname libx.so.1`, `--strip-all`, `--build-id=sha1`. |
| P2 | `clang/lib/Driver/ToolChains/CBC.cpp`: `-z`, `-rdynamic` (as `--export-dynamic`), `-s`, `-u` are forwarded; `-static`/`-static-pie` and `-fuse-ld=<not lld>` are `unsupported option` errors. `-pie`/`-no-pie` still make clang warn "argument unused", `-nostdlib` is still silent (only `-Wl,--nostdlib` reaches the table). |
| P3 | `-Bsymbolic*` forwarded; `--exclude-libs`: forwarded for native archives, and for bitcode archives `hideDefinitions` runs before the member is linked (whole-archive members use `BitcodeFile::archiveName`); `--dynamic-list` / `--export-dynamic-symbol(-list)`: forwarded and, through a `VersionScriptMatcher` over `ctx.arg.dynamicList`, roots of the GC; a listed definition with `-Bsymbolic` warns. |
| P4 | Dependent libraries. **The design guessed the cause wrong:** `Driver.cpp` set `ctx.arg.dependentLibraries = false` in CBC mode on purpose, because the toolchain's own `libc++abi.a` carries `#pragma comment(lib, "pthread")` and Android has no libpthread (the link failed with "unable to find library from dependent library specifier: pthread"; this is also X8's empty `libpthread.a`). Now they are honoured except for the host runtime (`cbcIsHostRuntimeLib`: c, m, dl, pthread, rt, gcc, gcc_s, resolv), `--no-dependent-libraries` works. |
| P5 | `--wrap`: `applyWrap` renames undefined `sym` to `__wrap_sym` and `__real_sym` to `sym` per module before it is linked (as lld does for undefined references), and the native objects' undefined symbols are mapped the same way before the native-input analysis; both forwarded. `-u`: kept as an image root; forwarded only if no CBC code defines it (`forwardUndefined`). `--gc-sections` is forwarded to the deferred link (suite run with GC on every link passes). `--defsym` naming a CBC definition is an error. `-z defs`/`--no-undefined` are forwarded (X9). |
| P6 | The executable wrap passes `-rdynamic` only with `--export-dynamic`; otherwise it exports `__cbc_host` and `__cbc_lib_start` (plus the forwarded dynamic list). To make that safe every symbol that CBC reaches **by name** from the product itself now goes through the native table: partition natives with plain names (`cbc-native-slot` on every native function that bytecode uses) and symbols defined by the native part and declared by CBC (module-level assembly: read from the compiled native object). Only libc, libm and other libraries are looked up by name now. |

Things the tests found that the design did not say:

* A shared library given as an input was linked in the deferred link as `-l:<soname>`, which fails when the soname is not a file name (`libsa.so` with `DT_SONAME libsa_t.so.7`). It is linked by its path now (`aotDepPaths`); the soname is what `DT_NEEDED` records.
* `--no-undefined` (the NDK default) failed on Android: the wrap calls `abort` and `dprintf`, and the deferred link did not link libc there. `-lc` is always linked now.
* `--export-dynamic-symbol` printed "--dynamic-list is ignored"; there is no such message any more.

### 11.1 The remaining items (2026-12-03)

| Item | What was done |
|---|---|
| `--no-undefined` / `-z defs` in the CBC link (Q3) | `Driver.cpp` reads the dynamic symbols of the host libraries (`c m dl pthread rt gcc_s resolv cbcengine`, found in the search paths; glibc's `libc.so` linker script is followed to the files it names) and `CBCLink.cpp` reports every used declaration that no CBC code, native input, shared library of the link or host library defines: `error: CBC: undefined symbol: <name>`. `--warn-unresolved-symbols` makes it a warning, `--unresolved-symbols=ignore-all` or `-z undefs` switch it off; if libc or libcbcengine cannot be found the check is skipped with a warning. Only with the option, as in a native link (the engine still resolves everything else at run time). |
| `-Map` of the CBC image (Q4) | `-Map=<file>` also writes `<file>.cbc`: the size of the image, the data image, the native table and every method with its code bytes, largest first (demangled in a comment). The AsmPrinter hands the sizes to the link through the target machine (`CBCImageMap`). |
| Every option has a verdict, checked | `--cbc-check-options` lists the options of lld that the table does not know; `cbc-options.ll` requires the list to be empty. 22 options were missing and are classified now. A new lld option without a verdict fails that test. |
| clang `-pie` / `-no-pie` | For an executable `-pie` is accepted silently and `-no-pie` is `unsupported option` (the wrap is always PIE); for a shared library both keep clang's "argument unused" warning. `-nostdlib` needs no change: the driver already leaves out libc++ and libc++abi and the toolchain still adds the crt and the builtins it must have. |
| `--wrap` of data symbols | Already worked (`applyWrap` and the native-undefined mapping do not depend on the kind of symbol); now tested against a native link (`wrap-data-symbol`). |

Tests added: `flags.sh` (`wrap-data-symbol`, `no-undefined-*`, `map-of-the-cbc-image`, `clang-pie-and-no-pie`, 30 checks in all), the table-completeness and `--no-undefined` lines of `cbc-options.ll`. Unchanged: `run.sh` 6599, `native/run.sh` 76 checks, `standalone`, `abi-parity`, 10 lit tests, `run-android.sh` (including the NDK link line, which has `--no-undefined`).

Nothing of doc 37 is open. Known limits: the `--no-undefined` check trusts the dynamic symbols of the host libraries found at link time (a symbol that exists only on an older device is not noticed), and a symbol that only the Cangjie runtime or the application provides must be given on the link line or the check switched off.
