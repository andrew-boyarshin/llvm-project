# 36 — Review of the toolchain fixes T1–T15 of doc 35, and design for the ones that are incomplete

Status: written 2026-12-02, after reading the working-tree diff of `llvm/lib/Target/CBC/*`, `lld/CBC/*`, `lld/ELF/*` and
`cbc-stdlib-tests/*` that doc 35 §2 describes, and after running the installed toolchain
(`build-install-release`, lld installed 19:12, i.e. after the last lld source edit) on x86-64 and on the arm64 device
`3QK0225126007164`. Nothing in the source tree was changed by this review. A pre-fix compiler was not available, so
"would the test have failed before the fix" is still unanswered for the entries that doc 35 already marks so; this review
does not change that.

Contents: 1 Verdict · 2 D1 version scripts (T11) · 3 D2 aliases and the native/bytecode symbol invariant (T10, X9) ·
4 D3 coupling of T1/T2 with dead-code elimination (X1) · 5 D4 tests · 6 Small corrections · Appendix A reproductions

---

## 1. Verdict

"Sound" means: the mechanism is the right one, I found no input on which it is wrong, and I ran at least one case beyond the
shipped test. "Test gap" means the shipped test does not reach the changed code, or cannot detect a regression.

| Fix | Verdict | Evidence (what I ran) | Open |
|---|---|---|---|
| T1 `llvm.used` removal | Sound today | `c/used-global.c` passes. Engine has no `__start_/__stop_` users (grepped `foundation/`, `third_party/` of CJMP-Engine). | Load-bearing assumption "no GC" → D3 |
| T2 ctor associated data nulled | Sound today | Two TUs both instantiate `Holder<int>::inst_` whose ctor increments a counter: native and CBC (`-O0`, `-O1`) both give `counter=1`, so the IR link already de-duplicates and nothing runs twice. | Same assumption → D3. Shipped test is one TU: cannot detect double execution |
| T3 setjmp buffer slot | Sound | `t4a/t4b/t5` of Appendix A.3: identical to native at x86-64 `-O0..-O3` and arm64 `-O1/-O2`. Mirrors LLVM's SjLj EH preparation. | Test gap (below) |
| T4 demote values that lose dominance | Sound, narrower than the doc says | Same cases. A non-volatile local modified between `setjmp` and `longjmp` can differ from a native `-O0` build (`t4c`: 5002 vs 5003). C leaves that indeterminate, native `-O1` gives 5002 too. | Wording (§6); test gap |
| T5 PHI of native-data address | Sound | Appendix A.4 (PHI of `&optind/&opterr/&stdout/&stderr`, also next to a setjmp): OK at `-O0..-O2`. | The shipped test returns *CBC-owned* string constants through the PHI; that goes through the older placed-global loop, not the code T5 changed |
| T6 libcalls for transcendental nodes | Sound | 94 IR probes (sin … ldexp, f32/f64, strict variants): every transcendental selects. `powi` and `ldexp`, which doc 35 lists as untested: correct on x86-64 and on the arm64 device. | `exp10` presence in bionic at API 26 not checked; bare `llc` caveat in §5 |
| T7 stack arguments via live-in vreg | Sound | Appendix A.5 (14 integer args + double + 48-byte byval, select diamond in the callee): correct at `-O0..-O2`. I found no other physical-register read of this kind in `CBCISelLowering.cpp`/`CBCISelDAGToDAG.cpp`. | Test gap: nothing small covers it |
| T8 `STV_PROTECTED` accepted | Sound as a stop-gap | Appendix A.6: protected data+function in a native object are reachable from CBC; the hidden variant still gives the diagnostic (now naming `.protected`). | No test. The `.hidden`→`.protected` rewrite of E7 is a port-side hack; real fix is doc 34 |
| T9 vtable clones stub their slots | Sound | Code read: `stubTargets` and `addressTakenFromN` now cover `CloneConst`; the closure that pulls referenced variables into N already existed. Native suite passes (all PASS). | Only direct `Function` operands are seen; aliases rely on T10 |
| **T10 ctor/dtor aliases** | **Incomplete; fixed by D2 on 2026-12-02** | A `[[clang::cbc(native)]]` constructor crashes `ld.lld` (assertion in SROA, `__cbc_nat._ZN1SC2Ev`). Root cause below. | **D2** |
| **T11 version script** | **Incomplete, silently wrong; fixed by D1 on 2026-12-02** | Differential test against a native lld link: 4 of 5 scripts export a different set. | **D1** |
| T12 stubs exported by name only if default visibility | Sound | Appendix A.7: a hidden address-taken comparator is absent from `.dynsym` and works through `qsort`. Consistent with doc 25 §6 (address-taken ⇒ stub, default-visibility ⇒ name). | Test gap; it is a behaviour change for every image |
| T13 real hash buckets | Sound | Writer hash (`h = 31*h + byte`, 32 bit, `% (bucketTableSize-1)`) and layout (`u32 buckets+1, u32 N, starts, entries`) match `cbc-engine/src/engine/decode/decoder.cpp` `Hash<string_view>`, `FindBucketRange`, `Reader::ReadIndex`. | No test reads the layout back; other tables single-bucket (X16, tiny today) |
| T14 | not a change of this port | | |
| T15 `--cbc-save-native` | Fine | | Nit: a failed `raw_fd_ostream` is silently ignored |

