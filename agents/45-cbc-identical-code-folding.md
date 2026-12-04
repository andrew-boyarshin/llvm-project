# 45 — Identical code folding in the CBC writer (`--icf`)

Status 2026-12-04: **level 1 implemented** (`--icf=all|safe`; level 2 is still a design). Measured on the keels image: 34 278 methods folded, 2 076 431 bytes (1.98 MiB), exactly the figure of §1; the code objects total 23.45 MiB. Found while reviewing `39-cjmp-engine-size.md` (section 7). The native `libkeels_android.so` is linked with `-Wl,--icf=all`; the CBC link accepts the flag and ignores it without a warning (`37-cbc-linker-options.md` §1 table; `lld/ELF/CBCOptions.cpp` lists `icf=all`/`icf=safe`/`icf=none` among the accepted-and-dropped options). The CBC image contains 34 278 method code objects that are byte-for-byte copies of another one. Paths are relative to `llvm-project-upstream`; `cbc-engine/` marks the engine repository.

Contents: 1 Evidence · 2 Why folding bytes is safe · 3 Design: level 1, byte folding · 4 Level 2, folding through calls · 5 Engine and tool changes · 6 Tests · 7 Size · 8 Open questions · 9 Implementation of level 1.

---

## 1. Evidence

| Quantity | Value | How |
|---|---:|---|
| native link flags | `-flto=thin -Wl,--gc-sections -Wl,--icf=all -Wl,-O2` | the `ldflags` of `libkeels_android.ninja` in `CJMP-Engine/out/keels/aosp_clang_arm64_release` |
| native `.text` against the sum of its text symbols | 17.10 against 18.98 MiB | `llvm-readelf -S`, `llvm-nm -S`; the 1.88 MiB difference is symbols that share an address: identical functions folded by `--icf=all`, and constructor/destructor aliases |
| CBC code objects that are byte-identical to an earlier one | **34 278 of 149 060 methods (23 %)** | `size_review.py icf` |
| bytes of code object that a fold would remove | **1.98 MiB** raw of 25.43 | same |
| the same, deflate-6, code objects in file order | 8.80 → 8.51 MiB (**−0.29**) | same |
| duplicates among code objects shorter than 64 bytes | 26 170 | same (what they are was not inspected; objects that small are accessors, thunks and empty bodies) |
| largest groups (copies × bytes of one object) | 921 × 240, 1 035 × 100, 2 928 × 33, 3 175 × 22, 162 × 345 | same |

The two raw figures agree closely (native folded about 1.9 MiB of its text; the CBC image holds 1.98 MiB of code objects that are copies). The CBC image keeps every copy.

A code object here is everything `codeBlock` writes for a method: header, instructions, exception table, GC map. Two methods are identical only if all of it is, and the instruction bytes include the callee operands of `call.c`/`ld.fnptr`, which are string-pool offsets of the callee names. Strings are interned (`addString`), so two calls to the same callee have the same operand.

## 2. Why folding bytes is safe