Hacks vs. real fixes. None of T1–T9, T12–T13 is a hack. T8 is a deliberate stop-gap (it widens an accepted visibility to
avoid designing the native symbol table). T10 is a real fix for one shape of the problem and a symptom patch for the
class. T11 is a re-implementation of lld's version-script semantics that is smaller than the real thing and does not say so.
T12 and T11 together are a coherent pair (T11 decides what is exported, T12 stops exporting the rest), but T12's comment
reads as if it were an independent rule.

Two things the doc does not say that matter for the engine port:

* T10 leaves a crash for natively compiled constructors/destructors (D2). The engine link did not hit it; any
  `[[clang::cbc(native)]]` constructor in user code does.
* T11 behaves like lld only for the one script shape the engine uses (`global: names; local: *;`).

---

## 2. D1 — Version scripts must give lld's answer (T11, X10)

### 2.1 What is wrong

`CBCLink.cpp:231` hides a definition only if `request.restrictExports` (set at `Driver.cpp:3551` when a *top-level,
unnamed* node has `local: *`) and the symbol matches no *global* pattern. It reimplements matching (`Kept`) instead of using
lld's. Observed (Appendix A.1; native = `clang -fno-cbc` link with the same script, CBC = `-fcbc`; same sources, both
`-fvisibility=default`):

| Script | Native lld exports | CBC image exports | Cause |
|---|---|---|---|
| `{ global: foo*; local: foobar; *; }` | `foo_a foo_b` | `foo_a foo_b foobar` | exact `local:` beats wildcard `global:` in lld; CBC has no local patterns |
| `{ local: bar; }` | everything except `bar` | everything | `local:` without `*` ignored |
| `V1 { global: foo_a; local: *; }; V2 { global: baz_*; } V1;` | `foo_a baz_x baz_y` | everything | named nodes: `vd.id != VER_NDX_LOCAL`, so `restrictExports` is never set |
| `{ global: foo_?; local: foo*; bar; }` | `foo_a foo_b` + non-`foo*` | `bar foobar` extra | local patterns ignored |

All four over-export silently. Over-exporting is exactly the failure T11 was written to prevent (system libraries binding to
our symbols, `libhidlbase` crash). Doc 35 X10 lists "named version nodes" as "treated as global"; in fact a `local: *` inside a named node
disables the whole mechanism. Also: `--exclude-libs`, `--dynamic-list`, `--export-dynamic-symbol`, `-Bsymbolic`, `-soname` are accepted and ignored
(X10–X12) without a message.

Secondary: the demangled-without-parameters fallback (`D.substr(0, D.find('('))`) exports every overload for a pattern that in
lld names one signature, and mis-splits at `(` inside template arguments.

### 2.2 Root cause

The CBC link sees LLVM IR, lld's version-script machinery works on the ELF symbol table (`SymbolTable::scanVersionScript`,
`SymbolTable.cpp:202`): exact patterns first (local and non-local), then wildcards in *reverse* definition order with `*` lowest,
first match wins, `extern "C++"` matched on `demangleForVersion(name)`. There is no function that answers "what does this
script say about this name?" for a bare name, so the port wrote its own.

### 2.3 Design

**Step 1 — factor the classifier out of lld ELF.** New `lld/ELF/VersionScriptMatcher.{h,cpp}`:

```cpp
struct VersionScriptMatcher {            // built once from ctx.arg.versionDefinitions
  explicit VersionScriptMatcher(const Ctx &, ArrayRef<VersionDefinition>);
  uint16_t classify(StringRef mangledName) const;   // VER_NDX_LOCAL, VER_NDX_GLOBAL, or a named version id
};
```

It owns the exact-name map (keyed by mangled name, and by demangled name for `extern "C++"`) and the ordered wildcard list built exactly as
`scanVersionScript` builds `pats`/`asterisks`. `scanVersionScript` is changed to use the same builder, so there is one
implementation (the compile-time cost of the refactor is small: the two loops move, `findFirstMatch` becomes `classify`).
Exact beats wildcard, so `classify` first does the map lookup. Names that cannot be versioned (`canBeVersioned`) are not an
issue: IR global names are all candidates; the CBC side only asks about definitions it would otherwise export.

**Step 2 — hand it to the CBC link as a predicate, not as patterns.** In `CBCLinkRequest` replace `restrictExports` and
`exportPatterns` by

```cpp
std::function<bool(llvm::StringRef)> isLocalByVersionScript;   // empty when no --version-script
```

`Driver.cpp` creates the matcher when `ctx.arg.versionDefinitions` is non-trivial and binds `classify(n) == VER_NDX_LOCAL`.
`CBCLink.cpp:231` becomes: for every definition with default visibility and non-local linkage, `if (pred(name)) setVisibility(Hidden)`. Keep the
two exemptions that exist today (`__cbc*`, `llvm.*`), and add the roots the deferred link needs by name (the symbols in
`result.nativeSymbols` are exported through `--export-dynamic-symbol` regardless).
Cost: one lookup per global (exact map hit) and a demangle only for names that reach an `extern "C++"` wildcard — avoid the
current unconditional `demangle()` of every global (about 100 000 in the engine).

**Step 3 — no silent ignoring.** *(Generalized to every option, with forwarding, in `37-cbc-linker-options.md`.)* Any option that the CBC link accepts but the deferred link does not see gets a warning at the point
of parsing: `--exclude-libs`, `--dynamic-list`, `-Bsymbolic*`, `-soname`, `--no-dependent-libraries`, `--export-dynamic-symbol` (user supplied).
One table in `Driver.cpp` (`cbcIgnoredOptions`) so that implementing one later removes one line. This is the cheap half of X11/X12.

**Step 4 (optional, later) — symbol versioning in the output.** If a product needs `.gnu.version_d` entries, pass the script itself to the
deferred `ld.lld` (`CBCWrap.cpp:475`). That link already has `--export-dynamic-symbol` for native symbols that CBC code `dlsym`s; those would have to be
added to the first `global:` node of a generated copy of the script. Do not do this before Steps 1–3: the CBC link needs the answer earlier
(hiding decides stub visibility, and will decide GC roots, D3).

### 2.3a Status: implemented (2026-12-02)

Steps 1–4 are done (step 4 on 2026-12-03).

* **Step 1:** `lld/ELF/VersionScriptMatcher.{h,cpp}` holds `buildVersionWildcards`, `findFirstMatch`, `demangleForVersion` and `VersionScriptMatcher::classify` (exact names, `extern "C++"` exact names, then the ordered wildcards). `SymbolTable::scanVersionScript` uses the same wildcard builder and matcher.
* **Step 2:** `CBCLinkRequest::restrictExports`/`exportPatterns` are replaced by `isLocalByVersionScript`; `Driver.cpp` builds the matcher and `CBCLink.cpp` hides a default-visibility definition when `classify(name) == VER_NDX_LOCAL`. No demangling unless an `extern "C++"` exact pattern exists.
* **Step 3:** `-soname`, `--dynamic-list`, `-Bsymbolic*` and `--exclude-libs` give a warning with `--cbc` ("is ignored"). The table `cbcIgnoredOptions` of the design is a short list of `if`s in `Driver.cpp`. `--export-dynamic-symbol` and `--no-dependent-libraries` are not covered.
* **Tests:** `native/vs_diff.sh` links `vs_diff.cpp` natively and as CBC under ten scripts (the four rows of §2.1, a named-node `local: *` in the last node, `extern "C++"` exact, wildcard and `local:`, an empty script) and compares the exported symbols; all ten agree. `native/run.sh` runs it and tests the warnings. The `extern "C++"` rows needed the syntax `extern "C++" { "ns::f(int)"; }`.
* **Lit:** `lld/test/ELF/cbc-version-script.ll` (five scripts, checked on `--cbc-print-exports`) and `cbc-ignored-options.ll`.
* **Behaviour change:** the old demangled-name-without-parameters fallback is gone with the old matcher, so an `extern "C++"` pattern without parameters now names one signature, as in lld.
* **Step 4:** `emitVersionScript` (`lld/ELF/VersionScriptMatcher.cpp`) writes the parsed script back as text with the same node structure (anonymous or named, `local:` per node, `extern "C++"` blocks, exact names quoted) and adds `__cbc_host` and `__cbc_lib_start` to the first global list, because the engine finds both with `dlsym`. The wrap writes it to a temporary file and passes `--version-script=` and `--undefined-version` to the deferred link (`ld.lld`, or `-Wl,` through clang for the executable wrap), so the script now governs the native inputs' symbols, the partition's natives and the stubs, and the product has the `.gnu.version_d` entries of named nodes. Tests: `native/run.sh` `vs4-*` (a native input's `local:` symbol is not exported, the host symbols are, `V1` is in `llvm-readelf -V`, the library loads and runs, an executable with a script runs). `--exclude-libs`, `--dynamic-list`, `-Bsymbolic` and `-soname` are still reported as ignored.

### 2.4 Tests

* Differential test (`native/vs_diff.sh`): for each of ~8 scripts (the four above, plus `extern "C++"` exact and wildcard, a script with named nodes and `local: *`
  in the *last* node, an empty script) link `vs_lib.cpp` once with `-fno-cbc` and once with `-fcbc`, compare `llvm-nm -D --defined-only` after dropping CBC-only
  helpers. Appendix A.1 is a working shell version. It is the test that would have caught every row of §2.1.
* lit test in `lld/test/ELF/cbc-version-script.ll` for the predicate path (IR in, `--cbc-print-exports` out) once lld's CBC tests exist (X18).
* Warning test for each entry of `cbcIgnoredOptions`.

Note: my `extern "C++" { ns::f(int); }` attempts failed in the *native* link too (my syntax), so those rows of the differential are not evidence either way; the test author should fix the syntax and include them.

---

## 3. D2 — Aliases, and the invariant "native code never names a bytecode symbol without a stub" (T10, X9)

### 3.1 What is wrong

T10 (`CBCPartition.cpp:552`) rewrites uses of a function alias to its aliasee before partitioning. That removes the *reference* to the
alias from native code. It does nothing about the alias *definition*, and it does not check the invariant that the T9/T10 symptoms violated.

**Reproduction (x86-64, `-O0/-O1/-O2`, also with `-fvisibility=default`):**

```cpp
struct S { [[clang::cbc(native)]] S(int x); int v; };
S::S(int x) : v(x) {}
int main() { S s(7); return s.v != 7; }
```

`ld.lld` aborts: `Assertion '!NodePtr->isKnownSentinel()' failed`, pass `SROAPass` on function `__cbc_nat._ZN1SC2Ei`. Variants: native destructor, native
virtual destructor, `new`/`delete`. Same code with a *virtual base* (C1 and C2 are then distinct functions, no alias) links and runs, and a native
non-constructor member function works. So the trigger is: clang emits `_ZN1SC1Ei = alias → _ZN1SC2Ei`, the partitioner marks C2 native
and `deleteBody()`s it in C (`CBCPartition.cpp:819`), and the alias stays in C pointing at a function with no body. That module is
invalid IR (the verifier rejects "Alias must point to a definition"; nothing runs the verifier here). `LazyCallGraph` (`LazyCallGraph.cpp:177`,
"externally visible aliases of internal functions are also viable entry edges") then creates a node for the body-less aliasee, and the inliner pipeline
runs function passes on it. It is not caused by T10, but T10 is the change whose stated job was "aliases and native code" and it left this out.
The engine link succeeded because none of its native-fallback functions is a constructor with a live C1 alias.
(Only x86-64 was run; the aarch64 Itanium ABI emits the same aliases.)

The general weakness behind T9, T10 and the hole above is X9: **nothing checks the contract** "every symbol that native code references is
defined in N, defined by a native input or library, or has a stub". Each time a new shape violates it (clone vtable slot, alias, next: ifunc,
alias to variable, alias of alias with interposable linkage), the failure surfaces at `dlopen` or as an unrelated crash.