* **Behaviour**: the interpreter executes the code object and nothing else; it takes the method's identity from the function handle (`DynamicFunctionHandle`), which is per definition, not from the code. Identical bytes with identical operands do the same thing.
* **Function pointers**: each definition keeps its own export entry and stub (doc 43), so two folded functions still have **different** addresses. This is stricter than `--icf=all` in the native link, which lets them share one. Nothing that is observable changes; there is no need for a "safe" variant for address-taken functions at this level.
* **State points and exception regions** are positions inside the code and are part of the compared bytes.
* **`__cbc_lib_start`, `__cbc_image_init.N`**: unique by construction (they carry the image's own offsets), so they never match.

## 3. Design: level 1, byte folding

In `buildCBCFile` (`llvm/lib/Target/CBC/CBCFileWriter.cpp`), `Codes.push_back(add(codeBlock(Patched)))` becomes:

```cpp
std::string Block = codeBlock(Patched);
auto [It, Inserted] = CodeByContent.try_emplace(Block, 0);   // StringMap<uint32_t>, or a hash with a compare on hit
if (Inserted) It->second = add(Block);
Codes.push_back(It->second);
```

* The method definition's code offset (`appendULEB(Def, Codes[I])`) simply points at the shared object. Nothing else in the writer depends on the uniqueness of code offsets.
* `StringMap` keyed by the block copies 25 MiB of keys; hash the block (a 128-bit hash) and compare the bytes on a hit to keep the memory bounded.
* Option: `-Wl,--icf=all` and `-Wl,--icf=safe` select level 1 (they mean the same for the reason in §2); `--icf=none` and the default keep today's output, so no existing flow changes. The build script of doc 38 passes `-Wl,--icf=all`, as the native build does. `lld/ELF/CBCOptions.cpp` moves `icf=*` from the ignored list to the options that reach the request (as `--gc-sections` does).
* `-Map` reports `icf: N methods folded, B bytes` in its `.cbc` header.

## 4. Level 2: folding through calls (optional, after level 1)

Level 1 misses functions that differ only in whom they call: `f` calls `a` and `g` calls `b`, with `a` and `b` identical. lld's ICF iterates until nothing changes. The same is possible in the writer: when `a` and `b` are folded, a call to `b` may be redirected to `a` (the operand becomes the name of the representative), after which `f` and `g` are identical, and so on to a fixed point.

* Redirect only `call.c` operands. A `ld.fnptr` of `b` must keep `b` (it identifies `b`'s stub); it is a use, not a call.
* The writer needs the operand positions: it has them (`NameRelocs`), and it patches them before `codeBlock`. The loop is: compute the content hash of each method with the operands of its `NameRelocs` replaced by the current representative of the callee, group, choose representatives, repeat until the number of groups stops changing.
* The result is not measured: the image holds no information about which five bytes are an operand, and `cbc_stats.py` cannot tell. The first number comes from running it. Level 1 alone is a lower bound for the saving.

With the call-by-definition of doc 40 §4 the operand is a definition index instead of a name; the same canonicalization applies (the index of the representative).

## 5. Engine and tool changes

| Where | Change |
|---|---|
| `cbc-engine/tools/cbc_stats.py` | `parse_method_code_at` queues `(pool_rel, candidates)` into `code_objs` before the pool offset is marked as labeled; a second definition with the same code offset must not queue the same object again (a `seen` set), or the final overlap check reports an overlap |
| `cbc-engine/tools/extract_cbc.py`, `disasm` | check that two definitions may share a code offset; print both names |
| engine (`Rewrite`, `FunctionHandleManager`) | none needed: a function handle is per definition and the rewritten form lives in it. **Optional later**: cache the rewritten `ExecBytecodeInfo` by code identity so that 23 % fewer methods are rewritten and kept in memory at run time |
| `lld/ELF/CBCOptions.cpp`, `lld/CBC/CBCLink.cpp`, `lld/CBC/CBCWrap.cpp` | accept `--icf=*`, pass it in the request, nothing in the wrap |
| `cbc-stdlib-tests/cjmp-engine/build-keels-cbc.sh` | pass `-Wl,--icf=all` |

## 6. Tests

| Test | Checks |
|---|---|
| two functions with identical bodies, one address-taken and compared against the other's address | the addresses differ; both run; the image has one code object (`cbc_stats.py`) |
| functions identical except for one constant | not folded |
| identical functions with different exception tables or different landing-pad targets | not folded |
| two identical functions whose callees are two distinct names | level 1 does not fold them; with level 2 it does when the callees fold |
| `cbc-stdlib-tests/run.sh` with `--icf=all` | the suite passes |
| stack traces: a crash in a folded function | the engine's backtrace names one of the group; document it, native `--icf=all` has the same property |
| `size_review.py icf` on the new image | reports 0 duplicates; the code objects total 23.45 MiB |
| keels on the device | same screen |

## 7. Size

| Step | Raw MiB | Deflate-6 MiB |
|---|---:|---:|
| code objects today | 25.43 | 8.80 |
| level 1 | 23.45 (−1.98) | 8.51 (−0.29) |
| level 2 | not measured; at least level 1 | |

Raw it is the largest single item among the instruction-side changes; compressed it is small, because deflate already removes the copies that sit near each other.

## 8. Open questions

1. The per-name pairing of doc 39 §3.2 counted every native alias at the full size of the function; with ICF taken into account, the native `.text` is 1.88 MiB smaller than that sum and the CBC image after level 1 is 1.98 MiB smaller than today. The two folds are of the same size, so folding is a precondition for any comparison of "instructions against native text", not an extra.
2. Does something key on the code offset being unique, such as a debugger table of the Cangjie tooling? The engine does not. Search `cbc-engine/tools` and the Cangjie side before the first run on a shared image.
3. Level 2 and `--icf=safe`: in native lld `safe` excludes address-taken functions because they would share an address. Here they do not (§2), so one level covers both; if a stricter product wants distinct *code* for address-taken functions, `safe` can skip them at level 2 only.

## 9. Implementation of level 1

* `CBCFileWriter.cpp` `buildCBCFile`: with `CBCImageInfo::FoldIdentical`, the code block of every method is hashed (`xxh3_64bits`) and compared byte by byte with the objects already in the pool that have the same hash (`DenseMap<uint64_t, SmallVector<uint32_t,1>>`, so no second copy of the 25 MiB is kept). The method definition points at the shared object. `CBCFileBuildResult::FoldedMethods/FoldedBytes` are printed by `-Map` as `# icf: N methods folded, B bytes`.
* `lld`: `--icf=all` and `--icf=safe` set `CBCLinkRequest::icf` and the module flag `cbc-icf`. The options are now `Both` in `CBCOptions.cpp` (they were `Forward`): they are also forwarded to the deferred native link as before, so a host whose default linker has no `--icf` (GNU ld on this machine) rejects the link; put `ld.lld` first in `PATH` or use `-fuse-ld=lld` there. That is not new, the flag was forwarded before.
* `cbc-engine/tools/cbc_stats.py`: `parse_method_code_at` queues a shared code object once (`pending_code_nodes`), so the overlap check does not fire.
* Tests: `lld/test/ELF/cbc-short-names.ll` (the map line and a smaller image), `cbc-stdlib-tests/run.sh` with `--icf=all` (6 600 passed, 0 failed), the keels image links and `size_review.py image` decodes it. Two identical functions whose addresses are compared were not added as a run-time test.
* Not done: level 2, an engine-side cache of rewritten code by identity, the stack-trace note of §6.