### 3.2 Design

**A. Define what happens to every alias in `C`, once, before partitioning** (replaces the loop at `CBCPartition.cpp:552`):

1. Resolve chains: for each alias whose aliasee, after `stripPointerCasts` (which looks through non-interposable aliases), is a `Function F`
   with `!F->isInterposable()`: `RAUW(alias, F)`. As today.
2. Leave aliases of interposable functions, aliases to variables, and ifuncs as they are, but record them in `P.UnhandledAliases`.
3. After `P.Native` is known and *before* bodies are deleted: for every remaining alias `A` with aliasee `F`:
   * `F` bytecode → nothing to do (the CBC image exports `A` by name as today).
   * `F` native and `A` is not exported (local linkage, or hidden after D1) → erase `A` (its uses were replaced in step 1).
   * `F` native and `A` is exported → *move the alias into N* (`Keep` at `CBCPartition.cpp:696` returns true for it) and erase it from C. The native link then
     defines the exported symbol; the bytecode side already reaches `F` as `__cbc_nat.<name>`.
   * Anything in `UnhandledAliases` that touches a native function → hard error naming the alias ("alias of a native function with this linkage is not supported"),
     not a crash.

**B. Verify, always** — after `partitionComposite` run `verifyModule` on C and on N and turn a failure into
`error("CBC: internal error after partitioning: …")`. It costs about as much as one IR walk, once per link, and would have named this bug
("Alias must point to a definition"). If the cost on the engine (about 5 000 TUs merged) is noticeable, guard it with
`-Wl,--cbc-verify` plus `LLVM_ENABLE_ASSERTIONS` default-on, and add it to every test's link line.

**C. The invariant check (X9)** — after `N` exists, before it is compiled:

```
for each declaration D in N (function, variable, alias; not intrinsic):
    if C defines name(D) as a function/alias/variable:        # N refers to a bytecode symbol
        require name(D) ∈ stubs(P)  or  D is a Shared slot    # else error: "native code references bytecode symbol 'X' (a <kind>) without a stub"
    else if name(D) is a mangled C++ name ("_Z…")            # X9: nobody defines it
        require it is defined by a native input or by a DT_NEEDED library listed on the link line
        else error
```

The first branch is purely local to the partitioner and catches T9/T10-style regressions deterministically (it is the T10 symptom: `_ZN6SkPathC1Ev` is defined in C and has no stub).
The second branch is X9's "undefined C++ symbols of the native part"; it needs the set of names defined by native inputs (already computed in
`CBCNative.cpp` `analyzeNativeInputs`) and, for libraries, the `-l` dynsyms (cheap: read `.dynsym` of each `-l` library; the check is a link-time error, not a guess about the run time). Failing that,
the fallback is `-z defs` in the deferred link (`CBCWrap.cpp:475`), which gives the same error from lld at the cost of requiring all system libraries on the line — acceptable for Android, where they are.

**D. Make `LazyCallGraph`-style surprises impossible** — `Function::deleteBody()` on a function that has aliases is the only place the
partitioner creates a declaration with users that assume a definition. Add an assert after the strip loop (`CBCPartition.cpp:819`): no `GlobalAlias` in C has a declaration as aliasee.

### 3.2a Status: implemented (2026-12-02)

Parts A, B and C (first branch) are in `lld/CBC/CBCPartition.cpp`; part D is covered by B (the verifier rejects an alias of a declaration).

* **A:** aliases of native functions go into N (`Keep`) and are erased from C, with their remaining uses redirected to the aliasee, before the bodies are stripped. An alias with an offset aliasee, or an alias of native data, is a link error.
* **B:** `verifyModule` runs on C and on N after partitioning.
* **C:** a *referenced* declaration in N that C defines, and that has no stub, is a link error naming the user. Unreferenced declarations are ignored: `CloneModule` declares every function of C in N. The second branch (undefined C++ symbols, X9) is not implemented.
* **Lit:** `lld/test/ELF/cbc-native-alias.ll` checks the saved native part (`--cbc-save-native`): the alias is in N next to `__cbc_nat._ZN1SC2Ei`.
* **Tests:** `l1_alias_native.cpp` (-O0/-O1/-O2, matches the native build), `l1_alias_exported.cpp` (`dlsym` finds `_ZN1SC1Ei`); both are in `native/run.sh`.
* **Verified:** `native/run.sh` and `run.sh` (6599 passed) on x86-64. Not run: aarch64, the engine link (its 5 303 objects are not on this machine), so a false positive of check C on the engine link is not excluded.

### 3.3 Tests (`native/run.sh`)

* `l1_alias_native.cpp` — the reproduction above, plus a native virtual destructor with `delete` through a base pointer and a native constructor called from bytecode and vice versa; `-O0/-O1/-O2`.
* `l1_alias_exported.cpp` — exported (default visibility, in the version script) alias of a native function: `llvm-nm -D` shows the alias and `dlsym` calls it.
* A negative test for C: hand-written N-side reference to a bytecode symbol without stub (use `--cbc-fallback` options or a `.S` file that calls a CBC function that has no stub) must give the new diagnostic, not a `dlopen` failure.
* Keep `l1_alias.cpp`, `l1_vtable.cpp` as they are.

---

## 4. D3 — Make T1 and T2 correct by construction when X1 (dead-code elimination) lands

Both fixes are correct only because the CBC link has no GC. They remove information the GC will need:

* `llvm.used` / `llvm.compiler.used` are the *roots* that tell GC to keep a variable nobody references.
* The third field of an `llvm.global_ctors` entry says "run this constructor only if that variable survived" (the ELF equivalent is a
  `SHF_LINK_ORDER` init_array section tied to the variable's section).

Today both are dropped in `CBCLowerGlobals` (`:383`, `:390`), after merging and after partitioning. The moment a GlobalDCE is added (X1: needed to get rid of the 17 `dead_stubs.c` definitions and
to shrink 89.6 MB towards 24.8 MB), the order matters.

Design (implemented together with X1, see §4.1; step 2 and step 4 needed a correction there):

1. Run GlobalDCE *before* `partitionComposite`, with these roots: definitions that match the export predicate of D1 (or all default-visibility definitions
   when there is no script), `main`, `llvm.used`/`llvm.compiler.used` members, all non-associated ctor/dtor entries, symbols named by `-u`, `__cbc*`, and anything native inputs reference
   (known from `analyzeNativeInputs`).
2. Honour associated data in that pass: an `llvm.global_ctors` entry with a non-null third field is live iff the variable is live. `GlobalDCE` does not do this by itself for the new-style list — implement it as a pre-step that deletes
   entries whose associated variable is unreachable from the roots.
3. Only afterwards leave the current `CBCLowerGlobals` code in place (null the field, strip the used lists). It then removes information that is no longer needed — correct by construction instead of by absence of GC. Add a comment at `:383` and `:390` that says so.
4. Test that fails if someone adds GC without step 2: a `linkonce_odr` template static member with a counting constructor that nothing references in any TU (expect: constructor not run, matching native `--gc-sections`), and one referenced from a single TU of two (expect: runs exactly once).

Also note for T1: `used` + `section("name")` loses its section in a CBC image (there are no sections). The engine does not use `__start_/__stop_` registration (grepped). I did not check whether CBC diagnoses a program that does; if it does not, a
`-Wcbc-section-ignored` is cheap and avoids the next silent failure.

---

### 4.1 Status: implemented (2026-12-03)

D3 is X1: `--gc-sections` now works in the CBC link (`lld/CBC/CBCGC.{h,cpp}`, called from `CBCLink.cpp` after the version script has hidden what it makes local and before the native C++ check; off unless `--gc-sections` is given, as in a native link).

* **Algorithm.** A mark and sweep of the composite, not LLVM's `GlobalDCE` (which treats every external definition as live and does not know tied constructors). Roots: `main`; every default-visibility definition (it is exported; an executable wrap passes `-rdynamic`); the names that the backend or the entry synthesizer introduces (`__cbc*`, `__emutls*`, `__gcc_*`, `__gxx_*`, `__cxa_*`, `_Unwind_*`, and everything `TargetLibraryInfo` or `RuntimeLibcallsInfo` knows, which is what LTO keeps too); functions marked `cbc-export`; `llvm.used` and `llvm.compiler.used`; the constructors and destructors of `llvm.global_ctors` and `llvm.global_dtors`; `-u` symbols; the symbols native inputs reference (the undefined symbols of the objects and of the archive members that would be extracted: `collectNativeUndefs`). Unused declarations go too, so a `_Z` declaration only dead code used no longer fails the link. `--print-gc-sections=<file>` lists the removed definitions.
* **Correction of step 2 and of the test of step 4.** The design said a constructor tied to a variable is live iff the variable is, and expected the constructor of an unreferenced `weak_odr` template static member not to run. That is not what a native link does. clang puts explicit instantiations in `llvm.used`, and for a variable in a comdat the ELF lowering puts the constructor into the comdat group, where `.init_array` is a root: the constructor always runs (`gc_a.cpp`, GNU ld and `--gc-sections`: `unused=1 used=1 both=1`). Only a tied variable *without* a comdat gets `SHF_LINK_ORDER`, i.e. dies with the variable. `CBCGC.cpp` does exactly that; `native/gc_a.cpp` compares the CBC result with the native one, and `lld/test/ELF/cbc-gc.ll` covers a tied non-comdat variable (removed with its constructor when unreferenced, kept when referenced), a comdat one (kept), `llvm.used`, `-u`, native references, libcall names and a version script.
* **`CBCLowerGlobals`.** Its comments at the `removeFromUsedLists` and constructor-nulling code now say that the link has used the information before; nothing else changed there.
* **`-Wcbc-section-ignored`.** A declaration named `__start_<x>` or `__stop_<x>` that is used makes the link warn that a CBC image has no sections (a native link defines those symbols). The `used` + `section("name")` loss of the section itself is not reported: it is invisible unless something enumerates the section.
* **Validation.** The full suite (`run.sh`, 6599 programs), `native`, `standalone` and `abi-parity` pass with `-Wl,--gc-sections` added to every link (a wrapper prefix, so GC runs on all of them), and the phone run too. On a libc++ program GC removed only a few kilobytes (the engine's gain comes from hidden definitions that nothing reaches, which that test does not have); the size the engine port needs has not been measured because its objects are not on this machine.
* **Not done.** Roots from `--dynamic-list` and `--export-dynamic-symbol`; `--gc-sections` for the native part's own functions (the native link does its own).

## 5. D4 — Tests that would catch regressions of T1–T13

What exists is enough to *notice* a total breakage of each fix, except T3/T4/T5/T7/T8/T12/T13, where the shipped test does not reach the changed
code (see §1). Verified-passing sources are in Appendix A; to adopt them:

| Fix | Add | Where |
|---|---|---|
| T2 | two-TU template static member with counting ctor, expect 1 (Appendix A.2); also expect 1 for a *used from one TU only* variable | `cxx/ctor-assoc-dedup.cpp` (+ second TU, needs a multi-file `run.sh` rule) |
| T3, T4 | Appendix A.3 (`t4a`, `t4b`, `t5`: GEPs defined after a call and before `setjmp`, two `setjmp` sites, string PHI). Compare with `-fno-cbc` output at run time instead of hard-coded values. Do not include `t4c` (indeterminate in C) | `c/setjmp-live-values.c` |
| T5 | Appendix A.4 | `c/native-addr-phi.c` |
| T6 | add `__builtin_powi`, `ldexp`, `scalbn`, `exp10` to `c/fp-libcalls.c` | |
| T7 | Appendix A.5 | `c/call-stack-select2.c` |
| T8 | Appendix A.6 (protected passes, hidden gives the `.protected` diagnostic) | `native/run.sh` |
| T11 | differential script, D1 §2.4 | `native/vs_diff.sh` |
| T12 | Appendix A.7 (`llvm-nm -D` must not list the hidden comparator; call must work) | `native/run.sh` |
| T13 | unit test of the writer: build an image with 40 methods through `llc`/`cbc-ld` and read the index back with the engine's algorithm; or a small `cbc-objdump --verify-index` option (doc 27) | `llvm/test/CodeGen/CBC/` or `cbc-stdlib-tests/` |
| T9, T10 | D2 §3.3 | `native/run.sh` |

X17 caution (observed, not investigated): feeding `llc -march=cbc -O2` directly with IR that uses `llvm.copysign`, `llvm.minimum/maximum/minimumnum/maximumnum` stops with "CBC operand lowering is not
implemented yet", while the same constructs compile and run correctly through `clang -fcbc` (x86-64, `-O0` and `-O2`). The real link pipeline therefore runs CBC IR passes that bare `llc` does not. Reduced `.ll` tests for T6/T7 must be driven through the same pipeline
(a `-run-pass`/`opt -passes=` prefix, or end-to-end with `clang -fcbc`), otherwise they will fail for reasons that have nothing to do with the fix. Decide this once for the whole `llvm/test/CodeGen/CBC` directory.

---

## 6. Small corrections to doc 35 §2

* T4 "Semantics": the sentence "after a longjmp the variables hold what the last store wrote" is stronger than what happens. Only SSA values that lose dominance are demoted, and a demoted slot receives the value of *that SSA definition*; a variable that the source
  updates in a loop is represented by a PHI, whose slot is written on the PHI's edges. In the `t4c` case the update done just before the `longjmp` is lost (5002, native `-O0` 5003, native `-O1` 5002). Valid C; say "indeterminate unless volatile, as in C; values are those of the last SSA definition that was stored".
* T3/T4/T5 "Test": `c/setjmp-after-call.c` covers T3 only. T4's failing shape needs a value computed *between* the call and the `setjmp` and used afterwards; T5's needs a native-owned address, not a string constant of the module.
* T6 "Untested": `FPOWI`, `FLDEXP` are tested now (x86-64 and arm64). Remaining: `FEXP10` at runtime on Android.
* T10: add "(aliases whose aliasee is native are not handled, D2)".
* T11: replace "Limits: see X10" by the table of §2.1.
* T12 "Risk": add that the stub still exists and is reachable through its address; verified for `qsort` callbacks (Appendix A.7).
* T15: `request.saveNative` write errors are swallowed (`if (!SEC)`); print a warning.

---

## Appendix A — Reproductions

All commands assume `PREFIX=/home/user/dev/llvm-project-upstream/build-install-release`, `source /home/user/dev/hotfix-sdk/cangjie/envsetup.sh`, x86-64.
Device runs: `-fcbc --target=aarch64-linux-android26 --sysroot=<NDK sysroot> -fvisibility=default -shared -fPIC -Dmain=cbc_test_main`, run through `cbc-stdlib-tests/android/driver.c`.

### A.1 Version-script differential (D1)

```sh
cat > v.cpp <<'EOF'
extern "C" { int foo_a(int x){return x+1;} int foo_b(int x){return x+2;} int foobar(int x){return x+3;}
             int bar(int x){return x+4;} int baz_x(int x){return x+5;} int baz_y(int x){return x+6;} }
namespace ns { int f(int x){return x+7;} int f(char x){return x+8;} int g(int x){return x+9;} }
void *keep[] = {(void*)foo_a,(void*)foo_b,(void*)foobar,(void*)bar,(void*)baz_x,(void*)baz_y,
                (void*)(int(*)(int))ns::f,(void*)(int(*)(char))ns::f,(void*)ns::g};
EOF
echo '{ global: foo*; local: foobar; *; };'                      > s1.map
echo '{ local: bar; };'                                          > s2.map
printf 'V1 { global: foo_a; local: *; };\nV2 { global: baz_*; } V1;\n' > s3.map
echo '{ global: foo_?; local: foo*; bar; };'                     > s6.map
for s in s1 s2 s3 s6; do
  $PREFIX/bin/clang++ -fno-cbc -O1 -fvisibility=default -shared -fPIC -Wl,--version-script=$s.map v.cpp -o n_$s.so
  $PREFIX/bin/clang++ -fcbc    -O1 -fvisibility=default -shared -fPIC -Wl,--version-script=$s.map v.cpp -o c_$s.so
  for k in n c; do $PREFIX/bin/llvm-nm -D --defined-only ${k}_$s.so | awk '{print $3}' | grep -E '^(foo|bar|baz|_ZN2ns)' | sed 's/@.*//' | sort > $k.$s.txt; done
  diff -q n.$s.txt c.$s.txt >/dev/null && echo "$s SAME" || { echo "$s DIFF"; diff n.$s.txt c.$s.txt; }
done
```

Result: `s1 s2 s3 s6` DIFF as tabulated in §2.1.

### A.2 T2 de-duplication

```cpp
// a.cpp
int counter = 0;
struct Ctor { Ctor() { ++counter; } };
template <class T> struct Holder { static Ctor inst_; };
template <class T> Ctor Holder<T>::inst_ = Ctor();
int use_a() { return &Holder<int>::inst_ != nullptr; }
// b.cpp: same three definitions with `extern int counter;`, int use_b(), and
// int main() { use_a(); use_b(); printf("%d\n", counter); }   // native and CBC: 1
```

### A.3 setjmp, live values (T3/T4)

```c
struct S { char pad[300]; jmp_buf jb, jb2; int state, state2; };
static __attribute__((noinline)) void note(const char *f, ...) { (void)f; }
static __attribute__((noinline)) void bail(jmp_buf jb, int v) { longjmp(jb, v); }
static __attribute__((noinline)) int ident(int x) { return x; }
static __attribute__((noinline)) int t4a(struct S *s, int mode) {       // values defined after a call, before setjmp
  note("x"); int *p = &s->state; int *q = &s->state2; int k = ident(mode) * 3;
  if (setjmp(s->jb)) { *p += 10; return *q + k; }
  *p = 1; *q = 5; if (mode) bail(s->jb, 1); return 0;
}
static __attribute__((noinline)) int t4b(struct S *s, int mode) {       // two setjmp sites, volatile local
  volatile int v = 0; int a = ident(4); note("y %d", a);
  if (setjmp(s->jb) == 0) { v = 1;
    if (setjmp(s->jb2) == 0) { v = 2; if (mode == 2) bail(s->jb2, 7); bail(s->jb, 9); }
    return 100 + v + a; }
  return 200 + v + a;
}
static __attribute__((noinline)) const char *t5(struct S *s, int mode) { // PHI-like value across setjmp
  note("z"); const char *r = mode ? "yes" : "no";
  if (setjmp(s->jb)) return r;
  if (mode == 2) bail(s->jb, 1); return mode ? "mode1" : "mode0";
}
// main prints t4a(1), t4a(0), t4b(2/1/0), t5(2), t5(0); compare with a -fno-cbc build.
// Observed (native = CBC): t4a 8 0 · t4b 106 206 206 · t5 yes mode0, at -O0..-O3 on x86-64 and -O1/-O2 on arm64.
```

### A.4 T5

```c
extern int optind, opterr;                       // libc-owned data
static __attribute__((noinline)) void n1(void) { putchar('a'); }
static __attribute__((noinline)) void n2(void) { putchar('b'); }
static __attribute__((noinline)) int *pick(int c) { int *p; if (c) { n1(); p = &optind; } else { n2(); p = &opterr; } return p; }
static __attribute__((noinline)) FILE **pickf(int c) { FILE **p; if (c) { n1(); p = &stdout; } else { n2(); p = &stderr; } return p; }
// plus the same pick() followed by `if (setjmp(jb)) return p;`; main checks the returned addresses.
```

### A.5 T7

```c
struct Big { long a[6]; };
__attribute__((noinline)) long f(long a1,long a2,long a3,long a4,long a5,long a6,long a7,long a8,long a9,long a10,
                                 long a11,long a12,long a13,long a14, int c, double d, struct Big b) {
  long r = c ? a13 + a1 : a14 + a2;  r += c > 1 ? a12 : a11;
  r += (long)(d > 1.0 ? d : -d) + (c ? b.a[5] : b.a[0]);  return r; }
// f(1..14, 1, 2.5, {1,2,3,4,5,60}) == 87 ; f(1..14, 0, -3.5, same) == 31
```

### A.6 T8

```c
// nat.c, built with -fno-cbc -fPIC -c
__attribute__((visibility("protected"))) int nat_var = 5;
__attribute__((visibility("protected"))) int nat_fn(int x) { return x + nat_var; }
// main.c: extern int nat_var; extern int nat_fn(int); main sets nat_var = 10 and expects nat_fn(1) == 11.
// clang -fcbc main.c nat.o  → 11.   Same with "hidden" → the diagnostic "... is hidden; remove '.hidden' or mark it .globl default (or .protected)".
```

### A.7 T12

```c
static int cmp_hidden(const void *a, const void *b) { return *(const int*)a - *(const int*)b; }
int cmp_hidden_vis(const void *a, const void *b)    { return *(const int*)b - *(const int*)a; }   // default build: hidden visibility
__attribute__((visibility("default"))) int api_fn(void) {
  int v[5] = {5,3,1,4,2}, w[5] = {5,3,1,4,2};
  qsort(v, 5, sizeof(int), cmp_hidden); qsort(w, 5, sizeof(int), cmp_hidden_vis);  return v[0]*10 + w[0]; }   // 15
// clang -fcbc -shared -fPIC: llvm-nm -D lists api_fn only; dlopen + dlsym("api_fn")() == 15.
```

### A.8 Probe of FP selection (T6)

94 one-function IR modules through `llc -march=cbc -O2` (unary and binary math intrinsics, f32/f64, `powi`, `ldexp`, `frexp`, `sincos`, `modf`, `lround`, `lrint`,
`llrint`, `frem`, three `llvm.experimental.constrained.*`). Failures: only `copysign`, `minimum`, `maximum`, `minimumnum`, `maximumnum`, all with "CBC operand lowering is not implemented yet"; all five compile and run correctly through `clang -fcbc` (see §5, X17 caution).
